#include "tw/plugins/twpluginslotproc.h"

#include "tw/core/twlog.h"
#include "tw/graph/tw303aenv.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/plugins/twplugininsert.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>

namespace audio {

// ------------------------------------------- the run observer (QBX-498, test seam)

namespace {
thread_local twLiveRole               t_liveRole = twLiveRole::None;
std::atomic<twSlotObserverFn>         g_slotObserver{ nullptr };
std::atomic<void *>                   g_slotObserverCtx{ nullptr };

// One relaxed load and a branch when nothing is installed (the product).
inline void observe( const twPluginSlotProcessor *p, twSlotCall::Method m,
                     offset_t from, length_t len )
{
    const twSlotObserverFn fn = g_slotObserver.load( std::memory_order_relaxed );
    if( !fn ) return;
    twSlotCall c;
    c.proc   = p;
    c.method = m;
    c.role   = t_liveRole;
    c.from   = from;
    c.len    = len;
    fn( c, g_slotObserverCtx.load( std::memory_order_relaxed ) );
}
// QBX-499 (plan 61 M1, P5 / playback inv. 40): EVERY BLOCKING TAKE OF THE
// SLOT'S MUTEX is reported too, before the lock is taken, as a twSlotCall of
// a locking method (from = len = 0), so the sweep can join the calls the
// PUMP makes against its owner table: a pump call that takes the mutex of a
// processor the pump does not own is a pump-blocking call. The try-locks
// (the latency poll) never block and are not reported.
inline std::mutex &lockSeam( std::mutex &m, const twPluginSlotProcessor *p, twSlotCall::Method k )
{
    observe( p, k, 0, 0 );
    return m;
}
}  // namespace

twLiveRoleScope::twLiveRoleScope( twLiveRole role ) : prev_( t_liveRole ) { t_liveRole = role; }
twLiveRoleScope::~twLiveRoleScope() { t_liveRole = prev_; }
twLiveRole twLiveRoleScope::current() { return t_liveRole; }

void twPluginSlotProcessor::setObserverForTest( twSlotObserverFn fn, void *ctx )
{
    g_slotObserverCtx.store( ctx, std::memory_order_relaxed );
    g_slotObserver.store( fn, std::memory_order_release );
}

twPluginSlotProcessor::twPluginSlotProcessor( tw303aEnvironment &env,
                                             Factory factory,
                                             const twPluginIoLayout &declaredIo )
    : env_( env ), factory_( std::move( factory ) ), declaredIo_( declaredIo )
{
}

twPluginSlotProcessor::~twPluginSlotProcessor() = default;

// ---------------------------------------------------------------- configuration

void twPluginSlotProcessor::setChannelCount( idx_t nChannels )
{
    if( nChannels < 0 ) nChannels = 0;

    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( nChannels == nChannels_ && !instances_.empty() ) return;

    nChannels_ = nChannels;
    rebuild_nolock();
}

// Re-resolution after a rescan (proposal 08 M4). The insert holds this processor
// by shared_ptr and the DSP chain holds the insert, so a slot whose plugin
// appeared on disk must NOT be rebuilt by swapping the processor — that would
// mean re-wiring the chain. Handing it a new factory instead re-runs exactly
// what setChannelCount() derives, keeps the graph untouched, and stales the
// insert's pages through rebuild_nolock()'s bumpParamEpoch_nolock().
void twPluginSlotProcessor::setFactory( Factory factory )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    factory_ = std::move( factory );
    // Reset the once-per-slot log gate: the new factory may map differently, and
    // that verdict is worth one line again.
    loggedUnsupported_ = false;
    rebuild_nolock();
}

idx_t twPluginSlotProcessor::channelCount() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::ChannelCount ) );
    return nChannels_;
}

void twPluginSlotProcessor::attachTap( const std::shared_ptr<twPluginInsert> &tap )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    tap_ = tap;
}

twPluginSlotMode twPluginSlotProcessor::mode() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return mode_;
}

twPluginSlotState twPluginSlotProcessor::state() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return state_;
}

void twPluginSlotProcessor::setBypass( bool bypass )
{
    if( bypass_.exchange( bypass, std::memory_order_acq_rel ) == bypass ) return;
    // A cached page rendered with the old flag would otherwise be served
    // unchanged and the toggle would be inaudible.
    bumpParamEpoch();
}

std::uint32_t twPluginSlotProcessor::bypassDelayFrames() const
{
    if( !bypass_.load( std::memory_order_acquire ) ) return 0;
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( isGenerator_ || instances_.empty() || mode_ == twPluginSlotMode::Transparent )
        return 0;
    return latency_.load( std::memory_order_acquire );
}

void twPluginSlotProcessor::bumpParamEpoch()
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    bumpParamEpoch_nolock();
}

std::size_t twPluginSlotProcessor::applyToInstances(
    const std::function<void( twPlugin & )> &fn )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    std::size_t n = 0;
    if( fn ) {
        for( const std::unique_ptr<twPlugin> &p : instances_ ) {
            if( !p ) continue;
            fn( *p );
            ++n;
        }
    }
    // Under the SAME lock as the install: a render that starts after this
    // returns sees both the new state and a moved content epoch, so it can
    // neither serve a page frozen before the install nor freeze one against
    // half of it.
    bumpParamEpoch_nolock();
    return n;
}

// --------------------------------------------------------- aux output buses

void twPluginSlotProcessor::setRoutedOutBuses( std::uint32_t busMask )
{
    busMask &= ~1u;   // bit 0 is the main bus: the track's own output, never routed
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( busMask == routedMask_ ) return;
    routedMask_ = busMask;
    loggedAuxUnroutable_ = false;

    // The layout first: what is APPLIED to the plugin is the set of buses this
    // slot actually renders (none on DualMono, a missing plugin, ...), so a
    // backend is never told to expect a bus array the slot will not hand it.
    const std::uint32_t before = appliedMask_;
    computeAuxLayout_nolock();

    // Every instance learns the applied mask, then is RE-PREPARED: a format
    // that must activate an aux bus before writing it (VST3) may do so only
    // there. A re-prepare is a reconfiguration, so the DSP does not continue
    // across it -- and that has to be SAID with a reset(), as setKeyChannels
    // does (QBX-264): a prepare() at an unchanged rate is a no-op in CLAP, and
    // haveLastEnd_ = false makes the next effect page NOT a discontinuity, so
    // without it the last render's tail runs into the next render's head.
    if( appliedMask_ != before ) {
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            if( p ) p->setRoutedOutBuses( appliedMask_ );
        if( preparedRate_ > 0 ) {
            for( const std::unique_ptr<twPlugin> &p : instances_ )
                if( p ) p->prepare( (std::uint32_t)preparedRate_,
                                    (std::uint32_t)kChunkFrames );
            cacheEffectLatency_nolock();
        }
        resetInstances_nolock();
        haveLastEnd_ = false;
        haveFrozenRun_ = false;   // QBX-439: the run is gone with it
    }

    // THE ROUTED MASK IS STATE (55 D7): the insert's pages were rendered with
    // the old set of side-page buses, so they are stale from the first frame.
    bumpParamEpoch_nolock();
}

std::uint32_t twPluginSlotProcessor::routedOutBuses() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return routedMask_;
}

std::vector<twAuxBusSlice> twPluginSlotProcessor::auxLayout() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return auxLayout_;
}

bool twPluginSlotProcessor::auxRoutable_nolock() const
{
    switch( mode_ ) {
    case twPluginSlotMode::Direct:
    case twPluginSlotMode::MonoFold:
    case twPluginSlotMode::DirectGen:
    case twPluginSlotMode::MonoSpread:
    case twPluginSlotMode::GenFold:
    case twPluginSlotMode::WideGen:
        return !instances_.empty() && state_ == twPluginSlotState::Active;
    default:
        return false;
    }
}

void twPluginSlotProcessor::computeAuxLayout_nolock()
{
    auxLayout_.clear();
    auxChannels_ = 0;
    appliedMask_ = 0;
    if( routedMask_ == 0 ) return;
    if( !auxRoutable_nolock() ) {
        if( !loggedAuxUnroutable_ ) {
            loggedAuxUnroutable_ = true;
            TW_LOGW( "plugins", "[slot] aux output buses 0x%x are routed, but this slot "
                     "cannot route them (mode %d, state %d): only a single-instance "
                     "mapping of a present plugin has 'the plugin's bus b' (proposal 55 "
                     "D9). Its returns stay silent until it can.",
                     (unsigned)routedMask_, (int)mode_, (int)state_ );
        }
        return;
    }
    const twPlugin   *p  = instances_[0].get();
    const std::size_t nb = std::min<std::size_t>( p->audioOutBusCount(), 32 );
    std::uint32_t     off = 0;
    for( std::size_t b = 1; b < nb; ++b ) {
        if( !( routedMask_ & ( 1u << b ) ) ) continue;
        const std::uint16_t ch = p->audioOutBus( b ).channels;
        if( ch == 0 ) continue;
        twAuxBusSlice sl;
        sl.bus      = (std::uint16_t)b;
        sl.offset   = (std::uint16_t)off;
        sl.channels = ch;
        auxLayout_.push_back( sl );
        appliedMask_ |= ( 1u << b );
        off += ch;
    }
    auxChannels_ = (std::uint16_t)off;
    busArr_.assign( nb, nullptr );
    auxChunk_.assign( (std::size_t)auxChannels_, nullptr );
}

float *const *const *twPluginSlotProcessor::busArrayForChunk_nolock( float *const *mainBus,
                                                                     length_t off,
                                                                     bool withAux )
{
    for( float *const *&b : busArr_ ) b = nullptr;
    if( busArr_.empty() ) busArr_.assign( 1, nullptr );
    busArr_[0] = mainBus;
    if( withAux && auxBase_ ) {
        for( std::size_t c = 0; c < auxChunk_.size(); ++c )
            auxChunk_[c] = auxBase_[c] + off;
        for( const twAuxBusSlice &sl : auxLayout_ )
            if( sl.bus < busArr_.size() ) busArr_[sl.bus] = auxChunk_.data() + sl.offset;
    }
    return busArr_.data();
}

// --------------------------------------------------- the sidechain key (M3)

const char *twKeyMappingName( twKeyMapping m )
{
    switch( m ) {
    case twKeyMapping::None:       return "none";
    case twKeyMapping::Copy:       return "copy";
    case twKeyMapping::Mean:       return "mean";
    case twKeyMapping::Duplicate:  return "duplicate";
    case twKeyMapping::Refused:    return "refused";
    case twKeyMapping::Unroutable: return "unroutable";
    }
    return "?";
}

void twPluginSlotProcessor::setKeyChannels( idx_t keyChannels )
{
    if( keyChannels < 0 ) keyChannels = 0;
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( keyChannels == keyChannels_ ) return;
    keyChannels_      = keyChannels;
    loggedKeyRefused_ = false;

    // What the plugin is told is whether the key is APPLIED (a defined D4 row
    // on a single-instance mapping of a present plugin), exactly as the
    // routed mask tells it only the buses the slot renders (inv. 60).
    const std::uint32_t before = appliedInMask_;
    computeKeyLayout_nolock();
    if( appliedInMask_ != before ) {
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            if( p ) p->setRoutedInBuses( appliedInMask_ );
        // VST3 may activate an input bus only while inactive: re-prepare, as a
        // routed-mask change does. The DSP does not continue across it -- and
        // that has to be SAID with a reset(): a prepare() at an unchanged
        // rate is a no-op in CLAP, and haveLastEnd_ = false alone resets
        // nothing on the effect path, so a key-held gate would otherwise carry
        // its last state into the first frames rendered without the key.
        if( preparedRate_ > 0 ) {
            for( const std::unique_ptr<twPlugin> &p : instances_ )
                if( p ) p->prepare( (std::uint32_t)preparedRate_,
                                    (std::uint32_t)kChunkFrames );
            cacheEffectLatency_nolock();
        }
        resetInstances_nolock();
        haveLastEnd_ = false;
        haveFrozenRun_ = false;   // QBX-439: the run is gone with it
    }

    // THE KEY IS STATE: the insert's pages were rendered with another key
    // (or none), so they are stale from the first frame.
    bumpParamEpoch_nolock();
}

idx_t twPluginSlotProcessor::keyChannels() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return keyChannels_;
}

twKeyMapping twPluginSlotProcessor::keyMapping() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return keyMapping_;
}

std::string twPluginSlotProcessor::describeKey() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return "keyChannels=" + std::to_string( (long long)keyChannels_ ) +
           "|busChannels=" + std::to_string( (unsigned)keyBusChannels_ ) +
           "|mapping=" + twKeyMappingName( keyMapping_ );
}

