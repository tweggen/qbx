#include <stdio.h>
#include <stdlib.h>
#include <memory.h>
#include <string.h>

#include <algorithm>
#include <cassert>
#include <iostream>
#include <iterator>
#include <sstream>
#include <typeinfo>
#include <unordered_set>
#include <vector>

#include "tw/core/twsyslog.h"

#include "tw/graph/twcomponent.h"
#include "tw/graph/tw303aenv.h"
#include "tw/graph/tw_frozen_inputs.h"
#include "tw/pages/io_vector.h"
#include "tw/core/twlog.h"

#define DEBUG_COMPONENT

offset_t twComponent::tellPos() const
{
    return 0;
}

// --- Format negotiation defaults -----------------------------------------

twFormatCaps twComponent::getOutputCaps( idx_t /*idx*/ ) const
{
    // The engine exchanges Float32; `rates` left empty == any rate (the
    // negotiator intersects it with the candidate set D).
    // NO CHANNEL COUNT IS STATED HERE (proposal 36 B9 deleted the field; see
    // twformat.h). Caps carry rate and sample type; page width is
    // getOutputChannels(), and nothing negotiates it.
    twFormatCaps c;
    c.types        = { twSampleType::Float32 };
    return c;
}

twFormatCaps twComponent::getInputCaps( idx_t /*idx*/ ) const
{
    // Likewise no channel count: a component's INPUT width is not declared by
    // anything in the engine — the plug seam clamps per §4.4 rule 1 instead —
    // so there was never anything honest to put here. B9 deleted the field
    // rather than keep inventing a value for it.
    twFormatCaps c;
    c.types        = { twSampleType::Float32 };
    return c;
}

// --- §4.4 rule (2): the wide input read (proposal 36, milestone B4) ---------
//
// See the declaration. The one thing worth restating at the definition is the
// LOCK DISCIPLINE: snapshot the plug under mutex(), release, then pull. A
// component holding its own mutex across a call into a producer is the exact
// shape of the deadlock plugins/CONTRACT.md invariant 13 records, and every
// wide component B4 writes (twMixer, twRewire, twPluginInsert) reaches a
// producer from inside its render.
std::shared_ptr<twOutputPage> twComponent::fetchInputPage( idx_t plugIdx,
                                                           offset_t pageStart )
{
    std::shared_ptr<twLatchOutput> plug;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        if( plugIdx >= 0 && plugIdx < (idx_t) pInputPlugs_.size() ) {
            plug = pInputPlugs_[plugIdx];
        }
    }                                  // <-- released BEFORE the pull
    if( !plug ) return nullptr;

    // Every producing latch in the freeze graph is a twStreamingLatch, so its
    // outputs are twLatchStreamingOutputs — the same static_cast every
    // readStreamingData() call site in the tree already makes.
    return static_cast<twLatchStreamingOutput *>( plug.get() )->fetchPage( pageStart );
}

// --- The wide render path (proposal 36 §4.3, milestone B2) ------------------
//
// A width > 1 page can only be filled by a component that knows how; there is no
// safe generic answer (see the renderPageWide() doc for why a per-channel loop
// over renderFrames() corrupts every cursor-bearing component). So the base
// implementation REFUSES, loudly and countably, and returns 0 frames — a page
// stamped valid with zero frames, i.e. explicit silence, never a plausible
// render of the wrong thing.
//
// Not a Q_ASSERT: §7 trap 9 — Q_ASSERT_X is compiled out of the build everyone
// runs, so an assert here would be a check that never runs.
static std::atomic<uint64_t> g_wideRenderRefusals{0};

uint64_t twComponent::wideRenderRefusals()
{
    return g_wideRenderRefusals.load();
}

length_t twComponent::renderPageWide( twOutputPage &page, length_t /*frames*/,
                                      const sample_t * /*input*/,
                                      length_t /*inputLength*/ )
{
    g_wideRenderRefusals.fetch_add( 1 );

    static std::atomic<bool> reported{ false };
    if( !reported.exchange( true ) ) {
        TW_LOGE( "graph",
                 "twComponent::renderPageWide(): a component declaring "
                 "getOutputChannels() = %d was asked to fill a %u-channel page "
                 "and does NOT override renderPageWide(). Refusing: the page is "
                 "silence with 0 valid frames. A width > 1 component MUST render "
                 "every channel in one pass (proposal 36 §4.3) — there is no "
                 "correct generic per-channel loop. (reported once)",
                 (int)getOutputChannels(), (unsigned)page.channels() );
    }

    page.fillSilence();
    return 0;
}

namespace {

std::vector<std::uint32_t> sortedUnique( std::vector<std::uint32_t> v )
{
    std::sort( v.begin(), v.end() );
    v.erase( std::unique( v.begin(), v.end() ), v.end() );
    return v;
}

std::vector<std::uint32_t> intersectRates( const std::vector<std::uint32_t> &a,
                                           const std::vector<std::uint32_t> &b )
{
    std::vector<std::uint32_t> out;
    std::set_intersection( a.begin(), a.end(), b.begin(), b.end(),
                           std::back_inserter( out ) );
    return out;
}

}  // namespace

bool twComponent::commitFormats( const twFormat *in,  idx_t nIn,
                                 const twFormat *out, idx_t nOut )
{
    committedIn_.assign( in, in + ( nIn > 0 ? nIn : 0 ) );
    committedOut_.assign( out, out + ( nOut > 0 ? nOut : 0 ) );
    return true;
}

bool twComponent::narrowCaps( twPortDomains &ports ) const
{
    // Default coupling: this node runs every port at one common rate (it
    // neither resamples nor rate-mixes). Intersect all port rate-domains and
    // write the result back to each. Monotone: the intersection is a subset of
    // every input domain, so it only ever removes candidates.
    std::vector<std::vector<std::uint32_t> *> r;
    for( auto &c : ports.in )  r.push_back( &c.rates );
    for( auto &c : ports.out ) r.push_back( &c.rates );
    if( r.empty() ) return false;

    std::vector<std::uint32_t> common = sortedUnique( *r[0] );
    for( std::size_t i = 1; i < r.size(); ++i )
        common = intersectRates( common, sortedUnique( *r[i] ) );

    bool changed = false;
    for( auto *pr : r ) {
        if( sortedUnique( *pr ) != common ) {
            *pr = common;
            changed = true;
        }
    }
    return changed;
}

bool twComponent::isSeekable() const
{
    return false;
}

int twComponent::seekTo( offset_t offset )
{
    return -1;  // Base implementation: component doesn't support seeking
}

// The external seek entry point + freeze-race detector. See the header doc for
// why an external seek concurrent with a freeze corrupts a whole page.
int twComponent::seek( offset_t offset )
{
    // Exemption: this thread is already INSIDE this component's own freeze, so
    // it owns the cursor it is about to move — that is the freeze positioning
    // itself, not an outside cascade. (freezePage_nolock calls seekTo()
    // directly and never comes through here; the exemption covers a component
    // that reaches its own seek() through a helper.)
    const bool inFlight = freezeInFlight_.load( std::memory_order_acquire ) != 0;
    if( inFlight && !FreezeContext::isComponentInStack( this ) ) {
        // One-shot report, like twRtThreadGuard: a violating cascade fires per
        // page and would otherwise bury the log. The assert below is the gate
        // (this repo strips NDEBUG from RelWithDebInfo, so it is live in the
        // suite); the log is what a release build leaves behind.
        static std::atomic<bool> reported{ false };
        if( !reported.exchange( true ) ) {
            TW_LOGE( "graph", "ERROR: external seek(%lld) on component=%p while "
                              "%d freeze(s) are rendering it — the seek can "
                              "displace a whole page's content. Seek cascades "
                              "must not run concurrently with freezes.",
                     (long long) offset, (void *) this,
                     freezeInFlight_.load( std::memory_order_relaxed ) );
        }
        assert( !"external seek during an in-flight freeze" );
    }
    return seekTo( offset );
}

