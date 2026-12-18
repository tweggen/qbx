#include "tw/playback/twlivepump.h"

#include "tw/core/twlog.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/graph/twcomponent.h"
#include "tw/pages/tw_output_page.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>

#if defined( _WIN32 )
#  include <windows.h>
#  include <avrt.h>
#endif

namespace {
// The idle wait between "nothing to do" (the ring is full, or the pace says the
// pump is a whole lead ahead) and the next attempt. The RT's DRAIN is the pacer,
// so this is a granularity rather than a schedule — but the granularity must be
// well inside `leadFrames - blockFrames`, or the pump wakes up BEHIND the clock.
//
// QBX-214. This used to be sleep_for(2 ms), budgeted for a 1024-frame block
// ("a ring 4 blocks deep … is ~85 ms of slack"). ASIO runs at 256 frames, where
// the plan's default lead is 2 blocks = 10.7 ms, and Windows returns a 2 ms
// sleep after its 15.6 ms tick (devices inv. 13 measured the same rounding for a
// condition_variable). Every nap therefore ended with the clock past the pump:
// one reposition per wake-up, and for an instrument a reset + chase + pre-roll
// per block — heard as "parts of the buffer intermixed". The PreciseWaiter's
// high-resolution timer waits what it is asked to; 1 ms rather than a deadline
// because a STOPPED pump has no clock to derive a deadline from.
constexpr std::int64_t kIdleWaitNs = 1000000;
}  // namespace

LiveGraphPump::LiveGraphPump( twLiveMixRing &ring, const twEngineClock &clock )
    : ring_( ring ), clock_( clock )
{
}

LiveGraphPump::~LiveGraphPump()
{
    stop();
}

void LiveGraphPump::setPlan( std::shared_ptr<const twLivePlan> plan, bool keptReposition )
{
    {
        std::lock_guard<std::mutex> lock( planMutex_ );
        plan_ = std::move( plan );
    }
    // QBX-443: BEFORE the generation: the pump acquires planGen_ first and the
    // request after it, so the call that adopts this plan sees the request.
    if( keptReposition ) planRepositionReq_.store( true, std::memory_order_release );
    planGen_.fetch_add( 1, std::memory_order_release );
}

std::shared_ptr<const twLivePlan> LiveGraphPump::plan() const
{
    std::lock_guard<std::mutex> lock( planMutex_ );
    return plan_;
}

void LiveGraphPump::resetStats()
{
    blocks_.store( 0, std::memory_order_relaxed );
    repositions_.store( 0, std::memory_order_relaxed );
    catchUps_.store( 0, std::memory_order_relaxed );
    frozenMisses_.store( 0, std::memory_order_relaxed );
    shortfalls_.store( 0, std::memory_order_relaxed );
    ringFull_.store( 0, std::memory_order_relaxed );
    resyncFrames_.store( 0, std::memory_order_relaxed );
    resyncs_.store( 0, std::memory_order_relaxed );
    catchUpResyncFrames_.store( 0, std::memory_order_relaxed );
    forcedLateCatchUpFrames_.store( 0, std::memory_order_relaxed );
    tornReads_.store( 0, std::memory_order_relaxed );
    loopPasses_.store( 0, std::memory_order_relaxed );
    earlyChases_.store( 0, std::memory_order_relaxed );
    chaseMisses_.store( 0, std::memory_order_relaxed );
    chaseMissFrames_.store( 0, std::memory_order_relaxed );
    excusedCatchUps_.store( 0, std::memory_order_relaxed );
    excusedCatchUpFrames_.store( 0, std::memory_order_relaxed );
}

// --------------------------------------------------------------- the thread

void LiveGraphPump::start()
{
    if( running_.load( std::memory_order_acquire ) ) return;
    stopFlag_.store( false, std::memory_order_relaxed );
    stallSynced_ = false;   // QBX-320: no debt carried in from another run
    resyncDebt_  = 0;
    catchUpDebt_ = 0;       // QBX-323: likewise for skipped positions
    lateUntil_   = -1;
    lateReleased_ = false;
    waiter_.open();
    running_.store( true, std::memory_order_release );
    thread_ = std::thread( [this] { loop(); } );
}

// A pump that was never started returns at once; its waiter's handles (if any)
// are closed by ~PreciseWaiter.
void LiveGraphPump::stop()
{
    if( !running_.load( std::memory_order_acquire ) && !thread_.joinable() ) return;
    stopFlag_.store( true, std::memory_order_release );
    waiter_.wake();
    if( thread_.joinable() ) thread_.join();
    running_.store( false, std::memory_order_release );
    waiter_.close();
}

void LiveGraphPump::loop()
{
    // The two markers, in this order and once: markLiveThread() sets the
    // per-thread render policy to Never (a freezePage from here is silence plus
    // a counter, never a block on a mutex and a disk read) AND marks the log
    // sink non-blocking, exactly as the RT callback does.
    twRtThreadGuard::markLiveThread();

#if defined( _WIN32 )
    // Best-effort, exactly like WASAPIBackend's render thread. A pump that gets
    // preempted by a browser tab produces the same audio, late; MMCSS is what
    // stops "late" from being the common case.
    DWORD  mmcssIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW( L"Pro Audio", &mmcssIndex );
#endif

    while( !stopFlag_.load( std::memory_order_acquire ) ) {
        // Fill the ring while there is room; the RT's drain paces us.
        bool produced = false;
        while( renderOneBlock() ) {
            produced = true;
            if( stopFlag_.load( std::memory_order_acquire ) ) break;
        }
        if( stopFlag_.load( std::memory_order_acquire ) ) break;
        (void)produced;
        loopPasses_.fetch_add( 1, std::memory_order_relaxed );
        waiter_.waitUntil( audio::MidiOutScheduler::hostNowNs() + kIdleWaitNs );
    }

#if defined( _WIN32 )
    if( mmcss ) AvRevertMmThreadCharacteristics( mmcss );
#endif
}

namespace {
// What the pump hands insert `k` of `t` that decides WHERE on the timeline its
// material is and what its chase rebuilds: the lag (QBX-426's insertLin) and
// whether the sequenced feed reaches it (the transport applied on adoption).
std::uint32_t insertLag( const twLiveTrackPlan &t, std::size_t k )
{
    return k < t.insertLin.size() ? t.insertLin[k] : 0u;
}
bool insertFeed( const twLivePlan &plan, const twLiveTrackPlan &t )
{
    return plan.transport.feedEnabled && t.sequenced;
}
}  // namespace