void twPluginSlotProcessor::computeKeyLayout_nolock()
{
    keyMapping_     = twKeyMapping::None;
    keyBusChannels_ = 0;
    appliedInMask_  = 0;
    if( keyChannels_ <= 0 ) return;

    if( !auxRoutable_nolock() ) {
        // 55 D9: on DualMono "the plugin's sidechain" has N candidates, and a
        // Transparent / Unsupported / Missing slot has no plugin to feed. The
        // key is kept and comes back with the plugin.
        keyMapping_ = twKeyMapping::Unroutable;
        if( !loggedKeyRefused_ ) {
            loggedKeyRefused_ = true;
            TW_LOGW( "plugins", "[slot] a %d-channel key is wired, but this slot cannot "
                     "feed it (mode %d, state %d): only a single-instance mapping of a "
                     "present plugin has 'the plugin's sidechain' (proposal 55 D9). The "
                     "key is silent until it can.",
                     (int)keyChannels_, (int)mode_, (int)state_ );
        }
        return;
    }

    const twPlugin   *p  = instances_[0].get();
    const std::size_t nb = std::min<std::size_t>( p->audioInBusCount(), 32 );
    const idx_t       S  = nb > 1 ? (idx_t)p->audioInBus( 1 ).channels : 0;
    const idx_t       C  = keyChannels_;
    keyBusChannels_ = (std::uint16_t)S;

    // Proposal 55 D4, the key rows -- and nothing else: "anything else is
    // refused", never guessed per page.
    if( S <= 0 )                   keyMapping_ = twKeyMapping::Refused;
    else if( S == C )              keyMapping_ = twKeyMapping::Copy;
    else if( S == 1 && C > 1 )     keyMapping_ = twKeyMapping::Mean;
    else if( S == 2 && C == 1 )    keyMapping_ = twKeyMapping::Duplicate;
    else                           keyMapping_ = twKeyMapping::Refused;

    if( keyMapping_ == twKeyMapping::Refused ) {
        if( !loggedKeyRefused_ ) {
            loggedKeyRefused_ = true;
            if( S <= 0 )
                TW_LOGW( "plugins", "[slot] a %d-channel key is wired, but the plugin has "
                         "no sidechain input bus; the key is ignored (proposal 55 D4)",
                         (int)C );
            else
                TW_LOGW( "plugins", "[slot] a %d-channel key into a %d-channel sidechain "
                         "bus has no mapping (proposal 55 D4); the key is SILENT",
                         (int)C, (int)S );
        }
        return;
    }

    appliedInMask_ = 1u << 1;
    inBusArr_.assign( nb, nullptr );
    keyChunk_.assign( (std::size_t)S, nullptr );
    // The Mean row's output and the silent key, one chunk per bus channel.
    // Sized here, on the UI thread, so the render allocates nothing.
    keyMapped_.assign( (std::size_t)S, std::vector<sample_t>( (std::size_t)kChunkFrames, 0.0f ) );
}

const float *const *const *twPluginSlotProcessor::inBusArrayForChunk_nolock(
    const float *const *mainIn, length_t off, length_t n )
{
    for( const float *const *&b : inBusArr_ ) b = nullptr;
    if( inBusArr_.empty() ) inBusArr_.assign( 1, nullptr );
    inBusArr_[0] = mainIn;
    if( inBusArr_.size() < 2 ) return inBusArr_.data();

    const std::size_t S = keyChunk_.size();
    const sample_t *const *k = keyIn_;
    if( !k ) {
        // No key in hand (the legacy pull, a pre-roll, a key gathered under
        // another width): the sidechain hears silence, never stale samples.
        for( std::size_t s = 0; s < S; ++s ) {
            std::fill( keyMapped_[s].begin(), keyMapped_[s].begin() + n, 0.0f );
            keyChunk_[s] = keyMapped_[s].data();
        }
    } else {
        switch( keyMapping_ ) {
        case twKeyMapping::Copy:
            for( std::size_t s = 0; s < S; ++s ) keyChunk_[s] = k[s] + off;
            break;
        case twKeyMapping::Duplicate:
            for( std::size_t s = 0; s < S; ++s ) keyChunk_[s] = k[0] + off;
            break;
        case twKeyMapping::Mean: {
            const idx_t C   = keyChannels_;
            sample_t   *dst = keyMapped_[0].data();
            for( length_t i = 0; i < n; ++i ) {
                sample_t sum = 0.0f;
                for( idx_t c = 0; c < C; ++c ) sum += k[c][off + i];
                dst[i] = sum / (sample_t)C;
            }
            keyChunk_[0] = dst;
            break;
        }
        default:
            for( std::size_t s = 0; s < S; ++s ) {
                std::fill( keyMapped_[s].begin(), keyMapped_[s].begin() + n, 0.0f );
                keyChunk_[s] = keyMapped_[s].data();
            }
            break;
        }
    }
    inBusArr_[1] = keyChunk_.data();
    return inBusArr_.data();
}

// --- automation (proposal 37 P5, design D5) ---------------------------------

void twPluginSlotProcessor::setParamCurves(
    std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > curves )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( paramCurves_ == curves ) return;
    paramCurves_ = std::move( curves );

    // Sized HERE, on the UI thread, so the render path never allocates: the
    // effect path needs a sink and a chunk list the moment a curve exists.
    if( !paramCurves_.empty() ) {
        if( autoEvents_.capacity() < twEventLimits::kMaxEventsPerBlock )
            autoEvents_.reserve( twEventLimits::kMaxEventsPerBlock );
        if( chunkEvents_.capacity() < twEventLimits::kMaxEventsPerBlock )
            chunkEvents_.reserve( twEventLimits::kMaxEventsPerBlock );
        if( outEvents_.size() < twEventLimits::kMaxEventsPerBlock )
            outEvents_.resize( twEventLimits::kMaxEventsPerBlock );
        if( outArena_.size() < twEventLimits::kMaxPayloadBytes )
            outArena_.resize( twEventLimits::kMaxPayloadBytes );
    }

    automationEpoch_.fetch_add( 1, std::memory_order_acq_rel );
    // THE EPOCH IS THE HASH: without this the insert serves the pages it froze
    // against the old curve and the edit is inaudible (plugins inv. 15).
    bumpParamEpoch_nolock();
}

bool twPluginSlotProcessor::hasParamCurves() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return !paramCurves_.empty();
}

// Caller holds mutex_. One sorted, non-decreasing list of ParamValue events for
// [chunkStart, chunkStart + n), times relative to chunkStart.
void twPluginSlotProcessor::buildAutomationChunk_nolock( offset_t chunkStart,
                                                         length_t n )
{
    autoEvents_.clear();
    if( paramCurves_.empty() || n <= 0 ) return;

    for( const auto &kv : paramCurves_ ) {
        const twAutomationCurve *c = kv.second.get();
        if( !c || c->empty() ) continue;
        const std::uint32_t id = kv.first;

        auto pushEv = [&]( std::int64_t t, double v ) {
            if( autoEvents_.size() >= (std::size_t) twEventLimits::kMaxEventsPerBlock )
                return;
            twEvent e;
            e.time    = t;
            e.kind    = twEventKind::ParamValue;
            e.paramId = id;
            e.value   = v;
            autoEvents_.push_back( e );
        };

        // THE CHASE. A page is frozen out of order and by any worker, so the
        // plugin's own parameter state at the start of this chunk is unknown by
        // construction — it is stated, never assumed.
        double last = c->valueAt( chunkStart );
        pushEv( 0, last );

        const std::vector<twCurvePoint> &pts = c->points();
        std::size_t bi = 0;
        while( bi < pts.size() && pts[bi].frame <= chunkStart ) ++bi;

        length_t nextRamp = kAutoRampFrames;
        const offset_t kNone = std::numeric_limits<offset_t>::max();
        for( ;; ) {
            const offset_t bf = ( bi < pts.size() && pts[bi].frame < chunkStart + n )
                                    ? pts[bi].frame : kNone;
            const offset_t rf = ( nextRamp < n ) ? ( chunkStart + nextRamp ) : kNone;
            if( bf == kNone && rf == kNone ) break;
            const offset_t f = std::min( bf, rf );
            const double   v = c->valueAt( f );
            // A flat or STEP stretch says nothing new; skipping it is what
            // keeps a step lane at two events per chunk.
            if( v != last ) {
                pushEv( f - chunkStart, v );
                last = v;
            }
            if( f == bf ) ++bi;
            if( f == rf ) nextRamp += kAutoRampFrames;
        }
    }

    // CLAP and VST3 both require a non-decreasing list, and several lanes
    // interleave. stable_sort so two parameters landing on one frame keep the
    // order their ids gave them.
    std::stable_sort( autoEvents_.begin(), autoEvents_.end(),
                      []( const twEvent &a, const twEvent &b ) {
                          return a.time < b.time;
                      } );
}

// --------------------------------------------- the instrument slot (P3b)

bool twPluginSlotProcessor::isGenerator() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::IsGenerator ) );
    return isGenerator_;
}

void twPluginSlotProcessor::setEventSource( std::shared_ptr<const twEventSource> source )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( events_ == source ) return;
    events_ = std::move( source );
    // What the generator produces just changed at every position, so the pages
    // that baked in the old feed have to stop being served. (Swapping the FEED
    // is rare - it happens when the slot is created or the track's chain is
    // rebuilt; a change to what the feed CONTAINS travels the model's own
    // invalidation walk instead.)
    if( isGenerator_ ) {
        haveLastEnd_ = false;
        haveFrozenRun_ = false;   // QBX-439: the run is gone with it
        bumpParamEpoch_nolock();
    }
}

bool twPluginSlotProcessor::hasEventSource() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return events_ != nullptr;
}

void twPluginSlotProcessor::setTempoMap( const twTempoMap &map, bool valid )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( tempoValid_ == valid && tempo_ == map ) return;
    tempo_      = map;
    tempoValid_ = valid;
    // The transport is an INPUT to the plugin (a tempo-synced arpeggiator reads
    // it), so a tempo edit can change what a page contains.
    if( isGenerator_ ) bumpParamEpoch_nolock();
}

std::uint32_t twPluginSlotProcessor::tailFrames() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    std::uint32_t t = 0;
    for( const std::unique_ptr<twPlugin> &p : instances_ )
        if( p ) t = std::max( t, p->tailFrames() );
    return t;
}

// An epoch bump does NOT clear this: only a rebuild, a rate change and THIS do
// (design D4). A render whose first page starts exactly where the previous run
// stopped would otherwise continue that run's voices instead of chasing them,
// which is the determinism hole the P3c run barrier closes by calling here.
void twPluginSlotProcessor::forgetContinuity()
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Forget ) );
    haveLastEnd_ = false;
    haveFrozenRun_ = false;   // QBX-439: the run is gone with it
}

// ------------------------------------------------------------ live ownership
//
// Proposal 21 L1a, design D2/D4. Everything below is flag-gated on liveOwned_
// and therefore INERT for every caller that has not handed this processor to a
// LiveGraphPump - which is what keeps the frozen path byte-identical.

namespace {
// Process-wide, exactly like twRtThreadGuard's: the counter is what
// `assert-render-policy` bounds at exit, and a per-processor number would tell
// a suite nothing about the run.
std::atomic<std::uint64_t> g_liveOwnedRefusals{ 0 };
// QBX-454 (plugins inv. 71): renders by a LIVE thread of a processor that is
// NOT live-owned - the pump (or its tail worker) rendering what the freeze
// path may be rendering too. The hand-back's old tail did exactly that.
std::atomic<std::uint64_t> g_liveReleasedRenders{ 0 };
// QBX-442 (plugins inv. 72): live latent effects refilled from the pump's
// history of their input at a fresh run.
std::atomic<std::uint64_t> g_liveRefills{ 0 };
// QBX-476 (plugins inv. 73): frozen renders handed back to their caller to
// gather a pre-roll their run's reset (a restart) made necessary after it
// was asked.
std::atomic<std::uint64_t> g_preRollRetries{ 0 };
// QBX-476 (plugins inv. 73 (c)): restarts honoured, every slot - the live
// pump's chain pre-roll reads it before and after, and runs again across one.
std::atomic<std::uint64_t> g_restartsHonoured{ 0 };
}  // namespace

std::uint64_t twPluginSlotProcessor::restartsHonoured()
{
    return g_restartsHonoured.load( std::memory_order_acquire );
}

std::uint64_t twPluginSlotProcessor::liveRefills()
{
    return g_liveRefills.load( std::memory_order_relaxed );
}

std::uint64_t twPluginSlotProcessor::preRollRetries()
{
    return g_preRollRetries.load( std::memory_order_relaxed );
}

std::uint64_t twPluginSlotProcessor::liveOwnedRefusals()
{
    return g_liveOwnedRefusals.load( std::memory_order_relaxed );
}

std::uint64_t twPluginSlotProcessor::liveReleasedRenders()
{
    return g_liveReleasedRenders.load( std::memory_order_relaxed );
}

void twPluginSlotProcessor::resetLiveOwnedCounters()
{
    g_liveOwnedRefusals.store( 0, std::memory_order_relaxed );
    g_liveReleasedRenders.store( 0, std::memory_order_relaxed );
    g_liveRefills.store( 0, std::memory_order_relaxed );
}

void twPluginSlotProcessor::setLiveOwned( bool owned )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( liveOwned_ == owned ) return;
    liveOwned_ = owned;
    liveOwnedFlag_.store( owned, std::memory_order_release );
    // Handing the slot over (or back) is a discontinuity by definition: the two
    // owners render different position streams. The FIRST block of the new
    // owner is then one reposition, which is exactly what design D4 asks for.
    haveLastEnd_ = false;
    haveFrozenRun_ = false;   // QBX-439: the run is gone with it
    if( !owned ) {
        // Ownership ends, the live source goes with it - never the feed, which
        // the app owns and re-applies on its own schedule.
        liveEvents_.reset();
        liveTx_ = twLiveTransport{};
    }
}

void twPluginSlotProcessor::setLiveEventSource( std::shared_ptr<const twEventSource> source )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    liveEvents_ = std::move( source );
}

