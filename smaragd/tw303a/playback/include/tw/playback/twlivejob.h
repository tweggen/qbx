#ifndef _TW_LIVE_JOB_H_
#define _TW_LIVE_JOB_H_

#include "tw/core/twtypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class twLivePlan;
namespace audio { class twPluginSlotProcessor; }

// ONE LIVE WORKER JOB (QBX-506, plan 61 M7, §3.3 and §3.6; playback inv. 29's
// job rule and its direction table).
//
// Work the pump hands to one of its two workers (twLiveTailWorker) to render
// ahead of the clock, off its critical path, into records it plays. Until M7
// there were two kinds of job with their own scheduling: the hand-back TAIL
// (twLiveTail, posted alone) and the arriving tracks' JOIN (twLiveJoin, as
// the members of a twLiveJoinJob). They are now MEMBERS of one job,
// twLiveJob, each with a DIRECTION:
//
//   Arriving   chase, pre-roll and render ahead from `want`; handed back to
//              the pump at its frontier                       (twLiveJoin)
//   Re-chased  a staying generator rendered alone, substituted into the
//              pump's chain; it fades out and back in         (twLiveJoin)
//   Departing  render ahead from the hand-off up to the 4 s cap or silence;
//              handed to the freeze side through the monitor's claim
//                                                              (twLiveTail)
//
// TWO WORKER THREADS STAY (plan 61 A7, §9 Q5): one twLiveJob instance runs
// on each - the join worker's holds the Arriving and Re-chased members, the
// tail worker's holds the one Departing member. A member that CHANGES
// DIRECTION (a re-chased or arriving part disarmed while its job renders it,
// inv. 36) moves to the other worker's instance by passing its records
// (twLiveTail::attachJoin()): it is never rendered by both, and it is never
// chased again.
//
// Each member carries, as explicit fields:
//   - its DIRECTION (above);
//   - its RELEASE position: the position the pump handed it over at (an
//     arrival's or re-chase's `want`, a tail's start - moved by a restart);
//   - its DEADLINE (O9's, for ACCOUNTING ONLY, never for picking): an
//     arrival's is `want`, a re-chase's the end of inv. 33's bound as the job
//     controls it (`want` + the margin's blocks), a tail's the pump's read
//     position;
//   - the RESOURCES it holds: the processors it renders (exclusive; plan 61
//     §3.6's resource table).
//
// THE PICK RULE (M3's, defined in plan 61 §3.6, unchanged): among the members
// that are ready, workerStep() takes the class first by O10 - Departing, then
// Re-chased, then Arriving (the class that sheds last is served first) - and
// within a class ROUND-ROBIN, one step each in turn. A member that only waits
// ahead of the pump (a nap) gives its turn to the next.
//
// THE CAPACITY-MISS ACCOUNT (the counter plan 61 M9's entry criterion reads):
// whenever the worker runs a step of a member, every OTHER member of the same
// instance that was ready meanwhile and holds none of its resources is
// stamped (disjointSteps()). A late frame is counted ON THE PUMP, at the
// pump's late points (an arrival or a re-chase first heard past its deadline,
// a join handed back past its frontier, a tail's run-out or starved block;
// QBX-537, a disarm tail's join part first heard past the join member's
// deadline, counted on the tail's renderer into the pump's account):
// a CAPACITY miss when the late member was stamped - it was ready, with its
// resources free, while its worker ran a member it shares nothing with, so a
// second worker could have run it - and a RESOURCE miss otherwise. Under
// one instance per worker a capacity miss is always WITHIN one worker: the
// tail worker's instance has one member, so a tail's own misses are resource
// misses by construction (its join part is classified by the join member's
// stamp).
enum class twLiveDirection : int { Arriving = 0, Rechased = 1, Departing = 2 };

const char *twLiveDirectionName( twLiveDirection d );