void twComponent::resetAllLatches()
{
    // Reset all output latches to offset 0, ensuring deterministic capture rebuilds.
    // This fixes the nil-operation bug where rebuilding without actual changes
    // would produce different audio due to persisted latch offsets.
    for( idx_t i = 0; i < getNOutputs(); i++ ) {
        if( pOutputLatches_.size() > i && pOutputLatches_[i] ) {
            pOutputLatches_[i]->resetOffset();
        }
    }
}

void twComponent::seekInputStreams( offset_t pos )
{
    // Jump this component's input readers to pos. Each twLatchOutput tracks its
    // own read offset on the producer's timeline; after a seek the reader must
    // move too, or readStreamingData() keeps serving content for the old
    // position. Brief lock: pInputPlugs_ may be rewired from the UI thread.
    std::lock_guard<std::mutex> lock(mutex());
    for( auto &plug : pInputPlugs_ ) {
        if( plug ) plug->seekStream( pos );
    }
}

void twComponent::allocPlugs()
{
    // Phase 1: Convert to shared_ptr vectors for thread-safe lifetime management
    pInputPlugs_.clear();
    pOutputLatches_.clear();
    pInputPlugs_.resize(getNInputs());      // Allocate slots (all nullptr initially)
    pOutputLatches_.resize(getNOutputs());  // Allocate slots (all nullptr initially)
}

void twComponent::init()
{
#ifdef DEBUG_COMPONENT
    TW_LOGD( "graph", "twComponent::init(): entered."  );
#endif
    
    allocPlugs();
    createOutputLatches();
    
#ifdef DEBUG_COMPONENT
    TW_LOGD( "graph", "twComponent::init(): leaving."  );
#endif
}

/**
 *	@method twComponent.linkOutput
 *		Connect to a components output.
 *	@synopsis twLatchOutput *twComponent::linkOutput(
 *      idx_t idx )
 *	@param </i><tt>idx_t</tt><i>idx
 *		The index of the output to connect to.
 *	@desc
 *		Every component has an arbitrary number of outputs.
 *		An arbitrary number of components may connect to this
 *		output by using the twLatchOutput returned by this function.
 *	@returns
 *		A pointer to the twLatchObject, which can be used to retrieve data.
 *		or <br>NULL, if an error occured.
 */
twLatchOutput * twComponent::linkOutput( idx_t idx )
{
    if( idx < 0 || idx >= (idx_t)pOutputLatches_.size() || !pOutputLatches_[idx] ) {
        return nullptr;
    }
    return pOutputLatches_[idx]->addOutput();
}

void twComponent::setInput( idx_t idx, twLatchOutput *newOutput )
{
    // TOPOLOGY is a main-thread job (CONTRACT sub-contract 4), but the SLOT is
    // read by workers: every render, plan, latency walk and seek snapshots
    // pInputPlugs_ under mutex() and releases it before calling the producer
    // (fetchInputPage, seekInputStreams, twRewire/twMixer::seekTo_nolock,
    // twPluginInsert::pullInputStreaming, ...). So the slot is WRITTEN under
    // mutex() too, and only the slot: the latch bookkeeping (sharedOutput,
    // deleteOutput) runs with no component lock held, so this never holds a
    // consumer's mutex across a call into its producer (plugins CONTRACT
    // invariant 13), and the old plug is released only after the lock is
    // dropped. Graph CONTRACT invariant 14 (QBX-470).
    //
    // Before QBX-470 the assignment below ran with no lock at all, while a
    // capture worker inside twRewire::seekTo_nolock dereferenced the same
    // slot under the rewire's mutex: a torn shared_ptr, and a plug freed under
    // a reader that had just loaded its raw pointer. STrack::wireAsReturnTrack
    // re-points every hop on every routing pass, so the window opened on every
    // edit (ThreadSanitizer, qxa.sampler_routing_cycle_link).
    //
    // Caller must NOT hold mutex(): it is not recursive.

    // Guard: bounds check to prevent array overflow. Both sizes are written
    // only on the main thread (allocPlugs, setNPlugs_nolock), so reading them
    // here, on the same thread, needs no lock.
    if( idx < 0 || idx >= getNInputs() ) {
        TW_LOGE( "graph", "twComponent::setInput(): idx=%d out of range [0, %d)", (int)idx, (int)getNInputs() );
        return;
    }

    // Guard: vector must be allocated
    if( idx >= (idx_t)pInputPlugs_.size() ) {
        TW_LOGD( "graph", "twComponent::setInput(): pInputPlugs_ not allocated" );
        return;
    }

    // Avoid unnecessary reconnection: if input is already set to the same
    // output, do nothing. The main thread is the only writer, so this read
    // cannot race a write.
    if( pInputPlugs_[idx].get() == newOutput ) {
        return;
    }

    // Resolve what will be installed BEFORE taking the lock: these calls go
    // into the producer's latch.
    std::shared_ptr<twLatchOutput> installed;
    std::shared_ptr<twComponent>   parentComp;
    bool refused = false;
    if( newOutput ) {
        // A plug being INSTALLED must have a live latch: it came from a
        // component that is wiring itself up. An orphaned one would be a bug
        // in the caller, so refuse it rather than installing a dead input.
        twLatch* producer = newOutput->latchOrNull();
        if( !producer ) {
            TW_LOGE( "graph",
                     "twComponent::setInput(): refusing an ORPHANED plug for "
                     "input %d -- its latch is gone. QBX-155.", (int)idx );
            refused = true;
        } else {
            // Share ownership of the plug with the producing latch. Holding a
            // real shared_ptr (not a no-op wrapper) means a worker's snapshot
            // of this plug keeps it alive across a concurrent disconnect.
            installed = producer->sharedOutput( newOutput );
            // Auto-detect and track parent component for safe teardown.
            parentComp = producer->getComponent();
        }
    }

    // THE PUBLICATION: one short critical section, nothing called out of it.
    std::shared_ptr<twLatchOutput> oldPlug;
    {
        std::lock_guard<std::mutex> lock( mutex() );
        oldPlug = std::move( pInputPlugs_[idx] );
        pInputPlugs_[idx] = installed;
        // The counter keeps its historical arithmetic (set->unset and
        // unset->set only), which SStdMixer reads.
        if( oldPlug && !newOutput )      --inputsSet_;
        else if( !oldPlug && newOutput ) ++inputsSet_;
        if( newOutput && !refused ) {
            // Track the parent as a weak_ptr (non-owning): the parent owns us,
            // so a strong ref would form a cycle. .lock() in teardown lets
            // child->teardown() call parent->removeInput(idx) safely when the
            // parent is still alive.
            parentComponent_ = parentComp;
            myInputIndex_ = idx;
        } else {
            // Clear parent tracking when input is disconnected (or refused).
            parentComponent_.reset();
            myInputIndex_ = -1;
        }
    }

    // Detach the old plug from its latch, outside the lock. A worker that
    // snapshotted it before the swap holds its own shared_ptr, so the object
    // lives until that worker lets go; dropping `oldPlug` here frees it only
    // if nobody does.
    if( oldPlug ) {
        if( twLatch* parentLatch = oldPlug->latchOrNull() ) {
            parentLatch->deleteOutput( oldPlug.get() );
        } else {
            // ORPHANED: the producing latch died with its component while we
            // still held its plug (QBX-155). There is no list to erase from --
            // ~twLatch already cleared it -- so dropping our reference is all
            // there is to do. Leaving the dead plug installed instead is how a
            // consumer kept reading a freed producer.
            TW_LOGD( "graph",
                     "twComponent::setInput(): input %d held an ORPHANED plug "
                     "(its latch is gone); dropping it. QBX-155.", (int)idx );
        }
        oldPlug.reset();
    }
    if( refused ) return;

    // Rewiring changes what THIS component produces; its cached/held pages
    // are stale. Scoped (proposal 15): callers that rewire mid-graph are
    // responsible for the downstream path (SObject::invalidateRenderPath()).
    bumpContentEpoch();
}

