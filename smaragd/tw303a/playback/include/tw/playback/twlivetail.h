#ifndef _TW_LIVE_TAIL_H_
#define _TW_LIVE_TAIL_H_

#include "tw/core/twtypes.h"
#include "tw/devices/precise_waiter.h"
#include "tw/playback/twlivejob.h"
#include "tw/playback/twliverecord.h"
#include "tw/playback/twliverender.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class twLivePlan;
class twLiveJoin;

// THE PRE-RENDERED HAND-BACK TAIL (QBX-454, design S; playback inv. 22; the
// author's handback-tail-is-pre-rendered-no-second-renderer). Since QBX-506
// (plan 61 M7) the DEPARTING member of a twLiveJob (twlivejob.h): the tail
// worker's instance holds it alone, its direction is set to Departing at the
// hand-off, and only a Departing member is handed to the freeze side through
// the monitor's claim (claimForHandBack()).
//
// During a disarm while playing, the departing members used to be rendered by
// the pump as the tail WHILE the freeze path re-froze the same instances: each
// freeze render moved the generator's run, the pump's next tail block
// repositioned and pre-rolled up to 4 s on the live thread - a phase step in
// the ring's own copy (QBX-445) and late blocks (the staying track starved,
// QBX-440). Design S: at the disarm, while the departing processors are STILL
// live-owned, the pump hands them to its tail worker at a block boundary; the
// worker renders them ahead of the clock into this buffer - up to the 4 s tail
// cap, or until their output is silent when nothing in them is fed by events -
// and the pump plays the buffer where it would have summed them, rendering
// nothing on them. When the worker is done the monitor releases them and the
// freeze path has them to itself.
//
// One tail per hand-back. Built on the MAIN thread (the buffer is allocated
// there), handed off by the PUMP (handOff(), at a plan adoption), rendered by
// the WORKER, played by the pump, and polled by the monitor (finished()).
//
//   Pending  -> Running    the pump handed it off at `startPos()` (at a
//                          seek or a wrap while playing: at the new
//                          position, repositioned - QBX-481)
//   Pending  -> Cancelled  handed off never: not playing
//   Running  -> Complete   the worker reached the cap, or silence
//   Complete -> Released   the monitor CLAIMED it for the hand-back
//                          (claimForHandBack()): the members go back to the
//                          freeze path; the pump plays the buffer on
//   Running,
//   Complete -> Restart    QBX-481: a seek or a loop wrap while the worker
//                          still holds the members (requestRestart(), the
//                          pump, naming the position it renders next): none
//                          of the old buffer is played from here ...
//   Restart  -> Running    ... and the WORKER, at its next block, starts the
//                          buffer over at that position and repositions the
//                          members there (forgets their continuity, pre-rolls
//                          their chain) before it renders on. A newer request
//                          that arrives meanwhile is taken the same way. The
//                          monitor may hold a tail in Restart without a
//                          position (QBX-485: a tail it took back, retake()):
//                          the worker then waits for the pump's.
//   any      -> Cancelled  cancel(): a transport edge, the pump ran out of
//                          it before its end, or the monitor finished the
//                          hand-back early. (QBX-481 also ended it at a seek
//                          or a wrap after the hand-back; QBX-485 takes it
//                          back instead, below.) The pump stops playing it at
//                          once and the worker lets go.
// The monitor's claim and the pump's restart are both a compare-exchange from
// Complete, so exactly one wins: the members are either handed back or
// repositioned on the worker, never both (handback-tail-is-pre-rendered-no-
// second-renderer).
//
// QBX-485 (playback inv. 34; the author's seek-after-handback-claim-takes-
// tail-back and seek-inside-handback-no-gap):
//   - THE RESTART IS MADE BY THE PUMP, on its own thread, at the seek: it
//     takes the tail from the worker (pumpTake(): the worker's block in
//     flight is awaited and no new one starts), makes the restart and
//     renders the members itself up to two blocks past the new position
//     (pumpStep()), then gives it back (pumpRelease()) and re-posts it. So
//     the departing track sounds from the first block after the seek, like
//     a track the pump renders - one renderer at a time, never two.
//   - THE CLAIM HOLD: a seek the monitor is told of before the pump sees it
//     (holdForSeek()) keeps claimForHandBack() from succeeding until the
//     pump has made the seek's restart (it calls dropSeekHold() then) or the
//     monitor's bound runs out (kSeekHoldMaxMs), so a cheap tail that
//     completes in 10 ms is not handed back under a seek in flight.
//   Released -> Restart    a seek or a wrap AFTER the claim TAKES THE MEMBERS
//                          BACK: the pump asks (requestTakeBack(), naming
//                          where it is; it plays none of the old buffer from
//                          there), or the monitor does it itself at a seek
//                          it is told of; the monitor re-owns the members
//                          (the freeze path's render in flight awaited by
//                          the slot's own lock, the arm order) and only then
//                          moves the tail on (retake()), and the pump makes
//                          the restart as above.
//
// QBX-487 (playback inv. 34 as amended): A WRAP IS SEEN COMING. Nobody
// announces a loop wrap, but its position is known (twEngineClock::
// cycleEnd()). While the RT is within the pump's wrap window of the cycle end:
//   - THE WRAP HOLD (holdForWrap()): a tail still pre-rendered is not
//     claimed - claimForHandBack() fails, as under a seek's hold - so the
//     wrap finds it the tail's and the pump restarts it there;
//   - a tail already Released is ASKED BACK AHEAD of the wrap
//     (requestTakeBack(), the pump), the old buffer playing on meanwhile; the
//     monitor takes the members back at its poll (Released -> Restart with
//     no position, as at an announced seek), and the wrap's restart is the
//     seek's: no gap, no fade.
//   Restart  -> Complete   unretake(), PUMP: the wrap a take-back was made
//                          for never came (the cycle switched off or moved):
//                          the old buffer, which nobody renders, is complete
//                          again and the monitor hands the members back once
//                          more. Only with no position named.
class twLiveTail final : public twLiveJobMember {
public:
    enum class State : int { Pending = 0, Running = 1, Complete = 2, Cancelled = 3,
                             Released = 4, Restart = 5 };

