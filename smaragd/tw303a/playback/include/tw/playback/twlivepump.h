#ifndef _TW_LIVE_PUMP_H_
#define _TW_LIVE_PUMP_H_

#include "tw/playback/twliveclock.h"
#include "tw/playback/twlivejoin.h"
#include "tw/playback/twliveowner.h"
#include "tw/playback/twliveplan.h"
#include "tw/playback/twlivering.h"
#include "tw/playback/twliverender.h"
#include "tw/playback/twlivetail.h"
#include "tw/devices/precise_waiter.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// THE LIVE GRAPH PUMP (proposal 21 L1a, design D1/D2).
//
// One std::thread per active live lane. Once per device block it walks the
// plan, renders every live-owned track through its own processors, sums the
// closure, and pushes ONE position-stamped entry into the live ring. It is the
// only thread allowed to call `render()` on a live-owned processor - with one
// exception it controls itself (QBX-454, playback inv. 22): its TAIL WORKER
// renders the departing members of a hand-back that the pump handed it at a
// block boundary, and the pump renders none of those from then on.
//
// WHAT IT MAY DO (threading contract, design §4): take a live-owned processor's
// own `mutex_` (bounded — that processor is not being rendered by anybody
// else), `getPageIfExists` (try-lock, miss = silence), push the ring, read the
// engine position atomic.
//
// WHAT IT MUST NOT DO: `freezePage` / `requestPage` / `fetchInputPage` /
// `copyData`, `requestGraphPages`, any blocking component `mutex()`, any
// steady-state allocation, anything Qt. `markLiveThread()` (proposal 21 L0)
// enforces the first of those at the one check in `twComponent::freezePage`:
// a freeze reached from here answers silence and counts rather than blocking
// the pump on a disk read.
//
// THE CLOCK, AND THE PACING (design D2; review fix 2).
//
//   PLAYING  the pump keeps [nextFrame, nextFrame + lead) COVERED, where
//            nextFrame is the frame the RT will pull next (twliveclock.h). It
//            renders while `nextPos_ < nextFrame + lead` and the ring has room,
//            and idles otherwise.
//   STOPPED  a virtual counter from plan->stoppedAnchor, paced by the ring
//            drain (there is no clock to follow). Only the LIVE side is
//            rendered: the inputs, the live children and their processors.
//            `frozenInputs` are NOT summed - stopped means nothing sequenced
//            sounds (D2), and the RT outputs `out = ring`, so a frozen input
//            summed here would be the arrangement playing on after Stop.
//
// FILLING THE RING UNTIL IT IS FULL IS WRONG AND WAS THE ORIGINAL BUG. With a
// depth-4 ring and a 2-block tolerance the pump ran 4 blocks ahead, so the very
// next stamp read as a 3-block backwards jump, repositioned, forgot continuity
// and re-rendered the covered range — on every start, forever. Pacing on the
// frames the RT actually wants removes the failure mode rather than widening
// the tolerance past it.
//
// REPOSITION RULES (design D2's "ONE explicit reposition per start / stop /
// seek / wrap"), which replace the old fixed drift tolerance:
//
//   nextPos_ <  nextFrame                    fell behind, or a seek FORWARD
//                                            past the covered range
//   nextPos_ >  nextFrame + lead + block      the clock moved BACK: a seek back
//                                            or a loop wrap
//   requestReposition()                       the app said so explicitly
//
// A jump INSIDE the covered window needs none: the RT drops the entries it has
// passed and streams on. A reposition tells the plan's processors to forget
// continuity, so a generator resets, chases and pre-rolls at the new position -
// EXCEPT, on a KEPT plan reposition (requestPlanReposition(), the run kept), a
// processor whose MAPPING did not change (QBX-449, playback inv. 17): see
// applyReposition(); and one whose mapping DID change is chased there and
// then, at adoption, rather than by its next block (QBX-443, chaseLive()).
// The counter is a gate: a contiguous run must produce exactly one (the first),
// and each seek exactly one more.
//
// `renderOneBlock()` is public and SYNCHRONOUS on purpose. The thread loop is a
// pacer around it, and the L1a harness drives it directly — with no pacing, no
// device and no ring consumer — which is the only way a block-wise render can
// be compared to a frozen render sample-for-sample.
class LiveGraphPump {
public:
    LiveGraphPump( twLiveMixRing &ring, const twEngineClock &clock );
    ~LiveGraphPump();

    LiveGraphPump( const LiveGraphPump & )            = delete;
    LiveGraphPump &operator=( const LiveGraphPump & ) = delete;

    // Publish a plan. Lock-free for the pump: it adopts the new one at the top
    // of its next block and drops its reference to the old one there, which is
    // what "the old plan is released after the pump's next block" means.
    //
    // QBX-443: `keptReposition` publishes the plan WITH its
    // requestPlanReposition(), set before the generation moves, so the pump
    // that adopts the plan sees the request in the same call and makes the
    // kept reposition's early chase there. Two calls left a window in which
    // the pump adopted the plan and rendered a block before the request
    // arrived - and that block's processor met its moved lag by its own
    // continuity rule, at the block, chasing late.
    void setPlan( std::shared_ptr<const twLivePlan> plan, bool keptReposition = false );
    std::shared_ptr<const twLivePlan> plan() const;

    // The thread. start() is idempotent; stop() joins.
    void start();
    void stop();

    // Force ONE reposition at the top of the next block (design D2). The app
    // knows about a start, a stop, a seek and a loop wrap before any clock
    // reading can show them, and relying on drift detection alone would make
    // the first block after a transport action a race. Consumed by the pump;
    // safe from any thread.
    void requestReposition() { repositionReq_.store( true, std::memory_order_release ); }
    // THE SAME, FOR A NEW PLAN ON THE TIMELINE ALREADY PLAYING (QBX-436): an
    // arm, a disarm or a re-derived member while the transport runs. It
    // lands at the end of what is already QUEUED, and the queued run is KEPT
    // (QBX-449: and so is every processor's own run whose mapping did not
    // change - only a processor that is new or whose lag moved is
    // repositioned there, and QBX-443: chased right away, at adoption, by
    // applyReposition(), not by its next block): it is
    // the same timeline, rendered, and the RT is playing it. Abandoning it
    // (a new run from the clock's next frame) left the RT nothing to play
    // until the new plan's first block - a pre-roll later - and dropped a
    // whole device block of the live lane on a loaded box. Outside that case
    // (stopped, a transport edge, the clock outside what was rendered, or a
    // requestReposition() pending as well) it is a plain requestReposition().
    void requestPlanReposition()
    { planRepositionReq_.store( true, std::memory_order_release ); }
    // QBX-538 (plan 61 §3.7): A SEEK TO `at`, NUMBERED `ticket` (twSpeaker::
    // requestSeek()'s), while playing. The next wake is a seek at `at`
    // whatever the clock reads: it pre-renders a SEEK RUN there
    // (twLiveMixRing::beginSeekRun()), pacing on a virtual clock at `at`
    // until the RT has adopted the ticket, so the old queue plays until the
    // jump and the new one from it. Implies requestReposition(). Main thread.
    void requestSeekTo( offset_t at, std::uint64_t ticket );
    // THE SEEK RUN'S ACCOUNT: armed, adopted by the RT, too late (the RT had
    // jumped before the pump saw the request: repositioned at the clock),
    // abandoned (not adopted within kSeekAdoptMaxMs), and the frames a seek
    // dropped unplayed: the old run's at an adoption, and (QBX-545) what a
    // seek's reposition at the real clock dropped (late or abandoned) -
    // counted, never served again.
    std::uint64_t seekRuns()          const { return seekRuns_.load( std::memory_order_relaxed ); }
    std::uint64_t seekRunsAdopted()   const { return seekRunsAdopted_.load( std::memory_order_relaxed ); }
    std::uint64_t seekRunsLate()      const { return seekRunsLate_.load( std::memory_order_relaxed ); }
    std::uint64_t seekRunsAbandoned() const { return seekRunsAbandoned_.load( std::memory_order_relaxed ); }
    std::uint64_t seekRunUnplayed()   const { return seekRunUnplayed_.load( std::memory_order_relaxed ); }
    static constexpr int kSeekAdoptMaxMs = 200;
    // QBX-545: QBX-530's restart account SINCE THE NEWEST SEEK (the wake that
    // read its ticket, while playing): the frames restarts counted for a
    // replay and the replays asked. A seek gives nothing back, so both stay
    // 0 across one until a restart that is not a seek (an arm, a transport
    // edge) follows it.
    std::uint64_t restartUnplayedSinceSeek() const
    { return restartUnplayedFrames_.load( std::memory_order_relaxed ) -
             restartUnplayedAtSeek_.load( std::memory_order_relaxed ); }
    std::uint64_t restartReplaysSinceSeek() const
    { return restartReplays_.load( std::memory_order_relaxed ) -
             restartReplaysAtSeek_.load( std::memory_order_relaxed ); }
    bool running() const { return running_.load( std::memory_order_acquire ); }