bool twPluginSlotProcessor::hasLiveEventSource() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return (bool) liveEvents_;
}

void twPluginSlotProcessor::setLiveTransport( const twLiveTransport &tx )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Transport ) );
    liveTx_ = tx;
}

twLiveTransport twPluginSlotProcessor::liveTransport() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return liveTx_;
}

void twPluginSlotProcessor::buildAutomationForChunk_nolock( offset_t chunkStart,
                                                            length_t n )
{
    if( liveOwned_ && liveTx_.holdAutomationAt >= 0 ) {
        // THE HOLD (design D2). A one-frame build emits the CHASE and nothing
        // else - one ParamValue per lane, at offset 0, carrying the value under
        // the stopped playhead. No breakpoint and no ramp point can land inside
        // a one-frame window, so the chunk is constant by construction and no
        // `setParamCurves` change is needed to express "held".
        buildAutomationChunk_nolock( liveTx_.holdAutomationAt, 1 );
        return;
    }
    // D10 (M4): the material's position, P - Lin. autoLag_ is 0 outside a
    // frozen insert's render behind latency.
    buildAutomationChunk_nolock( chunkStart - autoLag_, n );
}

void twPluginSlotProcessor::mergeLiveBlock_nolock( twEventBlock &dst,
                                                   const twEventBlock &src ) const
{
    // The chase FIRST, folded in live-source order through the SAME
    // twEventState::mergeOver twEventMerge uses: a controller both sources
    // wrote resolves to the live one (it is the thing the performer is holding
    // right now), and the held notes concatenate. Only the appended notes are
    // namespaced.
    const std::size_t base = dst.chase.notes.size();
    dst.chase.mergeOver( src.chase );
    for( std::size_t i = base; i < dst.chase.notes.size(); ++i )
        dst.chase.notes[i].noteId =
            twNamespaceNoteId( dst.chase.notes[i].noteId, kLiveNoteIdSource );
    dst.chase.sortNotes();

    for( const twEvent &e : src.events ) {
        twEvent ev = e;
        ev.noteId  = twNamespaceNoteId( e.noteId, kLiveNoteIdSource );
        if( e.payloadSize ) {
            const std::uint8_t *pl = src.payload( e );
            ev.payloadOffset = pl ? dst.addPayload( pl, e.payloadSize ) : 0;
            ev.payloadSize   = pl ? e.payloadSize : 0;
        }
        dst.events.push_back( ev );
    }
    dst.sortEvents();
}

// Caller must hold mutex_. The insert's frozen pages bake in what process()
// produced, so an edit that changes process() has to stale them or it is
// inaudible. twComponent::bumpContentEpoch() is a lock-free atomic increment, so
// calling it under mutex_ introduces no lock ordering.
void twPluginSlotProcessor::bumpParamEpoch_nolock()
{
    if( std::shared_ptr<twPluginInsert> t = tap_.lock() )
        t->bumpContentEpoch();
}

twPlugin *twPluginSlotProcessor::plugin() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return instances_.empty() ? nullptr : instances_[0].get();
}

std::vector<twPlugin *> twPluginSlotProcessor::plugins() const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    std::vector<twPlugin *> out;
    out.reserve( instances_.size() );
    for( const std::unique_ptr<twPlugin> &p : instances_ )
        if( p ) out.push_back( p.get() );
    return out;
}

// --------------------------------------------------------------- the policy

// Caller must hold mutex_. Derives the channel-mismatch mapping of proposal 08
// §Layer 3 and materializes exactly the instances it needs.
//
// PROPOSAL 36 B4 CHANGED THE NUMBER, NOT THE POLICY. nBuses_ became nChannels_
// — the width of the page the insert is handed rather than the count of
// parallel mono components a track was built from — and every branch below is
// otherwise the one proposal 08 settled. A user must not be able to hear this
// milestone through a mismatched plugin.
void twPluginSlotProcessor::rebuild_nolock()
{
    instances_.clear();
    instancesClean_ = false;   // QBX-476: new instances were never reset by us
    auxLayout_.clear();
    auxChannels_  = 0;
    appliedMask_  = 0;
    appliedInMask_ = 0;
    keyMapping_   = twKeyMapping::None;
    keyBusChannels_ = 0;
    preparedRate_ = 0;
    mode_         = twPluginSlotMode::Transparent;
    state_        = twPluginSlotState::Active;
    haveLastEnd_  = false;
    haveFrozenRun_ = false;   // QBX-439: the run is gone with it
    isGenerator_  = false;
    latency_.store( 0, std::memory_order_release );
    effectLatency_.store( 0, std::memory_order_release );
    bumpParamEpoch_nolock();

    if( nChannels_ <= 0 ) return;

    // No backend, no module, or a refused descriptor: SUBSTITUTE the placeholder
    // (proposal 08 M4) rather than leaving the slot instance-less. The
    // placeholder reports the descriptor's DECLARED layout, so the mapping, the
    // instance count and the prepare() bookkeeping are the ones the real plugin
    // will get once it is installed — the slot is transparent, but it is not a
    // differently-shaped graph. `substituted` is what turns into the persisted
    // Missing state below.
    bool substituted = false;
    auto makeInstance = [this, &substituted]() -> std::unique_ptr<twPlugin> {
        std::unique_ptr<twPlugin> p = factory_ ? factory_() : nullptr;
        if( !p ) {
            p = createNullPlugin( declaredIo_ );
            substituted = true;
        }
        return p;
    };

    // One instance is created FIRST so the mapping is decided against the
    // plugin's own reported layout, not against a descriptor that a stale
    // project file or an out-of-date scan cache may disagree with.
    std::unique_ptr<twPlugin> first = makeInstance();
    if( substituted ) {
        TW_LOGW( "plugins", "[slot] could not instantiate the plugin (declared %u in / "
                 "%u out); the slot runs the transparent placeholder and is MISSING",
                 (unsigned)declaredIo_.audioInputs, (unsigned)declaredIo_.audioOutputs );
    }

    const twPluginIoLayout io = first->ioLayout();
    const idx_t nIn  = (idx_t)io.audioInputs;
    const idx_t nOut = (idx_t)io.audioOutputs;

    if( nIn == 0 && nOut > 0 ) {
        // THE GENERATOR ROWS (proposal 37 P3b, design 4.3). A 0-input plugin
        // used to fall straight through to Unsupported, which is why an
        // instrument was inaudible rather than merely unsupported.
        //
        // The plugin's audio INPUT is not consumed here - it is the track's own
        // clip material, which the host SUMS onto the generator's output
        // (runGenerator_nolock). That is what keeps an audio clip on an
        // instrument track audible (D3) and what makes "instrument present, no
        // notes" byte-identical to no instrument at all.
        isGenerator_ = true;
        if( nOut == nChannels_ ) {
            mode_ = twPluginSlotMode::DirectGen;
        } else if( nOut == 1 ) {
            // One voice, every channel - centre-panned until a clip carries a
            // pan and the sink is wide (proposal 36 B5).
            mode_ = twPluginSlotMode::MonoSpread;
        } else if( nOut == 2 && nChannels_ == 1 ) {
            mode_ = twPluginSlotMode::GenFold;
        } else if( nOut > nChannels_ ) {
            // Outs 0..C-1 land in the page; the surplus goes into the slot's own
            // buffer, which is where 5.4's aux taps will read it (P9).
            mode_ = twPluginSlotMode::WideGen;
        } else {
            // A generator NARROWER than the page but not mono (0 -> 2 on a
            // 4-channel page): no defined spread, so refuse rather than guess.
            isGenerator_ = false;
        }
        if( isGenerator_ ) {
            instances_.push_back( std::move( first ) );
        }
    }

    if( isGenerator_ ) {
        // The mapping is settled by the generator block above; the effect rows
        // below all assume the plugin CONSUMES its input and would mis-shape a
        // 0-in plugin. (A 0-in plugin whose width has no defined spread left
        // isGenerator_ false and falls through to Unsupported, which is the
        // honest answer and is what proposal 08 always did with it.)
    } else if( nIn == nChannels_ && nOut == nChannels_ ) {
        // N -> N: the normal case (2->2 on a stereo track, 1->1 on a mono one).
        mode_ = twPluginSlotMode::Direct;
        instances_.push_back( std::move( first ) );
    } else if( nIn == 1 && nOut == 1 && nChannels_ > 1 ) {
        // Dual-mono: run the plugin independently per channel (L->L, R->R). The
        // image survives; channel-linked internal state is NOT shared, which is
        // correct for EQ/filter/distortion and is why this needs N instances —
        // and therefore a factory rather than a single instance.
        mode_ = twPluginSlotMode::DualMono;
        instances_.push_back( std::move( first ) );
        for( idx_t b = 1; b < nChannels_; ++b ) {
            // makeInstance() never returns null (it falls back to the
            // placeholder), so a PARTIAL dual-mono chain — which used to silence
            // whole channels — is no longer reachable. A factory that produces
            // one real instance and then fails marks the whole slot Missing.
            instances_.push_back( makeInstance() );
        }
    } else if( nIn == 2 && nOut == 2 && nChannels_ == 1 ) {
        // A stereo plugin on a mono wire: feed the one input to both plugin
        // inputs and average the two outputs back down.
        mode_ = twPluginSlotMode::MonoFold;
        instances_.push_back( std::move( first ) );
    } else {
        // >2 channels, or asymmetric in != out: no auto-mix. Until a routing
        // matrix exists, guessing would be worse than being transparent.
        mode_  = twPluginSlotMode::Transparent;
        // Missing WINS over Unsupported: a substituted placeholder's layout is
        // whatever the saved descriptor claimed, so "the plugin is not here" is
        // both the cause and the actionable report — and it is what M5's Reload
        // affordance keys on.
        state_ = substituted ? twPluginSlotState::Missing
                             : twPluginSlotState::Unsupported;
        if( !loggedUnsupported_ ) {
            loggedUnsupported_ = true;
            TW_LOGW( "plugins", "[slot] no defined mapping for a %d-in / %d-out plugin on "
                     "%d channel(s) (proposal 08 §Layer 3); the slot is UNSUPPORTED and "
                     "loads transparent", (int)nIn, (int)nOut, (int)nChannels_ );
        }
        computeKeyLayout_nolock();   // a kept key reports itself unroutable
        return;
    }

    if( substituted ) state_ = twPluginSlotState::Missing;

    // A rebuilt slot keeps its routing (proposal 55 M1): the new instances
    // learn the mask BEFORE their first prepare(), which is where a format
    // activates its buses. Not called at all when nothing is routed, so an
    // unrouted slot makes exactly the calls it made before.
    computeAuxLayout_nolock();
    if( appliedMask_ != 0 )
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            p->setRoutedOutBuses( appliedMask_ );
    // ...and its key (proposal 55 M3), on the same terms.
    computeKeyLayout_nolock();
    if( appliedInMask_ != 0 )
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            p->setRoutedInBuses( appliedInMask_ );

    // prepare() is reached from setChannelCount(), i.e. from the UI thread —
    // which is where CLAP says activate() belongs.
    const int rate = env_.getSRate();
    if( rate > 0 ) {
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            p->prepare( (std::uint32_t)rate, (std::uint32_t)kChunkFrames );
        preparedRate_ = rate;
    }
    cacheEffectLatency_nolock();
}

// QBX-400. Read where the instances were just (re-)prepared, which is the UI
// thread for every caller but the project rate change in render() (the debt
// recorded there for prepare() itself). Never on a render: CLAP's latency.get
// is [main-thread] and wants an activated plugin, which prepare() just made.
//
// Proposal 60 M3 (§3.2): latency_ is THE slot's latency, an instrument's
// included. The effect pre-roll's copy stays 0 for an instrument, whose own
// pre-roll design D4 sizes.
void twPluginSlotProcessor::cacheEffectLatency_nolock()
{
    const std::uint32_t lat = queryLatency_nolock();
    latency_.store( lat, std::memory_order_release );
    effectLatency_.store( isGenerator_ ? 0u : lat, std::memory_order_release );
}

std::uint32_t twPluginSlotProcessor::queryLatency_nolock() const
{
    std::uint32_t lat = 0;
    if( mode_ != twPluginSlotMode::Transparent )
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            if( p ) lat = std::max( lat, p->reportedLatency() );
    return lat;
}

// ------------------------------------------- runtime latency changes (D7, M3)
//
// TWO REQUESTS, TWO ANSWERS (the author's ruling, 2026-12-10, convention
// clap-request-restart-honoured-echoes-ignored; see LatencyRead in the header).
//
// A LOOK compares FIRST (trap T1): an iPlug2 plugin asks to be looked at on
// every reset whether or not its latency moved, and a page frozen out of order
// resets it; anything done on the strength of such a request alone re-arms
// the livelock plugins inv. 53 describes. So it buys a read, and the read
// changes nothing unless the number differs from the cache.
//
// An external RESTART request is honoured BEFORE the read: CLAP's latency rule
// lets a plugin change its latency only while deactivated, so a spec-following
// plugin reports its new value only after the restart it asked for. The cost
// the author accepted: one restart per reset-triggered re-report.
//
// Either way the restart is: the format's restart, a reset and forgotten
// continuity -- the reconfiguration rule setRoutedOutBuses() follows -- and a
// read the cache takes. Requests raised during it (CLAP changed() inside
// activate(), a request_restart from the activation or the reset) are ECHOES
// of our own restart and are drained unanswered, so they cannot loop. NO page
// is staled and no epoch moves: M3 changes the cache and the badge only
// (proposal 60 §8).
std::uint32_t twPluginSlotProcessor::takeRequests_nolock()
{
    std::uint32_t asked = twPlugin::kRestartRequestNone;
    for( const std::unique_ptr<twPlugin> &p : instances_ )   // drain EVERY instance
        if( p ) asked |= p->takeRestartRequest();
    return asked;
}