    // `capFrames` is rounded up to whole blocks of the plan the tail is handed
    // off with; `fadeFrames` is the fade the worker puts on the buffer's end
    // when it stops at the cap (and the pump on its run-out fallback);
    // `mayEndOnSilence`: nothing the tail renders is fed by events, so once its
    // output has been silent for `silentFrames` (and the monitored input has
    // ended) nothing will come back.
    twLiveTail( idx_t channels, length_t capFrames, std::uint32_t fadeFrames,
                bool mayEndOnSilence, length_t silentFrames );
    ~twLiveTail();

    twLiveTail( const twLiveTail & )            = delete;
    twLiveTail &operator=( const twLiveTail & ) = delete;

    // twLiveJobMember (QBX-506): the tail worker's instance steps it alone,
    // whatever its state (memberStep() is renderBlock(); it never naps).
    bool memberReady() const override
    {
        const State s = state();
        return s == State::Running ||
               ( s == State::Restart && restartTo_.load( std::memory_order_acquire ) >= 0 );
    }
    bool memberStep( const twLivePlan &plan, bool & ) override { return renderBlock( plan ); }
    bool memberFinished() const override { return finished(); }
    void memberCancel() override { cancel(); }
    std::uint64_t memberProgress() const override
    { return (std::uint64_t)written() + preFrames_.load( std::memory_order_relaxed ); }

    State    state() const { return (State)state_.load( std::memory_order_acquire ); }
    // Done with the processors and with rendering: Complete, Released or
    // Cancelled. (Complete alone may still be restarted by the pump: the
    // monitor hands the members back only after claimForHandBack().)
    bool     finished() const
    {
        const State s = state();
        return s == State::Complete || s == State::Cancelled || s == State::Released;
    }
    // The pump plays the buffer in these states. Restart included: until the
    // pump has named the restart's position (and it stops playing the old
    // buffer itself), the old buffer is the timeline the pump still renders -
    // the monitor's hold at a seek reaches the tail before the RT's clock has
    // moved.
    bool     playable() const
    {
        const State s = state();
        return s == State::Running || s == State::Complete || s == State::Released ||
               s == State::Restart;
    }
    offset_t startPos() const  { return start_.load( std::memory_order_acquire ); }
    // Frames of the buffer the worker has published, from startPos(). Acquire:
    // every frame below it may be read.
    length_t written() const   { return written_.load( std::memory_order_acquire ); }
    length_t capFrames() const { return cap_; }
    idx_t    channels() const  { return channels_; }
    std::uint32_t fadeFrames() const { return fade_; }
    // QBX-505 (plan 61 M6): THE TAIL'S RECORD - the departing members' sum
    // at the parent's width, a STREAM record (a sum) indexed by the block
    // position the pump plays it at, its run from startPos() (a restart
    // begins a new run there). Written by the tail's renderer only (the
    // worker, or the pump holding it: pumpTake()); read by the pump only
    // through readAhead() with [startPos(), startPos() + written()), the
    // bounds published after the frames.
    const twLiveOutputRecord &record() const { return rec_; }