    // ONE block, on the CALLING thread. Marks the caller as a live thread (so
    // the ownership guard and the render policy behave exactly as they do for
    // the pump thread) and returns false when there is nothing to do — no plan,
    // an empty plan, or a ring that is full.
    bool renderOneBlock();

    // --- counters -----------------------------------------------------------
    std::uint64_t blocks()            const { return blocks_.load( std::memory_order_relaxed ); }
    std::uint64_t repositions()       const { return repositions_.load( std::memory_order_relaxed ); }
    // QBX-436: the repositions that KEPT the queued run (requestPlanReposition()
    // on the timeline already playing). Counted inside repositions() too.
    std::uint64_t keptRepositions()   const { return keptRepositions_.load( std::memory_order_relaxed ); }
    // QBX-449: processors a KEPT reposition left their continuity (their
    // mapping unchanged, so no forgetContinuity() and no re-chase), summed
    // over the kept repositions. Cumulative, like keptRepositions().
    std::uint64_t keptContinuities()  const { return keptContinuities_.load( std::memory_order_relaxed ); }
    // QBX-443 (the author's decision `live-flip-chase-early-missed-block-is-a-
    // bound`): processors a kept reposition CHASED EARLY - at adoption, a lead
    // ahead of the clock, through twPluginSlotProcessor::chaseLive() - rather
    // than leaving the chase to their next block.
    std::uint64_t earlyChases()       const { return earlyChases_.load( std::memory_order_relaxed ); }
    // ...and what is left of the problem, COUNTED: kept reposition chases whose
    // first block still reached the ring after the RT had played past the
    // chased position (a dead commit, or positions a catch-up or the pump's
    // own fall-behind skipped), and the frames the RT played without the
    // pump's entry because of them. The accepted limit under overload, which
    // a gate bounds rather than hides (shell inv. 102).
    std::uint64_t chaseMisses()       const { return chaseMisses_.load( std::memory_order_relaxed ); }
    std::uint64_t chaseMissFrames()   const { return chaseMissFrames_.load( std::memory_order_relaxed ); }
    // QBX-214: late wake-ups that were absorbed as a CATCH-UP (a forward jump
    // of at most twPluginSlotProcessor::kLiveCatchUpMaxFrames while playing)
    // rather than a reposition. Counted apart so repositions() still means
    // "the pump abandoned its run", and so a gate can still see the pump being
    // late after lateness stopped costing an instrument its voices.
    std::uint64_t catchUps()          const { return catchUps_.load( std::memory_order_relaxed ); }
    // QBX-453: the catch-ups (counted in catchUps() too) of a fall-behind
    // LARGER than kLiveCatchUpMaxFrames that the pump EXCUSED because its own
    // discarded work - a chase, a reposition's block, a catch-up - made it
    // that late: the bound counts from where that work ended (playback inv.
    // 17 as amended), and every processor was caught up through
    // twPluginSlotProcessor::catchUpLive() instead of repositioned and
    // chased again. And the frames those catch-ups skipped, summed.
    std::uint64_t excusedCatchUps()   const { return excusedCatchUps_.load( std::memory_order_relaxed ); }
    std::uint64_t excusedCatchUpFrames() const
    { return excusedCatchUpFrames_.load( std::memory_order_relaxed ); }
    // QBX-442 (playback inv. 24): chain pre-rolls (applyReposition() rendered
    // the chains that start over before `want`), the tracks they rendered and
    // the frames they covered, summed.
    std::uint64_t preRolls()          const { return preRolls_.load( std::memory_order_relaxed ); }
    std::uint64_t preRollTracks()     const { return preRollTracks_.load( std::memory_order_relaxed ); }
    std::uint64_t preRollFrames()     const { return preRollFrames_.load( std::memory_order_relaxed ); }
    // QBX-476 (playback inv. 25): chain pre-rolls run again because a slot
    // restart was honoured while they rendered.
    std::uint64_t preRollReruns()     const { return preRollReruns_.load( std::memory_order_relaxed ); }
    std::uint64_t frozenInputMisses() const { return frozenMisses_.load( std::memory_order_relaxed ); }
    std::uint64_t inputShortfalls()   const { return shortfalls_.load( std::memory_order_relaxed ); }
    std::uint64_t ringFull()          const { return ringFull_.load( std::memory_order_relaxed ); }
    // QBX-320: frames of live INPUT the pump threw away to resync after a
    // clock stall (twEngineClock::noteStall), and how many stalls it saw. A
    // gate pairs the first with the speaker's stall count: equal means every
    // stalled frame was given back, and nothing else was dropped.
    std::uint64_t resyncFrames()      const { return resyncFrames_.load( std::memory_order_relaxed ); }
    std::uint64_t resyncs()           const { return resyncs_.load( std::memory_order_relaxed ); }
    // QBX-323: frames of live INPUT the pump threw away to resync after its
    // own CATCH-UPS - the positions a catch-up skipped, which it never pulled
    // input for. Kept apart from resyncFrames() so "resyncFrames == the
    // speaker's stall count" still means what it says.
    std::uint64_t catchUpResyncFrames() const
    { return catchUpResyncFrames_.load( std::memory_order_relaxed ); }
    // QBX-530: restarts that dropped a run with frames the RT never played,
    // those frames, the input the stream sources served again for them, and
    // the frames the RT starved between such a restart and the new run's
    // first block (left out of the replay; 0 is the rule since the ring keeps
    // room for an abandoned run beside a full new one).
    std::uint64_t restartReplays() const
    { return restartReplays_.load( std::memory_order_relaxed ); }
    std::uint64_t restartUnplayedFrames() const
    { return restartUnplayedFrames_.load( std::memory_order_relaxed ); }
    std::uint64_t restartReplayedFrames() const
    { return restartReplayedFrames_.load( std::memory_order_relaxed ); }
    std::uint64_t restartStarvedFrames() const
    { return restartStarvedFrames_.load( std::memory_order_relaxed ); }
    // TEST SEAM (QBX-323): make the pump LATE by at least `frames`. The next
    // playing call that has a position stops rendering until the clock's next
    // frame has passed the pump's own position by `frames`, then carries on -
    // which is a catch-up (or, beyond twPluginSlotProcessor::
    // kLiveCatchUpMaxFrames, a reposition) exactly as a descheduled pump
    // meets it. Safe from any thread; one atomic on the pump path.
    // TEST SEAM (QBX-545): THE PUMP DESCHEDULED AT THE NEXT SEEK. The wakes
    // that see a new seek ticket render nothing and decide nothing for `ms`
    // from the first of them, as a pump the OS did not run would; the RT
    // meanwhile makes the jump, so the seek is plan 61 §3.7's case 1 (late,
    // no seek run). Once: the request is cleared when it has been served
    // (seeksDeferredForTest() counts it).
    void deferNextSeekForTest( int ms )
    { seekDeferReqMs_.store( ms, std::memory_order_release ); }
    std::uint64_t seeksDeferredForTest() const
    { return seeksDeferred_.load( std::memory_order_relaxed ); }
    void forceLateForTest( std::int64_t frames )
    { lateReqForTest_.store( frames, std::memory_order_release ); }
    // The frames skipped by catch-ups that ENDED a forced lateness - the
    // witness only the seam can produce (a natural catch-up, e.g. the one a
    // playback start usually has, never counts here).
    std::uint64_t forcedLateCatchUpFrames() const
    { return forcedLateCatchUpFrames_.load( std::memory_order_relaxed ); }
    // QBX-446: calls that met a TORN clock reading (twEnginePosition::torn)
    // while playing with a position, and so rendered nothing and waited for
    // the next wake instead (playback inv. 16). A genuinely invalid clock is
    // not counted here: that is design D2's virtual counter, unchanged.
    std::uint64_t tornReads()         const { return tornReads_.load( std::memory_order_relaxed ); }
    // TEST SEAM (QBX-446): the next `n` clock reads taken while playing with a
    // position come back TORN, as if the RT had been preempted mid-stamp each
    // time. Safe from any thread; one atomic on the pump path.
    void forceTornReadsForTest( std::int64_t n )
    { tornReqForTest_.store( n, std::memory_order_release ); }
    // TEST SEAM (QBX-447): ONE LATE COMMIT. The next block the pump decides to
    // render - past the pace, with any catch-up or reposition applied and its
    // ring slot claimed - first calls `descheduled(pos, frames)` on the pump's
    // own thread, and only then renders and commits it: what a pump the OS
    // takes off the CPU between deciding a block and committing it does. A
    // harness that plays the RT past [pos, pos + frames) inside the call gets
    // a DEAD entry, committed after the RT played past it. One-shot; arm it
    // only while no earlier one is pending (the call is not synchronised
    // against a hook already running).
    void forceLateCommitForTest( std::function<void( offset_t, length_t )> descheduled )
    {
        lateCommitHook_ = std::move( descheduled );
        lateCommitArmed_.store( true, std::memory_order_release );
    }
    // How many armed late commits have fired (the seam's witness).
    std::uint64_t lateCommitsForTest() const
    { return lateCommits_.load( std::memory_order_relaxed ); }
    // QBX-447: passes of loop()'s fill-then-wait cycle since resetStats(). Each
    // pass ends in the 1 ms idle wait, so a gate can bound it by wall time: a
    // pump whose wait returns at once spins here hundreds of times a ms.
    std::uint64_t loopPasses()        const { return loopPasses_.load( std::memory_order_relaxed ); }
    // The position the last block was rendered at (diagnostics and tests).
    offset_t      lastPosition()      const { return lastPos_.load( std::memory_order_relaxed ); }
    void resetStats();

