
#include <stdio.h>
#include <stdlib.h>
#include "tw/core/twsyslog.h"
#include <vector>
#include <string.h>
#include <math.h>

#include "tw/mix/twmixer.h"
#include <algorithm>
#include <vector>
#include "tw/pages/io_vector.h"
#include "tw/core/twlog.h"
#include <vector>

const char *twMixer::getInputName( idx_t ) const
{
    return "Signal input";
}

const char *twMixer::getOutputName( idx_t ) const
{
    return "Signal sum";
}

int twMixer::seekTo( offset_t offset )
{
    std::lock_guard<std::mutex> lock(mutex());
    return seekTo_nolock(offset);
}

// Caller must hold mutex()
int twMixer::seekTo_nolock( offset_t offset )
{
    // Forward the seek to all input plugs
    for (idx_t i = 0; i < mixerInputs_; ++i) {
        if (i < (idx_t)pInputPlugs_.size() && pInputPlugs_[i]) {
            // twProducerOf absorbs the orphaned-plug case (QBX-155); the
            // null check was missing entirely before it, so a gone producer
            // was a null dereference here too.
            std::shared_ptr<twComponent> comp = twProducerOf( pInputPlugs_[i].get() );
            if (comp) comp->seekTo(offset);
        }
    }
    return 0;
}

void twMixer::init()
{
	twComponent::init();
}

void twMixer::createOutputLatches()
{
#ifdef DEBUG_COMPONENT
	fprintf( sterr, "twMixer::createOutputLatches(): entered." );
#endif
	// use default buffer size
#ifdef DEBUG_COMPONENT
	fprintf( sterr, "twMixer::createOutputLatches(): creating streaming latch..." );
#endif
	pOutputLatches_[0] = std::make_shared<twStreamingLatch>( shared_from_this(), 0, 0 );
#ifdef DEBUG_COMPONENT
	fprintf( sterr, "twMixer::createOutputLatches(): leaving." );
#endif
}

// Phase 3: IOVector-based interface (type-safe, page-backed rendering)
// Phase 2: Lock-free snapshot for audio thread
length_t twMixer::calcOutputTo( IOVector& dest, idx_t idx )
{
    // Fast path: Check if component is being torn down
    if (state_.load(std::memory_order_acquire) == ComponentState::ZOMBIE) {
        return dest.fillSilence(0, dest.length());
    }

    // Snapshot input plugs and properties under brief lock, then release before recursive render
    struct InputSnap { std::shared_ptr<twLatchOutput> plug; float factor; };
    std::vector<InputSnap> inputSnapshot;
    {
        std::lock_guard<std::mutex> lock(mutex());
        inputSnapshot.reserve(mixerInputs_);
        for( idx_t ch = 0; ch < mixerInputs_; ++ch ) {
            float volumeFactor = 0.0f;
            if( inputProperties_ ) {
                volumeFactor = inputProperties_[ch].volumeFactor_;
            }
            if( ch < (idx_t)pInputPlugs_.size() && pInputPlugs_[ch] ) {
                inputSnapshot.push_back({
                    pInputPlugs_[ch],  // Copy shared_ptr (refcount++)
                    volumeFactor
                });
            } else {
                inputSnapshot.push_back({ nullptr, volumeFactor });
            }
        }
    }  // Lock released here; inputSnapshot keeps plugs alive

    // Safe: recursive render can proceed; audio thread can try_to_lock immediately
    std::vector<sample_t> outputBuffer(dest.length(), 0.0f);
    std::vector<sample_t> tmpBuffer(dest.length());
    length_t realRead = 0;

    static int processedChannels = 0;
    int validChannels = 0;
    for( const auto& inp : inputSnapshot ) {
        if( !inp.plug ) continue;
        validChannels++;
        realRead = static_cast<twLatchStreamingOutput*>
            (inp.plug.get())->readStreamingData( tmpBuffer.data(), dest.length() );
        if( realRead != dest.length() ) {
            throw new excStandard( "twMixer::calcOutputTo(): Source did not provide sufficient data." );
        }

        sample_t *pCurr = outputBuffer.data();
        sample_t *pSrc = tmpBuffer.data();
        for( offset_t i = 0; i < (offset_t)dest.length(); i++ ) {
            *pCurr++ += *pSrc++ * inp.factor;
        }
    }

    // Write mixed result to IOVector destination
    if (validChannels == 0) {
        static int emptyCount = 0;
        if (++emptyCount % 100 == 1) {
            TW_LOGD( "mix", "twMixer::calcOutputTo() has no valid input channels (snapshot size=%zu)", inputSnapshot.size() );
        }
    }
    return dest.copyFrom(IOVector::CreateFromBuffer(outputBuffer.data(), realRead), 0, realRead);
}

