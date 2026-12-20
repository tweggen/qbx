#include "tw/plugins/twplugininsert.h"
#include "tw/plugins/twplugin.h"
#include "tw/plugins/twpluginslotproc.h"
#include "tw/graph/tw303aenv.h"
#include "tw/pages/io_vector.h"
#include "tw/core/twlog.h"
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace audio {

twPluginInsert::twPluginInsert( tw303aEnvironment &env,
                               std::shared_ptr<twPluginSlotProcessor> processor )
    : twComponent( env ), proc_( std::move( processor ) )
{
    // allocPlugs() / createOutputLatches() run from init(), which is also where
    // this insert registers itself with the processor (shared_from_this() is not
    // available yet here).
}

twPluginInsert::twPluginInsert( tw303aEnvironment &env,
                               std::unique_ptr<twPlugin> plugin )
    : twComponent( env )
{
    // Standalone form: wrap the already-built plugin in a private processor.
    // The channel count is the plugin's own input count, so a 2->2 plugin sees a
    // coherent pair — which is what the host-side chunking gate in plugins_test
    // exercises.
    twPluginIoLayout io{};
    if( plugin ) io = plugin->ioLayout();

    // The factory hands out the pre-built instance exactly once; a second call
    // (which only the dual-mono mapping makes, and this shape never selects it)
    // returns nullptr rather than a silent duplicate.
    auto held = std::make_shared<std::unique_ptr<twPlugin>>( std::move( plugin ) );
    proc_ = std::make_shared<twPluginSlotProcessor>(
        env,
        [held]() -> std::unique_ptr<twPlugin> {
            if( *held ) return std::move( *held );
            return nullptr;
        },
        io );
    proc_->setChannelCount( std::max<idx_t>( 1, (idx_t)io.audioInputs ) );
}

twPluginInsert::~twPluginInsert() = default;

idx_t twPluginInsert::getOutputChannels() const
{
    if( !proc_ ) return 1;
    const idx_t n = proc_->channelCount();
    return n > 0 ? n : 1;
}

void twPluginInsert::init()
{
    twComponent::init();

    // Registering here (not in the constructor) because the processor holds the
    // insert WEAKLY and therefore needs a real shared_ptr, which only exists once
    // make_shared has returned.
    if( proc_ )
        proc_->attachTap( std::static_pointer_cast<twPluginInsert>( shared_from_this() ) );
}

void twPluginInsert::createOutputLatches()
{
    // ONE port: the channel dimension is in the page, not in the patch bay.
    pOutputLatches_.resize( 1 );
    pOutputLatches_[0] = std::make_shared<twStreamingLatch>( shared_from_this(), 0, 4096 );
}

// ------------------------------------------------------------------ controls

void twPluginInsert::setBypass( bool bypass )
{
    // Forwarded to the shared processor, so the page invalidation that makes the
    // toggle audible happens in exactly one place.
    if( proc_ ) proc_->setBypass( bypass );
}

bool twPluginInsert::getBypass() const
{
    return proc_ ? proc_->bypass() : false;
}

void twPluginInsert::setKeySource( const std::shared_ptr<twComponent> &source )
{
    // setInput() records the PRODUCER of the plug it installs as this
    // component's teardown "parent" (twComponent::parentComponent_ /
    // myInputIndex_), and unwiring clears it. That bookkeeping belongs to the
    // main input; a key wired or unwired after it must not overwrite it, or
    // teardown would call removeInput(1) on the key's source.
    std::weak_ptr<twComponent> parent;
    idx_t                      parentIdx;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        parent    = parentComponent_;
        parentIdx = myInputIndex_;
    }
    if( source ) {
        setInput( kKeyPort, source->linkOutput( 0 ) );
    } else {
        setInput( kKeyPort, nullptr );
    }
    {
        std::lock_guard<std::mutex> lock( mutex() );
        parentComponent_ = parent;
        myInputIndex_    = parentIdx;
    }
    if( proc_ )
        proc_->setKeyChannels( source ? std::max<idx_t>( 1, source->getOutputChannels() ) : 0 );
}

bool twPluginInsert::keyWired() const
{
    return getInputPlug( kKeyPort ) != nullptr;
}

twPlugin *twPluginInsert::getPlugin() const
{
    return proc_ ? proc_->plugin() : nullptr;
}