/**
 * Use of this method is dangerous. However, it allows nice things.
 * take care of dangling references.
 */
twLatchOutput *twComponent::getInputPlug( idx_t idx ) const
{
    if( idx < 0 || idx >= getNInputs() ) return nullptr;
    if( idx >= (idx_t)pInputPlugs_.size() ) return nullptr;
    return pInputPlugs_[idx].get();
} 

/**
 * Initialize everything needed for playback operation.
 * Subclasses should call their parent classes' implementation.
 */
int twComponent::doInitOperation( int /* initId */ ) 
{
    return 0;
}

int twComponent::initOperation( int initId )
{
    int oldId = currentOperation_;
    if( initId == oldId ) return 0;
    currentOperation_ = initId;
    int res = doInitOperation( initId );
    if( res<0 ) {
        currentOperation_ = oldId;
        return res;
    }
    return 0;
}

// --- Live-component registry, for the per-component page accounting ---------
//
// Proposal 36 B1a. A leaked singleton on purpose: a component can in principle
// be destroyed after static destructors have run (a detached worker dropping its
// last shared_ptr), and unregistering into a destroyed registry is a crash at
// exit that would look like an engine bug. Leaking one std::set costs one
// allocation for the life of the process.
namespace {

struct ComponentRegistry {
    std::mutex                                m;
    std::unordered_set<const twComponent *>   live;
};

ComponentRegistry &componentRegistry()
{
    static ComponentRegistry *r = new ComponentRegistry();
    return *r;
}

}  // namespace

twComponent::~twComponent ()
{
    // Phase 1: Vectors handle RAII cleanup automatically
    // shared_ptr destructs when removed from vector or when vector is destroyed
    {
        ComponentRegistry &r = componentRegistry();
        std::lock_guard<std::mutex> lock( r.m );
        r.live.erase( this );
    }
}

/**
 *	@method twComponent.twComponent
 *		Constructor for twComponent object.
 *	@synopsis twComponent::twComponent()
 *	@desc
 *		Every part of the synthesis network is a component. In C++, all components
 *		are derived from the twComponent class.
 *		Each twComponent object has several inputs and several outputs.
 *		Every input is a pointer to a twLatchOutput object, every output is a
 *		pointer to a twLatch object.
 *		<br>Each component will allocate pointers for the input/output table,
 *		any derived class will have to initialize all of the objects,
 *		as we do not know, which kind of latches will be used.
 *	@returns
 *		(nothing, constructor)
 */
twComponent::twComponent( tw303aEnvironment &env0 )
    : currentOperation_( -1 ),
      inputsSet_(0),
      env( env0 )
      // Phase 1: vectors initialize empty by default
{
    ComponentRegistry &r = componentRegistry();
    std::lock_guard<std::mutex> lock( r.m );
    r.live.insert( this );
}

// ============================================================================
// Output Page Caching Implementation (Phase 1 - Component-Level Freezing)
// ============================================================================

std::shared_ptr<twOutputPage> twComponent::getPageIfExists(offset_t startPos)
{
    bool busy = false;
    return getPageIfExists(startPos, busy);
}

std::shared_ptr<twOutputPage> twComponent::getPageIfExists(offset_t startPos,
                                                           bool &lockBusy)
{
    lockBusy = false;
    // Truly lock-free lookup for audio thread (real-time constraint).
    // Attempts non-blocking lock; returns nullptr if can't acquire immediately.
    // This prevents the audio thread from ever blocking on the page cache.

    // Try to acquire lock without blocking
    std::unique_lock<std::mutex> lock(mutex(), std::try_to_lock);
    if (!lock.owns_lock()) {
        lockBusy = true;
        // Couldn't acquire lock; another thread (likely read-ahead) is modifying the cache.
        // Return nullptr to indicate "not available right now".
        // Audio thread will output silence this frame and try again next frame.
        return nullptr;
    }

    // Lock acquired; safe to read the cache
    auto it = outputPages_.find(startPos);
    if (it != outputPages_.end()) {
        return it->second;
    }
    return nullptr;
}

std::shared_ptr<twOutputPage> twComponent::getOrAllocatePage(
    offset_t startPos,
    uint32_t aspectsMask
)
{
    std::lock_guard<std::mutex> lock(mutex());

    auto it = outputPages_.find(startPos);
    if (it != outputPages_.end()) {
        // Page already exists
        auto& page = it->second;
        // Return it whether frozen or not; consumers check validAspects
        return page;
    }

    // Allocate new page, at THIS component's declared width (proposal 36 §4.2 —
    // getOutputChannels() is authoritative for page width from B2 on). Default 1,
    // so this allocates exactly the page it allocated before.
    auto page = std::make_shared<twOutputPage>((std::uint16_t)getOutputChannels());
    page->startPosition = startPos;
    page->createdAt = std::chrono::steady_clock::now();
    outputPages_[startPos] = page;

    // Schedule async freezing (handled by CaptureRevalidator)
    // For now, just allocate; page will be filled by freezing thread

    return page;
}

void twComponent::releaseOldPages(offset_t keepAfterPos)
{
    std::lock_guard<std::mutex> lock(mutex());

    for (auto it = outputPages_.begin(); it != outputPages_.end(); ) {
        // FRAMES against FRAMES. This read PAGE_SIZE (262144 BYTES) where the
        // page's extent in the same units as keepAfterPos is FRAME_CAPACITY
        // (65536 frames), so retention was 4x more generous than the comment
        // above it claims — a page was kept until the playhead had passed its
        // end by three further pages. Nothing depended on it (nothing calls this
        // at all), but proposal 36 B1b multiplies a page's byte size by its
        // channel count, at which point the same expression would have become
        // width-dependent as well as wrong. Pinned by graph_test.
        if (it->first + (offset_t) twOutputPage::FRAME_CAPACITY < keepAfterPos) {
            // Page is entirely before keepAfterPos; release it
            it = outputPages_.erase(it);
        } else {
            ++it;
        }
    }
}