    // ANY THREAD. See the state table above.
    void cancel();
    // MAIN THREAD (the monitor), before it hands the members back: Complete
    // -> Released. True when the hand-back may go ahead (Released, or
    // Cancelled); false while the tail is Pending, Running or Restart - a
    // restart the pump made at a seek or a wrap won, and the worker renders
    // the members again (QBX-481).
    bool claimForHandBack();
    // ANY THREAD (QBX-481): a seek or a loop wrap while the worker still
    // holds the members - the pump at the reposition, naming `at` (the
    // position it renders next), or the monitor at a seek it was told of
    // (`at` < 0: hold it for the pump's, so that the monitor's own poll
    // cannot claim it first). Running, Complete or Restart -> Restart; true
    // when the tail is in Restart now. The worker makes the restart at its
    // next block; the pump re-posts the tail so that it does.
    bool requestRestart( offset_t at = -1 );
    // QBX-485: THE CLAIM HOLD (see the state table). Any thread.
    void holdForSeek()  { seekHold_.store( true, std::memory_order_seq_cst ); }
    void dropSeekHold() { seekHold_.store( false, std::memory_order_seq_cst ); }
    bool seekHeld() const { return seekHold_.load( std::memory_order_seq_cst ); }
    // QBX-487: THE WRAP HOLD (see the state table). Pump thread sets and
    // drops it; anyone reads it. Apart from the seek's, so that neither
    // drops the other's.
    void holdForWrap()
    {
        if( !wrapHold_.exchange( true, std::memory_order_seq_cst ) )
            wrapHolds_.fetch_add( 1, std::memory_order_relaxed );
    }
    void dropWrapHold() { wrapHold_.store( false, std::memory_order_seq_cst ); }
    bool wrapHeld() const { return wrapHold_.load( std::memory_order_seq_cst ); }
    // QBX-485: A SEEK OR A WRAP AFTER THE CLAIM. PUMP: the tail is Released,
    // and the reposition left its timeline at `at` - the members must be
    // taken back. True (the position kept, the latest wins) when Released.
    bool requestTakeBack( offset_t at );
    // MONITOR: the position the pump asked a take-back at, or -1 (none, or
    // no longer Released).
    offset_t takeBackWanted() const
    {
        return state() == State::Released ? takeBackTo_.load( std::memory_order_seq_cst ) : -1;
    }
    // MONITOR, with the members live-owned again: Released -> Restart at
    // `at` (-1: the pump names it, as at any restart). False when not
    // Released (cancelled meanwhile).
    bool retake( offset_t at = -1 );
    // QBX-487, PUMP: a take-back asked ahead of a wrap that did not come.
    // withdrawTakeBack(): still Released, the ask is dropped (the monitor
    // may already be taking it back: then unretake() follows). unretake():
    // Restart with no position -> Complete (the old buffer as it was; the
    // monitor claims it again). False when not in that state.
    void withdrawTakeBack() { takeBackTo_.store( -1, std::memory_order_seq_cst ); }
    bool unretake();
    // ...and their counts: wrap holds set, take-backs asked ahead of a wrap,
    // wraps that never came (unretake() or a withdrawn ask), and take-backs
    // still made late - the wrap came before the monitor answered.
    std::uint64_t wrapHolds()     const { return wrapHolds_.load( std::memory_order_relaxed ); }
    std::uint64_t wrapAsks()      const { return wrapAsks_.load( std::memory_order_relaxed ); }
    std::uint64_t wrapNoShows()   const { return wrapNoShows_.load( std::memory_order_relaxed ); }
    std::uint64_t lateTakeBacks() const { return lateTakeBacks_.load( std::memory_order_relaxed ); }
    std::uint64_t takeBacks() const { return takeBacks_.load( std::memory_order_relaxed ); }
    // QBX-485: restarts the PUMP made itself (pumpTake() .. pumpRelease()),
    // and the frames it rendered so (pre-roll included).
    std::uint64_t pumpRestarts() const { return pumpRestarts_.load( std::memory_order_relaxed ); }
    std::uint64_t pumpFrames()   const { return pumpFrames_.load( std::memory_order_relaxed ); }
    // ...and of restarts(), those that were RE-RENDERS at a seek's own request
    // (the same timeline, before the RT moved), not a seek's restart.
    std::uint64_t rerenders()    const { return rerenders_.load( std::memory_order_relaxed ); }
    // Restarts the worker has made (QBX-481), and a hand-off made at a seek.
    // Release: once it moved, startPos() and written() are the new run's.
    std::uint64_t restarts() const { return restarts_.load( std::memory_order_relaxed ); }
    // MAIN THREAD: wait until the worker has let go - not inside a block of
    // this tail and never going to start one. True when it has.
    bool waitIdle( int timeoutMs ) const;