void twPluginInsert::reset()
{
    // Deliberately does NOT reset the plugin. twComponent::freezePage_nolock
    // calls reset() on every page discontinuity; whether the DSP may actually
    // continue is the processor's own lastEnd_ bookkeeping, which knows the
    // POSITIONS this one does not.
}

int twPluginInsert::seekTo( offset_t offset )
{
    // freezePage_nolock() calls seekTo(page->startPosition) immediately before
    // the render, INSIDE the component's cursorMutex_ — which is how the render
    // learns the page position its signature does not carry.
    //
    // The seek is deliberately NOT forwarded upstream: this insert reads its
    // producer positionally (fetchInputPage(0, pageStart)), so moving the
    // producer's cursor from here would only race the producer's own freeze.
    // twPluginChain::seekTo follows the same rule.
    renderPos_.store( offset, std::memory_order_relaxed );
    return 0;
}

// ---------------------------------------------------------------- upstream

length_t twPluginInsert::pullInputStreaming( sample_t *dst, length_t len )
{
    if( !dst || len <= 0 ) return 0;

    std::shared_ptr<twLatchOutput> plug;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        if( !pInputPlugs_.empty() ) plug = pInputPlugs_[0];
    }                                   // <-- lock released BEFORE the pull
    if( !plug ) return 0;

    auto *input = static_cast<twLatchStreamingOutput *>( plug.get() );
    return input->readStreamingData( dst, len );
}

// ------------------------------------------------------------------ the render

