#include "tw/playback/twliveplan.h"
#include "tw/playback/twliveowner.h"

#include "tw/core/twlog.h"
#include "tw/graph/twcomponent.h"
#include "tw/mix/twmixer.h"
#include "tw/mix/twrewire.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <cmath>

bool twLivePlan::finalize( const twLivePlan *previous )
{
    scratch_.base.clear();
    scratch_.arena.clear();

    if( blockFrames <= 0 ) {
        TW_LOGE( "playback", "[live] plan has no block size; refusing to finalize" );
        outputTrack = -1;
        return false;
    }
    if( tracks.empty() ) {
        outputTrack = -1;
        return true;   // an empty plan is legal: the pump simply produces nothing
    }
    if( outputTrack < 0 || outputTrack >= (int)tracks.size() ) {
        TW_LOGE( "playback", "[live] plan names no output track (%d of %d)",
                 outputTrack, (int)tracks.size() );
        outputTrack = -1;
        return false;
    }

    // QBX-499 (plan 61 M1, playback inv. 38): THE TRACKS' IDENTITIES - the
    // key when non-zero, else the first insert - by which the pump's owner
    // table is remapped at adoption. Duplicates are counted (a gate asserts
    // 0); a track with neither has no identity and is not counted.
    identityDuplicates = 0;
    for( std::size_t i = 0; i < tracks.size(); ++i ) {
        const twLiveOwnerTable::Identity a = twLiveOwnerTable::identityOf( *this, i );
        if( !a.any() ) continue;
        for( std::size_t j = 0; j < i; ++j )
            if( twLiveOwnerTable::identityOf( *this, j ) == a ) { ++identityDuplicates; break; }
    }

    // TOPOLOGICAL ORDER IS A PRECONDITION, not a hope: the pump renders the
    // vector front to back and a folder reads its live children's buffers, so a
    // child that came later would be read before it was written. Checking it
    // here costs nothing and turns a silent one-block-old mix into a build-time
    // refusal.
    for( std::size_t i = 0; i < tracks.size(); ++i ) {
        for( int child : tracks[i].liveChildren ) {
            if( child < 0 || child >= (int)i ) {
                TW_LOGE( "playback", "[live] track %d names live child %d — not "
                         "strictly earlier in the plan", (int)i, child );
                outputTrack = -1;
                return false;
            }
        }
    }

    // QBX-438: a flux member must be a real track and never the output
    // itself (then the flux IS the entry, and the gate applies to it whole).
    {
        std::vector<int> keep;
        bool hadOutput = false;
        for( int f : fluxTracks ) if( f == outputTrack ) hadOutput = true;
        for( int f : fluxTracks )
            if( f >= 0 && f < (int)tracks.size() && f != outputTrack &&
                std::find( keep.begin(), keep.end(), f ) == keep.end() )
                keep.push_back( f );
        fluxTracks.swap( keep );
        wholeFluxTag = 0;
        if( fluxTracks.empty() ) {
            if( hadOutput ) wholeFluxTag = fluxTag != 0 ? fluxTag : 1;   // QBX-485
            fluxTag = 0;
        } else if( fluxTag == 0 ) fluxTag = 1;
    }

    // QBX-454: THE TAIL'S MASK - every tail track and everything below it
    // (its live children, recursively), and the one track that sums the tail
    // tracks. The pump sums the worker's buffer there, so the tail tracks must
    // share it; a plan whose do not (or whose tail tracks are bogus) keeps no
    // tail and renders as any other plan.
    tailMask.assign( tracks.size(), 0 );
    tailParent = -1;
    if( !tailTracks.empty() ) {
        std::vector<int> parentOf( tracks.size(), -1 );
        for( std::size_t i = 0; i < tracks.size(); ++i )
            for( int child : tracks[i].liveChildren )
                if( child >= 0 && child < (int)tracks.size() ) parentOf[(std::size_t)child] = (int)i;
        bool ok = true;
        bool first = true;
        for( int tt : tailTracks ) {
            if( tt < 0 || tt >= (int)tracks.size() ) { ok = false; break; }
            const int p = parentOf[(std::size_t)tt];
            if( first ) { tailParent = p; first = false; }
            else if( p != tailParent ) { ok = false; break; }
            if( p < 0 && tt != outputTrack ) { ok = false; break; }
        }
        if( ok ) {
            std::vector<int> stack( tailTracks.begin(), tailTracks.end() );
            while( !stack.empty() ) {
                const int i = stack.back();
                stack.pop_back();
                if( tailMask[(std::size_t)i] ) continue;
                tailMask[(std::size_t)i] = 1;
                for( int child : tracks[(std::size_t)i].liveChildren )
                    if( child >= 0 && child < (int)tracks.size() ) stack.push_back( child );
            }
            // The parent itself is the pump's (it sums the others too).
            if( tailParent >= 0 && tailMask[(std::size_t)tailParent] ) ok = false;
        }
        if( !ok ) {
            TW_LOGW( "playback", "[live] the plan's tail tracks do not share one parent "
                     "outside the tail; no pre-rendered tail" );
            tailTracks.clear();
            tail.reset();
            tailMask.assign( tracks.size(), 0 );
            tailParent = -1;
        }
    }

    // Two planar blocks per track: the insert chain ping-pongs between them,
    // because twPluginSlotProcessor::render() forbids `in` and `out` aliasing.
    std::size_t total = 0;
    scratch_.base.reserve( tracks.size() );
    for( twLiveTrackPlan &t : tracks ) {
        if( t.channels < 1 ) t.channels = 1;
        scratch_.base.push_back( total );
        total += (std::size_t)t.channels * 2u * (std::size_t)blockFrames;
    }
    scratch_.arena.assign( total, 0.0f );

    // PROPOSAL 60 M10: THE DELAY LINES, sized here so the pump never
    // allocates. An alignment line per delayed track, and a bypass line per
    // latent insert (D13: a bypassed insert's copy is delayed by its latency,
    // and the pump's own bypass is an undelayed copy). Capacity = the delay
    // plus one block, so the oldest frame a block reads is still there.
    //
    // QBX-493 (shell inv. 98 item 4 as amended; the author's `live-alignment-
    // history-always-running`): EVERY live track with an identity has its
    // alignment line, at delay 0 too - the plan's output as well, which is
    // a child of the next plan's sum when a second top-level member arrives
    // (one top-level member is the output itself) - and it holds the newest
    // kMaxPreRollSeconds of the track's output (`alignHistoryFrames`). It is
    // written on every block and carried to the next plan like any line, so
    // a delay that GROWS while playing - 0 -> N at a first latent arm
    // included - reads real history at once and crossfades from the old tap
    // (the undelayed signal at 0) instead of reading silence until the line
    // has filled. A line at delay 0 passes its block through unchanged.
    //
    // QBX-493: EACH LINE OWNS ITS RING, taken from twLiveRingPool here on the
    // main thread - reused, never zero-filled (a line reads only frames it
    // was written, runDelayLine) - so the pump can move a ring from the plan
    // it replaces into this one at adoption instead of copying 4 s of it.
    scratch_.lines.clear();
    {
        const std::size_t hist = alignHistoryFrames();
        auto alwaysAlign = [&]( int ti ) {
            const twLiveTrackPlan &t = tracks[(std::size_t)ti];
            return hist > 0 && t.key != 0 && !t.positional;
        };
        auto add = [&]( int ti, int slot, std::uint32_t delay ) {
            const twLiveTrackPlan &t = tracks[(std::size_t)ti];
            DelayLine l;
            l.key      = t.key;
            l.track    = ti;
            l.slot     = slot;
            l.channels = t.channels;
            l.delay    = delay;
            l.cap      = std::max<std::size_t>( (std::size_t)delay,
                                                slot < 0 && alwaysAlign( ti ) ? hist : 0u )
                         + (std::size_t)blockFrames;
            scratch_.lines.push_back( std::move( l ) );
        };
        // The previous plan's line for (key, slot), if any: it keeps a line
        // alive at delay 0 and widens this one to hold its tap.
        auto prevLine = [previous]( std::uint64_t key, int slot ) -> const DelayLine * {
            return carrySource( previous, key, slot );
        };
        auto want = [&]( int ti, int slot, std::uint32_t delay ) {
            const DelayLine *pl = prevLine( tracks[(std::size_t)ti].key, slot );
            if( delay == 0 && !pl && !( slot < 0 && alwaysAlign( ti ) ) ) return;
            add( ti, slot, delay );
            DelayLine &l = scratch_.lines.back();
            if( pl && (std::size_t)pl->delay + (std::size_t)blockFrames > l.cap )
                l.cap = (std::size_t)pl->delay + (std::size_t)blockFrames;
        };
        for( std::size_t i = 0; i < tracks.size(); ++i ) {
            const twLiveTrackPlan &t = tracks[i];
            want( (int)i, -1, t.alignDelay );
            for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
                const std::uint32_t lat = t.inserts[k] ? t.inserts[k]->latencyFrames() : 0u;
                want( (int)i, (int)k, lat );
            }
        }
        for( DelayLine &l : scratch_.lines ) {
            l.ring = twLiveRingPool::take( l.cap * (std::size_t)l.channels );
            l.buf  = l.ring.get();
        }
    }

    // TWO blocks by default: one for the block the RT is on, one of slack for
    // a late pump wake-up. 0 is a legal explicit value (see the header).
    if( leadFrames < 0 ) leadFrames = 2 * blockFrames;
    return true;
}