// The kind of job the worker runs (the worker's interface).
class twLiveWorkerJob {
public:
    virtual ~twLiveWorkerJob() = default;
    // WORKER THREAD: the next step of `plan` (the plan the job was posted
    // with). False when there is nothing more to do.
    virtual bool workerStep( const twLivePlan &plan ) = 0;
    // Still wants blocks (stepForTest()'s stop test).
    virtual bool workerActive() const = 0;
    // Done with the processors and with rendering.
    virtual bool workerFinished() const = 0;
    // ANY THREAD: stop at the next block.
    virtual void workerCancel() = 0;
    // A monotone count of the work done, so a step that did none is seen.
    virtual std::uint64_t workerProgress() const = 0;
};

// A MEMBER of a twLiveJob: the per-direction work (twLiveJoin, twLiveTail)
// and the fields every member carries.
class twLiveJobMember {
public:
    virtual ~twLiveJobMember() = default;

    twLiveDirection direction() const
    { return (twLiveDirection)direction_.load( std::memory_order_acquire ); }
    offset_t release() const  { return release_.load( std::memory_order_acquire ); }
    offset_t deadline() const { return deadline_.load( std::memory_order_acquire ); }
    // Written before the member is released to a worker (its construction or
    // its hand-off), read by that worker only.
    const std::vector<const audio::twPluginSlotProcessor *> &resources() const { return res_; }
    bool disjointFrom( const twLiveJobMember &o ) const;
    // Steps of OTHER members of its instance its worker ran while this one
    // was ready and shared no resource with them (the capacity stamp).
    std::uint64_t disjointSteps() const { return disjoint_.load( std::memory_order_relaxed ); }

    // The member's work, as its instance schedules it.
    // Ready: released to the worker, wanting a step now.
    virtual bool memberReady() const = 0;
    // One step on the worker. `nap`: it only waited ahead of the pump.
    // Returns "more", as twLiveWorkerJob::workerStep().
    virtual bool memberStep( const twLivePlan &plan, bool &nap ) = 0;
    virtual bool memberFinished() const = 0;
    virtual void memberCancel() = 0;
    virtual std::uint64_t memberProgress() const = 0;
    // Pending -> Running at the worker's claim of a handed-in member; false
    // when it was cancelled first. A member that is not handed in is
    // released by its hand-off and claims trivially.
    virtual bool memberClaim() { return true; }

protected:
    void setDirection( twLiveDirection d ) { direction_.store( (int)d, std::memory_order_release ); }
    void setRelease( offset_t p )  { release_.store( p, std::memory_order_release ); }
    void setDeadline( offset_t p ) { deadline_.store( p, std::memory_order_release ); }
    std::vector<const audio::twPluginSlotProcessor *> res_;

private:
    friend class twLiveJob;
    std::atomic<int>           direction_{ (int)twLiveDirection::Arriving };
    std::atomic<offset_t>      release_{ 0 };
    std::atomic<offset_t>      deadline_{ 0 };
    std::atomic<std::uint64_t> disjoint_{ 0 };
};

// THE JOIN WORKER'S INSTANCE (QBX-501, plan 61 M3, §3.5, as twLiveJoinJob
// until M7): the pump makes a member (a twLiveJoin with its own plan) at each
// kept adoption that brings arrivals or re-chases, and HANDS IT IN through one
// slot: an unclaimed member is the pump's (it may take it back, reclaim(), to
// combine it with a newer arrival, or on a cancel); the worker CLAIMS it at
// its next step boundary (exchange), so a member is never added to the arrays
// of a member the worker is inside. Members never leave the job; the pump
// reads, hands back and releases each on its own. THE RESPONSE BOUND's first
// term: a member handed in is claimed before the worker starts another step,
// so at most the ONE step it is inside runs first (maxClaimLagSteps() <= 1).
//
// THE TAIL WORKER'S INSTANCE: built by the pump at the tail's hand-off with
// the tail as its one member (no hand-in), re-posted as the same object
// around a restart; the worker steps that member whatever its state.
class twLiveJob final : public twLiveWorkerJob {
public:
    static constexpr std::size_t kMaxMembers = 16;