// The shared core. Gather every channel of the upstream PAGE (§4.4 rule 2, with
// rule 1's clamp so a narrower producer plays on every channel), then ONE
// process() sweep over all of them.
//
// The gather is a copy rather than a set of pointers into the producer's page,
// for one reason: the page may be SHORTER than the render (a clip running out
// mid-page), and zero-padding the tail would mean writing into somebody else's
// page. It replaces the processor's old per-bus busIn_/busOut_ pair, so the
// total scratch across a slot went down, not up.
length_t twPluginInsert::renderCore_( sample_t **outCh, idx_t nCh,
                                      offset_t startPos, length_t frames,
                                      bool positional,
                                      std::shared_ptr<twOutputPage> *aux )
{
    if( !outCh || nCh <= 0 || frames <= 0 || !proc_ ) return 0;

    const std::size_t stride = (std::size_t)frames;
    if( gatherStride_ != stride || gather_.size() < (std::size_t)nCh * stride ) {
        gather_.assign( (std::size_t)nCh * stride, 0.0f );
        gatherStride_ = stride;
    }
    if( (idx_t)inPtrs_.size() < nCh ) inPtrs_.resize( (std::size_t)nCh );

    // THE EFFECT PRE-ROLL'S INPUT (QBX-400, plugins inv. 40): a LATENT effect
    // on a page that does not continue its last one is run over the upstream's
    // [P - K, P) before the page, or its delay line is empty at P and the page
    // starts with `latency` frames of silence. The processor says whether and
    // how much; it decides again under its lock and ignores a stale length.
    // Gathered BEFORE the page's own read and in ascending order, so this
    // reader's hint ends P - 1 -> P and a producer the legacy pull renders
    // still chains across the boundary. The pages are in the plan (planPage()
    // below), so under the scheduler they are bound, not plan misses. A page
    // that cannot be had is silence, as for the page's own input.
    // Proposal 60 M5: the main input is an OFFSET READ by mainAlign (the key
    // is later than it), so everything this render reads of port 0 -- the
    // pre-roll's window, the page itself, a bypass copy -- sits mainAlign
    // frames earlier in the producer. 0 is M4's read.
    const offset_t mainAlign =
        positional ? (offset_t)mainAlign_.load( std::memory_order_acquire ) : 0;
    const offset_t inPos = startPos - mainAlign;

    const sample_t *const *preIn = nullptr;
    length_t preLen = positional ? proc_->effectPreRollFrames( startPos, env.getSRate() ) : 0;
    if( preLen > 0 ) preIn = gatherPreRoll_( inPos, preLen, nCh );

    // D13 (proposal 60 M4): A BYPASSED PLUGIN KEEPS ITS LATENCY. The processor
    // copies input to output while bypassed, so handing it the upstream from
    // P - latency instead of P IS the delayed copy: the bypassed insert's
    // output is its input `latency` frames late, exactly where the plugin's
    // own output would sit, and a toggle moves nothing in time. An offset read
    // like a sum's (two pages at most, both in the plan), so it holds no state
    // and needs no pre-roll. 0 -- not bypassed, or no latency -- is the
    // pre-M4 gather below.
    const std::uint32_t bypassDelay = positional ? proc_->bypassDelayFrames() : 0u;
    if( bypassDelay > 0 || mainAlign > 0 ) {
        gatherDelayed_( 0, inPos - (offset_t)bypassDelay, frames, nCh,
                        gather_.data(), stride );
        for( idx_t c = 0; c < nCh; ++c )
            inPtrs_[c] = gather_.data() + (std::size_t)c * stride;
    } else {
        std::shared_ptr<twOutputPage> up = fetchInputPage( 0, startPos );
        const bool haveUp = up && up->validAspects != 0 && up->startPosition == startPos;
        const length_t m = haveUp
            ? std::min<length_t>( frames, (length_t)up->validFrames )
            : 0;

        for( idx_t c = 0; c < nCh; ++c ) {
            sample_t *dst = gather_.data() + (std::size_t)c * stride;
            if( m > 0 ) {
                const sample_t *s = up->channelPtr( twPageClampChannel( *up, c ) );
                std::copy( s, s + m, dst );
            }
            if( m < frames ) std::fill( dst + m, dst + frames, 0.0f );
            inPtrs_[c] = dst;
        }
    }

    // THE KEY (proposal 55 D5): port 1's page at the same position, gathered
    // exactly like the main input. Read only while the processor says the
    // slot is keyed; its width is handed along, so a key gathered under one
    // width is never mapped by a mapping decided for another (render() feeds
    // silence then).
    const sample_t *const *key = nullptr;
    const idx_t keyCh = proc_->keyChannels();
    if( keyCh > 0 ) {
        if( keyGatherStride_ != stride || keyGather_.size() < (std::size_t)keyCh * stride ) {
            keyGather_.assign( (std::size_t)keyCh * stride, 0.0f );
            keyGatherStride_ = stride;
        }
        if( (idx_t)keyPtrs_.size() < keyCh ) keyPtrs_.resize( (std::size_t)keyCh );
        // Proposal 60 M5 (D5): the key ALIGNED with the main input -- an
        // offset read by keyAlign when the main input is the later one. 0
        // is the pre-M5 read at the page's own position.
        const offset_t keyAlign =
            positional ? (offset_t)keyAlign_.load( std::memory_order_acquire ) : 0;
        if( keyAlign > 0 ) {
            gatherDelayed_( kKeyPort, startPos - keyAlign, frames, keyCh,
                            keyGather_.data(), stride );
            for( idx_t c = 0; c < keyCh; ++c )
                keyPtrs_[c] = keyGather_.data() + (std::size_t)c * stride;
        } else {
            std::shared_ptr<twOutputPage> kp = fetchInputPage( kKeyPort, startPos );
            const bool haveKey = kp && kp->validAspects != 0 && kp->startPosition == startPos;
            const length_t km = haveKey
                ? std::min<length_t>( frames, (length_t)kp->validFrames )
                : 0;
            for( idx_t c = 0; c < keyCh; ++c ) {
                sample_t *dst = keyGather_.data() + (std::size_t)c * stride;
                if( km > 0 ) {
                    const sample_t *s = kp->channelPtr( twPageClampChannel( *kp, c ) );
                    std::copy( s, s + km, dst );
                }
                if( km < frames ) std::fill( dst + km, dst + frames, 0.0f );
                keyPtrs_[c] = dst;
            }
        }
        key = keyPtrs_.data();
    }

    // D10 (M4): the parameter lanes at P - Lin. Lin is published by the
    // latency walk on the main thread; 0 behind no latency (inv. 7).
    const std::uint32_t lag =
        positional ? inputLatency_.load( std::memory_order_acquire ) : 0u;
    // QBX-476 (plugins inv. 73): THE PRE-ROLL IS ASKED FOR AGAIN WHEN A
    // RESTART RESET THE RUN IN BETWEEN. preLen was decided above, before the
    // gather; rendering the upstream page here takes long enough for the
    // latency poll to honour a restart, which empties the effect and makes
    // this page a fresh run. The processor then renders nothing and says how
    // much it wants; it is gathered (the window's pages are in the plan, so
    // already rendered) and the page rendered again. A second race renders
    // without, as before (the null on the second call).
    length_t wanted = 0;
    proc_->render( inPtrs_.data(), outCh, frames, startPos, positional,
                   env.getSRate(), aux, key, keyCh, preIn, preLen, lag, nullptr,
                   positional ? &wanted : nullptr );
    if( wanted > 0 ) {
        preIn = gatherPreRoll_( inPos, wanted, nCh );
        proc_->render( inPtrs_.data(), outCh, frames, startPos, positional,
                       env.getSRate(), aux, key, keyCh, preIn, wanted, lag );
    }
    return frames;
}

