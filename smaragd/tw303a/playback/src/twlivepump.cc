#include "tw/playback/twlivepump.h"

#include "tw/core/twlog.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/graph/tw_freeze_context.h"
#include "tw/graph/twcomponent.h"
#include "tw/pages/tw_output_page.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <thread>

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
    drainRetired();   // QBX-493: the pump thread is gone; this is the owner's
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
    restartReplays_.store( 0, std::memory_order_relaxed );          // QBX-530
    restartUnplayedFrames_.store( 0, std::memory_order_relaxed );
    restartReplayedFrames_.store( 0, std::memory_order_relaxed );
    restartStarvedFrames_.store( 0, std::memory_order_relaxed );
    restartUnplayedAtSeek_.store( 0, std::memory_order_relaxed );   // QBX-545
    restartReplaysAtSeek_.store( 0, std::memory_order_relaxed );
    forcedLateCatchUpFrames_.store( 0, std::memory_order_relaxed );
    tornReads_.store( 0, std::memory_order_relaxed );
    loopPasses_.store( 0, std::memory_order_relaxed );
    earlyChases_.store( 0, std::memory_order_relaxed );
    chaseMisses_.store( 0, std::memory_order_relaxed );
    chaseMissFrames_.store( 0, std::memory_order_relaxed );
    excusedCatchUps_.store( 0, std::memory_order_relaxed );
    excusedCatchUpFrames_.store( 0, std::memory_order_relaxed );
    preRolls_.store( 0, std::memory_order_relaxed );
    preRollTracks_.store( 0, std::memory_order_relaxed );
    preRollFrames_.store( 0, std::memory_order_relaxed );
    joins_.store( 0, std::memory_order_relaxed );
    joinHandBacks_.store( 0, std::memory_order_relaxed );
    joinLate_.store( 0, std::memory_order_relaxed );
    joinCancels_.store( 0, std::memory_order_relaxed );
    joinWaits_.store( 0, std::memory_order_relaxed );
    joinFadeIns_.store( 0, std::memory_order_relaxed );
    joinSoundFrames_.store( 0, std::memory_order_relaxed );
    rechases_.store( 0, std::memory_order_relaxed );
    rechaseFadeOuts_.store( 0, std::memory_order_relaxed );
    rechaseFadeIns_.store( 0, std::memory_order_relaxed );
    rechaseGapFrames_.store( 0, std::memory_order_relaxed );
    selfKeptRepositions_.store( 0, std::memory_order_relaxed );
    tailDeferrals_.store( 0, std::memory_order_relaxed );
    tailJoins_.store( 0, std::memory_order_relaxed );
    joinRetargets_.store( 0, std::memory_order_relaxed );
    joinDrops_.store( 0, std::memory_order_relaxed );
    joinGrows_.store( 0, std::memory_order_relaxed );
    alignGrows_.store( 0, std::memory_order_relaxed );
    alignHoles_.store( 0, std::memory_order_relaxed );
    joinArrivalMoves_.store( 0, std::memory_order_relaxed );
    joinNewChildren_.store( 0, std::memory_order_relaxed );
    joinReopens_.store( 0, std::memory_order_relaxed );
    joinReopenSilent_.store( 0, std::memory_order_relaxed );
    joinRegrowsDone_.store( 0, std::memory_order_relaxed );
    joinHeldDone_.store( 0, std::memory_order_relaxed );
    joinMissingDone_.store( 0, std::memory_order_relaxed );
}

// ---------------------------------------------- QBX-538: the seek run

void LiveGraphPump::requestSeekTo( offset_t at, std::uint64_t ticket )
{
    seekReqSeq_.fetch_add( 1, std::memory_order_acq_rel );   // odd: writing
    seekReqAt_.store( (std::int64_t)at, std::memory_order_release );
    seekReqTicket_.store( ticket, std::memory_order_release );
    seekReqSeq_.fetch_add( 1, std::memory_order_acq_rel );   // even: stable
    repositionReq_.store( true, std::memory_order_release );
}

// THE CLOCK AS THE PUMP READS IT (QBX-538, plan 61 §3.7). While a seek run
// is pending - armed, the RT not yet jumped, or jumped with no publication
// of the new timeline yet - the engine's clock still describes the timeline
// being left, and every decision that reads it (the pace, lateness, a move
// back, a tail restart's reach, a chase's account) would read the seek as
// lateness or a jump. So it answers the seek's target instead, the position
// the RT will want first; the sequence stays the engine's.
twEnginePosition LiveGraphPump::readClock_() const
{
    twEnginePosition p = clock_.read();
    if( p.torn || !p.valid() ) return p;
    if( seekPending_ || ( seekAdoptSeq_ != 0 && p.seq < seekAdoptSeq_ ) ) {
        p.nextFrame      = (std::int64_t)seekPendingAt_;
        p.deliveredFrame = (std::int64_t)seekPendingAt_;
    }
    return p;
}

// --------------------------------------------------------------- the thread

void LiveGraphPump::start()
{
    if( running_.load( std::memory_order_acquire ) ) return;
    stopFlag_.store( false, std::memory_order_relaxed );
    stallSynced_ = false;   // QBX-320: no debt carried in from another run
    resyncDebt_  = 0;
    catchUpDebt_ = 0;       // QBX-323: likewise for skipped positions
    replayOwed_  = false;   // QBX-530: likewise for a restart's replay
    lateUntil_   = -1;
    lateReleased_ = false;
    waiter_.open();
    // QBX-454: the tail worker lives and dies with the pump.
    tailWorker_.start();
    joinWorker_.start();   // QBX-460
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
    // QBX-454: after the pump, so nothing posts to it any more; a tail still
    // rendering is cancelled (the lane is closing).
    tailWorker_.stop();
    // QBX-460: likewise a join (cancelled; the next block gives its tracks
    // back to the pump, joinBlockAt()).
    joinWorker_.stop();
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
// QBX-460: a track is known across plans by its first insert (the same
// processor). QBX-488: so is a job's track on the tail plan.
const audio::twPluginSlotProcessor *firstInsertOf( const twLiveTrackPlan &t )
{
    for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts )
        if( sp ) return sp.get();
    return nullptr;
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
    if( !keepsTimeline ) rs_.posMoves.clear();
    repositions_.fetch_add( 1, std::memory_order_relaxed );
    // QBX-436: a new plan on the timeline already playing KEEPS what is
    // queued - the same frames of the same timeline, which the RT is playing
    // - and goes on from the end of it (`want` == nextPos_). A new run here
    // made the consumer drop them all, and the RT had nothing until this
    // plan's first block came back from its chase and pre-roll.
    if( keepRun ) {
        keptRepositions_.fetch_add( 1, std::memory_order_relaxed );
        seekRepositionNow_ = false;
    } else {
        // QBX-530: A RESTART GIVES THE INPUT BACK. The run the RT is
        // dropping carried monitored input the stream sources delivered and
        // nobody will hear; they serve it again at the next block (below,
        // before the render), so the input keeps its depth - the monitoring
        // latency and the standing margin (QBX-529) - across the restart.
        std::uint64_t first = 0;
        // QBX-538 (plan 61 §3.7): while a seek run is pending (armed, the
        // RT not jumped yet), a run that drops the queue is ANOTHER SEEK RUN
        // for the same ticket: the old run plays on until the jump. Its
        // unplayed frames are counted at the adoption, not served again.
        if( seekPending_ && !seekRunFresh_ ) {
            ring_.beginSeekRun( ++runId_, seekPendingTicket_ );
            seekRuns_.fetch_add( 1, std::memory_order_relaxed );
        }
        seekRunFresh_ = false;
        // QBX-545 (plan 61 §3.7, the author's decision): A SEEK GIVES NOTHING
        // BACK. A seek's reposition at the real clock - the seek run given up
        // after kSeekAdoptMaxMs, or the RT jumped before the seek run was
        // armed - drops input that was pulled for the position being left
        // (the seek run's own entries at its target, or the old timeline's);
        // like a seek run's adoption it is counted (seekRunUnplayed), never
        // served again, and a replay still owed from an earlier restart is
        // dropped with it. Only a restart that is not a seek replays.
        const bool seekNow = seekRepositionNow_;
        if( seekNow ) replayOwed_ = false;
        const std::uint64_t unplayed = seekPending_ ? 0 : ring_.setRunCounting( ++runId_, first );
        if( unplayed > 0 && seekNow ) {
            seekRunUnplayed_.fetch_add( unplayed, std::memory_order_relaxed );
        } else if( unplayed > 0 ) {
            if( !replayOwed_ ) {
                replayFromTag_    = first + 1;   // tags are write index + 1
                replayStarveBase_ = ring_.starvedFrames();
            }
            replayOwed_ = true;
            restartUnplayedFrames_.fetch_add( unplayed, std::memory_order_relaxed );
        }
        seekRepositionNow_ = false;
    }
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
    //
    // QBX-454: a track the plan's TAIL WORKER renders is not the pump's: its
    // processors are neither kept, chased nor forgotten here (the worker owns
    // their run; a seek cancels the tail - decideTail()).
    //
    // QBX-442 (playback inv. 24; the author's `live-latent-effect-is-pre-
    // rolled-at-arm`): A TRACK WHOSE CHAIN STARTS OVER HERE IS PRE-ROLLED, so
    // no latent processor of it - and not its alignment line - starts on
    // silence or on stale state at `want`. Which tracks, and how far:
    // decidePreRoll(). Their processors are forgotten (not chased early: the
    // pre-roll's first block repositions them, at its own position) and the
    // chain is rendered over [want - K, want) right here, output discarded.
    // A seek, a wrap or a transport edge first tells every bypass line that
    // what it holds is another timeline's (DelayLine::timeline), so the live
    // refill (plugins inv. 72) never reads it back as this one's input.
    //
    // QBX-460 (playback inv. 29; the author's `live-heavy-chase-off-critical-
    // path`): ON A KEPT RUN WHILE PLAYING, THE ARRIVING TRACKS GO TO THE JOIN
    // WORKER (decideJoin()): their reset, chase and pre-roll are rendered
    // there, off this call, and none of the loops below touches them - so
    // only they wait, and the rest of the lane is rendered on every block. A
    // reposition that leaves the timeline cancels a join in flight first
    // (cancelJoin()): its tracks are the pump's again before every processor
    // is forgotten below, or - while the worker is inside a block - as soon
    // as it lets go.
    //
    // QBX-482 (playback inv. 33; the author's `live-rechase-of-staying-track-
    // on-join-worker`): AND THE RE-CHASE OF A STAYING GENERATOR WHOSE MAPPING
    // CHANGED goes with them (decideJoin() again): QBX-443's early chase
    // below, on this thread, silenced the whole live lane for as long as a
    // heavy instrument's 4 s pre-roll took. The worker chases it at its new
    // lag and renders it ahead; the pump fades the old run out at `want`,
    // renders the track's other material on every block, and adds the
    // worker's buffer where the generator would have played. The loop below
    // leaves such a processor alone (its insert override in the owner table,
    // inv. 43: mayRender() is false for it). QBX-501 (plan 61 M3): with a
    // job in flight the arrival or re-chase is a NEW MEMBER of it, handed in
    // through the job's slot; what decideJoin() refuses (a full job, a
    // combine source partly a tail's) is chased here as before.
    if( !keepRun ) cancelJoin( plan, "the timeline moves" );
    else if( plan.transport.playing ) (void)decideJoin( plan, want );
    if( !keepRun )
        for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
            twLivePlan::DelayLine *l = plan.delayLine( i );
            if( l && mayRender( l->track, nullptr ) )
                l->leaveTimeline();
        }
    const offset_t preK = decidePreRoll( plan, keepRun, want );
    bool chased = false;
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( !mayRender( (int)ti, nullptr ) ) continue;
        const twLiveTrackPlan &t = plan.tracks[ti];
        const bool preRolled = preK > 0 && ti < preMask_.size() && preMask_[ti];
        for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
            const std::shared_ptr<audio::twPluginSlotProcessor> &sp = t.inserts[k];
            if( !sp ) continue;
            if( !mayRender( (int)ti, sp.get() ) )
                continue;   // QBX-482: the join worker's (its override)
            if( preRolled ) {
                chased = true;
                sp->forgetContinuity();
                continue;
            }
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
    }
    if( preK > 0 ) runPreRoll( plan, want - preK, want );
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
    twEnginePosition p = readClock_();
    if( p.torn ) p = readClock_();
    if( !p.valid() ) return;
    ownWorkEnd_   = p.nextFrame < 0 ? 0 : (offset_t)p.nextFrame;
    ownWorkValid_ = true;
}


// QBX-442 (playback inv. 24): WHICH TRACKS THE CHAIN PRE-ROLL RENDERS, AND
// HOW FAR BACK. A track whose chain starts over at `want` with nothing to
// carry on from: after a reposition that leaves the timeline (no keepRun)
// every track the pump renders; on a kept run (an arm or a disarm of ANOTHER
// member while playing) a track the pump did not render under the last plan
// at all - none of its processors is in renderedMap_ (an arrival; a track
// that merely moved its mapping keeps its line's history, and its effects are
// refilled from it, plugins inv. 72). Each needs its own latency plus its
// alignment line's delay (the author's formula), plus its parent's need when
// the parent starts over too (what it feeds must be there when the parent's
// window opens). A track with no such need is not rendered; a parent whose
// live child does not start over (a member that stays, or the tail worker's)
// is not either - rendering it early would sum that child's stale scratch.
// K is the largest need, capped at kMaxPreRollSeconds and at `want` (nothing
// before frame 0). Fills preMask_; returns K (0 = no pre-roll). No allocation.
offset_t LiveGraphPump::decidePreRoll( const twLivePlan &plan, bool keepRun, offset_t want )
{
    const std::size_t n = plan.tracks.size();
    if( preMask_.size() != n || preW_.size() != n ) return 0;
    std::fill( preMask_.begin(), preMask_.end(), 0 );
    for( std::size_t ti = 0; ti < n; ++ti ) {
        if( !mayRender( (int)ti, nullptr ) ) continue;   // QBX-460: not the pump's
        const twLiveTrackPlan &t = plan.tracks[ti];
        bool fresh = !keepRun;
        if( keepRun ) {
            bool any = false, before = false;
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts ) {
                if( !sp ) continue;
                any = true;
                if( renderedBefore( sp.get() ) ) before = true;
            }
            fresh = any && !before;
        }
        preMask_[ti] = fresh ? 1 : 0;
    }
    // Needs, parents first (they come later in the topological vector).
    for( std::size_t r = n; r-- > 0; ) {
        preW_[r] = 0;
        if( !preMask_[r] ) continue;
        const twLiveTrackPlan &t = plan.tracks[r];
        std::int64_t v = (std::int64_t)t.ownLatency + (std::int64_t)t.alignDelay;
        if( t.parent > (int)r && t.parent < (int)n && preMask_[(std::size_t)t.parent] )
            v += preW_[(std::size_t)t.parent];
        preW_[r] = v;
    }
    std::int64_t K = 0;
    for( std::size_t i = 0; i < n; ++i ) {
        if( !preMask_[i] ) continue;
        if( preW_[i] <= 0 ) { preMask_[i] = 0; continue; }
        const twLiveTrackPlan &t = plan.tracks[i];
        for( int c : t.liveChildren )
            if( c < 0 || c >= (int)n || !mayRender( c, nullptr ) || !preMask_[(std::size_t)c] ) {
                preMask_[i] = 0;
                break;
            }
        if( preMask_[i] ) K = std::max( K, preW_[i] );
    }
    if( K <= 0 ) return 0;
    if( plan.sampleRate > 0 )
        K = std::min<std::int64_t>( K, (std::int64_t)plan.sampleRate *
                                           audio::twPluginSlotProcessor::kMaxPreRollSeconds );
    K = std::min<std::int64_t>( K, (std::int64_t)want );
    return K > 0 ? (offset_t)K : 0;
}

// QBX-442: render the pre-roll set's chains over [from, to), block by block,
// children first, the output discarded (twlive::renderLiveTrack's preRoll
// mode). Their processors' first render there is their reposition - a
// generator resets, chases and pre-rolls at `from` - and every later one
// continues it, so at `to` each insert, each bypass line and each alignment
// line holds exactly what an uninterrupted run would. Pump thread.
void LiveGraphPump::runPreRoll( const twLivePlan &plan, offset_t from, offset_t to )
{
    const length_t block = plan.blockFrames;
    if( block <= 0 || from >= to ) return;
    std::uint64_t tracks = 0;
    for( char m : preMask_ ) if( m ) ++tracks;
    TW_LOGD( "playback", "[live] chain pre-roll of %llu track(s) over [%lld, %lld)",
             (unsigned long long)tracks, (long long)from, (long long)to );
    // QBX-476 (plugins inv. 73 (c), playback inv. 25): A RESTART INSIDE THE
    // PRE-ROLL RUNS IT AGAIN. The pre-roll is many renders, and the latency
    // poll may honour a restart between two of them (the slot's lock is
    // free there): it empties a latent effect the earlier blocks had
    // filled, and the later blocks give it only the rest - in the pre-roll
    // no input history is handed (renderLiveTrack), so nothing refills it -
    // and the track then played that many frames of silence at `want`
    // (live_flip_staying_latent: Flip 2953 frames at 98423, its arm). So the
    // restart count is read across it; when it moved, the set forgets
    // continuity, its bypass lines forget the timeline they were just fed
    // (the second pass feeds it again), and the whole pre-roll runs again -
    // twice at most, then it stands, counted. The count is process-wide:
    // a restart of any slot reruns it, which costs a discarded render.
    for( int pass = 0; ; ++pass ) {
        const std::uint64_t restarts0 = audio::twPluginSlotProcessor::restartsHonoured();
        for( offset_t p = from; p < to; ) {
            const length_t n = (length_t)std::min<offset_t>( (offset_t)block, to - p );
            for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti )
                if( preMask_[ti] )
                    twlive::renderLiveTrack( rs_, plan, (int)ti, n, p, nullptr, 0, &preMask_ );
            p += (offset_t)n;
        }
        if( audio::twPluginSlotProcessor::restartsHonoured() == restarts0 || pass >= 2 )
            break;
        preRollReruns_.fetch_add( 1, std::memory_order_relaxed );
        TW_LOGD( "playback", "[live] a restart landed inside the chain pre-roll over "
                 "[%lld, %lld); running it again", (long long)from, (long long)to );
        for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
            if( ti >= preMask_.size() || !preMask_[ti] ) continue;
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
                if( sp ) sp->forgetContinuity();
        }
        for( std::size_t i = 0; i < plan.delayLineCount(); ++i ) {
            twLivePlan::DelayLine *l = plan.delayLine( i );
            if( l && l->slot >= 0 && l->track >= 0 && (std::size_t)l->track < preMask_.size() &&
                preMask_[(std::size_t)l->track] )
                l->leaveTimeline();
        }
    }
    preRolls_.fetch_add( 1, std::memory_order_relaxed );
    preRollTracks_.fetch_add( tracks, std::memory_order_relaxed );
    preRollFrames_.fetch_add( (std::uint64_t)( to - from ), std::memory_order_relaxed );
}