    // --- QBX-454 (design S, playback inv. 22): THE PRE-RENDERED TAIL ---------
    // Tails handed to the worker (a plan carrying one adopted while playing),
    // and tails the pump cancelled: a seek, a wrap or a transport edge while
    // one was pending or running, or a run-out before its end.
    std::uint64_t tailHandoffs()      const { return tailHandoffs_.load( std::memory_order_relaxed ); }
    std::uint64_t tailCancels()       const { return tailCancels_.load( std::memory_order_relaxed ); }
    // QBX-542 (plan 61 O8): adoptions of a plan that dropped a tail whose
    // worker was still inside a block - the pump WAITED for that block
    // (twLiveTail::pumpAwaitBlockEnd()) - and those whose wait ran out with
    // the worker still in it (the adoption went on). Both 0 in the product:
    // the monitor never publishes such a plan before the worker is done.
    std::uint64_t tailAdoptWaits()    const { return tailAdoptWaits_.load( std::memory_order_relaxed ); }
    std::uint64_t tailAdoptWaitExpiries() const { return tailAdoptWaitExpiries_.load( std::memory_order_relaxed ); }
    // Blocks the tail worker rendered (every tail of this pump).
    std::uint64_t tailWorkerBlocks()  const { return tailWorker_.blocksRendered(); }
    // QBX-481 (playback inv. 31): tails RESTARTED at a seek or a loop wrap
    // while the worker still held the departing members (a hand-off made at
    // one included), and restarted tails first heard past their new start -
    // the worker had not caught up yet - so they came in under a fade-in.
    std::uint64_t tailRestarts()      const { return tailRestarts_.load( std::memory_order_relaxed ); }
    std::uint64_t tailRestartFadeIns() const { return tailRestartFadeIns_.load( std::memory_order_relaxed ); }
    // QBX-485 (playback inv. 34): restarts the PUMP made itself at the seek
    // (the tail taken from the worker, the members rendered on this thread up
    // to two blocks past the new position), the frames it rendered so (the
    // pre-roll included), the restarts it left to the worker because the
    // worker's block in flight did not end in time (the QBX-481 come-in), and
    // the take-backs it asked of the monitor (a seek or a wrap after the
    // claim) and made once the members were the tail's again.
    std::uint64_t tailPumpRestarts()  const { return tailPumpRestarts_.load( std::memory_order_relaxed ); }
    std::uint64_t tailPumpFrames()    const { return tailPumpFrames_.load( std::memory_order_relaxed ); }
    std::uint64_t tailPumpTakeMisses() const { return tailPumpTakeMisses_.load( std::memory_order_relaxed ); }
    std::uint64_t tailTakeBackAsks()  const { return tailTakeBackAsks_.load( std::memory_order_relaxed ); }
    std::uint64_t tailTakeBacks()     const { return tailTakeBacks_.load( std::memory_order_relaxed ); }
    // ...of which were made LATE (the monitor answered after the reposition,
    // so blocks went without the members and the restart came in faded): a
    // wrap after the claim, which no one announces (playback inv. 34 NOT
    // COVERED).
    std::uint64_t tailLateTakeBacks() const { return tailLateTakeBacks_.load( std::memory_order_relaxed ); }
    // QBX-487: THE WRAP WINDOW. Within this long before the clock's cycle
    // end (and as long after it, should the RT not wrap), a hand-back tail
    // is held for the wrap or asked back ahead of it (anticipateWrap()). It
    // covers the monitor's poll (10 ms) and its take-back with room to spare
    // on a loaded main thread; a claim inside it waits for the wrap.
    static constexpr int kWrapWindowMs = 200;
    // ...and the seeks' own requests that kept the queued run because a tail
    // was in flight (the jump after them is the reposition).
    std::uint64_t tailKeptRequests() const { return tailKeptRequests_.load( std::memory_order_relaxed ); }
    // TEST SEAM (QBX-485): is this thread inside restartTailOnPump()? A
    // harness that counts what the pump renders of a departing member tells
    // the restart's own render from any other.
    static bool inTailRestartForTest();
    // TEST SEAM: a synchronous harness (renderOneBlock() on its own thread,
    // the pump's thread never started) has no worker thread either; this runs
    // up to `blocks` blocks of the posted tail on the calling thread. Returns
    // the blocks rendered.
    int  stepTailWorkerForTest( int blocks ) { return tailWorker_.stepForTest( blocks ); }

    // --- QBX-460 (playback inv. 29): THE JOIN ---------------------------------
    // Kept repositions whose arriving tracks the pump handed to its JOIN
    // WORKER (their reset, chase and pre-roll off the pump's critical path),
    // the joins it took back on time (at the worker's frontier), late (the
    // pump past it: a worker that gave up, or a catch-up that skipped it),
    // cancelled (a seek, a wrap, a transport edge, a request, a plan that no
    // longer holds the tracks), the calls that waited at `want` for the
    // worker while the RT still had a block queued, the joins that FADED IN
    // (first heard after `want`), and the frames from `want` to the arriving
    // tracks' first sound, summed.
    std::uint64_t joins()            const { return joins_.load( std::memory_order_relaxed ); }
    std::uint64_t joinHandBacks()    const { return joinHandBacks_.load( std::memory_order_relaxed ); }
    std::uint64_t joinLate()         const { return joinLate_.load( std::memory_order_relaxed ); }
    std::uint64_t joinCancels()      const { return joinCancels_.load( std::memory_order_relaxed ); }
    std::uint64_t joinWaits()        const { return joinWaits_.load( std::memory_order_relaxed ); }
    std::uint64_t joinFadeIns()      const { return joinFadeIns_.load( std::memory_order_relaxed ); }
    std::uint64_t joinSoundFrames()  const { return joinSoundFrames_.load( std::memory_order_relaxed ); }
    // Blocks the join worker rendered (every join of this pump).
    std::uint64_t joinWorkerBlocks() const { return joinWorker_.blocksRendered(); }
    // TEST SEAMS. A synchronous harness (renderOneBlock() on its own thread,
    // the pump's thread never started) has no join worker, so a kept arrival
    // is chased on the pump as before (QBX-443/453) - unless it says it steps
    // the worker itself: then joins are made and stepJoinWorkerForTest()
    // runs up to `blocks` blocks of the posted join on the calling thread.
    void setJoinStepForTest( bool on ) { joinStepForTest_ = on; }
    int  stepJoinWorkerForTest( int blocks ) { return joinWorker_.stepForTest( blocks ); }
    // QBX-501: the join worker's let-go step (twLiveTailWorker::
    // idleStepForTest()); true while it still holds a job.
    bool idleJoinWorkerForTest() { return joinWorker_.idleStepForTest(); }
    // A join is posted and its tracks are not the pump's yet. Pump thread
    // (or the harness driving it).
    bool joinActiveForTest() const { return joinLive_(); }
    // QBX-498 (plan 61 M0, the sweep's oracle P1): `p` is a processor of the
    // live join job (isJobProcessor_(): membership, independent of the owner
    // table the pump decides by), and the posted job's state
    // (twLiveJoin::State as an int; 0 = no job). Read-only. Pump thread (or
    // the harness driving it), while no wake runs.
    bool isJobProcessorForTest( const audio::twPluginSlotProcessor *p ) const { return isJobProcessor_( p ); }
    // QBX-501: with several members, 1 while any member the pump holds is
    // Pending or Running, 3 when every one is cancelled, else 2 (Complete);
    // 0 = none.
    int  joinStateForTest() const;
    // QBX-501 (plan 61 M3, playback inv. 29): A SECOND ARRIVAL JOINS THE
    // RUNNING JOIN. Members handed in to a running job (joinHandIns()), of
    // them the ones that took an unclaimed member back and were built as one
    // with it (joinCombines()), the tracks a member took over from a
    // cancelled one whose worker was still inside a block (joinTakeOvers()),
    // the jobs posted (joinJobs()), and the most steps the worker began
    // between a hand-in and its claim (joinMaxClaimLagSteps(): the response
    // bound's first term, at most 1). TEST: the members the pump holds, the
    // claims the worker made, and the reads of a member's buffer while that
    // member was still running and not reopened (a defect: 0).
    // QBX-506 (plan 61 M7, §3.6; playback inv. 29's job rule): THE
    // CAPACITY-MISS ACCOUNT M9's entry criterion reads. Late frames counted
    // at the pump's late points (an arrival or re-chase first heard past its
    // deadline, a join handed back past its frontier, a tail's run-out; and,
    // QBX-537, a join part a disarm tail plays first heard past the join
    // member's deadline - counted on the tail's renderer, which holds this
    // same account), split by twLiveJob's stamp: a CAPACITY miss when the late member was
    // ready while its worker ran a member sharing none of its resources,
    // else a RESOURCE miss; and the late points that counted.
    std::uint64_t jobCapacityMissFrames() const { return missAcct_->capacity.load( std::memory_order_relaxed ); }
    std::uint64_t jobResourceMissFrames() const { return missAcct_->resource.load( std::memory_order_relaxed ); }
    std::uint64_t jobLateEvents() const         { return missAcct_->events.load( std::memory_order_relaxed ); }
    std::uint64_t joinHandIns() const   { return joinHandIns_.load( std::memory_order_relaxed ); }
    std::uint64_t joinCombines() const  { return joinCombines_.load( std::memory_order_relaxed ); }
    std::uint64_t joinTakeOvers() const { return joinTakeOvers_.load( std::memory_order_relaxed ); }
    std::uint64_t joinJobs() const      { return joinJobs_.load( std::memory_order_relaxed ); }
    std::uint64_t joinMaxClaimLagSteps() const;
    std::uint64_t joinClaimsForTest() const;
    std::uint64_t joinEarlyReadsForTest() const { return joinEarlyReads_.load( std::memory_order_relaxed ); }
    int           joinMembersForTest() const;
    // The worker-side forgets of taken-over processors (twLiveJoin::startForgets()).
    std::uint64_t joinStartForgetsForTest() const;