// The effect pre-roll's input (QBX-400, plugins inv. 40): the upstream's
// [inPos - preLen, inPos), every channel, silence where a page cannot be had
// or before the timeline. Into preGather_; returns prePtrs_.
const sample_t *const *twPluginInsert::gatherPreRoll_( offset_t inPos, length_t preLen,
                                                        idx_t nCh )
{
    const std::size_t preStride = (std::size_t)preLen;
    if( preGather_.size() < (std::size_t)nCh * preStride )
        preGather_.resize( (std::size_t)nCh * preStride );
    if( (idx_t)prePtrs_.size() < nCh ) prePtrs_.resize( (std::size_t)nCh );
    for( idx_t c = 0; c < nCh; ++c )
        prePtrs_[c] = preGather_.data() + (std::size_t)c * preStride;

    const offset_t cap = (offset_t)twOutputPage::FRAME_CAPACITY;
    const offset_t p0  = inPos - (offset_t)preLen;
    for( offset_t ps = twFloorAlign( p0, cap ); ps < inPos; ps += cap ) {
        const offset_t a = std::max<offset_t>( ps, p0 );
        const offset_t b = std::min<offset_t>( ps + cap, inPos );
        // Before the timeline (an aligned read can reach it): silence.
        std::shared_ptr<twOutputPage> pg = ps >= 0 ? fetchInputPage( 0, ps ) : nullptr;
        const bool ok = pg && pg->validAspects != 0 && pg->startPosition == ps;
        const offset_t v = ok ? std::min<offset_t>( b, ps + (offset_t)pg->validFrames ) : a;
        for( idx_t c = 0; c < nCh; ++c ) {
            sample_t *dst = preGather_.data() + (std::size_t)c * preStride
                          + (std::size_t)( a - p0 );
            if( v > a ) {
                const sample_t *s = pg->channelPtr( twPageClampChannel( *pg, c ) )
                                  + (std::size_t)( a - ps );
                std::copy( s, s + ( v - a ), dst );
            }
            if( b > std::max( v, a ) )
                std::fill( dst + ( std::max( v, a ) - a ), dst + ( b - a ), 0.0f );
        }
    }
    return prePtrs_.data();
}

void twPluginInsert::gatherDelayed_( idx_t port, offset_t from, length_t frames, idx_t nCh,
                                     sample_t *dst, std::size_t stride )
{
    for( idx_t c = 0; c < nCh; ++c ) {
        sample_t *d = dst + (std::size_t)c * stride;
        std::fill( d, d + frames, 0.0f );
    }
    const offset_t cap = (offset_t)twOutputPage::FRAME_CAPACITY;
    const offset_t to  = from + (offset_t)frames;
    for( offset_t ps = twFloorAlign( from, cap ); ps < to; ps += cap ) {
        if( ps < 0 ) continue;              // before the timeline: silence
        std::shared_ptr<twOutputPage> pg = fetchInputPage( port, ps );
        if( !pg || pg->validAspects == 0 || pg->startPosition != ps ) continue;
        const offset_t a = std::max<offset_t>( from, ps );
        const offset_t b = std::min<offset_t>( to, ps + (offset_t)pg->validFrames );
        if( b <= a ) continue;
        for( idx_t c = 0; c < nCh; ++c ) {
            const sample_t *s = pg->channelPtr( twPageClampChannel( *pg, c ) ) + ( a - ps );
            std::copy( s, s + ( b - a ),
                       dst + (std::size_t)c * stride + (std::size_t)( a - from ) );
        }
    }
}

