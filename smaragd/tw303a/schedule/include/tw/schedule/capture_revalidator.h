#ifndef CAPTURE_REVALIDATOR_H
#define CAPTURE_REVALIDATOR_H

#include <cstdint>
#include <deque>
#include <functional>
#include <queue>
#include <vector>
#include <thread>
#include <mutex>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <atomic>
#include <variant>
#include <unordered_map>
#include <map>
#include <deque>
#include "tw/pages/capture_page_pool.h"
#include "tw/graph/tw_page_plan.h"   // dataflow stage 3: node plans

// Forward declarations
class CapturePagePool;
class IRevalidatable;
class twComponent;
struct twOutputPage;

/**
 * Revalidation job: request to recompute specific capture aspects for a revalidatable object.
 *
 * Each job specifies:
 * - Which object needs revalidation
 * - Which aspects (Preview, Playback, Metadata, Export)
 * - Priority (higher = process first)
 *
 * Used in priority queue: higher priority jobs dequeue first.
 */
struct CaptureRevalidationJob {
    IRevalidatable* object; // Which object to revalidate (borrowed pointer), reference is added.
    uint32_t aspects;       // Which aspects (bitmask: Preview|Playback|Metadata|Export)
    int priority;           // 0-10 (higher first)

    // For priority queue: higher priority dequeues first
    bool operator<(const CaptureRevalidationJob& other) const {
        // std::priority_queue uses operator< to order (max-heap by default)
        // We want higher priority first, so invert: this < other means other comes out first
        return priority < other.priority;
    }
};

/**
 * Async capture revalidator: worker thread pool with priority job queue.
 *
 * Design:
 * - N worker threads (8 for testing, 2-4 for production)
 * - Priority job queue (Playback:10 > Metadata:5 > Export:2 > Preview:1)
 * - Non-blocking job submission (scheduleRevalidation returns immediately)
 * - Graceful shutdown (drain queue, join threads)
 *
 * Job processing:
 * 1. Allocate nextPage from pool (skip if exhausted, re-queue at low priority)
 * 2. Recompute aspects into nextPage by calling object's virtual methods (blocking, expected 10-100ms per job)
 * 3. Atomic swap: object->swapPages_nolock() (object->nextPage ← nextPage, nextPage → currentPage)
 * 4. Mark aspects valid in the swapped page
 * 5. Emit revalidationComplete signal (for UI redraw)
 *
 * Thread safety:
 * - Job queue protected by mutex
 * - Each object protected by its own mutex (via IRevalidatable::revalMutex())
 * - No shared state between workers (each processes one job at a time)
 *
 * Works with any IRevalidatable (the app's SObject implements it;
 * the engine has no app knowledge — proposal 14, Phase 0).
 * Each object type implements recomputePreview(), recomputePlayback(), etc.
 * The revalidator dispatches to the appropriate method.
 */
class CaptureRevalidator {
public:
    /// expandNode_'s depth guard: a dependency deeper than this is not
    /// planned (GraphStats::depthDrops counts each one). 64 since
    /// fix/stateful-insert-retry; see expandNode_.
    static constexpr int kMaxExpandDepth = 64;

    /**
     * Construct revalidator with worker thread pool.
     *
     * @param pagePool Pre-allocated page pool (not owned; must outlive revalidator)
     * @param numWorkers Number of worker threads (default: 8 for testing)
     */
    CaptureRevalidator(CapturePagePool* pagePool, int numWorkers = 8);

    /**
     * Destructor: graceful shutdown.
     * - Sets shutdown flag
     * - Wakes all workers
     * - Joins all threads
     * - Queued jobs are discarded (OK for background work)
     */
    ~CaptureRevalidator();

    /**
     * Schedule a revalidation job (object-level).
     *
     * Non-blocking: returns immediately, job runs in background.
     * If queue is full or pool exhausted, job may be skipped (acceptable).
     *
     * @param object Which object to revalidate (borrowed pointer)
     * @param aspects Which aspects (bitmask)
     * @param priority Job priority (higher = process first)
     *                 Suggested: 10=Playback, 5=Metadata, 2=Export, 1=Preview
     */
    void scheduleRevalidation(IRevalidatable* object, uint32_t aspects, int priority = 5);