    // --- counters (written by the pump and the worker, read by anyone) ------
    std::uint64_t framesRendered() const { return framesRendered_.load( std::memory_order_relaxed ); }
    std::uint64_t framesPlayed()   const { return framesPlayed_.load( std::memory_order_relaxed ); }
    std::uint64_t blocksPlayed()   const { return blocksPlayed_.load( std::memory_order_relaxed ); }
    // Pump wakes that rendered nothing because the next tail block was not
    // there yet and the RT still had a block queued: waiting for the worker.
    std::uint64_t waits()          const { return waits_.load( std::memory_order_relaxed ); }
    // The pump reached the end of what the worker had published before the
    // buffer was complete, with no slack left: it faded out the last block it
    // had (the run-out fallback) - or, with none at all, went without.
    std::uint64_t runOutFades()    const { return runOutFades_.load( std::memory_order_relaxed ); }
    std::uint64_t starved()        const { return starved_.load( std::memory_order_relaxed ); }
    bool          endedOnSilence() const { return silenceEnd_.load( std::memory_order_relaxed ); }
    bool          cappedEnd()      const { return capEnd_.load( std::memory_order_relaxed ); }
    std::uint64_t frozenMisses()   const { return frozenMisses_.load( std::memory_order_relaxed ); }

    // PROCESS-WIDE totals over every tail (assert-render-policy reads them,
    // like the ownership counters): frames the workers rendered into tails,
    // frames the pumps played out of them, run-outs (faded or starved).
    static std::uint64_t totalFramesRendered();
    static std::uint64_t totalFramesPlayed();
    static std::uint64_t totalRunOuts();
    static void          resetTotalsForTest();

    // --- QBX-488 (playback inv. 36): THE JOIN'S BUFFER IN THE TAIL ---------
    // The author's `disarm-mid-rechase-hands-join-buffer-to-tail`: a track
    // disarmed while the pump's JOIN WORKER still renders part of it - its
    // generator's re-chase (inv. 33), or the whole track when it is still
    // ARRIVING (inv. 29) - is handed to this tail with that job left
    // running. The tail renders the rest of the departing members on time
    // and, in place of the job's processors, plays the job's buffer: nothing
    // while the job runs (the generator's gap, as the pump would have had
    // it), then the buffer up to the job's frontier, faded in when first
    // heard past the job's start - and AT THE FRONTIER THE JOIN HANDS THE
    // PROCESSORS TO THE TAIL, which renders them from there on, continuing
    // the job's run: no second chase, never two renderers.
    //   joinHandOvers()      hand-overs at the frontier
    //   joinLateHandOvers()  ... made past it (the job gave up, or was
    //                        cancelled: the processors' own continuity rule
    //                        decides - counted, never hidden)
    //   joinGapFrames()      from the job's start (or the hand-off) to the
    //                        first block of the job's buffer heard here
    //   joinWaits()          worker wakes that rendered nothing, waiting for
    //                        the job while the pump had blocks of the tail
    //                        in hand (kJoinAheadBlocks)
    //   joinSilentBlocks()   blocks rendered without the job's processors
    //                        (the job still running and the pump needing them)
    std::uint64_t joinHandOvers()     const { return joinHandOvers_.load( std::memory_order_relaxed ); }
    std::uint64_t joinLateHandOvers() const { return joinLateHandOvers_.load( std::memory_order_relaxed ); }
    std::uint64_t joinGapFrames()     const { return joinGapFrames_.load( std::memory_order_relaxed ); }
    std::uint64_t joinWaits()         const { return joinWaits_.load( std::memory_order_relaxed ); }
    std::uint64_t joinSilentBlocks()  const { return joinSilentBlocks_.load( std::memory_order_relaxed ); }
    // QBX-537 (playback inv. 29's account): the frames of the join part
    // first heard here past the join member's DEADLINE (O9's: an arrival's
    // `want`, a re-chase's `want` + its margin) - the twin of the pump's
    // "first heard past its deadline" late point, counted where joinGapFrames()
    // is, into the pump's account (setMissAccount()), classified by the
    // JOIN member's stamp (its worker, the join worker, ran a disjoint member
    // while it was ready: a capacity miss; else a resource miss).
    std::uint64_t joinLateFrames()    const { return joinLateFrames_.load( std::memory_order_relaxed ); }
    // PUMP THREAD, before attachJoin() (published with the hand-off).
    void setMissAccount( std::shared_ptr<twLiveJob::MissAccount> a ) { missAcct_ = std::move( a ); }
    // The tail holds a job's processors (attached and not handed over).
    bool          joinHeld() const { return joinAttached_.load( std::memory_order_seq_cst ) &&
                                            !joinGone_.load( std::memory_order_seq_cst ); }
    // How far ahead of the pump's block the tail renders without the job's
    // part while the job runs: the run-out rule needs two written past the
    // pump's block, and one more is the worker's slack (a block of the other
    // departing members). Each block of it is a block of the departing
    // part's gap the pump would not have had (measured: playback_test
    // QBX-486/488, 2 blocks more than QBX-482's own re-chase).
    static constexpr int kJoinAheadBlocks = 3;
    // PUMP THREAD: the block of the tail the pump plays now (tailBlockAt()).
    // QBX-506: it is also the tail's DEADLINE (O9's, accounting only).
    void setPumpAt( offset_t pos ) { pumpAt_.store( pos, std::memory_order_release ); setDeadline( pos ); }
    // ANY THREAD (QBX-527): that block's position, -1 before the pump played
    // one. The Closure hand-back reads it to find where the plan without the
    // departing members will read their frozen roots (SLiveMonitor).
    offset_t pumpAt() const { return pumpAt_.load( std::memory_order_acquire ); }