// --- Proposal 36 B4: the wide sum ------------------------------------------

void twMixer::setChannels( idx_t n )
{
    if( n < 1 ) n = 1;
    if( channels_.exchange( (int) n, std::memory_order_acq_rel ) == (int) n ) {
        return;
    }
    // Every page we have cached is now the wrong shape. §4.5 would already treat
    // them as misses (page->channels() != getOutputChannels()), so this bump is
    // not what makes the change safe — it is what makes it FAST, by re-freezing
    // instead of serving silence until something else invalidates us.
    bumpContentEpoch();
}

// §4.3's shape: one pass, every channel filled, no per-channel loop over a
// cursor-bearing render. A mixer has no cursor of its own — freezePage_nolock
// has already seeked the input streams — so the whole job is: take each wired
// input's PAGE (§4.4 rule 2, so a wide track arrives whole rather than one
// channel at a time), and accumulate.
//
// BYTE-EXACTNESS. Channel 0 must come out of this identically to the pre-B4
// readStreamingData path, which accumulated `out[i] += src[i] * factor` over
// the inputs in ascending index order into a zeroed buffer. That is exactly the
// loop below, in the same order, at the same precision — which is what lets the
// stereo golden stay byte-identical while the whole graph goes wide underneath
// it.
length_t twMixer::renderPageWide( twOutputPage &page, length_t frames,
                                  const sample_t * /*input*/,
                                  length_t /*inputLength*/ )
{
    if( state_.load( std::memory_order_acquire ) == ComponentState::ZOMBIE ) {
        page.fillSilence();
        return 0;
    }

    length_t n = frames;
    if( n > (length_t) page.channelFrames() ) n = (length_t) page.channelFrames();
    if( n <= 0 ) return 0;

    // Snapshot which inputs are wired and at what level, then RELEASE — the
    // pulls below reach the whole upstream graph (fetchInputPage takes mutex()
    // itself, briefly, and must not find it held).
    struct InputSnap { bool wired; float factor; };
    std::vector<InputSnap> snap;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        snap.reserve( (size_t) mixerInputs_ );
        for( idx_t ch = 0; ch < mixerInputs_; ++ch ) {
            const bool wired = ( ch < (idx_t) pInputPlugs_.size() && pInputPlugs_[ch] );
            const float f = inputProperties_ ? inputProperties_[ch].volumeFactor_ : 0.0f;
            snap.push_back( { wired, f } );
        }
    }

    const idx_t nCh = (idx_t) page.channels();
    for( idx_t c = 0; c < nCh; ++c ) {
        sample_t *dst = page.channelPtr( c );
        std::fill( dst, dst + n, 0.0f );
    }

    // PROPOSAL 60 M4: the aligns, read ONCE for the page (see the header).
    // Null is every input at align 0: the loop below is then exactly the
    // pre-M4 one.
    const std::shared_ptr<const std::vector<std::uint32_t>> aligns = alignsSnapshot_();

    for( idx_t i = 0; i < (idx_t) snap.size(); ++i ) {
        if( !snap[i].wired ) continue;

        const std::uint32_t d =
            ( aligns && i < (idx_t) aligns->size() ) ? (*aligns)[(std::size_t) i] : 0u;
        if( d > 0 ) {
            // THE OFFSET READ (proposal 60 §3.1): output frame k is the
            // producer's frame P - d + k. [P - d, P - d + n) spans at most two
            // producer pages, fetched in ascending order so this reader's page
            // chain hint stays sequential. A page before 0 is silence (pages
            // sit on the grid, so one is either wholly before 0 or not at all).
            const float    factor = snap[i].factor;
            const offset_t cap    = (offset_t) twOutputPage::FRAME_CAPACITY;
            const offset_t from   = page.startPosition - (offset_t) d;
            const offset_t to     = from + (offset_t) n;
            for( offset_t ps = twFloorAlign( from, cap ); ps < to; ps += cap ) {
                if( ps < 0 ) continue;
                std::shared_ptr<twOutputPage> src = fetchInputPage( i, ps );
                if( !src || src->validAspects == 0 || src->startPosition != ps ) continue;
                const offset_t a = std::max<offset_t>( from, ps );
                const offset_t b = std::min<offset_t>(
                    to, ps + (offset_t) std::min<std::uint32_t>(
                            src->validFrames, (std::uint32_t) src->channelFrames() ) );
                for( offset_t q = a; q < b; ++q ) {
                    const length_t k = (length_t)( q - from );
                    for( idx_t c = 0; c < nCh; ++c ) {
                        const sample_t *sp = src->channelPtr( twPageClampChannel( *src, c ) );
                        page.channelPtr( c )[k] += sp[q - ps] * factor;
                    }
                }
            }
            continue;
        }

        std::shared_ptr<twOutputPage> src = fetchInputPage( i, page.startPosition );
        if( !src || src->validAspects == 0 ) continue;

        const length_t m = std::min<length_t>( n, (length_t) src->validFrames );
        if( m <= 0 ) continue;

        const float factor = snap[i].factor;
        for( idx_t c = 0; c < nCh; ++c ) {
            sample_t       *dst = page.channelPtr( c );
            const sample_t *s   = src->channelPtr( twPageClampChannel( *src, c ) );
            for( length_t k = 0; k < m; ++k ) {
                dst[k] += s[k] * factor;
            }
        }
    }

    return n;
}