void twPluginSlotProcessor::rereadLatency_nolock( LatencyRead &r, bool restartFirst )
{
    r.before     = latency_.load( std::memory_order_acquire );
    r.paramCount = ( !instances_.empty() && instances_[0] ) ? instances_[0]->paramCount() : 0;
    const bool restart = restartFirst || queryLatency_nolock() != r.before;
    if( restart ) {
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            if( p ) p->restart();
        resetInstances_nolock();
        haveLastEnd_ = false;
        haveFrozenRun_ = false;   // QBX-439: the run is gone with it
        cacheEffectLatency_nolock();
        (void)takeRequests_nolock();   // the echoes of OUR restart
        r.restarted = true;
        g_restartsHonoured.fetch_add( 1, std::memory_order_acq_rel );   // QBX-476
    }
    r.now     = latency_.load( std::memory_order_acquire );
    r.changed = r.now != r.before;
}

twPluginSlotProcessor::LatencyRead twPluginSlotProcessor::pollLatency( bool force )
{
    LatencyRead r;
    // try_lock, never lock: render() holds mutex_ for a whole page, and the
    // main thread must not wait for one at the poll's rate. A request left
    // undrained is still there next tick.
    std::unique_lock<std::mutex> lock( mutex_, std::try_to_lock );
    if( !lock.owns_lock() ) {
        r.contended = true;
        return r;
    }
    const std::uint32_t asked = takeRequests_nolock();
    r.external  = ( asked & twPlugin::kRestartRequestRestart ) != 0;
    r.requested = asked != twPlugin::kRestartRequestNone || force;
    if( !r.requested ) {
        r.before = r.now = latency_.load( std::memory_order_acquire );
        return r;
    }
    rereadLatency_nolock( r, r.external );
    return r;
}

twPluginSlotProcessor::LatencyRead twPluginSlotProcessor::settleAfterHostEdit()
{
    LatencyRead r;
    std::unique_lock<std::mutex> lock( mutex_, std::try_to_lock );
    if( !lock.owns_lock() ) {
        // A render holds the processor. Flush through the format's own lock,
        // and wait for the render only if an instance now asks to be looked
        // at; otherwise there is nothing to answer.
        bool asked = false;
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            if( p ) { p->flushParamEdits(); asked = asked || p->restartRequestPending(); }
        if( !asked ) {
            r.before = r.now = latency_.load( std::memory_order_acquire );
            return r;
        }
        lock.lock();
    } else {
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            if( p ) p->flushParamEdits();
    }
    const std::uint32_t asked = takeRequests_nolock();
    r.external  = ( asked & twPlugin::kRestartRequestRestart ) != 0;
    r.requested = asked != twPlugin::kRestartRequestNone;
    if( !r.requested ) {
        r.before = r.now = latency_.load( std::memory_order_acquire );
        return r;
    }
    rereadLatency_nolock( r, r.external );
    return r;
}

twPluginSlotProcessor::LatencyRead twPluginSlotProcessor::rereadLatency()
{
    LatencyRead r;
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    // A request outstanding now is answered by THIS read: a look is, and a
    // restart the state load made an instance ask for is honoured here.
    const std::uint32_t asked = takeRequests_nolock();
    r.external  = ( asked & twPlugin::kRestartRequestRestart ) != 0;
    r.requested = true;
    rereadLatency_nolock( r, r.external );
    return r;
}

// ----------------------------------------------------------------- scratch

// Caller must hold mutex_. The per-channel gather/result buffers used to live
// here (busIn_/busOut_, one page each per bus); B4 moved them to the caller,
// which now hands in its upstream page's channels and its own page's channels
// directly. What is left is the MonoFold fold-down pair — one CHUNK each,
// because the fold happens inside the chunk loop — and the pointer arrays
// process() is handed.
void twPluginSlotProcessor::ensureScratch_nolock()
{
    if( mode_ == twPluginSlotMode::MonoFold ) {
        if( foldOut_.size() != 2 ) foldOut_.resize( 2 );
        for( std::vector<sample_t> &b : foldOut_ )
            if( b.size() < (std::size_t)kChunkFrames ) b.resize( (std::size_t)kChunkFrames );
    }

    const std::size_t nIn  = instances_.empty() ? 0
        : (std::size_t)instances_[0]->ioLayout().audioInputs;
    const std::size_t nOut = instances_.empty() ? 0
        : (std::size_t)instances_[0]->ioLayout().audioOutputs;
    if( inPtrs_.size()  < nIn  ) inPtrs_.resize( nIn );
    if( outPtrs_.size() < nOut ) outPtrs_.resize( nOut );
}

void twPluginSlotProcessor::resetInstances()
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    resetInstances_nolock();
    haveLastEnd_ = false;
    haveFrozenRun_ = false;   // QBX-439: the run is gone with it
}

void twPluginSlotProcessor::resetInstances_nolock()
{
    for( const std::unique_ptr<twPlugin> &p : instances_ )
        if( p ) p->reset();
    instancesClean_ = true;
}

// QBX-476 (plugins inv. 73): A RESET OF INSTANCES THAT ARE ALREADY CLEAN IS
// NOT REPEATED. A restart (request_restart honoured) ends in a reset and
// forgets continuity, so the next render starts a fresh run and resets AGAIN
// -- a second reset of a plugin nothing has processed since. An iPlug2-style
// plugin (and tw.test.clap.latency) asks for a restart on EVERY reset, and
// that second reset is outside the restart's echo drain, so it was answered:
// restart -> fresh run -> reset -> request -> restart, once per latency poll,
// for as long as the effect was live (every ~100 ms, the live pump refilling
// it each time), and on the freeze path once more per page run. The fresh
// run's reset is skipped when nothing has run through the instances since
// the last one, which is exactly the state that reset would produce.
void twPluginSlotProcessor::resetInstancesIfUsed_nolock()
{
    if( !instancesClean_ ) resetInstances_nolock();
}

// ------------------------------------------------------------- the DSP core

// Caller must hold mutex_. `in` and `out` are nChannels_ planar buffers of at
// least `len` frames. Chunked to kChunkFrames, advancing through the SAME
// buffers so plugin DSP state carries across chunks exactly as it would across
// callbacks in a live host (CONTRACT invariant 5).
void twPluginSlotProcessor::runChunked_nolock( const sample_t *const *in,
                                               sample_t **out, length_t len,
                                               offset_t startPos, bool positional )
{
    if( len <= 0 || !in || !out ) return;
    instancesClean_ = false;   // QBX-476: the instances now hold this run

    if( mode_ == twPluginSlotMode::Transparent || instances_.empty() ||
        bypass_.load( std::memory_order_acquire ) ) {
        for( idx_t c = 0; c < nChannels_; ++c ) {
            if( in[c] && out[c] ) std::copy( in[c], in[c] + len, out[c] );
        }
        return;
    }

    // AUTOMATION IS AN OPT-IN BRANCH, and deliberately so. With no curve the
    // call below is the LEGACY three-argument process() this path has always
    // made — the same code, not merely an equivalent one — which is what makes
    // every render without a lane byte-identical (P5 AC6). A positionless pull
    // cannot place an event at all, so it takes the scalar path too.
    const bool automate = positional && !paramCurves_.empty();

    for( length_t off = 0; off < len; off += kChunkFrames ) {
        const length_t n = std::min<length_t>( kChunkFrames, len - off );

        twEventList      list;
        twProcessContext ctx;
        if( automate ) {
            buildAutomationForChunk_nolock( startPos + off, n );
            list.events = autoEvents_.empty() ? nullptr : autoEvents_.data();
            list.count  = (std::uint32_t) autoEvents_.size();
            // D10 (QBX-425): the transport position is the MATERIAL's, P - Lin,
            // where the lanes above were evaluated. autoLag_ is 0 outside a
            // frozen insert's render behind latency (inv. 7).
            ctx.position   = (std::int64_t)( startPos + off - autoLag_ );
            // TRUTHFUL SINCE PROPOSAL 21 L1a: still `true` on every freeze path
            // (an offline render IS a moving timeline to a plugin's transport),
            // and the live transport's own answer while live-owned.
            ctx.playing    = ctxPlaying_nolock();
            ctx.validFlags = twCtxPosition;
            autoSink_.setStorage( outEvents_.data(), (std::uint32_t) outEvents_.size(),
                                  outArena_.data(), (std::uint32_t) outArena_.size() );
        }

        switch( mode_ ) {
        case twPluginSlotMode::Direct: {
            for( idx_t c = 0; c < nChannels_; ++c ) {
                inPtrs_[c]  = in[c]  + off;
                outPtrs_[c] = out[c] + off;
            }
            if( appliedInMask_ != 0 ) {
                // KEYED (proposal 55 M3): the bus-aware call, its input bus 1
                // the mapped key. The output side is exactly what the call
                // below would have handed: the full bus array once an aux bus
                // is routed, the main bus alone otherwise.
                twEventOut noSink;
                float *const *const one[1] = { outPtrs_.data() };
                instances_[0]->processBuses(
                    inBusArrayForChunk_nolock( inPtrs_.data(), off, n ),
                    appliedMask_ != 0 ? busArrayForChunk_nolock( outPtrs_.data(), off, true )
                                      : one,
                    (std::uint32_t)n, list, automate ? autoSink_ : noSink, ctx );
            } else if( appliedMask_ != 0 ) {
                // ROUTED AUX (proposal 55 M1): the bus-aware call, with a bus
                // array as long as the plugin's bus list -- the main bus where
                // it always went and each routed aux bus into this chunk of
                // the side page (null on a render with no side page, e.g. the
                // legacy pull). An empty list and an all-invalid context when
                // nothing is automated, which is the event-aware call's
                // spelling of the legacy one.
                twEventOut noSink;
                instances_[0]->process( inPtrs_.data(),
                                        busArrayForChunk_nolock( outPtrs_.data(), off, true ),
                                        (std::uint32_t)n, list,
                                        automate ? autoSink_ : noSink, ctx );
            } else if( automate ) {
                float *const *const buses[1] = { outPtrs_.data() };
                instances_[0]->process( inPtrs_.data(), buses, (std::uint32_t)n,
                                        list, autoSink_, ctx );
            } else {
                instances_[0]->process( inPtrs_.data(), outPtrs_.data(), (std::uint32_t)n );
            }
            break;
        }
        case twPluginSlotMode::DualMono: {
            for( idx_t b = 0; b < nChannels_; ++b ) {
                inPtrs_[0]  = in[b]  + off;
                outPtrs_[0] = out[b] + off;
                if( automate ) {
                    // Every instance gets the SAME list: one lane automates the
                    // slot, not one of its channels.
                    float *const *const buses[1] = { outPtrs_.data() };
                    instances_[b]->process( inPtrs_.data(), buses, (std::uint32_t)n,
                                            list, autoSink_, ctx );
                } else {
                    instances_[b]->process( inPtrs_.data(), outPtrs_.data(),
                                            (std::uint32_t)n );
                }
            }
            break;
        }
        case twPluginSlotMode::MonoFold: {
            // Both plugin inputs read the one channel. Aliasing two const input
            // pointers at one buffer is safe by the twPlugin contract: process()
            // never writes through `in`.
            inPtrs_[0]  = in[0] + off;
            inPtrs_[1]  = in[0] + off;
            outPtrs_[0] = foldOut_[0].data();
            outPtrs_[1] = foldOut_[1].data();
            if( appliedInMask_ != 0 ) {
                twEventOut noSink;
                float *const *const one[1] = { outPtrs_.data() };
                instances_[0]->processBuses(
                    inBusArrayForChunk_nolock( inPtrs_.data(), off, n ),
                    appliedMask_ != 0 ? busArrayForChunk_nolock( outPtrs_.data(), off, true )
                                      : one,
                    (std::uint32_t)n, list, automate ? autoSink_ : noSink, ctx );
            } else if( appliedMask_ != 0 ) {
                twEventOut noSink;
                instances_[0]->process( inPtrs_.data(),
                                        busArrayForChunk_nolock( outPtrs_.data(), off, true ),
                                        (std::uint32_t)n, list,
                                        automate ? autoSink_ : noSink, ctx );
            } else if( automate ) {
                float *const *const buses[1] = { outPtrs_.data() };
                instances_[0]->process( inPtrs_.data(), buses, (std::uint32_t)n,
                                        list, autoSink_, ctx );
            } else {
                instances_[0]->process( inPtrs_.data(), outPtrs_.data(), (std::uint32_t)n );
            }
            sample_t *dst = out[0] + off;
            for( length_t i = 0; i < n; ++i )
                dst[i] = 0.5f * ( outPtrs_[0][i] + outPtrs_[1][i] );
            break;
        }
        case twPluginSlotMode::Transparent:
        default:
            // Transparent is handled above; the GENERATOR rows never reach this
            // loop at all (render() dispatches them to runGenerator_nolock).
            break;
        }
    }
}