    // TEST SEAM (process-wide): every tail BUILT afterwards caps its buffer at
    // `frames` (0 = off), so a run-out before the re-summed page lands can be
    // forced. A qxa sets it through `set-live-tail-cap`.
    static void     setCapForTest( length_t frames );
    static length_t capForTest();
    // TEST SEAM (QBX-481, process-wide): the worker renders a tail no faster
    // than `speed` x realtime (it sleeps after each block; 0 = off), as a
    // heavy departing instrument would, so the pre-render stage lasts long
    // enough for a seek or a loop wrap to land inside it. A qxa sets it
    // through `set-live-tail-pace`.
    static void   setPaceForTest( double speed );
    // TEST SEAMS (QBX-498, plan 61 §3.4) for the two real waiting loops,
    // pumpTake() and waitIdle(), process-wide:
    //   * UNBOUNDED: a wait ends only when the worker lets go (up to a 2 s
    //     hang limit, past which it gives up and counts waitHangsForTest());
    //   * FORCED TIMEOUT: the `nth` wait from now that finds the worker busy
    //     takes its timeout path at once (0: none);
    //   * blockedWaitsForTest(): waits that found the worker busy - the
    //     sweep's "the wake reports itself blocked on the worker";
    //   * waitTimeoutsForTest(): waits whose (bounded) budget ran out.
    static void          setUnboundedWaitsForTest( bool on );
    static void          forceWaitTimeoutForTest( int nth );
    static std::uint64_t blockedWaitsForTest();
    static std::uint64_t forcedTimeoutsForTest();
    static std::uint64_t waitTimeoutsForTest();
    static std::uint64_t waitHangsForTest();
    static void          resetWaitCountersForTest();
    static double paceForTest();

private:
    friend class LiveGraphPump;
    friend class twLiveTailWorker;