    // --- QBX-482 (playback inv. 33): A STAYING TRACK'S RE-CHASE ON THE JOIN
    // WORKER. Staying generators whose mapping changed on a kept run (their
    // lag moved) that the pump handed to its join worker instead of chasing
    // them itself (rechases(); a job may carry them with or without
    // arriving tracks, and its hand-back, lateness and cancel count in
    // joinHandBacks() / joinLate() / joinCancels()), the re-chases whose
    // track was faded out at `want` (the worker not done there: the run's
    // continuation at the old lag faded over the plan's crossfade), those
    // first heard past `want` and so faded in, and the frames from `want` to
    // their first sound, summed per job (0 when played at `want`).
    std::uint64_t rechases()          const { return rechases_.load( std::memory_order_relaxed ); }
    std::uint64_t rechaseFadeOuts()   const { return rechaseFadeOuts_.load( std::memory_order_relaxed ); }
    std::uint64_t rechaseFadeIns()    const { return rechaseFadeIns_.load( std::memory_order_relaxed ); }
    std::uint64_t rechaseGapFrames()  const { return rechaseGapFrames_.load( std::memory_order_relaxed ); }
    /// QBX-482: adoptions that asked for their own kept reposition because
    /// the plan moved a staying generator's mapping without one (inv. 33).
    std::uint64_t selfKeptRepositions() const { return selfKeptRepositions_.load( std::memory_order_relaxed ); }
    /// QBX-486: wakes at which a pending tail's hand-off was DEFERRED because
    /// the join worker still held a departing track's re-chased generator
    /// (inside a block of the cancelled job): the tail is handed off at a
    /// later wake, once the worker has let go - never two renderers (inv. 35).
    std::uint64_t tailDeferrals() const { return tailDeferrals_.load( std::memory_order_relaxed ); }
    /// QBX-546 (playback inv. 29, plan 61 O1/O2): plans whose ADOPTION WAITED
    /// because they map a processor of a CANCELLED join member (its worker
    /// possibly still inside its last block) onto a track the pump renders
    /// and the member's mask cannot take (the output track): the pump keeps
    /// rendering the plan it holds and adopts that plan at the first wake
    /// after the worker has let go - never two renderers. Counted once per
    /// plan that waited.
    std::uint64_t joinAdoptWaits() const { return joinAdoptWaits_.load( std::memory_order_relaxed ); }
    /// QBX-488 (playback inv. 36): a DISARM WHILE THE JOIN WORKER STILL
    /// RENDERS PART OF THE DEPARTING TRACK (a re-chase, or the track's own
    /// arrival) hands the job's buffer to the tail instead of cancelling it:
    /// the tails handed a job (tailJoins(); the hand-over of the processors
    /// to the tail is counted on the tail, twLiveTail::joinHandOvers()), the
    /// plans that shrank a held re-chase's lag (retargeted on the worker,
    /// joinRetargets()), and the arriving tracks or re-chases a plan dropped
    /// from a running job (they left the plan without a tail, joinDrops()).
    std::uint64_t tailJoins()     const { return tailJoins_.load( std::memory_order_relaxed ); }
    std::uint64_t joinRetargets() const { return joinRetargets_.load( std::memory_order_relaxed ); }
    std::uint64_t joinDrops()     const { return joinDrops_.load( std::memory_order_relaxed ); }
    /// QBX-490: joinRetargets() counts a GROWN lag too (the worker holds the
    /// generator's run and plays the difference again from its history);
    /// joinGrows() counts those alone. A retarget of a job already Complete
    /// but not handed back REOPENS it (joinReopens()): the worker renders on
    /// from its frontier and the pump plays the buffer while it runs; a
    /// block the reopened job has not written yet is waited for while the RT
    /// has one queued, else silent for the job's parts (joinReopenSilent()).
    /// joinDrops() counts too a part departing under a tail already handed
    /// off (it cannot take members: nothing renders the part from there).
    std::uint64_t joinGrows()        const { return joinGrows_.load( std::memory_order_relaxed ); }
    std::uint64_t joinReopens()      const { return joinReopens_.load( std::memory_order_relaxed ); }
    std::uint64_t joinReopenSilent() const { return joinReopenSilent_.load( std::memory_order_relaxed ); }
    /// QBX-492 (playback inv. 29 as amended): plans that MOVED an arriving
    /// generator's lag while the join worker ran (retargeted: the worker holds
    /// it and plays its history, no cancel; a grow is in joinGrows() too), and
    /// jobs whose plan added a live child under one of their tracks (the pump
    /// renders it, summed from the hand-back on, faded in).
    std::uint64_t joinArrivalMoves() const { return joinArrivalMoves_.load( std::memory_order_relaxed ); }
    /// QBX-493 (shell inv. 98 item 4 as amended): alignment lines of a track
    /// that was live in the plan before (or in the job's plan, at a join's
    /// hand-back) whose delay GREW at a plan adoption (alignGrows()), and of
    /// those the ones whose new tap reached past the history the line held
    /// (alignHoles(): silence there, then a fade-in). Every live child keeps
    /// 4 s of history, so a growth within it is never a hole.
    std::uint64_t alignGrows() const { return alignGrows_.load( std::memory_order_relaxed ); }
    /// QBX-493: PLANS ARE RETIRED, NEVER DROPPED ON THE PUMP. The plan an
    /// adoption replaces (and a join's or a tail's plan let go) goes into a
    /// fixed queue of kRetireSlots; the main thread frees them with
    /// drainRetired() (SLiveMonitor's 40 ms tick; the destructor too), so
    /// their rings and scratch are never freed on the firm-deadline thread.
    /// A full queue drops the plan on the pump instead (retireOverflows()).
    /// drainRetired(): ONE draining thread (the pump's owner). Returns the
    /// plans released.
    std::size_t   drainRetired();
    std::uint64_t retirePending()   const { return retHead_.load( std::memory_order_acquire ) -
                                                   retTail_.load( std::memory_order_acquire ); }
    std::uint64_t retireOverflows() const { return retireOverflows_.load( std::memory_order_relaxed ); }
    std::uint64_t alignHoles() const { return alignHoles_.load( std::memory_order_relaxed ); }
    std::uint64_t joinNewChildren()  const { return joinNewChildren_.load( std::memory_order_relaxed ); }
    /// QBX-490, the worker's side (twLiveJoin::regrows() / heldFrames() /
    /// missingFrames()) summed over the jobs, the current one included.
    /// TEST SEAM: reads the pump's job pointer; call while the pump is idle.
    std::uint64_t joinRegrowsForTest() const;
    std::uint64_t joinHeldFramesForTest() const;
    std::uint64_t joinMissingFramesForTest() const;