void twLivePlan::computeLatency( bool constrainOn, bool backingFixed )
{
    constrain = constrainOn;
    const std::size_t n = tracks.size();
    for( twLiveTrackPlan &t : tracks ) {
        t.parent = -1;
        t.ownLatency = t.linLatency = t.livePath = t.alignDelay = 0;
        t.inputOffset = 0;
        t.frozenOffsets.assign( t.frozenInputs.size(), 0 );
        t.insertLin.assign( t.inserts.size(), 0 );
        t.faderLin = 0;
    }
    for( std::size_t i = 0; i < n; ++i )
        for( int c : tracks[i].liveChildren )
            if( c >= 0 && c < (int)n ) tracks[(std::size_t)c].parent = (int)i;

    // own and livePath, children first (the vector is topological; finalize()
    // proves it). A positional child is aligned by its read position, so it
    // neither raises its parent's linLatency nor gets a delay line.
    for( std::size_t i = 0; i < n; ++i ) {
        twLiveTrackPlan &t = tracks[i];
        std::uint32_t lin = 0;
        for( int c : t.liveChildren ) {
            if( c < 0 || c >= (int)i ) continue;
            const twLiveTrackPlan &ch = tracks[(std::size_t)c];
            // QBX-434: an audition hold's member moves nothing above it.
            if( !ch.positional && !ch.unaligned ) lin = std::max( lin, ch.livePath );
        }
        // QBX-426 (D10): each insert's lag is the live path in front of it,
        // read in the SAME pass as `own` (one latencyFrames() read per slot).
        std::uint32_t own = 0;
        for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
            t.insertLin[k] = lin + own;
            if( t.inserts[k] ) own += t.inserts[k]->latencyFrames();
        }
        t.ownLatency = own;
        t.linLatency = lin;
        t.livePath   = own + lin;
        t.faderLin   = t.livePath;
    }
    for( std::size_t i = 0; i < n; ++i )
        for( int c : tracks[i].liveChildren ) {
            if( c < 0 || c >= (int)n ) continue;
            twLiveTrackPlan &ch = tracks[(std::size_t)c];
            const std::uint32_t lin = tracks[i].linLatency;
            ch.alignDelay = ch.positional ? 0u
                          : ch.unaligned  ? ( lin > ch.livePath ? lin - ch.livePath : 0u )
                                          : lin - ch.livePath;
        }

    liveLatency  = ( outputTrack >= 0 && outputTrack < (int)n )
                       ? tracks[(std::size_t)outputTrack].livePath : 0u;
    backingDelay = ( constrain || backingFixed ) ? 0u : liveLatency;

    // S(t): the frames between material entering t's SUM and leaving the plan
    // (t's inserts, its own alignment line, and everything above it). Parents
    // come later in the vector, so it is filled back to front. Material read at
    // pos + x into t's sum leaves the plan at pos + S(t) as the material of
    // pos + x - path(input); for it to be the material of (out - D):
    //     x = path(input) + S(t) - D
    // which, with constrain off, is path(input) - t.linLatency: the frozen
    // input lands on the live children's alignment. The metronome is the same
    // with path 0.
    std::vector<std::int64_t> S( n, 0 );
    for( std::size_t r = n; r-- > 0; ) {
        const twLiveTrackPlan &t = tracks[r];
        std::int64_t v = (std::int64_t)t.ownLatency + (std::int64_t)t.alignDelay;
        if( t.parent > (int)r && t.parent < (int)n ) v += S[(std::size_t)t.parent];
        S[r] = v;
    }
    const std::int64_t D = (std::int64_t)backingDelay;
    for( std::size_t i = 0; i < n; ++i ) {
        twLiveTrackPlan &t = tracks[i];
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            const std::int64_t path = t.frozenInputs[k]
                                          ? (std::int64_t)t.frozenInputs[k]->pathLatencyFrames() : 0;
            t.frozenOffsets[k] = path + S[i] - D;
        }
        if( t.positional ) t.inputOffset = S[i] - D;
    }
}