// The key counts as a latency input only while it is wired AND the processor
// reads it (setKeySource() sets both together; a bare setInput(kKeyPort) is
// ignored by the render, so it is ignored here too).
void twPluginInsert::latencyInputs( std::vector<std::shared_ptr<twComponent>> &out ) const
{
    const bool keyed = proc_ && proc_->keyChannels() > 0;
    std::lock_guard<std::mutex> lock( mutex() );
    if( !pInputPlugs_.empty() && pInputPlugs_[0] )
        if( std::shared_ptr<twComponent> p = twProducerOf( pInputPlugs_[0].get() ) )
            out.push_back( std::move( p ) );
    if( keyed && (idx_t)pInputPlugs_.size() > kKeyPort && pInputPlugs_[kKeyPort] )
        if( std::shared_ptr<twComponent> k = twProducerOf( pInputPlugs_[kKeyPort].get() ) )
            out.push_back( std::move( k ) );
}

twComponent::LatencyVisit twPluginInsert::walkLatency( LatencyWalk &walk )
{
    std::shared_ptr<twComponent> mainP, keyP;
    {
        const bool keyed = proc_ && proc_->keyChannels() > 0;
        std::lock_guard<std::mutex> lock( mutex() );
        if( !pInputPlugs_.empty() && pInputPlugs_[0] )
            mainP = twProducerOf( pInputPlugs_[0].get() );
        if( keyed && (idx_t)pInputPlugs_.size() > kKeyPort && pInputPlugs_[kKeyPort] )
            keyP = twProducerOf( pInputPlugs_[kKeyPort].get() );
    }
    LatencyVisit in;
    std::uint32_t pm = 0, pk = 0;
    if( mainP ) {
        const LatencyVisit v = walk.visit( mainP );
        pm = v.path;
        in.moved = in.moved || v.moved;
    }
    if( keyP ) {
        const LatencyVisit v = walk.visit( keyP );
        pk = v.path;
        in.moved = in.moved || v.moved;
    }
    // D5 (M5): the two ports meet at the later one's path.
    in.path = std::max( pm, keyP ? pk : 0u );
    const std::uint32_t ma = in.path - pm;
    const std::uint32_t ka = keyP ? in.path - pk : 0u;

    // Lin moves the automation (D10); the bypass delay moves a bypassed
    // slot's output (D13); an align moves what the plugin is fed (D5). Any
    // of them moving changes this insert's pages.
    const bool linMoved = inputLatency_.exchange( in.path, std::memory_order_acq_rel ) != in.path;
    const std::uint32_t bd = proc_ ? proc_->bypassDelayFrames() : 0u;
    const bool bypassMoved = walkedBypassDelay_.exchange( bd, std::memory_order_acq_rel ) != bd;
    const bool mainMoved = mainAlign_.exchange( ma, std::memory_order_acq_rel ) != ma;
    const bool keyMoved  = keyAlign_.exchange( ka, std::memory_order_acq_rel ) != ka;
    // M8: the insert's OWN latency moving is a move of its output (D7's real
    // change, published at once by SPluginSlot): stale it and, through
    // `moved`, everything downstream on the walk -- and nothing beside it.
    const std::uint32_t own = ownLatencyFrames();
    const bool ownMoved = walkedOwn_.exchange( own, std::memory_order_acq_rel ) != own;

    LatencyVisit me;
    const std::uint64_t p = (std::uint64_t)own + in.path;
    me.path  = p > UINT32_MAX ? UINT32_MAX : (std::uint32_t)p;
    me.moved = in.moved || linMoved || bypassMoved || mainMoved || keyMoved || ownMoved;
    pathLatency_.store( me.path, std::memory_order_release );
    if( me.moved ) bumpContentEpoch();
    return me;
}