bool LiveGraphPump::renderedBefore( const audio::twPluginSlotProcessor *p ) const
{
    if( !haveRenderedMap_ ) return false;
    for( const RenderedMapping &m : renderedMap_ )
        if( m.key == p && !m.proc.expired() ) return true;
    return false;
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
    twEnginePosition p = readClock_();
    if( p.torn ) p = readClock_();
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

// QBX-499 (plan 61 M1): THE WAKE, THEN THE SHADOW CHECK. Every wake - a
// block rendered or not - ends with the owner table compared against the
// jobs' membership (shadowCheck_()), so a transfer mirrored late or never is
// seen at the wake that made the edge. Since M2 (QBX-500) the table is what
// the wake decided by, so the check is what keeps it honest.
bool LiveGraphPump::renderOneBlock()
{
    const bool r = renderOneBlock_();
    shadowCheck_();
    return r;
}

bool LiveGraphPump::renderOneBlock_()
{
    // The harness calls this on ITS thread, so the marker belongs here and not
    // only in loop(): the ownership guard identifies "the pump" by exactly this
    // per-thread flag, and a synchronous harness must be the pump for the
    // duration of the call or every render would be refused.
    twRtThreadGuard::markLiveThread();
    ++wakeSeq_;   // QBX-481: decideTail() decides once per wake

    // --- adopt a new plan --------------------------------------------------
    const std::uint64_t gen = planGen_.load( std::memory_order_acquire );
    // QBX-546: a plan that would put a cancelled join member's processor on
    // a track the pump renders waits (adoptionWaits_() read it already).
    adoptWaiting_ = gen != heldGen_ && adoptionWaits_( gen );
    if( gen != heldGen_ && !adoptWaiting_ ) {
        std::shared_ptr<const twLivePlan> next = std::move( adoptWaitPlan_ );
        adoptWaitGen_ = 0;
        // The OLD plan dies HERE, at the top of a block, with nothing of it in
        // flight — which is what "released after the pump's next block" means.
        // Proposal 60 M10: but not before its delay lines have handed their
        // history to the new plan's (carryLatencyState, below).
        std::shared_ptr<const twLivePlan> prev = std::move( held_ );
        held_    = std::move( next );
        heldGen_ = gen;

        // Per-plan state. Allocated ON ADOPTION, never inside a block.
        rs_.frozenMisses = &frozenMisses_;
        rs_.shortfalls   = &shortfalls_;
        rs_.pump         = true;
        rs_.adopt( held_.get() );
        // QBX-460: a join in flight, mapped onto this plan (or cancelled);
        // before anything below reads which tracks are the pump's.
        adoptJoin();
        // QBX-454: THE TAIL this plan carries. A plan that drops a tail the
        // worker is still rendering cancels it and lets the worker go first
        // (the monitor never publishes one before the worker is done; this
        // is the backstop), so no processor is ever rendered by both.
        const twLiveTail *tailBefore = tailLive_.get();
        {
            std::shared_ptr<twLiveTail> next = held_ ? held_->tail : nullptr;
            if( tailLive_ && tailLive_ != next ) {
                if( !tailLive_->finished() ) {
                    tailLive_->cancel();
                    tailCancels_.fetch_add( 1, std::memory_order_relaxed );
                }
                // QBX-542 (plan 61 O8): the wait for the worker's block in
                // flight is COUNTED - every adoption that waited, and those
                // whose budget ran out with the worker still in its block.
                if( tailLive_->pumpAwaitBlockEnd( tailAdoptWaits_ ) == twLiveTail::AdoptWait::Expired ) {
                    tailAdoptWaitExpiries_.fetch_add( 1, std::memory_order_relaxed );
                    TW_LOGW( "playback", "[live] ADOPTION WAIT EXPIRED: a plan dropped a tail "
                             "whose worker was still inside its block; adopted anyway" );
                }
            }
            if( tailLive_ != next ) {
                tailWorkJob_.reset();   // QBX-506: the old tail's job (the worker may still hold it)
                tailExhausted_     = false;
                retirePlan( std::move( tailPlan_ ) );   // QBX-493
                tailRestartWanted_ = false;
                tailComeIn_        = false;
                tailTakeBackWanted_ = false;
                tailWrapHeld_      = false;
                tailWrapAsked_     = false;
            }
            tailLive_ = std::move( next );
            const std::size_t tch = tailLive_ ? (std::size_t)tailLive_->channels() : 0u;
            tailScratch_.assign( tch * (std::size_t)std::max<length_t>( held_ ? held_->blockFrames : 0, 0 ),
                                 0.0f );
            tailPtrs_.assign( tch, nullptr );
        }
        // QBX-499 (plan 61 M1): the owner table, remapped onto this plan by
        // identity, and the edges the adoption makes - before anything below
        // takes a processor's lock (the transport, the moved-mapping scan).
        ownersAdopt_( tailLive_.get() != tailBefore );
        // The masked tracks' lines and frozen inputs are the worker's once it
        // runs: a plan republished with the same tail carries only the rest.
        // At the hand-off plan itself (the tail still Pending) everything is
        // carried - the worker continues the departing tracks' lines from
        // where the previous plan left them.
        const bool skipMasked = tailLive_ && tailLive_->state() != twLiveTail::State::Pending;
        if( held_ && prev.get() != held_.get() ) carryLatencyState( prev.get(), *held_, skipMasked );
        // QBX-493: the old plan is RETIRED, not dropped: its last reference
        // may be this one, and its rings and scratch are freed on the main
        // thread (drainRetired()), never on the pump.
        retirePlan( std::move( prev ) );
        // QBX-449: the mapping each processor will be rendered with under
        // this plan, swapped into renderedMap_ by the first block rendered
        // with it (below). Allocated here, on adoption. QBX-454: not the
        // masked tracks' - the pump does not render them. QBX-500: a
        // MEMBERSHIP read (isTailMember()), not an ownership one: the map is
        // of the mappings the pump renders under this plan, a job's tracks
        // included (they come back to it at the hand-back), and a departing
        // member never does.
        adoptedMap_.clear();
        // QBX-442: the chain pre-roll's per-track scratch (applyReposition()).
        preMask_.assign( held_ ? held_->tracks.size() : 0u, 0 );
        preW_.assign( held_ ? held_->tracks.size() : 0u, 0 );
        if( held_ )
            for( std::size_t ti = 0; ti < held_->tracks.size(); ++ti ) {
                if( held_->isTailMember( (int)ti ) ) continue;
                const twLiveTrackPlan &t = held_->tracks[ti];
                for( std::size_t k = 0; k < t.inserts.size(); ++k )
                    if( t.inserts[k] )
                        adoptedMap_.push_back( { t.inserts[k].get(), t.inserts[k],
                                                 insertLag( t, k ),
                                                 insertFeed( *held_, t ) } );
            }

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
        // QBX-454: not on a masked track's processors - they are the worker's
        // (still under the transport they had: a hand-back plan is published
        // on the transport it hands back on), or already released.
        if( held_ )
            for( std::size_t ti = 0; ti < held_->tracks.size(); ++ti ) {
                // QBX-460: nor on a join's (the worker may hold their lock
                // for a whole chase): applied at the hand-back instead.
                if( !mayRender( (int)ti, nullptr ) ) continue;
                const twLiveTrackPlan &t = held_->tracks[ti];
                audio::twLiveTransport tx = held_->transport;
                if( !t.sequenced ) {   // QBX-286: an arrangement's track
                    tx.feedEnabled      = false;
                    tx.holdAutomationAt = 0;
                }
                // QBX-482: nor on a staying generator the join worker
                // holds for a re-chase (applied at the hand-back).
                for( const std::shared_ptr<audio::twPluginSlotProcessor> &s : t.inserts )
                    if( s && mayRender( (int)ti, s.get() ) )
                        s->setLiveTransport( tx );
            }
        // POSITION STATE SURVIVES A SWAP. A plan is rebuilt for a fader move or
        // a device change as readily as for an arm, and forcing a reposition on
        // every rebuild would click for no reason. The FIRST adoption still
        // repositions, because havePos_ is false.
        //
        // QBX-482 (playback inv. 33): BUT A PLAN THAT MOVES A STAYING
        // GENERATOR'S MAPPING IS A KEPT REPOSITION, however it was published.
        // The monitor publishes some such plans without asking for one - a
        // folder child's disarm publishes the plan without it (its lag
        // already moved: D changed) and only then, from finishDisarm(), the
        // kept one. A pump that adopted the first and rendered a block before
        // the second arrived left the generator to its own block: reset,
        // chase and pre-roll on this thread, the whole lane dark for it and
        // no miss counted (CI, `live_heavy_rechase`: 34816 frames at the
        // disarm). The chase belongs at adoption (QBX-443) and on the join
        // worker (inv. 33), so the adoption asks for it itself. Only while
        // playing on a known position, only for a live-owned generator the
        // pump rendered under the last plan, whose move its own block would
        // take for a reposition (not a lag shrinking by at most a catch-up),
        // and never over a stronger request (a seek, a transport edge: they
        // forget everything anyway).
        if( held_ && held_->transport.playing && havePos_ && haveRenderedMap_ &&
            !planRepositionReq_.load( std::memory_order_acquire ) &&
            !repositionReq_.load( std::memory_order_acquire ) ) {
            bool moved = false;
            for( std::size_t ti = 0; ti < held_->tracks.size() && !moved; ++ti ) {
                const twLiveTrackPlan &t = held_->tracks[ti];
                for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
                    const std::shared_ptr<audio::twPluginSlotProcessor> &sp = t.inserts[k];
                    // QBX-486 (inv. 35): NEVER THE LOCK OF A PROCESSOR THE JOIN
                    // WORKER HOLDS. isGenerator() takes the slot's lock, which
                    // the worker holds for a whole render - an arrival's or a
                    // re-chased generator's first render is its reset, chase
                    // and pre-roll - so asking it of one would park this
                    // thread behind the worker and the whole lane with it,
                    // at any republish while a job runs (a disarm, a fader
                    // move). The lock-free tests first: a processor the job
                    // holds is not this pump's to ask about, and one it never
                    // rendered (an arrival) has no move to chase.
                    // QBX-500 (inv. 43): the owner table's answer alone.
                    // QBX-501 (plan 61 M3): a member cancelled AT this
                    // adoption (adoptJoin()'s refusal) keeps every track
                    // that holds one of its processors masked - the job's in
                    // the table - until its worker lets go (maskCancelled_()),
                    // so the table answers for it too.
                    if( !sp ) continue;
                    if( !mayRender( (int)ti, sp.get() ) ) continue;
                    if( !sp->liveOwned() ) continue;
                    if( !renderedBefore( sp.get() ) ) continue;
                    if( !sp->isGenerator() || keptMapping( *held_, t, k ) ) continue;
                    // A lag SHRINKING by at most a catch-up moves the material
                    // forward, which the slot's own rule renders through with
                    // no reset (plugins inv. 45a, QBX-430's disarm): not a
                    // chase, so not asked for here. The feed unchanged only.
                    bool small = false;
                    for( const RenderedMapping &rm : renderedMap_ )
                        if( rm.key == sp.get() ) {
                            const std::uint32_t nl = insertLag( t, k );
                            small = rm.feed == insertFeed( *held_, t ) && nl < rm.lag &&
                                    rm.lag - nl <= (std::uint32_t)
                                        audio::twPluginSlotProcessor::kLiveCatchUpMaxFrames;
                            break;
                        }
                    if( small ) continue;
                    moved = true;
                    break;
                }
            }
            if( moved ) {
                planRepositionReq_.store( true, std::memory_order_release );
                selfKeptRepositions_.fetch_add( 1, std::memory_order_relaxed );
            }
        }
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
    // QBX-546: a kept reposition belongs to the plan it was published with
    // (setPlan()): while that plan's adoption waits it waits too, so it is
    // never applied to the plan held instead (where it would, e.g., decide a
    // join over the cancelled member's tracks the waiting plan moved).
    const bool forced = strongForced ||
                        ( !adoptWaiting_ && planRepositionReq_.load( std::memory_order_acquire ) );
    bool     keepRun = false;
    // QBX-460: the reposition was applied already (the join's decision).
    bool     applied = false;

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

    // QBX-538 (plan 61 §3.7): THE SEEK RUN. A new ticket is a seek at its
    // target, whatever the clock reads: armed as a seek run (the RT has not
    // jumped yet), or - the RT jumped before this wake saw the request, or
    // the seek run was never adopted - a reposition at the real clock.
    bool seekAt = false;   // this wake read a seek to reposition for (armed or at the clock)
    {
        std::uint64_t tk = 0;
        offset_t      at = 0;
        for( int k = 0; k < 4; ++k ) {
            const std::uint64_t s0 = seekReqSeq_.load( std::memory_order_acquire );
            at = (offset_t)seekReqAt_.load( std::memory_order_acquire );
            tk = seekReqTicket_.load( std::memory_order_acquire );
            if( ( s0 & 1u ) == 0 && seekReqSeq_.load( std::memory_order_acquire ) == s0 ) break;
            tk = seekSeenTicket_;   // mid-write: the next wake reads it
        }
        const std::int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch() ).count();
        // TEST SEAM (QBX-545, deferNextSeekForTest()): descheduled from the
        // first wake that sees a new ticket - nothing decided, nothing
        // rendered, the request flags only read - until the time is up.
        if( playing && tk != 0 && tk != seekSeenTicket_ ) {
            const int deferMs = seekDeferReqMs_.load( std::memory_order_acquire );
            if( deferMs > 0 ) {
                if( seekDeferSinceNs_ == 0 ) seekDeferSinceNs_ = nowNs;
                if( nowNs - seekDeferSinceNs_ < (std::int64_t)deferMs * 1000000 ) return false;
                seekDeferReqMs_.store( 0, std::memory_order_release );
                seekDeferSinceNs_ = 0;
                seeksDeferred_.fetch_add( 1, std::memory_order_relaxed );
            }
        }
        if( !playing ) {
            seekSeenTicket_      = tk;
            seekPending_         = false;
            seekAdoptSeq_        = 0;
            seekRepositionOwed_  = false;
            seekRepositionNow_   = false;
            seekRunFresh_        = false;
        } else if( tk != 0 && tk != seekSeenTicket_ ) {
            seekSeenTicket_ = tk;
            // QBX-545: the window restart*SinceSeek() count over opens here.
            restartUnplayedAtSeek_.store( restartUnplayedFrames_.load( std::memory_order_relaxed ),
                                          std::memory_order_relaxed );
            restartReplaysAtSeek_.store( restartReplays_.load( std::memory_order_relaxed ),
                                         std::memory_order_relaxed );
            seekAt          = true;
            seekAdoptSeq_   = 0;
            if( ring_.lastAdoptedTicket() >= tk ) {
                seekPending_ = false;
                seekRunsLate_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] seek %llu to %lld: the RT jumped first; a "
                         "reposition at the clock", (unsigned long long)tk, (long long)at );
            } else {
                seekPending_       = true;
                seekPendingAt_     = at < 0 ? 0 : at;
                seekPendingTicket_ = tk;
                seekArmedNs_       = nowNs;
                // ARMED AT ONCE, before this wake renders anything (a tail
                // restart or a chase at the target takes a callback or more):
                // the RT adopts it at its jump and starves until the entries
                // land (plan 61 §3.7, not ready in time, case 2), rather
                // than finding nothing armed and costing a second reposition.
                ring_.beginSeekRun( ++runId_, tk );
                seekRuns_.fetch_add( 1, std::memory_order_relaxed );
                seekRunFresh_ = true;
            }
        } else if( seekPending_ ) {
            std::uint64_t cs = 0;
            if( ring_.seekAdopted( cs ) ) {
                seekRunUnplayed_.fetch_add( ring_.settleSeekRun(), std::memory_order_relaxed );
                seekRunsAdopted_.fetch_add( 1, std::memory_order_relaxed );
                seekPending_  = false;
                seekAdoptSeq_ = cs != 0 ? cs : 1;
                TW_LOGD( "playback", "[live] seek %llu: its seek run adopted at clock seq %llu",
                         (unsigned long long)seekPendingTicket_, (unsigned long long)cs );
            } else if( ring_.lastAdoptedTicket() >= seekPendingTicket_ ) {
                // The RT made this jump (or a later one) before the seek run
                // was armed: too late, the real clock from here, at once.
                seekRunsLate_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] seek %llu: the RT jumped before its seek run was "
                         "armed; a reposition at the clock", (unsigned long long)seekPendingTicket_ );
                seekPending_  = false;
                seekAdoptSeq_ = 0;
                seekAt        = true;
            } else if( !ring_.seekArmed() ||
                       nowNs - seekArmedNs_ > (std::int64_t)kSeekAdoptMaxMs * 1000000 ) {
                // Never adopted (or its run disarmed by a later restart that
                // was not a seek's): the real clock from here, at once.
                seekRunsAbandoned_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] seek %llu: its seek run %s; a reposition at the "
                         "clock", (unsigned long long)seekPendingTicket_,
                         ring_.seekArmed() ? "not adopted in time" : "disarmed" );
                seekPending_  = false;
                seekAdoptSeq_ = 0;
                seekAt        = true;
            }
        }
        if( seekAdoptSeq_ != 0 ) {
            const twEnginePosition r = clock_.read();
            if( r.valid() && !r.torn && r.seq >= seekAdoptSeq_ ) seekAdoptSeq_ = 0;
        }
        if( seekAt ) seekRepositionOwed_ = true;
    }

    if( playing ) {
        twEnginePosition p = readClock_();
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

            seekRepositionNow_ = false;   // QBX-545: set only by this wake's seek
            if( !havePos_ ) {
                want = nf;
            } else if( seekRepositionOwed_ ) {
                // QBX-538: A SEEK, by its ticket (plan 61 §3.7): at the
                // target while the seek run is armed (the clock reads it), or
                // at the real clock when the RT jumped first - by however
                // little. Neither keeps the queue nor the timeline.
                tailSeekExpected_   = false;
                seekRepositionOwed_ = false;
                seekRepositionNow_  = true;   // QBX-545: applyReposition() replays nothing
                reposition = true;
                want       = nf;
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
                // QBX-485: a jump past the catch-up bound right after a SEEK'S
                // OWN REQUEST (strong, the clock not moved yet) is that seek,
                // not lateness: with a hand-back tail in flight it is never
                // excused into a catch-up, which would carry the tail on the
                // timeline left instead of restarting it at the seek.
                const bool seekNotLate = tailSeekExpected_ && tailLive_ && lateBy > K &&
                                         wakeSeq_ - tailSeekExpectedWake_ < 2000;
                const offset_t cap    = plan->sampleRate > 0
                    ? (offset_t)plan->sampleRate *
                          (offset_t)audio::twPluginSlotProcessor::kMaxPreRollSeconds
                    : K;
                if( !reposition && !seekNotLate && lateBy > K && lateBy <= cap && ownWorkValid_ &&
                    nf - std::max( nextPos_, ownWorkEnd_ ) <= K )
                    excusedCatchUp = true;
                if( !reposition && ( lateBy <= K || excusedCatchUp ) ) {
                    catchUp = true;
                    if( fromSeam )
                        forcedLateCatchUpFrames_.fetch_add( (std::uint64_t)( nf - nextPos_ ),
                                                            std::memory_order_relaxed );
                } else {
                    if( !reposition && !seekNotLate ) fellBehind = true;
                    reposition = true;
                }
                if( seekNotLate ) tailSeekExpected_ = false;
                want = nf;
            } else if( nextPos_ > nf + lead + (offset_t)block ) {
                // THE CLOCK MOVED BACK: a seek back or a loop wrap. What we
                // have rendered describes a future that no longer exists.
                tailSeekExpected_ = false;
                reposition = true;
                want       = nf;
            } else if( forced ) {
                keepsTimeline = ( playing == wasPlaying_ );
                // QBX-485: a seek's own request, the RT not moved yet. With a
                // hand-back tail in flight it KEEPS the queued run: starting
                // over at a clock that has not moved re-renders what is
                // queued, and the blocks the pump rendered of the departing
                // members before their hand-off can only be re-rendered by a
                // chase, with no lead left to do it in (measured: 1024 frames
                // at the hand-off block in live_handback_seek_restart (C), 2
                // of 8 runs). The jump that follows is the reposition (never
                // excused into a catch-up: tailSeekExpected_).
                const bool tailInFlight = tailLive_ && !tailExhausted_ &&
                                          tailLive_->state() != twLiveTail::State::Cancelled;
                if( strongForced && keepsTimeline && tailLive_ ) {
                    tailSeekExpected_     = true;
                    tailSeekExpectedWake_ = wakeSeq_;
                }
                // QBX-436: a new PLAN on the timeline being played goes on
                // from the end of what is queued and keeps it; a seek or a
                // transport edge starts over at the clock.
                keepRun = ( !strongForced || tailInFlight ) && keepsTimeline;
                if( strongForced && tailInFlight && keepsTimeline )
                    tailKeptRequests_.fetch_add( 1, std::memory_order_relaxed );
                want    = keepRun ? nextPos_ : nf;
            }

            lateReleased_ = false;

            // QBX-454: THE TAIL, decided BEFORE the pace, so a tail is handed
            // to the worker on the call that adopts its plan - a lead before
            // its first block is due - and one whose timeline this reposition
            // leaves is cancelled before anything is rendered on it.
            decideTail( playing, reposition, keepRun, keepsTimeline, catchUp, want );
            // QBX-487: a wrap is seen coming (not this wake's own seek or
            // wrap, which decideTail() has just restarted the tail for).
            if( !( reposition && !keepRun && !keepsTimeline ) )
                anticipateWrap( nf, plan->sampleRate );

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

            // QBX-454: WAIT FOR THE WORKER WHILE THERE IS SLACK. The block
            // about to be rendered plays the tail's buffer, and the pump
            // commits a tail block only with the NEXT one published too (so
            // that, when the worker falls behind, the block it does commit can
            // be faded out - the run-out fallback, tailBlockAt()). While the
            // RT still has a whole block queued before this one, a block not
            // there yet is waited for (the loop's 1 ms idle wait), never
            // rendered without; past that, the block is rendered with what
            // there is. The staying members lose nothing: the wait never
            // reaches into the block the RT needs next.
            // QBX-481: and a RESTARTED tail likewise, from the position the
            // restart named, before the worker has made it as well.
            const bool restartPending = tailRestartPending();
            if( tailLive_ && !tailExhausted_ &&
                ( restartPending || tailLive_->state() == twLiveTail::State::Running ) ) {
                const offset_t bpos  = ( reposition || catchUp ) ? want : nextPos_;
                const offset_t X     = restartPending ? tailRestartAt_ : tailLive_->startPos();
                const offset_t end   = X + (offset_t)tailLive_->capFrames();
                const offset_t have  = restartPending ? X : X + (offset_t)tailLive_->written();
                const offset_t need  = std::min<offset_t>( bpos + 2 * (offset_t)block, end );
                if( bpos >= X && bpos < end && have < need && bpos - nf >= (offset_t)block ) {
                    tailLive_->noteWait();
                    if( reposition ) {
                        applyReposition( *plan, want, keepsTimeline, keepRun, fellBehind );
                        havePos_    = true;
                        wasPlaying_ = playing;
                    }
                    return false;
                }
            }

            // QBX-460: WAIT FOR THE JOIN WORKER AT `want` WHILE THERE IS
            // SLACK. The kept reposition decides the join (applyReposition(),
            // so it is applied here, once); a light arrival's worker is done
            // within the slack, and the block at `want` then plays it from the
            // worker's buffer - the same samples the pump would have rendered,
            // no fade. Only at the join's FIRST block: past it the pump renders
            // without the arriving tracks and never runs short of its lead
            // for them.
            if( reposition && keepRun ) {
                applyReposition( *plan, want, keepsTimeline, keepRun, fellBehind );
                havePos_    = true;
                wasPlaying_ = playing;
                applied     = true;
            }
            // QBX-501: each member the worker has (or is about to claim).
            for( std::size_t mi = 0; mi < kJoinMembers; ++mi ) {
                const JoinMember &jm = jm_[mi];
                if( !jm.live() || jm.cancelled || !jm.join->running() ) continue;
                const offset_t bpos = ( reposition || catchUp ) ? want : nextPos_;
                jm.join->setPumpAt( bpos );
                // QBX-488: only for a part the pump plays itself. QBX-490:
                // and at any block a REOPENED member has not written yet (the
                // pump plays its buffer).
                const bool reopenedShort = jm.join->reopened() &&
                                           bpos + (offset_t)block > jm.join->written();
                if( ( bpos == jm.join->want() || reopenedShort ) && bpos - nf >= (offset_t)block &&
                    jobPartOnPump_( mi ) ) {
                    joinWaits_.fetch_add( 1, std::memory_order_relaxed );
                    return false;
                }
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
    // QBX-454: stopped (no tail plays) or the playing branch above did not
    // decide (no clock reading yet): decided here. Idempotent.
    decideTail( playing, reposition, keepRun, keepsTimeline, catchUp, want );

    // THE REPOSITION IS APPLIED BEFORE THE RING SLOT IS CLAIMED, so a full ring
    // cannot lose it. That matters most in exactly the case a reposition
    // creates: the ring is full of the run we are abandoning, and the run bump
    // inside applyReposition() is what tells the consumer to throw it away and
    // let the producer back in.
    if( reposition ) {
        if( !applied ) applyReposition( *plan, want, keepsTimeline, keepRun, fellBehind );
        // QBX-519: THE DECISION IS RECORDED WHERE IT IS APPLIED, as the paced
        // sites above record theirs. A full ring returns below before the
        // block, and a transport edge left unrecorded there was taken again
        // on every wake until the RT drained the ring: live_heavy_arm_chase's
        // stop edge applied 4 - 9 times (pumpRepositions 6 - 10 against 3),
        // each one a run bump and every processor's continuity forgotten.
        havePos_    = true;
        wasPlaying_ = playing;
    } else if( catchUp ) {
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
            // QBX-454: not the tail worker's tracks (it renders ahead; their
            // run is not behind).
            for( std::size_t ti = 0; ti < plan->tracks.size(); ++ti ) {
                if( !mayRender( (int)ti, nullptr ) ) continue;
                const twLiveTrackPlan &t = plan->tracks[ti];
                for( std::size_t k = 0; k < t.inserts.size(); ++k )
                    if( t.inserts[k] && mayRender( (int)ti, t.inserts[k].get() ) )   // QBX-482
                        (void)t.inserts[k]->catchUpLive( want, plan->sampleRate,
                                                         insertLag( t, k ), gap );
            }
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

    // --- QBX-530: the restart's replay, then this block's tag --------------
    // Owed since applyReposition() dropped a run. Asked here, at the new run's
    // first block, so a starve between the two (the RT played nothing while
    // the pump chased) is known and left out (audio::liveRestartReplayFrames()):
    // the input that would have sounded then is lost to the starve, and only
    // what is still ahead is served again. Once per device (the sources'
    // fan-out gate), like the resync above.
    if( replayOwed_ ) {
        replayOwed_ = false;
        const std::uint64_t starvedNow = ring_.starvedFrames();
        const std::uint64_t starved = starvedNow >= replayStarveBase_ ? starvedNow - replayStarveBase_ : 0;
        std::uint64_t served = 0;
        bool          any    = false;
        for( const twLiveTrackPlan &t : plan->tracks ) {
            if( !t.input || !t.input->isStream() ) continue;
            const std::uint64_t r = (std::uint64_t)t.input->rewind( replayFromTag_, starved );
            served = any ? std::max( served, r ) : r;
            any    = true;
        }
        restartReplays_.fetch_add( 1, std::memory_order_relaxed );
        restartStarvedFrames_.fetch_add( starved, std::memory_order_relaxed );
        if( served ) restartReplayedFrames_.fetch_add( served, std::memory_order_relaxed );
    }
    {
        const std::uint64_t tag = ring_.writeIndex() + 1;
        for( const twLiveTrackPlan &t : plan->tracks )
            if( t.input && t.input->isStream() ) t.input->tagBlock( tag );
    }

    // --- QBX-454: the tail's block at this position (the worker's buffer) ---
    const float *const *tailBlk = tailBlockAt( pos, block, /*runOut=*/true );
    const idx_t         tailCh  = tailLive_ ? tailLive_->channels() : 0;

    // --- QBX-460: the join's block at this position (or its hand-back) ------
    joinBlockAt( *plan, pos, block );

    // --- the closure, children first ---------------------------------------
    // QBX-454: never a track the tail worker renders; its parent sums the
    // tail's block in its place (twlive::renderLiveTrack). QBX-460: nor one
    // the join worker renders; its parent sums the join's block.
    const std::uint32_t F = plan->fadeFrames;
    for( std::size_t i = 0; i < plan->tracks.size(); ++i ) {
        if( !mayRender( (int)i, nullptr ) ) continue;
        twlive::renderLiveTrack( rs_, *plan, (int)i, block, pos, tailBlk, tailCh );
        // QBX-460: a join handed back before its fade-in was done finishes
        // it on the pump's own render, before the parent sums the track.
        if( i < joinPostFade_.size() && joinPostFade_[i] < F && F > 0 ) {
            const twLiveTrackPlan &jt = plan->tracks[i];
            const std::uint32_t d0 = joinPostFade_[i];
            if( float *r = plan->scratch( (int)i, rs_.resultBuf[i] ) ) {
                const std::size_t st = plan->scratchStride();
                for( idx_t c = 0; c < jt.channels; ++c ) {
                    float *x = r + (std::size_t)c * st;
                    for( length_t k = 0; k < block && d0 + (std::uint32_t)k < F; ++k )
                        x[k] *= (float)( d0 + (std::uint32_t)k ) / (float)F;
                }
            }
            joinPostFade_[i] = (std::uint32_t)std::min<std::uint64_t>( F, (std::uint64_t)d0 + (std::uint64_t)block );
        }
    }

    // --- publish ------------------------------------------------------------
    const twLiveTrackPlan &top = plan->tracks[(std::size_t)plan->outputTrack];
    // QBX-454: a plan whose OUTPUT is the departing member (it was the only
    // one) publishes the tail's block itself - or silence once it is over.
    const bool topMasked = plan->isTailMember( plan->outputTrack );
    const float *src = topMasked ? nullptr
                                 : plan->scratch( plan->outputTrack,
                                                  rs_.resultBuf[(std::size_t)plan->outputTrack] );
    const std::size_t stride = plan->scratchStride();
    const std::uint32_t ringCh    = ring_.channels();
    const std::size_t   ringFrames = (std::size_t)ring_.framesPerEntry();
    // The ring was sized for the DEVICE block and the plan for the same number,
    // but they are set by two different callers; clamping here is what makes a
    // disagreement a short block rather than a write past the slot.
    const std::size_t   n = std::min<std::size_t>( (std::size_t)block, ringFrames );
    for( std::uint32_t c = 0; c < ringCh; ++c ) {
        const idx_t sc = ( (idx_t)c < top.channels ) ? (idx_t)c : (idx_t)( top.channels - 1 );
        float       *d = dest + (std::size_t)c * ringFrames;
        if( topMasked ) {
            if( tailBlk && tailCh > 0 ) {
                const float *s = tailBlk[(std::size_t)( sc < tailCh ? sc : tailCh - 1 )];
                std::copy( s, s + n, d );
            } else {
                std::fill( d, d + n, 0.0f );
            }
            continue;
        }
        const float *s = src + (std::size_t)sc * stride;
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
                bool tailAdded = false;
                for( int f : plan->fluxTracks ) {
                    // QBX-460: an arriving member the join worker renders is
                    // its block (null while it waits: no share yet).
                    if( isJobMember( f ) ) {
                        const float *jb = (std::size_t)f < rs_.joinBlk.size() ? rs_.joinBlk[(std::size_t)f] : nullptr;
                        if( jb ) {
                            const idx_t jch = plan->tracks[(std::size_t)f].channels;
                            const idx_t mc  = ( tc < jch ) ? tc : (idx_t)( jch - 1 );
                            const float *s  = jb + (std::size_t)mc * rs_.joinStride;
                            for( std::size_t i = 0; i < n; ++i ) d[i] += s[i];
                        }
                        continue;
                    }
                    // QBX-454: the departing members ARE the tail's block,
                    // already summed at the parent's width: added once.
                    if( plan->isTailMember( f ) ) {
                        if( !tailAdded && tailBlk && tailCh > 0 ) {
                            const float *s = tailBlk[(std::size_t)( tc < tailCh ? tc : tailCh - 1 )];
                            for( std::size_t i = 0; i < n; ++i ) d[i] += s[i];
                        }
                        tailAdded = true;
                        continue;
                    }
                    const twLiveTrackPlan &ft = plan->tracks[(std::size_t)f];
                    const float *fs = plan->scratch( f, rs_.resultBuf[(std::size_t)f] );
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
                  plan->flipEpochPrime, playing, plan->generation, fluxTag,
                  fluxTag != 0 ? 0 : plan->wholeFluxTag );

    nextPos_ = pos + (offset_t)block;
    ++blockIndex_;
    havePos_    = true;
    wasPlaying_ = playing;
    lastPos_.store( pos, std::memory_order_relaxed );
    blocks_.fetch_add( 1, std::memory_order_relaxed );
    return true;
}

void LiveGraphPump::retirePlan( std::shared_ptr<const twLivePlan> &&p )
{
    if( !p ) return;
    const std::uint64_t head = retHead_.load( std::memory_order_relaxed );
    const std::uint64_t tail = retTail_.load( std::memory_order_acquire );
    if( head - tail >= kRetireSlots ) {
        // The main thread has not drained for kRetireSlots adoptions: drop it
        // here (counted) rather than block.
        retireOverflows_.fetch_add( 1, std::memory_order_relaxed );
        p.reset();
        return;
    }
    retired_[head % kRetireSlots] = std::move( p );
    retHead_.store( head + 1, std::memory_order_release );
}

std::size_t LiveGraphPump::drainRetired()
{
    std::size_t n = 0;
    std::uint64_t tail = retTail_.load( std::memory_order_relaxed );
    const std::uint64_t head = retHead_.load( std::memory_order_acquire );
    while( tail != head ) {
        std::shared_ptr<const twLivePlan> p = std::move( retired_[tail % kRetireSlots] );
        ++tail;
        retTail_.store( tail, std::memory_order_release );
        p.reset();
        ++n;
    }
    return n;
}

void LiveGraphPump::countAlignCarry( unsigned r )
{
    if( r & twLivePlan::kCarryGrew ) alignGrows_.fetch_add( 1, std::memory_order_relaxed );
    if( r & twLivePlan::kCarryHole ) alignHoles_.fetch_add( 1, std::memory_order_relaxed );
}

bool LiveGraphPump::workerOwnsLine( const twLivePlan *src, const twLivePlan::DelayLine &l ) const
{
    if( !src || l.track < 0 ) return false;
    const std::size_t t = (std::size_t)l.track;
    // The join worker's: a job track's line in the plan the job renders,
    // until the job is handed back (joinBlockAt(), which moves it then) or
    // let go.
    for( const JoinMember &m : jm_ )
        if( m.live() && m.plan.get() == src && t < m.join->mask().size() && m.join->mask()[t] )
            return true;
    // The tail worker's: a masked track's line in the plan it was handed.
    if( tailPlan_.get() == src && src->isTailMember( l.track ) ) return true;
    return false;
}

void LiveGraphPump::carryLatencyState( const twLivePlan *prev, const twLivePlan &next,
                                       bool skipMasked )
{
    // Delay lines, by (track key, slot): the newest history the new line can
    // hold, and a crossfade when the tap moved. QBX-454: a masked track's
    // line, once its tail runs, is the worker's (in the plan it was handed
    // off with) and is neither read nor written here.
    for( std::size_t i = 0; i < next.delayLineCount(); ++i ) {
        twLivePlan::DelayLine *to = next.delayLine( i );
        if( !to ) continue;
        if( !carries_( next, to->track, skipMasked ) ) continue;
        // QBX-502 (plan 61 M4): the record of the same identity (key, slot)
        // in the plan before - never the line at the same index.
        twLivePlan::DelayLine *from = twLivePlan::carrySource( prev, to->key, to->slot );
        // QBX-493: THE RING MOVES (O(1)) when the line is the pump's on both
        // sides. QBX-511: whose line it is, is judged on the SOURCE - the
        // plan it comes from - not by the new plan's masks: a job's part a
        // plan hands to a still-Pending tail (an arrival disarmed once its
        // job is Complete) is neither join-held nor skipped above, yet its
        // line in the job's plan is the worker's, and the tail carries from
        // it again at its join hand-over (twLiveTail::joinHandOver). Moved
        // here, that line held nothing by then and the tail cut the track
        // to silence for its delay + 1. A worker's line is copied.
        const twLivePlan::CarryMode mode =
            from && workerOwnsLine( prev, *from ) ? twLivePlan::CarryMode::Copy
                                                  : twLivePlan::CarryMode::Swap;
        const unsigned r = twLivePlan::carryDelayLine( from, *to, next.fadeFrames, mode );
        // QBX-493: an alignment line of a track that was live in the plan
        // before (an arrival fades in on its own).
        if( to->slot < 0 && prev && to->key != 0 ) {
            bool wasLive = false;
            for( const twLiveTrackPlan &o : prev->tracks )
                if( o.key == to->key ) { wasLive = true; break; }
            if( wasLive ) countAlignCarry( r );
        }
    }
    // QBX-428: positional inputs (the metronome), by track key. A moved
    // offset starts a move from the old one; an unmoved offset keeps the move
    // already running toward it; anything else has none.
    {
        std::vector<twLivePositionalMove> moves;
        if( prev )
            for( const twLiveTrackPlan &t : next.tracks ) {
                if( !t.positional || t.key == 0 ) continue;
                const twLiveTrackPlan *pt = nullptr;
                for( const twLiveTrackPlan &o : prev->tracks )
                    if( o.key == t.key ) { pt = &o; break; }
                if( !pt || !pt->positional ) continue;
                if( pt->inputOffset != t.inputOffset ) {
                    twLivePositionalMove m;
                    m.key  = t.key;
                    m.from = pt->inputOffset;
                    m.to   = t.inputOffset;
                    moves.push_back( m );
                    continue;
                }
                for( const twLivePositionalMove &m : rs_.posMoves )
                    if( m.key == t.key && m.to == t.inputOffset ) { moves.push_back( m ); break; }
            }
        rs_.posMoves.swap( moves );
    }
    // Frozen read offsets, by (track key, component).
    if( !prev ) return;
    for( std::size_t ti = 0; ti < next.tracks.size(); ++ti ) {
        const twLiveTrackPlan &t = next.tracks[ti];
        if( t.key == 0 ) continue;
        if( !carries_( next, (int)ti, skipMasked ) ) continue;
        const twLiveTrackPlan *pt = nullptr;
        for( const twLiveTrackPlan &o : prev->tracks )
            if( o.key == t.key ) { pt = &o; break; }
        if( !pt ) continue;
        for( std::size_t k = 0; k < t.frozenInputs.size(); ++k ) {
            const std::size_t slot = rs_.pageBase[ti] + k;
            for( std::size_t pk = 0; pk < pt->frozenInputs.size(); ++pk ) {
                if( pt->frozenInputs[pk] != t.frozenInputs[k] ) continue;
                const std::int64_t was = pk < pt->frozenOffsets.size() ? pt->frozenOffsets[pk] : 0;
                const std::int64_t now = k < t.frozenOffsets.size() ? t.frozenOffsets[k] : 0;
                if( was != now && slot < rs_.fadeDone.size() ) {
                    rs_.fadeFromOffset[slot] = was;
                    rs_.fadeDone[slot]       = 0;
                }
                break;
            }
        }
    }
}


// QBX-454 (design S, playback inv. 22): THE TAIL DECISION, at the top of a block.
//
// A plan carrying a PENDING tail is handed to the worker HERE, on the call that
// adopts it: the departing tracks' run continues at the position the pump
// would render next (`want` after a kept reposition or a catch-up), and from
// this call on the pump renders none of them. Handed off only while playing;
// not playing, and the tail is cancelled instead - there is nothing to
// continue.
//
// QBX-481 (playback inv. 31): A SEEK OR A LOOP WRAP RESTARTS IT. A reposition
// that leaves the timeline while playing used to cancel the tail, and the
// departing members were silent at the new position until their re-frozen
// page landed. While the worker still holds them (the tail Running, or
// Complete and not yet claimed by the monitor for the hand-back), the tail is
// RESTARTED at the new position instead: requestRestart() names the position
// the pump renders next and stops the old buffer at once (none of it is
// played from here: it belongs to the timeline left); the tail is re-posted,
// and the worker, at its next block, starts the buffer over there and
// repositions the members (a pending tail is handed off there the same way).
// The restarted tail comes in when the worker has the block and the next one
// (tailBlockAt()), faded in if that is past its start. Once the
// monitor has claimed it (Released: the members are the freeze path's), a
// seek or a wrap ends it as before - nothing may render them again. A
// transport edge cancels it in any state. A kept reposition (a republish on
// the same timeline), a request on the timeline being played and a catch-up
// keep it: the timeline goes on.
void LiveGraphPump::decideTail( bool playing, bool reposition, bool keepRun,
                                bool keepsTimeline, bool catchUp, offset_t want )
{
    if( !tailLive_ || !held_ ) return;
    // Once per wake: the two call sites in renderOneBlock() see the same
    // reposition, and one seek is one restart.
    if( tailDecidedWake_ == wakeSeq_ ) return;
    tailDecidedWake_ = wakeSeq_;
    // QBX-499 (plan 61 M1): the monitor's claim and take-back, mirrored
    // where the pump reads the tail's state.
    observeTail_();
    const twLiveTail::State st = tailLive_->state();
    if( st == twLiveTail::State::Cancelled ) {
        tailRestartWanted_  = false;
        tailTakeBackWanted_ = false;
        return;
    }
    // A reposition that LEAVES the timeline: a seek, a loop wrap, or a
    // request with the clock somewhere else. A request made while the clock
    // is still inside what was rendered (keepsTimeline: a seek's own request
    // reaching the pump before the RT has moved its clock) leaves nothing:
    // the buffer at `want` is the same timeline's, and the tail goes on.
    const bool     seek = reposition && !keepRun && !keepsTimeline;
    const offset_t at   = ( reposition || catchUp ) ? want : nextPos_;
    if( st == twLiveTail::State::Pending ) {
        if( !playing || held_->tailTracks.empty() ) {
            tailLive_->cancel();
            tailCancels_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGI( "playback", "[live] tail: not handed off (%s); cancelled",
                     !playing ? "not playing" : "no tail tracks" );
            return;
        }
        // QBX-482: a departing track whose generator the join worker holds
        // for a re-chase. The adoption has cancelled that job (adoptJoin():
        // a masked track is not mapped); the tail worker must not render the
        // processor before the join worker has let go of it: the hand-off
        // is DEFERRED (the tail stays Pending, decided again at the next
        // wake) until the job is released - never two renderers.
        //
        // QBX-488 (playback inv. 36; the author's `disarm-mid-rechase-hands-
        // join-buffer-to-tail`): NOT CANCELLED ANY MORE while the job runs.
        // adoptJoin() has given the departing parts of the job - a re-chased
        // generator, an arriving track - to this tail; it is handed the job
        // here, with the fade-out the pump would have played at the job's
        // start when the hand-off is there, and plays the job's buffer for
        // them up to the job's frontier, where the join hands them over.
        // The deferral stays for a job already cancelled (by an earlier plan)
        // whose worker is still inside a block: the tail must not render a
        // processor the job is rendering.
        std::vector<twLiveTail::JoinRechase> takeR;
        std::vector<twLiveTail::JoinRoot>    takeT;
        std::vector<float>                   fadeOut;
        // QBX-501: the ONE member a tail takes parts of (adoptJoin() lets
        // one claim it): the one whose parts are marked the tail's.
        int ai = -1;
        for( std::size_t i = 0; i < kJoinMembers && ai < 0; ++i ) {
            const JoinMember &m = jm_[i];
            if( !m.live() || m.cancelled || m.tailJoinOf ||
                m.join->state() == twLiveJoin::State::Cancelled )
                continue;
            for( char o : m.rechaseOwner ) if( o == 1 ) ai = (int)i;
            for( char o : m.rootOwner )    if( o == 1 ) ai = (int)i;
        }
        if( ai >= 0 ) {
            JoinMember &M = jm_[(std::size_t)ai];
            const std::vector<twLiveJoin::Rechase> &rc = M.join->rechases();
            const bool fadeHere = !M.rechaseFadedOut && at == M.join->want() && M.rechaseFadeN > 0;
            for( std::size_t e = 0; e < rc.size() && e < M.rechaseOwner.size(); ++e ) {
                if( M.rechaseOwner[e] != 1 ) continue;
                twLiveTail::JoinRechase jr;
                jr.e     = e;
                jr.track = M.rechaseTailTrack[e];
                jr.slot  = M.rechaseTailSlot[e];
                jr.fade  = fadeHere && e < M.rechaseFadeOk.size() && M.rechaseFadeOk[e];
                jr.ramp  = e < M.rechaseRamp.size() ? M.rechaseRamp[e] : 0u;
                jr.rec   = M.join->rechaseRecord( e );   // QBX-505: the record itself
                if( jr.fade ) {
                    const float *src = M.rechaseFadeOut.data() + e * M.rechaseWidest * (std::size_t)M.rechaseFadeN;
                    fadeOut.insert( fadeOut.end(), src,
                                    src + (std::size_t)rc[e].channels * (std::size_t)M.rechaseFadeN );
                }
                takeR.push_back( jr );
            }
            const std::vector<int> &jroots = M.join->roots();
            const std::vector<char> &jmask = M.join->mask();
            for( std::size_t r = 0; r < jroots.size() && r < M.rootOwner.size(); ++r ) {
                if( M.rootOwner[r] != 1 || !M.plan ) continue;
                twLiveTail::JoinRoot jt;
                jt.r     = r;
                jt.rec   = M.join->rootRecord( r );      // QBX-505
                jt.track = M.rootTailTrack[r];
                jt.ramp  = r < M.rootFade.size() ? M.rootFade[r] : 0u;
                // The root and everything under it, by first insert.
                for( std::size_t j = 0; j < jmask.size() && j < M.plan->tracks.size(); ++j ) {
                    if( !jmask[j] ) continue;
                    int q = (int)j;
                    while( q >= 0 && q != jroots[r] ) {
                        const int par = M.plan->tracks[(std::size_t)q].parent;
                        q = ( par > q && (std::size_t)par < jmask.size() && jmask[(std::size_t)par] ) ? par : -1;
                    }
                    if( q != jroots[r] ) continue;
                    const audio::twPluginSlotProcessor *p0 = firstInsertOf( M.plan->tracks[j] );
                    for( std::size_t ti = 0; ti < held_->tracks.size() && p0; ++ti )
                        if( firstInsertOf( held_->tracks[ti] ) == p0 ) {
                            jt.sub.emplace_back( (int)ti, (int)j );
                            break;
                        }
                }
                takeT.push_back( std::move( jt ) );
            }
        }
        if( !takeR.empty() || !takeT.empty() ) {
            // The pump may have played the member's buffer already (it was
            // Complete before this plan): the tail continues its fade-in.
            JoinMember &M = jm_[(std::size_t)ai];
            tailLive_->setMissAccount( missAcct_ );   // QBX-537
            tailLive_->attachJoin( M.join, M.plan, std::move( takeR ), std::move( takeT ), *held_,
                                   std::move( fadeOut ), M.rechaseFadeN,
                                   /*pumpHeard=*/M.first >= 0, /*pumpFade=*/M.fade );
            if( tailLive_->joinHeld() ) {
                M.tailJoinOf = tailLive_;
                tailJoins_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] tail: the departing track's part of the join worker's "
                         "job goes on there; the tail plays its buffer up to its frontier" );
            }
        } else if( joinLive_() ) {
            // A departing track a member still renders (QBX-501: the members
            // it belongs to, by the table's job id) cancels THAT member; the
            // hand-off waits until its worker lets go.
            std::array<char, kJoinMembers> hit{};
            for( std::size_t ti = 0; ti < held_->tracks.size(); ++ti ) {
                if( !held_->isTailMember( (int)ti ) ) continue;
                for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : held_->tracks[ti].inserts ) {
                    if( !sp || !mayRender( (int)ti, sp.get(), twLiveOwner::Join ) ) continue;
                    const int o = owners_.findOverride( sp.get() );
                    const twLiveOwnerEntry e = o >= 0 ? owners_.overrideEntry( (std::size_t)o )
                                                      : owners_.track( ti );
                    for( std::size_t i = 0; i < kJoinMembers; ++i )
                        if( jm_[i].live() && jm_[i].job == e.job ) hit[i] = 1;
                }
            }
            bool wait = false;
            for( std::size_t i = 0; i < kJoinMembers; ++i ) {
                if( !hit[i] ) continue;
                cancelMember_( i, "a track it renders departs" );
                if( jm_[i].join->idle() ) releaseJoin( i, *held_, /*forget=*/true );
                if( jm_[i].live() ) wait = true;
            }
            if( wait ) {
                tailDeferrals_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGD( "playback", "[live] tail: hand-off deferred until the join worker "
                         "lets go of a departing track's processor" );
                return;
            }
        }
        if( tailLive_->handOff( at, *held_, rs_, /*reposition=*/seek ) ) {
            retirePlan( std::move( tailPlan_ ) );   // QBX-493
            tailPlan_ = held_;
            tailHandoffs_.fetch_add( 1, std::memory_order_relaxed );
            if( seek ) tailRestarts_.fetch_add( 1, std::memory_order_relaxed );
            // QBX-485 (inv. 34): handed off AT A SEEK, the reposition and the
            // first blocks are rendered here, before the block at `at`, so
            // the departing track sounds from it (no come-in). Posted after.
            // So too at the seek's own REQUEST (keepsTimeline, the RT not
            // moved yet): the queued run is dropped and re-rendered from the
            // clock, which the pump rendered itself - the worker would have
            // to reposition the members there first (a chase), late.
            if( playing && ( seek || ( reposition && !keepRun ) ) &&
                restartTailOnPump( at, /*handOff=*/true, /*seekMade=*/seek ) ) {
                TW_LOGI( "playback", "[live] tail: %zu departing track(s) handed off at %lld at a "
                         "seek or a wrap; repositioned and rendered on the pump up to its "
                         "first blocks", held_->tailTracks.size(), (long long)at );
                return;
            }
            postTail_( held_ );
            // Handed off at a reposition that drops the queued run (a seek, a
            // wrap, a request): the RT has nothing of the old run left to
            // wait behind, so the first block cannot be waited for - the
            // tail COMES IN when the worker has it (tailBlockAt()), faded in
            // if late, never starved and cancelled at its first block.
            if( reposition && !keepRun ) tailComeIn_ = true;
            TW_LOGI( "playback", "[live] tail: %zu departing track(s) handed to the worker at %lld "
                     "(%lld frames at most%s); the pump renders none of them from here",
                     held_->tailTracks.size(), (long long)at,
                     (long long)tailLive_->capFrames(),
                     seek ? ", repositioned there: a seek or a wrap" : "" );
        }
        return;
    }
    if( !playing ) {
        // A transport edge: there is nothing to continue.
        tailLive_->cancel();
        tailRestartWanted_  = false;
        tailTakeBackWanted_ = false;
        tailCancels_.fetch_add( 1, std::memory_order_relaxed );
        TW_LOGI( "playback", "[live] tail: cancelled at a transport edge" );
        return;
    }
    // QBX-485 (inv. 34): A SEEK OR A WRAP AFTER THE CLAIM. The members are
    // the freeze path's (Released): nothing here may render them. The tail
    // is not ended - the pump asks the monitor to take them back
    // (requestTakeBack(), the latest position wins) and plays none of the
    // old buffer from here (tailBlockAt()). Once the monitor has re-owned
    // them and moved the tail on (Restart), the pump restarts it where it
    // is now, on this thread, as at any seek.
    if( st == twLiveTail::State::Released && seek ) {
        // QBX-487: a take-back asked ahead of this wrap that the monitor has
        // not made yet is this one now - made late, as before.
        tailWrapAsked_ = false;
        if( tailLive_->requestTakeBack( at ) ) {
            if( !tailTakeBackWanted_ ) tailTakeBackAsks_.fetch_add( 1, std::memory_order_relaxed );
            tailTakeBackWanted_ = true;
            tailTakeBackAt_     = at;
            tailRestartWanted_  = false;
            TW_LOGI( "playback", "[live] tail: a reposition to %lld after the hand-back; the "
                     "monitor is asked to take the departing members back", (long long)at );
            return;
        }
    }
    if( tailTakeBackWanted_ ) {
        if( st == twLiveTail::State::Restart && !seek ) {
            const offset_t here = ( reposition || catchUp ) ? want : nextPos_;
            tailTakeBackWanted_ = false;
            if( restartTailOnPump( here, /*handOff=*/false, /*seekMade=*/true ) ) {
                // Late unless it is made at the reposition itself.
                if( !( reposition && here == want && tailTakeBackAt_ == want ) ) {
                    tailComeIn_     = true;
                    tailLateComeIn_ = true;
                    tailLateTakeBacks_.fetch_add( 1, std::memory_order_relaxed );
                    tailLive_->lateTakeBacks_.fetch_add( 1, std::memory_order_relaxed );
                }
                tailTakeBacks_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] tail: TAKEN BACK and restarted at %lld on the pump "
                         "(a seek or a wrap after the hand-back)", (long long)here );
                return;
            }
            // The worker did not let go in time: QBX-481's worker restart.
            const std::uint64_t base = tailLive_->restarts();
            if( tailLive_->requestRestart( here ) && tailPlan_ ) {
                tailLive_->dropSeekHold();
                tailRestartWanted_ = true;
                tailRestartBase_   = base;
                tailRestartAt_     = here;
                tailComeIn_        = false;
                tailExhausted_     = false;
                postTail_( tailPlan_ );
                tailRestarts_.fetch_add( 1, std::memory_order_relaxed );
                tailTakeBacks_.fetch_add( 1, std::memory_order_relaxed );
            }
            return;
        }
        if( st != twLiveTail::State::Released && st != twLiveTail::State::Restart )
            tailTakeBackWanted_ = false;
        else if( !seek ) return;   // still waiting for the monitor
    }
    // QBX-485 (inv. 34): A REPOSITION ON THE SAME TIMELINE that drops the
    // queued run (the seek's own request reaching the pump before the RT has
    // moved: keepsTimeline) re-renders from the clock - and a tail whose
    // buffer starts AFTER it (handed off at the end of what the pump had
    // queued, or taken back with the old buffer) holds nothing there: the
    // departing track would go without until the buffer starts (measured:
    // 1024 frames at live_handback_seek_restart (S), (H), (C)). Restarted
    // there on the pump, as at a seek; the seek itself restarts it again.
    if( !seek && reposition && !keepRun && playing && tailPlan_ && !tailRestartWanted_ &&
        ( st == twLiveTail::State::Running || st == twLiveTail::State::Complete ||
          st == twLiveTail::State::Restart ) &&
        want < tailLive_->startPos() ) {
        if( restartTailOnPump( want, /*handOff=*/false, /*seekMade=*/false ) )
            TW_LOGI( "playback", "[live] tail: re-rendered from %lld on the pump (a reposition "
                     "on its timeline, before the start of its buffer)", (long long)want );
        return;
    }
    if( seek ) {
        // QBX-485 (inv. 34): THE RESTART IS MADE HERE, on the pump's thread,
        // before the block at `at`: the worker's block in flight is awaited,
        // the members repositioned and pre-rolled at `at` and rendered up to
        // two blocks past it - the work the worker would do, done where the
        // first block after the seek is due, so the departing track sounds
        // from it like a track the pump renders (seek-inside-handback-no-
        // gap). One renderer at a time; the worker gets it back after.
        if( tailPlan_ && st != twLiveTail::State::Released &&
            restartTailOnPump( at, /*handOff=*/false, /*seekMade=*/true ) ) {
            tailTakeBackWanted_ = false;
            TW_LOGI( "playback", "[live] tail: RESTARTED at %lld on the pump (a seek or a wrap "
                     "while the departing members were the tail's)", (long long)at );
            return;
        }
        // The count first: a restart the worker makes from here on is ours.
        const std::uint64_t base = tailLive_->restarts();
        if( tailLive_->requestRestart( at ) && tailPlan_ ) {
            tailLive_->dropSeekHold();   // QBX-485: the seek the claim was held for is made
            tailRestartWanted_ = true;
            tailRestartBase_   = base;
            tailRestartAt_     = at;
            tailComeIn_        = false;
            tailExhausted_     = false;
            postTail_( tailPlan_ );   // it may have let go (Complete)
            tailRestarts_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGI( "playback", "[live] tail: RESTARTED at %lld (a seek or a wrap while the "
                     "worker held the departing members); the worker repositions them there",
                     (long long)at );
        } else {
            // Released: the monitor has handed the members back - the freeze
            // path renders them now, and their pages bring them back here.
            tailLive_->cancel();
            tailRestartWanted_ = false;
            tailCancels_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGI( "playback", "[live] tail: ended at a reposition that leaves its timeline "
                     "after the hand-back (want %lld)", (long long)want );
        }
    }
}