size_t twComponent::releaseOldPagesGlobally(offset_t keepAfterPos)
{
    // THE WIRING proposal 36 §7 trap 12 asked for, done at B9 after the growth
    // was measured rather than assumed. The measurement: ONE 60-second offline
    // render of the six-track corpus leaves 681 pages resident and frees none
    // of them — 357 MB at width 2, 1.42 GB at width 8 — because until now the
    // ONLY things that ever removed an entry from an outputPages_ map were
    // component teardown and a re-freeze replacing the same key. An epoch bump
    // marks pages stale IN PLACE; it does not prune. So residency grew linearly
    // with the DURATION rendered and never came back down.
    //
    // Three things make this safe to call while workers are freezing:
    //
    //  * Erasing from the map drops ONE shared_ptr. A page bound into a
    //    scheduler node, chained as a stalePredecessor, held by the render
    //    loop's prevPage or read by an audio callback stays alive on its own
    //    references. This can therefore never free a page anybody is using; it
    //    can only turn a future lookup into a MISS, which the whole engine is
    //    already built to answer by re-freezing.
    //  * TRY_LOCK, and the registry lock is held for the whole walk, exactly as
    //    componentPageStats documents. Pruning is opportunistic housekeeping: a
    //    component busy freezing is skipped, not waited for, so this can neither
    //    invert the lock order nor stall the caller.
    //  * The caller chooses keepAfterPos with a margin. The same-component
    //    predecessor edge chains DSP state from page N-1, so a window that kept
    //    only the current page could break the state chain and change audio.
    //    RenderSession keeps four pages behind the render position.
    //
    // Returns how many pages it dropped, so a caller can log or test it.
    ComponentRegistry &r = componentRegistry();
    std::lock_guard<std::mutex> registryLock( r.m );

    size_t released = 0;
    for (const twComponent *cc : r.live) {
        if (!cc) {
            continue;
        }
        // The registry stores const pointers because every OTHER walker over it
        // is a read-only diagnostic. The objects themselves are not const — a
        // component registers `this` from its own non-const constructor — so
        // this cast adds no constness that was ever real. Kept local and
        // explicit rather than widening the registry's element type, which
        // would make every diagnostic walk look like it could mutate.
        twComponent *c = const_cast<twComponent *>(cc);
        std::unique_lock<std::mutex> lock(c->mutex(), std::try_to_lock);
        if (!lock.owns_lock()) {
            continue;
        }
        for (auto it = c->outputPages_.begin(); it != c->outputPages_.end(); ) {
            if (it->first + (offset_t) twOutputPage::FRAME_CAPACITY < keepAfterPos) {
                it = c->outputPages_.erase(it);
                ++released;
            } else {
                ++it;
            }
        }
    }
    return released;
}

// --- Page-memory accounting (proposal 36 B1a) -------------------------------

// The measurement itself, with the caller holding whatever lock it holds. Two
// deliberate properties, both forced by WHERE this runs:
//
//  * TRY_LOCK, never a blocking lock. The two static walkers below hold the
//    registry lock while they call this (see componentPageStats for why that is
//    the memory-safe order), so a blocking acquire here would be a lock-order
//    inversion against any thread that destroys a component while holding some
//    component's mutex. A busy component is skipped and counted, not waited for.
//  * It reads accountedBytes(), the byte count the page REGISTERED, rather than
//    samples.size() — so the per-component sum and the global counter cannot
//    disagree even if a page's vector is ever grown in place.
bool twComponent::pageStatsTry( PageStats &out ) const
{
    std::unique_lock<std::mutex> lock(mutex(), std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }

    for (const auto &kv : outputPages_) {
        if (!kv.second) {
            continue;
        }
        out.pages += 1;
        out.bytes += kv.second->accountedBytesWithAux();
        if (kv.second->validAspects.load() != 0) {
            out.frozen += 1;
        }
    }
    return true;
}

twComponent::PageStats twComponent::pageStats() const
{
    // The single-component entry point, for a caller that owns the component and
    // is not walking the registry: it may block, because there is no registry
    // lock above it to invert against.
    std::lock_guard<std::mutex> lock(mutex());

    PageStats s;
    for (const auto &kv : outputPages_) {
        if (!kv.second) {
            continue;
        }
        s.pages += 1;
        s.bytes += kv.second->accountedBytesWithAux();
        if (kv.second->validAspects.load() != 0) {
            s.frozen += 1;
        }
    }
    return s;
}

twComponent::PageStats twComponent::componentPageStats()
{
    // THE REGISTRY LOCK IS HELD FOR THE WHOLE WALK, and that is what makes the
    // raw pointers safe rather than merely convenient. ~twComponent takes this
    // same lock as the FIRST thing it does, so while we hold it no component can
    // get past the top of its base destructor — and the shared_ptr deleter only
    // frees the storage after that destructor returns. Snapshotting the pointers
    // and releasing the lock, the obvious alternative, would leave exactly the
    // window in which a worker dropping the last reference to a reader turns a
    // diagnostic into a use-after-free.
    //
    // The deadlock that arrangement would otherwise invite is closed by
    // pageStatsTry's try_lock: we never wait for a component mutex while holding
    // the registry lock.
    ComponentRegistry &r = componentRegistry();
    std::lock_guard<std::mutex> lock( r.m );

    PageStats total;
    for (const twComponent *c : r.live) {
        PageStats s;
        if (c->pageStatsTry( s )) {
            total.pages  += s.pages;
            total.bytes  += s.bytes;
            total.frozen += s.frozen;
        }
    }
    return total;
}

std::string twComponent::describePageMemory( const char *label )
{
    ComponentRegistry &r = componentRegistry();
    std::lock_guard<std::mutex> registryLock( r.m );   // see componentPageStats

    struct TypeRow {
        size_t instances = 0;   // components of this type that exist
        size_t holders   = 0;   // of those, how many hold at least one page
        size_t pages     = 0;
        size_t bytes     = 0;
        size_t frozen    = 0;
    };
    std::map<std::string, TypeRow> byType;

    PageStats total;
    size_t    skipped = 0;
    for (const twComponent *c : r.live) {
        // typeid on a component another thread is still constructing (or already
        // unwinding) reports the base type rather than the derived one. That
        // mislabels a ROW; it cannot crash, because the registry lock keeps the
        // storage alive for the whole walk.
        const std::string type = typeid( *c ).name();

        PageStats s;
        if (!c->pageStatsTry( s )) {
            ++skipped;
            continue;
        }

        TypeRow &row = byType[type];
        row.instances += 1;
        row.holders   += (s.pages > 0) ? 1 : 0;
        row.pages     += s.pages;
        row.bytes     += s.bytes;
        row.frozen    += s.frozen;

        total.pages  += s.pages;
        total.bytes  += s.bytes;
        total.frozen += s.frozen;
    }

    const tw::pages::PageMemoryStats g = tw::pages::PageAccounting::global();
    const tw::pages::PageMemoryStats pool = tw::pages::PageAccounting::poolReserved();
    // The third allocation, and the only one that scales with channel width
    // (proposal 36 B7). Reported beside the other two so nobody has to know
    // that "capture pool" and "capture buffer" are unrelated things to read the
    // line correctly.
    const tw::pages::PageMemoryStats cap = tw::pages::PageAccounting::capturesResident();

    std::ostringstream os;
    os << "page-memory [" << (label ? label : "") << "]"
       << " global=" << g.pages << " pages/" << g.bytes << " B"
       << " capturePoolReserved=" << pool.pages << " pages/" << pool.bytes << " B"
       << " captureBuffers=" << cap.pages << "/" << cap.bytes << " B"
       << " inComponents=" << total.pages << " pages/" << total.bytes << " B"
       << " frozen=" << total.frozen
       << " elsewhere=" << (g.pages >= total.pages ? g.pages - total.pages : 0)
       << " components=" << r.live.size()
       << " skippedBusy=" << skipped
       << " everAllocated=" << tw::pages::PageAccounting::everAllocated()
       << " peakBytes=" << tw::pages::PageAccounting::peakBytes()
       << "\n";

    // Heaviest type first; ties broken by name so the text is stable enough to
    // diff between two runs.
    std::vector<std::pair<std::string, TypeRow>> rows( byType.begin(), byType.end() );
    std::sort( rows.begin(), rows.end(),
               []( const std::pair<std::string, TypeRow> &a,
                   const std::pair<std::string, TypeRow> &b ) {
                   if( a.second.pages != b.second.pages )
                       return a.second.pages > b.second.pages;
                   return a.first < b.first;
               } );

    for (const auto &kv : rows) {
        os << "page-memory [" << (label ? label : "") << "]   "
           << kv.first
           << " instances=" << kv.second.instances
           << " holders="   << kv.second.holders
           << " pages="     << kv.second.pages
           << " frozen="    << kv.second.frozen
           << " bytes="     << kv.second.bytes
           << "\n";
    }

    return os.str();
}