namespace {

// THE FEED SPEAKS MIDI, THE ABI SPEAKS [0,1] (proposal 37 P3b).
//
// tw/events is MODEL data and its `value` is in the MIDI domain, because that
// is the domain the model, the piano roll and the MIDI-OUT pump all read it in
// (SMidiSequence stores `add-note velocity='100'` verbatim; SMidiOutPump sends
// clamp7(e.value) straight onto the wire; the piano roll draws value/127). The
// PLUGIN ABI is normalized - twpluginevents.h, and twNativeInstrument's accent
// threshold is 100/127 - because that is what CLAP and VST3 both use.
//
// This function is the ONE place the two meet, and it is here rather than in
// tw/events because a normalized sequence would force the pump to multiply
// back up and would round-trip a project through a lossy scale.
//
// ProgramChange and ParamValue are deliberately untouched: a program is an
// index and a parameter is already in the plugin's own domain (native for
// CLAP/AU, normalized for VST3 - plugins inv. 26).
void twNormalizeForAbi( twEvent &e )
{
    auto clamp01 = []( double v ) { return v < 0.0 ? 0.0 : ( v > 1.0 ? 1.0 : v ); };
    switch( e.kind ) {
    case twEventKind::NoteOn:
    case twEventKind::NoteOff:
    case twEventKind::NoteChoke:
    case twEventKind::PolyPressure:
    case twEventKind::ControlChange:
    case twEventKind::ChannelPressure:
        e.value = clamp01( e.value / 127.0 );
        break;
    case twEventKind::PitchBend: {
        // The pump's domain: -8192 .. +8191, centre 0. The ABI's is -1 .. +1.
        double b = e.value / 8192.0;
        if( b < -1.0 ) b = -1.0;
        if( b >  1.0 ) b =  1.0;
        e.value = b;
        break;
    }
    default:
        break;
    }
}

}  // namespace

// ------------------------------------------------------- the generator core
//
// PROPOSAL 37 P3b. Everything below runs only for an INSTRUMENT slot (design
// 4.3): the plugin has no audio input, produces its output from EVENTS, and the
// host sums the slot's own audio input onto the result.

void twPluginSlotProcessor::ensureGenScratch_nolock( length_t frames )
{
    if( instances_.empty() ) return;
    const std::size_t nOut = (std::size_t)instances_[0]->ioLayout().audioOutputs;
    // At least two, so GenFold always has its pair.
    const std::size_t want = std::max<std::size_t>( nOut, 2 );
    if( genOut_.size() < want ) genOut_.resize( want );
    for( std::vector<sample_t> &b : genOut_ )
        if( b.size() < (std::size_t)frames ) b.resize( (std::size_t)frames );
    if( genPtrs_.size() < nOut ) genPtrs_.resize( nOut );

    if( outEvents_.size() < twEventLimits::kMaxEventsPerBlock )
        outEvents_.resize( twEventLimits::kMaxEventsPerBlock );
    if( outArena_.size() < twEventLimits::kMaxPayloadBytes )
        outArena_.resize( twEventLimits::kMaxPayloadBytes );
    if( chunkEvents_.capacity() < twEventLimits::kMaxEventsPerBlock )
        chunkEvents_.reserve( twEventLimits::kMaxEventsPerBlock );
    // The per-chunk payload arena is RESERVED, not resized: a sysex or a text
    // event would otherwise allocate on the render path the first time one
    // appeared (CONTRACT invariant 2). clear() keeps the capacity.
    if( chunkArena_.capacity() < twEventLimits::kMaxPayloadBytes )
        chunkArena_.reserve( twEventLimits::kMaxPayloadBytes );
    if( chaseEvents_.capacity() < twEventLimits::kMaxEventsPerBlock )
        chaseEvents_.reserve( twEventLimits::kMaxEventsPerBlock );
}

// The chase set, as the events that put a plugin INTO that state. Controllers
// first and the note-ons last: a bend, a program or a sustain that was already
// in force has to be in force again BEFORE the notes it shaped are re-attacked.
// Sustain is not emitted separately - it IS CC 64 and is already in `cc`.
void twPluginSlotProcessor::chaseToEvents_nolock( const twEventState &chase,
                                                  std::vector<twEvent> &out ) const
{
    auto base = []( twEventKind k, std::int16_t ch ) {
        twEvent e;
        e.time    = 0;
        e.kind    = k;
        e.channel = ch;
        return e;
    };

    // Every branch below ends in twNormalizeForAbi(): the chase set is read out
    // of the same MIDI-domain sequences the window events come from.
    for( const auto &kv : chase.program ) {
        twEvent e = base( twEventKind::ProgramChange, kv.first );
        e.value = (double)kv.second;
        twNormalizeForAbi( e );
        out.push_back( e );
    }
    for( const auto &kv : chase.cc ) {
        twEvent e = base( twEventKind::ControlChange, kv.first.first );
        e.paramId = kv.first.second;
        e.value   = kv.second;
        twNormalizeForAbi( e );
        out.push_back( e );
    }
    for( const auto &kv : chase.bend ) {
        twEvent e = base( twEventKind::PitchBend, kv.first );
        e.value = kv.second;
        twNormalizeForAbi( e );
        out.push_back( e );
    }
    for( const auto &kv : chase.pressure ) {
        twEvent e = base( twEventKind::ChannelPressure, kv.first );
        e.value = kv.second;
        twNormalizeForAbi( e );
        out.push_back( e );
    }
    // The notes LAST. They keep their ids, which is what lets a note-off that
    // arrives later in the very same block release the note the chase attacked.
    for( const twHeldNote &h : chase.notes ) {
        twEvent e = base( twEventKind::NoteOn, h.channel );
        e.key      = h.key;
        e.noteId   = h.noteId;
        e.value    = h.velocity;
        e.duration = 0;   // a chased note always gets its own note-off later
        twNormalizeForAbi( e );
        out.push_back( e );
    }
}

// D4: reset() -> chase stateAt(P-K) at offset 0 -> pre-roll K frames with the
// events at their real offsets, output DISCARDED -> the caller renders the page.
//
//     K = min( max(4096, tailFrames(), P - start(earliest note held at P)), 4 s )
//
// K reaches back to the HELD NOTES, which is the whole point: a pad held since
// 0 s and located at 2 s is pre-rolled from its own note-on, so its envelope
// arrives at P in the state a continuous run would have given it. A note held
// longer than the four-second cap has converged by then, and the cap is what
// bounds the cost. The caller has already reset(); this only rebuilds.
offset_t twPluginSlotProcessor::preRoll_nolock( offset_t pos, int sampleRate )
{
    if( !events_ || pos <= 0 || instances_.empty() ) return pos;

    const int rate = sampleRate > 0 ? sampleRate : preparedRate_;

    // stateAt() reports each held note's START; a one-frame collect is the
    // cheapest way to ask for it and costs nothing when nothing is held.
    probeBlock_.clear();
    events_->collect( (std::int64_t)pos, 1, probeBlock_ );
    std::int64_t earliest = (std::int64_t)pos;
    for( const twHeldNote &h : probeBlock_.chase.notes )
        if( h.start < earliest ) earliest = h.start;

    std::uint32_t tail = 0;
    for( const std::unique_ptr<twPlugin> &p : instances_ )
        if( p ) tail = std::max( tail, p->tailFrames() );

    std::int64_t k = (std::int64_t)kMinPreRollFrames;
    k = std::max<std::int64_t>( k, (std::int64_t)tail );
    k = std::max<std::int64_t>( k, (std::int64_t)pos - earliest );
    if( rate > 0 )
        k = std::min<std::int64_t>( k, (std::int64_t)rate * kMaxPreRollSeconds );
    k = std::min<std::int64_t>( k, (std::int64_t)pos );   // never before frame 0
    if( k <= 0 ) return pos;

    const offset_t p0 = pos - (offset_t)k;
    preBlock_.clear();
    events_->collect( (std::int64_t)p0, k, preBlock_ );
    // No input to sum and no output to keep: `out` null IS "discard".
    runGenerator_nolock( nullptr, nullptr, (length_t)k, p0, preBlock_, true, sampleRate );
    return p0;
}

namespace {
// delayLiveChasesForTest() (QBX-443): process-wide, like the refusal counter.
std::atomic<int> g_liveChaseDelayMs{ 0 };
std::atomic<int> g_liveChaseDelayCount{ 0 };
}  // namespace

void twPluginSlotProcessor::setLiveChaseHookForTest( std::function<void( offset_t )> hook )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    liveChaseHook_ = std::move( hook );
}

void twPluginSlotProcessor::delayLiveChasesForTest( int ms, int count )
{
    g_liveChaseDelayMs.store( ms, std::memory_order_release );
    g_liveChaseDelayCount.store( count, std::memory_order_release );
}

// CHASE EARLY (QBX-443; plugins inv. 45a as amended). Exactly render()'s
// reposition of a live-owned generator at the block's material position,
// without the block:
// the same reset, the same pre-roll, the same live chase, and continuity set
// where the block will start - so render() at startPos finds `mat == lastEnd_`
// and renders only its frames. Nothing here for anything render() would not
// reposition the same way: an effect (a forgotten effect resets at its next
// page, which costs nothing worth moving), a slot the pump does not own, a
// call off the pump thread, an unprepared rate (render() re-prepares and
// forgets continuity itself) - the caller forgets continuity instead.
bool twPluginSlotProcessor::chaseLive( offset_t startPos, int sampleRate, std::uint32_t lag )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( !isGenerator_ || !liveOwned_ || instances_.empty() ) return false;
    if( !twRtThreadGuard::onLiveThread() ) return false;
    if( sampleRate > 0 && sampleRate != preparedRate_ ) return false;
    ensureScratch_nolock();
    const offset_t mat = startPos - (offset_t)lag;
    observe( this, twSlotCall::Chase, mat, 0 );   // QBX-498 test seam
    TW_LOGD( "plugins", "[slot] live chase EARLY to %lld (block at %lld, lag %u); "
             "reset + chase + pre-roll", (long long)mat, (long long)startPos, (unsigned)lag );
    repositionGenerator_nolock( mat, sampleRate, /*liveThread=*/true );
    haveFrozenRun_ = false;   // what forgetContinuity() would have cleared
    lastEnd_       = mat;
    haveLastEnd_   = true;
    return true;
}

// THE GENERATOR'S LIVE CATCH-UP (plugins inv. 45a), one body for render()'s
// own catch-up and for catchUpLive() (QBX-453): the gap [lastEnd_, mat)
// rendered with the feed's events at their real offsets and the output
// discarded - the DSP state a continuous run reaches. The caller has decided
// it is a catch-up (mat > lastEnd_, within its bound) and moves lastEnd_.
void twPluginSlotProcessor::catchUpGenerator_nolock( offset_t mat, int sampleRate )
{
    const length_t gap = (length_t)( mat - lastEnd_ );
    TW_LOGD( "plugins", "[slot] live catch-up over %lld frames to %lld (no reset)",
             (long long)gap, (long long)mat );
    gapBlock_.clear();
    if( events_ && liveTx_.feedEnabled )
        events_->collect( (std::int64_t)lastEnd_, (std::int64_t)gap, gapBlock_ );
    runGenerator_nolock( nullptr, nullptr, gap, lastEnd_, gapBlock_, false, sampleRate );
}

// CATCH UP NOW (QBX-453; plugins inv. 45a as amended). What render()'s own
// live catch-up does at the block, for a gap the PUMP has excused beyond
// kLiveCatchUpMaxFrames because its own chase (or the catch-up after it) made
// it that late (playback inv. 17 as amended): a generator renders the gap
// discarded, an effect carries on, and continuity is set at the block's
// material position - so the block at `startPos` then continues the run and
// renders only its own frames. Declines (false, untouched) for a slot not
// live-owned, a call off the pump thread, an unprepared rate, no continuity,
// or a gap that is not forward and within `maxGap`: render()'s own rule then
// decides at the block, as it always did.
// catchUpLive()'s whole test, ONE copy (QBX-503): its bound and every
// reason it declines, with nothing rendered.
bool twPluginSlotProcessor::catchUpLiveAccepts_nolock( offset_t startPos, int sampleRate,
                                                       std::uint32_t lag, length_t maxGap ) const
{
    if( !liveOwned_ || instances_.empty() || !haveLastEnd_ ) return false;
    if( !twRtThreadGuard::onLiveThread() ) return false;
    if( sampleRate > 0 && sampleRate != preparedRate_ ) return false;
    // render() places a generator on its material (startPos - lag, D10) and
    // an effect on the block's position.
    const offset_t at = isGenerator_ ? startPos - (offset_t)lag : startPos;
    return !( at <= lastEnd_ || at - lastEnd_ > (offset_t)maxGap );
}

bool twPluginSlotProcessor::catchUpLiveAccepts( offset_t startPos, int sampleRate,
                                                std::uint32_t lag, length_t maxGap )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    return catchUpLiveAccepts_nolock( startPos, sampleRate, lag, maxGap );
}