    // (Dataflow stage 6: the Phase-4 "component freezing job" queue was
    // retired — zero callers remained; page pre-computation is the graph
    // scheduler's job now, with dedup, dependency ordering, and lifetime
    // handled per node. See requestGraphPages().)

    /**
     * Proposal 27 M1 — the ANALYSIS lane: generic background jobs (import-time
     * sidecar generation: onsets, loudness, later spectral analysis). FIFO
     * within the lane; priority is arbitrated against the other two lanes at
     * dequeue. Analysis jobs are BACKGROUND work: gated and drained by
     * pauseBackground() exactly like reval jobs, so an offline render never
     * races them ("offline renders stay exact").
     *
     * Lifetime rule: the closure must OWN everything it touches (shared_ptr
     * captures — the Lane-B style). The revalidator never sees a borrowed
     * object pointer on this lane, so retireObject() is not involved. Queued
     * jobs are dropped at shutdown (derived data regenerates on next run);
     * worker→UI completion notification must use the queued
     * QMetaObject::invokeMethod bridge, never a direct signal emission.
     */
    void scheduleAnalysisJob(std::function<void()> fn, int priority = 4);

    /**
     * Permanent shutdown: drop queued work, abort every outstanding demand,
     * and join the workers. IDEMPOTENT — the second call finds no joinable
     * thread and returns.
     *
     * CALL THIS BEFORE TEARING DOWN ANYTHING THE POOL CAN REACH. The reval
     * lane holds BORROWED IRevalidatable* pointers, so an owner that destroys
     * its object graph and only then lets ~CaptureRevalidator run has handed
     * the pool a window in which every one of those pointers is dangling.
     * ~SProject calls it first thing, on both of its paths.
     *
     * After shutdown, scheduleRevalidation()/scheduleAnalysisJob() refuse
     * (and take no pin), and requestGraphPages() returns a vacuously-done
     * demand. Unlike pause(), there is no way back.
     */
    void shutdown();

    /**
     * Get pool statistics (for diagnostics).
     * Returns queued revalidation jobs plus ready graph nodes.
     */
    size_t jobsQueued() const;

    // Dataflow stage 6 — scheduler completeness metrics (assert-first
    // retirement of the legacy pull): if a plan is complete and its deps stay
    // current, node execution records ZERO misses and needs zero retries. The
    // stress/unit gates assert on these before any legacy path is deleted.
    struct GraphStats {
        uint64_t nodesExecuted = 0;   // graph nodes run to completion
        uint64_t nodeRetries   = 0;   // verify-at-publish re-renders
        uint64_t missPages     = 0;   // bound-set misses seen during renders
        uint64_t selfStale     = 0;   // pages published from an OUTDATED PLAN
                                      // and immediately re-staled (see
                                      // processGraphNode's self-staleness note)
        // Proposal 55 M4 (T7, AC4.6): routing lengthens dependency paths, and
        // a dep past expandNode_'s depth guard is silently NOT PLANNED. These
        // make that observable: how many expansions the guard refused, and
        // the deepest level any expansion reached (the root is depth 0).
        uint64_t depthDrops    = 0;
        uint64_t maxDepth      = 0;
        // QBX-477 (inv. 17): verify-at-publish retries that did NOT re-render
        // a dep because retireComponentNodes() retired its component while the
        // node was in flight (the dep kept the page it had produced).
        uint64_t retiredRefetchSkips = 0;
    };
    GraphStats graphStats() const;

    /**
     * Quiesce background revalidation for an exclusive operation (offline
     * render — "one player at a time"; proposal 16 "offline renders stay
     * exact"). Proposal 19 Phase 2b: an offline render pulls pages synchronously
     * and mutates shared component cursors while freezing; a background worker
     * freezing the same components concurrently corrupts the render's output
     * (the confirmed takes_group_broadcast flake). pause() stops workers from
     * dequeuing AND blocks until every in-flight job has finished, so the caller
     * then owns the graph alone. Jobs may still be enqueued while paused; they
     * run after resume(). Idempotent-safe to pair via RevalidationPause (RAII).
     */
    void pause();
    void resume();

    /**
     * Stage 4 — quiesce BACKGROUND work only. Gates the reval + component-
     * freezing queues (preview/aspect recomputation, which mutates shared
     * component state) and drains their in-flight jobs, while GRAPH DEMANDS
     * keep executing: an offline render must not race background aspect jobs
     * ("offline renders stay exact"), but its own page DAG must proceed on
     * these very workers — a full pause() here would deadlock the render's
     * demand waits. Queued background jobs run after resumeBackground().
     */
    void pauseBackground();
    void resumeBackground();