// --- Proposal 60 M4: alignment --------------------------------------------

twComponent::LatencyVisit twMixer::walkLatency( LatencyWalk &walk )
{
    // Per INPUT INDEX, not per producer: the align vector is indexed the way
    // the render reads it. An unwired input carries nothing and aligns 0.
    std::vector<std::shared_ptr<twComponent>> producers;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        producers.resize( (std::size_t) mixerInputs_ );
        for( idx_t i = 0; i < mixerInputs_ && i < (idx_t) pInputPlugs_.size(); ++i )
            if( pInputPlugs_[i] ) producers[(std::size_t) i] = twProducerOf( pInputPlugs_[i].get() );
    }

    LatencyVisit me;
    std::vector<std::uint32_t> paths( producers.size(), 0u );
    std::uint32_t m = 0;
    for( std::size_t i = 0; i < producers.size(); ++i ) {
        if( !producers[i] ) continue;
        const LatencyVisit v = walk.visit( producers[i] );
        paths[i] = v.path;
        if( v.path > m ) m = v.path;
        me.moved = me.moved || v.moved;
    }

    // align(s, i) = max_j path(j) - path(i). All zero publishes NULL, so a
    // project with no latent plugin reads exactly as before M4.
    std::shared_ptr<std::vector<std::uint32_t>> next;
    for( std::size_t i = 0; i < producers.size(); ++i ) {
        if( !producers[i] || paths[i] == m ) continue;
        if( !next ) next = std::make_shared<std::vector<std::uint32_t>>( producers.size(), 0u );
        (*next)[i] = m - paths[i];
    }
    const std::shared_ptr<const std::vector<std::uint32_t>> prev = alignsSnapshot_();
    auto alignAt = []( const std::shared_ptr<const std::vector<std::uint32_t>> &v,
                       std::size_t i ) -> std::uint32_t {
        return ( v && i < v->size() ) ? (*v)[i] : 0u;
    };
    bool alignMoved = false;
    const std::size_t nCmp = std::max( prev ? prev->size() : 0, next ? next->size() : 0 );
    for( std::size_t i = 0; i < nCmp && !alignMoved; ++i )
        alignMoved = alignAt( prev, i ) != alignAt( next, i );
    // The size of a vector is not a value: swap only when an align moved, or
    // when an all-zero vector gives way to null (it cannot, by construction).
    if( alignMoved )
        std::atomic_store( &aligns_, std::shared_ptr<const std::vector<std::uint32_t>>( next ) );

    me.moved = me.moved || alignMoved;
    me.path  = m + ownLatencyFrames();   // own 0: a mixer only sums
    pathLatency_.store( me.path, std::memory_order_release );
    if( me.moved ) bumpContentEpoch();
    return me;
}