twPagePlan twPluginInsert::planPage( offset_t pageStart )
{
    twPagePlan plan = twComponent::planPage( pageStart );   // stamps the epoch first
    if( !proc_ ) return plan;

    // Proposal 60 M5 (D5, T2): an ALIGNED port is an offset read, so its plan
    // is the pages that read touches, not the page at P. The plan is rebuilt
    // in the base's order (port 0's pages, then the key's), each port's pages
    // ascending, the main input's pre-roll or bypass pages first as below.
    // Both aligns 0 -- every unkeyed insert, and every insert of a project
    // with no latent plugin -- leave the pre-M5 plan exactly as it was.
    const offset_t mainAlign = (offset_t)mainAlign_.load( std::memory_order_acquire );
    const offset_t keyAlign  = (offset_t)keyAlign_.load( std::memory_order_acquire );
    if( mainAlign > 0 || keyAlign > 0 ) {
        std::shared_ptr<twComponent> mainP, keyP;
        {
            std::lock_guard<std::mutex> lock( mutex() );
            if( !pInputPlugs_.empty() && pInputPlugs_[0] )
                mainP = twProducerOf( pInputPlugs_[0].get() );
            if( (idx_t)pInputPlugs_.size() > kKeyPort && pInputPlugs_[kKeyPort] )
                keyP = twProducerOf( pInputPlugs_[kKeyPort].get() );
        }
        const offset_t cap = (offset_t)twOutputPage::FRAME_CAPACITY;
        auto span = [&]( std::vector<twPageDep> &deps, const std::shared_ptr<twComponent> &prod,
                         offset_t from, offset_t to ) {
            for( offset_t ps = twFloorAlign( from, cap ); ps < to; ps += cap )
                if( ps >= 0 ) deps.push_back( twPageDep{ prod, ps } );
        };
        plan.deps.clear();
        if( mainP ) {
            const offset_t inPos = pageStart - mainAlign;
            if( const std::uint32_t bd = proc_->bypassDelayFrames() ) {
                span( plan.deps, mainP, inPos - (offset_t)bd, inPos - (offset_t)bd + cap );
            } else {
                const length_t k = twPluginSlotProcessor::effectPreRollLength(
                    proc_->effectLatencyFrames(), pageStart, env.getSRate() );
                // The pre-roll's window and the page's own, as one ascending
                // run: [inPos - k, inPos + N).
                span( plan.deps, mainP, inPos - (offset_t)( k > 0 ? k : 0 ), inPos + cap );
            }
        }
        if( keyP )
            span( plan.deps, keyP, pageStart - keyAlign, pageStart - keyAlign + cap );
        return plan;
    }

    // D13 (M4): a bypassed latent slot reads its upstream over
    // [P - latency, P - latency + N), up to two pages: both are declared, in
    // ascending order and ahead of the base dep (trap T2).
    if( const std::uint32_t bd = proc_->bypassDelayFrames() ) {
        std::shared_ptr<twLatchOutput> plug;
        {
            std::lock_guard<std::mutex> lock( mutex() );
            if( !pInputPlugs_.empty() ) plug = pInputPlugs_[0];
        }
        if( std::shared_ptr<twComponent> producer = twProducerOf( plug.get() ) ) {
            const offset_t cap  = (offset_t)twOutputPage::FRAME_CAPACITY;
            const offset_t from = pageStart - (offset_t)bd;
            std::vector<twPageDep> delayed;
            for( offset_t ps = twFloorAlign( from, cap ); ps < from + cap; ps += cap )
                if( ps >= 0 && ps != pageStart ) delayed.push_back( twPageDep{ producer, ps } );
            plan.deps.insert( plan.deps.begin(), delayed.begin(), delayed.end() );
        }
        return plan;   // a bypassed slot is never pre-rolled
    }

    const length_t k = twPluginSlotProcessor::effectPreRollLength(
        proc_->effectLatencyFrames(), pageStart, env.getSRate() );
    if( k <= 0 ) return plan;

    std::shared_ptr<twLatchOutput> plug;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        if( !pInputPlugs_.empty() ) plug = pInputPlugs_[0];
    }
    std::shared_ptr<twComponent> producer = twProducerOf( plug.get() );
    if( !producer ) return plan;

    // Ascending and AHEAD of the page's own dep: the scheduler expands deps in
    // order, so the producer's P - 1 node exists when its P node looks for a
    // predecessor, and the producer renders the two in order.
    const offset_t cap = (offset_t)twOutputPage::FRAME_CAPACITY;
    std::vector<twPageDep> pre;
    for( offset_t ps = twFloorAlign( pageStart - (offset_t)k, cap ); ps < pageStart; ps += cap )
        pre.push_back( twPageDep{ producer, ps } );
    plan.deps.insert( plan.deps.begin(), pre.begin(), pre.end() );
    return plan;
}