twLivePlan::DelayLine *twLivePlan::findDelayLine( int track, int slot ) const
{
    for( DelayLine &l : scratch_.lines )
        if( l.track == track && l.slot == slot ) return &l;
    return nullptr;
}

twLivePlan::DelayLine *twLivePlan::carrySource( const twLivePlan *prev, std::uint64_t key,
                                               int slot )
{
    if( !prev || key == 0 ) return nullptr;
    for( DelayLine &l : prev->scratch_.lines )
        if( l.key == key && l.slot == slot ) return &l;
    return nullptr;
}

void twLivePlan::runDelayLine( DelayLine &line, float *const *io, idx_t channels,
                               length_t frames )
{
    // QBX-502 (plan 61 M4): the alignment or bypass line is a STREAM record;
    // its block is the record's stream step - written at the frontier, read
    // back through the line's tap (its crossfade and fade-in), bit for bit
    // what this function always did.
    line.streamStep( line, io, channels, frames );
}

namespace {
std::atomic<std::uint64_t> gCarryCopied{ 0 };
std::atomic<std::uint64_t> gCarrySwaps{ 0 };
std::atomic<std::uint64_t> gPlansDestroyed{ 0 };
}  // namespace

std::uint64_t twLivePlan::carryCopiedFrames() { return gCarryCopied.load( std::memory_order_relaxed ); }
std::uint64_t twLivePlan::carrySwaps()        { return gCarrySwaps.load( std::memory_order_relaxed ); }
std::uint64_t twLivePlan::plansDestroyed()    { return gPlansDestroyed.load( std::memory_order_relaxed ); }