// QBX-487 (playback inv. 34 as amended): A WRAP SEEN COMING.
//
// A seek is announced (SLiveMonitor::aboutToSeek(): a claim held, a claimed
// tail taken back before the engine jumps), a loop wrap is not: on main a
// wrap after the claim was taken back only when the pump, seeing the clock
// move back, asked - the monitor's poll answered 10 ms later, the departing
// member absent 2048 frames and then faded in. But where the RT wraps is
// known: the cycle end (twEngineClock::cycleEnd()). So within kWrapWindowMs
// of it (the RT's clock, before the end - and as long after, should the RT
// not wrap there):
//   - a tail the worker still holds (Running, Complete, Restart) gets the
//     WRAP HOLD: the monitor's claim fails until the wrap's restart drops it
//     (restartTailOnPump(), seekMade) - the wrap finds the members the tail's
//     and the pump restarts it there, as at any wrap before the claim;
//   - a tail already RELEASED is asked back AHEAD of the wrap
//     (requestTakeBack(); the old buffer plays on meanwhile - the ask is not
//     tailTakeBackWanted_, which stops it): the monitor takes the members
//     back at its poll, the tail waits in Restart with no position, and the
//     wrap restarts it on this thread as an announced seek does - no gap,
//     no fade.
// A cycle shorter than twice the window is not anticipated (it would hold
// every claim): it keeps the fallback below.
// Out of the window with no wrap made (the cycle switched off, its end moved,
// the RT past it), both are undone: the hold dropped, an ask not answered
// withdrawn, and a take-back made for nothing UNRETAKEN (Restart with no
// position -> Complete: the old buffer, which nobody rendered meanwhile, as it
// was; the monitor claims it again and hands the members back once more).
// A wrap that comes before the monitor answered is the late take-back above,
// counted (twLiveTail::lateTakeBacks()).
void LiveGraphPump::anticipateWrap( offset_t nf, int sampleRate )
{
    if( !tailLive_ || !tailPlan_ || tailExhausted_ ) return;
    const twLiveTail::State st = tailLive_->state();
    if( st == twLiveTail::State::Pending || st == twLiveTail::State::Cancelled ) return;
    const offset_t E = (offset_t)clock_.cycleEnd();
    const offset_t W = (offset_t)( sampleRate > 0 ? sampleRate : 48000 ) * kWrapWindowMs / 1000;
    const offset_t d = E - nf;
    // Not for a cycle shorter than twice the window: the RT would never
    // leave it, every claim would be held, and the tail restarted at each
    // wrap until the monitor's timeout cancels it. Such a loop keeps the
    // fallback (a late take-back at each wrap after the claim).
    const bool within = E >= 0 && E - (offset_t)clock_.cycleStart() > 2 * W && d > -W && d <= W;
    if( within ) {
        if( st == twLiveTail::State::Running || st == twLiveTail::State::Complete ||
            st == twLiveTail::State::Restart ) {
            if( !tailWrapHeld_ ) {
                tailLive_->holdForWrap();
                tailWrapHeld_ = true;
                TW_LOGD( "playback", "[live] tail: the cycle end %lld is %lld frames ahead; the "
                         "hand-back claim waits for the wrap", (long long)E, (long long)d );
            }
        } else if( st == twLiveTail::State::Released && !tailTakeBackWanted_ &&
                   tailLive_->takeBackWanted() < 0 ) {
            if( tailLive_->requestTakeBack( E ) ) {
                tailWrapAsked_ = true;
                tailLive_->wrapAsks_.fetch_add( 1, std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] tail: the cycle end %lld is %lld frames ahead, the "
                         "tail handed back: the monitor is asked to take the departing members "
                         "back before the wrap", (long long)E, (long long)d );
            }
        }
        return;
    }
    if( tailWrapHeld_ ) {
        tailLive_->dropWrapHold();
        tailWrapHeld_ = false;
    }
    if( tailWrapAsked_ ) {
        if( st == twLiveTail::State::Released ) {
            // Not answered (the monitor may be answering right now: kept
            // until the state says, and unretake()n then).
            if( tailLive_->takeBackWanted() >= 0 ) {
                tailLive_->withdrawTakeBack();
                tailLive_->wrapNoShows_.fetch_add( 1, std::memory_order_relaxed );
            }
            return;
        }
        if( st == twLiveTail::State::Restart && tailLive_->unretake() ) {
            tailLive_->wrapNoShows_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGI( "playback", "[live] tail: the wrap the departing members were taken back "
                     "for did not come (cycle end %lld); the old buffer is complete again and "
                     "goes back to the hand-back", (long long)E );
        }
        tailWrapAsked_ = false;
    }
}