length_t twPluginInsert::renderPageWide( twOutputPage &page, length_t frames,
                                         const sample_t * /*input*/,
                                         length_t /*inputLength*/ )
{
    if( state_.load( std::memory_order_acquire ) == ComponentState::ZOMBIE ) {
        page.fillSilence();
        return 0;
    }

    length_t n = frames;
    if( n > (length_t)page.channelFrames() ) n = (length_t)page.channelFrames();
    if( n <= 0 ) return 0;

    const idx_t nCh = (idx_t)page.channels();
    std::vector<sample_t *> outCh( (std::size_t)nCh );
    for( idx_t c = 0; c < nCh; ++c ) outCh[c] = page.channelPtr( c );

    // THE SIDE PAGE (proposal 55 D2): a routed slot's aux buses come out of
    // the same process() calls and are hung on THIS page before it is
    // published, so main and aux are one cache entry with one stamp.
    std::shared_ptr<twOutputPage> side;
    const length_t got = renderCore_( outCh.data(), nCh, page.startPosition, n, true,
                                      &side );
    page.aux = std::move( side );
    if( got <= 0 ) {
        page.fillSilence();
        return 0;
    }

    // A full page is always claimed, exactly as the pre-M3 insert did: the chain
    // is not the length authority (the render session and the project duration
    // are), and a plugin may legitimately produce tail past its input.
    return n;
}

length_t twPluginInsert::renderFrames( sample_t *output, length_t length,
                                       const sample_t * /*input*/,
                                       length_t /*inputLength*/,
                                       idx_t idx )
{
    if( !output || length <= 0 || idx != 0 || !proc_ ) return 0;

    const offset_t startPos = renderPos_.load( std::memory_order_relaxed );
    sample_t *outCh[1] = { output };
    if( renderCore_( outCh, 1, startPos, length, true ) <= 0 ) {
        std::fill( output, output + length, 0.0f );
    }
    return length;
}

length_t twPluginInsert::renderPageNarrow( twOutputPage &page, length_t frames,
                                           const sample_t * /*input*/,
                                           length_t /*inputLength*/ )
{
    // freezePage_nolock has just seeked to page.startPosition, so the page's
    // own position is the one renderFrames() would have read from renderPos_.
    sample_t *outCh[1] = { page.channelPtr( 0 ) };
    if( frames <= 0 || !proc_ ) return 0;
    std::shared_ptr<twOutputPage> side;
    if( renderCore_( outCh, 1, page.startPosition, frames, true, &side ) <= 0 ) {
        std::fill( outCh[0], outCh[0] + frames, 0.0f );
    }
    page.aux = std::move( side );
    return frames;
}

// ------------------------------------------------------------ legacy pull path

// The streaming pull (twComponent::calcOutputTo). It has no page identity, so
// it cannot claim DSP continuity and passes positional = false.
//
// KNOWN NARROWING, recorded rather than papered over: a plug pull is MONO by
// construction (§4.4 rule 1), so only channel 0 of the input can reach the
// plugin here and the other channels are fed silence. Before B4 the insert had
// one plug per bus and could gather them all. Nothing in the app reaches this
// path — every consumer of a chain goes through freezePage — and a channel-
// coherent plugin driven from a mono seam has no better answer available.
length_t twPluginInsert::calcOutputTo( IOVector& dest, idx_t port )
{
    if( state_.load( std::memory_order_acquire ) == ComponentState::ZOMBIE )
        return dest.fillSilence( 0, dest.length() );

    if( port != 0 || !proc_ )
        return dest.fillSilence( 0, dest.length() );

    const length_t n = dest.length();
    if( n <= 0 ) return 0;

    const idx_t nCh = getOutputChannels();

    std::vector<sample_t> in( (std::size_t)nCh * (std::size_t)n, 0.0f );
    std::vector<sample_t> out( (std::size_t)nCh * (std::size_t)n, 0.0f );
    std::vector<const sample_t *> inPtrs( (std::size_t)nCh );
    std::vector<sample_t *>       outPtrs( (std::size_t)nCh );
    for( idx_t c = 0; c < nCh; ++c ) {
        inPtrs[c]  = in.data()  + (std::size_t)c * (std::size_t)n;
        outPtrs[c] = out.data() + (std::size_t)c * (std::size_t)n;
    }

    const length_t got = pullInputStreaming( in.data(), n );
    if( got < n ) std::fill( in.begin() + std::max<length_t>( got, 0 ), in.begin() + n, 0.0f );

    proc_->render( inPtrs.data(), outPtrs.data(), n, 0, false, env.getSRate() );

    return dest.copyFrom( IOVector::CreateFromBuffer( out.data(), n ), 0, n );
}