    // PUMP THREAD, at the adoption of a plan carrying this tail: the departing
    // tracks' run continues at `start` on the worker. `plan` is the plan the
    // pump adopted (the worker renders its masked tracks: their scratch and
    // delay lines are the worker's from here, and the worker holds the plan
    // until it lets go - see twLiveTailWorker::post()); `from` is the pump's
    // render state for that plan, whose masked frozen inputs the worker
    // carries on. Allocates the worker's state (a plan adoption). False when
    // not Pending.
    // `reposition` (QBX-481): the hand-off is at a seek or a wrap - the
    // worker repositions the members at `start` (as at a restart).
    bool handOff( offset_t start, const twLivePlan &plan, const twLiveRenderState &from,
                  bool reposition = false );
    // QBX-488: PUMP THREAD, before handOff() (Pending): the tail plays `job`
    // for these processors of the tail plan. `rechase`: (job re-chase entry,
    // tail-plan track, slot); `roots`: (job root, tail-plan track) - an
    // arriving track whose whole subtree departs. `jobPlan`: the plan the
    // job renders (its delay lines are carried at the hand-over; null when
    // it cannot be held: then no roots). `fadeOut`: the pump's fade-out of
    // the re-chases at the job's start, for those with `fade` set, one after
    // another (each its job channels x `fadeN` frames, planar), played by
    // the tail when the hand-off is at that start. Allocates (the call that
    // hands off).
    // `ramp`: the frames of the fade-in the pump already played of it.
    // QBX-505 (plan 61 M6): THE HAND-OVER PASSES A RECORD - each part names
    // the job's record the tail plays it from (`rec`: the re-chase's record
    // of its assembled block, or the root's output record), read through the
    // job's published frontier like the pump's read.
    struct JoinRechase { std::size_t e = 0; int track = -1; int slot = -1; bool fade = false;
                         std::uint32_t ramp = 0; const twLiveOutputRecord *rec = nullptr; };
    struct JoinRoot {
        std::size_t r = 0;
        const twLiveOutputRecord *rec = nullptr;
        int         track = -1;
        // (tail-plan track, job-plan track) for the root and every track
        // under it: the tail renders none of them until the hand-over.
        std::vector<std::pair<int, int> > sub;
        std::uint32_t ramp = 0;
    };
    void attachJoin( std::shared_ptr<twLiveJoin> job, std::shared_ptr<const twLivePlan> jobPlan,
                     std::vector<JoinRechase> rechase, std::vector<JoinRoot> roots,
                     const twLivePlan &plan, std::vector<float> fadeOut, length_t fadeN,
                     bool pumpHeard = false, bool pumpFade = false );
    // QBX-488: THE RENDERER OF THE TAIL (the worker, or the pump holding
    // it: pumpTake()): a seek or a wrap restarts the tail with the job
    // cancelled - the processors are the tail's again once the job's worker
    // has let go (true), and the restart repositions them as every member.
    // False: the job's worker is still inside a block.
    bool dropJoinForRestart();
    // WORKER THREAD: render the next block of `plan` (the one handed off).
    // False when there is nothing more to do (finished, or not Running), or
    // while the pump holds the tail (pumpTake()).
    bool renderBlock( const twLivePlan &plan );
    // QBX-485: THE PUMP RENDERS IT ITSELF at a seek. pumpTake(): from here
    // the worker starts no block of this tail, and the one in flight is
    // awaited (at most `timeoutUs`; false - and nothing held - when it
    // did not end by then). pumpStep(): one renderBlock() on the pump's
    // thread, the worker's work exactly (the restart, the reposition and its
    // pre-roll, one block), never paced. pumpRelease(): the worker may again.
    bool pumpTake( int timeoutUs );
    // QBX-542 (plan 61 O8, playback inv. 22): THE ADOPTION'S WAIT. A plan
    // that drops this tail while the worker is inside a block waits, on the
    // pump, for that block to end (the backstop: the monitor never publishes
    // such a plan before the worker is done). Idle: the worker was not in a
    // block, no wait. Ended: waited, and the block ended. Expired: the
    // budget (kAdoptWaitSpins yields; the QBX-498 seam's hang limit when the
    // waits are unbounded) ran out with the worker still in its block, and
    // the adoption goes on. A wait that waits is a counted one for the
    // sweep's park (blockedWaitsForTest()); it takes no forced timeout.
    // `waits` (the pump's tailAdoptWaits_) is counted BEFORE the wait, so a
    // test's parked worker can be released on it, as the sweep's park is.
    enum class AdoptWait { Idle, Ended, Expired };
    static constexpr int kAdoptWaitSpins = 50000;
    AdoptWait pumpAwaitBlockEnd( std::atomic<std::uint64_t> &waits );
    bool pumpStep( const twLivePlan &plan ) { return renderBlockImpl( plan ); }
    void pumpRelease() { pumpHeld_.store( false, std::memory_order_seq_cst ); }
    bool renderBlockImpl( const twLivePlan &plan );

    // The pump's own bookkeeping, pump thread only.
    void notePlayed( length_t frames );
    void noteWait()   { waits_.fetch_add( 1, std::memory_order_relaxed ); }
    void noteRunOut( bool faded );