    // --- QBX-499 (plan 61 M1; playback invs. 38-40): THE OWNER TABLE -------
    //
    // One owner per track of the held plan (Freeze, Pump, the join or the
    // tail job) and an override per re-chased generator (twliveowner.h). The
    // table MIRRORS each transfer at its edge (transfer_()), and the end of
    // every renderOneBlock() compares it with the membership the jobs were
    // built from, track by track and insert by insert (shadowCheck_()). A
    // disagreement is counted here and in a process-wide total that the qxa
    // runner and playback_test fail on.
    //
    // mayRender(): may `who` render track `track` (or its insert `insert`,
    // whose override wins), by the TABLE. QBX-500 (plan 61 M2, inv. 43): THE
    // PUMP'S ONE OWNERSHIP READ - every render, reposition, pre-roll, carry
    // and transport application of a track or insert on the pump asks it,
    // and nothing else. One load per track (plus the short override list).
    // Pump thread (or the harness driving it, while no wake runs).
    bool mayRender( int track, const audio::twPluginSlotProcessor *insert,
                    twLiveOwner who = twLiveOwner::Pump ) const;
    // TEST SEAM (the sweep's P5): `p`'s owner by the table (its override, or
    // the held-plan track it is an insert of); false when `p` is in neither.
    // Pump thread - read by the observer of a call the pump makes.
    bool ownerOfForTest( const audio::twPluginSlotProcessor *p, twLiveOwnerEntry &out ) const;
    // Disagreements between the table and the masks, this pump's and all
    // pumps' in the process (cumulative; resetStats() leaves them).
    std::uint64_t ownerShadowDisagreements() const
    { return ownerShadow_.load( std::memory_order_relaxed ); }
    static std::uint64_t ownerShadowDisagreementsTotal();
    // The edges mirrored, by edge and in all (cumulative).
    std::uint64_t ownerTransfers( twLiveEdge e ) const
    { return e < twLiveEdge::kCount ? ownerEdges_[(std::size_t)e].load( std::memory_order_relaxed ) : 0u; }
    std::uint64_t ownerTransfers() const;
    // The table's entries per owner and its overrides, as of the last check.
    std::uint64_t ownerCount( twLiveOwner o ) const
    { return ownerCounts_[(std::size_t)o & 3u].load( std::memory_order_relaxed ); }
    std::uint64_t ownerOverrides() const { return ownerOverrideN_.load( std::memory_order_relaxed ); }
    // Adopted plans with a duplicate track identity (twLivePlan::
    // identityDuplicates), this pump's and the process's. A gate asserts 0.
    std::uint64_t ownerIdentityDuplicates() const
    { return ownerIdDups_.load( std::memory_order_relaxed ); }
    static std::uint64_t ownerIdentityDuplicatesTotal();
    // Checks at which the pump renders a processor the join job holds (it is
    // in twLiveJoin::processors()) on a track neither masked nor the join's:
    // the masks' own predicates disagreeing. QBX-546: counted only while the
    // member's worker may still render it (a running member, or a cancelled
    // one still inside its last block) - the TWO-RENDERER count; 0 is the
    // rule (describe()'s ownerConflicts=, live_join_cancelled_to_master).
    std::uint64_t ownerPredicateConflicts() const
    { return ownerConflicts_.load( std::memory_order_relaxed ); }

private:
    void loop();
    // QBX-499: the wake itself; renderOneBlock() runs it, then the check.
    bool renderOneBlock_();
    // Apply ONE reposition: move the position, clear the request, count it,
    // open a new RUN on the ring, and tell the plan's processors to forget
    // continuity - on a kept run (keepRun) only those whose mapping changed
    // (QBX-449, keptMapping()). Pump thread only.
    // keepsTimeline (QBX-428): the reposition lands on the timeline the RT is
    // already playing, so a positional move survives it; false ends it.
    // QBX-443: on a kept run a processor whose mapping changed is CHASED here
    // (twPluginSlotProcessor::chaseLive()), not left to its next block, and
    // the miss account is opened. fellBehind: the reposition is the pump's
    // own fall-behind (no request), which keeps an open account open.
    void applyReposition( const twLivePlan &plan, offset_t want,
                          bool keepsTimeline, bool keepRun = false,
                          bool fellBehind = false );
    // QBX-453: after a call whose processors did DISCARDED work (a chase, a
    // reposition's block, a catch-up), remember where the clock stood when
    // it ended: lateness up to there is the pump's own, and is excused.
    void noteOwnWorkEnded( bool playing );
    // QBX-443: close the open miss account at the block about to be committed
    // at `pos`, if the clock has not played past it. Pump thread only.
    void settleChaseAccount( offset_t pos, length_t block, bool playing );
    // QBX-493: count one alignment line's carry (twLivePlan::kCarry*).
    void countAlignCarry( unsigned r );
    // QBX-493: hand a plan to the retire queue (pump thread; no allocation).
    void retirePlan( std::shared_ptr<const twLivePlan> &&p );
    // M10, at plan adoption: carry every delay line's history out of `prev`
    // and arm the crossfades for each line whose tap and each frozen input
    // whose read offset the new plan moved (D12). QBX-454: `skipMasked` leaves
    // the tracks the plan's tail worker is rendering alone - their lines and
    // frozen inputs are the worker's.
    // QBX-511: whether `l`, a line of plan `src`, is a worker's (the join's
    // job track in the job's plan, a masked track in the tail's plan) - then
    // an adoption copies it, never moves its ring.
    bool workerOwnsLine( const twLivePlan *src, const twLivePlan::DelayLine &l ) const;
    void carryLatencyState( const twLivePlan *prev, const twLivePlan &next,
                            bool skipMasked = false );
    // QBX-454: the tail decision at the top of a block (hand off a pending
    // tail, cancel one whose timeline this reposition leaves), and the block
    // of it the pump plays at `pos` (filled into tailScratch_; null = none).
    void decideTail( bool playing, bool reposition, bool keepRun, bool keepsTimeline,
                     bool catchUp, offset_t want );
    const float *const *tailBlockAt( offset_t pos, length_t frames, bool runOut );
    // QBX-481: a restart requested and not yet made by the worker (false once
    // it is: the restarted tail then comes in).
    bool tailRestartPending();
    // QBX-485 (playback inv. 34): THE RESTART MADE ON THIS THREAD. `handOff`:
    // the tail was just handed off at a seek (repositioned); else it is
    // restarted at `at` here. False (nothing changed) when the worker's block
    // in flight did not end in time: the caller falls back to QBX-481's
    // worker restart.
    // `seekMade`: the seek or the wrap itself (it drops the monitor's claim
    // hold); false for a re-render at a seek's own request, before it.
    bool restartTailOnPump( offset_t at, bool handOff, bool seekMade );
    // QBX-487 (playback inv. 34 as amended): A WRAP SEEN COMING. Every wake
    // that read the clock and is not itself a seek or a wrap: within the wrap
    // window of the clock's cycle end (twEngineClock::cycleEnd()), a tail
    // still pre-rendered gets the wrap hold (no claim) and a Released one is
    // asked back ahead of the wrap; out of it with no wrap made, both are
    // undone (the hold dropped, the ask withdrawn, a take-back made for
    // nothing unretake()n).
    void anticipateWrap( offset_t nf, int sampleRate );
    // QBX-449: true when insert `k` of `t` was rendered by THIS pump under
    // the plan it last rendered a block with, with the same MAPPING: the
    // same processor (not a new one at the same address), the same lag
    // (insertLin, the material's position against the block's) and the same
    // feed (whether the sequenced feed reaches it). Pump thread only.
    bool keptMapping( const twLivePlan &plan, const twLiveTrackPlan &t,
                      std::size_t k ) const;
    // QBX-442: `p` was rendered by this pump under the plan it last rendered
    // a block with (whatever its mapping). Pump thread only.
    bool renderedBefore( const audio::twPluginSlotProcessor *p ) const;
    // QBX-442 (playback inv. 24): the chain pre-roll of a reposition - which
    // tracks start over at `want` and how far back they need rendering
    // (fills preMask_, returns K; 0 = none), and the render itself.
    offset_t decidePreRoll( const twLivePlan &plan, bool keepRun, offset_t want );
    void     runPreRoll( const twLivePlan &plan, offset_t from, offset_t to );
    // QBX-460 (playback inv. 29): the join. decideJoin() - on a kept
    // reposition while playing - picks the arriving tracks the worker takes
    // (rs_.joinMask) and posts the job; adoptJoin() maps a running join onto
    // a newly adopted plan (or cancels it); joinBlockAt() is the join's part
    // of the block at `pos` (the buffered block, the hand-back, a cancelled
    // join's tracks coming back); cancelJoin() at a reposition that leaves
    // the timeline; releaseJoin() gives the tracks back to the pump.
    //
    // QBX-500 (plan 61 M2, playback inv. 43): OWNERSHIP DECIDES. Whether the
    // pump may render, reposition, pre-roll, carry or apply the transport to
    // a track or an insert is asked of the owner table alone (mayRender()).
    // What is left here is MEMBERSHIP - which tracks belong to the posted
    // job, plan data the job was built from: isJobMember(i) (the join's
    // tracks of the held plan, rs_.joinMask), read where the pump sums the
    // job's block or carries its lines at the hand-back, and
    // isJobProcessor_() (a processor of the live job, an arrival's insert or
    // a re-chased generator), read only by the shadow check and the sweep's
    // oracle - never to decide what the pump renders. Pump thread only.
    //
    // QBX-501 (plan 61 M3): the job is MEMBERS (jm_), each a twLiveJoin with
    // its own plan, buffers, owner id and pump-side state; every function
    // below works on one member (`i`) or on each. isJobMember(i) is a
    // track of ANY member; joinOf_ says which.
    bool decideJoin( const twLivePlan &plan, offset_t want );
    void adoptJoin();
    void adoptMember_( std::size_t i, int &tailClaimer, bool tailFree );
    void maskCancelled_( std::size_t i );
    // QBX-546: whether maskCancelled_() can give track `ti` of `plan` to a
    // cancelled member (the output track it cannot: masking it would
    // silence the whole lane); whether `plan` puts a processor of cancelled
    // member `i` on a track the pump renders and the mask cannot take; and
    // the adoption's wait for such a plan (true: keep the held plan this
    // wake; the plan is kept in adoptWaitPlan_ for the next one).
    static bool cancelledMaskable_( const twLivePlan &plan, std::size_t ti )
    { return (int)ti != plan.outputTrack; }
    bool cancelledOnPumpTrack_( std::size_t i, const twLivePlan &plan ) const;
    bool adoptionWaits_( std::uint64_t gen );
    void joinBlockAt( const twLivePlan &plan, offset_t pos, length_t block );
    void memberBlockAt_( std::size_t i, const twLivePlan &plan, offset_t pos, length_t block );
    void cancelJoin( const twLivePlan &plan, const char *why );
    void cancelMember_( std::size_t i, const char *why );
    void releaseJoin( std::size_t i, const twLivePlan &plan, bool forget );
    bool isJobMember( int i ) const
    { return i >= 0 && (std::size_t)i < rs_.joinMask.size() && rs_.joinMask[(std::size_t)i] != 0; }
    bool isJobProcessor_( const audio::twPluginSlotProcessor *p ) const;
    bool jobMayRender_( const audio::twPluginSlotProcessor *p ) const;   // QBX-546
    // ...and `p` is one of a live member's re-chased generators (membership:
    // the table's overrides are mirrored from it).
    bool isJobRechase_( const audio::twPluginSlotProcessor *p ) const { return rechaseMemberOf_( p ) >= 0; }
    int  rechaseMemberOf_( const audio::twPluginSlotProcessor *p ) const;
    int  procMemberOf_( const audio::twPluginSlotProcessor *p ) const;
    bool joinLive_() const;
    bool memberTaken_( std::size_t i, const audio::twPluginSlotProcessor *p ) const;
    // carryLatencyState()'s rule (inv. 43, T3): the pump carries a track's
    // delay lines and frozen offsets into the held plan when the track is its
    // own (mayRender()), and - at the hand-off plan, the tail not running
    // yet - a departing member's too, so the worker continues them.
    bool carries_( const twLivePlan &held, int track, bool tailRuns ) const
    { return mayRender( track, nullptr ) || ( !tailRuns && held.isTailMember( track ) ); }