bool twMixer::alignLatencyFor( const twComponent *producer, std::uint32_t &align ) const
{
    if( !producer ) return false;
    const std::shared_ptr<const std::vector<std::uint32_t>> a = alignsSnapshot_();
    std::lock_guard<std::mutex> lock( mutex() );
    for( idx_t i = 0; i < mixerInputs_ && i < (idx_t) pInputPlugs_.size(); ++i ) {
        if( !pInputPlugs_[i] ) continue;
        if( twProducerOf( pInputPlugs_[i].get() ).get() != producer ) continue;
        align = ( a && (std::size_t) i < a->size() ) ? (*a)[(std::size_t) i] : 0u;
        return true;
    }
    return false;
}

// T2: an aligned input's read spans two producer pages, and BOTH are declared,
// or the scheduler records a miss and falls back to the recursive pull on every
// page. An input at align 0 is the base plan's one dep at P, in the same order.
twPagePlan twMixer::planPage( offset_t pageStart )
{
    twPagePlan plan;
    plan.component = shared_from_this();
    plan.pageStart = pageStart;
    plan.epoch     = contentEpochNow();

    const std::shared_ptr<const std::vector<std::uint32_t>> aligns = alignsSnapshot_();
    const offset_t cap = (offset_t) twOutputPage::FRAME_CAPACITY;

    std::lock_guard<std::mutex> lock( mutex() );
    for( idx_t i = 0; i < (idx_t) pInputPlugs_.size(); ++i ) {
        const std::shared_ptr<twLatchOutput> &plug = pInputPlugs_[i];
        if( !plug ) continue;
        std::shared_ptr<twComponent> producer = twProducerOf( plug.get() );
        if( !producer ) continue;
        const std::uint32_t d =
            ( aligns && (std::size_t) i < aligns->size() ) ? (*aligns)[(std::size_t) i] : 0u;
        if( d == 0 ) {
            plan.deps.push_back( twPageDep{ std::move( producer ), pageStart } );
            continue;
        }
        const offset_t from = pageStart - (offset_t) d;
        for( offset_t ps = twFloorAlign( from, cap ); ps < from + cap; ps += cap ) {
            if( ps < 0 ) continue;
            plan.deps.push_back( twPageDep{ producer, ps } );
        }
    }
    return plan;
}

// At width 1 the freeze calls this, and the pre-M4 call is the streaming read
// (renderFrames -> calcOutputTo). That stays the path while nothing is aligned;
// an aligned mixer takes the page read, which handles one channel as well as
// many (renderPageWide clamps every read to the page in hand).
length_t twMixer::renderPageNarrow( twOutputPage &page, length_t frames,
                                    const sample_t *input, length_t inputLength )
{
    if( !alignsSnapshot_() )
        return twComponent::renderPageNarrow( page, frames, input, inputLength );
    return renderPageWide( page, frames, input, inputLength );
}

/**
 * Change the level of a given input.
 */
int twMixer::setInputLevel( idx_t i, double volume )
{
    if( i>=mixerInputs_ ) {
        TW_LOGE( "mix", "Unable to set input level of %d>%d.",
                 i, mixerInputs_  );
        return -1;
    }
    if( !inputProperties_ ) {
        TW_LOGE( "mix", "Unable to set input level of %d, no input properties "
                 "allocated yet.",
                 i  );
        return -1;
    }
    inputProperties_[i].volume_ = volume;
    inputProperties_[i].volumeFactor_ = 
        (sample_t) pow( 10., volume/20. );
    // FIXME: Set something to enable float/fixed calculation.
    // TW_LOGD( "mix", "Volume set to %f db, volume factor set to $%x.",
    //         inputProperties_[i].volume_, 
    //         inputProperties_[i].volumeFactor_  );
    return 0;
}

double twMixer::inputLevel( idx_t i ) const
{
    if( i < 0 || i >= mixerInputs_ || !inputProperties_ ) return 0.0;
    return inputProperties_[i].volume_;
}

/**
 * Change the number of mixer inputs.
 * The number of channels can only be shrunken, if there is nothing connected.
 * Technically, the number of inputs never becomes smaller.
 *
 * Thread-safe: acquires lock to prevent concurrent reallocation/access races.
 */
int twMixer::setNInputs( idx_t n )
{
    std::lock_guard<std::mutex> lock(mutex());
    return setNInputs_nolock(n);
}