    // The join worker's instance: members are handed in (handIn()).
    twLiveJob();
    // The tail worker's instance: one member, released by its hand-off, whose
    // answer is the job's (the worker lets the job go when it says "no more",
    // and the pump re-posts it around its own take at a seek, inv. 34).
    // It renders the plan the worker was posted with.
    explicit twLiveJob( std::shared_ptr<twLiveJobMember> member );
    ~twLiveJob() override;
    twLiveJob( const twLiveJob & )            = delete;
    twLiveJob &operator=( const twLiveJob & ) = delete;

    struct HandIn {
        std::shared_ptr<twLiveJobMember>  member;
        std::shared_ptr<const twLivePlan> plan;
        std::uint64_t                     stepsAt = 0;
    };

    // PUMP: publish `m` (Pending) with its plan. False when the slot is
    // full or the job holds kMaxMembers. The caller re-posts the job.
    bool handIn( std::shared_ptr<twLiveJobMember> m, std::shared_ptr<const twLivePlan> plan );
    // PUMP: take back the unclaimed member (null once the worker has it).
    std::unique_ptr<HandIn> reclaim();
    bool slotFull() const { return slot_.load( std::memory_order_acquire ) != nullptr; }
    bool full() const { return handed_.load( std::memory_order_relaxed ) >= kMaxMembers; }
    // Members claimed (worker-written).
    std::size_t members() const { return n_.load( std::memory_order_acquire ); }
    // The member a fixed instance was built with (null for a hand-in one).
    const twLiveJobMember *fixedMember() const { return fixed_ ? memAt_[0].load() : nullptr; }
    // Whether every member claimed is finished and none waits in the slot.
    bool allFinished() const;

    bool          workerStep( const twLivePlan &plan ) override;
    bool          workerActive() const override;
    bool          workerFinished() const override { return allFinished(); }
    void          workerCancel() override;
    std::uint64_t workerProgress() const override;

    std::uint64_t claims() const        { return claims_.load( std::memory_order_relaxed ); }
    std::uint64_t steps() const         { return steps_.load( std::memory_order_acquire ); }
    std::uint64_t maxClaimLagSteps() const { return maxLag_.load( std::memory_order_relaxed ); }
    std::uint64_t claimLagSteps() const { return lagSum_.load( std::memory_order_relaxed ); }
    static long instancesForTest();

    // THE CAPACITY-MISS ACCOUNT (see the header). Kept by the PUMP for its
    // lane (jobs come and go; the account outlives them); a late point calls
    // noteLate(), which classifies by the member's stamp.
    struct MissAccount {
        std::atomic<std::uint64_t> capacity{ 0 };   // frames
        std::atomic<std::uint64_t> resource{ 0 };   // frames
        std::atomic<std::uint64_t> events{ 0 };     // late points that counted frames
    };
    // PUMP: `frames` late frames of `m` (0: nothing). True when they were a
    // capacity miss.
    static bool noteLate( const twLiveJobMember &m, std::uint64_t frames, MissAccount &acct );

private:
    void claim_();

    const bool                        fixed_ = false;
    std::atomic<HandIn *>             slot_{ nullptr };
    std::shared_ptr<twLiveJobMember>  mem_[kMaxMembers];   // worker-written at the claim
    std::shared_ptr<const twLivePlan> plan_[kMaxMembers];
    std::atomic<twLiveJobMember *>    memAt_[kMaxMembers]; // the same, for any thread
    std::atomic<std::size_t>          n_{ 0 };
    std::atomic<std::size_t>          handed_{ 0 };        // hand-ins accepted (pump)
    std::size_t                       rr_[3] = { 0, 0, 0 };   // per class (O10's order)
    std::atomic<std::uint64_t>        steps_{ 0 };
    std::atomic<std::uint64_t>        claims_{ 0 };
    std::atomic<std::uint64_t>        maxLag_{ 0 };
    std::atomic<std::uint64_t>        lagSum_{ 0 };
};

#endif  // _TW_LIVE_JOB_H_