// ONE EXPLICIT REPOSITION, THROUGH THE PLAN (design D2/D4) -- never through the
// app, which is not on this thread and does not know when a block boundary is.
// A generator then resets, chases and pre-rolls on its next render; an effect
// starts a fresh contiguous run.
//
// It also opens a NEW RUN on the ring. Everything already queued describes the
// timeline we are abandoning, and the consumer's keep-the-future rule would
// hold it forever -- so the run id is bumped here and the consumer drops the
// stale entries on its next call, which is what unblocks the producer.
void LiveGraphPump::applyReposition( const twLivePlan &plan, offset_t want,
                                     bool keepsTimeline, bool keepRun, bool fellBehind )
{
    nextPos_    = want;
    blockIndex_ = 0;
    repositionReq_.store( false, std::memory_order_release );
    planRepositionReq_.store( false, std::memory_order_release );
    // QBX-428: a seek, a wrap or a transport edge leaves nothing to keep
    // whole -- the click is the plain read at the plan's offset from here (a
    // move kept past a seek back would put the beats before its flip at the
    // old read). An explicit reposition onto the timeline the RT is already
    // playing (an arm publishes and repositions, with the clock inside what
    // we rendered) is NOT a seek: what was heard before `want` was the old
    // plan's, so a move adopted with it begins at `want`. No deallocation.
    if( !keepsTimeline ) posMoves_.clear();
    repositions_.fetch_add( 1, std::memory_order_relaxed );
    // QBX-436: a new plan on the timeline already playing KEEPS what is
    // queued - the same frames of the same timeline, which the RT is playing
    // - and goes on from the end of it (`want` == nextPos_). A new run here
    // made the consumer drop them all, and the RT had nothing until this
    // plan's first block came back from its chase and pre-roll.
    if( keepRun ) keptRepositions_.fetch_add( 1, std::memory_order_relaxed );
    else          ring_.setRun( ++runId_ );
    // QBX-449 (kept-live-run-is-not-re-chased; playback inv. 17 as amended):
    // ON A KEPT RUN, A PROCESSOR WHOSE MAPPING DID NOT CHANGE KEEPS ITS OWN
    // RUN TOO. The pump goes on from the end of the queue, so such a
    // processor's next block starts exactly where its last one ended - the
    // same timeline, the same material position. Forgetting it there (as
    // QBX-436 did, for every processor) re-chased every staying instrument
    // at every arm or disarm of ANOTHER member: up to a 4 s pre-roll each, in
    // the one block before the clock (11 - 48 ms of a ~42 ms lead, QBX-443's
    // starved ring), and a note held past the 4 s cap came back at another
    // PHASE (QBX-449's 0.152 step on the staying track). Only a processor the
    // pump did not render under the last plan, or whose lag or feed moved,
    // is repositioned: its material position moved, so its continuity is
    // forgotten and it chases at `want` as before. A lag change the slot's
    // own rule would take for a live catch-up (a lag shrinking by at most
    // kLiveCatchUpMaxFrames) is therefore still a reposition. A seek, a wrap,
    // a transport edge or requestReposition() (no keepRun) forgets every one.
    //
    // QBX-443 (the author's decision `live-flip-chase-early-missed-block-is-
    // a-bound`; inv. 17 as amended): ON A KEPT RUN THE CHASE IS MADE NOW, NOT
    // BY THE BLOCK. A processor whose mapping changed must be re-chased - its
    // material position moved (a flip that moves D moves a folder
    // instrument's lag 0 <-> 4800) - and forgetContinuity() left that chase
    // to the block at `want`, which the pace renders only once the clock is
    // within one lead of it (~42 ms at 1024 frames), the reset + chase + up
    // to 4 s of pre-roll included: 25 - 48 ms measured, and on a loaded box
    // the block came back after the RT had played past it - one or two
    // device blocks of the whole live lane at exactly 0. chaseLive() runs
    // that same chase HERE, where the kept plan is adopted: the position is
    // already known (`want`, the end of the queue) and the clock is a whole
    // lead plus up to a block behind it, so the chase has that much more
    // time and the block itself only renders its frames. A processor
    // chaseLive() declines (an effect, nothing owned) forgets continuity as
    // before. A chase still too slow for that is counted, never hidden
    // (chaseMisses(), settleChaseAccount()).
    bool chased = false;
    for( const twLiveTrackPlan &t : plan.tracks )
        for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
            const std::shared_ptr<audio::twPluginSlotProcessor> &sp = t.inserts[k];
            if( !sp ) continue;
            if( keepRun && keptMapping( plan, t, k ) ) {
                keptContinuities_.fetch_add( 1, std::memory_order_relaxed );
                continue;
            }
            if( keepRun ) {
                chased = true;
                if( sp->chaseLive( want, plan.sampleRate, insertLag( t, k ) ) ) {
                    earlyChases_.fetch_add( 1, std::memory_order_relaxed );
                    continue;
                }
            }
            sp->forgetContinuity();
        }
    // THE MISS ACCOUNT (QBX-443). A kept reposition that re-chased anything
    // opens one, at `want`, unless one is open already (two flips inside one
    // block: the earlier position is where the RT may first go without).
    // Any other reposition while one is open: a FALL-BEHIND (no request, the
    // clock past the queue by more than a catch-up - the chase made the pump
    // that late, QBX-453's road) keeps it open, so the frames it costs are
    // the chase's; a seek, a wrap, a transport edge or a request starts
    // positions that have nothing to do with it, and closes it uncounted.
    if( keepRun ) {
        if( chased && !chasePending_ ) {
            chasePending_ = true;
            chaseAt_      = want;
        }
    } else if( chasePending_ && !fellBehind ) {
        chasePending_ = false;
    }
    // QBX-453: the chases above were the pump's own work; the clock they
    // cost is excused (noteOwnWorkEnded(), renderOneBlock()'s catch-up).
    if( chased ) noteOwnWorkEnded( plan.transport.playing );
}

// QBX-453 (playback inv. 17 as amended): THE PUMP'S OWN LATENESS IS NOT A
// SEEK. A chase is reset + chase + up to 4 s of pre-roll on this thread; on a
// heavy instrument (~27x realtime) that alone is ~150 ms, so the next block's
// start lay past kLiveCatchUpMaxFrames behind the clock, the pump took that
// for a fall-behind reposition, forgot every processor, chased again in the
// block - and was that late again: 29 consecutive 4 s pre-rolls, the armed
// track never sounding and every staying one silenced with it. So the
// catch-up bound counts from where the pump's own DISCARDED work ended - a
// chase at adoption, a reposition's block (its chases), a catch-up (its gap
// render): the clock is read right after it, and a fall-behind whose part
// past that point is within the bound is a catch-up of the whole gap
// (renderOneBlock()). Lateness from anything else - the OS descheduling the
// pump, a seek - still counts in full. Torn twice, invalid, or stopped: no
// excuse.
void LiveGraphPump::noteOwnWorkEnded( bool playing )
{
    ownWorkValid_ = false;
    if( !playing ) return;
    twEnginePosition p = clock_.read();
    if( p.torn ) p = clock_.read();
    if( !p.valid() ) return;
    ownWorkEnd_   = p.nextFrame < 0 ? 0 : (offset_t)p.nextFrame;
    ownWorkValid_ = true;
}