twLivePlan::Scratch::~Scratch()
{
    if( !lines.empty() || !arena.empty() )
        gPlansDestroyed.fetch_add( 1, std::memory_order_relaxed );
}

unsigned twLivePlan::carryDelayLine( const DelayLine *from, DelayLine &to,
                                     std::uint32_t fadeFrames )
{
    return carryDelayLine( const_cast<DelayLine *>( from ), to, fadeFrames, CarryMode::Copy );
}

unsigned twLivePlan::carryDelayLine( DelayLine *from, DelayLine &to,
                                     std::uint32_t fadeFrames, CarryMode mode )
{
    if( !to.buf || to.cap == 0 ) return 0u;
    // QBX-502 (plan 61 M4): `to` CONTINUES `from`'s stream record - the same
    // identity in the next plan. It takes the newest frames `from` holds
    // WITH THEIR STREAM INDICES (`frontier`, and `floor` h frames below it)
    // and the part of them that is this timeline's. With no `from` the
    // stream ran undelayed before: `to` holds nothing (floor = frontier).
    std::size_t   h  = 0;
    std::uint64_t tl = 0;
    offset_t      f  = to.frontier;
    if( from && from->buf && from->cap > 0 && mode == CarryMode::Swap && from->ring && to.ring &&
        from->cap == to.cap && from->channels == to.channels ) {
        // QBX-493: THE RING MOVES. `to` takes `from`'s ring with its indices
        // and its counts; `from` takes `to`'s fresh one and holds nothing
        // (held() 0: no read reaches into it, and a later carry from it
        // copies none). One owner each, before and after.
        std::swap( from->ring, to.ring );
        std::swap( from->buf, to.buf );
        h  = (std::size_t)std::min<std::uint64_t>( (std::uint64_t)to.cap, from->held() );
        tl = std::min<std::uint64_t>( (std::uint64_t)h, from->timeline );
        f  = from->frontier;
        from->forget();
        gCarrySwaps.fetch_add( 1, std::memory_order_relaxed );
    } else if( from && from->buf && from->cap > 0 ) {
        // The newest h frames of `from`, each to the same stream index in
        // `to`'s ring. QBX-452: only what `from` really holds, which it
        // counts itself (its tap's `run` counts frames since ITS adoption: a
        // plan adopted and replaced with no block between had run 0 and threw
        // the history away). QBX-493: only those frames are copied, in at
        // most two runs per side; nothing past them is read.
        h = (std::size_t)std::min<std::uint64_t>( std::min( from->cap, to.cap ), from->held() );
        f = from->frontier;
        const idx_t nch = std::min( from->channels, to.channels );
        for( idx_t c = 0; c < nch; ++c ) {
            const float *src = from->channel( c );
            float       *dst = to.channel( c );
            std::size_t r    = from->at( f - (offset_t)h );
            std::size_t wi   = to.at( f - (offset_t)h );
            std::size_t left = h;
            while( left > 0 ) {
                const std::size_t k = std::min( { left, from->cap - r, to.cap - wi } );
                std::copy( src + r, src + r + k, dst + wi );
                left -= k;
                r  = ( r + k ) % from->cap;
                wi = ( wi + k ) % to.cap;
            }
        }
        // A channel `from` did not have holds nothing: it is silence, which
        // the read rule cannot tell from history - so it is written.
        for( idx_t c = nch; c < to.channels && h > 0; ++c )
            std::fill( to.channel( c ), to.channel( c ) + to.cap, 0.0f );
        tl = std::min<std::uint64_t>( (std::uint64_t)h, from->timeline );
        gCarryCopied.fetch_add( (std::uint64_t)h * (std::uint64_t)nch, std::memory_order_relaxed );
    }
    to.frontier = f;
    to.floor    = f - (offset_t)h;
    to.run      = 0;
    // QBX-442: the part of it that is this timeline's, carried the same way.
    to.timeline = tl;
    // With no line before, the stream ran UNDELAYED: tap 0 is the old tap.
    const std::uint32_t oldDelay = from ? from->delay : 0u;
    to.validFrom = to.delay > h ? (std::uint64_t)( to.delay - h ) : 0u;
    to.fadeFromDelay = 0;
    to.fadeLen       = 0;
    to.fadeDone      = 0;
    if( fadeFrames > 0 && ( oldDelay != to.delay || to.validFrom > 0 ) ) {
        to.fadeFromDelay = oldDelay;
        to.fadeLen       = fadeFrames;
        to.fadeDone      = oldDelay != to.delay ? 0u : fadeFrames;
    }
    unsigned out = 0;
    if( to.delay > oldDelay ) out |= kCarryGrew;
    if( to.validFrom > 0 )    out |= kCarryHole;
    return out;
}