    twLiveMixRing       &ring_;
    const twEngineClock &clock_;

    std::shared_ptr<const twLivePlan> plan_;        // guarded by planMutex_
    mutable std::mutex                planMutex_;   // NEVER taken on the pump's
                                                    // hot path: the pump keeps
                                                    // its own reference and
                                                    // re-reads only when the
                                                    // generation moves.
    std::atomic<std::uint64_t> planGen_{ 0 };

    // The pump's own copy of the plan and the position state that goes with it.
    std::shared_ptr<const twLivePlan> held_;
    std::uint64_t                     heldGen_ = 0;
    // QBX-546: a published plan whose adoption waits (adoptionWaits_()) for
    // a cancelled join member's worker, and its generation. Pump thread.
    std::shared_ptr<const twLivePlan> adoptWaitPlan_;
    std::uint64_t                     adoptWaitGen_     = 0;
    bool                              adoptWaitCounted_ = false;
    bool                              adoptWaiting_     = false;   // this wake's verdict
    // THE PER-THREAD RENDER STATE of the held plan (twliverender.h): the
    // retained frozen pages, the result buffer per track, the pointer arrays,
    // the frozen read-offset crossfades, the positional moves (QBX-428: keyed
    // by the plan track's key, CARRIED across a republish that leaves the
    // offset where it is, cleared by a reposition that does not keep the
    // timeline) and a blend scratch. Allocated on adoption, never in a block.
    twLiveRenderState rs_;
    // QBX-454: the tail the held plan carries (shared with its worker and the
    // monitor), the block of it the pump plays (planar, the tail's width x
    // the plan's block) with its pointer array, and whether this pump ran out
    // of it (then it plays none of it any more). The worker, started and
    // joined with the pump.
    std::shared_ptr<twLiveTail>   tailLive_;
    // QBX-506 (plan 61 M7): the tail worker's twLiveJob - the tail as its one
    // (Departing) member, built at the hand-off and re-posted as the same
    // object around a restart (postTail_()).
    std::shared_ptr<twLiveJob>    tailWorkJob_;
    void postTail_( std::shared_ptr<const twLivePlan> plan );
    // QBX-506: the lane's capacity-miss account (twLiveJob::MissAccount),
    // fed at the pump's late points. QBX-537: shared with the tail that
    // plays a join part (twLiveTail::setMissAccount()), which may outlive
    // the pump.
    std::shared_ptr<twLiveJob::MissAccount> missAcct_ = std::make_shared<twLiveJob::MissAccount>();
    void noteJobLate_( const twLiveJobMember &m, std::int64_t frames );
    std::vector<float>            tailScratch_;
    std::vector<const float *>    tailPtrs_;
    bool                          tailExhausted_ = false;
    twLiveTailWorker              tailWorker_;
    // QBX-481: the plan the tail was handed off with (the worker renders that
    // one; a restart re-posts it), a restart requested and not yet made (the
    // worker was inside a block), a restarted tail not heard yet at its new
    // start (it comes in when the worker has two blocks there, fading in if
    // that is past the start), and the wake the tail was last decided in
    // (decideTail() runs twice in some wakes; a seek is one decision).
    std::shared_ptr<const twLivePlan> tailPlan_;
    bool                          tailRestartWanted_ = false;
    std::uint64_t                 tailRestartBase_   = 0;
    offset_t                      tailRestartAt_     = 0;
    bool                          tailComeIn_        = false;
    std::uint64_t                 wakeSeq_           = 0;
    std::uint64_t                 tailDecidedWake_   = ~0ull;
    // QBX-485: a take-back asked of the monitor (the tail Released when a
    // seek or a wrap left its timeline); none of the old buffer is played
    // while it is pending, and the pump restarts the tail where it is once
    // the monitor has moved it on (retake()).
    bool                          tailTakeBackWanted_ = false;
    // QBX-487: the wrap hold this pump set, and a take-back it asked ahead
    // of a wrap (anticipateWrap()); cleared by the wrap's restart.
    bool                          tailWrapHeld_       = false;
    bool                          tailWrapAsked_      = false;
    offset_t                      tailTakeBackAt_     = -1;
    bool                          tailLateComeIn_     = false;
    // QBX-485: a seek's own request seen (strong, the clock not moved yet):
    // the next forward jump is that seek, never an excused catch-up.
    bool                          tailSeekExpected_   = false;
    std::uint64_t                 tailSeekExpectedWake_ = 0;
    // QBX-449: THE MAPPING EACH PROCESSOR WAS LAST RENDERED WITH. Built for
    // the plan on adoption (adoptedMap_, allocated there) and swapped into
    // renderedMap_ when the first block is rendered under that plan, so
    // renderedMap_ always describes what the processors' own runs continue -
    // however many plans were adopted in between without a block. A kept
    // reposition compares the plan against it (keptMapping()). The weak
    // handle tells a processor that died, and whose address a new one took,
    // from the one that was rendered (SLiveMonitor::isOwned_'s idiom).
    struct RenderedMapping {
        const audio::twPluginSlotProcessor           *key  = nullptr;
        std::weak_ptr<audio::twPluginSlotProcessor>   proc;
        std::uint32_t                                 lag  = 0;
        bool                                          feed = true;
    };
    std::vector<RenderedMapping> adoptedMap_;
    std::vector<RenderedMapping> renderedMap_;
    std::uint64_t                renderedMapGen_ = 0;   // the plan gen it was built for
    bool                         haveRenderedMap_ = false;
    // QBX-442: the chain pre-roll's set (per plan track, 1 = rendered) and
    // each track's need in frames. Allocated on adoption.
    std::vector<char>            preMask_;
    std::vector<std::int64_t>    preW_;
    // QBX-460: THE JOIN in flight (or handed back and kept until the next
    // adoption, so nothing is freed inside a block), the plan it renders, and
    // per held-plan track the job track it is (-1 = none). Per root (the
    // job's order) its held-plan index, a planar block scratch (widest root x
    // block) and the frames of its fade-in done; per held-plan track the
    // fade-in still owed after the hand-back (fadeFrames = none). joinTmp_:
    // decideJoin()'s per-track scratch. All allocated on adoption or in the
    // call that adopts the kept plan.
    // QBX-501 (plan 61 M3): ONE MEMBER of the job - the twLiveJoin and the
    // plan it renders, whether it is handed back (done) or cancelled, its
    // late fade-in and first sound; per root (the member's order) its
    // held-plan index, a planar block scratch (widest root x block) and the
    // frames of its fade-in done. QBX-482: per re-chase entry a planar block
    // scratch (widest x block) the pump plays from, the run's continuation at
    // the old lag for the fade-out at `want` (widest x rechaseFadeN,
    // rendered when the member is built; rechaseFadeOk 0 = none), and its
    // fade-in done; whether the fade-out has been played and whether the
    // re-chases have been heard yet. QBX-488: per re-chase entry / per root:
    // 1 = the hand-back TAIL plays it, 2 = dropped; the tail plan's track
    // (and slot) of each tail entry, and the tail that took them (held, so
    // no later tail can reuse its address while the member lives). Its owner
    // id (the table's Join entries), where its re-chase entries start in
    // rs_.subst, and what a newer member TOOK OVER from it (its release
    // skips those). All allocated in the call that builds the member or at
    // an adoption.
    struct JoinMember {
        std::shared_ptr<twLiveJoin>       join;
        std::shared_ptr<const twLivePlan> plan;
        bool                              done      = true;
        bool                              cancelled = false;
        bool                              fade      = false;   // a late join: fade in
        offset_t                          first     = -1;      // first sound, -1 = not yet
        std::vector<int>                  rootsHeld;
        std::vector<float>                scratch;
        std::vector<std::uint32_t>        rootFade;
        std::vector<float>                rechaseScratch;
        std::vector<float>                rechaseFadeOut;
        std::vector<char>                 rechaseFadeOk;
        std::vector<std::uint32_t>        rechaseRamp;
        std::size_t                       rechaseWidest = 1;
        length_t                          rechaseFadeN  = 0;
        bool                              rechaseFadedOut = false;
        bool                              rechaseHeard    = false;
        std::vector<char>                 rechaseOwner;
        std::vector<int>                  rechaseTailTrack;
        std::vector<int>                  rechaseTailSlot;
        std::vector<char>                 rootOwner;
        std::vector<int>                  rootTailTrack;
        std::shared_ptr<twLiveTail>       tailJoinOf;
        bool                              hadNewKids = false;
        std::uint16_t                     job        = 0;
        std::size_t                       substBase  = 0;
        std::vector<const audio::twPluginSlotProcessor *> taken;
        std::vector<char>                 rechTaken;
        bool live() const { return join && !done; }
    };
    static constexpr std::size_t kJoinMembers = twLiveJob::kMaxMembers;
    std::array<JoinMember, kJoinMembers> jm_;
    // The job posted to the join worker (its members are jm_'s that are not
    // cancelled), and per held-plan track the member that masks it (-1) and
    // the member's plan track it is (-1 = none); per held-plan track the
    // fade-in still owed after a hand-back (fadeFrames = none); joinTmp_:
    // decideJoin()'s per-track scratch.
    std::shared_ptr<twLiveJob>        jjob_;
    std::vector<int>                  joinOf_;
    std::vector<int>                  joinMapHeld_;
    std::size_t                       joinScratchStride_ = 0;
    std::vector<std::uint32_t>        joinPostFade_;
    std::vector<char>                 joinTmp_;
    bool                              joinStepForTest_ = false;
    twLiveTailWorker                  joinWorker_;
    std::atomic<std::uint64_t> joinHandIns_{ 0 };     // QBX-501
    std::atomic<std::uint64_t> joinCombines_{ 0 };
    std::atomic<std::uint64_t> joinTakeOvers_{ 0 };
    std::atomic<std::uint64_t> joinJobs_{ 0 };
    std::atomic<std::uint64_t> joinEarlyReads_{ 0 };
    std::atomic<std::uint64_t> joinClaimLagDone_{ 0 };
    std::atomic<std::uint64_t> joinClaimsDone_{ 0 };
    std::atomic<std::uint64_t> joinStartForgetsDone_{ 0 };
    // ...whether the pump plays a part of member `i` (else it waits for none
    // of it). QBX-500: asked of the owner table (jobPartOnPump_()).
    bool jobPartOnPump_( std::size_t i ) const;
    std::atomic<std::uint64_t> tailJoins_{ 0 };
    std::atomic<std::uint64_t> joinRetargets_{ 0 };
    std::atomic<std::uint64_t> joinDrops_{ 0 };
    std::atomic<std::uint64_t> joinGrows_{ 0 };          // QBX-490
    std::atomic<std::uint64_t> joinArrivalMoves_{ 0 };   // QBX-492
    std::atomic<std::uint64_t> alignGrows_{ 0 };         // QBX-493
    static constexpr std::uint64_t kRetireSlots = 64;     // QBX-493
    std::array<std::shared_ptr<const twLivePlan>, kRetireSlots> retired_;
    std::atomic<std::uint64_t> retHead_{ 0 }, retTail_{ 0 }, retireOverflows_{ 0 };
    std::atomic<std::uint64_t> alignHoles_{ 0 };
    std::atomic<std::uint64_t> joinNewChildren_{ 0 };
    struct ArrMove { int a; std::uint32_t lag; };
    std::vector<ArrMove>       arrMoves_;                // adoptJoin()'s scratch
    std::atomic<std::uint64_t> joinReopens_{ 0 };
    std::atomic<std::uint64_t> joinReopenSilent_{ 0 };
    std::atomic<std::uint64_t> joinRegrowsDone_{ 0 };   // folded from finished jobs
    std::atomic<std::uint64_t> joinHeldDone_{ 0 };
    std::atomic<std::uint64_t> joinMissingDone_{ 0 };
    void foldJoinStats_( std::size_t i );