    // --- Proposal 19 dataflow stage 3: dependency-counting page scheduler ---
    //
    // A DEMAND is the consumer-facing watermark: "root pages
    // [startPos, startPos + nPages*FRAME_CAPACITY) should be frozen". The
    // scheduler expands it into (component, pageStart) NODES via
    // twComponent::planPage() (structural, no rendering), wires dependency
    // counters (input pages + the same-component predecessor page for DSP
    // state chaining), and executes READY nodes on the worker pool via
    // freezePageWithInputs() with the deps' pages bound. Nothing inside the
    // graph ever waits: a node either sits on counters or runs; workers are
    // never parked. Nodes own shared_ptrs to their components (no dangling —
    // the retireObject lesson; components are lifetime-safe by construction
    // here). Verify-at-publish: a node whose dep pages went stale mid-render
    // retries once with re-frozen deps; content correctness is guaranteed
    // regardless by the stage-2 legacy fallback inside the render — the retry
    // improves cache quality. A plan that proved incomplete (misses) is NOT
    // retried: the retry re-binds the same deps, so it cannot bind what the
    // plan left out, and re-rendering a page resets a stateful processor
    // (schedule CONTRACT inv. 7). Misses are counted and logged once.
    class GraphDemand {
    public:
        // Block until every demanded root page is frozen, or the revalidator
        // shuts down (abort). NOT for the RT audio thread.
        void wait();
        // wait(), bounded: true once every demanded root page is frozen (or
        // the revalidator aborted), false if `timeout` ran out first. For a
        // non-RT caller that must not hang on a stuck demand (QBX-320's
        // re-root warm-up runs on the main thread).
        bool waitFor( std::chrono::milliseconds timeout );
        bool done() const;

        // How many of this demand's root pages completed WITHOUT a page
        // (proposal 21 L0): the component was retired mid-flight, so the
        // demand is finished but that position was never produced. A consumer
        // treats it exactly like a miss — stale page or silence — which is why
        // it is a count rather than an error: waiting forever for a page whose
        // producer has been taken out of the graph is the failure mode this
        // replaces.
        int notProduced() const;

        // QBX-336: the demand was REFUSED before anything was planned, because
        // the caller's `stillWanted` answered false under the expansion lock
        // (see requestGraphPages). Vacuously done; no page was demanded.
        bool superseded() const;
    private:
        friend class CaptureRevalidator;
        mutable std::mutex m_;
        std::condition_variable cv_;
        int  outstanding_ = 0;
        int  notProduced_ = 0;
        bool aborted_ = false;
        bool superseded_ = false;
        int  priority_ = 5;
    };

    /**
     * Demand that `root`'s pages [startPos, startPos + nPages*capacity) be
     * frozen, expanding and scheduling the whole dependency graph. Returns
     * immediately; wait on the returned handle for completion. Pages land in
     * the components' own caches (freezePage publication semantics), so any
     * consumer — including the legacy pull path — hits them.
     */
    std::shared_ptr<GraphDemand> requestGraphPages(
        std::shared_ptr<twComponent> root,
        offset_t startPos,
        int nPages,
        int priority = 5);

    /**
     * The same, asked ONLY IF `stillWanted()` answers true when it is called
     * under the expansion lock, i.e. after every retireComponentNodes() that
     * started before this demand has returned and before any that starts after
     * it can begin. Answering false refuses the demand: nothing is planned and
     * the handle comes back done with superseded() true.
     *
     * QBX-336: the readahead copies its root once per pass, so a pass that
     * copied the rewire before a Closure flip and was descheduled before its
     * demand would plan the rewire's pages AFTER SLiveMonitor had retired the
     * master lane's nodes and made its processors live-owned - nodes no
     * retirement can see, freezing through the pump's processors. Asked here,
     * "is this still the published root?" has only two answers, both safe: the
     * demand either lands before the retirement (which then drops or waits for
     * its nodes) or sees the new root and is refused. Asked anywhere outside
     * this lock it has a third, which is the race. `stillWanted` must be cheap
     * and must not call back into this revalidator.
     */
    std::shared_ptr<GraphDemand> requestGraphPages(
        std::shared_ptr<twComponent> root,
        offset_t startPos,
        int nPages,
        int priority,
        const std::function<bool()> &stillWanted);