    const idx_t         channels_;
    length_t            cap_;
    const std::uint32_t fade_;
    const bool          mayEndOnSilence_;
    const length_t      silentFrames_;
    // The record's storage (allocated on the main thread), the record
    // (QBX-505), and the block the sum is assembled in before it is written
    // (sized at handOff(), with the worker's other state).
    std::vector<float>  buf_;
    twLiveOutputRecord  rec_;
    std::vector<float>  blk_;
    std::vector<const float *> blkPtrs_;

    std::atomic<int>      state_{ (int)State::Pending };
    std::atomic<offset_t> start_{ 0 };
    std::atomic<length_t> written_{ 0 };
    // The worker is inside renderBlock() (see waitIdle()).
    mutable std::atomic<bool> busy_{ false };
    // QBX-485: the pump holds the tail (pumpTake()); the worker starts nothing.
    std::atomic<bool>     pumpHeld_{ false };
    // QBX-485: the claim hold, and the pump's take-back position (-1: none).
    std::atomic<bool>     seekHold_{ false };
    std::atomic<offset_t> takeBackTo_{ -1 };
    std::atomic<std::uint64_t> takeBacks_{ 0 };
    std::atomic<std::uint64_t> pumpRestarts_{ 0 };
    std::atomic<std::uint64_t> pumpFrames_{ 0 };
    std::atomic<std::uint64_t> rerenders_{ 0 };
    // QBX-487: the wrap hold and its counters (see holdForWrap()).
    std::atomic<bool>          wrapHold_{ false };
    std::atomic<std::uint64_t> wrapHolds_{ 0 };
    std::atomic<std::uint64_t> wrapAsks_{ 0 };
    std::atomic<std::uint64_t> wrapNoShows_{ 0 };
    std::atomic<std::uint64_t> lateTakeBacks_{ 0 };

    // Worker-owned while Running (set by handOff() before the state moves).
    // The PLAN is not held here: the plan holds the tail, so the worker holds
    // the plan beside its job and no cycle can outlive either.
    twLiveRenderState                 rs_;
    length_t                          silentRun_ = 0;
    // QBX-481: the worker's reposition at a restart (or a hand-off at a seek):
    // set by the pump before the state moves to Running, done by the
    // worker's first block after it. Then the chain pre-roll over
    // [preFrom_, start) (inv. 24's formula on the masked tracks), its
    // restart rerun (inv. 25) included.
    bool                              rerun_      = false;
    bool                              pre_        = false;
    offset_t                          prePos_     = 0;
    offset_t                          preFrom_    = 0;
    int                               prePass_    = 0;
    std::uint64_t                     preRestarts0_ = 0;
    std::vector<char>                 preMask_;     // the plan's tailMask, sized at handOff()
    std::atomic<std::uint64_t>        preFrames_{ 0 };
    std::atomic<std::uint64_t>        restarts_{ 0 };
    // The position a requested restart starts at (-1: none named yet).
    std::atomic<offset_t>             restartTo_{ -1 };

    std::atomic<std::uint64_t> framesRendered_{ 0 };
    std::atomic<std::uint64_t> framesPlayed_{ 0 };
    std::atomic<std::uint64_t> blocksPlayed_{ 0 };
    std::atomic<std::uint64_t> waits_{ 0 };
    std::atomic<std::uint64_t> runOutFades_{ 0 };
    std::atomic<std::uint64_t> starved_{ 0 };
    std::atomic<std::uint64_t> frozenMisses_{ 0 };
    std::atomic<std::uint64_t> shortfalls_{ 0 };
    std::atomic<bool>          silenceEnd_{ false };
    std::atomic<bool>          capEnd_{ false };