bool twPluginSlotProcessor::catchUpLive( offset_t startPos, int sampleRate,
                                         std::uint32_t lag, length_t maxGap )
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( !catchUpLiveAccepts_nolock( startPos, sampleRate, lag, maxGap ) ) return false;
    const offset_t at = isGenerator_ ? startPos - (offset_t)lag : startPos;
    observe( this, twSlotCall::CatchUp, lastEnd_, (length_t)( at - lastEnd_ ) );   // QBX-498
    if( isGenerator_ ) {
        ensureScratch_nolock();
        catchUpGenerator_nolock( at, sampleRate );
    } else {
        TW_LOGD( "plugins", "[slot] live catch-up (effect) over %lld frames to %lld",
                 (long long)( at - lastEnd_ ), (long long)at );
    }
    lastEnd_ = at;
    return true;
}

// THE RUN'S LAST FRAMES, FOR A FADE-OUT (QBX-482; plugins inv. 76). What
// render() would make of the next `len` frames of a live-owned generator's
// run - its continuation at the OLD lag - without the pass-through and
// without the live source: the pump fades them out at the block where it
// hands the generator to its join worker for a re-chase at a new mapping, so
// the track is faded, not cut. Declines (false, untouched) for anything that
// would not continue the run there.
bool twPluginSlotProcessor::renderLiveFadeOut( sample_t **out, length_t len, offset_t startPos,
                                               int sampleRate, std::uint32_t lag )
{
    if( !out || len <= 0 ) return false;
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    if( !isGenerator_ || !liveOwned_ || instances_.empty() || !haveLastEnd_ ) return false;
    if( !twRtThreadGuard::onLiveThread() ) return false;
    if( sampleRate > 0 && sampleRate != preparedRate_ ) return false;
    const offset_t mat = startPos - (offset_t)lag;
    if( mat != lastEnd_ ) return false;
    observe( this, twSlotCall::FadeOut, mat, len );   // QBX-498 test seam
    ensureScratch_nolock();
    renderedFrames_.fetch_add( (std::uint64_t)len, std::memory_order_relaxed );
    pageBlock_.clear();
    if( events_ && liveTx_.feedEnabled )
        events_->collect( (std::int64_t)mat, (std::int64_t)len, pageBlock_ );
    for( idx_t c = 0; c < nChannels_; ++c )
        if( out[c] ) std::fill( out[c], out[c] + len, 0.0f );
    runGenerator_nolock( nullptr, out, len, mat, pageBlock_, false, sampleRate );
    lastEnd_ = mat + (offset_t)len;
    return true;
}

// THE GENERATOR'S REPOSITION (plugins inv. 40), one body for render()'s
// discontinuous page and for chaseLive() (QBX-443, inv. 45a as amended).
void twPluginSlotProcessor::repositionGenerator_nolock( offset_t mat, int sampleRate,
                                                        bool liveThread )
{
    resetInstancesIfUsed_nolock();   // QBX-476: not again right after a restart
    // QBX-439: A FROZEN PAGE THAT CONTINUES THE FREEZE PATH'S OWN RUN
    // is not a reposition of that run, even though another renderer
    // moved lastEnd_ in between: the pump's disarm TAIL renders this
    // processor between the freeze path's re-frozen pages (the
    // ownership was released at the disarm, shell inv. 97 item 3).
    // A fresh pre-roll there starts from max(held note, P - 4 s), so
    // a note held longer than the cap came back at another PHASE on
    // this page than on the run's previous one - measured as a step
    // of 0.3 - 0.75 rad at 262144 / 327680 after a hand-back. So the
    // run is REPLAYED from its own origin instead: the page is then
    // exactly what the uninterrupted run would have rendered.
    const bool resume = !liveThread && haveFrozenRun_ && mat == frozenEnd_;
    if( resume ) {
        resumeFrozenRun_nolock( mat, sampleRate );
    } else {
        // THE PRE-ROLL IS PART OF THE FEED (proposal 21 L1a, design D2).
        // It chases and re-plays `events_`, so running it with the feed
        // MASKED would put the sequenced material into the DSP by the back
        // door and a stopped live lane would sound the arrangement's held
        // notes — the exact thing the mask exists to prevent. With no feed
        // there is nothing behind this position to rebuild.
        offset_t origin = mat;
        if( !liveOwned_ || liveTx_.feedEnabled )
            origin = preRoll_nolock( mat, sampleRate );
        // A frozen page that repositions starts the freeze path's run;
        // a pump block's leaves it where it was.
        if( !liveThread ) {
            haveFrozenRun_ = true;
            frozenOrigin_  = origin;
            frozenStart_   = mat;
        }
    }

    // AND THE LIVE HALF, which the pre-roll above cannot rebuild.
    //
    // resetInstances_nolock() has just silenced EVERY voice, including
    // the note the performer is holding down right now. The pre-roll
    // restores what the SEQUENCED feed was sounding, because it can:
    // that material is a function of position. A live note is not. It
    // exists only in the live source's own held table, so unless the
    // source is asked to re-state it, the key stays down and the sound
    // is gone until the user lifts and presses again.
    //
    // Heard as: while RECORDING, every note played on a MIDI keyboard
    // is cut off a block or two after it starts. Only while the
    // transport runs, because a STOPPED pump runs a virtual counter that
    // never repositions, while a running one follows the engine clock.
    // (QBX-214: the "often" was not load. On Windows the pump's idle nap
    // overslept to the 15.6 ms tick, past an ASIO lead of 10.7 ms, so it
    // was EVERY wake-up; and a small fall-behind is now a catch-up that
    // resets nothing, so this path is left to real seeks.)
    //
    // requestChase() makes the next collect emit the held notes as
    // note-ons at offset 0, which is the SAME mechanism design D4 uses
    // at live start. It is asked of the live source ALONE: re-issuing
    // the merged chase here would double every sequenced note the
    // pre-roll just rebuilt.
    if( liveOwned_ && liveEvents_ )
        liveEvents_->requestChase();

    // TEST SEAMS (QBX-443): a chase that takes this long. Only a LIVE chase -
    // a live-owned slot on the pump thread - so no frozen page ever waits.
    if( liveThread && liveOwned_ ) {
        if( g_liveChaseDelayCount.load( std::memory_order_relaxed ) > 0 ) {
            int n = g_liveChaseDelayCount.load( std::memory_order_acquire );
            while( n > 0 && !g_liveChaseDelayCount.compare_exchange_weak(
                                n, n - 1, std::memory_order_acq_rel ) ) {}
            if( n > 0 ) {
                const int ms = g_liveChaseDelayMs.load( std::memory_order_acquire );
                if( ms > 0 ) std::this_thread::sleep_for( std::chrono::milliseconds( ms ) );
            }
        }
        if( liveChaseHook_ ) liveChaseHook_( mat );
    }
}

void twPluginSlotProcessor::resumeFrozenRun_nolock( offset_t pos, int sampleRate )
{
    if( instances_.empty() ) return;
    // The run's own pre-roll, exactly: the chase at the origin and the frames
    // up to its first page, on the pre-roll's chunk grid.
    if( events_ && frozenOrigin_ < frozenStart_ ) {
        preBlock_.clear();
        events_->collect( (std::int64_t)frozenOrigin_,
                          (std::int64_t)( frozenStart_ - frozenOrigin_ ), preBlock_ );
        runGenerator_nolock( nullptr, nullptr, (length_t)( frozenStart_ - frozenOrigin_ ),
                             frozenOrigin_, preBlock_, true, sampleRate );
    }
    // ...then its pages, as one span: pages are whole multiples of a chunk,
    // so the chunk grid from frozenStart_ is the one the pages ran on.
    if( pos > frozenStart_ ) {
        preBlock_.clear();
        if( events_ )
            events_->collect( (std::int64_t)frozenStart_,
                              (std::int64_t)( pos - frozenStart_ ), preBlock_ );
        runGenerator_nolock( nullptr, nullptr, (length_t)( pos - frozenStart_ ),
                             frozenStart_, preBlock_, false, sampleRate );
    }
}

void twPluginSlotProcessor::runGenerator_nolock( const sample_t *const *in,
                                                 sample_t **out, length_t len,
                                                 offset_t startPos,
                                                 const twEventBlock &block,
                                                 bool injectChase, int sampleRate )
{
    if( len <= 0 || instances_.empty() ) return;
    instancesClean_ = false;   // QBX-476: the instance now holds this run

    twPlugin   *plug = instances_[0].get();
    const idx_t nOut = (idx_t)plug->ioLayout().audioOutputs;
    const bool  bypassed = bypass_.load( std::memory_order_acquire );
    // INSTRUMENT BYPASS IS SILENCE, NOT A SHORT-CIRCUIT (design 4.3): the
    // plugin still gets every event and its voices still evolve, we simply do
    // not keep the audio. Skipping process() would mean the note-offs inside
    // the bypassed span never arrived, and an un-bypass would resurrect voices
    // that should long since have ended.
    const bool  discard = ( out == nullptr ) || bypassed;

    ensureGenScratch_nolock( kChunkFrames );

    twEventOut sink;
    sink.setStorage( outEvents_.data(), (std::uint32_t)outEvents_.size(),
                     outArena_.data(), (std::uint32_t)outArena_.size() );

    chaseEvents_.clear();
    if( injectChase ) chaseToEvents_nolock( block.chase, chaseEvents_ );

    std::size_t evIdx = 0;

    for( length_t off = 0; off < len; off += kChunkFrames ) {
        const length_t n = std::min<length_t>( kChunkFrames, len - off );
        const bool     lastChunk = ( off + n >= len );

        // ONE SORTED LIST PER CHUNK (plugins inv. 5, amended by P3b): the chase
        // at offset 0 of the first chunk, then the span's own events rebased
        // onto this chunk. The UI's setParam ring is merged by the BACKEND
        // (twClapPlugin::drainEditsIntoEvents and its VST3/AU counterparts),
        // also at offset 0 and ahead of these, so what the plugin sees is one
        // non-decreasing stream and there is no second ring here.
        chunkEvents_.clear();
        chunkArena_.clear();
        if( off == 0 )
            chunkEvents_.insert( chunkEvents_.end(), chaseEvents_.begin(),
                                 chaseEvents_.end() );

        // AUTOMATION (proposal 37 P5). An instrument's parameters are automated
        // exactly like an effect's; the events go into the SAME sorted list,
        // ahead of the notes at any given offset because a chased parameter has
        // to be in force before the note it shapes is attacked.
        if( !paramCurves_.empty() ) {
            buildAutomationForChunk_nolock( startPos + off, n );
            chunkEvents_.insert( chunkEvents_.end(), autoEvents_.begin(),
                                 autoEvents_.end() );
        }

        while( evIdx < block.events.size() ) {
            const twEvent &src = block.events[evIdx];
            if( !lastChunk && src.time >= (std::int64_t)( off + n ) ) break;
            ++evIdx;
            if( twEventIsMetadata( src.kind ) ) continue;   // score, not performance

            twEvent      ev = src;
            std::int64_t t  = src.time - (std::int64_t)off;
            if( t < 0 ) t = 0;
            if( t > (std::int64_t)n - 1 ) t = (std::int64_t)n - 1;   // into the block
            ev.time     = t;
            ev.duration = 0;
            if( src.payloadSize ) {
                const std::uint8_t *pl = block.payload( src );
                ev.payloadOffset = (std::uint32_t)chunkArena_.size();
                ev.payloadSize   = pl ? src.payloadSize : 0;
                if( pl ) chunkArena_.insert( chunkArena_.end(), pl, pl + src.payloadSize );
            }
            twNormalizeForAbi( ev );
            if( chunkEvents_.size() < (std::size_t)twEventLimits::kMaxEventsPerBlock )
                chunkEvents_.push_back( ev );
        }

        // Where the plugin writes: the PAGE channels directly wherever that is
        // possible, so the common instrument render copies nothing.
        for( idx_t c = 0; c < nOut; ++c ) {
            sample_t *dst = genOut_[(std::size_t)c].data();
            if( !discard ) {
                if( mode_ == twPluginSlotMode::DirectGen )
                    dst = out[c] + off;
                else if( mode_ == twPluginSlotMode::WideGen && c < nChannels_ )
                    dst = out[c] + off;
            }
            genPtrs_[(std::size_t)c] = dst;
        }

        // The chase, the automation grid and the window's own events are three
        // ordered streams merged into one list; only a final sort makes it the
        // non-decreasing sequence every backend requires. stable_sort keeps the
        // chase ahead of a note landing on the same frame.
        std::stable_sort( chunkEvents_.begin(), chunkEvents_.end(),
                          []( const twEvent &a, const twEvent &b ) {
                              return a.time < b.time;
                          } );

        const twEventList list{
            chunkEvents_.empty() ? nullptr : chunkEvents_.data(),
            (std::uint32_t)chunkEvents_.size(),
            chunkArena_.empty() ? nullptr : chunkArena_.data(),
            (std::uint32_t)chunkArena_.size() };

        twProcessContext ctx;
        // `startPos` is the MATERIAL's position here: render() hands the
        // generator P - Lin (D10, QBX-425), so the context, the feed and the
        // lanes of one chunk name the same frame.
        ctx.position   = (std::int64_t)( startPos + off );
        // A freeze always represents a moving timeline - an offline render is
        // "playing" as far as a plugin's transport is concerned. What is NOT
        // claimed is a steady sample clock: pages freeze out of order. Proposal
        // 21 L1a adds the one caller for which "playing" can be FALSE: a
        // live-owned slot under a stopped transport (design D2).
        ctx.playing    = ctxPlaying_nolock();
        ctx.validFlags = twCtxPosition;
        if( tempoValid_ ) {
            ctx.tempoBpm = tempo_.bpm();
            ctx.tsNum    = tempo_.numerator();
            ctx.tsDen    = tempo_.denominator();
            ctx.validFlags |= twCtxTempo | twCtxTimeSig;
            const double rate = (double)( sampleRate > 0 ? sampleRate : preparedRate_ );
            if( rate > 0.0 ) {
                ctx.ppqPos = ( (double)ctx.position / rate ) * ctx.tempoBpm / 60.0;
                ctx.validFlags |= twCtxPpqPosition;
            }
        }

        sink.clear();
        if( appliedInMask_ != 0 ) {
            // KEYED (proposal 55 M3): a generator has no main input, so bus 0
            // is null and bus 1 is the key -- silent during a pre-roll or a
            // live catch-up, which run with no key in hand.
            float *const *const one[1] = { genPtrs_.data() };
            plug->processBuses( inBusArrayForChunk_nolock( nullptr, off, n ),
                                appliedMask_ != 0
                                    ? busArrayForChunk_nolock( genPtrs_.data(), off, !discard )
                                    : one,
                                (std::uint32_t)n, list, sink, ctx );
        } else if( appliedMask_ != 0 ) {
            // ROUTED AUX (proposal 55 M1): the generator's aux buses go to the
            // side page in the same call. Never while discarding -- a bypassed
            // instrument's returns are silent like its main output, and the
            // pre-roll runs with auxBase_ null -- but the ARRAY is always as
            // long as the bus list once a bus is routed, because the backend
            // was told to read it.
            plug->process( nullptr,
                           busArrayForChunk_nolock( genPtrs_.data(), off, !discard ),
                           (std::uint32_t)n, list, sink, ctx );
        } else {
            float *const *const buses[1] = { genPtrs_.data() };
            plug->process( nullptr, buses, (std::uint32_t)n, list, sink, ctx );
        }

        if( !out ) continue;      // pre-roll: the audio is deliberately dropped

        if( discard ) {
            // Bypassed: the generator contributes nothing. The pass-through sum
            // below still runs, so the track's own audio clips stay audible.
            for( idx_t c = 0; c < nChannels_; ++c )
                std::fill( out[c] + off, out[c] + off + n, 0.0f );
        } else {
            switch( mode_ ) {
            case twPluginSlotMode::DirectGen:
            case twPluginSlotMode::WideGen:
                // Written straight into the page. WideGen's surplus sits in
                // genOut_[C..] for 5.4's aux taps (P9).
                break;
            case twPluginSlotMode::MonoSpread: {
                const sample_t *v = genPtrs_[0];
                for( idx_t c = 0; c < nChannels_; ++c )
                    std::copy( v, v + n, out[c] + off );
                break;
            }
            case twPluginSlotMode::GenFold: {
                const sample_t *a = genPtrs_[0];
                const sample_t *b = genPtrs_[1];
                sample_t       *d = out[0] + off;
                for( length_t i = 0; i < n; ++i ) d[i] = 0.5f * ( a[i] + b[i] );
                break;
            }
            default:
                break;
            }
        }

        // THE PASS-THROUGH SUM (design D3). The head insert keeps its audio
        // input plug; the PROCESSOR decides whether the plugin sees it, and a
        // generator does not - the host adds it instead. `x + 0.0f == x`, which
        // is what makes "instrument present, no notes" byte-identical to the
        // render with no instrument at all.
        if( in ) {
            for( idx_t c = 0; c < nChannels_; ++c ) {
                if( !in[c] ) continue;
                sample_t       *d = out[c] + off;
                const sample_t *s = in[c] + off;
                for( length_t i = 0; i < n; ++i ) d[i] += s[i];
            }
        }
    }
}