    /**
     * Retire a revalidatable object that is about to be destroyed.
     *
     * The revalidation queue holds BORROWED IRevalidatable* pointers (unlike the
     * component-freezing queue, which holds shared_ptr and is lifetime-safe).
     * revalAddRef()/revalRemoveRef() pins (thread-safe atomics on the object
     * side) defer a REFCOUNT-driven deletion while a job is queued or in
     * flight — but they cannot stop a DIRECT delete (Qt parent-child teardown,
     * an explicit delete in an action), so the object can still be destroyed
     * while a job that references it is queued or running. A worker then
     * dereferences freed memory (e.g. locks a destroyed captureBuildMutex_
     * inside SCut::buildCapture_ → std::mutex::lock() throws → terminate).
     *
     * Every enqueuing object MUST call this from the TOP of its destructor, while
     * it is still fully constructed: it drops all queued jobs for `object` and
     * BLOCKS until no worker is still processing a job for it. After this returns
     * the revalidator holds no reference to `object` and none will be touched.
     * Safe to call with pending or no jobs. Must NOT be called from a worker
     * thread (it would deadlock waiting on itself).
     *
     * While it runs, the object is RETIRING: scheduleRevalidation() refuses it
     * (no job, no pin). That is what covers a job still in flight for it that
     * re-queues its aspects on page-pool exhaustion -- the re-queue would
     * otherwise land after step 1 dropped the queue, and leave a queued
     * pointer to a destroyed object (QBX-474, schedule CONTRACT inv. 16).
     */
    void retireObject(IRevalidatable* object);

    /** For tests: how many retireObject() calls are in progress (past their
     *  queue drop, typically blocked draining an in-flight job). */
    size_t retirementsInProgress() const;

    /**
     * Proposal 21 L0 / design §5 — retire every in-flight GRAPH NODE of the
     * given components, because they are about to be rendered by something
     * else (the live lane takes ownership of a track's processors) or to
     * disappear.
     *
     * Semantics, exactly:
     *  - a node of one of these components that is QUEUED or WAITING is
     *    DROPPED: it never executes, its demands complete as "not produced"
     *    (GraphDemand::notProduced(); a consumer treats that like a miss —
     *    stale page or silence, never a wait), and its dependents lose the
     *    edge, so a node of ANOTHER component that was waiting on it becomes
     *    runnable and renders with that input unbound, i.e. sees a miss;
     *  - a node that is RUNNING is WAITED FOR — bounded by one page render;
     *    it publishes its page normally, because it already exists;
     *  - the dedup entries go, so a LATER demand for the same position plans
     *    FRESH (expandNode_ calls planPage again) rather than adopting the
     *    node that was just retired;
     *  - nodes of every other component are untouched: their queue positions,
     *    dependency counters and demands are exactly as they were - except
     *    (QBX-477, inv. 17) that a dep of theirs in the set is marked
     *    retired, so a verify-at-publish retry keeps that dep's page instead
     *    of re-rendering it, and a retry ALREADY re-rendering one is waited
     *    for like a running node.
     *
     * Why not pause(): pause() drains ALL in-flight work including import-time
     * analysis jobs (tens of seconds) and stops the graph everywhere, which
     * hangs the UI for a change that concerns two components.
     *
     * Callable from the main thread; NOT from a worker (it waits on them).
     * `comps` is a borrowed, non-owning view: the pointers are compared, never
     * dereferenced. std::span would be the natural parameter and this repo is
     * C++17, so the view is spelled as a pointer + count with a vector
     * convenience overload.
     */
    void retireComponentNodes(const twComponent *const *comps, size_t count);
    void retireComponentNodes(const std::vector<const twComponent *> &comps);

    /**
     * QBX-477's TEST SEAM (inv. 17). Holds the first graph node at `pageStart`
     * that has a dep on one of `deps` right after its FIRST render - before
     * verify-at-publish asks whether its deps went stale - until
     * releaseVerifyHoldForTest() (or 5 s, the safety). That is the window in
     * which a live arm's exclusion stales the dep and its retirement takes the
     * dep's component: the node then reaches its retry with the component
     * retired. waitVerifyHoldReachedForTest() says whether a node is held.
     * `deps` is compared, never dereferenced. Nothing happens unless armed.
     */
    void setVerifyHoldForTest(const std::vector<const twComponent *> &deps,
                              offset_t pageStart);