// QBX-485 (playback inv. 34): THE RESTART MADE ON THE PUMP'S THREAD.
//
// At a seek or a wrap the RT has nothing queued at the new position: the block
// at `at` is due before anything else, and the staying tracks are rendered for
// it right here (applyReposition() forgets them, their generators chase in
// that very block). The departing members are the tail's, so the worker would
// make their restart - and the block at `at` and the next were not there in
// time (QBX-481's come-in: 2048 - 3072 frames, faded in). So the pump makes it
// itself: it TAKES the tail (the worker's block in flight is awaited, and no
// new one starts - one renderer at a time), applies the plan's transport to
// the members (a take-back re-owned them, and an ownership flip resets it),
// makes the restart and renders exactly what the worker's renderBlock() would:
// the reposition, the chain pre-roll (inv. 24's formula, its rerun), and the
// blocks up to two past `at`, which the come-in and the run-out rule need.
// Then it gives the tail back and re-posts it; the worker renders on from
// there, and the pump waits for it while there is slack, as after a hand-off.
// The cost is the members' own seek chase on the live thread - what they cost
// at a seek while they were armed (the staying tracks take theirs here too).
namespace { thread_local bool t_inTailRestart = false; }
bool LiveGraphPump::inTailRestartForTest() { return t_inTailRestart; }

bool LiveGraphPump::restartTailOnPump( offset_t at, bool handOff, bool seekMade )
{
    if( !tailLive_ || !tailPlan_ ) return false;
    struct InRestart { InRestart() { t_inTailRestart = true; } ~InRestart() { t_inTailRestart = false; } } inRestart;
    twLiveTail &t = *tailLive_;
    // About one worker block (a heavy one, or the pace seam's sleep): beyond
    // that the worker restart (QBX-481) is the fallback, counted.
    if( !t.pumpTake( 50000 ) ) {
        tailPumpTakeMisses_.fetch_add( 1, std::memory_order_relaxed );
        return false;
    }
    // QBX-499 (plan 61 M1): Job -> Pump at the Dekker take (T1: the table
    // mirrors it, the pair stays the authority), and Pump -> Job when this
    // call ends, whichever way: the worker has it again (pumpRelease()).
    ownersTakeTail_();
    struct GiveBack { LiveGraphPump *p; ~GiveBack() { p->ownersGiveTail_(); } } giveBack{ this };
    // QBX-488 (inv. 36): the tail plays part of a join job - the seek or the
    // wrap ends that job (the pump's own cancel did, or does here); the
    // restart repositions its processors with every member once the job's
    // worker lets go of them (about one of its blocks, bounded as the take
    // above). Never two renderers: still inside a block, the worker's
    // restart is the fallback, as for a take missed.
    if( t.joinHeld() ) {
        bool dropped = t.dropJoinForRestart();
        for( int i = 0; !dropped && i < 250; ++i ) {
            std::this_thread::sleep_for( std::chrono::microseconds( 200 ) );
            dropped = t.dropJoinForRestart();
        }
        if( !dropped ) {
            t.pumpRelease();
            tailPumpTakeMisses_.fetch_add( 1, std::memory_order_relaxed );
            return false;
        }
    }
    const twLivePlan &plan = *tailPlan_;
    // The transport the adoption gives every track but the masked ones.
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( !plan.isTailMember( (int)ti ) ) continue;
        const twLiveTrackPlan &tr = plan.tracks[ti];
        audio::twLiveTransport tx = plan.transport;
        if( !tr.sequenced ) {
            tx.feedEnabled      = false;
            tx.holdAutomationAt = 0;
        }
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : tr.inserts )
            if( sp && sp->liveOwned() ) sp->setLiveTransport( tx );
    }
    if( !handOff && !t.requestRestart( at ) ) {
        t.pumpRelease();
        return false;
    }
    const length_t blk  = plan.blockFrames > 0 ? plan.blockFrames : 1;
    // Two blocks past `at` (the run-out rule's own condition) - and, when the
    // restart took long enough for the clock to move on (a heavy member's
    // 4 s pre-roll), two past where the clock is now: the pump catches up
    // there next, and a buffer short of it would run out and END the tail
    // (measured: playback_test (10), cancelled at its first block).
    // Not past a clock that JUMPED meanwhile: after a seek's own request
    // (tailSeekExpected_) a move beyond the catch-up bound is that seek,
    // which the pump's next wake restarts the tail for - not a run to render
    // on to there.
    const offset_t Kc = (offset_t)audio::twPluginSlotProcessor::kLiveCatchUpMaxFrames;
    // QBX-538 (plan 61 §3.7): at a seek run's target the RT jumps to `at`
    // and its clock reads one callback past it, so three blocks - the
    // frontier a restart at the real clock reaches; and once the RT has
    // adopted the seek (during this restart, a heavy member's chase), the
    // REAL clock, not the target the pump paces on until it sees that.
    const bool seekRun = seekPending_ && at == seekPendingAt_;
    auto needNow = [&]() -> length_t {
        offset_t n = ( seekRun ? 3 : 2 ) * (offset_t)blk;
        const bool jumped = seekRun && ring_.lastAdoptedTicket() >= seekPendingTicket_;
        twEnginePosition p = jumped ? clock_.read() : readClock_();
        if( p.torn ) p = jumped ? clock_.read() : readClock_();
        if( p.valid() && (offset_t)p.nextFrame > at &&
            !( tailSeekExpected_ && (offset_t)p.nextFrame - at > Kc ) )
            n = std::max<offset_t>( n, (offset_t)p.nextFrame - at + 3 * (offset_t)blk );
        return (length_t)std::min<offset_t>( n, (offset_t)t.capFrames() );
    };
    const std::uint64_t r0 = t.framesRendered(), p0 = t.preFrames_.load( std::memory_order_relaxed );
    // Bounded: the pre-roll is at most 4 s in blocks, run three times at most
    // (inv. 25), plus the blocks themselves.
    const int maxSteps = 16 + 3 * (int)( ( (std::int64_t)( plan.sampleRate > 0 ? plan.sampleRate : 48000 ) *
                                           audio::twPluginSlotProcessor::kMaxPreRollSeconds ) / blk + 2 );
    for( int i = 0; i < maxSteps; ++i ) {
        const bool more = t.pumpStep( plan );
        const twLiveTail::State s = t.state();
        if( s != twLiveTail::State::Running && s != twLiveTail::State::Restart ) break;
        if( s == twLiveTail::State::Running && t.startPos() == at && !t.pre_ &&
            t.written() >= needNow() )
            break;
        if( !more ) break;
    }
    t.pumpRelease();
    // The seek the monitor held the claim for is made (a hand-off at it too) -
    // not by a re-render at its own request, which comes before it.
    if( seekMade ) t.dropSeekHold();
    // QBX-487: and the wrap a hold or an ask was made for (a seek made
    // instead of it ends them as well: the window is a new one from here).
    if( seekMade ) {
        t.dropWrapHold();
        tailWrapHeld_  = false;
        tailWrapAsked_ = false;
    }
    const std::uint64_t pf = ( t.framesRendered() - r0 ) +
                             ( t.preFrames_.load( std::memory_order_relaxed ) - p0 );
    tailPumpFrames_.fetch_add( pf, std::memory_order_relaxed );
    tailPumpRestarts_.fetch_add( 1, std::memory_order_relaxed );
    t.pumpFrames_.fetch_add( pf, std::memory_order_relaxed );
    t.pumpRestarts_.fetch_add( 1, std::memory_order_relaxed );
    if( !handOff && !seekMade ) t.rerenders_.fetch_add( 1, std::memory_order_relaxed );
    if( !handOff && seekMade ) tailRestarts_.fetch_add( 1, std::memory_order_relaxed );
    tailRestartWanted_ = false;
    tailComeIn_        = false;
    tailExhausted_     = false;
    postTail_( tailPlan_ );
    return true;
}

// QBX-506 (plan 61 M7): the tail is posted as the one member of the tail
// worker's twLiveJob - the same job object for the same tail, so a re-post
// is seen as the same job (the worker cancels only a job it replaces).
void LiveGraphPump::postTail_( std::shared_ptr<const twLivePlan> plan )
{
    if( !tailLive_ ) {
        tailWorker_.post( nullptr, std::move( plan ) );
        return;
    }
    if( !tailWorkJob_ || tailWorkJob_->fixedMember() != tailLive_.get() )
        tailWorkJob_ = std::make_shared<twLiveJob>( tailLive_ );
    tailWorker_.post( tailWorkJob_, std::move( plan ) );
}

void LiveGraphPump::noteJobLate_( const twLiveJobMember &m, std::int64_t frames )
{
    if( frames > 0 ) (void)twLiveJob::noteLate( m, (std::uint64_t)frames, *missAcct_ );
}

// QBX-481: is a restart this pump requested still to be made by the worker?
// Made once the worker's count moved past the one read at the request and the
// buffer starts where the pump asked (a later request of its own is the one
// waited for); from then on the restarted tail COMES IN (tailBlockAt()).
bool LiveGraphPump::tailRestartPending()
{
    if( !tailRestartWanted_ || !tailLive_ ) return false;
    if( tailLive_->restarts() <= tailRestartBase_ || !tailLive_->playable() ||
        tailLive_->startPos() != tailRestartAt_ )
        return true;
    tailRestartWanted_ = false;
    tailComeIn_        = true;
    return false;
}

// QBX-454: the block of the tail the pump plays at [pos, pos + frames), copied
// into tailScratch_ (the tail's width; zero where there is nothing), or null
// when the tail has nothing for it.
//
// THE RUN-OUT FALLBACK. The pump commits a tail block only with the NEXT block
// published as well (or the tail complete: the worker faded its end at the cap
// itself). A block rendered without - the worker fell behind and the slack is
// spent (renderOneBlock() waits while there is some) - is the LAST one played:
// it is faded out over its final fadeFrames, the tail is cancelled (the worker
// stops; the monitor releases the processors) and the departing members are
// silent until the re-summed page brings them back, under the engine's seam
// crossfade. Never silence without a fade, except when the worker has not
// published even this block (counted: starved).
const float *const *LiveGraphPump::tailBlockAt( offset_t pos, length_t frames, bool runOut )
{
    if( !tailLive_ || tailExhausted_ || tailPtrs_.empty() ) return nullptr;
    // QBX-488: the tail playing part of a join job renders ahead of this.
    tailLive_->setPumpAt( pos );
    // QBX-485: a take-back asked and not made yet - the old buffer belongs
    // to the timeline left, and the members are not the tail's.
    if( tailTakeBackWanted_ ) return nullptr;
    // QBX-481: a restart requested and not made yet - the old buffer belongs
    // to the timeline left. Made once the worker's count moved past the one
    // read at the request and the buffer starts where the pump asked (a later
    // request of its own is the one waited for).
    if( tailRestartPending() ) return nullptr;
    const twLiveTail::State st = tailLive_->state();
    if( !tailLive_->playable() ) return nullptr;
    // Still written to (or held for a restart, with nothing more coming).
    // QBX-485: a tail TAKEN BACK and not restarted yet (Restart with no
    // position: the monitor's retake(), the seek it was taken back for not
    // seen here yet) is NOT being written - the old buffer plays on at the
    // old position as a complete one, never run out and cancelled.
    const bool open = st == twLiveTail::State::Running ||
                      ( st == twLiveTail::State::Restart &&
                        tailLive_->restartTo_.load( std::memory_order_seq_cst ) >= 0 );
    const offset_t X   = tailLive_->startPos();
    const length_t w   = tailLive_->written();
    const length_t cap = tailLive_->capFrames();
    if( pos < X ) return nullptr;
    const offset_t off = pos - X;
    if( off >= (offset_t)cap ) {
        tailExhausted_ = true;
        return nullptr;
    }
    // QBX-505 (plan 61 M6): what the tail's RECORD holds from `pos`, by the
    // bounds the worker published - [X, X + w) - never at or past them.
    const twLiveOutputRecord &rec = tailLive_->record();
    const length_t avail = rec.heldAhead( pos, frames, X, X + (offset_t)w );
    // QBX-481: A RESTARTED TAIL COMES IN once the worker has this block and
    // the next (the run-out rule's own condition, so it can still fade out
    // later) - until then the departing members wait, silent, and nothing is
    // cancelled: the worker is repositioning them at the new start. First
    // heard past that start, it FADES IN over fadeFrames, never a cut.
    bool fadeIn = false;
    if( tailComeIn_ ) {
        const offset_t need = std::min<offset_t>( off + 2 * (offset_t)frames, (offset_t)cap );
        if( open && (offset_t)w < need ) return nullptr;
        if( avail <= 0 ) return nullptr;
        tailComeIn_ = false;
        // QBX-485: a restart made LATE (a take-back the monitor answered after
        // the reposition: the blocks before it went without) comes in faded
        // wherever it starts.
        fadeIn      = off > 0 || tailLateComeIn_;
        tailLateComeIn_ = false;
        if( fadeIn ) tailRestartFadeIns_.fetch_add( 1, std::memory_order_relaxed );
    }
    bool fadeOut = false;
    if( open && runOut ) {
        const offset_t need = std::min<offset_t>( off + 2 * (offset_t)frames, (offset_t)cap );
        if( (offset_t)w < need ) {
            fadeOut = avail > 0;
            tailExhausted_ = true;
            tailLive_->noteRunOut( fadeOut );
            noteJobLate_( *tailLive_, (std::int64_t)frames );   // QBX-506: the block it decided
            tailLive_->cancel();
            tailCancels_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGW( "playback", "[live] tail RUN-OUT at %lld: the worker had published %lld of "
                     "%lld frames; %s", (long long)pos, (long long)w, (long long)cap,
                     fadeOut ? "the last block fades out" : "nothing for this block (starved)" );
        }
    }
    const idx_t       ch = tailLive_->channels();
    const std::size_t fr = (std::size_t)frames;
    if( avail > 0 ) rec.readAhead( pos, avail, tailScratch_.data(), fr, ch, X, X + (offset_t)w, true );
    for( idx_t c = 0; c < ch; ++c ) {
        float       *d = tailScratch_.data() + (std::size_t)c * fr;
        std::fill( d + avail, d + fr, 0.0f );
        if( fadeIn ) {
            const length_t f = std::min<length_t>( (length_t)tailLive_->fadeFrames(), avail );
            for( length_t i = 0; i < f; ++i )
                d[i] *= (float)( i + 1 ) / (float)( f > 0 ? f + 1 : 1 );
        }
        if( fadeOut ) {
            const length_t f = std::min<length_t>( (length_t)tailLive_->fadeFrames(), avail );
            for( length_t i = 0; i < f; ++i )
                d[avail - f + i] *= (float)( f - 1 - i ) / (float)( f > 0 ? f : 1 );
        }
        tailPtrs_[(std::size_t)c] = d;
    }
    if( avail <= 0 ) return nullptr;
    tailLive_->notePlayed( avail );
    return tailPtrs_.data();
}