// ----------------------------------------------------- the effect pre-roll

// QBX-400. The author's ruling (convention effect-preroll-equals-latency-
// max-4s): an effect is pre-rolled by its REPORTED LATENCY, capped at the
// instruments' kMaxPreRollSeconds, and never before frame 0. Not max(latency,
// tail): a reverb's tail from before P - K is lost at a reposition, exactly as
// a zero-latency effect's state always was. The ruling is about the hole, not
// the tail.
length_t twPluginSlotProcessor::effectPreRollLength( std::uint32_t latency,
                                                     offset_t pos, int sampleRate )
{
    if( latency == 0 || pos <= 0 ) return 0;
    std::int64_t k = (std::int64_t)latency;
    if( sampleRate > 0 )
        k = std::min<std::int64_t>( k, (std::int64_t)sampleRate * kMaxPreRollSeconds );
    k = std::min<std::int64_t>( k, (std::int64_t)pos );
    return k > 0 ? (length_t)k : 0;
}

length_t twPluginSlotProcessor::effectPreRoll_nolock( offset_t startPos, int sampleRate,
                                                      bool liveCatchUp ) const
{
    if( isGenerator_ || liveOwned_ || instances_.empty() ||
        mode_ == twPluginSlotMode::Transparent ||
        bypass_.load( std::memory_order_acquire ) )
        return 0;
    const bool discontinuous = !haveLastEnd_ || ( startPos != lastEnd_ && !liveCatchUp );
    if( !discontinuous ) return 0;
    return effectPreRollLength( effectLatency_.load( std::memory_order_acquire ),
                                startPos, sampleRate > 0 ? sampleRate : preparedRate_ );
}

length_t twPluginSlotProcessor::effectPreRollFrames( offset_t startPos, int sampleRate ) const
{
    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );
    // The insert's renders are never live catch-ups: only the pump's are, and
    // the pump hands no pre-roll input.
    return effectPreRoll_nolock( startPos, sampleRate, false );
}

// One chunk at a time through the ordinary effect core, so the pre-roll is the
// same process() calls, automation and chunking a page render makes - only the
// output goes nowhere. Runs before keyIn_ and auxBase_ are set for the page,
// so a keyed plugin pre-rolls with a SILENT key and a routed aux bus is not
// written, exactly as a generator's pre-roll runs (inv. 40).
void twPluginSlotProcessor::preRollEffect_nolock( const sample_t *const *preIn,
                                                  length_t k, offset_t p0 )
{
    if( preDiscard_.size() < (std::size_t)nChannels_ )
        preDiscard_.resize( (std::size_t)nChannels_ );
    for( std::vector<sample_t> &b : preDiscard_ )
        if( b.size() < (std::size_t)kChunkFrames ) b.resize( (std::size_t)kChunkFrames );
    preInPtrs_.resize( (std::size_t)nChannels_ );
    preOutPtrs_.resize( (std::size_t)nChannels_ );

    for( length_t off = 0; off < k; off += kChunkFrames ) {
        const length_t n = std::min<length_t>( kChunkFrames, k - off );
        for( idx_t c = 0; c < nChannels_; ++c ) {
            preInPtrs_[(std::size_t)c]  = preIn[c] + off;   // every channel, inv. 40
            preOutPtrs_[(std::size_t)c] = preDiscard_[(std::size_t)c].data();
        }
        runChunked_nolock( preInPtrs_.data(), preOutPtrs_.data(), n,
                           p0 + (offset_t)off, true );
    }
}

// QBX-442 (plugins inv. 72): preRollEffect_nolock() with its input read out
// of the pump's history of this insert, one chunk at a time, so the refill
// needs a chunk of scratch however long K is.
void twPluginSlotProcessor::refillEffect_nolock( const twLiveInputHistory &hist,
                                                 length_t k, offset_t startPos )
{
    if( preDiscard_.size() < (std::size_t)nChannels_ )
        preDiscard_.resize( (std::size_t)nChannels_ );
    for( std::vector<sample_t> &b : preDiscard_ )
        if( b.size() < (std::size_t)kChunkFrames ) b.resize( (std::size_t)kChunkFrames );
    if( refillIn_.size() < (std::size_t)nChannels_ )
        refillIn_.resize( (std::size_t)nChannels_ );
    for( std::vector<sample_t> &b : refillIn_ )
        if( b.size() < (std::size_t)kChunkFrames ) b.resize( (std::size_t)kChunkFrames );
    refillInPtrs_.resize( (std::size_t)nChannels_ );
    preInPtrs_.resize( (std::size_t)nChannels_ );
    preOutPtrs_.resize( (std::size_t)nChannels_ );
    for( idx_t c = 0; c < nChannels_; ++c ) {
        refillInPtrs_[(std::size_t)c] = refillIn_[(std::size_t)c].data();
        preInPtrs_[(std::size_t)c]    = refillIn_[(std::size_t)c].data();
        preOutPtrs_[(std::size_t)c]   = preDiscard_[(std::size_t)c].data();
    }
    const offset_t p0 = startPos - (offset_t)k;
    for( length_t off = 0; off < k; off += kChunkFrames ) {
        const length_t n = std::min<length_t>( kChunkFrames, k - off );
        hist.read( refillInPtrs_.data(), nChannels_, k - off, n );
        runChunked_nolock( preInPtrs_.data(), preOutPtrs_.data(), n,
                           p0 + (offset_t)off, true );
    }
}

// ---------------------------------------------------------------- the render