    /**
     * QBX-527's TEST SEAM, process-wide: every graph node a worker starts in
     * the next `ms` milliseconds waits until that window's end BEFORE it
     * renders (no lock held, so a demand or a page lookup on another thread
     * goes on): every page the freeze path renders in the window lands at its
     * end, as on a box that slow. `ms` <= 0 clears it. delayedNodesForTest()
     * counts the nodes that waited.
     */
    static void delayPagesForTest(int ms);
    static uint64_t delayedNodesForTest();
    bool waitVerifyHoldReachedForTest(std::chrono::milliseconds timeout);
    void releaseVerifyHoldForTest();

    /**
     * RAII guard: pause() on construction (drains in-flight jobs), resume() on
     * destruction. Use around an offline render so it never races a worker.
     */
    class Guard {
    public:
        explicit Guard(CaptureRevalidator* r) : r_(r) { if (r_) r_->pause(); }
        ~Guard() { if (r_) r_->resume(); }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
    private:
        CaptureRevalidator* r_;
    };

private:
    // Implementation: worker thread loop
    void workerLoop();

    // Helper: process a single revalidation job
    void processRevalidationJob(const CaptureRevalidationJob& job);

    // Dispatch recomputation to object's virtual methods.
    // These no longer do the computation themselves; they delegate to the object.
    // Returns the subset of `aspects` that was actually recomputed successfully;
    // only those get marked valid (failed aspects stay stale and retry later).
    uint32_t dispatchRecomputation(IRevalidatable* object, uint32_t aspects, CapturePageData& page);

    // Members
    CapturePagePool* pagePool_;  // Borrowed, not owned

    // Job queues with priority (mutable for const methods like jobsQueued())
    mutable std::mutex queueLock_;
    std::priority_queue<CaptureRevalidationJob> revalidationQueue_;     // object jobs
    std::condition_variable queueNotEmpty_;

    // Analysis lane (proposal 27 M1): FIFO of self-owning closures. Guarded by
    // queueLock_; masked by backgroundPaused_; counted in activeJobs_ AND
    // activeBackgroundJobs_ (never in activeRevalObjects_ — no borrowed ptrs).
    struct AnalysisJob {
        std::function<void()> fn;
        int priority = 4;
    };
    std::deque<AnalysisJob> analysisQueue_;

    // Stage 6 stats (atomics: read via graphStats() without queueLock_).
    std::atomic<uint64_t> statNodesExecuted_{0};
    std::atomic<uint64_t> statNodeRetries_{0};
    std::atomic<uint64_t> statMissPages_{0};
    std::atomic<uint64_t> statSelfStale_{0};
    std::atomic<uint64_t> statDepthDrops_{0};   // see GraphStats::depthDrops
    std::atomic<uint64_t> statMaxDepth_{0};
    std::atomic<uint64_t> statRetiredRefetchSkips_{0};

    // QBX-477's test seam (setVerifyHoldForTest). verifyHoldArmed_ is the
    // fast path every node reads; the rest is guarded by verifyHoldM_.
    std::atomic<bool> verifyHoldArmed_{false};
    std::mutex verifyHoldM_;
    std::condition_variable verifyHoldCv_;
    std::vector<const twComponent *> verifyHoldDeps_;
    offset_t verifyHoldPage_ = 0;
    bool verifyHoldReached_  = false;
    bool verifyHoldReleased_ = false;

    // Shutdown coordination
    std::atomic<bool> shutdown_{false};

    // Pause/drain coordination (see pause()/resume()). paused_ gates workers
    // from dequeuing; activeJobs_ counts jobs currently being processed; idleCv_
    // lets pause() block until activeJobs_ reaches 0. All guarded by queueLock_.
    bool paused_{false};
    int  activeJobs_{0};
    std::condition_variable idleCv_;

    // Background-only quiesce (see pauseBackground()): gates reval/freezing
    // dequeues and counts their in-flight jobs separately so the drain can
    // wait on exactly them while graph nodes keep running.
    bool backgroundPaused_{false};
    int  activeBackgroundJobs_{0};