// --------------------------------------------------------------- freeze path

std::shared_ptr<twOutputPage> twPluginInsert::freezePage(
    offset_t startPos,
    const sample_t *inputData,
    uint64_t inputOffset,
    length_t inputLength,
    int sampleRate,
    std::shared_ptr<twOutputPage> previousPage )
{
    if( state_.load( std::memory_order_acquire ) == ComponentState::ZOMBIE ) {
        // WIDTH (proposal 36 §7 trap 19, fixed by B4): this override allocates
        // its own pages — here and in the preview path below — and so BYPASSES
        // the width wiring in twComponent::freezePage. Both now carry
        // getOutputChannels(), because the render fork is on the width of the
        // PAGE and a declared-4 component handing itself a width-1 page would
        // render channel 0 and publish it with no refusal.
        auto silencePage =
            std::make_shared<twOutputPage>( (std::uint16_t)getOutputChannels() );
        silencePage->setValidFrames( 0 );
        return silencePage;
    }

    // Preview freezes do not touch the plugin (CONTRACT invariant 6).
    //
    // freezePreviewPage() renders the same graph at a REDUCED rate (1 kHz
    // today) purely to get a waveform envelope. Honouring that rate would
    // re-prepare() — for CLAP, re-activate and reallocate — on every waveform
    // redraw, from a revalidator worker, while playback may be rendering the
    // same instance at the project rate. The envelope does not need the effect,
    // so the preview path forwards the upstream page unchanged. The
    // authoritative freeze always passes env.getSRate()
    // (twComponent::freezePageWithInputs), which is what makes this comparison
    // exact rather than a heuristic. The preview page is deliberately NOT
    // entered into outputPages_ — it is at the wrong rate for anyone else.
    if( sampleRate > 0 && sampleRate != env.getSRate() ) {
        const idx_t nCh = getOutputChannels();
        auto page = std::make_shared<twOutputPage>( (std::uint16_t)nCh );
        page->setStartPosition( startPos );
        page->setValidFrames( 0 );

        std::shared_ptr<twLatchOutput> plug;
        {
            std::lock_guard<std::mutex> lock( mutex() );
            if( !pInputPlugs_.empty() ) plug = pInputPlugs_[0];
        }
        std::shared_ptr<twComponent> producer = twProducerOf( plug.get() );
        if( producer ) {
            std::shared_ptr<twOutputPage> up = producer->freezePage(
                startPos, inputData, inputOffset, inputLength, sampleRate,
                previousPage );
            if( up ) {
                const length_t n = std::min<length_t>(
                    (length_t)up->validFrames,
                    std::min<length_t>( inputLength,
                                        (length_t)page->channelFrames() ) );
                if( n > 0 ) {
                    for( idx_t c = 0; c < nCh; ++c ) {
                        std::memcpy( page->channelPtr( c ),
                                     up->channelPtr( twPageClampChannel( *up, c ) ),
                                     (std::size_t)n * sizeof( sample_t ) );
                    }
                }
                page->setValidFrames( (uint32_t)std::max<length_t>( n, 0 ) );
            }
        }
        page->contentEpoch.store( contentEpochNow() );
        page->setValidAspects( twAspectPreview );
        return page;
    }

    // The authoritative path: let the base class own page identity, the cache,
    // the content-epoch stamping, the RT-thread guard, the stale-predecessor
    // fallback and the readiness gate. The render itself lands in
    // renderPageWide()/renderFrames(), which the base calls with no lock held.
    return twComponent::freezePage( startPos, inputData, inputOffset,
                                    inputLength, sampleRate, previousPage );
}

std::uint32_t twPluginInsert::ownLatencyFrames() const
{
    return proc_ ? proc_->latencyFrames() : 0u;
}

void twPluginInsert::teardown()
{
    state_.store( ComponentState::ZOMBIE, std::memory_order_release );

    if( auto parent = parentComponent_.lock() ) {
        if( myInputIndex_ >= 0 ) {
            parent->removeInput( myInputIndex_ );
        }
    }

    std::vector<std::shared_ptr<twComponent> > depsCopy;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        depsCopy = dependents_;
    }
    for( auto dep : depsCopy ) {
        if( dep ) dep->onDependencyTeardown( shared_from_this() );
    }

    // An insert has no children. The processor outlives it only as long as the
    // model slot still holds it.
}

}  // namespace audio