float *twLivePlan::scratch( int track, int which ) const
{
    if( track < 0 || track >= (int)scratch_.base.size() ) return nullptr;
    if( which != 0 && which != 1 ) return nullptr;
    const twLiveTrackPlan &t = tracks[(std::size_t)track];
    const std::size_t half = (std::size_t)t.channels * (std::size_t)blockFrames;
    return scratch_.arena.data() + scratch_.base[(std::size_t)track]
           + (std::size_t)which * half;
}

namespace twlive {

twMasterShape checkMasterShape( const twMixer *mixer, const twRewire *root,
                                idx_t width, const twMasterChainState &chain )
{
    twMasterShape out;
    auto closure = [&out]( const char *why ) {
        out.mode   = twMasterMode::Closure;
        out.reason = why;
        return out;
    };
    auto laneClosure = [&out]( const char *why ) {
        out.mode           = twMasterMode::Closure;
        out.reason         = why;
        out.fromMasterLane = true;   // renderable by the pump (M3)
        return out;
    };

    if( !mixer ) return closure( "no master mixer" );
    if( !root )  return closure( "no master rewire" );
    if( width < 1 ) width = 1;

    // 1. The SUM must be a sum, at the project's width. A mixer rendering a
    //    different number of channels than the root publishes is not the shape
    //    the algebra was derived for.
    if( mixer->getOutputChannels() != width )
        return closure( "master mixer width != project width" );
    if( root->getOutputChannels() != width )
        return closure( "master rewire width != project width" );

    // 2. UNITY. Every wired input contributes at exactly 0 dB; anything else is
    //    a per-input scale, and `master(a u b) == master(a) + master(b)` still
    //    holds for a LINEAR scale — but a scale is a fader, faders grow curves,
    //    and the moment one is automated the equality is over. The precondition
    //    is deliberately strict: it costs one re-check per plan build and it is
    //    the only thing standing between the split and a silent doubling.
    for( idx_t i = 0; i < mixer->getNInputs(); ++i ) {
        const double db = mixer->inputLevel( i );
        if( std::fabs( db ) > 1e-9 )
            return closure( "a master input level is not unity" );
    }

    // 3. IDENTITY MAP. An empty map IS the identity; an explicit one has to
    //    spell it out.
    const std::vector<idx_t> map = root->channelMap();
    if( !map.empty() ) {
        if( (idx_t)map.size() != width )
            return closure( "master rewire map is not the project width" );
        for( idx_t c = 0; c < width; ++c )
            if( map[(std::size_t)c] != c )
                return closure( "master rewire map is not the identity" );
    }

    // 4. THE MASTER LANE ITSELF (proposal 45 D4a). Checked LAST so the older,
    //    cheaper reasons keep their own wording, and stated as four distinct
    //    reasons rather than one: whoever reads the refusal in the status line
    //    needs to know which of their master controls turned monitoring off.
    if( chain.insertCount > 0 )
        return laneClosure( "the master lane has inserts" );
    if( chain.muted )
        return laneClosure( "the master lane is muted" );
    if( chain.automated )
        return laneClosure( "the master lane's volume or mute is automated" );
    if( chain.gainDb < -1e-9 || chain.gainDb > 1e-9 )
        return laneClosure( "the master fader is not at unity" );
    if( chain.pan != 0.0 )
        return laneClosure( "the master lane is panned" );
    if( chain.panAutomated )
        return laneClosure( "the master lane's pan is automated" );

    return out;   // LinearSplit
}

std::uint64_t backingFlipEpoch( std::uint64_t before, std::uint64_t after,
                                std::uint64_t alignEpoch, std::uint64_t served )
{
    std::uint64_t fe = 0;
    if( after != before ) fe = after;
    if( alignEpoch > served ) fe = std::max( fe, alignEpoch );
    return fe;
}

std::uint64_t ringGateEpoch( std::uint64_t planFlipEpoch, std::uint64_t rootEpochAfter )
{
    if( planFlipEpoch == 0 ) return 0;
    return std::max( planFlipEpoch, rootEpochAfter );
}

}  // namespace twlive