// ------------------------------------------------------------------ the join

// QBX-501 (plan 61 M3): MEMBERSHIP of the job's members. A member's
// processors are those of its tracks (twLiveJoin::processors()) and its
// re-chased generators, less what a newer member TOOK OVER from it.
bool LiveGraphPump::joinLive_() const
{
    for( const JoinMember &m : jm_ ) if( m.live() ) return true;
    return false;
}

bool LiveGraphPump::memberTaken_( std::size_t i, const audio::twPluginSlotProcessor *p ) const
{
    for( const audio::twPluginSlotProcessor *q : jm_[i].taken ) if( q == p ) return true;
    return false;
}

int LiveGraphPump::procMemberOf_( const audio::twPluginSlotProcessor *p ) const
{
    if( !p ) return -1;
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        const JoinMember &m = jm_[i];
        if( !m.live() || memberTaken_( i, p ) ) continue;
        for( const audio::twPluginSlotProcessor *q : m.join->processors() )
            if( q == p ) return (int)i;
    }
    return -1;
}

int LiveGraphPump::rechaseMemberOf_( const audio::twPluginSlotProcessor *p ) const
{
    if( !p ) return -1;
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        const JoinMember &m = jm_[i];
        if( !m.live() ) continue;
        const std::vector<twLiveJoin::Rechase> &rc = m.join->rechases();
        for( std::size_t e = 0; e < rc.size(); ++e )
            if( rc[e].proc.get() == p && !( e < m.rechTaken.size() && m.rechTaken[e] ) ) return (int)i;
    }
    return -1;
}

int LiveGraphPump::joinStateForTest() const
{
    bool anyLive = false;
    for( const JoinMember &m : jm_ ) if( m.live() ) anyLive = true;
    bool any = false, running = false, allCancelled = true;
    for( const JoinMember &m : jm_ ) {
        if( !m.join || ( anyLive && m.done ) ) continue;
        any = true;
        const twLiveJoin::State s = m.join->state();
        if( s == twLiveJoin::State::Pending || s == twLiveJoin::State::Running ) running = true;
        if( s != twLiveJoin::State::Cancelled ) allCancelled = false;
    }
    if( !any ) return 0;
    if( running ) return 1;
    return allCancelled ? 3 : 2;
}

int LiveGraphPump::joinMembersForTest() const
{
    int n = 0;
    for( const JoinMember &m : jm_ ) if( m.live() ) ++n;
    return n;
}

std::uint64_t LiveGraphPump::joinMaxClaimLagSteps() const
{
    return joinClaimLagDone_.load( std::memory_order_relaxed );
}

std::uint64_t LiveGraphPump::joinClaimsForTest() const
{
    return joinClaimsDone_.load( std::memory_order_relaxed ) + ( jjob_ ? jjob_->claims() : 0u );
}

std::uint64_t LiveGraphPump::joinStartForgetsForTest() const
{
    std::uint64_t n = joinStartForgetsDone_.load( std::memory_order_relaxed );
    for( const JoinMember &m : jm_ ) if( m.join ) n += m.join->startForgets();
    return n;
}

// QBX-460 (playback inv. 29; the author's `live-heavy-chase-off-critical-
// path`): WHICH ARRIVING TRACKS THE JOIN WORKER TAKES, at a kept reposition
// while playing (applyReposition(), the call that adopts the plan). A track is
// the join's when it ARRIVED - none of its processors was rendered by this
// pump under the plan before (renderedBefore(), the arrival test of inv. 24)
// - and it pulls no input (a device stream is the pump's alone, and the
// worker never pulls one), is not the output, not the tail's, and every live
// child of it is the join's too (the worker renders whole subtrees: no track
// is ever summed from both threads' scratch). Of those, a ROOT - one whose
// parent is not the join's - is taken only when something under it is a
// GENERATOR (what has a chase to make), and only when its parent is the
// pump's (QBX-501: a new child under a track a member renders stays on the
// pump, QBX-492); the rest stay on the pump's path. No worker (a synchronous
// harness without setJoinStepForTest()): no join.
//
// QBX-501 (plan 61 M3, §3.5; inv. 29 as amended): A SECOND ARRIVAL JOINS THE
// RUNNING JOIN. Each call builds a NEW MEMBER with this plan; while a job
// runs (a member not cancelled), it is HANDED IN through the job's slot and
// the job re-posted (the worker may have let it go: every member finished),
// else a new job is posted with it. A member still unclaimed in the slot is
// taken back first and COMBINED: its tracks and re-chases are carried into
// this one (if the worker claimed it meanwhile, this one is handed in on its
// own). A member CANCELLED while its worker may still be inside a block of
// its tracks (they stay masked, the job's) is TAKEN OVER (A6 (ii)): its
// tracks that qualify join this member as fresh arrivals - the pump asks
// them nothing (no isGenerator(), channelCount(), forgetContinuity(), fade-
// out render: what it needs is the cancelled member's own lists, Known) and
// the worker forgets their continuity at this member's first step. Fills the
// member, rs_.joinMask / joinOf_, posts or hands in; true when it did.
bool LiveGraphPump::decideJoin( const twLivePlan &plan, offset_t want )
{
    if( !( joinWorker_.running() || joinStepForTest_ ) ) return false;
    const std::size_t n = plan.tracks.size();
    if( rs_.joinMask.size() != n || joinTmp_.size() != n || joinOf_.size() != n ||
        held_.get() != &plan )
        return false;
    int mi = -1;
    for( std::size_t i = 0; i < kJoinMembers; ++i )
        if( !jm_[i].join ) { mi = (int)i; break; }
    if( mi < 0 ) return false;   // every member in use: the pump chases, as before M3
    bool runningJob = false;
    for( const JoinMember &x : jm_ ) if( x.live() && !x.cancelled ) runningJob = true;
    if( !jjob_ ) runningJob = false;
    if( runningJob && jjob_->full() ) return false;   // the job holds kMaxMembers: the pump chases
    // THE SLOT FULL: the unclaimed member is taken back, to be combined.
    int combine = -1;
    std::unique_ptr<twLiveJob::HandIn> back;
    if( runningJob && jjob_->slotFull() ) {
        back = jjob_->reclaim();
        if( back )
            for( std::size_t i = 0; i < kJoinMembers; ++i )
                if( jm_[i].live() && jm_[i].join == back->member ) { combine = (int)i; break; }
        if( back && combine < 0 ) back.reset();   // (not one of ours: let it go)
    }
    auto putBack = [&] {
        if( back ) (void)jjob_->handIn( back->member, back->plan );
        back.reset();
    };
    // The members this one may carry tracks from: the cancelled ones, and the
    // one taken back. What the pump knows of their processors (Known).
    std::array<char, kJoinMembers> from{};
    std::vector<twLiveJoin::Known> known;
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        const JoinMember &x = jm_[i];
        if( !x.live() || !( x.cancelled || (int)i == combine ) ) continue;
        // A member whose parts a tail took or a plan dropped is not carried.
        bool parted = false;
        for( char o : x.rootOwner ) if( o != 0 ) parted = true;
        for( char o : x.rechaseOwner ) if( o != 0 ) parted = true;
        if( parted && (int)i != combine ) continue;
        if( parted ) { putBack(); return false; }   // the slot is full again: the pump chases
        from[i] = 1;
        std::vector<twLiveJoin::Known> k;
        x.join->knownProcs( k );
        known.insert( known.end(), k.begin(), k.end() );
    }
    auto knownOf = [&]( const audio::twPluginSlotProcessor *p ) -> const twLiveJoin::Known * {
        for( const twLiveJoin::Known &k : known ) if( k.proc == p ) return &k;
        return nullptr;
    };
    auto carriedTrack = [&]( std::size_t ti ) {
        const int src = joinOf_[ti];
        return src >= 0 && from[(std::size_t)src] && rs_.joinMask[ti] != 0;
    };
    std::vector<char> m( n, 0 );
    // Candidates, children first (they come first in the topological vector).
    for( std::size_t ti = 0; ti < n; ++ti ) {
        joinTmp_[ti] = 0;
        if( (int)ti == plan.outputTrack ) continue;
        const twLiveTrackPlan &t = plan.tracks[ti];
        if( t.input ) continue;
        const bool carried = carriedTrack( ti );
        if( !carried && !mayRender( (int)ti, nullptr ) ) continue;
        bool any = false, before = false, gen = false;
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts ) {
            if( !sp ) continue;
            any = true;
            if( carried ) {
                // Asked of nothing but the member's lists: a processor it
                // did not have keeps the track with it.
                const twLiveJoin::Known *k = knownOf( sp.get() );
                if( !k ) before = true;
                else if( k->gen ) gen = true;
                continue;
            }
            // A processor not the pump's (a member's re-chased generator on
            // this track) or rendered before: not an arrival - and asked of
            // nothing (its lock may be a worker's).
            if( !mayRender( (int)ti, sp.get() ) || renderedBefore( sp.get() ) ) { before = true; break; }
            if( sp->isGenerator() && sp->liveOwned() ) gen = true;
        }
        if( !any || before ) continue;
        bool kids = true, heavy = gen;
        for( int c : t.liveChildren ) {
            if( c < 0 || c >= (int)ti || !m[(std::size_t)c] ) { kids = false; break; }
            if( joinTmp_[(std::size_t)c] ) heavy = true;
        }
        if( !kids ) continue;
        m[ti]        = 1;
        joinTmp_[ti] = heavy ? 1 : 0;
    }
    // Roots; a root with no generator under it is not the join's, nor
    // anything below it (parents come later, so walk down from the top);
    // nor one whose parent is not the pump's (QBX-501: a member renders it,
    // or a tail - nothing could sum this root's block into it).
    std::vector<int> roots;
    for( std::size_t r = n; r-- > 0; ) {
        if( !m[r] ) continue;
        const int par = plan.tracks[r].parent;
        const bool parentJoined = par > (int)r && par < (int)n && m[(std::size_t)par];
        if( parentJoined ) continue;
        if( !joinTmp_[r] ) { m[r] = 0; continue; }
        if( par >= 0 && par < (int)n && !mayRender( par, nullptr ) ) { m[r] = 0; continue; }
        roots.push_back( (int)r );
    }
    // Clear the subtrees of the roots refused above: a masked track whose
    // parent is not masked and is not a root.
    for( std::size_t r = n; r-- > 0; ) {
        if( !m[r] ) continue;
        const int par = plan.tracks[r].parent;
        const bool parentJoined = par > (int)r && par < (int)n && m[(std::size_t)par];
        if( !parentJoined && std::find( roots.begin(), roots.end(), (int)r ) == roots.end() ) m[r] = 0;
    }
    if( roots.empty() ) std::fill( m.begin(), m.end(), 0 );
    // QBX-482 (playback inv. 33): THE RE-CHASES. A STAYING generator - one
    // this pump rendered under the plan before, on a track it renders, not
    // the tail's nor a member's - whose mapping changed (keptMapping(): its
    // lag or feed moved) must be chased again at its new material position
    // (QBX-443); that chase goes to the worker too. Only a live-owned
    // generator: what chaseLive() would chase (an effect is forgotten and
    // starts over on the pump, which costs nothing worth moving). QBX-501:
    // one a carried member re-chases goes with its tracks (its new lag).
    std::vector<twLiveJoin::Rechase> rech;
    std::vector<std::uint32_t>       oldLag;
    std::vector<int>                 rechFrom, rechFromE;   // carried: the member and its entry
    if( plan.sampleRate > 0 )
        for( std::size_t ti = 0; ti < n; ++ti ) {
            if( !mayRender( (int)ti, nullptr ) || m[ti] ) continue;
            const twLiveTrackPlan &t = plan.tracks[ti];
            for( std::size_t k = 0; k < t.inserts.size(); ++k ) {
                const std::shared_ptr<audio::twPluginSlotProcessor> &sp = t.inserts[k];
                if( !sp ) continue;
                const int rm = rechaseMemberOf_( sp.get() );
                if( rm >= 0 ) {
                    if( !from[(std::size_t)rm] ) continue;   // a running member holds it
                    const JoinMember &src = jm_[(std::size_t)rm];
                    const std::vector<twLiveJoin::Rechase> &rc = src.join->rechases();
                    for( std::size_t e = 0; e < rc.size(); ++e ) {
                        if( rc[e].proc != sp ) continue;
                        if( e < src.rechaseOwner.size() && src.rechaseOwner[e] != 0 ) break;
                        twLiveJoin::Rechase r;
                        r.proc     = sp;
                        r.lag      = insertLag( t, k );
                        r.channels = std::max<idx_t>( t.channels, 1 );
                        r.track    = (int)ti;
                        r.slot     = (int)k;
                        r.procCh   = rc[e].procCh;
                        rech.push_back( r );
                        oldLag.push_back( 0 );
                        rechFrom.push_back( rm );
                        rechFromE.push_back( (int)e );
                        break;
                    }
                    continue;
                }
                if( !mayRender( (int)ti, sp.get() ) ) continue;
                if( !sp->isGenerator() || !sp->liveOwned() ) continue;
                if( !renderedBefore( sp.get() ) || keptMapping( plan, t, k ) ) continue;
                twLiveJoin::Rechase r;
                r.proc     = sp;
                r.lag      = insertLag( t, k );
                r.channels = std::max<idx_t>( t.channels, 1 );
                r.track    = (int)ti;
                r.slot     = (int)k;
                rech.push_back( r );
                std::uint32_t was = 0;
                for( const RenderedMapping &rm2 : renderedMap_ )
                    if( rm2.key == sp.get() ) { was = rm2.lag; break; }
                oldLag.push_back( was );
                rechFrom.push_back( -1 );
                rechFromE.push_back( -1 );
            }
        }
    // The member taken back must go whole into this one; if any of it does
    // not qualify here, it goes back into the slot and this arrival is
    // chased on the pump (counted as a combine refused: never seen).
    if( combine >= 0 ) {
        const JoinMember &cm = jm_[(std::size_t)combine];
        bool whole = true;
        for( std::size_t ti = 0; ti < n; ++ti )
            if( joinOf_[ti] == combine && rs_.joinMask[ti] && !m[ti] ) whole = false;
        std::size_t carriedE = 0;
        for( int f : rechFrom ) if( f == combine ) ++carriedE;
        if( carriedE != cm.join->rechases().size() ) whole = false;
        if( !whole ) {
            putBack();
            return false;
        }
    }
    if( roots.empty() && rech.empty() ) {
        putBack();
        return false;
    }
    // The chain pre-roll they need (inv. 24's formula, on the worker): own
    // latency + alignment delay, plus the parent's need when it is the
    // join's too; capped at 4 s and at `want`.
    std::int64_t K = 0;
    for( std::size_t r = n; r-- > 0; ) {
        preW_[r] = 0;
        if( !m[r] ) continue;
        const twLiveTrackPlan &t = plan.tracks[r];
        std::int64_t v = (std::int64_t)t.ownLatency + (std::int64_t)t.alignDelay;
        if( t.parent > (int)r && t.parent < (int)n && m[(std::size_t)t.parent] )
            v += preW_[(std::size_t)t.parent];
        preW_[r] = v;
        K = std::max( K, v );
    }
    if( plan.sampleRate > 0 )
        K = std::min<std::int64_t>( K, (std::int64_t)plan.sampleRate *
                                           audio::twPluginSlotProcessor::kMaxPreRollSeconds );
    K = std::max<std::int64_t>( 0, std::min<std::int64_t>( K, (std::int64_t)want ) );
    // Their first render on the worker is their reposition: the pump
    // forgets its own arrivals here; a carried track's processors are
    // forgotten by the worker, at the member's first step.
    std::vector<audio::twPluginSlotProcessor *> forget;
    for( std::size_t ti = 0; ti < n; ++ti ) {
        if( !m[ti] ) continue;
        const bool carried = carriedTrack( ti );
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts ) {
            if( !sp ) continue;
            if( carried ) forget.push_back( sp.get() );
            else          sp->forgetContinuity();
        }
    }
    // QBX-482: THE FADE-OUT. What each re-chased generator was sounding is
    // its run's continuation at the OLD lag; its first rechaseFadeN frames
    // are rendered here (a continuation, no chase: plugins inv. 76), and the
    // block at `want` fades them out if the worker is not done by then. Then
    // its continuity is forgotten: its first render on the worker is its
    // reposition at the new lag, even where the slot's own rule would take
    // the move for a catch-up (inv. 17 as amended by QBX-449). QBX-501: a
    // carried one keeps the fade-out its member rendered when that one was
    // not played yet (the member taken back), else none (a cancelled one's
    // generator is silent since its cancel), and the worker forgets it.
    JoinMember M;
    const std::uint32_t F = plan.fadeFrames;
    M.rechaseWidest = 1;
    for( const twLiveJoin::Rechase &r : rech ) {
        M.rechaseWidest = std::max<std::size_t>( M.rechaseWidest, (std::size_t)r.channels );
        const idx_t pc = r.procCh > 0 ? r.procCh : r.proc->channelCount();
        M.rechaseWidest = std::max<std::size_t>( M.rechaseWidest, (std::size_t)std::max<idx_t>( pc, 1 ) );
    }
    const std::size_t B = (std::size_t)std::max<length_t>( plan.blockFrames, 1 );
    M.rechaseFadeN = (length_t)std::min<std::size_t>( (std::size_t)F, B );
    M.rechaseScratch.assign( rech.size() * M.rechaseWidest * B, 0.0f );
    M.rechaseFadeOut.assign( rech.size() * M.rechaseWidest * (std::size_t)M.rechaseFadeN, 0.0f );
    M.rechaseFadeOk.assign( rech.size(), 0 );
    M.rechaseRamp.assign( rech.size(), 0 );
    const std::size_t substBase = rs_.subst.size();
    std::vector<twLiveRenderState::InsertSubst> subst( rech.size(), twLiveRenderState::InsertSubst{} );
    {
        std::vector<sample_t *> ptrs( M.rechaseWidest, nullptr );
        for( std::size_t e = 0; e < rech.size(); ++e ) {
            twLiveJoin::Rechase &r = rech[e];
            float *base = M.rechaseFadeOut.data() + e * M.rechaseWidest * (std::size_t)M.rechaseFadeN;
            if( rechFrom[e] < 0 ) {
                if( M.rechaseFadeN > 0 ) {
                    for( std::size_t c = 0; c < M.rechaseWidest; ++c )
                        ptrs[c] = base + c * (std::size_t)M.rechaseFadeN;
                    M.rechaseFadeOk[e] = r.proc->renderLiveFadeOut( ptrs.data(), M.rechaseFadeN, want,
                                                                    plan.sampleRate, oldLag[e] ) ? 1 : 0;
                }
                r.proc->forgetContinuity();
            } else {
                const JoinMember &src = jm_[(std::size_t)rechFrom[e]];
                const std::size_t se = (std::size_t)rechFromE[e];
                if( rechFrom[e] == combine && !src.rechaseFadedOut && se < src.rechaseFadeOk.size() &&
                    src.rechaseFadeOk[se] && src.rechaseFadeN == M.rechaseFadeN && M.rechaseFadeN > 0 ) {
                    const float *sb = src.rechaseFadeOut.data() +
                                      se * src.rechaseWidest * (std::size_t)src.rechaseFadeN;
                    for( std::size_t c = 0; c < std::min( src.rechaseWidest, M.rechaseWidest ); ++c )
                        std::copy( sb + c * (std::size_t)M.rechaseFadeN,
                                   sb + ( c + 1 ) * (std::size_t)M.rechaseFadeN,
                                   base + c * (std::size_t)M.rechaseFadeN );
                    M.rechaseFadeOk[e] = 1;
                }
                forget.push_back( r.proc.get() );
            }
            twLiveRenderState::InsertSubst &sub = subst[e];
            sub.track    = r.track;
            sub.slot     = r.slot;
            sub.blk      = nullptr;
            sub.stride   = B;
            sub.render   = false;
            sub.rampDone = F;
            sub.rampN    = F;
        }
    }
    // What is carried leaves its member: its tracks (and their processors)
    // and re-chases are taken (its release skips them; its subst entry
    // stops), and the member taken back goes.
    std::uint64_t takenTracks = 0;
    for( std::size_t ti = 0; ti < n; ++ti ) {
        if( !m[ti] || !carriedTrack( ti ) ) continue;
        JoinMember &src = jm_[(std::size_t)joinOf_[ti]];
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
            if( sp ) src.taken.push_back( sp.get() );
        if( !src.cancelled ) continue;
        ++takenTracks;
    }
    for( std::size_t e = 0; e < rech.size(); ++e ) {
        if( rechFrom[e] < 0 ) continue;
        JoinMember &src = jm_[(std::size_t)rechFrom[e]];
        const std::size_t se = (std::size_t)rechFromE[e];
        if( src.rechTaken.size() < src.join->rechases().size() )
            src.rechTaken.resize( src.join->rechases().size(), 0 );
        src.rechTaken[se] = 1;
        if( src.substBase + se < rs_.subst.size() ) {
            rs_.subst[src.substBase + se].track = -1;
            rs_.subst[src.substBase + se].slot  = -1;
        }
        if( src.cancelled ) ++takenTracks;
    }
    rechases_.fetch_add( (std::uint64_t)rech.size(), std::memory_order_relaxed );
    std::reverse( roots.begin(), roots.end() );
    M.join = std::make_shared<twLiveJoin>( plan, m, roots, want - (offset_t)K, want, rs_,
                                           &preRolls_, &preRollTracks_, &preRollFrames_,
                                           &preRollReruns_, rech, /*pending=*/true,
                                           known.empty() ? nullptr : &known, std::move( forget ) );
    M.plan      = held_;
    M.done      = false;
    M.cancelled = false;
    M.rechaseOwner.assign( rech.size(), 0 );   // QBX-488: every part the pump's to start with
    M.rechaseTailTrack.assign( rech.size(), -1 );
    M.rechaseTailSlot.assign( rech.size(), -1 );
    M.rootOwner.assign( roots.size(), 0 );
    M.rootTailTrack.assign( roots.size(), -1 );
    M.rootsHeld = roots;
    idx_t widest = 1;
    for( int r : roots ) widest = std::max( widest, plan.tracks[(std::size_t)r].channels );
    joinScratchStride_ = (std::size_t)std::max<length_t>( plan.blockFrames, 1 );
    M.scratch.assign( roots.size() * (std::size_t)widest * joinScratchStride_, 0.0f );
    M.rootFade.assign( roots.size(), 0 );
    M.substBase = substBase;
    rs_.joinStride = joinScratchStride_;
    rs_.subst.insert( rs_.subst.end(), subst.begin(), subst.end() );
    if( combine >= 0 ) {
        // Its masks are this member's from here (below); the rest of it goes.
        JoinMember &cm = jm_[(std::size_t)combine];
        retirePlan( std::move( cm.plan ) );
        cm = JoinMember{};
        back.reset();
        joinCombines_.fetch_add( 1, std::memory_order_relaxed );
        joinHandIns_.fetch_sub( 1, std::memory_order_relaxed );   // it is this member's hand-in now
    }
    jm_[(std::size_t)mi] = std::move( M );
    JoinMember &J = jm_[(std::size_t)mi];
    for( std::size_t ti = 0; ti < n; ++ti )
        if( m[ti] ) {
            rs_.joinMask[ti] = 1;
            joinOf_[ti]      = mi;
            joinMapHeld_[ti] = (int)ti;
        }
    if( takenTracks ) joinTakeOvers_.fetch_add( takenTracks, std::memory_order_relaxed );
    // QBX-499 (plan 61 M1): Pump -> Job (or Job(old) -> Job(new) for what
    // is carried), mirrored before the hand-in (the post is the release the
    // worker acquires) and after the pump's own last calls on the member's
    // processors above (the forget, the fade-out).
    ownersPostJoin_( (std::size_t)mi, m, J.join->rechases() );
    if( runningJob ) {
        // HANDED IN: the slot is empty here (taken back above, or claimed).
        if( jjob_->handIn( J.join, held_ ) ) joinHandIns_.fetch_add( 1, std::memory_order_relaxed );
        joinWorker_.post( jjob_, held_ );   // re-posted: the worker may have let it go
    } else {
        if( jjob_ ) {
            joinClaimsDone_.fetch_add( jjob_->claims(), std::memory_order_relaxed );
            std::uint64_t mx = joinClaimLagDone_.load( std::memory_order_relaxed );
            joinClaimLagDone_.store( std::max( mx, jjob_->maxClaimLagSteps() ), std::memory_order_relaxed );
        }
        jjob_ = std::make_shared<twLiveJob>();
        (void)jjob_->handIn( J.join, held_ );
        joinWorker_.post( jjob_, held_ );
        joinJobs_.fetch_add( 1, std::memory_order_relaxed );
    }
    if( !roots.empty() ) joins_.fetch_add( 1, std::memory_order_relaxed );
    TW_LOGI( "playback", "[live] join: %zu arriving track(s) and %zu re-chased staying "
             "generator(s) handed to the join worker at %lld (chain pre-roll %lld)%s%s; the pump "
             "renders none of them until it hands them back",
             roots.size(), rech.size(), (long long)want, (long long)K,
             runningJob ? ", a member of the running job" : "",
             takenTracks ? ", taking over a cancelled member's tracks" : "" );
    return true;
}