bool LiveGraphPump::keptMapping( const twLivePlan &plan, const twLiveTrackPlan &t,
                                 std::size_t k ) const
{
    if( !haveRenderedMap_ ) return false;
    const audio::twPluginSlotProcessor *p = t.inserts[k].get();
    for( const RenderedMapping &m : renderedMap_ )
        if( m.key == p && !m.proc.expired() )
            return m.lag == insertLag( t, k ) && m.feed == insertFeed( plan, t );
    return false;   // not rendered under the last plan: new to the pump's run
}

// QBX-443: THE MISS ACCOUNT OF A CHASE. The RT has played past a block's
// start once the clock's next frame is beyond it, so a block committed with
// `nextFrame > pos` is DEAD (the consumer drops it: the RT went without), and
// so is every position a catch-up or a fall-behind reposition skipped. The
// account opened at chaseAt_ closes at the first block committed with the
// clock not past its start: the frames [chaseAt_, pos) were played without
// the pump's entry, and if there are any, that is ONE chase miss of that many
// frames (chaseMisses(), chaseMissFrames()). Read with the clock AFTER the
// render and before the commit, so a dead block is never counted as in time;
// the RT reaching `pos` in the few microseconds between this read and the
// commit is the one race it does not see (it then counts nothing, the entry
// having been there an instant late). A torn or invalid reading settles
// nothing: the next commit asks again. Stopped, nothing is due.
void LiveGraphPump::settleChaseAccount( offset_t pos, length_t block, bool playing )
{
    if( !playing ) {
        chasePending_ = false;
        return;
    }
    twEnginePosition p = clock_.read();
    if( p.torn ) p = clock_.read();
    if( !p.valid() ) return;
    if( (offset_t)p.nextFrame > pos ) return;   // dead: the next block decides
    chasePending_ = false;
    if( pos > chaseAt_ ) {
        chaseMisses_.fetch_add( 1, std::memory_order_relaxed );
        chaseMissFrames_.fetch_add( (std::uint64_t)( pos - chaseAt_ ), std::memory_order_relaxed );
        TW_LOGW( "playback", "[live] CHASE MISS: the chase at %lld reached the ring only "
                 "at %lld (%lld frames, %lld blocks, the RT went without)",
                 (long long)chaseAt_, (long long)pos, (long long)( pos - chaseAt_ ),
                 (long long)( ( pos - chaseAt_ + (offset_t)block - 1 ) / (offset_t)block ) );
    }
}

// ---------------------------------------------------------------- one block