// Caller must hold mutex()
// CRITICAL: Must be called under lock to prevent use-after-free when
// calcOutputTo() is running concurrently and dereferencing pInputPlugs_ array
// Phase 1: Use shared_ptr vectors to prevent dangling references
int twMixer::setNInputs_nolock( idx_t n )
{
    if( n<=0 ) return -2;
    if( n==mixerInputs_ ) return 0;

    const idx_t oldN = mixerInputs_;

    // Shrinking MUST drop the surplus plugs (this is the old "FIXME: decrease
    // the actual number of channels connected" here). Keeping them wired made a
    // reparented track audible TWICE: SStdMixer::reconnectTracksToMixer rewires
    // only channels [0, nTracks), so a track moved into a folder kept its stale
    // plug in the dropped tail and went on summing straight into the mix
    // alongside its new parent. Safe under the caller's lock — calcOutputTo
    // snapshots pInputPlugs_ under the same mutex.
    // Resize vector (shared_ptr destructs old elements automatically)
    pInputPlugs_.resize(n);

    // (Re)alloc input properties.
    if( !inputProperties_ ) {
        inputProperties_ = (InputProperties *) ::calloc( n, sizeof( InputProperties ) );
    } else {
        inputProperties_ = (InputProperties *) ::realloc( inputProperties_, n*sizeof( InputProperties ) );
        // realloc leaves a GROWN tail uninitialised; a stale volumeFactor_ there
        // would scale a channel by garbage before its first setInputLevel().
        if( inputProperties_ && n > oldN ) {
            ::memset( inputProperties_ + oldN, 0,
                      ( n - oldN ) * sizeof( InputProperties ) );
        }
    }
    mixerInputs_ = n;
    return 0;
}

void twMixer::setBufferSize( length_t len )
{
    std::lock_guard<std::mutex> lock(mutex());
    setBufferSize_nolock(len);
}

// Caller must hold mutex()
// CRITICAL: Lock must be held to prevent use-after-free if
// calcOutputTo_nolock() is reading inBuffer concurrently
void twMixer::setBufferSize_nolock( length_t /* len */ )
{
    if( inBuffer ) free( inBuffer );

    // CRITICAL: Ensure buffer is large enough for page-based rendering.
    // freezePage() requests 65536 samples (256KB page size / sizeof(float)).
    // Even for real-time operation at smaller buffer sizes, we need to accommodate page rendering.
    length_t envSize = env.getBufferSize();
    length_t minSize = 65536;  // Full page capacity
    length_t allocSize = (envSize > minSize) ? envSize : minSize;

    inBuffer = (sample_t *) calloc( sizeof(sample_t), allocSize );
    if( !inBuffer ) {
        throw excStandard( "twMixer::setBufferSize(): Not enough memory for mixer input channels." );
    }
}

twMixer::twMixer( tw303aEnvironment &env0, idx_t inputs )
    : twComponent( env0 ), mixerInputs_(inputs), inputProperties_( NULL )
{
	// alloc frequency buffer
	inBuffer = NULL;
	setBufferSize( env.getBufferSize() );
        // FIXME: This also is written in setNChannels
        inputProperties_ = (InputProperties *) ::calloc( inputs, sizeof( InputProperties ) );
}

void twMixer::reset()
{
	// Stateless mixer: nothing to reset
}

void twMixer::teardown()
{
    state_.store(ComponentState::ZOMBIE, std::memory_order_release);

    if (auto parent = parentComponent_.lock()) {
        if (myInputIndex_ >= 0) {
            parent->removeInput(myInputIndex_);
        }
    }

    std::vector<std::shared_ptr<twComponent> > depsCopy;
    {
        std::lock_guard<std::mutex> lock(mutex());
        depsCopy = dependents_;
    }
    for (auto dep : depsCopy) {
        if (dep) dep->onDependencyTeardown(shared_from_this());
    }

    // Snapshot inputs before tearing them down
    std::vector<std::shared_ptr<twComponent> > inputsCopy;
    {
        std::lock_guard<std::mutex> lock(mutex());
        for (idx_t i = 0; i < mixerInputs_; ++i) {
            if (i < (idx_t)pInputPlugs_.size() && pInputPlugs_[i]) {
                std::shared_ptr<twComponent> comp = twProducerOf( pInputPlugs_[i].get() );
                if (comp) inputsCopy.push_back(comp);
            }
        }
    }

    for (auto &input : inputsCopy) {
        input->teardown();
    }
}