// QBX-460: A JOIN IN FLIGHT ACROSS A PLAN ADOPTION. Sizes the per-track join
// state for the adopted plan; a member handed back (or cancelled and
// returned) is released here, on adoption. A live one keeps rendering ITS
// plan on the worker, and the new plan's tracks are mapped onto it by their
// first insert (the same processor): every member track must be there, with
// the same inserts and lags, no input, not the tail's, its live children the
// member's too, and the roots' parents the pump's - a republish of the same
// arrival (a fader move, another member's arm). Anything else cancels THAT
// member (QBX-501: the others go on). A cancelled member's tracks STAY
// MASKED, the job's, until its worker lets go (maskCancelled_()): every
// track of the new plan that holds one of its processors - so the pump never
// asks a lock of a processor the worker may be inside (the state plan 61 M2
// left open: inv. 40's NOT COVERED, decided here).
void LiveGraphPump::adoptJoin()
{
    const std::size_t n = held_ ? held_->tracks.size() : 0u;
    rs_.joinMask.assign( n, 0 );
    rs_.joinBlk.assign( n, nullptr );
    rs_.joinStride = joinScratchStride_;
    joinOf_.assign( n, -1 );
    joinMapHeld_.assign( n, -1 );
    joinPostFade_.assign( n, held_ ? held_->fadeFrames : 0u );
    joinTmp_.assign( n, 0 );
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        JoinMember &m = jm_[i];
        if( !m.join || !m.done ) continue;
        foldJoinStats_( i );
        retirePlan( std::move( m.plan ) );   // QBX-493
        m = JoinMember{};
    }
    // QBX-482: the live members' re-chase entries, each member's run of
    // rs_.subst carried (a fade-in still owed by a member handed back is
    // dropped, as joinPostFade_'s).
    {
        std::vector<twLiveRenderState::InsertSubst> ns;
        for( JoinMember &m : jm_ ) {
            if( !m.live() ) continue;
            const std::size_t len = m.join->rechases().size();
            const std::size_t base = ns.size();
            for( std::size_t e = 0; e < len; ++e )
                ns.push_back( m.substBase + e < rs_.subst.size() ? rs_.subst[m.substBase + e]
                                                                 : twLiveRenderState::InsertSubst{} );
            m.substBase = base;
        }
        rs_.subst.swap( ns );
    }
    if( !held_ || !joinLive_() ) return;
    // QBX-488: the tail this plan carries may take part of ONE member (the
    // tail holds one job: twLiveTail::attachJoin()). Parts claimed for a tail
    // that has not been handed them yet are decided afresh.
    const twLiveTail *tailNow = held_->tail.get();
    bool attached = false;
    int  claimer  = -1;
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        const JoinMember &m = jm_[i];
        if( !m.live() || !m.tailJoinOf ) continue;
        attached = true;
        if( m.tailJoinOf.get() == tailNow ) claimer = (int)i;
    }
    if( !attached )
        for( JoinMember &m : jm_ ) {
            if( !m.live() ) continue;
            for( char &o : m.rechaseOwner ) if( o == 1 ) o = 0;
            for( char &o : m.rootOwner )    if( o == 1 ) o = 0;
        }
    const bool tailFree = tailNow && !attached && tailNow->state() == twLiveTail::State::Pending;
    // The running members first, then the cancelled ones (theirs is what is
    // left).
    for( int pass = 0; pass < 2; ++pass )
        for( std::size_t i = 0; i < kJoinMembers; ++i ) {
            const JoinMember &m = jm_[i];
            if( !m.live() || m.cancelled != ( pass == 1 ) ) continue;
            adoptMember_( i, claimer, tailFree );
        }
}

void LiveGraphPump::maskCancelled_( std::size_t i )
{
    JoinMember &M = jm_[i];
    const twLivePlan &plan = *held_;
    const std::size_t n = plan.tracks.size();
    const std::vector<const audio::twPluginSlotProcessor *> &procs = M.join->processors();
    for( std::size_t ti = 0; ti < n; ++ti ) {
        if( !cancelledMaskable_( plan, ti ) || plan.isTailMember( (int)ti ) ) continue;
        if( rs_.joinMask[ti] && joinOf_[ti] != (int)i ) continue;
        bool holds = false;
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
            if( sp && !memberTaken_( i, sp.get() ) &&
                std::find( procs.begin(), procs.end(), sp.get() ) != procs.end() )
                holds = true;
        if( !holds ) continue;
        rs_.joinMask[ti] = 1;
        joinOf_[ti]      = (int)i;
        joinMapHeld_[ti] = -1;
    }
    // Its re-chased generators: substituted (silent) where the pump renders
    // their tracks, while it holds them.
    const std::vector<twLiveJoin::Rechase> &rc = M.join->rechases();
    for( std::size_t e = 0; e < rc.size(); ++e ) {
        if( M.substBase + e >= rs_.subst.size() ) break;
        twLiveRenderState::InsertSubst &sub = rs_.subst[M.substBase + e];
        sub.track = -1;
        sub.slot  = -1;
        if( ( e < M.rechTaken.size() && M.rechTaken[e] ) ||
            ( e < M.rechaseOwner.size() && M.rechaseOwner[e] != 0 ) )
            continue;
        for( std::size_t ti = 0; ti < n && sub.track < 0; ++ti ) {
            if( plan.isTailMember( (int)ti ) ) continue;   // departing: the tail's, not the pump's
            const twLiveTrackPlan &t = plan.tracks[ti];
            for( std::size_t k = 0; k < t.inserts.size(); ++k )
                if( t.inserts[k].get() == rc[e].proc.get() ) {
                    sub.track  = (int)ti;
                    sub.slot   = (int)k;
                    sub.render = false;
                    sub.blk    = nullptr;
                    break;
                }
        }
    }
}

// QBX-546 (playback inv. 29, plan 61 O1/O2): A CANCELLED MEMBER KEEPS ITS
// PROCESSORS UNTIL ITS WORKER LETS GO. maskCancelled_() gives the member
// every track of a new plan that holds one of them - but not the output
// track (masking it would silence the whole lane) nor a departing one (the
// tail's hand-off waits for the worker itself, decideTail()). A plan that
// puts such a processor on the output track (move-plugin of an arriving
// track's effect onto the master lane, inside the seek-cancelled member's
// last block) would have the pump render it beside the worker: such a
// plan's ADOPTION WAITS, and the kept reposition published with it waits
// too. The pump keeps rendering the plan it holds (where the member's tracks
// stay masked, silent) and adopts the new one at the first wake after the
// worker has let go, as it would have adopted it at once: the member masked
// there, then released by joinBlockAt() in the same wake, or its tracks
// taken over by the kept reposition's arrival (joinTakeOvers()). Bounded by
// the worker's one block; counted once per plan (joinAdoptWaits()).
bool LiveGraphPump::cancelledOnPumpTrack_( std::size_t i, const twLivePlan &plan ) const
{
    const JoinMember &M = jm_[i];
    if( !M.live() || !M.cancelled ) return false;
    const std::vector<const audio::twPluginSlotProcessor *> &procs = M.join->processors();
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( cancelledMaskable_( plan, ti ) || plan.isTailMember( (int)ti ) ) continue;
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts )
            if( sp && !memberTaken_( i, sp.get() ) &&
                std::find( procs.begin(), procs.end(), sp.get() ) != procs.end() )
                return true;
    }
    return false;
}

bool LiveGraphPump::adoptionWaits_( std::uint64_t gen )
{
    // The published plan, read once per generation (the plan mutex stays off
    // the hot path while a plan waits); one that waited and was superseded
    // is retired, never freed here.
    if( !adoptWaitPlan_ || adoptWaitGen_ != gen ) {
        retirePlan( std::move( adoptWaitPlan_ ) );
        {
            std::lock_guard<std::mutex> lock( planMutex_ );
            adoptWaitPlan_ = plan_;
        }
        adoptWaitGen_     = gen;
        adoptWaitCounted_ = false;
    }
    if( !held_ || !adoptWaitPlan_ || !joinLive_() ) return false;
    bool wait = false;
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        if( !cancelledOnPumpTrack_( i, *adoptWaitPlan_ ) ) continue;
        // Its worker let go: the plan is adopted as any other (the member
        // masked there, a kept reposition's arrival may take its tracks
        // over), and the member is released by joinBlockAt() in this wake.
        if( jm_[i].join->idle() ) continue;
        wait = true;
    }
    if( wait && !adoptWaitCounted_ ) {
        adoptWaitCounted_ = true;
        joinAdoptWaits_.fetch_add( 1, std::memory_order_relaxed );
        TW_LOGD( "playback", "[live] join: a plan puts a cancelled member's processor on the "
                 "output track; its adoption waits until the join worker lets go" );
    }
    return wait;
}

void LiveGraphPump::adoptMember_( std::size_t i, int &tailClaimer, bool tailFree )
{
    JoinMember &M = jm_[i];
    if( M.cancelled ) {
        maskCancelled_( i );
        return;
    }
    const std::size_t n = held_->tracks.size();
    const twLivePlan &jp = *M.plan;
    twLiveJoin &J = *M.join;
    const std::vector<char> &jmask = J.mask();
    auto firstInsert = []( const twLiveTrackPlan &t ) -> const audio::twPluginSlotProcessor * {
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts )
            if( sp ) return sp.get();
        return nullptr;
    };
    bool ok = held_->transport.playing;
    // QBX-492: the arriving generators' moved lags, applied once the whole
    // plan maps onto the member; and whether it adds a live child under one
    // of the member's tracks.
    arrMoves_.clear();
    bool newKids = false;
    // QBX-488 (playback inv. 36): A PLAN MAY TAKE PART OF THE JOB AWAY
    // WITHOUT ENDING IT. The tail this plan carries may PLAY a part whose
    // track departs (the author's `disarm-mid-rechase-hands-join-buffer-to-
    // tail`): it takes it at its hand-off, while it is still Pending, or has
    // it already (a republish of the same tail plan). The member's plan must
    // not itself hold a tail (the tail would hold that plan: a cycle).
    // QBX-501: one member's parts only - the first to claim it this adoption
    // (tailClaimer), or the one it holds; another member's departing part is
    // DROPPED, as under a tail already handed off (inv. 36 (c)).
    const twLiveTail *tailNow = held_->tail.get();
    const bool tailTakesMore = tailFree && !jp.tail && ( tailClaimer < 0 || tailClaimer == (int)i );
    const bool tailHas       = M.tailJoinOf && M.tailJoinOf.get() == tailNow;
    // The member's tracks on the new plan, by their first insert (the same
    // processor); a processor of the member on another track ends it.
    std::vector<int> heldOf( jp.tracks.size(), -1 );
    for( std::size_t ti = 0; ti < n; ++ti ) {
        const twLiveTrackPlan &t = held_->tracks[ti];
        const audio::twPluginSlotProcessor *p = firstInsert( t );
        if( !p ) continue;
        int match = -1;
        for( std::size_t j = 0; j < jp.tracks.size() && j < jmask.size(); ++j )
            if( jmask[j] && firstInsert( jp.tracks[j] ) == p ) { match = (int)j; break; }
        if( match < 0 ) {
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts )
                for( const audio::twPluginSlotProcessor *q : J.processors() )
                    if( sp && sp.get() == q && !memberTaken_( i, q ) ) ok = false;
            continue;
        }
        heldOf[(std::size_t)match] = (int)ti;
    }
    // Each ROOT of the member with everything under it, as a whole:
    //   - all on the pump's tracks: the pump's, as before;
    //   - all DEPARTING with a tail that may take them: the tail's (an
    //     arrival that departs while it is still arriving: the tail plays
    //     the member's block for it and renders it from the frontier on);
    //   - none of it left in the plan: DROPPED - an arrival that left without
    //     a tail (a child of a member that stays: its owner is the freeze
    //     path again); the worker renders it no more and goes on with the rest;
    //   - anything else ends the member.
    // A part the tail took stays the tail's while that tail is the plan's;
    // a plan without it (the pump cancels that tail, which drops its parts
    // from the member) leaves it dropped.
    auto rootOf = [&]( int j ) {
        while( j >= 0 && (std::size_t)j < jp.tracks.size() ) {
            const int par = jp.tracks[(std::size_t)j].parent;
            if( par <= j || (std::size_t)par >= jmask.size() || !jmask[(std::size_t)par] ) break;
            j = par;
        }
        return j;
    };
    const std::vector<int> &jroots = J.roots();
    if( M.rootOwner.size() != jroots.size() ) {
        M.rootOwner.assign( jroots.size(), 0 );
        M.rootTailTrack.assign( jroots.size(), -1 );
    }
    M.rootsHeld.assign( jroots.size(), -1 );
    bool claimed = false;
    auto dropRoot = [&]( std::size_t r ) {
        M.rootOwner[r] = 2;
        for( std::size_t j = 0; j < jmask.size(); ++j )
            if( jmask[j] && rootOf( (int)j ) == jroots[r] ) J.dropTrack( j );
        joinDrops_.fetch_add( 1, std::memory_order_relaxed );
    };
    for( std::size_t r = 0; r < jroots.size() && ok; ++r ) {
        if( M.rootOwner[r] == 2 ) continue;
        if( M.rootOwner[r] == 1 ) {
            if( !tailHas ) dropRoot( r );
            continue;
        }
        std::size_t size = 0, present = 0, masked = 0;
        for( std::size_t j = 0; j < jmask.size(); ++j ) {
            if( !jmask[j] || rootOf( (int)j ) != jroots[r] ) continue;
            ++size;
            if( heldOf[j] < 0 ) continue;
            ++present;
            if( held_->isTailMember( heldOf[j] ) ) ++masked;
        }
        if( present == 0 ) {
            dropRoot( r );
            TW_LOGI( "playback", "[live] join: an arriving track left the plan while the worker "
                     "chased it; dropped from the job, which goes on" );
            continue;
        }
        const bool toTail = present == size && masked == size && tailTakesMore;
        // QBX-490: a whole subtree departing under a tail that cannot take it
        // (already handed off: a tail takes no members once it runs; QBX-501:
        // or holding another member's part) is no one's to render any more:
        // DROPPED, as one that left the plan.
        if( present == size && masked == size && !toTail ) {
            dropRoot( r );
            TW_LOGI( "playback", "[live] join: an arriving track departs under a tail already "
                     "handed off (or holding another member's part); dropped from the job, "
                     "which goes on" );
            continue;
        }
        if( present != size || ( masked != 0 && !toTail ) ) { ok = false; break; }
        for( std::size_t j = 0; j < jmask.size() && ok; ++j ) {
            if( !jmask[j] || rootOf( (int)j ) != jroots[r] ) continue;
            const int hi = heldOf[j];
            const twLiveTrackPlan &t = held_->tracks[(std::size_t)hi];
            const twLiveTrackPlan &o = jp.tracks[j];
            if( t.inserts.size() != o.inserts.size() || t.input || t.channels != o.channels ||
                hi == held_->outputTrack )
                ok = false;
            if( rs_.joinMask[(std::size_t)hi] && joinOf_[(std::size_t)hi] != (int)i ) ok = false;
            // QBX-492 (playback inv. 29 as amended): a MOVED LAG no longer
            // ends the member. An arriving generator's is retargeted on the
            // worker (held, its difference played from its history: no
            // second chase); an effect's lag is where its automation reads,
            // and the worker keeps the member plan's until the hand-back,
            // where the slot's own continuity rule takes the new one.
            for( std::size_t k = 0; ok && k < t.inserts.size(); ++k ) {
                if( t.inserts[k] != o.inserts[k] ) { ok = false; break; }
                const std::uint32_t lag = insertLag( t, k );
                const int a = J.arrivalIndex( t.inserts[k].get() );
                if( a >= 0 && lag != J.arrivalLag( (std::size_t)a ) )
                    arrMoves_.push_back( { a, lag } );
            }
            // QBX-492: a live child the member does not hold (a member armed
            // below an arriving folder while it arrives) is the PUMP's: it
            // renders it (plan 61 §3.5: a new child under an arriving track
            // stays on the pump) and nothing sums it until the hand-back,
            // where its parent - the pump's from there - fades it in. Not one
            // of the member's tracks or processors (those end it, above).
            for( int c : t.liveChildren ) {
                bool in = false, job = false;
                for( std::size_t q = 0; q < jmask.size(); ++q ) {
                    if( jmask[q] && heldOf[q] == c && rootOf( (int)q ) == jroots[r] ) in = true;
                    if( jmask[q] && heldOf[q] == c ) job = true;
                }
                if( in ) continue;
                if( job || c < 0 || (std::size_t)c >= n || held_->isTailMember( c ) ) { ok = false; continue; }
                newKids = true;
            }
            if( !toTail ) {
                rs_.joinMask[(std::size_t)hi] = 1;
                joinOf_[(std::size_t)hi]      = (int)i;
                joinMapHeld_[(std::size_t)hi] = (int)j;
            }
        }
        if( !ok ) break;
        const int hr = heldOf[(std::size_t)jroots[r]];
        if( toTail ) {
            M.rootOwner[r]     = 1;
            M.rootTailTrack[r] = hr;
            claimed            = true;
        } else {
            M.rootsHeld[r] = hr;
            const int par = held_->tracks[(std::size_t)hr].parent;
            if( par >= 0 && par < (int)n && rs_.joinMask[(std::size_t)par] ) ok = false;
        }
    }
    // QBX-482: each re-chased generator on the new plan - the same
    // processor, on a track of the same width that the pump renders (not the
    // tail's, not a member's), at the same lag. QBX-488: at a SMALLER lag the
    // member is RETARGETED (the worker renders the generator's material
    // forward by the difference: no second chase); on a DEPARTING track of
    // the same width, with a tail that may take it, the tail plays it; gone
    // from the plan, it is dropped from the member. QBX-490: at a LARGER lag
    // it is retargeted too (the worker holds the generator's run and plays
    // the difference again from its history: no second chase), and a member
    // already Complete but not handed back is REOPENED for it; departing
    // under a tail already handed off (which takes no members), it is
    // dropped. Anything else cancels the member. On a track the pump renders
    // it is always substituted while the member holds it, so the pump never
    // renders it beside the worker.
    bool reopen = false;
    const std::vector<twLiveJoin::Rechase> &rc = J.rechases();
    if( M.rechaseOwner.size() != rc.size() ) {
        M.rechaseOwner.assign( rc.size(), 0 );
        M.rechaseTailTrack.assign( rc.size(), -1 );
        M.rechaseTailSlot.assign( rc.size(), -1 );
    }
    for( std::size_t e = 0; e < rc.size() && M.substBase + e < rs_.subst.size(); ++e ) {
        twLiveRenderState::InsertSubst &sub = rs_.subst[M.substBase + e];
        sub.track = -1;
        sub.slot  = -1;
        int ft = -1, fk = -1;
        for( std::size_t ti = 0; ti < n && ft < 0; ++ti ) {
            const twLiveTrackPlan &t = held_->tracks[ti];
            for( std::size_t k = 0; k < t.inserts.size(); ++k )
                if( t.inserts[k].get() == rc[e].proc.get() ) { ft = (int)ti; fk = (int)k; break; }
        }
        const bool departs = ft >= 0 && held_->isTailMember( ft );
        if( ft >= 0 && !departs ) {
            sub.track = ft;
            sub.slot  = fk;
        }
        if( !ok ) continue;
        if( M.rechaseOwner[e] == 1 && !tailHas ) M.rechaseOwner[e] = 2;   // its tail went
        if( M.rechaseOwner[e] != 0 ) {
            // The tail's (it renders it with its own plan) or dropped -
            // unless it came back to a track the pump renders.
            if( ft >= 0 && !departs ) ok = false;
            continue;
        }
        if( ft < 0 || ( departs && !tailTakesMore ) ) {
            M.rechaseOwner[e] = 2;
            J.dropRechase( e );
            joinDrops_.fetch_add( 1, std::memory_order_relaxed );
            if( ft >= 0 )
                TW_LOGI( "playback", "[live] re-chase: a held generator departs under a tail already "
                         "handed off; dropped from the job, which goes on" );
            continue;
        }
        const twLiveTrackPlan &t = held_->tracks[(std::size_t)ft];
        const std::uint32_t lagNow = J.rechaseLag( e );
        const std::uint32_t lag    = insertLag( t, (std::size_t)fk );
        if( rs_.joinMask[(std::size_t)ft] || std::max<idx_t>( t.channels, 1 ) != rc[e].channels ) {
            ok = false;
            continue;
        }
        if( departs ) {
            M.rechaseOwner[e]     = 1;
            M.rechaseTailTrack[e] = ft;
            M.rechaseTailSlot[e]  = fk;
            claimed               = true;
        }
        if( lag != lagNow ) {
            J.retargetRechase( e, lag );
            joinRetargets_.fetch_add( 1, std::memory_order_relaxed );
            if( lag > lagNow ) joinGrows_.fetch_add( 1, std::memory_order_relaxed );
            if( J.state() == twLiveJoin::State::Complete ) reopen = true;
            TW_LOGI( "playback", "[live] re-chase: the adopted plan %s a held generator's lag "
                     "%u -> %u; the join worker %s (no second chase)",
                     lag < lagNow ? "shrinks" : "grows", (unsigned)lagNow, (unsigned)lag,
                     lag < lagNow ? "renders its material forward"
                                  : "holds its run and plays the difference again from its history" );
        }
    }
    if( ok && claimed ) tailClaimer = (int)i;
    // QBX-492: the arriving generators' moved lags (inv. 29 as amended).
    if( ok )
        for( const ArrMove &mv : arrMoves_ ) {
            const std::uint32_t lagNow = J.arrivalLag( (std::size_t)mv.a );
            J.retargetArrival( (std::size_t)mv.a, mv.lag );
            joinArrivalMoves_.fetch_add( 1, std::memory_order_relaxed );
            if( mv.lag > lagNow ) joinGrows_.fetch_add( 1, std::memory_order_relaxed );
            if( J.state() == twLiveJoin::State::Complete ) reopen = true;
            TW_LOGI( "playback", "[live] join: the adopted plan %s an arriving generator's lag %u -> %u; "
                     "the join worker holds it and %s (no second chase)",
                     mv.lag < lagNow ? "shrinks" : "grows", (unsigned)lagNow, (unsigned)mv.lag,
                     mv.lag < lagNow ? "renders its material forward"
                                     : "plays the difference again from its history" );
        }
    // QBX-492: a frozen input of a member track that the new plan no longer
    // has (its member armed: live from here, the pump's) stops on the
    // worker too - its frozen copy ends as at any arm.
    if( ok )
        for( std::size_t j = 0; j < jmask.size() && j < jp.tracks.size(); ++j ) {
            if( !jmask[j] || heldOf[j] < 0 ) continue;
            const twLiveTrackPlan &o = jp.tracks[j];
            const twLiveTrackPlan &t = held_->tracks[(std::size_t)heldOf[j]];
            for( std::size_t k = 0; k < o.frozenInputs.size(); ++k ) {
                bool kept = false;
                for( const auto &fi : t.frozenInputs ) if( fi == o.frozenInputs[k] ) { kept = true; break; }
                if( !kept ) J.muteFrozen( j, k );
            }
        }
    if( ok && newKids && !M.hadNewKids ) {
        M.hadNewKids = true;
        joinNewChildren_.fetch_add( 1, std::memory_order_relaxed );
        TW_LOGI( "playback", "[live] join: the adopted plan adds a live child under an arriving track; "
                 "the pump renders it and it is summed from the hand-back on" );
    }
    // QBX-490: a Complete member (the pump plays its buffer, not handed back
    // yet) whose generator moved RUNS AGAIN from its frontier: the worker
    // takes the new lag there - the JOB re-posted (QBX-501), so a worker
    // that let it go takes it again. One that gave up cannot: cancelled.
    if( ok && reopen ) {
        if( J.reopen() && jjob_ ) {
            joinWorker_.post( jjob_, M.plan );
            joinReopens_.fetch_add( 1, std::memory_order_relaxed );
            TW_LOGI( "playback", "[live] join: reopened at its frontier %lld for a moved lag",
                     (long long)J.written() );
        } else {
            ok = false;
        }
    }
    if( !ok ) {
        // Its tracks this adoption mapped so far are undone; what holds its
        // processors stays masked until the worker lets go.
        for( std::size_t ti = 0; ti < n; ++ti )
            if( joinOf_[ti] == (int)i ) {
                rs_.joinMask[ti] = 0;
                joinOf_[ti]      = -1;
                joinMapHeld_[ti] = -1;
            }
        cancelMember_( i, "the adopted plan no longer holds the arriving tracks (or the re-chased "
                          "generators) as the worker renders them" );
        maskCancelled_( i );
    }
}