bool LiveGraphPump::renderOneBlock()
{
    // The harness calls this on ITS thread, so the marker belongs here and not
    // only in loop(): the ownership guard identifies "the pump" by exactly this
    // per-thread flag, and a synchronous harness must be the pump for the
    // duration of the call or every render would be refused.
    twRtThreadGuard::markLiveThread();

    // --- adopt a new plan --------------------------------------------------
    const std::uint64_t gen = planGen_.load( std::memory_order_acquire );
    if( gen != heldGen_ ) {
        std::shared_ptr<const twLivePlan> next;
        {
            std::lock_guard<std::mutex> lock( planMutex_ );
            next = plan_;
        }
        // The OLD plan dies HERE, at the top of a block, with nothing of it in
        // flight — which is what "released after the pump's next block" means.
        // Proposal 60 M10: but not before its delay lines have handed their
        // history to the new plan's (carryLatencyState, below).
        std::shared_ptr<const twLivePlan> prev = std::move( held_ );
        held_    = std::move( next );
        heldGen_ = gen;

        // Per-plan state. Allocated ON ADOPTION, never inside a block.
        heldPages_.clear();
        pageBase_.clear();
        resultBuf_.clear();
        std::size_t nPages = 0, widest = 0;
        if( held_ ) {
            pageBase_.reserve( held_->tracks.size() );
            resultBuf_.assign( held_->tracks.size(), 0 );
            for( const twLiveTrackPlan &t : held_->tracks ) {
                pageBase_.push_back( nPages );
                nPages += t.frozenInputs.size();
                widest = std::max( widest, (std::size_t)t.channels );
            }
        }
        heldPages_.assign( nPages, nullptr );
        inPtrs_.assign( widest, nullptr );
        outPtrs_.assign( widest, nullptr );
        fadeFromOffset_.assign( nPages, 0 );
        fadeDone_.assign( nPages, held_ ? held_->fadeFrames : 0u );
        fadeScratch_.assign( held_ ? 2u * widest * (std::size_t)std::max<length_t>( held_->blockFrames, 0 )
                                   : 0u, 0.0f );
        if( held_ && prev.get() != held_.get() ) carryLatencyState( prev.get(), *held_ );
        prev.reset();
        // QBX-449: the mapping each processor will be rendered with under
        // this plan, swapped into renderedMap_ by the first block rendered
        // with it (below). Allocated here, on adoption.
        adoptedMap_.clear();
        if( held_ )
            for( const twLiveTrackPlan &t : held_->tracks )
                for( std::size_t k = 0; k < t.inserts.size(); ++k )
                    if( t.inserts[k] )
                        adoptedMap_.push_back( { t.inserts[k].get(), t.inserts[k],
                                                 insertLag( t, k ),
                                                 insertFeed( *held_, t ) } );

        // THE RING MUST BE DEEP ENOUGH FOR THE PLAN's LEAD. Warned rather than
        // clamped: the ring is sized by openLive() and the lead by the plan
        // builder, and the symptom of a mismatch is a pump that idles with the
        // ring full while the RT starves, which reads as "the live lane does
        // not work" and nothing else.
        if( held_ && ring_.configured() &&
            ring_.depth() < held_->requiredRingDepth() && !loggedShallowRing_ ) {
            loggedShallowRing_ = true;
            TW_LOGW( "playback", "[live] ring is %u deep but the plan's lead of %lld "
                     "frames needs %u; the pump will idle short of its lead",
                     (unsigned)ring_.depth(), (long long)held_->leadFrames,
                     (unsigned)held_->requiredRingDepth() );
        }

        // THE TRANSPORT IS APPLIED FROM THE PLAN, once per adoption. The plan
        // builder decides it (design D2); pushing it through here is what makes
        // it impossible for the plan and the processors to disagree about
        // whether the transport is running, which they otherwise could for one
        // block after every rebuild. One bounded lock per processor, on a plan
        // swap, never inside a block.
        if( held_ )
            for( const twLiveTrackPlan &t : held_->tracks ) {
                audio::twLiveTransport tx = held_->transport;
                if( !t.sequenced ) {   // QBX-286: an arrangement's track
                    tx.feedEnabled      = false;
                    tx.holdAutomationAt = 0;
                }
                for( const std::shared_ptr<audio::twPluginSlotProcessor> &s : t.inserts )
                    if( s ) s->setLiveTransport( tx );
            }
        // POSITION STATE SURVIVES A SWAP. A plan is rebuilt for a fader move or
        // a device change as readily as for an arm, and forcing a reposition on
        // every rebuild would click for no reason. The FIRST adoption still
        // repositions, because havePos_ is false.
    }

    // --- clock stalls (QBX-320) ----------------------------------------------
    // Folded on every call, before anything can return, so a stall is counted
    // once however many calls idle after it. The debt is PAID below, right
    // before the inputs are pulled for a block that is actually rendered.
    {
        const std::uint64_t stalled = clock_.stalledFrames();
        if( !stallSynced_ ) {
            stallSeen_   = stalled;
            stallSynced_ = true;
        } else if( stalled > stallSeen_ ) {
            resyncDebt_ += stalled - stallSeen_;
            stallSeen_   = stalled;
            resyncs_.fetch_add( 1, std::memory_order_relaxed );
        }
    }

    const twLivePlan *plan = held_.get();
    if( !plan || plan->empty() ) return false;

    const length_t block = plan->blockFrames;
    if( block <= 0 ) return false;

    // --- the live clock and the pacing (design D2; review fix 2) -----------
    const bool playing = plan->transport.playing;
    // READ, do not consume: a request must survive a block we decide not to
    // render (a full ring, or a pace that says idle), or the app's explicit
    // "reposition now" is silently lost exactly when the ring is congested.
    // QBX-436: a PLAN reposition (requestPlanReposition) is a forced one that
    // may keep the queued run - only when nothing stronger is asked for.
    const bool strongForced = repositionReq_.load( std::memory_order_acquire );
    const bool forced = strongForced ||
                        planRepositionReq_.load( std::memory_order_acquire );
    bool     keepRun = false;

    bool     reposition = forced || !havePos_ || ( havePos_ && playing != wasPlaying_ );
    bool     catchUp    = false;
    // QBX-453: the catch-up is past kLiveCatchUpMaxFrames, excused because
    // the pump's own discarded work made it that late (noteOwnWorkEnded()).
    bool     excusedCatchUp = false;
    // QBX-443: the clock past the queue by more than a catch-up, nothing
    // requested - a reposition the pump's own lateness made (applyReposition()
    // keeps an open miss account across it).
    bool     fellBehind = false;
    // QBX-428: the reposition lands on the timeline the RT is playing (an
    // explicit request with the clock inside, or just behind, what we
    // rendered) -- see applyReposition().
    bool     keepsTimeline = false;
    offset_t want       = havePos_ ? nextPos_ : plan->stoppedAnchor;

    if( playing ) {
        twEnginePosition p = clock_.read();
        // TEST SEAM (QBX-446): this read comes back torn, as one taken while
        // the RT was preempted between stamp()'s guard stores would.
        if( havePos_ && tornReqForTest_.load( std::memory_order_relaxed ) > 0 ) {
            std::int64_t k = tornReqForTest_.load( std::memory_order_acquire );
            while( k > 0 && !tornReqForTest_.compare_exchange_weak(
                                k, k - 1, std::memory_order_acq_rel ) ) {}
            if( k > 0 ) {
                p      = twEnginePosition{};
                p.torn = true;
            }
        }
        // A TORN READING IS "ASK AGAIN", NOT "NO CLOCK" (QBX-446). The RT is
        // stamping right now, so the clock exists and is moving; rendering on
        // the virtual counter here (design D2's answer to a clock that is
        // GONE) is a block nobody paced. It used to be exactly that: one block
        // past the lead and into the ring's last slot, and on the next real
        // reading `nextPos > nf + lead + block`, which is the clock-moved-back
        // branch - a reposition, the queued run dropped by the RT (a block of
        // silence) and every insert's continuity forgotten. So skip this
        // wake: nothing has been decided or consumed, the request flags are
        // only read, and loop() re-reads within its 1 ms idle wait. Only with
        // a position: without one there is no pace to lose, and the adoption
        // path below is D2's as before.
        if( p.torn && havePos_ ) {
            tornReads_.fetch_add( 1, std::memory_order_relaxed );
            return false;
        }
        if( p.valid() ) {
            lastSeq_ = p.seq;
            offset_t nf = (offset_t)p.nextFrame;
            if( nf < 0 ) nf = 0;
            const offset_t lead = plan->leadFrames;

            // TEST SEAM (QBX-323): be late on purpose. Idle -- render
            // nothing, so the RT drains the ring and the clock overtakes us --
            // until the clock has passed our own position by the frames asked
            // for; then fall through into the same decision a descheduled pump
            // meets when it wakes up.
            if( havePos_ ) {
                if( lateReqForTest_.load( std::memory_order_relaxed ) != 0 ) {
                    const std::int64_t late =
                        lateReqForTest_.exchange( 0, std::memory_order_acq_rel );
                    if( late > 0 ) lateUntil_ = nextPos_ + (offset_t)late;
                }
                if( lateUntil_ >= 0 ) {
                    if( nf < lateUntil_ ) return false;
                    lateUntil_    = -1;
                    lateReleased_ = true;
                }
            }

            if( !havePos_ ) {
                want = nf;
            } else if( nextPos_ < nf ) {
                const bool fromSeam = lateReleased_;
                // FELL BEHIND, or a seek forward past everything we covered.
                //
                // A LITTLE behind is a CATCH-UP (QBX-214): the same timeline,
                // reached late. Nothing is forgotten — a live-owned instrument
                // renders the skipped frames with the output discarded and keeps
                // every voice, an effect carries on — so lateness costs what it
                // costs any host after an xrun: the frames that were missed. A
                // reposition here used to cost an instrument reset + chase +
                // pre-roll, which is dearer than the block it was late for and
                // so invited the next late wake-up. Beyond the bound (a real
                // seek) re-rendering the gap would cost more than that, so it
                // stays a reposition.
                if( forced && playing == wasPlaying_ &&
                    nf - nextPos_ <= (offset_t)audio::twPluginSlotProcessor::kLiveCatchUpMaxFrames )
                    keepsTimeline = true;
                // QBX-453: THE BOUND COUNTS FROM WHERE THE PUMP'S OWN WORK
                // ENDED (noteOwnWorkEnded()). Lateness the last chase or
                // catch-up cost is not a reason to chase again; only what
                // came after it is held to the bound. The whole gap is still
                // capped at the 4 s pre-roll ceiling: beyond it a reposition
                // costs less than rendering the gap (an instrument that slow
                // cannot play live either way).
                const offset_t lateBy = nf - nextPos_;
                const offset_t K      = (offset_t)audio::twPluginSlotProcessor::kLiveCatchUpMaxFrames;
                const offset_t cap    = plan->sampleRate > 0
                    ? (offset_t)plan->sampleRate *
                          (offset_t)audio::twPluginSlotProcessor::kMaxPreRollSeconds
                    : K;
                if( !reposition && lateBy > K && lateBy <= cap && ownWorkValid_ &&
                    nf - std::max( nextPos_, ownWorkEnd_ ) <= K )
                    excusedCatchUp = true;
                if( !reposition && ( lateBy <= K || excusedCatchUp ) ) {
                    catchUp = true;
                    if( fromSeam )
                        forcedLateCatchUpFrames_.fetch_add( (std::uint64_t)( nf - nextPos_ ),
                                                            std::memory_order_relaxed );
                } else {
                    if( !reposition ) fellBehind = true;
                    reposition = true;
                }
                want = nf;
            } else if( nextPos_ > nf + lead + (offset_t)block ) {
                // THE CLOCK MOVED BACK: a seek back or a loop wrap. What we
                // have rendered describes a future that no longer exists.
                reposition = true;
                want       = nf;
            } else if( forced ) {
                keepsTimeline = ( playing == wasPlaying_ );
                // QBX-436: a new PLAN on the timeline being played goes on
                // from the end of what is queued and keeps it; a seek or a
                // transport edge starts over at the clock.
                keepRun = !strongForced && keepsTimeline;
                want    = keepRun ? nextPos_ : nf;
            }

            lateReleased_ = false;

            // THE PACE. Everything inside [nf, nf + lead) is covered; anything
            // beyond it is latency the user pays for nothing. Idle instead.
            const offset_t after = reposition ? want : nextPos_;
            if( after >= nf + lead ) {
                // Adopt the reposition decision even though we are not
                // rendering this block: the RT is ahead of us and the next
                // call must not count the same jump twice.
                if( reposition ) {
                    applyReposition( *plan, want, keepsTimeline, keepRun, fellBehind );
                    havePos_    = true;
                    wasPlaying_ = playing;
                }
                return false;
            }
        } else if( !havePos_ ) {
            // The device has not published yet (twSpeaker defers the start
            // until the readahead is primed). Start from the locator; the first
            // real publication that disagrees is one reposition.
            want = plan->stoppedAnchor;
        }
    } else if( reposition ) {
        want = plan->stoppedAnchor;
    }

    // THE REPOSITION IS APPLIED BEFORE THE RING SLOT IS CLAIMED, so a full ring
    // cannot lose it. That matters most in exactly the case a reposition
    // creates: the ring is full of the run we are abandoning, and the run bump
    // inside applyReposition() is what tells the consumer to throw it away and
    // let the producer back in.
    if( reposition ) applyReposition( *plan, want, keepsTimeline, keepRun, fellBehind );
    else if( catchUp ) {
        // No new RUN: everything still queued is behind `want`, and the
        // consumer drops wholly-behind entries itself (twlivering.cc). No
        // forgetContinuity(): the processors' own catch-up rule sees the jump.
        //
        // THE SKIPPED POSITIONS ARE OWED TO THE INPUT (QBX-323). The pump
        // pulls input only for the blocks it renders, and a catch-up renders
        // none for [nextPos_, want) -- while a streaming input kept arriving at
        // the device rate the whole time the pump was late. Without this the
        // input stays exactly that much deeper, and everything monitored from
        // it that much later, until disarm: inv. 16b's latency class, reached
        // without any clock stall. Paid below with the stall debt.
        //
        // QBX-453: AN EXCUSED CATCH-UP is past the processors' own bound
        // (plugins inv. 45a), so each is caught up HERE, through
        // catchUpLive() - a generator renders the gap discarded, an effect
        // carries on - and the block then continues every run. A processor
        // that declines (no continuity, a gap that is not its run's) is left
        // to render()'s own rule, as before.
        if( excusedCatchUp ) {
            const length_t gap = (length_t)( want - nextPos_ );
            for( const twLiveTrackPlan &t : plan->tracks )
                for( std::size_t k = 0; k < t.inserts.size(); ++k )
                    if( t.inserts[k] )
                        (void)t.inserts[k]->catchUpLive( want, plan->sampleRate,
                                                         insertLag( t, k ), gap );
            excusedCatchUps_.fetch_add( 1, std::memory_order_relaxed );
            excusedCatchUpFrames_.fetch_add( (std::uint64_t)gap, std::memory_order_relaxed );
            TW_LOGW( "playback", "[live] EXCUSED CATCH-UP over %lld frames to %lld: the "
                     "pump's own chase / catch-up made it late (the bound counts from "
                     "%lld); no reposition, no second chase",
                     (long long)gap, (long long)want, (long long)ownWorkEnd_ );
        }
        catchUpDebt_ += (std::uint64_t)( want - nextPos_ );
        nextPos_ = want;
        catchUps_.fetch_add( 1, std::memory_order_relaxed );
    }

    float *dest = ring_.beginWrite();
    if( !dest ) {
        ringFull_.fetch_add( 1, std::memory_order_relaxed );
        return false;   // the RT is not draining: DROP, never block or grow
    }

    // TEST SEAM (QBX-447): the block is decided and its slot claimed; a hook
    // armed by forceLateCommitForTest() runs here, before the render and the
    // commit, as the OS descheduling the pump at this point would.
    if( lateCommitArmed_.load( std::memory_order_acquire ) &&
        lateCommitArmed_.exchange( false, std::memory_order_acq_rel ) ) {
        lateCommits_.fetch_add( 1, std::memory_order_relaxed );
        if( lateCommitHook_ ) lateCommitHook_( nextPos_, block );
    }

    const offset_t pos = nextPos_;

    // QBX-449: this block is rendered under the held plan, so from here the
    // processors' runs continue ITS mapping. A swap, never an allocation.
    if( !haveRenderedMap_ || renderedMapGen_ != heldGen_ ) {
        renderedMap_.swap( adoptedMap_ );
        renderedMapGen_  = heldGen_;
        haveRenderedMap_ = true;
    }

    // --- resync the live input after a clock stall (QBX-320) ----------------
    // THE CLASS, not the trigger. While the clock stood still the pump, which
    // paces on it (inv. 16), idled -- and the device input did not: it kept
    // arriving at the device rate, so every input stream is now exactly the
    // stalled frames DEEPER than before, and everything monitored from it
    // would be that much late for the rest of the arm (QBX-318 mechanism B:
    // one 1024-frame block per stall, measured). Dropping exactly the stall
    // restores the depth, and therefore the latency, the input had before it.
    // A source that has not received the whole backlog yet pays what it has;
    // the rest stays owed to the next block. A plan with no streaming input
    // owes nothing.
    //
    // A CATCH-UP owes the same (QBX-323): the positions it skipped were never
    // pulled. Both debts are paid by one discard, the stall's first, and
    // counted apart.
    const std::uint64_t owed = resyncDebt_ + catchUpDebt_;
    if( owed > 0 ) {
        std::uint64_t paid = 0;
        bool          any  = false;
        for( const twLiveTrackPlan &t : plan->tracks ) {
            if( !t.input || !t.input->isStream() ) continue;
            const std::uint64_t got = (std::uint64_t)t.input->discard( (std::size_t)owed );
            paid = any ? std::min( paid, got ) : got;
            any  = true;
        }
        if( !any ) {
            resyncDebt_  = 0;
            catchUpDebt_ = 0;
        } else {
            paid = std::min( paid, owed );
            const std::uint64_t toStall = std::min( paid, resyncDebt_ );
            const std::uint64_t toCatch = paid - toStall;
            resyncDebt_  -= toStall;
            catchUpDebt_ -= toCatch;
            if( toStall ) resyncFrames_.fetch_add( toStall, std::memory_order_relaxed );
            if( toCatch ) catchUpResyncFrames_.fetch_add( toCatch, std::memory_order_relaxed );
        }
    }

    // --- the closure, children first ---------------------------------------
    for( std::size_t i = 0; i < plan->tracks.size(); ++i )
        renderTrack( *plan, (int)i, block, pos );

    // --- publish ------------------------------------------------------------
    const twLiveTrackPlan &top = plan->tracks[(std::size_t)plan->outputTrack];
    const float *src = plan->scratch( plan->outputTrack, resultBuf_[(std::size_t)plan->outputTrack] );
    const std::size_t stride = plan->scratchStride();
    const std::uint32_t ringCh    = ring_.channels();
    const std::size_t   ringFrames = (std::size_t)ring_.framesPerEntry();
    // The ring was sized for the DEVICE block and the plan for the same number,
    // but they are set by two different callers; clamping here is what makes a
    // disagreement a short block rather than a write past the slot.
    const std::size_t   n = std::min<std::size_t>( (std::size_t)block, ringFrames );
    for( std::uint32_t c = 0; c < ringCh; ++c ) {
        const idx_t sc = ( (idx_t)c < top.channels ) ? (idx_t)c : (idx_t)( top.channels - 1 );
        const float *s = src + (std::size_t)sc * stride;
        float       *d = dest + (std::size_t)c * ringFrames;
        std::copy( s, s + n, d );
    }
    // QBX-438: THE FLUX LAYER - the flipping members' share of what was just
    // copied, through the same channel clamps (ring channel c reads the
    // output's channel min(c, top-1), which sums member channel min(., m-1)).
    // The path from a member to the output is a unity sum, so the share is
    // exact and `full - flux` is the steady members to the last bit a float
    // subtraction allows.
    std::uint64_t fluxTag = 0;
    if( plan->fluxTag != 0 && !plan->fluxTracks.empty() ) {
        if( float *fx = ring_.fluxWrite() ) {
            fluxTag = plan->fluxTag;
            for( std::uint32_t c = 0; c < ringCh; ++c ) {
                const idx_t tc = ( (idx_t)c < top.channels ) ? (idx_t)c : (idx_t)( top.channels - 1 );
                float *d = fx + (std::size_t)c * ringFrames;
                std::fill( d, d + n, 0.0f );
                for( int f : plan->fluxTracks ) {
                    const twLiveTrackPlan &ft = plan->tracks[(std::size_t)f];
                    const float *fs = plan->scratch( f, resultBuf_[(std::size_t)f] );
                    if( !fs ) continue;
                    const idx_t mc = ( tc < ft.channels ) ? tc : (idx_t)( ft.channels - 1 );
                    const float *s = fs + (std::size_t)mc * stride;
                    for( std::size_t i = 0; i < n; ++i ) d[i] += s[i];
                }
            }
        }
    }
    // QBX-453: a block that repositioned or caught up did discarded work of
    // its processors (the chase in render(), the gap) - where the clock
    // stands now is where that work ended. A block that did neither needs
    // nothing: it is rendered only with the pump not behind, so its end is
    // past every clock reading taken before it and the excuse (counted from
    // max(nextPos_, ownWorkEnd_)) no longer reaches anything.
    if( reposition || catchUp ) noteOwnWorkEnded( playing );
    // QBX-443: THE MISS ACCOUNT, settled by the first block that reaches the
    // ring IN TIME after a kept reposition's chase (applyReposition()).
    if( chasePending_ ) settleChaseAccount( pos, block, playing );
    ring_.commit( (std::int64_t)pos, (std::uint32_t)n, plan->flipEpoch,
                  plan->flipEpochPrime, playing, plan->generation, fluxTag );

    nextPos_ = pos + (offset_t)block;
    ++blockIndex_;
    havePos_    = true;
    wasPlaying_ = playing;
    lastPos_.store( pos, std::memory_order_relaxed );
    blocks_.fetch_add( 1, std::memory_order_relaxed );
    return true;
}