std::string twComponent::reportPageMemory( const char *label )
{
    const std::string text = describePageMemory( label );

    // One TW_LOG record per line: the ring stores one line per record, and a
    // multi-line record would be unreadable in the log dock.
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            nl = text.size();
        }
        if (nl > start) {
            TW_LOGI( "pages", "%s", text.substr( start, nl - start ).c_str() );
        }
        start = nl + 1;
    }

    return text;
}

std::vector<std::shared_ptr<twOutputPage>> twComponent::getPagesInRange(
    offset_t startPos,
    offset_t endPos
) const
{
    std::lock_guard<std::mutex> lock(mutex());
    std::vector<std::shared_ptr<twOutputPage>> result;

    for (const auto& [pos, page] : outputPages_) {
        if (pos >= startPos && pos < endPos) {
            result.push_back(page);
        }
    }

    return result;
}

void twComponent::invalidateAllPages()
{
    {
        std::lock_guard<std::mutex> lock(mutex());

        for (auto& [pos, page] : outputPages_) {
            page->validAspects = 0;  // Mark all aspects as stale
            page->generation++;       // Increment generation so audio threads detect invalidation
        }

        // Phase 4 Gap 9 + Tier 2 #1: Invalidation Cascade
        // Trigger downstream invalidation so dependent components also re-freeze
        // Tier 2 #1: Selective cascade - only invalidate tracked dependencies
        for (auto dependent : dependents_) {
            if (dependent) {
                dependent->invalidateAllPages();  // Recursive cascade
            }
        }
    }

    // Also call hook for subclass customization
    invalidateDependents();
}

// ============================================================================
// Sequential Freezing Implementation (Phase 2 - Gap 3)
// ============================================================================

// Range-scoped page invalidation (proposal 18 Phase 5; see the header
// comment). The page's covered extent is taken as a FULL page from its
// start position — conservative: a partially-filled page intersecting the
// range only in its unfilled tail still goes stale, never the other way.
void twComponent::invalidatePagesInRange(offset_t start, offset_t end)
{
    std::lock_guard<std::mutex> lock(mutex());
    invalidatePagesInRange_nolock(start, end);
}

void twComponent::invalidatePagesInRange_nolock(offset_t start, offset_t end)
{
    if (end <= start) return;
    // PROPOSAL 60 M4: material edited at [start, end) leaves this component
    // up to path(this) frames LATER -- a latent insert delays it, a sum delays
    // an aligned input by its align, which is never more than the sum's path.
    // So the range this component's own pages are stale over is extended by
    // its published path, conservatively (a few re-blessed pages fewer). With
    // path 0 the range is exactly what it was (inv. 7).
    const offset_t lat = (offset_t) pathLatency_.load(std::memory_order_acquire);
    if (lat > 0)
        end = (end > (offset_t) INT64_MAX - lat) ? (offset_t) INT64_MAX : end + lat;
    const uint64_t before = contentEpoch_.fetch_add(1, std::memory_order_acq_rel);
    const uint64_t now = before + 1;
    for (auto &kv : outputPages_) {
        auto &page = kv.second;
        if (!page) continue;
        if (page->validAspects == 0) continue;   // placeholder mid-render
        const offset_t pStart = page->startPosition;
        const offset_t pEnd = pStart + twOutputPage::FRAME_CAPACITY;
        const bool intersects = pStart < end && start < pEnd;
        if (!intersects && page->contentEpoch.load() == before) {
            page->contentEpoch.store(now);       // untouched AND current: re-bless
        }
        // Intersecting pages (and pages stale from earlier edits) keep
        // their old stamp and read as stale against the new epoch.
    }
}