// QBX-490: the finished member's worker-side counters, summed before it goes.
void LiveGraphPump::foldJoinStats_( std::size_t i )
{
    const JoinMember &m = jm_[i];
    if( !m.join ) return;
    joinRegrowsDone_.fetch_add( m.join->regrows(), std::memory_order_relaxed );
    joinHeldDone_.fetch_add( m.join->heldFrames(), std::memory_order_relaxed );
    joinMissingDone_.fetch_add( m.join->missingFrames(), std::memory_order_relaxed );
    joinStartForgetsDone_.fetch_add( m.join->startForgets(), std::memory_order_relaxed );
}

std::uint64_t LiveGraphPump::joinRegrowsForTest() const
{
    std::uint64_t v = joinRegrowsDone_.load( std::memory_order_relaxed );
    for( const JoinMember &m : jm_ ) if( m.join ) v += m.join->regrows();
    return v;
}

std::uint64_t LiveGraphPump::joinHeldFramesForTest() const
{
    std::uint64_t v = joinHeldDone_.load( std::memory_order_relaxed );
    for( const JoinMember &m : jm_ ) if( m.join ) v += m.join->heldFrames();
    return v;
}

std::uint64_t LiveGraphPump::joinMissingFramesForTest() const
{
    std::uint64_t v = joinMissingDone_.load( std::memory_order_relaxed );
    for( const JoinMember &m : jm_ ) if( m.join ) v += m.join->missingFrames();
    return v;
}

// QBX-488: does the pump still have a part of member `i` (a root or a
// re-chase it plays itself)? Not once the hand-back tail took the rest or a
// plan dropped it: then the pump waits for none of it. QBX-500 (plan 61 M2):
// does the pump play a part of the member itself - a track of the held plan
// the member owns (an arrival it hands back to the pump), or a re-chased
// generator's override on a track the pump renders? A part on a departing
// track is the tail's to play (QBX-488): the pump waits for none of it.
// Asked of the owner table (QBX-501: the member's own job id); the member's
// own bookkeeping (rootOwner, rechaseOwner) is not read.
bool LiveGraphPump::jobPartOnPump_( std::size_t i ) const
{
    if( !jm_[i].live() || !held_ ) return false;
    const twLiveOwnerEntry mine{ twLiveOwner::Join, jm_[i].job };
    const twLivePlan &plan = *held_;
    for( std::size_t ti = 0; ti < plan.tracks.size(); ++ti ) {
        if( plan.isTailMember( (int)ti ) ) continue;   // membership: the tail plays it
        if( ti < owners_.size() && owners_.track( ti ) == mine ) return true;
        if( owners_.overrides() == 0 ) continue;
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts ) {
            if( !sp ) continue;
            const int o = owners_.findOverride( sp.get() );
            if( o >= 0 && owners_.overrideEntry( (std::size_t)o ) == mine ) return true;
        }
    }
    return false;
}

// QBX-546: `p` is a processor of a live member whose worker may still render
// it: a running member, or a cancelled one not idle yet (inside its last
// block). The shadow check's two-renderer count reads it.
bool LiveGraphPump::jobMayRender_( const audio::twPluginSlotProcessor *p ) const
{
    int m = rechaseMemberOf_( p );
    if( m < 0 ) m = procMemberOf_( p );
    return m >= 0 && !jm_[(std::size_t)m].join->idle();
}

// Membership: `p` is a processor of a live member (an insert of one of its
// tracks, or a re-chased generator). Not an ownership read.
bool LiveGraphPump::isJobProcessor_( const audio::twPluginSlotProcessor *p ) const
{
    if( !p ) return false;
    return rechaseMemberOf_( p ) >= 0 || procMemberOf_( p ) >= 0;
}

// QBX-460: give member `i`'s tracks back to the pump. `forget`: a cancelled
// member - their runs are the worker's unfinished ones, so they start over at
// their next block on the pump (a reposition, as every processor's at the
// seek that cancelled it). The transport the adoption skipped is applied now
// (the worker holds no lock of theirs any more). QBX-501: what a newer
// member took over from it is that member's, never released here.
void LiveGraphPump::releaseJoin( std::size_t i, const twLivePlan &plan, bool forget )
{
    JoinMember &M = jm_[i];
    if( !M.live() ) return;
    // QBX-499 (plan 61 M1): Job -> Pump, mirrored before the pump's first
    // call on the member's processors below (the transport, the forget).
    ownersReleaseJoin_( i );
    for( std::size_t ti = 0; ti < plan.tracks.size() && ti < rs_.joinMask.size(); ++ti ) {
        if( !rs_.joinMask[ti] || joinOf_[ti] != (int)i ) continue;
        const twLiveTrackPlan &t = plan.tracks[ti];
        audio::twLiveTransport tx = plan.transport;
        if( !t.sequenced ) {
            tx.feedEnabled      = false;
            tx.holdAutomationAt = 0;
        }
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : t.inserts ) {
            if( !sp ) continue;
            sp->setLiveTransport( tx );
            if( forget ) sp->forgetContinuity();
        }
    }
    // QBX-482: the re-chased generators likewise - the transport the
    // adoption skipped, and on a cancel a fresh start (their run is the
    // worker's unfinished one) that FADES IN over the crossfade: the track
    // was faded out at `want` and has been silent since. On a hand-back the
    // pump's render continues each run; memberBlockAt_() set the fade it owes.
    const std::vector<twLiveJoin::Rechase> &rc = M.join->rechases();
    for( std::size_t e = 0; e < rc.size() && M.substBase + e < rs_.subst.size(); ++e ) {
        twLiveRenderState::InsertSubst &sub = rs_.subst[M.substBase + e];
        if( !rc[e].proc ) continue;
        // QBX-488: the tail's (it renders it from the member's frontier) or
        // dropped (the freeze path's): not the pump's to touch. QBX-501: or
        // a newer member's.
        if( ( e < M.rechaseOwner.size() && M.rechaseOwner[e] != 0 ) ||
            ( e < M.rechTaken.size() && M.rechTaken[e] ) || sub.track < 0 ) {
            sub.render = false;
            sub.blk    = nullptr;
            sub.track  = -1;
            continue;
        }
        audio::twLiveTransport tx = plan.transport;
        const bool seq = sub.track >= 0 && (std::size_t)sub.track < plan.tracks.size()
                             ? plan.tracks[(std::size_t)sub.track].sequenced
                             : true;
        if( !seq ) {
            tx.feedEnabled      = false;
            tx.holdAutomationAt = 0;
        }
        rc[e].proc->setLiveTransport( tx );
        if( forget ) {
            rc[e].proc->forgetContinuity();
            sub.rampDone = 0;
            sub.rampN    = plan.fadeFrames;
        }
        sub.render = true;
        sub.blk    = nullptr;
    }
    for( std::size_t ti = 0; ti < rs_.joinMask.size(); ++ti ) {
        if( joinOf_[ti] != (int)i ) continue;
        rs_.joinMask[ti] = 0;
        rs_.joinBlk[ti]  = nullptr;
        joinOf_[ti]      = -1;
    }
    M.done = true;
}

// QBX-501: cancel member `i` (no release: see joinBlockAt()). One still
// waiting in the job's slot is taken back first (never claimed, it is idle
// at once; a cancel with the slot full frees it).
void LiveGraphPump::cancelMember_( std::size_t i, const char *why )
{
    JoinMember &M = jm_[i];
    if( !M.live() || M.cancelled ) return;
    if( jjob_ && M.join->state() == twLiveJoin::State::Pending ) {
        std::unique_ptr<twLiveJob::HandIn> h = jjob_->reclaim();
        if( h && h->member != M.join ) (void)jjob_->handIn( h->member, h->plan );   // not this one
    }
    M.join->cancel();
    M.cancelled = true;
    joinCancels_.fetch_add( 1, std::memory_order_relaxed );
    TW_LOGI( "playback", "[live] join: cancelled (%s)", why );
}

// QBX-460: a reposition that leaves the timeline (a seek, a wrap, a transport
// edge, a request, the pump's own fall-behind) ends every member in flight:
// what the worker rendered (or is rendering) is the old timeline's. A
// member's tracks are the pump's again at once when the worker is between
// blocks - so this reposition forgets and pre-rolls them with everything
// else - or else when it lets go (joinBlockAt()), silent until then.
void LiveGraphPump::cancelJoin( const twLivePlan &plan, const char *why )
{
    for( std::size_t i = 0; i < kJoinMembers; ++i ) {
        if( !jm_[i].live() ) continue;
        cancelMember_( i, why );
        if( jm_[i].join->idle() ) releaseJoin( i, plan, /*forget=*/true );
    }
}

// QBX-460: THE JOIN'S PART OF THE BLOCK AT `pos`, before the tracks are
// rendered - each member's on its own (QBX-501).
void LiveGraphPump::joinBlockAt( const twLivePlan &plan, offset_t pos, length_t block )
{
    if( jjob_ ) {
        // The response bound's first term, for the monitor (QBX-501).
        std::uint64_t mx = joinClaimLagDone_.load( std::memory_order_relaxed );
        const std::uint64_t now = jjob_->maxClaimLagSteps();
        if( now > mx ) joinClaimLagDone_.store( now, std::memory_order_relaxed );
    }
    if( !joinLive_() ) return;
    std::fill( rs_.joinBlk.begin(), rs_.joinBlk.end(), nullptr );
    for( twLiveRenderState::InsertSubst &sub : rs_.subst ) sub.blk = nullptr;   // QBX-482
    for( std::size_t i = 0; i < kJoinMembers; ++i )
        if( jm_[i].live() ) memberBlockAt_( i, plan, pos, block );
}

// One member's part. Pending or Running: the roots are silence (the
// arriving tracks wait) and the worker is told where the pump is. Complete:
// the roots' block comes from THIS member's buffer - faded in when the first
// one heard is past `want` (a late join; one at `want` is the pump's own
// render, sample for sample, and the arm seam's rules apply to it as before)
// - and at its frontier the member's tracks are HANDED BACK: their delay
// lines carried from the plan the worker rendered (when a republish moved
// the pump to another), the transport applied, the mask cleared - and the
// pump's render at the frontier continues each processor's run. A pump
// already past the frontier (the worker gave up, or a catch-up skipped it)
// hands back LATE: counted, and each processor's own continuity rule
// decides. Cancelled: silent until the worker lets go, then the tracks are
// the pump's, starting over.
void LiveGraphPump::memberBlockAt_( std::size_t i, const twLivePlan &plan, offset_t pos, length_t block )
{
    JoinMember &M = jm_[i];
    twLiveJoin &J = *M.join;
    const twLiveJoin::State st = J.state();
    if( M.cancelled || st == twLiveJoin::State::Cancelled ) {
        if( J.idle() ) releaseJoin( i, plan, /*forget=*/true );
        return;
    }
    const std::vector<twLiveJoin::Rechase> &rc = J.rechases();
    const std::size_t B = (std::size_t)std::max<length_t>( block, 1 );
    twLiveRenderState::InsertSubst *subs = rs_.subst.data() + M.substBase;
    const std::size_t nsub = M.substBase <= rs_.subst.size() ? rs_.subst.size() - M.substBase : 0;
    // QBX-490: a member REOPENED for a moved lag runs again while the pump
    // plays its buffer: read below its frontier (final there), never handed
    // back until it completes again.
    const bool running  = st == twLiveJoin::State::Running || st == twLiveJoin::State::Pending;
    const bool reopened = st == twLiveJoin::State::Running && J.reopened();
    if( reopened ) J.setPumpAt( pos );
    if( running && !reopened ) {
        J.setPumpAt( pos );
        // QBX-482 (playback inv. 33): THE FADE-OUT. The worker is not done at
        // `want`: each re-chased generator's old run (its continuation at the
        // old lag, rendered when the member was built) fades to nothing over
        // the crossfade, and the track is the rest of its material until the
        // worker's buffer comes in - never a cut.
        if( !rc.empty() && pos == J.want() && !M.rechaseFadedOut ) {
            M.rechaseFadedOut = true;
            bool any = false;
            const length_t Fo = M.rechaseFadeN;
            for( std::size_t e = 0; e < rc.size() && e < nsub; ++e ) {
                if( e >= M.rechaseFadeOk.size() || !M.rechaseFadeOk[e] || Fo <= 0 ) continue;
                if( e < M.rechaseOwner.size() && M.rechaseOwner[e] != 0 ) continue;   // QBX-488
                float *dst = M.rechaseScratch.data() + e * M.rechaseWidest * B;
                const float *src = M.rechaseFadeOut.data() + e * M.rechaseWidest * (std::size_t)Fo;
                std::fill( dst, dst + M.rechaseWidest * B, 0.0f );
                for( idx_t c = 0; c < rc[e].channels; ++c )
                    for( length_t k = 0; k < Fo && (std::size_t)k < B; ++k )
                        dst[(std::size_t)c * B + (std::size_t)k] =
                            src[(std::size_t)c * (std::size_t)Fo + (std::size_t)k] *
                            ( 1.0f - (float)k / (float)Fo );
                subs[e].blk    = dst;
                subs[e].stride = B;
                any = true;
            }
            if( any ) rechaseFadeOuts_.fetch_add( 1, std::memory_order_relaxed );
        }
        return;
    }
    // QBX-501: THIS member's buffer is read only once THIS member is
    // Complete (or reopened, below its frontier); a read otherwise is
    // counted (a defect the gates hold at 0).
    if( J.state() != twLiveJoin::State::Complete && !J.reopened() )
        joinEarlyReads_.fetch_add( 1, std::memory_order_relaxed );
    const offset_t     W   = J.written();
    const std::uint32_t F  = plan.fadeFrames;
    if( pos < W ) {
        bool any = false;
        for( std::size_t r = 0; r < J.roots().size() && r < M.rootsHeld.size(); ++r ) {
            const int hr = M.rootsHeld[r];
            if( hr < 0 ) continue;
            const idx_t ch = J.rootChannels( r );
            float *dst = M.scratch.data() +
                         r * ( M.scratch.size() / std::max<std::size_t>( J.roots().size(), 1 ) );
            if( !J.copyRoot( r, pos, block, dst, joinScratchStride_, /*running=*/reopened ) ) continue;
            any = true;
            if( M.first < 0 ) {
                M.first = pos;
                M.fade  = pos > J.want() && F > 0;
                noteJobLate_( J, pos - J.deadline() );   // QBX-506: first heard past its deadline
                if( M.fade ) joinFadeIns_.fetch_add( 1, std::memory_order_relaxed );
                joinSoundFrames_.fetch_add( (std::uint64_t)( pos - J.want() ),
                                            std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] join: the arriving tracks sound at %lld (%lld frames "
                         "after %lld)%s", (long long)pos, (long long)( pos - J.want() ),
                         (long long)J.want(), M.fade ? ", fading in" : "" );
            }
            if( M.fade && M.rootFade[r] < F ) {
                const std::uint32_t d0 = M.rootFade[r];
                for( idx_t c = 0; c < ch; ++c ) {
                    float *x = dst + (std::size_t)c * joinScratchStride_;
                    for( length_t k = 0; k < block && d0 + (std::uint32_t)k < F; ++k )
                        x[k] *= (float)( d0 + (std::uint32_t)k ) / (float)F;
                }
                M.rootFade[r] = (std::uint32_t)std::min<std::uint64_t>(
                    F, (std::uint64_t)d0 + (std::uint64_t)block );
            }
            rs_.joinBlk[(std::size_t)hr] = dst;
        }
        // QBX-482: the re-chased generators' block from the worker's buffer,
        // faded in when first heard past `want` (the same rule as a root's).
        for( std::size_t e = 0; e < rc.size() && e < nsub; ++e ) {
            if( e < M.rechaseOwner.size() && M.rechaseOwner[e] != 0 ) continue;   // QBX-488
            float *dst = M.rechaseScratch.data() + e * M.rechaseWidest * B;
            if( !J.copyRechase( e, pos, block, dst, B, /*running=*/reopened ) ) continue;
            any = true;
            if( M.first < 0 ) {
                M.first = pos;
                M.fade  = pos > J.want() && F > 0;
                noteJobLate_( J, pos - J.deadline() );   // QBX-506
            }
            if( !M.rechaseHeard ) {
                M.rechaseHeard = true;
                if( M.fade ) rechaseFadeIns_.fetch_add( 1, std::memory_order_relaxed );
                rechaseGapFrames_.fetch_add( (std::uint64_t)std::max<offset_t>( 0, pos - J.want() ),
                                             std::memory_order_relaxed );
                TW_LOGI( "playback", "[live] re-chase: the staying generator(s) sound again at %lld "
                         "(%lld frames after %lld)%s", (long long)pos,
                         (long long)( pos - J.want() ), (long long)J.want(),
                         M.fade ? ", fading in" : "" );
            }
            if( M.fade && e < M.rechaseRamp.size() && M.rechaseRamp[e] < F ) {
                const std::uint32_t d0 = M.rechaseRamp[e];
                for( idx_t c = 0; c < rc[e].channels; ++c ) {
                    float *x = dst + (std::size_t)c * B;
                    for( length_t k = 0; k < block && d0 + (std::uint32_t)k < F; ++k )
                        x[k] *= (float)( d0 + (std::uint32_t)k ) / (float)F;
                }
                M.rechaseRamp[e] = (std::uint32_t)std::min<std::uint64_t>(
                    F, (std::uint64_t)d0 + (std::uint64_t)block );
            }
            subs[e].blk    = dst;
            subs[e].stride = B;
        }
        if( any || pos < J.want() || reopened ) return;
        // Not in the window (cannot happen with the margin; a defensive
        // fall-through): hand back rather than stay silent.
    }
    if( reopened ) {
        // Not written yet (the wait above ran out of slack): the member's
        // parts are silent for this block - counted - and fade in again.
        joinReopenSilent_.fetch_add( 1, std::memory_order_relaxed );
        if( F > 0 ) {
            M.fade = true;
            std::fill( M.rootFade.begin(), M.rootFade.end(), 0u );
            std::fill( M.rechaseRamp.begin(), M.rechaseRamp.end(), 0u );
        }
        return;
    }
    // THE HAND-BACK.
    if( M.plan && M.plan.get() != &plan ) {
        // QBX-493: the member's lines are the worker's until it lets go; then
        // their rings move to the pump's plan (no copy) - unless a tail
        // holds this member too (it carries from the same lines), then copied.
        const bool letGo = J.idle() && !( tailLive_ && tailLive_->joinHeld() &&
                                          M.tailJoinOf.get() == tailLive_.get() );
        const twLivePlan::CarryMode mode = letGo ? twLivePlan::CarryMode::Swap
                                                 : twLivePlan::CarryMode::Copy;
        for( std::size_t k = 0; k < plan.delayLineCount(); ++k ) {
            twLivePlan::DelayLine *to = plan.delayLine( k );
            if( !to || !isJobMember( to->track ) || joinOf_[(std::size_t)to->track] != (int)i ) continue;
            const int j = joinMapHeld_[(std::size_t)to->track];
            twLivePlan::DelayLine *from = j >= 0 ? M.plan->findDelayLine( j, to->slot ) : nullptr;
            const unsigned r = twLivePlan::carryDelayLine( from, *to, plan.fadeFrames, mode );
            // QBX-493: the member's track was live in the member's plan.
            if( to->slot < 0 && j >= 0 ) countAlignCarry( r );
        }
    }
    // QBX-492: a live child a plan added under one of the member's tracks
    // (the pump rendered it, nothing summed it; its frozen copy stopped at
    // its arm) is summed from here: faded in, as an arrival first heard late.
    if( F > 0 )
        for( std::size_t ti = 0; ti < plan.tracks.size() && ti < joinPostFade_.size(); ++ti ) {
            const int par = plan.tracks[ti].parent;
            if( par >= 0 && isJobMember( par ) && joinOf_[(std::size_t)par] == (int)i &&
                !isJobMember( (int)ti ) && !plan.isTailMember( (int)ti ) )
                joinPostFade_[ti] = 0;
        }
    for( std::size_t r = 0; r < M.rootsHeld.size(); ++r ) {
        const int hr = M.rootsHeld[r];
        if( hr < 0 || (std::size_t)hr >= joinPostFade_.size() ) continue;
        if( M.first < 0 ) joinPostFade_[(std::size_t)hr] = ( pos > J.want() && F > 0 ) ? 0u : F;
        else joinPostFade_[(std::size_t)hr] = M.fade ? M.rootFade[r] : F;
    }
    bool heardNow = false;
    if( M.first < 0 ) {
        M.first = pos;
        M.fade  = pos > J.want() && F > 0;
        noteJobLate_( J, pos - J.deadline() );   // QBX-506
        heardNow = true;
        if( !J.roots().empty() ) {   // QBX-482: the arriving tracks' counters
            if( M.fade ) joinFadeIns_.fetch_add( 1, std::memory_order_relaxed );
            joinSoundFrames_.fetch_add( (std::uint64_t)std::max<offset_t>( 0, pos - J.want() ),
                                        std::memory_order_relaxed );
        }
    }
    // QBX-482: the fade-in each re-chased generator still owes, finished on
    // the pump's own render of it (its contribution only).
    bool pumpRechase = false;
    for( std::size_t e = 0; e < rc.size() && e < nsub; ++e ) {
        if( e < M.rechaseOwner.size() && M.rechaseOwner[e] != 0 ) continue;   // QBX-488
        pumpRechase = true;
        twLiveRenderState::InsertSubst &sub = subs[e];
        sub.rampN = F;
        if( !M.rechaseHeard ) sub.rampDone = ( pos > J.want() && F > 0 ) ? 0u : F;
        else sub.rampDone = M.fade && e < M.rechaseRamp.size() ? M.rechaseRamp[e] : F;
    }
    if( pumpRechase && !M.rechaseHeard ) {
        M.rechaseHeard = true;
        if( pos > J.want() && F > 0 ) rechaseFadeIns_.fetch_add( 1, std::memory_order_relaxed );
        rechaseGapFrames_.fetch_add( (std::uint64_t)std::max<offset_t>( 0, pos - J.want() ),
                                     std::memory_order_relaxed );
    }
    const bool late = pos > W || J.gaveUp();
    if( late ) {
        joinLate_.fetch_add( 1, std::memory_order_relaxed );
        // QBX-506: past its frontier, once (not again when first heard here).
        if( !heardNow ) noteJobLate_( J, pos - W );
        TW_LOGW( "playback", "[live] join: handed back LATE at %lld (the worker's frontier %lld%s); "
                 "the processors' own continuity rule decides", (long long)pos, (long long)W,
                 J.gaveUp() ? ", it gave up" : "" );
    } else {
        TW_LOGI( "playback", "[live] join: handed back at %lld; the pump renders the arriving "
                 "tracks from here", (long long)pos );
    }
    releaseJoin( i, plan, /*forget=*/false );
    joinHandBacks_.fetch_add( 1, std::memory_order_relaxed );
}