void LiveGraphPump::renderTrack( const twLivePlan &plan, int index, length_t frames,
                                 offset_t pos )
{
    const twLiveTrackPlan &t = plan.tracks[(std::size_t)index];
    const idx_t       nch    = t.channels;
    const std::size_t stride = plan.scratchStride();

    int    cur = 0;
    float *sig = plan.scratch( index, cur );
    if( !sig ) return;

    // 1. THE SOURCE. Zeroed first so every path below is a SUM and a missing
    //    input is silence rather than the previous block's audio.
    std::fill( sig, sig + (std::size_t)nch * stride, 0.0f );
    for( idx_t c = 0; c < nch; ++c ) outPtrs_[(std::size_t)c] = sig + (std::size_t)c * stride;

    if( t.input ) {
        // PROPOSAL 60 M10: a POSITIONAL source (the metronome) is pulled where
        // its sound leaves the plan D late (twLiveTrackPlan::inputOffset); a
        // stream ignores the position. QBX-428: across a MOVED offset (a
        // change of D) the source is told where the read was and where the
        // move began, so it can keep each beat once and whole.
        PositionalMove *mv = nullptr;
        if( t.positional && t.key != 0 )
            for( PositionalMove &m : posMoves_ )
                if( m.key == t.key ) { mv = &m; break; }
        std::size_t got;
        if( mv ) {
            if( !mv->begun ) { mv->at = pos; mv->begun = true; }
            got = t.input->pullAcrossMove( outPtrs_.data(), (std::size_t)nch,
                                           (std::size_t)frames, pos, mv->to, mv->from, mv->at );
        } else {
            const offset_t at = t.positional ? pos + (offset_t)t.inputOffset : pos;
            got = t.input->pull( outPtrs_.data(), (std::size_t)nch, (std::size_t)frames, at );
        }
        if( got < (std::size_t)frames )
            shortfalls_.fetch_add( 1, std::memory_order_relaxed );
    }

    // A folder's LIVE children, already rendered (the plan is topologically
    // ordered and finalize() proved it), each already through its own
    // alignment line (proposal 60 M10, step 5 below).
    for( int child : t.liveChildren ) {
        const twLiveTrackPlan &c0 = plan.tracks[(std::size_t)child];
        const float *csrc = plan.scratch( child, resultBuf_[(std::size_t)child] );
        if( !csrc ) continue;
        for( idx_t c = 0; c < nch; ++c ) {
            const idx_t sc = ( c < c0.channels ) ? c : (idx_t)( c0.channels - 1 );
            const float *s = csrc + (std::size_t)sc * stride;
            float       *d = sig + (std::size_t)c * stride;
            for( length_t i = 0; i < frames; ++i ) d[i] += s[i];
        }
    }

    // A folder's UNARMED children, out of their FROZEN ROOT PAGES, by position.
    //
    // ONLY WHILE PLAYING (design D2: stopped => no root page, nothing sequenced
    // sounds). Stopped, `pos` is the virtual counter from plan.stoppedAnchor and
    // the RT outputs `out = ring`, so summing these here is the ARRANGEMENT
    // PLAYING ON AFTER STOP - the folder's unarmed children, and under Closure
    // every unarmed top-level track. The plan keeps the list either way: it is
    // what SLiveMonitor::pumpDemands warms at the locator, so the start of play
    // finds the pages already there.
    //
    // PROPOSAL 60 M10: each is read at pos + frozenOffsets[k], so its material
    // leaves the plan D late, aligned with the live children (D3); a read
    // offset the adopted plan moved is crossfaded from the old one (D12).
    if( plan.transport.playing ) {
        const std::uint32_t N = plan.fadeFrames;
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            const offset_t x = k < t.frozenOffsets.size() ? (offset_t)t.frozenOffsets[k] : 0;
            const std::size_t slot = pageBase_[(std::size_t)index] + k;
            bool ok = true;
            if( slot < fadeDone_.size() && fadeDone_[slot] < N &&
                fadeScratch_.size() >= 2u * (std::size_t)nch * stride ) {
                float *nb = fadeScratch_.data();
                float *ob = nb + (std::size_t)nch * stride;
                std::fill( nb, nb + 2u * (std::size_t)nch * stride, 0.0f );
                ok = sumFrozenInput( index, k, t.frozenInputs[k], nb, stride, nch, frames, pos + x );
                (void)sumFrozenInput( index, k, t.frozenInputs[k], ob, stride, nch, frames,
                                      pos + (offset_t)fadeFromOffset_[slot], false );
                const std::uint32_t d0 = fadeDone_[slot];
                for( idx_t c = 0; c < nch; ++c ) {
                    const float *ns = nb + (std::size_t)c * stride;
                    const float *os = ob + (std::size_t)c * stride;
                    float       *d  = sig + (std::size_t)c * stride;
                    for( length_t i = 0; i < frames; ++i ) {
                        float v = ns[i];
                        if( d0 + (std::uint32_t)i < N ) {
                            // o + t(n - o): equal reads blend to exactly the read.
                            const float tt = (float)( d0 + (std::uint32_t)i ) / (float)N;
                            v = os[i] + tt * ( ns[i] - os[i] );
                        }
                        d[i] += v;
                    }
                }
                fadeDone_[slot] = (std::uint32_t)std::min<std::uint64_t>( N, (std::uint64_t)d0 + (std::uint64_t)frames );
            } else {
                ok = sumFrozenInput( index, k, t.frozenInputs[k], sig, stride, nch, frames, pos + x );
            }
            if( !ok ) frozenMisses_.fetch_add( 1, std::memory_order_relaxed );
        }
    }

    // 2. THE INSERTS, block-wise, in slot order. Every call is `positional`, so
    //    the processor's own continuity check is the reposition mechanism.
    //
    //    PROPOSAL 60 M10 / D13: A BYPASSED LATENT INSERT KEEPS ITS LATENCY here
    //    too. The processor's bypass is an UNDELAYED copy, so a latent insert's
    //    line is fed its input on every block and, while the slot is bypassed,
    //    its output is that input `latency` frames back: a bypass toggle moves
    //    no live path and re-aligns nothing (proposal 60 inv. 8).
    for( std::size_t si = 0; si < t.inserts.size(); ++si ) {
        const std::shared_ptr<audio::twPluginSlotProcessor> &s = t.inserts[si];
        if( !s ) continue;
        const float *const *in = nullptr;
        float *dst = plan.scratch( index, 1 - cur );
        if( !dst ) break;
        for( idx_t c = 0; c < nch; ++c ) {
            inPtrs_[(std::size_t)c]  = sig + (std::size_t)c * stride;
            outPtrs_[(std::size_t)c] = dst + (std::size_t)c * stride;
        }
        in = inPtrs_.data();
        // QBX-426 (proposal 60 D10): the slot's Lin, so its parameter lanes
        // are built at pos - Lin, on the material it is processing -- the
        // frozen insert's render(..., automationLag) (M4). 0 for a plan that
        // never ran computeLatency(), and for every slot with no latent
        // insert in front of it: the pre-QBX-426 call.
        const std::uint32_t lag = si < t.insertLin.size() ? t.insertLin[si] : 0u;
        s->render( in, outPtrs_.data(), frames, pos, /*positional=*/true, plan.sampleRate,
                   nullptr, nullptr, 0, nullptr, 0, lag );
        if( twLivePlan::DelayLine *bl = plan.findDelayLine( index, (int)si ) ) {
            if( s->bypassDelayFrames() > 0 ) {
                // The copy the bypass made IS the input: delay it in place.
                twLivePlan::runDelayLine( *bl, outPtrs_.data(), nch, frames );
            } else if( fadeScratch_.size() >= (std::size_t)nch * stride ) {
                // Keep the line's history: feed it the input, drop its output.
                float *tmp = fadeScratch_.data();
                for( idx_t c = 0; c < nch; ++c ) {
                    std::copy( sig + (std::size_t)c * stride,
                               sig + (std::size_t)c * stride + (std::size_t)frames,
                               tmp + (std::size_t)c * stride );
                    outPtrs_[(std::size_t)c] = tmp + (std::size_t)c * stride;
                }
                twLivePlan::runDelayLine( *bl, outPtrs_.data(), nch, frames );
            }
        }
        cur = 1 - cur;
        sig = dst;
    }

    // 3. THE FADER — the same twGainStage arithmetic a frozen page gets, over
    //    the Envelope the plan snapshotted. In place: applyGain allows it.
    //
    //    QBX-426 (proposal 60 D10, M5's rule): evaluated at the MATERIAL's
    //    position, pos - faderLin (the track's live path), as the frozen gain
    //    stage evaluates at P - Lin: a volume, mute or pan step lands on the
    //    frame of material it was written for, behind a latent chain too.
    const offset_t curvePos = pos - (offset_t)t.faderLin;
    for( idx_t c = 0; c < nch; ++c ) {
        float *ch = sig + (std::size_t)c * stride;
        // Channel and width are REQUIRED (proposal 49 T5): the plan's pan is
        // per channel, and this is the call that would otherwise have panned
        // both channels with channel 0's gain.
        twGainStage::applyGain( ch, ch, frames, curvePos, t.gain, c, nch );
    }

    // 4. THE CHANNEL MAP. Empty is the identity, which is every track today, so
    //    the common case copies nothing.
    if( !t.channelMap.empty() ) {
        float *dst = plan.scratch( index, 1 - cur );
        if( dst ) {
            for( idx_t c = 0; c < nch; ++c ) {
                idx_t sc = ( c < (idx_t)t.channelMap.size() ) ? t.channelMap[(std::size_t)c] : c;
                if( sc < 0 ) sc = 0;
                if( sc > nch - 1 ) sc = (idx_t)( nch - 1 );
                const float *s = sig + (std::size_t)sc * stride;
                std::copy( s, s + (std::size_t)frames, dst + (std::size_t)c * stride );
            }
            cur = 1 - cur;
        }
    }

    // 5. PROPOSAL 60 M10: THE ALIGNMENT LINE (D3, D14). A track whose live
    //    path is shorter than its parent's latest live child is delayed by the
    //    difference before the parent sums it, with constrain on or off.
    if( twLivePlan::DelayLine *al = plan.findDelayLine( index, -1 ) ) {
        float *res = plan.scratch( index, cur );
        if( res ) {
            for( idx_t c = 0; c < nch; ++c ) outPtrs_[(std::size_t)c] = res + (std::size_t)c * stride;
            twLivePlan::runDelayLine( *al, outPtrs_.data(), nch, frames );
        }
    }

    resultBuf_[(std::size_t)index] = cur;
}