    offset_t      nextPos_   = 0;
    bool          havePos_   = false;
    // QBX-538 (plan 61 §3.7): the seek run. The request (main thread, under
    // its sequence word) and, pump only, the ticket last seen, the seek run
    // armed and not adopted yet (paced on the virtual clock at its target),
    // and after the adoption the clock publication from which the real clock
    // is read again (0: now).
    std::atomic<std::uint64_t> seekReqSeq_{ 0 };
    std::atomic<std::int64_t>  seekReqAt_{ 0 };
    std::atomic<std::uint64_t> seekReqTicket_{ 0 };
    std::uint64_t seekSeenTicket_    = 0;
    bool          seekPending_       = false;
    offset_t      seekPendingAt_     = 0;
    std::uint64_t seekPendingTicket_ = 0;
    std::int64_t  seekArmedNs_       = 0;
    std::uint64_t seekAdoptSeq_      = 0;
    // The seek's reposition, owed from the wake that read its ticket until a
    // wake makes it (one that returns early - a torn clock - keeps it), and
    // the seek run armed in that wake already, before any render (the RT
    // may adopt it while this wake renders), so applyReposition() starts
    // none of its own for it.
    bool          seekRepositionOwed_ = false;
    bool          seekRunFresh_       = false;
    // QBX-545: the reposition being decided is that seek's (owed above and
    // taken by this wake): applyReposition() counts what it drops in
    // seekRunUnplayed_ and gives no input back (no QBX-530 replay).
    bool          seekRepositionNow_  = false;
    std::atomic<std::uint64_t> restartUnplayedAtSeek_{ 0 }, restartReplaysAtSeek_{ 0 };
    std::atomic<std::uint64_t> seekRuns_{ 0 }, seekRunsAdopted_{ 0 }, seekRunsLate_{ 0 },
                               seekRunsAbandoned_{ 0 }, seekRunUnplayed_{ 0 };
    // The clock as the pump reads it: the engine's, or while a seek run is
    // pending its target (QBX-538).
    twEnginePosition readClock_() const;
    bool          wasPlaying_ = false;
    std::uint64_t blockIndex_ = 0;     // blocks since the last reposition
    std::uint64_t lastSeq_    = 0;
    std::atomic<bool> repositionReq_{ false };
    std::atomic<bool> planRepositionReq_{ false };   // QBX-436
    // QBX-443: the open miss account - a kept reposition chased at chaseAt_
    // and no block has reached the ring in time since. Pump thread only.
    bool              chasePending_ = false;
    offset_t          chaseAt_      = 0;
    // QBX-453: the clock's next frame when the pump's own discarded work
    // last ended (noteOwnWorkEnded()); invalid before the first such work,
    // stopped, or after an unreadable clock. Pump thread only.
    bool              ownWorkValid_ = false;
    offset_t          ownWorkEnd_   = 0;
    // The clock's stall counter as last seen, and the input frames still owed
    // to a resync (QBX-320). Re-anchored at start(), so a stall from before
    // this run of the pump -- a different arm, a different input backlog --
    // is never "repaid" out of the new one.
    std::uint64_t     stallSeen_   = 0;
    bool              stallSynced_ = false;
    std::uint64_t     resyncDebt_  = 0;
    // The positions skipped by catch-ups and not yet repaid out of the input
    // (QBX-323). Paid together with resyncDebt_, after it; re-anchored at
    // start() like it.
    std::uint64_t     catchUpDebt_ = 0;
    // QBX-530: a restart's replay, owed to the next rendered block: the tag of
    // the first entry dropped unplayed, and the RT's starve count then.
    bool              replayOwed_       = false;
    std::uint64_t     replayFromTag_    = 0;
    std::uint64_t     replayStarveBase_ = 0;
    // forceLateForTest(): the request, and the clock frame the pump idles
    // until once it has been taken up (< 0 == not holding). Pump thread only.
    std::atomic<std::int64_t> lateReqForTest_{ 0 };
    // deferNextSeekForTest() (QBX-545): the request, the first wake that saw
    // the deferred ticket (0 = none yet), and the seeks so deferred.
    std::atomic<int>           seekDeferReqMs_{ 0 };
    std::int64_t               seekDeferSinceNs_ = 0;
    std::atomic<std::uint64_t> seeksDeferred_{ 0 };
    // forceTornReadsForTest(): torn readings still owed (QBX-446).
    std::atomic<std::int64_t> tornReqForTest_{ 0 };
    // forceLateCommitForTest(): the hook, armed once (QBX-447).
    std::function<void( offset_t, length_t )> lateCommitHook_;
    std::atomic<bool>          lateCommitArmed_{ false };
    std::atomic<std::uint64_t> lateCommits_{ 0 };
    std::atomic<std::uint64_t> loopPasses_{ 0 };
    offset_t          lateUntil_   = -1;
    bool              lateReleased_ = false;   // the hold ended on this call
    std::uint64_t     runId_ = 0;
    bool              loggedShallowRing_ = false;