std::shared_ptr<twOutputPage> twComponent::freezePage(
    offset_t startPos,
    const sample_t *inputData,
    uint64_t inputOffset,
    length_t inputLength,
    int sampleRate,
    std::shared_ptr<twOutputPage> previousPage
)
{
    // ONE check for the per-thread RENDER POLICY (proposal 19 stage 6,
    // generalised by proposal 21 L0). Both marked kinds return the same defused
    // page; they differ in what the violation MEANS. The RT callback must never
    // render at all — one-shot report + debug assert, a bug to fix. The live
    // pump's arrival here is recoverable by design (a preview or an asset
    // capture can reach a component it owns), so it is silence + a counter the
    // exit assertion bounds + one log, and no assert.
    if (!twRtThreadGuard::mayRender()) {
        if (twRtThreadGuard::onRtThread()) {
            static std::atomic<bool> reported{false};
            if (!reported.exchange(true)) {
                TW_LOGE( "graph", "ERROR: freezePage() entered on the RT audio thread "
                                "(component=%p pos=%llu) — the RT path must only read "
                                "ready pages. Returning empty page.",
                        (void *)this, (unsigned long long)startPos );
            }
            assert(!"freezePage on RT audio thread");
        } else {
            twRtThreadGuard::noteLiveRefusal((void *)this,
                                             (unsigned long long)startPos);
        }
        // At this component's declared width, so even a defused page has the
        // geometry its consumer expects (§4.5's width check would otherwise read
        // it as a miss for a second, unrelated reason).
        auto empty = std::make_shared<twOutputPage>((std::uint16_t)getOutputChannels());
        empty->startPosition = startPos;
        empty->validFrames = 0;
        return empty;
    }

    // Proposal 19 dataflow stage 2: a planned render on this thread may have
    // BOUND this component's page as one of its node's inputs — serve it with
    // no rendering and no instance-state mutation (state continuity is the
    // producing node's own chain). The node's SELF component must render, not
    // look itself up (its set describes its INPUTS). A wanted-but-unbound
    // child is recorded (the scheduler's plan-incompleteness signal) and, in
    // stage 2, renders via the legacy path below. This covers the DIRECT
    // child-freeze path (twTrackMix → twView → component); the copyData seam
    // covers the latch-pull path.
    if (const twFrozenInputs *fi = twFrozenInputScope::active()) {
        if (twFrozenInputScope::self() != this) {
            std::shared_ptr<twOutputPage> bound = fi->find(this, startPos);
            if (bound && bound->validAspects != 0 &&
                bound->startPosition == startPos) {
                return bound;
            }
            fi->noteMiss(this, startPos);
        }
    }

    // Proposal 19 Phase 1: single-cursor components serialize their whole
    // freeze (see usesSerialCursor()). One freeze at a time per component, so
    // two threads can never race this component's instance cursor. Held across
    // the recursive upstream freeze; the DAG guarantees ancestor-before-
    // descendant order, so it cannot deadlock (see cursorMutex_ declaration).
    //
    // A component with streaming INPUTS is single-cursor too, whatever its own
    // state: the input-side read position (twLatchOutput::offset) is one shared
    // field per plug, written by seekInputStreams() and advanced by
    // readStreamingData(). Two unserialized freezes of the same consumer at
    // different pages could interleave seek/read on that cursor, freezing a
    // page whose input was read at the OTHER freeze's position — a coherent
    // page displaced by a whole page multiple, cached as current-epoch and then
    // replayed identically by playback and render (test4_2.qxp: a track's loop
    // restarting mid-bar, its content exactly one page early). Reached via
    // overlapping scheduler demands (readahead chain restart across a playhead
    // jump; an edit invalidating pages behind an in-flight demand). The mix
    // regression test freezes two pages of one rewire concurrently to pin this.
    std::unique_lock<std::mutex> cursorLock;
    if (usesSerialCursor() || getNInputs() > 0) {
        cursorLock = std::unique_lock<std::mutex>(cursorMutex_);
    }

    // CRITICAL: Do NOT hold mutex during renderFrames, which calls calcOutputTo,
    // which may recursively call freezePage on upstream components.
    // Recursive lock attempts will deadlock (mutex is not recursive).

    // Step 1: Check cache and allocate placeholder under lock.
    // A cached page is only served if it is frozen AND from this component's
    // current content epoch — a page rendered before the last edit affecting
    // this component no longer matches the graph. Stale pages are replaced
    // with a fresh placeholder (not re-rendered in place), so consumers still
    // holding the old shared_ptr keep reading a consistent — if outdated —
    // buffer until they notice the epoch change.
    const uint64_t epochNow = contentEpochNow();
    std::shared_ptr<twOutputPage> page;
    bool needsRendering = false;

    {
        std::lock_guard<std::mutex> lock(mutex());
        auto it = outputPages_.find(startPos);
        if (it != outputPages_.end() &&
            it->second->contentEpoch.load() >= epochNow) {
            // Page exists and is current (frozen, or a placeholder another
            // thread is rendering right now)
            page = it->second;
            needsRendering = (page->validAspects == 0);
        } else if (it != outputPages_.end() && it->second->validAspects == 0) {
            // Stale-epoch placeholder: another thread is (or was) rendering it
            // for an older epoch. Reuse it rather than racing a second render
            // into the same position; it will be re-frozen once that render
            // finishes and a consumer requests the page again.
            page = it->second;
            needsRendering = true;
        } else {
            // Page doesn't exist, or exists but predates the last edit;
            // allocate a fresh placeholder (claims the render for this thread),
            // at THIS component's declared width — proposal 36 §4.2, the single
            // place a real engine page learns how wide it is. Default 1, so this
            // is the same allocation it was before B2.
            page = std::make_shared<twOutputPage>((std::uint16_t)getOutputChannels());
            page->startPosition = startPos;
            page->createdAt = std::chrono::steady_clock::now();
            page->validAspects = 0;  // Not yet frozen
            if (it != outputPages_.end()) {
                // Replacing a stale-frozen page: keep it reachable while this
                // placeholder renders — playback serves it as a stale-but-
                // consistent fallback instead of silence (proposal 16).
                std::atomic_store(&page->stalePredecessor, it->second);
            }
            outputPages_[startPos] = page;
            needsRendering = true;
        }
    } // Lock released - safe for recursive freezePage calls

    // Step 2: If page was already cached AND frozen, return it
    if (!needsRendering) {
        return page;
    }

    // Step 3: Render the page (OUTSIDE mutex to allow recursive calls)
    // This is the lengthy operation that must not hold the lock
    if (!renderReady_.load(std::memory_order_acquire)) {
        // Proposal 27 M1 readiness gate: required derived data is not
        // available yet — freeze an explicit silent page. It is stamped
        // valid+current below like any render, so nothing blocks; readiness
        // arrival bumps the epoch and it re-freezes with real audio.
        page->fillSilence();
        page->validFrames = 0;
    } else {
        page->validFrames = freezePage_nolock(
            page,
            inputData,
            inputOffset,
            inputLength,
            previousPage
        );
    }

    // Step 4: Mark page as frozen and valid under lock
    // A page is "valid" if it has been frozen (rendering attempted), even if validFrames == 0.
    // Rendering can return 0 frames for legitimate reasons (pass-through with silent input, etc.)
    // The audio thread uses validAspects to know if freezing is complete; if validFrames == 0
    // but validAspects != 0, that tells the audio thread "we tried, and this was the result".
    {
        std::lock_guard<std::mutex> lock(mutex());
        // Stamp with the epoch read BEFORE rendering: if an edit landed while we
        // rendered, the page is already stale and will be re-frozen on demand.
        page->contentEpoch.store(epochNow);
        page->validAspects = twAspectAll;  // Mark as frozen, even if 0 frames resulted
        // The frozen page supersedes its pre-edit predecessor; release it
        std::atomic_store(&page->stalePredecessor,
                          std::shared_ptr<twOutputPage>{});
    }

    return page;
}

// Proposal 19 Phase 2a — request/ready front door with in-flight dedup.
// See requestPage() doc in twcomponent.h. Behaviour is a strict superset of
// freezePage(): identical result page, but concurrent requests for the same
// (this,startPos,epoch) collapse to a single render.
std::shared_ptr<twOutputPage> twComponent::requestPage(
    offset_t startPos,
    const sample_t *inputData,
    uint64_t inputOffset,
    length_t inputLength,
    int sampleRate,
    std::shared_ptr<twOutputPage> previousPage
)
{
    const uint64_t epochNow = contentEpochNow();

    // Fast path: cache hit (frozen AND current epoch) resolves immediately,
    // with no dedup bookkeeping. Mirrors freezePage()'s own cache check.
    {
        std::lock_guard<std::mutex> lock(mutex());
        auto it = outputPages_.find(startPos);
        if (it != outputPages_.end() &&
            it->second->validAspects != 0 &&
            it->second->contentEpoch.load() >= epochNow) {
            return it->second;
        }
    }

    // Dedup: claim the render for this (startPos,epoch) or attach to whoever
    // already holds it. Only one thread becomes the renderer; the rest wait.
    std::shared_ptr<InFlightFreeze> entry;
    bool iAmRenderer = false;
    {
        std::lock_guard<std::mutex> lock(inflightMutex_);
        auto it = inflight_.find(startPos);
        if (it != inflight_.end() && it->second->epoch >= epochNow) {
            entry = it->second;                 // someone is already rendering this
        } else {
            entry = std::make_shared<InFlightFreeze>();
            entry->epoch = epochNow;
            inflight_[startPos] = entry;        // supersedes any stale-epoch entry
            iAmRenderer = true;
        }
    }

    if (!iAmRenderer) {
        // Wait for the in-flight render, then return its page. We hold no
        // component lock while waiting; the renderer follows the acyclic DAG
        // (FreezeContext), so a waiter can never block the renderer.
        std::unique_lock<std::mutex> wl(entry->m);
        entry->cv.wait(wl, [&]{ return entry->done; });
        if (entry->page) {
            return entry->page;
        }
        // Renderer produced nothing usable — fall through and render ourselves
        // (undeduped, but correct). Rare; keeps the API total.
        return freezePage(startPos, inputData, inputOffset, inputLength,
                          sampleRate, previousPage);
    }

    // We own the render. Dispatch through the virtual freezePage() so component-
    // specific freeze logic is honoured, then publish + wake any waiters.
    std::shared_ptr<twOutputPage> page = freezePage(
        startPos, inputData, inputOffset, inputLength, sampleRate, previousPage);

    {
        std::lock_guard<std::mutex> lock(inflightMutex_);
        auto it = inflight_.find(startPos);
        if (it != inflight_.end() && it->second == entry) {
            inflight_.erase(it);                // only clear if still ours
        }
    }
    {
        std::lock_guard<std::mutex> wl(entry->m);
        entry->page = page;
        entry->done = true;
    }
    entry->cv.notify_all();

    return page;
}