void LiveGraphPump::carryLatencyState( const twLivePlan *prev, const twLivePlan &next )
{
    // Delay lines, by (track key, slot): the newest history the new line can
    // hold, and a crossfade when the tap moved.
    for( std::size_t i = 0; i < next.delayLineCount(); ++i ) {
        twLivePlan::DelayLine *to = next.delayLine( i );
        if( !to ) continue;
        const twLivePlan::DelayLine *from = nullptr;
        if( prev && to->key != 0 )
            for( std::size_t j = 0; j < prev->delayLineCount() && !from; ++j ) {
                const twLivePlan::DelayLine *l = prev->delayLine( j );
                if( l && l->key == to->key && l->slot == to->slot ) from = l;
            }
        twLivePlan::carryDelayLine( from, *to, next.fadeFrames );
    }
    // QBX-428: positional inputs (the metronome), by track key. A moved
    // offset starts a move from the old one; an unmoved offset keeps the move
    // already running toward it; anything else has none.
    {
        std::vector<PositionalMove> moves;
        if( prev )
            for( const twLiveTrackPlan &t : next.tracks ) {
                if( !t.positional || t.key == 0 ) continue;
                const twLiveTrackPlan *pt = nullptr;
                for( const twLiveTrackPlan &o : prev->tracks )
                    if( o.key == t.key ) { pt = &o; break; }
                if( !pt || !pt->positional ) continue;
                if( pt->inputOffset != t.inputOffset ) {
                    PositionalMove m;
                    m.key  = t.key;
                    m.from = pt->inputOffset;
                    m.to   = t.inputOffset;
                    moves.push_back( m );
                    continue;
                }
                for( const PositionalMove &m : posMoves_ )
                    if( m.key == t.key && m.to == t.inputOffset ) { moves.push_back( m ); break; }
            }
        posMoves_.swap( moves );
    }
    // Frozen read offsets, by (track key, component).
    if( !prev ) return;
    for( std::size_t ti = 0; ti < next.tracks.size(); ++ti ) {
        const twLiveTrackPlan &t = next.tracks[ti];
        if( t.key == 0 ) continue;
        const twLiveTrackPlan *pt = nullptr;
        for( const twLiveTrackPlan &o : prev->tracks )
            if( o.key == t.key ) { pt = &o; break; }
        if( !pt ) continue;
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            const std::size_t slot = pageBase_[ti] + k;
            for( std::size_t pk = 0; pk < pt->frozenInputs.size(); ++pk ) {
                if( pt->frozenInputs[pk] != t.frozenInputs[k] ) continue;
                const std::int64_t was = pk < pt->frozenOffsets.size() ? pt->frozenOffsets[pk] : 0;
                const std::int64_t now = k < t.frozenOffsets.size() ? t.frozenOffsets[k] : 0;
                if( was != now && slot < fadeDone_.size() ) {
                    fadeFromOffset_[slot] = was;
                    fadeDone_[slot]       = 0;
                }
                break;
            }
        }
    }
}