    std::thread       thread_;
    std::atomic<bool> running_{ false };
    std::atomic<bool> stopFlag_{ false };
    // The idle wait (QBX-214). Opened before the thread starts, closed after it
    // joins; wake() from stop() so the join does not wait out a nap.
    audio::PreciseWaiter waiter_;

    std::atomic<std::uint64_t> blocks_{ 0 };
    std::atomic<std::uint64_t> repositions_{ 0 };
    std::atomic<std::uint64_t> keptRepositions_{ 0 };
    std::atomic<std::uint64_t> keptContinuities_{ 0 };
    std::atomic<std::uint64_t> earlyChases_{ 0 };       // QBX-443
    std::atomic<std::uint64_t> chaseMisses_{ 0 };       // QBX-443
    std::atomic<std::uint64_t> chaseMissFrames_{ 0 };   // QBX-443
    std::atomic<std::uint64_t> catchUps_{ 0 };
    std::atomic<std::uint64_t> excusedCatchUps_{ 0 };       // QBX-453
    std::atomic<std::uint64_t> excusedCatchUpFrames_{ 0 };  // QBX-453
    std::atomic<std::uint64_t> frozenMisses_{ 0 };
    std::atomic<std::uint64_t> shortfalls_{ 0 };
    std::atomic<std::uint64_t> ringFull_{ 0 };
    std::atomic<std::uint64_t> resyncFrames_{ 0 };
    std::atomic<std::uint64_t> resyncs_{ 0 };
    std::atomic<std::uint64_t> catchUpResyncFrames_{ 0 };
    std::atomic<std::uint64_t> restartReplays_{ 0 };          // QBX-530
    std::atomic<std::uint64_t> restartUnplayedFrames_{ 0 };
    std::atomic<std::uint64_t> restartReplayedFrames_{ 0 };
    std::atomic<std::uint64_t> restartStarvedFrames_{ 0 };
    std::atomic<std::uint64_t> forcedLateCatchUpFrames_{ 0 };
    std::atomic<std::uint64_t> tornReads_{ 0 };
    std::atomic<std::uint64_t> tailHandoffs_{ 0 };   // QBX-454
    std::atomic<std::uint64_t> tailCancels_{ 0 };    // QBX-454
    std::atomic<std::uint64_t> tailAdoptWaits_{ 0 };        // QBX-542
    std::atomic<std::uint64_t> tailAdoptWaitExpiries_{ 0 };
    std::atomic<std::uint64_t> tailRestarts_{ 0 };   // QBX-481
    std::atomic<std::uint64_t> tailRestartFadeIns_{ 0 };
    std::atomic<std::uint64_t> tailPumpRestarts_{ 0 };     // QBX-485
    std::atomic<std::uint64_t> tailPumpFrames_{ 0 };
    std::atomic<std::uint64_t> tailPumpTakeMisses_{ 0 };
    std::atomic<std::uint64_t> tailTakeBackAsks_{ 0 };
    std::atomic<std::uint64_t> tailTakeBacks_{ 0 };
    std::atomic<std::uint64_t> tailLateTakeBacks_{ 0 };
    std::atomic<std::uint64_t> tailKeptRequests_{ 0 };
    std::atomic<std::uint64_t> preRolls_{ 0 };       // QBX-442
    std::atomic<std::uint64_t> preRollTracks_{ 0 };  // QBX-442
    std::atomic<std::uint64_t> preRollFrames_{ 0 };  // QBX-442
    std::atomic<std::uint64_t> preRollReruns_{ 0 };  // QBX-476
    std::atomic<std::uint64_t> joins_{ 0 };           // QBX-460
    std::atomic<std::uint64_t> joinHandBacks_{ 0 };
    std::atomic<std::uint64_t> joinLate_{ 0 };
    std::atomic<std::uint64_t> joinCancels_{ 0 };
    std::atomic<std::uint64_t> joinWaits_{ 0 };
    std::atomic<std::uint64_t> joinFadeIns_{ 0 };
    std::atomic<std::uint64_t> joinSoundFrames_{ 0 };
    std::atomic<std::uint64_t> rechases_{ 0 };          // QBX-482
    std::atomic<std::uint64_t> rechaseFadeOuts_{ 0 };
    std::atomic<std::uint64_t> rechaseFadeIns_{ 0 };
    std::atomic<std::uint64_t> rechaseGapFrames_{ 0 };
    std::atomic<std::uint64_t> selfKeptRepositions_{ 0 };
    std::atomic<std::uint64_t> tailDeferrals_{ 0 };     // QBX-486
    std::atomic<std::uint64_t> joinAdoptWaits_{ 0 };    // QBX-546
    std::atomic<offset_t>      lastPos_{ 0 };

    // --- QBX-499 (plan 61 M1): the owner table and its mirror. Pump thread.
    // transfer_(): record track `ti`'s new owner, counting `e` (nothing when
    // it is the owner already). ownersAdopt_(): the remap by identity at an
    // adoption and the edges an adoption makes (an arm, a tail's hand-off,
    // a track leaving). observeTail_(): the monitor's claim and take-back,
    // mirrored where the pump reads the tail's state. ownersPostJoin_() /
    // ownersReleaseJoin_(): a job's post and its release. maskView_*(): the
    // owner the masks give a track / an insert now.
    void transfer_( std::size_t ti, twLiveOwnerEntry to, twLiveEdge e );
    void ownersAdopt_( bool tailChanged );
    void observeTail_();
    void ownersPostJoin_( std::size_t i, const std::vector<char> &m,
                          const std::vector<twLiveJoin::Rechase> &rech );
    void ownersReleaseJoin_( std::size_t i );
    void ownersTakeTail_();
    void ownersGiveTail_();
    twLiveOwnerEntry maskView_( std::size_t ti ) const;
    twLiveOwnerEntry maskViewInsert_( std::size_t ti, const audio::twPluginSlotProcessor *p ) const;
    twLiveOwnerEntry tableInsert_( std::size_t ti, const audio::twPluginSlotProcessor *p ) const;
    void shadowCheck_();
    twLiveOwnerTable              owners_;
    std::uint16_t                 tailJob_ = 0;   // the current tail's id (a member's: JoinMember::job)
    std::uint16_t                 jobSeq_  = 0;
    const twLiveTail             *tailSeenOf_ = nullptr;
    int                           tailSeen_   = -1;   // twLiveTail::State seen, -1 = no tail
    std::vector<int>              ownCarried_, ownLeft_;
    std::vector<twLiveOwnerEntry> ownOld_;
    std::vector<char>             ownTaken_;   // ownersTakeTail_()'s set
    bool                          ownLogged_ = false;
    std::atomic<std::uint64_t>    ownerShadow_{ 0 };
    std::atomic<std::uint64_t>    ownerEdges_[(std::size_t)twLiveEdge::kCount] = {};
    std::atomic<std::uint64_t>    ownerCounts_[4] = {};
    std::atomic<std::uint64_t>    ownerOverrideN_{ 0 };
    std::atomic<std::uint64_t>    ownerIdDups_{ 0 };
    std::atomic<std::uint64_t>    ownerConflicts_{ 0 };

};

#endif  // _TW_LIVE_PUMP_H_