// Proposal 19 dataflow stage 1 — the leaf renderer. See the declaration doc.
// Installs the ready-input set thread-scoped and runs the classic freeze body;
// twStreamingLatch::copyData consults the scope before any recursive pull.
length_t twComponent::freezePageFromInputs(
    std::shared_ptr<twOutputPage> page,
    const twFrozenInputs &inputs,
    std::shared_ptr<twOutputPage> previousPage
)
{
    twFrozenInputScope scope( &inputs, this );
    return freezePage_nolock( page, nullptr, 0, 0, previousPage );
}

// Proposal 19 dataflow stage 2 — planned render through the VIRTUAL freeze
// path (see the declaration doc).
std::shared_ptr<twOutputPage> twComponent::freezePageWithInputs(
    offset_t startPos,
    const twFrozenInputs &inputs,
    std::shared_ptr<twOutputPage> previousPage
)
{
    twFrozenInputScope scope( &inputs, this );
    return freezePage( startPos, nullptr, 0,
                       (length_t) twOutputPage::FRAME_CAPACITY,
                       env.getSRate(), previousPage );
}

// Proposal 19 dataflow stage 2 — base planner: one grid-aligned dep per
// streaming input plug. copyData reads each producer at the consumer's own
// timeline positions, so a render of [pageStart, +capacity) starting on the
// page grid consumes exactly the producer's page at the same pageStart.
twPagePlan twComponent::planPage( offset_t pageStart )
{
    twPagePlan plan;
    plan.component = shared_from_this();
    plan.pageStart = pageStart;
    plan.epoch     = contentEpochNow();

    std::lock_guard<std::mutex> lock( mutex() );
    for (const std::shared_ptr<twLatchOutput> &plug : pInputPlugs_) {
        if (!plug) continue;
        std::shared_ptr<twComponent> producer = twProducerOf( plug.get() );
        if (!producer) continue;
        plan.deps.push_back( twPageDep{ std::move(producer), pageStart } );
    }
    return plan;
}

// --- Path latency and alignment (proposal 60 §3.1, M4) --------------------

void twComponent::latencyInputs( std::vector<std::shared_ptr<twComponent>> &out ) const
{
    std::lock_guard<std::mutex> lock( mutex() );
    for (const std::shared_ptr<twLatchOutput> &plug : pInputPlugs_) {
        if (!plug) continue;
        if (std::shared_ptr<twComponent> producer = twProducerOf( plug.get() ))
            out.push_back( std::move( producer ) );
    }
}

twComponent::LatencyVisit twComponent::walkLatencyOver_(
    LatencyWalk &walk, const std::vector<std::shared_ptr<twComponent>> &ins )
{
    LatencyVisit me;
    std::uint32_t m = 0;
    for (const std::shared_ptr<twComponent> &c : ins) {
        const LatencyVisit v = walk.visit( c );
        if (v.path > m) m = v.path;
        me.moved = me.moved || v.moved;
    }
    const std::uint64_t p = (std::uint64_t) ownLatencyFrames() + m;
    me.path = p > UINT32_MAX ? UINT32_MAX : (std::uint32_t) p;
    pathLatency_.store( me.path, std::memory_order_release );
    // Our pages bake in an input whose output moved: they are stale too.
    if (me.moved) bumpContentEpoch();
    return me;
}

twComponent::LatencyVisit twComponent::walkLatency( LatencyWalk &walk )
{
    std::vector<std::shared_ptr<twComponent>> ins;
    latencyInputs( ins );
    return walkLatencyOver_( walk, ins );
}

twComponent::LatencyVisit twComponent::LatencyWalk::visit(
    const std::shared_ptr<twComponent> &c )
{
    if (!c) return LatencyVisit{};
    auto it = done.find( c.get() );
    if (it != done.end()) return it->second;
    if (active[c.get()]) return LatencyVisit{};   // a cycle: the freeze breaks it too
    active[c.get()] = true;
    keep.push_back( c );
    const LatencyVisit v = c->walkLatency( *this );
    active[c.get()] = false;
    done[c.get()] = v;
    return v;
}

std::uint32_t twComponent::publishPathLatency( const std::shared_ptr<twComponent> &root )
{
    if (!root) return 0;
    LatencyWalk walk;
    const LatencyVisit v = walk.visit( root );
    if (v.moved || v.path > 0) {
        TW_LOGD( "graph", "[PDC] published path latency: root path=%u%s (%zu components)",
                 (unsigned) v.path, v.moved ? ", alignment moved" : "",
                 walk.done.size() );
    }
    return v.path;
}

bool twComponent::findAlignLatency( const std::shared_ptr<twComponent> &root,
                                    const twComponent *producer, std::uint32_t &align )
{
    if (!root || !producer) return false;
    std::vector<std::shared_ptr<twComponent>> stack{ root };
    std::map<const twComponent *, bool> seen;
    while (!stack.empty()) {
        std::shared_ptr<twComponent> c = std::move( stack.back() );
        stack.pop_back();
        if (!c || seen[c.get()]) continue;
        seen[c.get()] = true;
        if (c->alignLatencyFor( producer, align )) return true;
        c->latencyInputs( stack );
    }
    return false;
}

// Caller must NOT hold mutex. This function does all work outside the lock.
// Caller: freezePage (holds lock briefly for cache check only)
length_t twComponent::freezePage_nolock(
    std::shared_ptr<twOutputPage> page,
    const sample_t *inputData,
    uint64_t inputOffset,
    length_t inputLength,
    std::shared_ptr<twOutputPage> previousPage
)
{
    // CRITICAL: Install a FreezeContext for cycle detection.
    // Marks this component as "being frozen" on this thread.
    // If calcOutputTo → readStreamingData → copyData tries to call freezePage
    // on this same component, FreezeContext::current() detects the cycle and
    // returns silence instead of recursing.
    FreezeContext freezeCtx(shared_from_this());

    // Mark the render window for the seek detector: from here until this
    // function returns, an EXTERNAL seek() of this component is a bug (it would
    // move the cursor the seekTo/renderFrames pair below depends on).
    FreezeInFlight inFlight( *this );

    // Initialize position and state. page->startPosition is authoritative for
    // the content; the component's current cursor is never trusted. Position is
    // generic (every seekable component can jump to startPos), internal DSP
    // state is not (a reverb tail cannot be reconstructed for an arbitrary
    // position) — so the two are handled separately:
    //
    // Contiguous case: previousPage ends exactly where this page begins, so its
    // captured internal state (reverb tails, filter memory) is the correct
    // continuation — restore it, keep state.
    //
    // Discontinuity (no previous page, or a gap/jump): state cannot be
    // reconstructed, so clear it with reset().
    //
    // In BOTH cases the position is then set explicitly: seekTo() for the
    // component's own cursor (must be state-preserving — it is a position
    // operation), seekInputStreams() for its input-side latch readers.
    // Components that cannot seek (free-running sources) simply continue from
    // their restored/reset state.
    const offset_t startPos = page->startPosition;
    // A predecessor from an older content epoch carries DSP state computed
    // against pre-edit audio; treat it as a discontinuity (reset) instead.
    const bool contiguous = previousPage
        && previousPage->validAspects != 0
        && previousPage->contentEpoch.load() >= contentEpochNow()
        && previousPage->startPosition + previousPage->validFrames == startPos;

    if (contiguous) {
        // Resume DSP state from previous page's snapshot
        std::lock_guard<std::mutex> lock(previousPage->pageMutex);
        restoreInternalState(previousPage->internalState);
    } else {
        reset();
    }
    seekTo((offset_t)startPos);
    seekInputStreams((offset_t)startPos);

    // Calculate input data available for this page
    const sample_t *pageInput = nullptr;
    length_t pageInputLength = 0;

    if (inputData && inputOffset < inputLength) {
        pageInput = inputData + inputOffset;
        pageInputLength = inputLength - inputOffset;
    }

    // Render frames into page buffer.
    // Safe: page is in the map (protected by refcount), nobody else will create it.
    // Safe to call recursively because mutex is not held.
    // Safe from infinite recursion because FreezeContext is active; calcOutputTo
    // can query pre-frozen input pages instead of calling freezePage again.
    length_t toRender = twOutputPage::FRAME_CAPACITY;
    // THE WIDTH FORK (proposal 36 §4.3, milestone B2). The decision is made on
    // the width of the PAGE IN HAND, never on getOutputChannels(): a declared
    // width is a promise about future pages, and the legacy mono-scratch and
    // calcOutputTo paths hand real components a width-1 page to fill.
    //
    // At width 1 this is byte-for-byte the pre-B2 code — not "equivalent to" it,
    // the same call — which is what keeps the byte-exactness gate meaningful.
    //
    // At width > 1 the component renders every channel in ONE pass, from one
    // seek, with one cursor advance. A per-channel loop here would advance a
    // cursor-bearing component's cursor once per channel and fill channel 1 with
    // the next page's audio. A component that has not overridden renderPageWide()
    // gets the base implementation, which refuses rather than rendering.
    length_t rendered;
    if (page->channels() > 1) {
        rendered = renderPageWide(*page, toRender, pageInput, pageInputLength);
    } else {
        // renderPageNarrow()'s default is exactly renderFrames( channelPtr(0),
        // ..., idx 0 ), the call that stood here; only an insert routing aux
        // buses overrides it (proposal 55 M1).
        rendered = renderPageNarrow(*page, toRender, pageInput, pageInputLength);
    }

    // Capture new internal state for next page resumption
    {
        std::lock_guard<std::mutex> lock(page->pageMutex);
        page->internalState = captureInternalState();
    }

    // FreezeContext is automatically destroyed at end of scope, restoring previous context
    return rendered;
}