bool LiveGraphPump::sumFrozenInput( int trackIndex, std::size_t inputIndex,
                                    const std::shared_ptr<twComponent> &comp,
                                    float *dst, std::size_t stride, idx_t channels,
                                    length_t frames, offset_t pos, bool keep )
{
    if( !comp || !dst ) return false;

    const std::size_t slot    = pageBase_[(std::size_t)trackIndex] + inputIndex;
    bool              complete = true;
    length_t          done     = 0;

    // PROPOSAL 60 M10: a read position below 0 is silence (the backing read
    // D late, before the timeline's start), and complete: nothing is missing.
    if( pos < 0 ) {
        done = (length_t)std::min<offset_t>( (offset_t)frames, -pos );
        if( done >= frames ) return true;
    }
    std::shared_ptr<twOutputPage> scratchKept;

    while( done < frames ) {
        const offset_t p    = pos + done;
        const offset_t page = ( p < 0 ) ? 0
                                        : ( p / (offset_t)twOutputPage::FRAME_CAPACITY )
                                              * (offset_t)twOutputPage::FRAME_CAPACITY;
        const length_t take = std::min<length_t>(
            frames - done,
            (length_t)( twOutputPage::FRAME_CAPACITY - (std::size_t)( p - page ) ) );

        // TRY-LOCK ONLY. A blocking read here would put the pump behind a
        // readahead worker holding the cache; a miss is silence for this input
        // this block, which reads as a dropout and is counted.
        std::shared_ptr<twOutputPage> pg = comp->getPageIfExists( page );
        if( pg && pg->getValidAspects() == 0 ) pg.reset();   // allocated, not frozen
        std::shared_ptr<twOutputPage> &kept = keep ? heldPages_[slot] : scratchKept;
        if( !pg && kept && kept->startPosition == page ) {
            // Keep the previous page, exactly as twLevelProbe does: a page that
            // is momentarily locked has not stopped existing.
            pg = kept;
        }
        if( pg ) kept = pg;

        if( !pg ) {
            complete = false;
            done += take;
            continue;
        }

        const std::size_t off   = (std::size_t)( p - pg->startPosition );
        const std::size_t avail = ( pg->validFrames > off ) ? ( pg->validFrames - off ) : 0;
        const length_t    n     = std::min<length_t>( take, (length_t)avail );
        if( n < take ) complete = false;

        for( idx_t c = 0; c < channels; ++c ) {
            const float *s = pg->channelPtr( twPageClampChannel( *pg, c ) ) + off;
            float       *d = dst + (std::size_t)c * stride + (std::size_t)done;
            for( length_t i = 0; i < n; ++i ) d[i] += s[i];
        }
        done += take;
    }
    return complete;
}