    // Per-object in-flight count for retireObject(): a worker records the object
    // of the reval job it is processing here (under queueLock_) and clears it on
    // completion, so a destructor can block until no worker still touches it.
    std::unordered_map<IRevalidatable*, int> activeRevalObjects_;

    // Objects inside retireObject() (count: two concurrent retirements of one
    // object are tolerated). scheduleRevalidation() refuses them, under
    // queueLock_, so an in-flight job's pool-exhaustion re-queue cannot land
    // after the retirement dropped the queue (QBX-474, inv. 16).
    std::unordered_map<IRevalidatable*, int> retiringObjects_;

    // QBX-477 (inv. 17): verify-at-publish retries that are re-rendering a dep
    // component right now, by component. retireComponentNodes() waits for the
    // ones of its set as it waits for their RUNNING nodes: a retry re-renders a
    // component outside that component's own node. Guarded by queueLock_.
    std::unordered_map<const twComponent *, int> retryRefetches_;

    // --- Dataflow stage 3 scheduler state (all guarded by queueLock_ unless
    //     noted) -----------------------------------------------------------
    struct PageNode {
        std::shared_ptr<twComponent> component;
        offset_t pageStart = 0;
        int priority = 5;
        int pendingDeps = 0;                 // unresolved edges (inputs + pred)
        int attempts = 0;                    // verify-at-publish retries
        // The epoch of THIS node's own component that the content it published
        // corresponds to — the verify-at-publish reference, in the component's
        // OWN counter. Seeded from plan.epoch (read by planPage before any
        // render) and re-read whenever this node re-renders, so the scheduler's
        // own retry bump is not mistaken for an edit. Never compare it against
        // result->contentEpoch: a page can be stamped by a DIFFERENT component
        // (an insert-less twPluginChain forwards the track mix's page verbatim),
        // and two independent counters can only drift, never agree.
        // Written by the worker running this node, read by its dependents after
        // it reaches Done — the queueLock_ in completeGraphNode() is the
        // happens-before, exactly as for `result`.
        uint64_t observedEpoch = 0;
        // Dropped: retireComponentNodes() took this node out. It is erased
        // from graphNodes_ and from graphReady_, but other nodes may still
        // hold it in their deps/dependents vectors, so the state is what makes
        // it inert — completeGraphNode() only promotes a dependent that is
        // still Waiting, and processGraphNode() refuses to run a Dropped node.
        enum State { Waiting, Ready, Running, Done, Dropped } state = Waiting;
        std::shared_ptr<twOutputPage> result;
        twPagePlan plan;
        std::vector<std::shared_ptr<PageNode>> deps;      // owning (binding)
        std::shared_ptr<PageNode> predecessor;            // state-chain edge
        std::vector<std::weak_ptr<PageNode>> dependents;  // notify on Done
        std::vector<std::shared_ptr<GraphDemand>> demands;
        // QBX-477 (inv. 17): deps of this node whose component a
        // retireComponentNodes() retired while this node was in flight. The
        // verify-at-publish retry re-renders its deps through the legacy pull,
        // and a dep in this list is NOT re-requested: it keeps the page it
        // already produced. Written and read under queueLock_.
        std::vector<const twComponent *> retiredDeps;
    };
    using NodeKey = std::pair<const twComponent *, uint64_t>;
    std::map<NodeKey, std::shared_ptr<PageNode>> graphNodes_;  // in-flight only
    std::deque<std::shared_ptr<PageNode>> graphReady_;

    // Serializes demand expansion. planPage() takes component mutexes, so
    // expansion must NOT hold queueLock_ across it (a worker finishing a
    // render holds a component mutex and then takes queueLock_ — inversion).
    std::mutex expansionMutex_;

    std::shared_ptr<PageNode> expandNode_(std::shared_ptr<twComponent> comp,
                                          offset_t pageStart, int priority,
                                          int depth);
    void processGraphNode(const std::shared_ptr<PageNode> &node);
    void verifyHoldForTest_(const std::shared_ptr<PageNode> &node);
    void completeGraphNode(const std::shared_ptr<PageNode> &node,
                           std::shared_ptr<twOutputPage> page);

    // Worker threads
    std::vector<std::thread> workers_;
};

#endif  // CAPTURE_REVALIDATOR_H