    // QBX-488: the job whose buffer the tail plays (attachJoin()). Set on
    // the pump before the hand-off; then the worker's (or the pump's while
    // it holds the tail). joinAttached_/joinGone_ are read by anyone
    // (waitIdle(), cancel(), the pump).
    std::shared_ptr<twLiveJoin>       join_;
    std::shared_ptr<const twLivePlan> joinPlan_;
    std::vector<JoinRechase>          joinRechase_;
    std::vector<JoinRoot>             joinRoots_;
    std::vector<float>                joinScratch_;     // (rechases + roots) x widest x block
    std::size_t                       joinWidest_ = 1;
    std::vector<float>                joinFadeOut_;     // rechases x widest x joinFadeN_
    length_t                          joinFadeN_  = 0;
    std::vector<std::uint32_t>        joinRamp_;        // per rechase + root: fade-in done
    bool                              joinHeard_  = false;
    bool                              joinFade_   = false;
    bool                              joinFadeOutDone_ = false;
    std::atomic<bool>                 joinAttached_{ false };
    std::atomic<bool>                 joinGone_{ false };
    std::atomic<bool>                 joinAbandoned_{ false };
    std::atomic<offset_t>             pumpAt_{ -1 };
    // A wake that waited for the job (renderBlock() naps outside busy_).
    bool                              joinWaited_ = false;
    std::atomic<std::uint64_t> joinHandOvers_{ 0 };
    std::atomic<std::uint64_t> joinLateHandOvers_{ 0 };
    std::atomic<std::uint64_t> joinGapFrames_{ 0 };
    std::atomic<std::uint64_t> joinWaits_{ 0 };
    std::atomic<std::uint64_t> joinSilentBlocks_{ 0 };
    std::atomic<std::uint64_t> joinLateFrames_{ 0 };
    std::shared_ptr<twLiveJob::MissAccount> missAcct_;   // QBX-537
    void noteJoinHeard_( offset_t pos );
    // The job's part of the block at `pos` (worker or the pump holding the
    // tail): fills rs_.subst / rs_.joinMask / rs_.joinBlk. False: wait - the
    // job's worker is in a block of a cancelled job, or the pump has the
    // blocks before this one in hand.
    bool joinBlock( const twLivePlan &plan, offset_t pos, length_t n );
    void joinHandOver( const twLivePlan &plan, offset_t pos, bool late );
    // The job lets go of the tail's processors (a cancel, a restart).
    void abandonJoin();
};

// THE PUMP'S TAIL WORKER. One raw std::thread per pump, started and joined
// with it; Qt-free (twQtFreeScope) and marked a LIVE thread
// (twRtThreadGuard::markLiveThread), because it renders live-owned processors
// - which is why only processors the pump has handed it (a tail's masked
// tracks) are ever rendered here, and never one the pump renders.
//
// It runs a twLiveJob (twlivejob.h; QBX-506, plan 61 M7): the pump runs TWO of
// these workers, one whose instance holds the hand-back tail (the Departing
// member) and one whose instance holds the arrivals and re-chases (the join's
// members), so neither job ever cancels the other, and a tail is never
// queued behind a chase (plan 61 A7). A job is posted as a twLiveWorkerJob.
class twLiveTailWorker {
public:
    twLiveTailWorker() = default;
    ~twLiveTailWorker() { stop(); }

    twLiveTailWorker( const twLiveTailWorker & )            = delete;
    twLiveTailWorker &operator=( const twLiveTailWorker & ) = delete;

    void start();
    // Joins. A job still running is CANCELLED first (its processors go back to
    // whoever releases them; the pump stopping means the lane is closing).
    void stop();
    bool running() const { return running_.load( std::memory_order_acquire ); }

    // PUMP THREAD: run `job` next, rendering `plan` (the plan it was handed off
    // with, held until the worker lets go of the job). A job it replaces that
    // is not finished is cancelled. A bounded lock and a wake; no allocation.
    void post( std::shared_ptr<twLiveWorkerJob> job, std::shared_ptr<const twLivePlan> plan );

    // TEST SEAM: render up to `blocks` blocks of the posted job on the CALLING
    // thread (marked live for the duration, as the worker's own thread is).
    // For a deterministic harness that drives the pump with renderOneBlock()
    // and no threads. Returns the blocks rendered.
    int stepForTest( int blocks );
    // TEST SEAM (QBX-501): one step() whatever the job's state - the
    // threaded loop's step that lets a finished job go (stepForTest() stops
    // before it). True while the worker still holds a job afterwards.
    bool idleStepForTest();

    // Blocks rendered over the worker's life (all jobs), for a gate.
    std::uint64_t blocksRendered() const { return blocks_.load( std::memory_order_relaxed ); }

private:
    void loop();
    bool step();

    std::mutex                        m_;
    std::shared_ptr<twLiveWorkerJob>  job_;       // guarded by m_
    std::shared_ptr<const twLivePlan> jobPlan_;   // guarded by m_
    std::uint64_t                     postSeq_ = 0;   // guarded by m_ (QBX-481)
    std::thread                 thread_;
    std::atomic<bool>           running_{ false };
    std::atomic<bool>           stopFlag_{ false };
    audio::PreciseWaiter        waiter_;
    std::atomic<std::uint64_t>  blocks_{ 0 };
};

#endif  // _TW_LIVE_TAIL_H_