// Phase 3: Preview-specific page freezing
// Renders component output at lower resolution for UI visualization (e.g., waveform display).
// Non-blocking: returns previous page if new page not yet ready.
std::shared_ptr<twOutputPage> twComponent::freezePreviewPage(
    offset_t startPos,
    length_t length,
    int previewSampleRate,
    int fullSampleRate,
    std::shared_ptr<twOutputPage> previousPage
)
{
    // Freeze at preview resolution: lower sample rate (typically 1kHz) for visualization
    // This allows quick redraws without waiting for full-rate processing.
    // If page not ready, return previous page for fallback rendering.
    // Note: g_inCalcOutputToPath flag is now set inside freezePage_nolock for all rendering paths.

    auto newPage = freezePage(
        startPos,
        nullptr,                    // No input data; component generates output
        0,
        length,
        previewSampleRate,          // Render at lower rate for preview
        previousPage                // Provide previous page for state restoration
    );

    // Non-blocking fallback: if new page couldn't be materialized, use previous
    if( !newPage || newPage->validFrames == 0 ) {
        return previousPage;
    }

    // Mark preview aspect as valid so UI knows data is ready
    newPage->validAspects = twAspectPreview;

    return newPage;
}

// ============================================================================
// Tier 2 Enhancement #1: Selective Invalidation with Dependency Tracking
// ============================================================================

void twComponent::addDependent(std::shared_ptr<twComponent> dependent) {
    if (!dependent) return;

    std::lock_guard<std::mutex> lock(mutex());

    // Avoid duplicate entries
    auto it = std::find(dependents_.begin(), dependents_.end(), dependent);
    if (it == dependents_.end()) {
        dependents_.push_back(dependent);
    }
}

// ============================================================================
// Phase 3 Refactor: IOVector Interface Migration
// ============================================================================

// Default implementation of calcOutputTo(IOVector&): wraps in temporary page-backed buffer
// and calls the raw-pointer interface. This provides a migration path: existing components
// can continue using the old raw-pointer interface, while new components can override
// this IOVector version for direct page-backed rendering (more efficient).
length_t twComponent::calcOutputTo( IOVector& dest, idx_t idx )
{
    // Create temporary buffer for old interface, then copy to dest
    auto tmpPage = std::make_shared<twOutputPage>();
    tmpPage->resizeMonoScratch((size_t)dest.length());

    // Call the raw-pointer version (which all existing components implement)
    length_t rendered = calcOutputTo(tmpPage->channelPtr(0), dest.length(), idx);

    // Copy rendered data into the IOVector destination
    if (rendered > 0) {
        dest.copyFrom(IOVector::CreateForPageOutput(tmpPage), 0, rendered);
    }

    return rendered;
}

// Default implementation of calcOutputTo(raw-pointer) for Phase 3 migration.
// During Phase 3, subclasses remove their raw-pointer implementations and
// get this default, which wraps the IOVector version instead.
// This reverses the old dependency: IOVector <= raw-pointer becomes raw-pointer <= IOVector.
length_t twComponent::calcOutputTo( sample_t *pDest, length_t length, idx_t idx )
{
    // Use temporary page-backed IOVector wrapper
    auto tmpPage = std::make_shared<twOutputPage>();
    tmpPage->resizeMonoScratch((size_t)length);
    IOVector dest = IOVector::CreateForPageOutput(tmpPage);

    // Call the IOVector version (the new primary interface)
    length_t rendered = calcOutputTo(dest, idx);

    // Copy result back to raw-pointer buffer. The clamp is the caller-side half
    // of proposal 36 §7 trap 21: CreateForPageOutput now sizes `dest` from the
    // scratch page's own channelFrames() rather than FRAME_CAPACITY, so an
    // override cannot legitimately report more than `length` — but the return
    // value is an override's to choose, and pDest is the CALLER's buffer of
    // exactly `length` frames. One min() is cheaper than trusting every
    // override in the tree, present and future.
    if (rendered > length) {
        rendered = length;
    }
    if (rendered > 0) {
        memcpy(pDest, tmpPage->channelPtr(0), rendered * sizeof(sample_t));
    }

    return rendered;
}

// Teardown protocol: mark as ZOMBIE, deregister from parent, notify dependents
void twComponent::teardown()
{
    // Phase 1: Mark as ZOMBIE immediately (audio thread sees this on next render)
    state_.store(ComponentState::ZOMBIE, std::memory_order_release);

    // Phase 1b: Self-deregister from parent (bidirectional handoff)
    if (auto parent = parentComponent_.lock()) {
        if (myInputIndex_ >= 0) {
            parent->removeInput(myInputIndex_);
        }
    }

    // Phase 1c: Notify dependents this component is being torn down
    std::vector<std::shared_ptr<twComponent> > depsCopy;
    {
        std::lock_guard<std::mutex> lock(mutex());
        depsCopy = dependents_;
    }
    for (auto dep : depsCopy) {
        if (dep) dep->onDependencyTeardown(shared_from_this());
    }

    // Phase 2: Snapshot children and recurse (base class has no children, subclasses override)
}

// Set input slot to nullptr (called by child during teardown)
void twComponent::removeInput(idx_t idx)
{
    std::lock_guard<std::mutex> lock(mutex());

    // Bounds check
    if (idx < 0 || idx >= (idx_t)pInputPlugs_.size()) {
        return;
    }

    // Set to nullptr (audio thread sees this immediately)
    pInputPlugs_[idx] = nullptr;
}

// Default callback when a dependency is torn down
void twComponent::onDependencyTeardown(std::shared_ptr<twComponent> dep)
{
    // Default: ignore (component handles NULL inputs gracefully)
    (void)dep;  // Suppress unused parameter warning
}