void twPluginSlotProcessor::render( const sample_t *const *in, sample_t **out,
                                    length_t len, offset_t startPos,
                                    bool positional, int sampleRate,
                                    std::shared_ptr<twOutputPage> *auxOut,
                                    const sample_t *const *key, idx_t keyCh,
                                    const sample_t *const *preIn, length_t preLen,
                                    std::uint32_t automationLag,
                                    const twLiveInputHistory *liveHistory,
                                    length_t *preRollWanted )
{
    if( auxOut ) auxOut->reset();
    if( preRollWanted ) *preRollWanted = 0;
    if( len <= 0 ) return;

    std::lock_guard<std::mutex> lock( lockSeam( mutex_, this, twSlotCall::Lock ) );

    // D10 (M4): this render's Lin, cleared on every exit like keyIn_.
    struct LagGuard {
        offset_t &lag;
        ~LagGuard() { lag = 0; }
    } lagGuard{ autoLag_ };
    autoLag_ = (offset_t)automationLag;

    // THE SIDE PAGE (proposal 55 D2). Allocated under this lock, from the
    // layout in force under it, so the page and the bus layout stamped on it
    // are one mask's. Zero-filled at birth, so a bus the plugin does not write
    // this call (bypass, a refused render) reads as silence, never as garbage.
    // Cleared on every exit by the guard below.
    std::shared_ptr<twOutputPage> side;
    struct AuxGuard {
        sample_t **&base;
        ~AuxGuard() { base = nullptr; }
    } auxGuard{ auxBase_ };
    // THE KEY (proposal 55 M3): held for the page's own run only, and only
    // when it was gathered at the width the mapping was decided for.
    struct KeyGuard {
        const sample_t *const *&k;
        ~KeyGuard() { k = nullptr; }
    } keyGuard{ keyIn_ };
    const sample_t *const *pageKey =
        ( key && appliedInMask_ != 0 && keyCh == keyChannels_ ) ? key : nullptr;
    if( auxOut && !auxLayout_.empty() && auxChannels_ > 0 &&
        len <= (length_t)twOutputPage::FRAME_CAPACITY ) {
        side = std::make_shared<twOutputPage>( auxChannels_ );
        side->auxSlices = auxLayout_;
        side->setStartPosition( startPos );
        side->setValidFrames( (std::uint32_t)len );
        auxBaseStore_.assign( (std::size_t)auxChannels_, nullptr );
        for( std::uint16_t c = 0; c < auxChannels_; ++c )
            auxBaseStore_[c] = side->channelPtr( (idx_t)c );
        *auxOut = side;
    }

    // THE OWNERSHIP GUARD (design D4). While the slot is live-owned, the pump
    // is its only legal renderer; anybody else gets silence and is counted.
    // Continuity state is deliberately untouched - see the header.
    if( liveOwned_ && !twRtThreadGuard::onLiveThread() ) {
        observe( this, twSlotCall::Refused, startPos, len );   // QBX-498 test seam
        g_liveOwnedRefusals.fetch_add( 1, std::memory_order_relaxed );
        if( !loggedLiveRefusal_ ) {
            loggedLiveRefusal_ = true;
            TW_LOGW( "plugins", "[slot] render() at %lld on a LIVE-OWNED processor from a "
                     "thread that is not the pump - answering silence and counting "
                     "(proposal 21 design D4)", (long long)startPos );
        }
        if( out )
            for( idx_t c = 0; c < nChannels_; ++c )
                if( out[c] ) std::fill( out[c], out[c] + len, 0.0f );
        return;
    }

    // QBX-454 (plugins inv. 71): the converse, COUNTED, not refused - a
    // live thread rendering a processor nobody handed it. Rendering goes on
    // (refusing would be a hole where the old tail used to play), but the
    // count is the reader's gate: a hand-back renders the departing members
    // on the tail worker while they are still owned, and nothing afterwards.
    if( !liveOwned_ && twRtThreadGuard::onLiveThread() ) {
        g_liveReleasedRenders.fetch_add( 1, std::memory_order_relaxed );
        if( !loggedReleasedRender_ ) {
            loggedReleasedRender_ = true;
            TW_LOGW( "plugins", "[slot] render() at %lld on a processor that is NOT live-owned, "
                     "from a live thread (the pump or its tail worker) - counted "
                     "(plugins inv. 71)", (long long)startPos );
        }
    }

    ensureScratch_nolock();

    // The plugin was activated for a sample rate. A genuine project rate change
    // must re-prepare it; this is observed from whichever thread renders next
    // (recorded debt: CLAP marks activate() [main-thread]).
    if( sampleRate > 0 && sampleRate != preparedRate_ && !instances_.empty() ) {
        for( const std::unique_ptr<twPlugin> &p : instances_ )
            p->prepare( (std::uint32_t)sampleRate, (std::uint32_t)kChunkFrames );
        preparedRate_ = sampleRate;
        instancesClean_ = false;   // QBX-476: a re-prepare is not our reset
        haveLastEnd_  = false;
        haveFrozenRun_ = false;   // QBX-439: the run is gone with it
        cacheEffectLatency_nolock();
    }

    // QBX-476 (plugins inv. 73): A PRE-ROLL DECIDED BEFORE A RESTART IS ASKED
    // FOR AGAIN, NOT SKIPPED. The insert asks effectPreRollFrames() before it
    // gathers its input, and only then calls here: a page that continues the
    // run gets no pre-roll input. The gather renders the upstream page (an
    // instrument's whole page), and a restart the latency poll honours in
    // that window -- it only needs this lock, which nobody holds then --
    // empties the effect and forgets the run. The page is then a fresh run
    // with no input to pre-roll from, and rendered without one it started
    // with `latency` frames of silence (live_flip_staying_latent: 9600 at
    // 262144, heard at 257344). A caller that can gather passes
    // preRollWanted: the page is not rendered, *preRollWanted says how much
    // to gather, and the caller renders again with it. Nothing has changed
    // here yet - no reset, no continuity, no counter - so the second call
    // decides afresh. Null (the live pump, a direct caller, the insert's
    // own second call) renders as before.
    if( preRollWanted && positional && !isGenerator_ ) {
        const bool liveCatchUp = liveOwned_ && haveLastEnd_ && startPos > lastEnd_ &&
                                 startPos - lastEnd_ <= (offset_t)kLiveCatchUpMaxFrames;
        const length_t k = effectPreRoll_nolock( startPos, sampleRate, liveCatchUp );
        if( k > 0 && !( preIn && preLen == k ) ) {
            *preRollWanted = k;
            g_preRollRetries.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGD( "plugins", "[slot] latent effect at %lld needs a pre-roll of %lld frames "
                     "it was not handed (%lld; its run was reset since it was asked); "
                     "asking the caller to gather it", (long long)startPos, (long long)k,
                     (long long)preLen );
            if( out )
                for( idx_t c = 0; c < nChannels_; ++c )
                    if( out[c] ) std::fill( out[c], out[c] + len, 0.0f );
            return;
        }
    }

    // QBX-435's witness of re-render cost; see renderedFrames(). Counted past
    // the QBX-476 deferral above, which renders nothing.
    renderedFrames_.fetch_add( (std::uint64_t)len, std::memory_order_relaxed );
    observe( this, twSlotCall::Render, startPos, len );   // QBX-498 test seam

    // ---------------------------------------------------------- instruments
    //
    // A GENERATOR IS FREEZE-PATH ONLY (design 4.3). The legacy streaming pull
    // is positionless, so it cannot place a single event and has nothing to
    // sound; answering silence and saying so once is the honest report.
    // SMARAGD_REVAL_WORKERS=0 therefore makes an instrument track silent BY
    // DESIGN, and instrument race sweeps never include worker count 0
    // (testkit/CONTRACT.md).
    if( isGenerator_ ) {
        if( !positional ) {
            if( !loggedNoPull_ ) {
                loggedNoPull_ = true;
                TW_LOGW( "plugins", "[slot] an instrument is freeze-path only; the "
                         "legacy pull has no position and renders silence "
                         "(proposal 37 design 4.3)" );
            }
            for( idx_t c = 0; c < nChannels_; ++c )
                if( out[c] ) std::fill( out[c], out[c] + len, 0.0f );
            haveLastEnd_ = false;
            haveFrozenRun_ = false;   // QBX-439: the run is gone with it
            return;
        }

        // D10 (QBX-425): THE GENERATOR RUNS ON THE MATERIAL'S TIMELINE. Behind
        // an input latency Lin (a folder instrument over latent lanes: its
        // input, the folder's clip sum, carries Lin) the page at P sums
        // material that belongs to P - Lin, so the instrument produces P - Lin
        // too: the note feed is collected there, the transport context and the
        // parameter lanes are evaluated there, and continuity, the chase and
        // the pre-roll are all decided in that one domain. `startPos` itself
        // stays the PAGE's position (the side page is stamped with it). The
        // lag is consumed here -- autoLag_ goes to 0 for the rest of this
        // render -- because `mat` already carries it and the lanes would
        // otherwise subtract it twice. The live pump hands the same lag
        // (twLiveTrackPlan::insertLin[0], QBX-426), so a live folder
        // instrument over latent live lanes runs on its material as well.
        // With Lin 0 (every slot-0 instrument of a lane whose clip sum carries
        // no latency, a live track's own instrument included) `mat` is
        // `startPos` and every call below is the one it always was (inv. 7).
        const offset_t mat = startPos - autoLag_;
        autoLag_ = 0;
        // QBX-439: the pump's blocks are not the freeze path's run.
        const bool liveThread = twRtThreadGuard::onLiveThread();

        // CONTINUITY (design D4). A page that does not start exactly where the
        // last one ended is a REPOSITION, not a continuation: reset all notes
        // off, chase what was sounding at P - K, pre-roll K frames with the
        // events at their real offsets and the output discarded. Only then is
        // the page itself rendered - which is why the page's OWN chase set is
        // never re-issued here (it has just been rebuilt into the DSP, and
        // re-attacking it would double every held note).
        //
        // EXCEPT A LIVE CATCH-UP (QBX-214). A live-owned slot whose block
        // starts a little AFTER where the last one ended was not moved: the pump
        // was late. Render the skipped frames with the feed's events at their
        // real offsets and the output discarded, which is exactly the state a
        // continuous run would have reached — no reset, no chase, no pre-roll,
        // every voice kept, every note-off inside the gap delivered. The live
        // source is NOT collected for the gap: it drains a ring, and whatever
        // arrived since the last block is the block's own collect's (at offset
        // 0, as always). Only for live ownership: a frozen page stays a pure
        // function of its position (invariant 40), so every golden is
        // untouched. Beyond kLiveCatchUpMaxFrames the gap would cost more than
        // the reposition, so that is what it gets.
        const bool liveCatchUp = liveOwned_ && haveLastEnd_ && mat > lastEnd_ &&
                                 mat - lastEnd_ <= (offset_t)kLiveCatchUpMaxFrames;
        if( liveCatchUp ) {
            catchUpGenerator_nolock( mat, sampleRate );
        } else if( !haveLastEnd_ || mat != lastEnd_ ) {
            TW_LOGD( "plugins", "[slot] instrument reposition to %lld (expected %lld); "
                     "reset + chase + pre-roll",
                     (long long)mat,
                     haveLastEnd_ ? (long long)lastEnd_ : -1LL );
            repositionGenerator_nolock( mat, sampleRate, liveThread );
        }
        // The freeze path's run follows its own pages only: its first page,
        // and each page that starts where it ended. A pump block moves
        // lastEnd_ and leaves the run where it was.
        if( !liveThread && haveFrozenRun_ && ( mat == frozenEnd_ || mat == frozenStart_ ) )
            frozenEnd_ = mat + (offset_t)len;
        lastEnd_     = mat + (offset_t)len;
        haveLastEnd_ = true;

        pageBlock_.clear();
        // THE FEED GATE (proposal 21 L1a, design D2). `feedEnabled` false skips
        // the SEQUENCED feed and nothing else - a stopped live lane must not
        // sound the arrangement's notes, but it must still sound what the
        // performer is playing right now.
        if( events_ && ( !liveOwned_ || liveTx_.feedEnabled ) )
            events_->collect( (std::int64_t)mat, (std::int64_t)len, pageBlock_ );
        // QBX-535: not while held (a shrink's skipped range, rendered by the
        // join worker): the block after it collects what arrived.
        if( liveOwned_ && liveEvents_ && !holdLive_.load( std::memory_order_relaxed ) ) {
            liveBlock_.clear();
            liveEvents_->collect( (std::int64_t)mat, (std::int64_t)len, liveBlock_ );
            mergeLiveBlock_nolock( pageBlock_, liveBlock_ );
        }
        if( side ) auxBase_ = auxBaseStore_.data();
        keyIn_ = pageKey;
        runGenerator_nolock( in, out, len, mat, pageBlock_, false, sampleRate );
        return;
    }

    if( positional ) {
        // Stateful DSP: a page that does not start exactly where the last one
        // ended is a discontinuity the plugin cannot continue from.
        //
        // A live-owned effect a little late (QBX-214) carries on instead: its
        // input jumps across the frames the pump missed, exactly as any host's
        // effect does after an xrun. That is also what it did before the pump
        // learned to catch up — the pump forgot continuity, so this branch was
        // never reached. Not rendered over the gap: its input for those frames
        // was never produced (an instrument ahead of it discards its own).
        const bool liveCatchUp = liveOwned_ && haveLastEnd_ && startPos > lastEnd_ &&
                                 startPos - lastEnd_ <= (offset_t)kLiveCatchUpMaxFrames;
        // A LATENT EFFECT IS PRE-ROLLED, NOT ONLY RESET (QBX-400, inv. 40). A
        // reset empties its delay line, so its first `latency` frames on this
        // page would be silence: a hole at every out-of-order page start. It
        // is run over its upstream's [P - K, P) first, the output discarded.
        // This also covers a page with no continuity at all (a fresh slot, a
        // forgotten run): the line is just as empty there. K is 0 for a
        // zero-latency effect, which therefore takes exactly the old path.
        const length_t k = effectPreRoll_nolock( startPos, sampleRate, liveCatchUp );
        const bool preRoll = k > 0 && preIn && preLen == k;
        if( k > 0 && !preRoll ) {
            TW_LOGD( "plugins", "[slot] latent effect at %lld has no pre-roll input "
                     "(%lld frames wanted, %lld handed); rendering without",
                     (long long)startPos, (long long)k, (long long)preLen );
        }
        if( haveLastEnd_ && startPos != lastEnd_ && !liveCatchUp ) {
            TW_LOGD( "plugins", "[slot] non-sequential page at %lld (expected %lld); "
                     "resetting plugin state",
                     (long long)startPos, (long long)lastEnd_ );
            resetInstances_nolock();
        } else if( preRoll ) {
            // A fresh page: the pre-roll starts clean (QBX-476: a restart
            // has just reset it - not again).
            resetInstancesIfUsed_nolock();
        }
        if( preRoll ) {
            TW_LOGD( "plugins", "[slot] latent effect pre-roll of %lld frames to %lld",
                     (long long)k, (long long)startPos );
            preRollEffect_nolock( preIn, k, startPos - (offset_t)k );
        }
        // QBX-442 (plugins inv. 72): A LIVE-OWNED EFFECT STARTING A FRESH RUN
        // IS RESET, AND A LATENT ONE REFILLED. effectPreRoll_nolock() is 0
        // for a live-owned slot (the pump hands no preIn), and a run with no
        // continuity - setLiveOwned(), a restart (request_restart honoured:
        // deactivate + activate + reset), a re-prepare, the pump's own
        // forgetContinuity() - took neither branch above: the effect carried
        // on from whatever its buffer held. At an arm that was the tail of
        // the last FROZEN page the freeze path rendered, seconds away (a
        // step at P + latency); after a restart, an emptied ring (silence for
        // the latency, mid-stream). So it is reset here, and a latent one is
        // pre-rolled over its own past input when the pump holds it
        // (twLiveInputHistory, the D13 bypass line): the insert then answers
        // at P what an uninterrupted run would have. Where the pump holds
        // none for this timeline (an arrival, a seek) it pre-rolls the whole
        // chain before P itself (playback inv. 24) and hands nothing here.
        if( liveOwned_ && !haveLastEnd_ && mode_ != twPluginSlotMode::Transparent &&
            !instances_.empty() && !bypass_.load( std::memory_order_acquire ) ) {
            resetInstancesIfUsed_nolock();   // QBX-476: a restart's reset stands
            length_t kr = effectPreRollLength( effectLatency_.load( std::memory_order_acquire ),
                                               startPos,
                                               sampleRate > 0 ? sampleRate : preparedRate_ );
            if( kr > 0 && liveHistory )
                kr = std::min<length_t>( kr, liveHistory->frames() );
            else
                kr = 0;
            if( kr > 0 ) {
                TW_LOGD( "plugins", "[slot] live latent effect refilled from its input "
                         "history: %lld frames to %lld", (long long)kr, (long long)startPos );
                refillEffect_nolock( *liveHistory, kr, startPos );
                g_liveRefills.fetch_add( 1, std::memory_order_relaxed );
            }
        }
        lastEnd_     = startPos + (offset_t)len;
        haveLastEnd_ = true;
    } else {
        // The legacy pull has no page identity, so it cannot claim continuity
        // with anything. Forget where we were rather than pretend.
        haveLastEnd_ = false;
        haveFrozenRun_ = false;   // QBX-439: the run is gone with it
    }

    if( side ) auxBase_ = auxBaseStore_.data();
    keyIn_ = pageKey;
    runChunked_nolock( in, out, len, startPos, positional );
}

}  // namespace audio