// ============================================================================
// QBX-499 (plan 61 M1; playback invs. 38-40): THE OWNER TABLE.
//
// The table mirrors (twliveowner.h); since QBX-500 (plan 61 M2, inv. 43) the
// pump decides by it alone (mayRender()). Each edge of plan 61
// §3.1's table is recorded where the pump makes it, or where it first observes
// an edge the main thread or a worker made:
//   Arm, TailHandOff, TailCancel, Leave   ownersAdopt_(), at the adoption of the
//                                         plan that names (or masks, or drops)
//                                         the track
//   JoinPost                              ownersPostJoin_(), before the post
//   JoinRelease, JoinToTail               ownersReleaseJoin_(), before the
//                                         pump's first call on the job's
//                                         processors
//   TailTake, TailGive                    restartTailOnPump(), at pumpTake()
//                                         and when the call ends (pumpRelease())
//   Claim, TakeBack                       observeTail_(), where the pump reads
//                                         the tail's state (decideTail(), an
//                                         adoption)
// and shadowCheck_() compares the table with the membership the jobs were
// built from (the tail's members, the join's tracks, processors and
// re-chases) at the end of every wake. The claim holds (seekHold_, wrapHold_) are not ownership and stay out.
// ============================================================================

namespace {
std::atomic<std::uint64_t> g_ownerShadowTotal{ 0 };
std::atomic<std::uint64_t> g_ownerIdDupTotal{ 0 };

}  // namespace

std::uint64_t LiveGraphPump::ownerShadowDisagreementsTotal()
{
    return g_ownerShadowTotal.load( std::memory_order_relaxed );
}

std::uint64_t LiveGraphPump::ownerIdentityDuplicatesTotal()
{
    return g_ownerIdDupTotal.load( std::memory_order_relaxed );
}

std::uint64_t LiveGraphPump::ownerTransfers() const
{
    std::uint64_t n = 0;
    for( std::size_t e = 0; e < (std::size_t)twLiveEdge::kCount; ++e )
        n += ownerEdges_[e].load( std::memory_order_relaxed );
    return n;
}

bool LiveGraphPump::mayRender( int track, const audio::twPluginSlotProcessor *insert,
                               twLiveOwner who ) const
{
    if( insert ) {
        const int o = owners_.findOverride( insert );
        if( o >= 0 ) return owners_.overrideEntry( (std::size_t)o ).owner == who;
    }
    if( track < 0 || (std::size_t)track >= owners_.size() ) return false;
    return owners_.track( (std::size_t)track ).owner == who;
}

bool LiveGraphPump::ownerOfForTest( const audio::twPluginSlotProcessor *p, twLiveOwnerEntry &out ) const
{
    const int o = owners_.findOverride( p );
    if( o >= 0 ) {
        out = owners_.overrideEntry( (std::size_t)o );
        return true;
    }
    if( !held_ || owners_.size() != held_->tracks.size() ) return false;
    for( std::size_t ti = 0; ti < held_->tracks.size(); ++ti )
        for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : held_->tracks[ti].inserts )
            if( sp.get() == p ) {
                out = owners_.track( ti );
                return true;
            }
    return false;
}

void LiveGraphPump::transfer_( std::size_t ti, twLiveOwnerEntry to, twLiveEdge e )
{
    if( ti >= owners_.size() ) return;
    if( owners_.track( ti ) == to ) return;
    owners_.setTrack( ti, to );
    ownerEdges_[(std::size_t)e].fetch_add( 1, std::memory_order_relaxed );
}

// THE ADOPTION. The table is remapped onto the held plan by identity (a
// track's key, else its first insert): a carried track keeps its owner, a
// new one is the pump's (the monitor made it live-owned before publishing:
// Freeze -> Pump), a track the plan no longer names leaves. Then the edges an
// adoption itself makes, from each carried owner:
//   masked by the plan's tail  -> the tail (Pump -> Job: the hand-off; the
//                                 pump renders none of them from here) -
//                                 unless the join job still holds the track
//                                 (an arrival departing under its tail keeps
//                                 its job until the release), or it is the
//                                 freeze path's under the same tail (claimed)
//   the join's (adoptJoin())   -> the join
//   otherwise                  -> the pump (a job's track the adoption did
//                                 not map: released; a departing track
//                                 named again unmasked: the tail abandoned)
// Re-chase overrides the job no longer holds are dropped.
void LiveGraphPump::ownersAdopt_( bool tailChanged )
{
    if( !held_ ) return;   // nothing to own; the next plan remaps from here
    const twLivePlan &plan = *held_;
    const std::size_t n = plan.tracks.size();
    if( plan.identityDuplicates != 0 ) {
        ownerIdDups_.fetch_add( 1, std::memory_order_relaxed );
        g_ownerIdDupTotal.fetch_add( 1, std::memory_order_relaxed );
    }
    twLiveOwnerEntry fresh;
    fresh.owner = twLiveOwner::Pump;
    owners_.remap( plan, fresh, ownCarried_, ownLeft_, ownOld_ );
    ownTaken_.assign( n, 0 );
    for( int j : ownLeft_ ) {
        (void)j;
        ownerEdges_[(std::size_t)twLiveEdge::Leave].fetch_add( 1, std::memory_order_relaxed );
    }
    // The tail this plan carries: a new one is a new job.
    if( tailChanged ) {
        tailSeenOf_ = tailLive_.get();
        tailSeen_   = tailLive_ ? (int)tailLive_->state() : -1;
        if( tailLive_ ) tailJob_ = ++jobSeq_ ? jobSeq_ : ++jobSeq_;
    } else {
        observeTail_();
    }
    for( std::size_t ti = 0; ti < n; ++ti ) {
        if( ownCarried_[ti] < 0 )
            ownerEdges_[(std::size_t)twLiveEdge::Arm].fetch_add( 1, std::memory_order_relaxed );
        const twLiveOwnerEntry e = owners_.track( ti );
        if( plan.isTailMember( (int)ti ) ) {
            if( procMemberOf_( firstInsertOf( plan.tracks[ti] ) ) >= 0 && e.owner == twLiveOwner::Join )
                continue;
            twLiveOwnerEntry to;
            to.owner = tailSeen_ == (int)twLiveTail::State::Released ? twLiveOwner::Freeze
                                                                      : twLiveOwner::Tail;
            to.job   = to.owner == twLiveOwner::Tail ? tailJob_ : 0;
            if( e.owner == twLiveOwner::Freeze && !tailChanged ) continue;
            if( e == to ) continue;
            transfer_( ti, to, e.owner == twLiveOwner::Join ? twLiveEdge::JoinToTail
                                                            : twLiveEdge::TailHandOff );
            continue;
        }
        twLiveOwnerEntry to;
        if( isJobMember( (int)ti ) ) {
            to.owner = twLiveOwner::Join;
            to.job   = jm_[(std::size_t)joinOf_[ti]].job;
            transfer_( ti, to, twLiveEdge::JoinPost );
            continue;
        }
        to.owner = twLiveOwner::Pump;
        transfer_( ti, to, e.owner == twLiveOwner::Join   ? twLiveEdge::JoinRelease
                           : e.owner == twLiveOwner::Tail ? twLiveEdge::TailCancel
                                                          : twLiveEdge::Arm );
    }
    for( std::size_t i = owners_.overrides(); i-- > 0; )
        if( !isJobRechase_( owners_.overrideProc( i ) ) ) {
            owners_.removeOverride( i );
            ownerEdges_[(std::size_t)twLiveEdge::JoinRelease].fetch_add( 1, std::memory_order_relaxed );
        }
}

// THE MONITOR'S EDGES ON THE TAIL, observed. The claim (Complete -> Released,
// then setLiveOwned(false) on the main thread) gives the departing tracks to
// the freeze path; a take-back (the monitor re-owns them, Released ->
// Restart) gives them back to the tail. The pump mirrors each where it reads
// the tail's state, and the check reads the same observation (tailSeen_), so
// a main-thread edge between two of the pump's reads is never a disagreement.
void LiveGraphPump::observeTail_()
{
    if( !tailLive_ ) {
        tailSeen_ = -1;
        return;
    }
    if( tailSeenOf_ != tailLive_.get() ) return;   // the adoption names a new one
    const int st = (int)tailLive_->state();
    const int R  = (int)twLiveTail::State::Released;
    if( !held_ || owners_.size() != held_->tracks.size() ) {
        tailSeen_ = st;
        return;
    }
    const std::size_t n = owners_.size();
    if( st == R && tailSeen_ != R ) {
        for( std::size_t ti = 0; ti < n; ++ti ) {
            if( !held_->isTailMember( (int)ti ) ) continue;
            const twLiveOwnerEntry e = owners_.track( ti );
            if( e.owner != twLiveOwner::Tail || e.job != tailJob_ ) continue;
            transfer_( ti, twLiveOwnerEntry{ twLiveOwner::Freeze, 0 }, twLiveEdge::Claim );
        }
    } else if( tailSeen_ == R && st != R && st != (int)twLiveTail::State::Cancelled ) {
        for( std::size_t ti = 0; ti < n; ++ti ) {
            if( !held_->isTailMember( (int)ti ) ) continue;
            if( owners_.track( ti ).owner != twLiveOwner::Freeze ) continue;
            transfer_( ti, twLiveOwnerEntry{ twLiveOwner::Tail, tailJob_ }, twLiveEdge::TakeBack );
        }
    }
    tailSeen_ = st;
}

void LiveGraphPump::ownersPostJoin_( std::size_t i, const std::vector<char> &m,
                                     const std::vector<twLiveJoin::Rechase> &rech )
{
    // QBX-501: each member its own id; what it carries from another member
    // moves Job(old) -> Job(new) (the JoinPost edge, the override replaced).
    jm_[i].job = ++jobSeq_ ? jobSeq_ : ++jobSeq_;
    const twLiveOwnerEntry to{ twLiveOwner::Join, jm_[i].job };
    for( std::size_t ti = 0; ti < m.size() && ti < owners_.size(); ++ti )
        if( m[ti] ) transfer_( ti, to, twLiveEdge::JoinPost );
    // The overrides: one per re-chased generator (allocated here, with the job).
    owners_.reserveOverrides( owners_.overrides() + rech.size() );
    for( const twLiveJoin::Rechase &r : rech ) {
        if( !r.proc ) continue;
        const int at = owners_.findOverride( r.proc.get() );
        if( at >= 0 && owners_.overrideEntry( (std::size_t)at ) == to ) continue;
        if( at >= 0 ) owners_.removeOverride( (std::size_t)at );
        if( owners_.addOverride( r.proc.get(), to ) )
            ownerEdges_[(std::size_t)twLiveEdge::JoinPost].fetch_add( 1, std::memory_order_relaxed );
    }
}

void LiveGraphPump::ownersReleaseJoin_( std::size_t i )
{
    if( !jm_[i].live() || !held_ ) return;
    const std::uint16_t job = jm_[i].job;
    for( std::size_t ti = 0; ti < owners_.size() && ti < held_->tracks.size(); ++ti ) {
        const twLiveOwnerEntry e = owners_.track( ti );
        if( e.owner != twLiveOwner::Join || e.job != job ) continue;
        if( held_->isTailMember( (int)ti ) ) {
            // The join's part of a departing track: its tail's from here.
            twLiveOwnerEntry to;
            to.owner = tailSeen_ == (int)twLiveTail::State::Released ? twLiveOwner::Freeze
                                                                      : twLiveOwner::Tail;
            to.job   = to.owner == twLiveOwner::Tail ? tailJob_ : 0;
            transfer_( ti, to, twLiveEdge::JoinToTail );
        } else {
            transfer_( ti, twLiveOwnerEntry{ twLiveOwner::Pump, 0 }, twLiveEdge::JoinRelease );
        }
    }
    for( std::size_t o = owners_.overrides(); o-- > 0; ) {
        const twLiveOwnerEntry e = owners_.overrideEntry( o );
        if( e.owner != twLiveOwner::Join || e.job != job ) continue;
        owners_.removeOverride( o );
        ownerEdges_[(std::size_t)twLiveEdge::JoinRelease].fetch_add( 1, std::memory_order_relaxed );
    }
}

void LiveGraphPump::ownersTakeTail_()
{
    if( !held_ || ownTaken_.size() != owners_.size() ) return;
    for( std::size_t ti = 0; ti < owners_.size(); ++ti ) {
        ownTaken_[ti] = 0;
        const twLiveOwnerEntry e = owners_.track( ti );
        if( !held_->isTailMember( (int)ti ) || e.owner != twLiveOwner::Tail || e.job != tailJob_ ) continue;
        ownTaken_[ti] = 1;
        transfer_( ti, twLiveOwnerEntry{ twLiveOwner::Pump, 0 }, twLiveEdge::TailTake );
    }
}

void LiveGraphPump::ownersGiveTail_()
{
    for( std::size_t ti = 0; ti < ownTaken_.size() && ti < owners_.size(); ++ti ) {
        if( !ownTaken_[ti] ) continue;
        ownTaken_[ti] = 0;
        transfer_( ti, twLiveOwnerEntry{ twLiveOwner::Tail, tailJob_ }, twLiveEdge::TailGive );
    }
}

// What the MASKS say track `ti` of the held plan is now: a track the plan's
// tail masks is the tail's (the freeze path's once the claim was observed),
// or the join job's while it still holds the track's processors; a track of
// the join's mask is the join's; every other one the pump's.
twLiveOwnerEntry LiveGraphPump::maskView_( std::size_t ti ) const
{
    const twLivePlan &plan = *held_;
    if( plan.isTailMember( (int)ti ) ) {
        const int hm = procMemberOf_( firstInsertOf( plan.tracks[ti] ) );
        if( hm >= 0 ) return twLiveOwnerEntry{ twLiveOwner::Join, jm_[(std::size_t)hm].job };
        if( tailSeen_ == (int)twLiveTail::State::Released ) return twLiveOwnerEntry{ twLiveOwner::Freeze, 0 };
        return twLiveOwnerEntry{ twLiveOwner::Tail, tailJob_ };
    }
    if( isJobMember( (int)ti ) ) return twLiveOwnerEntry{ twLiveOwner::Join, jm_[(std::size_t)joinOf_[ti]].job };
    return twLiveOwnerEntry{ twLiveOwner::Pump, 0 };
}

twLiveOwnerEntry LiveGraphPump::maskViewInsert_( std::size_t ti, const audio::twPluginSlotProcessor *p ) const
{
    const int rm = rechaseMemberOf_( p );
    if( rm >= 0 ) return twLiveOwnerEntry{ twLiveOwner::Join, jm_[(std::size_t)rm].job };
    return maskView_( ti );
}

twLiveOwnerEntry LiveGraphPump::tableInsert_( std::size_t ti, const audio::twPluginSlotProcessor *p ) const
{
    const int o = owners_.findOverride( p );
    if( o >= 0 ) return owners_.overrideEntry( (std::size_t)o );
    return owners_.track( ti );
}

// THE SHADOW CHECK, at the end of every wake: the table against the jobs'
// membership (what M1 called the masks: isTailMember(), isJobMember(), the
// live job's processors and re-chases),
// for every track and every insert of the held plan, and every override the
// job no longer holds. A tail cancelled after its claim (or before its hand-
// off) leaves its tracks no one's until the plan without them: the table
// may say either the tail or the freeze path there.
void LiveGraphPump::shadowCheck_()
{
    if( !held_ ) return;
    const twLivePlan &plan = *held_;
    const std::size_t n = plan.tracks.size();
    std::uint64_t bad = 0, counts[4] = { 0, 0, 0, 0 };
    const char *what = nullptr;
    std::size_t whatTrack = 0;
    twLiveOwnerEntry whatTable, whatMask;
    auto agree = [&]( twLiveOwnerEntry t, twLiveOwnerEntry v ) {
        if( t == v ) return true;
        return v.owner == twLiveOwner::Tail && t.owner == twLiveOwner::Freeze &&
               tailSeen_ == (int)twLiveTail::State::Cancelled;
    };
    if( owners_.size() != n ) {
        bad = 1;
        what = "table size";
    } else {
        const bool joinLive = joinLive_();
        for( std::size_t ti = 0; ti < n; ++ti ) {
            const twLiveOwnerEntry t = owners_.track( ti ), v = maskView_( ti );
            counts[(std::size_t)t.owner & 3u]++;
            if( !agree( t, v ) ) {
                if( !bad++ ) { what = "track"; whatTrack = ti; whatTable = t; whatMask = v; }
                continue;
            }
            for( const std::shared_ptr<audio::twPluginSlotProcessor> &sp : plan.tracks[ti].inserts ) {
                if( !sp ) continue;
                const twLiveOwnerEntry ti2 = tableInsert_( ti, sp.get() ), vi = maskViewInsert_( ti, sp.get() );
                if( !agree( ti2, vi ) ) {
                    if( !bad++ ) { what = "insert"; whatTrack = ti; whatTable = ti2; whatMask = vi; }
                }
                // Membership and the table disagreeing in the way the check
                // tolerates: the track is the pump's, but the processor is
                // one of the live job's (a job cancelled at an adoption).
                // QBX-546: only while that member's worker may still render
                // it - a cancelled member whose worker has let go (idle, its
                // release due in this wake's joinBlockAt()) is not a second
                // renderer.
                if( joinLive && vi.owner == twLiveOwner::Pump && jobMayRender_( sp.get() ) )
                    ownerConflicts_.fetch_add( 1, std::memory_order_relaxed );
            }
        }
        for( std::size_t i = 0; i < owners_.overrides(); ++i )
            if( !isJobRechase_( owners_.overrideProc( i ) ) ) {
                if( !bad++ ) { what = "stale override"; whatTable = owners_.overrideEntry( i ); }
            }
    }
    for( std::size_t o = 0; o < 4; ++o ) ownerCounts_[o].store( counts[o], std::memory_order_relaxed );
    ownerOverrideN_.store( owners_.overrides(), std::memory_order_relaxed );
    if( !bad ) return;
    ownerShadow_.fetch_add( bad, std::memory_order_relaxed );
    g_ownerShadowTotal.fetch_add( bad, std::memory_order_relaxed );
    if( !ownLogged_ ) {
        ownLogged_ = true;
        TW_LOGW( "playback", "[live] owner table: %llu disagreement(s) with the masks (first: %s, "
                 "track %zu \"%s\": table %s/%u, masks %s/%u)",
                 (unsigned long long)bad, what, whatTrack,
                 whatTrack < n ? plan.tracks[whatTrack].name.c_str() : "",
                 twLiveOwnerName( whatTable.owner ), (unsigned)whatTable.job,
                 twLiveOwnerName( whatMask.owner ), (unsigned)whatMask.job );
    }
}
