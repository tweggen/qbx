#include "tw/schedule/capture_revalidator.h"
#include "tw/pages/capture_page_pool.h"
#include "tw/core/twlog.h"
#include "tw/core/twqtfree.h"
#include "tw/schedule/revalidatable.h"    // engine-side object contract (proposal 14, Phase 0)
#include "tw/schedule/capture_aspects.h"  // Preview / Playback / Metadata / Export bits
#include "tw/graph/twcomponent.h"  // For twComponent::freezePage() and freezePreviewPage()
#include "tw/graph/tw_frozen_inputs.h"  // Dataflow stage 3: bound input sets
#include "tw/pages/tw_output_page.h"  // For twOutputPage and twAspectAll
#include <chrono>
#include <thread>
#include <atomic>
#include <cassert>
#include <typeinfo>
#include <cstring>
#include <vector>
#include <algorithm>

CaptureRevalidator::CaptureRevalidator(CapturePagePool* pagePool, int numWorkers)
    : pagePool_(pagePool) {
    assert(pagePool_);
    assert(numWorkers > 0);

    // Spawn worker threads
    for (int i = 0; i < numWorkers; ++i) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
}

CaptureRevalidator::~CaptureRevalidator() {
    shutdown();
}

void CaptureRevalidator::scheduleRevalidation(IRevalidatable* object, uint32_t aspects, int priority) {
    if (!object || aspects == 0) return;

    {
        std::lock_guard<std::mutex> lock(queueLock_);
        // Refuse after shutdown, and refuse BEFORE taking the pin. No worker
        // will ever dequeue this job, so nothing would release the pin — and a
        // permanently pinned SObject is never deleted: its queued deletion
        // check re-checks the pins (see SObject::revalRemoveRef).
        // The teardown path reaches here for real: ~SProject quiesces the pool
        // first and THEN cascades the object graph, and an object dying inside
        // that cascade still runs its invalidation hooks.
        if (shutdown_) return;
        // Refuse an object inside retireObject(), for the same reason and also
        // before the pin (QBX-474, schedule CONTRACT inv. 16). The one caller
        // that reaches here for real is an in-flight job of that object
        // re-queueing on pool exhaustion (inv. 2): the job is counted in
        // activeRevalObjects_, so the retirement is still waiting for it, but
        // its queue drop already ran -- a job queued now would outlive the
        // object. The aspects are moot: the object is being destroyed.
        if (retiringObjects_.find(object) != retiringObjects_.end()) return;
        object->revalAddRef();
        revalidationQueue_.push({object, aspects, priority});
    }
    queueNotEmpty_.notify_one();
}

void CaptureRevalidator::scheduleAnalysisJob(std::function<void()> fn, int priority) {
    if (!fn) return;
    {
        std::lock_guard<std::mutex> lock(queueLock_);
        if (shutdown_) return;
        analysisQueue_.push_back({std::move(fn), priority});
    }
    queueNotEmpty_.notify_one();
}

void CaptureRevalidator::shutdown() {
    {
        std::lock_guard<std::mutex> lock(queueLock_);
        shutdown_ = true;

        // Drop queued analysis jobs — derived data regenerates on next run.
        // Clearing releases the closures' shared_ptr captures here, under the
        // lock, before workers are joined.
        analysisQueue_.clear();

        // Drop queued revalidation jobs too. This lane used to be the ONE the
        // shutdown left standing, and it is the one whose entries are BORROWED
        // raw pointers — a job still in it at teardown is a job a worker would
        // run against an object the project is busy destroying. As in
        // retireObject(), the dropped jobs are deliberately NOT unpinned: the
        // last unpin re-arms a deleteLater() on an object that is already
        // being torn down.
        while (!revalidationQueue_.empty()) revalidationQueue_.pop();

        // Abort pending graph demands so no consumer stays blocked in wait();
        // in-flight nodes finish on their own (their demand refs are on the
        // node and notified normally — a second notify is harmless).
        for (auto &kv : graphNodes_) {
            for (auto &dm : kv.second->demands) {
                std::lock_guard<std::mutex> dl(dm->m_);
                dm->aborted_ = true;
                dm->cv_.notify_all();
            }
            kv.second->demands.clear();
        }
        graphNodes_.clear();
        graphReady_.clear();
    }
    queueNotEmpty_.notify_all();

    // Join all workers
    for (auto& thread : workers_) {
        if (thread.joinable()) {
            thread.join();
        }
    }

    // Stage 6 completeness metrics, once per run. Debug level: it is the only
    // way to compare scheduler work across a change without instrumenting by
    // hand (SMARAGD_LOG_LEVEL=debug), and it costs nothing when filtered.
    TW_LOGD( "schedule",
             "[SCHED] graph stats: nodesExecuted=%llu nodeRetries=%llu "
             "missPages=%llu selfStale=%llu retiredRefetchSkips=%llu",
             (unsigned long long)statNodesExecuted_.load(),
             (unsigned long long)statNodeRetries_.load(),
             (unsigned long long)statMissPages_.load(),
             (unsigned long long)statSelfStale_.load(),
             (unsigned long long)statRetiredRefetchSkips_.load() );
}

size_t CaptureRevalidator::jobsQueued() const {
    std::lock_guard<std::mutex> lock(queueLock_);
    return revalidationQueue_.size() + graphReady_.size() + analysisQueue_.size();
}

CaptureRevalidator::GraphStats CaptureRevalidator::graphStats() const {
    GraphStats s;
    s.nodesExecuted = statNodesExecuted_.load();
    s.nodeRetries   = statNodeRetries_.load();
    s.missPages     = statMissPages_.load();
    s.selfStale     = statSelfStale_.load();
    s.depthDrops    = statDepthDrops_.load();
    s.maxDepth      = statMaxDepth_.load();
    s.retiredRefetchSkips = statRetiredRefetchSkips_.load();
    return s;
}

// --- QBX-527's test seam ------------------------------------------------------

namespace {
// The window's end in steady-clock nanoseconds; 0 when not armed.
std::atomic<int64_t>  g_latePagesUntilNs{0};
std::atomic<uint64_t> g_latePagesNodes{0};
}  // namespace

void CaptureRevalidator::delayPagesForTest(int ms) {
    const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    g_latePagesUntilNs.store(ms > 0 ? now + (int64_t)ms * 1000000 : 0,
                             std::memory_order_release);
}

uint64_t CaptureRevalidator::delayedNodesForTest() {
    return g_latePagesNodes.load(std::memory_order_acquire);
}

// --- QBX-477's test seam ------------------------------------------------------

void CaptureRevalidator::setVerifyHoldForTest(const std::vector<const twComponent *> &deps,
                                              offset_t pageStart) {
    std::lock_guard<std::mutex> l(verifyHoldM_);
    verifyHoldDeps_     = deps;
    verifyHoldPage_     = pageStart;
    verifyHoldReached_  = false;
    verifyHoldReleased_ = false;
    verifyHoldArmed_.store(!deps.empty(), std::memory_order_release);
}

bool CaptureRevalidator::waitVerifyHoldReachedForTest(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> l(verifyHoldM_);
    return verifyHoldCv_.wait_for(l, timeout, [this]() { return verifyHoldReached_; });
}

void CaptureRevalidator::releaseVerifyHoldForTest() {
    {
        std::lock_guard<std::mutex> l(verifyHoldM_);
        verifyHoldArmed_.store(false, std::memory_order_release);
        verifyHoldReleased_ = true;
    }
    verifyHoldCv_.notify_all();
}

void CaptureRevalidator::verifyHoldForTest_(const std::shared_ptr<PageNode> &node) {
    std::unique_lock<std::mutex> l(verifyHoldM_);
    if (!verifyHoldArmed_.load(std::memory_order_relaxed) || verifyHoldReached_ ||
        node->pageStart != verifyHoldPage_)
        return;
    bool match = false;
    for (auto &d : node->deps)
        for (const twComponent *c : verifyHoldDeps_)
            if (d && d->component.get() == c && d->result) match = true;
    if (!match) return;
    verifyHoldReached_ = true;
    verifyHoldCv_.notify_all();
    TW_LOGW("schedule", "[SCHED] TEST SEAM (QBX-477): holding a node at %lld after its "
            "first render, before verify-at-publish", (long long)node->pageStart);
    // The safety: a seam nobody releases must not hold a worker for good.
    verifyHoldCv_.wait_for(l, std::chrono::seconds(5),
                           [this]() { return verifyHoldReleased_; });
}

void CaptureRevalidator::workerLoop() {
    // A raw std::thread, so Qt-free by THREADING rule 1; the claim is
    // checkable under watch-qt-free / assert-qt-free (QBX-305). Everything a
    // job runs on this worker is inside it, the app's IRevalidatable hooks
    // included.
    twQtFreeScope qtFree;
    while (true) {
        CaptureRevalidationJob revalJob;
        std::shared_ptr<PageNode> graphNode;
        AnalysisJob analysisJob;
        bool haveReval = false;
        bool haveAnalysis = false;

        {
            std::unique_lock<std::mutex> lock(queueLock_);
            // Wait for work — but not while paused (an offline render owns the
            // graph then; see pause()). While only BACKGROUND work is paused
            // (pauseBackground(), a scheduler-driven render in progress),
            // graph nodes still count as work; reval AND analysis are both
            // background lanes and stay masked. Still wake for shutdown.
            queueNotEmpty_.wait(lock, [this]() {
                return shutdown_ ||
                    (!paused_ &&
                     ((!backgroundPaused_ &&
                       (!revalidationQueue_.empty() || !analysisQueue_.empty()))
                      || !graphReady_.empty()));
            });

            // Shutdown is a TEARDOWN, not a drain: leave at once, and leave
            // whatever state the pool is in.
            //
            // This test used to require all three queues to be empty, which is
            // a HANG: shutdown() never cleared revalidationQueue_, so with the
            // pool PAUSED (pause() from a failed load, pauseBackground() from
            // a render) a leftover reval job made the predicate above return
            // true on shutdown_, the exit test false, and the paused branch
            // below `continue` — every worker spinning at 100% CPU against the
            // condition variable while shutdown()'s join() waited for them
            // forever.
            //
            // Nothing is left waiting on the work being abandoned: shutdown()
            // aborts every demand of every node it knows about, and a node
            // promoted afterwards by an in-flight completion had its demands
            // cleared in the same pass.
            if (shutdown_) break;

            // Paused (woke only for a shutdown check) or nothing to do: loop.
            const bool backgroundAvailable =
                !backgroundPaused_ &&
                (!revalidationQueue_.empty() || !analysisQueue_.empty());
            if (paused_ || (!backgroundAvailable && graphReady_.empty())) {
                continue;
            }

            // Dequeue the highest-priority head of the three lanes.
            // Ties: reval > analysis > graph (reval is the most UI-critical;
            // analysis is bulk background). Both background lanes are masked
            // while backgroundPaused_.
            const int INT_NONE = -2147483647;
            const int rp = (backgroundPaused_ || revalidationQueue_.empty())
                            ? INT_NONE : revalidationQueue_.top().priority;
            const int ap = (backgroundPaused_ || analysisQueue_.empty())
                            ? INT_NONE : analysisQueue_.front().priority;
            const int gp = graphReady_.empty() ? INT_NONE
                            : graphReady_.front()->priority;

            if (rp != INT_NONE && rp >= ap && rp >= gp) {
                revalJob = revalidationQueue_.top();
                revalidationQueue_.pop();
                haveReval = true;
            } else if (ap != INT_NONE && ap >= gp) {
                analysisJob = std::move(analysisQueue_.front());
                analysisQueue_.pop_front();
                haveAnalysis = true;
            } else if (gp != INT_NONE) {
                graphNode = graphReady_.front();
                graphReady_.pop_front();
                // CLAIM it under the same lock that dequeued it. Setting
                // Running inside processGraphNode() instead leaves a window in
                // which the node is in no queue and in no state a retirement
                // can see, so retireComponentNodes() would neither drop it nor
                // wait for it — and it would then execute after the retirement
                // returned, which is the one thing that call promises cannot
                // happen.
                graphNode->state = PageNode::Running;
            }

            // Mark in-flight under the lock so pause() can drain reliably;
            // background jobs also count separately for pauseBackground().
            if (haveReval || haveAnalysis || graphNode) ++activeJobs_;
            if (haveReval || haveAnalysis) ++activeBackgroundJobs_;
            // Record the specific object so retireObject() can block on just it
            // (the reval queue holds borrowed IRevalidatable*; graph nodes and
            // analysis closures hold shared_ptr and are lifetime-safe).
            if (haveReval && revalJob.object) ++activeRevalObjects_[revalJob.object];
        }

        // Process outside the lock.
        if (haveReval) {
            processRevalidationJob(revalJob);
        } else if (haveAnalysis) {
            analysisJob.fn();
            analysisJob.fn = nullptr;   // release captures before the drain wake
        } else if (graphNode) {
            processGraphNode(graphNode);
        }

        if (haveReval || haveAnalysis || graphNode) {
            {
                std::lock_guard<std::mutex> lock(queueLock_);
                --activeJobs_;
                if (haveReval || haveAnalysis) --activeBackgroundJobs_;
                if (haveReval && revalJob.object) {
                    auto it = activeRevalObjects_.find(revalJob.object);
                    if (it != activeRevalObjects_.end() && --it->second <= 0)
                        activeRevalObjects_.erase(it);
                }
            }
            idleCv_.notify_all();  // wake a pause()/retireObject() that is draining
        }
    }
}

void CaptureRevalidator::pause() {
    std::unique_lock<std::mutex> lock(queueLock_);
    paused_ = true;
    // Block until every in-flight job has finished, so the caller owns the graph
    // alone. New jobs may still be enqueued; they run after resume().
    idleCv_.wait(lock, [this]() { return activeJobs_ == 0; });
}

void CaptureRevalidator::resume() {
    {
        std::lock_guard<std::mutex> lock(queueLock_);
        paused_ = false;
    }
    queueNotEmpty_.notify_all();
}

void CaptureRevalidator::pauseBackground() {
    std::unique_lock<std::mutex> lock(queueLock_);
    backgroundPaused_ = true;
    // Drain in-flight BACKGROUND jobs only; graph nodes keep running (the
    // caller's own render demands execute on these workers).
    idleCv_.wait(lock, [this]() { return activeBackgroundJobs_ == 0; });
}

void CaptureRevalidator::resumeBackground() {
    {
        std::lock_guard<std::mutex> lock(queueLock_);
        backgroundPaused_ = false;
    }
    queueNotEmpty_.notify_all();
}

void CaptureRevalidator::retireObject(IRevalidatable* object) {
    if (!object) return;

    std::unique_lock<std::mutex> lock(queueLock_);

    // 0. Mark it RETIRING, under the same lock scheduleRevalidation() tests it
    //    under, so from here on no job for it can be queued (QBX-474, schedule
    //    CONTRACT inv. 16). Step 1 drops the queue ONCE; without this mark a
    //    job still in flight (step 2 waits for it) could re-queue the object on
    //    pool exhaustion after that drop, and the queued pointer would outlive
    //    the object -- dequeued later, a use-after-free.
    ++retiringObjects_[object];

    // 1. Drop every queued reval job for this object. It is being destroyed, so
    //    its pin count is moot — we intentionally do NOT revalRemoveRef() the
    //    dropped jobs (the last unpin re-arms a pending deleteLater(), which is
    //    pointless noise on an object already in its destructor). Rebuild the
    //    priority queue without the retiring object's jobs; other objects' jobs
    //    and ordering survive.
    if (!revalidationQueue_.empty()) {
        std::priority_queue<CaptureRevalidationJob> kept;
        while (!revalidationQueue_.empty()) {
            CaptureRevalidationJob j = revalidationQueue_.top();
            revalidationQueue_.pop();
            if (j.object != object) kept.push(j);
        }
        revalidationQueue_.swap(kept);
    }

    // 2. Block until no worker is still processing a job for this object, so no
    //    worker can dereference it after we return (and it is torn down). Workers
    //    release queueLock_ while processing, then re-take it to clear the entry
    //    and notify idleCv_.
    idleCv_.wait(lock, [this, object]() {
        return activeRevalObjects_.find(object) == activeRevalObjects_.end();
    });

    // 3. Unmark it, still under the lock: no worker holds a job for it and none
    //    is queued, so nothing inside the revalidator can schedule it again.
    //    (A caller scheduling a destroyed object afterwards is the caller's bug,
    //    as before; the address may also be reused by a NEW object, which must
    //    then schedule normally, so the mark must not outlive the call.)
    auto rit = retiringObjects_.find(object);
    if (rit != retiringObjects_.end() && --rit->second <= 0)
        retiringObjects_.erase(rit);
}

size_t CaptureRevalidator::retirementsInProgress() const {
    std::lock_guard<std::mutex> lock(queueLock_);
    size_t n = 0;
    for (const auto &kv : retiringObjects_) n += (size_t)kv.second;
    return n;
}

void CaptureRevalidator::retireComponentNodes(
        const std::vector<const twComponent *> &comps) {
    retireComponentNodes(comps.data(), comps.size());
}

void CaptureRevalidator::retireComponentNodes(const twComponent *const *comps,
                                              size_t count) {
    if (!comps || count == 0) return;

    auto inSet = [comps, count](const twComponent *c) {
        for (size_t i = 0; i < count; ++i)
            if (comps[i] == c) return true;
        return false;
    };

    // expansionMutex_ FIRST, then queueLock_ — the same order requestGraphPages
    // takes them in, and workers take neither expansionMutex_ nor anything
    // above queueLock_, so there is no inversion. Holding it means no expansion
    // can add a node for a retiring component while we walk (design §5 says the
    // exclusion wiring precedes the drain, so none SHOULD arrive; this makes
    // "should" into "cannot").
    std::lock_guard<std::mutex> ex(expansionMutex_);

    std::vector<std::shared_ptr<GraphDemand>> orphaned;
    {
        std::unique_lock<std::mutex> lock(queueLock_);

        // 1. Drop everything of these components that has not started.
        std::vector<std::shared_ptr<PageNode>> dropped;
        for (auto it = graphNodes_.begin(); it != graphNodes_.end(); ) {
            const std::shared_ptr<PageNode> &n = it->second;
            if (!inSet(it->first.first) ||
                n->state == PageNode::Running || n->state == PageNode::Done) {
                ++it;
                continue;
            }
            n->state = PageNode::Dropped;
            dropped.push_back(n);
            // The dedup entry goes with it, so a later demand for this position
            // PLANS FRESH instead of adopting a corpse.
            it = graphNodes_.erase(it);
        }

        // Out of the ready queue, so no worker can ever dequeue one.
        if (!dropped.empty()) {
            for (auto q = graphReady_.begin(); q != graphReady_.end(); ) {
                if ((*q)->state == PageNode::Dropped) q = graphReady_.erase(q);
                else ++q;
            }
        }

        // 2. Release the dependents. A node of ANOTHER component that was
        //    waiting on a dropped one becomes runnable with that input UNBOUND
        //    — i.e. it renders and records a miss, which is exactly what a
        //    consumer of a retired component is supposed to see. Mirrors
        //    completeGraphNode()'s promotion, minus the page.
        for (auto &n : dropped) {
            for (auto &wd : n->dependents) {
                if (auto dep = wd.lock()) {
                    if (dep->state == PageNode::Waiting && --dep->pendingDeps == 0) {
                        dep->state = PageNode::Ready;
                        graphReady_.push_back(dep);
                    }
                }
            }
            n->dependents.clear();
            for (auto &dm : n->demands) orphaned.push_back(dm);
            n->demands.clear();
        }

        // 2b. QBX-477 (inv. 17): mark the retired deps of every OTHER node
        //     still in flight. A node already past its first render can find
        //     a dep stale at verify-at-publish (the arm's own exclusion bumps
        //     the member's epoch) and its retry re-renders the deps through the
        //     legacy pull - a render of a retired component, on a worker, after
        //     this call returned, outside any node of it, so neither step 1
        //     nor step 3 saw it (live_flip_staying_latent under load: Stay's
        //     slot at 131072, `liveOwnedRefusals 1`). Marked, the retry keeps
        //     the page the dep already produced. Under queueLock_, as the retry
        //     reads the mark, so a retry either reads it or is counted in
        //     retryRefetches_ before it and waited for below.
        for (auto &kv : graphNodes_) {
            const std::shared_ptr<PageNode> &n = kv.second;
            if (inSet(kv.first.first) || n->state == PageNode::Dropped) continue;
            for (auto &d : n->deps) {
                const twComponent *dc = d ? d->component.get() : nullptr;
                if (dc && inSet(dc) &&
                    std::find(n->retiredDeps.begin(), n->retiredDeps.end(), dc) ==
                        n->retiredDeps.end())
                    n->retiredDeps.push_back(dc);
            }
        }

        // 3. Wait for the RUNNING ones. Bounded by one page render: a worker
        //    finishing a graph node re-takes queueLock_ in completeGraphNode()
        //    (which erases it from graphNodes_) and then notifies idleCv_ from
        //    workerLoop(), so this predicate is re-evaluated at every
        //    completion. No new node of the set can appear — expansionMutex_ is
        //    held above. QBX-477: and for a retry re-rendering one of them
        //    that started before step 2b (it notifies idleCv_ when it ends).
        idleCv_.wait(lock, [this, &inSet]() {
            for (auto &kv : graphNodes_) {
                if (inSet(kv.first.first) && kv.second->state == PageNode::Running)
                    return false;
            }
            for (auto &kv : retryRefetches_)
                if (kv.second > 0 && inSet(kv.first)) return false;
            return true;
        });
    }
    queueNotEmpty_.notify_all();

    // 4. Complete the orphaned demands OUTSIDE queueLock_ (the lock order
    //    completeGraphNode() uses for the same reason), counting each as NOT
    //    PRODUCED so the waiter can tell a delivered page from a retired one.
    for (auto &dm : orphaned) {
        std::lock_guard<std::mutex> dl(dm->m_);
        ++dm->notProduced_;
        if (--dm->outstanding_ == 0) dm->cv_.notify_all();
    }
}

// --- Proposal 19 dataflow stage 3: dependency-counting page scheduler --------

void CaptureRevalidator::GraphDemand::wait() {
    std::unique_lock<std::mutex> l(m_);
    cv_.wait(l, [this]() { return outstanding_ == 0 || aborted_; });
}

bool CaptureRevalidator::GraphDemand::waitFor(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> l(m_);
    return cv_.wait_for(l, timeout, [this]() { return outstanding_ == 0 || aborted_; });
}

bool CaptureRevalidator::GraphDemand::done() const {
    std::lock_guard<std::mutex> l(m_);
    return outstanding_ == 0;
}

int CaptureRevalidator::GraphDemand::notProduced() const {
    std::lock_guard<std::mutex> l(m_);
    return notProduced_;
}

bool CaptureRevalidator::GraphDemand::superseded() const {
    std::lock_guard<std::mutex> l(m_);
    return superseded_;
}

std::shared_ptr<CaptureRevalidator::GraphDemand>
CaptureRevalidator::requestGraphPages(std::shared_ptr<twComponent> root,
                                      offset_t startPos, int nPages,
                                      int priority) {
    return requestGraphPages(std::move(root), startPos, nPages, priority,
                             std::function<bool()>());
}

std::shared_ptr<CaptureRevalidator::GraphDemand>
CaptureRevalidator::requestGraphPages(std::shared_ptr<twComponent> root,
                                      offset_t startPos, int nPages,
                                      int priority,
                                      const std::function<bool()> &stillWanted) {
    auto demand = std::make_shared<GraphDemand>();
    demand->priority_ = priority;
    if (!root || nPages <= 0 || shutdown_) return demand;   // vacuously done

    // Serialize expansions; planPage() below takes component mutexes, so
    // queueLock_ is only ever taken in short bursts inside expandNode_.
    std::lock_guard<std::mutex> ex(expansionMutex_);

    // QBX-336: asked under the lock retireComponentNodes() also holds, so the
    // answer cannot change between the question and the planning (see the
    // header). The handle is not published yet, so no demand->m_ is needed.
    if (stillWanted && !stillWanted()) {
        demand->superseded_ = true;
        return demand;
    }

    const uint64_t cap = twOutputPage::FRAME_CAPACITY;
    std::vector<std::shared_ptr<PageNode>> roots;
    for (int i = 0; i < nPages; ++i) {
        auto n = expandNode_(root, startPos + (uint64_t)i * cap, priority, 0);
        if (n) roots.push_back(n);
    }

    {
        std::lock_guard<std::mutex> lock(queueLock_);
        for (auto &n : roots) {
            if (n->state == PageNode::Done) continue;
            n->demands.push_back(demand);
            // No demand->m_ needed: the handle is not published to any waiter
            // until we return it.
            ++demand->outstanding_;
        }
    }
    queueNotEmpty_.notify_all();
    return demand;
}

// Expand one (component, pageStart) node: plan it, expand its deps, wire the
// dependency counters, and enqueue it if already runnable. Caller holds
// expansionMutex_; queueLock_ is taken only in short bursts (see the
// expansionMutex_ declaration for the lock-order rationale).
std::shared_ptr<CaptureRevalidator::PageNode>
CaptureRevalidator::expandNode_(std::shared_ptr<twComponent> comp,
                                offset_t pageStart, int priority, int depth) {
    // Depth guard (cyclic graphs are excluded by FreezeContext at render;
    // this guards the structural walk). 64, not 32: since twPluginChain plans
    // its last insert (fix/stateful-insert-retry) every insert on a path is a
    // planner level of its own, so a nested folder with full chains on every
    // level is deeper than it used to be. A real graph is far below either.
    if (!comp) return nullptr;
    if (depth > kMaxExpandDepth) {
        // Counted, not only refused (proposal 55 T7): a dropped dep is a page
        // nothing planned, and before this nothing could see one.
        statDepthDrops_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    {
        uint64_t seen = statMaxDepth_.load(std::memory_order_relaxed);
        while ((uint64_t)depth > seen &&
               !statMaxDepth_.compare_exchange_weak(seen, (uint64_t)depth,
                                                    std::memory_order_relaxed)) {
        }
    }

    const NodeKey key{comp.get(), pageStart};
    {
        std::lock_guard<std::mutex> lock(queueLock_);
        auto it = graphNodes_.find(key);
        if (it != graphNodes_.end()) return it->second;   // dedup, any state
    }

    // Plan OUTSIDE queueLock_ (takes the component's own mutex).
    twPagePlan plan = comp->planPage(pageStart);

    // planPage() reads contentEpochNow() before it walks anything, and the
    // counter starts at 1 — a zero here means a planner override forgot to
    // stamp the plan, which would silently disable verify-at-publish for that
    // component (the whole node would look permanently up to date).
    assert(plan.epoch != 0 && "planPage() must stamp plan.epoch");

    auto node = std::make_shared<PageNode>();
    node->component = std::move(comp);
    node->pageStart = pageStart;
    node->priority = priority;
    node->observedEpoch = plan.epoch;
    node->plan = std::move(plan);

    // Children first (recursion still under expansionMutex_, no queueLock_).
    std::vector<std::shared_ptr<PageNode>> childNodes;
    childNodes.reserve(node->plan.deps.size());
    for (const twPageDep &d : node->plan.deps) {
        if (auto c = expandNode_(d.producer, d.pageStart, priority, depth + 1))
            childNodes.push_back(std::move(c));
    }

    {
        std::lock_guard<std::mutex> lock(queueLock_);
        auto inserted = graphNodes_.emplace(key, node);
        if (!inserted.second) return inserted.first->second;   // paranoia

        for (auto &c : childNodes) {
            node->deps.push_back(c);
            if (c->state != PageNode::Done) {
                ++node->pendingDeps;
                c->dependents.push_back(node);
            }
        }
        // Predecessor edge: in-position-order execution + DSP state chaining
        // for the SAME component, when its previous page is in flight.
        if (pageStart >= (uint64_t)twOutputPage::FRAME_CAPACITY) {
            auto it = graphNodes_.find(
                NodeKey{node->component.get(),
                        pageStart - twOutputPage::FRAME_CAPACITY});
            if (it != graphNodes_.end()) {
                node->predecessor = it->second;
                if (it->second->state != PageNode::Done) {
                    ++node->pendingDeps;
                    it->second->dependents.push_back(node);
                }
            }
        }
        if (node->pendingDeps == 0) {
            node->state = PageNode::Ready;
            graphReady_.push_back(node);
        }
    }
    queueNotEmpty_.notify_one();
    return node;
}

// Execute one READY node: bind the deps' pages, render via the virtual freeze
// path, verify-at-publish (one bounded retry), then complete.
void CaptureRevalidator::processGraphNode(const std::shared_ptr<PageNode> &node) {
    {
        // The worker claimed this node (state = Running) when it dequeued it;
        // all that is left here is the retirement check, for the shutdown /
        // direct-call paths that did not go through workerLoop().
        std::lock_guard<std::mutex> lock(queueLock_);
        if (node->state == PageNode::Dropped) return;
        node->state = PageNode::Running;
    }

    // QBX-527's test seam: nothing unless armed (delayPagesForTest).
    if (const int64_t until = g_latePagesUntilNs.load(std::memory_order_acquire)) {
        const auto now = std::chrono::steady_clock::now();
        const auto end = std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::nanoseconds(until)));
        if (end > now) {
            g_latePagesNodes.fetch_add(1, std::memory_order_relaxed);
            std::this_thread::sleep_until(end);
        }
    }

    // Deps are Done (guaranteed by the counters); their results are immutable.
    twFrozenInputs inputs;
    for (auto &d : node->deps)
        if (d->result) inputs.bind(d->component.get(), d->pageStart, d->result);
    std::shared_ptr<twOutputPage> prev =
        node->predecessor ? node->predecessor->result : nullptr;

    std::shared_ptr<twOutputPage> page =
        node->component->freezePageWithInputs(node->pageStart, inputs, prev);

    // QBX-477's test seam: nothing unless armed (setVerifyHoldForTest).
    if (verifyHoldArmed_.load(std::memory_order_acquire)) verifyHoldForTest_(node);

    // Verify-at-publish, part 1: are the deps' pages still current? One bounded
    // retry with freshly frozen deps; content correctness holds regardless
    // (the stage-2 legacy fallback inside the render), the retry improves cache
    // quality after a mid-render edit.
    //
    // ONLY A STALE DEP RETRIES — a MISS never does. A miss means the render
    // read a producer page the plan did not declare; the legacy pull already
    // rendered it, so the content is correct. A retry cannot do better: it
    // re-binds node->deps and nothing else, so the undeclared producer is just
    // as unbound the second time and the same misses recur. What the retry DID
    // do is render this node's page a second time, and for a component whose
    // render advances state that no page carries — a plugin slot processor,
    // whose DSP memory lives in the plugin and whose continuity is its own
    // lastEnd_ (plugins inv. 40) — rendering page P after P is a reposition:
    // the slot resets the plugin. That was a click and a ~4 dB dip at every
    // page boundary behind a stateful master insert (fix/stateful-insert-retry:
    // twPluginChain planned its input instead of its last insert). A miss is a
    // PLANNER bug: counted (graphStats().missPages) and logged once, never
    // retried.
    //
    // The comparison is LIKE FOR LIKE, in the dep component's OWN counter:
    // `d->observedEpoch` is the epoch of `d->component` that the page d
    // published corresponds to, versus that same component's epoch now. The
    // page's own `contentEpoch` stamp cannot be used here — it is written by
    // whichever component actually RENDERED the page, which is not always the
    // dep: an insert-less twPluginChain forwards its track mix's page verbatim,
    // so the page carries the MIX's counter while the CHAIN's counter is what
    // gets compared. Two independent counters cannot be ordered at all, so the
    // answer was noise in BOTH directions: whichever counter happened to run
    // ahead decided it, permanently — a real edit went unnoticed, or (what the
    // graph stats actually showed on the app's topology) the test stood
    // permanently true and every such node retried for nothing. Same-counter
    // is the only comparison that means anything, which is the rule
    // twStreamingLatch already records: a remembered observation of ONE counter
    // compared against itself cannot drift.
    bool staleDep = false;
    for (auto &d : node->deps) {
        if (d->result && d->observedEpoch < d->component->contentEpochNow()) {
            staleDep = true;
            break;
        }
    }
    if (!inputs.misses.empty()) {
        statMissPages_.fetch_add(inputs.misses.size(), std::memory_order_relaxed);
        static std::atomic<bool> loggedMiss{false};
        if (!loggedMiss.exchange(true, std::memory_order_relaxed)) {
            const auto &m = inputs.misses.front();
            TW_LOGW("schedule",
                    "[SCHED] incomplete plan: a render of %s@%lld read %s@%lld, "
                    "which its planPage() did not declare (%zu miss(es) on this "
                    "node; not retried, logged once per process)",
                    typeid(*node->component).name(), (long long)node->pageStart,
                    m.first ? typeid(*m.first).name() : "(null)",
                    (long long)m.second, inputs.misses.size());
        }
    }
    if (staleDep && node->attempts++ < 1) {
        statNodeRetries_.fetch_add(1, std::memory_order_relaxed);
        // Drop what attempt 1 published FIRST, or the retry cannot do anything:
        // freezePageWithInputs() goes through twComponent::freezePage(), whose
        // cache lookup finds the page attempt 1 just wrote — frozen and stamped
        // at the current epoch — and returns it untouched. The re-render never
        // ran, so a node that noticed a stale dependency published the very
        // content it had just diagnosed as wrong. Range-scoped, so only THIS
        // page goes stale; every other page of this component is re-blessed to
        // the new epoch by invalidatePagesInRange itself.
        //
        // But only when there IS a cached page here — the same test, for the
        // same reasons, as the self-stale invalidate below. A forwarding
        // component (twPluginChain caches nothing of its own) has no page to
        // drop, and its invalidatePagesInRange() is not a no-op: it forwards to
        // every insert and bumps their epochs, so the other in-flight insert
        // nodes read as self-stale and are re-demanded — re-renders through
        // stateful processors. Its re-render re-reads the freshly bound dep.
        const offset_t retryEnd =
            node->pageStart + (offset_t)twOutputPage::FRAME_CAPACITY;
        bool cachedHere = false;
        for (const auto &cached :
                 node->component->getPagesInRange(node->pageStart, retryEnd)) {
            if (cached && cached->validAspects != 0) cachedHere = true;
        }
        if (cachedHere)
            node->component->invalidatePagesInRange(node->pageStart, retryEnd);
        // That invalidate BUMPED this component's epoch. Re-observe before the
        // re-render, or the scheduler's own bump would read back as an edit:
        // the self-staleness test below would fire on every retrying node, and
        // since it re-stales the page, the readahead would re-demand it, retry
        // again, and livelock.
        //
        // AND RE-OBSERVE BEFORE THE FRESH DEPS ARE FETCHED, NOT AFTER (QBX-418).
        // The fetch below is a legacy recursive render of everything upstream,
        // and it reads whatever the graph holds WHILE it runs. An edit landing
        // during it leaves `fresh` holding PRE-edit content, and the edit's
        // root walk bumps this component too (bottom-up, after the deps). Read
        // after the fetch, the observation already contains that bump: the
        // self-staleness test below compares equal and the page rendered from
        // pre-edit deps is published AS CURRENT, which nothing re-stales again.
        // Measured as qxa.rec_union_cycle_inside's silent master page 65536
        // (schedule CONTRACT inv. 8): the bus mix's retry fetched the lane
        // while the take placement had it mid-edit under the still-playing
        // cycle readahead, published the result current, and the render served
        // it. Read here, the only bump the observation can contain is our own
        // invalidate, and every edit from now on — during the fetch or during
        // the re-render — moves the counter past it.
        node->observedEpoch = node->component->contentEpochNow();
        twFrozenInputs fresh;
        for (auto &d : node->deps) {
            // A dep with no result was retired (or produced nothing): there is
            // nothing to refresh, and re-requesting a retired component from a
            // worker is exactly what retirement exists to prevent.
            if (!d->result) continue;
            // QBX-477 (inv. 17): nor one that HAS a result but was retired
            // since - it keeps the page it produced. Asked and counted under
            // queueLock_, the lock retireComponentNodes() marks under, so the
            // retirement either marked it first or waits for this re-render.
            const twComponent *dc = d->component.get();
            {
                std::lock_guard<std::mutex> lock(queueLock_);
                if (std::find(node->retiredDeps.begin(), node->retiredDeps.end(),
                              dc) != node->retiredDeps.end()) {
                    statRetiredRefetchSkips_.fetch_add(1, std::memory_order_relaxed);
                    fresh.bind(dc, d->pageStart, d->result);
                    continue;
                }
                ++retryRefetches_[dc];
            }
            auto p = d->component->requestPage(
                d->pageStart, nullptr, 0,
                (length_t)twOutputPage::FRAME_CAPACITY, 0, nullptr);
            {
                std::lock_guard<std::mutex> lock(queueLock_);
                auto it = retryRefetches_.find(dc);
                if (it != retryRefetches_.end() && --it->second <= 0)
                    retryRefetches_.erase(it);
            }
            idleCv_.notify_all();   // a retirement may be waiting on it
            if (p) fresh.bind(dc, d->pageStart, p);
        }
        page = node->component->freezePageWithInputs(node->pageStart, fresh, prev);
    }

    // Verify-at-publish, part 2 — SELF staleness. The dep test above only
    // covers the inputs; the node's own PLAN (which deps exist at all, and for
    // twTrackMix which clip resolves to which component at which position) was
    // captured by planPage() at expansion time. If this component's content
    // changed since, the structure we just rendered is the PRE-EDIT
    // arrangement — a moved clip rendered at its old position — and no amount
    // of re-freezing the same dep set can fix it, because the dep set itself is
    // the wrong one. So: do NOT retry here. Publish the page (a consumer that
    // needs audio right now is better served by outdated audio than by
    // silence — proposal 16's RT stale-page fallback exists for exactly this
    // window), and immediately re-stale it so it reads outdated. The
    // epoch-scoped readahead supersession in AudioEngine then re-demands the
    // position, which runs expandNode_ again and re-plans against the edited
    // graph. Terminating: the fresh plan's epoch is the current one, so the
    // re-run publishes a current page unless yet another edit lands.
    //
    // The invalidate goes BEFORE completeGraphNode() on purpose: completing
    // wakes the demand's waiters, and a waiter that observed the page as
    // current in that window would consume exactly the outdated audio this
    // check exists to reject.
    if (node->observedEpoch < node->component->contentEpochNow()) {
        statSelfStale_.fetch_add(1, std::memory_order_relaxed);
        // Invalidate only when there is really a CACHED page here that would
        // otherwise read as current. Two reasons, both load-bearing:
        //   * Most components on a track cache nothing — twTrackMix mints a
        //     fresh page per freeze and an insert-less twPluginChain forwards
        //     its input's page — so there would be no page to re-stale, and
        //   * invalidatePagesInRange() BUMPS the component's epoch, which is
        //     shared by every page of that component. A bump nobody needs makes
        //     the OTHER in-flight nodes of the same component (the readahead
        //     demands several pages at once) read as self-stale in turn, and
        //     that cascade is a re-demand loop, not a fix.
        // getPagesInRange(), NOT getPageIfExists(): the latter is the audio
        // thread's TRY-lock probe and answers "not right now" under contention,
        // which here would silently skip a re-stale that was owed.
        const offset_t pageEnd =
            node->pageStart + (offset_t)twOutputPage::FRAME_CAPACITY;
        bool readsCurrent = false;
        for (const auto &cached :
                 node->component->getPagesInRange(node->pageStart, pageEnd)) {
            if (cached && cached->validAspects != 0 &&
                cached->contentEpoch.load() >= node->component->contentEpochNow())
                readsCurrent = true;
        }
        if (readsCurrent)
            node->component->invalidatePagesInRange(node->pageStart, pageEnd);
    }
    statNodesExecuted_.fetch_add(1, std::memory_order_relaxed);

    completeGraphNode(node, std::move(page));
}

void CaptureRevalidator::completeGraphNode(const std::shared_ptr<PageNode> &node,
                                           std::shared_ptr<twOutputPage> page) {
    std::vector<std::shared_ptr<GraphDemand>> toNotify;
    {
        std::lock_guard<std::mutex> lock(queueLock_);
        node->result = std::move(page);
        node->state = PageNode::Done;
        for (auto &wd : node->dependents) {
            if (auto dep = wd.lock()) {
                if (dep->state == PageNode::Waiting && --dep->pendingDeps == 0) {
                    dep->state = PageNode::Ready;
                    graphReady_.push_back(dep);
                }
            }
        }
        node->dependents.clear();
        toNotify.swap(node->demands);
        // Done nodes leave the dedup map immediately: their pages live on in
        // the components' own caches; dependents still hold their shared_ptrs
        // until they run. A future demand re-plans and cache-hits instead.
        graphNodes_.erase(NodeKey{node->component.get(), node->pageStart});
    }
    queueNotEmpty_.notify_all();

    for (auto &dm : toNotify) {
        std::lock_guard<std::mutex> dl(dm->m_);
        if (--dm->outstanding_ == 0) dm->cv_.notify_all();
    }
}

void CaptureRevalidator::processRevalidationJob(const CaptureRevalidationJob& job) {
    assert(job.object);
    assert(job.aspects != 0);

    IRevalidatable *const object = job.object;
    std::shared_ptr<CapturePageData> nextPage;
    uint32_t aspects = job.aspects;

    // === CRITICAL SECTION 1: Check state, CLAIM, and allocate page ===
    {
        std::unique_lock<std::mutex> lock(object->revalMutex());

        // Check if object still needs revalidation (state may have changed while queued)
        // _nolock: we hold the lock (std::lock_guard above)
        if (!object->revalNeeded_nolock(aspects)) {
            // Balance the revalAddRef() from scheduleRevalidation() on EVERY exit
            // path (this early-out used to leak a ref, over-holding the object).
            lock.unlock();
            object->revalRemoveRef();
            return;
        }

        // ONE WORKER PER OBJECT (schedule CONTRACT invariant 14, QBX-470).
        // nextPage is the claim holder's alone; a second worker writing it is
        // the race this closes. Our aspects ride on the holder's claim, which
        // runs them before it lets go -- so nothing is lost and nothing waits.
        if (!object->revalClaim_nolock(aspects)) {
            lock.unlock();
            object->revalRemoveRef();
            return;
        }

        // Get or allocate nextPage (under lock)
        nextPage = object->revalGetNextPage_nolock();
        if (!nextPage) {
            nextPage = pagePool_->allocatePage();
            if (!nextPage) {
                // Pool exhausted: re-queue at lowest priority and skip for now
                // (with anything deferred to us, which the re-queued job now
                // carries). Refused while the object is retiring (inv. 16).
                aspects |= object->revalTakeDeferred_nolock();
                object->revalRelease_nolock();
                scheduleRevalidation(object, aspects, 0);
                // Unlock before removing reference.
                lock.unlock();
                object->revalRemoveRef();
                return;
            }
            object->revalSetNextPage_nolock(nextPage);
        }
    }  // Release lock before potentially long-running recomputation

    // Rounds: our own aspects first, then whatever other jobs deferred to us
    // while we computed. Every round holds the claim, so every round's
    // nextPage is ours alone.
    for (;;) {
        // === REVALIDATE (blocking, OUTSIDE locks) ===
        // This may take 10-100ms depending on aspect complexity
        // No locks held, so UI/audio threads can proceed
        // Dispatch to the object's virtual recomputation methods
        const uint32_t succeeded = dispatchRecomputation(object, aspects, *nextPage);

        if (succeeded != 0) {
            // === CRITICAL SECTION 2: Atomic swap and mark valid ===
            std::lock_guard<std::mutex> objectLock(object->revalMutex());
            object->revalSwapPages_nolock();

            // Now currentPage is nextPage. Update its metadata while holding page lock
            // to prevent concurrent reads from seeing torn updates.
            std::lock_guard<std::mutex> pageLock(nextPage->pageMutex);
            nextPage->validAspects |= succeeded;
            nextPage->generation++;
        }
        // else: nothing recomputed (e.g. preview source not materializable
        // yet). Keep the current page as-is; nextPage stays parked on the
        // object for the retry that the next getCapture() schedules.

        if (succeeded != 0) {
            // Phase 5e.6: notify the object (no locks held) so it can queue a UI
            // repaint — without this, a preview that lands while the app is idle
            // stays invisible until some unrelated repaint happens.
            object->revalCompleted(succeeded);
        }

        // === CRITICAL SECTION 3: next round, or release the claim ===
        std::unique_lock<std::mutex> lock(object->revalMutex());
        aspects = object->revalTakeDeferred_nolock();
        if (aspects == 0 || !object->revalNeeded_nolock(aspects)) {
            object->revalRelease_nolock();
            break;
        }
        nextPage = object->revalGetNextPage_nolock();
        if (!nextPage) {
            nextPage = pagePool_->allocatePage();
            if (!nextPage) {
                // Pool exhausted: the deferred aspects go back on the queue,
                // as a fresh job would (invariant 2). If the object is being
                // retired, scheduleRevalidation() refuses it (inv. 16): this
                // job is still counted in flight, so the retirement waits for
                // it, but its queue drop has already run.
                object->revalRelease_nolock();
                scheduleRevalidation(object, aspects, 0);
                break;
            }
            object->revalSetNextPage_nolock(nextPage);
        }
    }

    object->revalRemoveRef();
}

uint32_t CaptureRevalidator::dispatchRecomputation(IRevalidatable* object, uint32_t aspects, CapturePageData& page) {
    // Phase 5: Unified rendering dispatch
    // Preview now uses freezePreviewPage() pipeline (same as playback);
    // Metadata/Export still use legacy recomputeXXX for now.
    uint32_t succeeded = 0;

    if (aspects & Preview) {
        // Let the object materialize its preview source first (e.g. a container
        // cut's offline capture). On failure the Preview aspect stays stale so
        // the next getCapture() retries once the source becomes available.
        //
        // THAT RETRY IS THE DESIGN, NOT A FAILURE (QBX-259), so it is counted
        // rather than logged: see IRevalidatable::notePrepRetry() for what the
        // ERROR line cost, measured. Silent while this is a retry; once, at
        // WARN, for an object that has stopped converging -- which is the one
        // case a reader has to act on, because it means a clip that stays a
        // grey box.
        if (!object->revalPrepPreview()) {
            if (object->notePrepRetry()) {
                TW_LOGW( "schedule",
                         "[PREVIEW] obj=%p has not materialized its preview "
                         "source in %d attempts; it stays blank until the "
                         "content becomes available",
                         (void*)object, IRevalidatable::kMaxPrepAttempts );
            }
            aspects &= ~Preview;
        } else {
            // Converged. Dropping the streak here is what keeps the counter a
            // streak: an object that blips once per project load must never
            // accumulate its way to the stuck report over a session.
            object->notePrepConverged();
        }
    }

    if (aspects & Preview) {
        // Phase 5: Use freezePreviewPage() for preview rendering
        // Provides lower-resolution waveform data via unified DSP pipeline.
        // Falls back to previous page if new page not ready (non-blocking).

        std::shared_ptr<twComponent> rootComp = object->revalRootComponent();

        // Preview rendering parameters:
        // - previewSampleRate: 1000 Hz typical for waveform visualization
        // - fullSampleRate: actual component rate for state consistency
        // - previousPage: current page for fallback if new page not ready
        int previewRate = 1000;  // Configurable: lower = coarser visualization
        int fullRate = 48000;    // TODO: get from environment

        auto frozenPage = rootComp->freezePreviewPage(
            0,                       // startPos: 0 for full preview
            page.PAGE_SIZE / sizeof(float),  // length: full page capacity
            previewRate,
            fullRate,
            nullptr                  // No previous page (revalidator manages fallback)
        );

        TW_LOGD( "schedule", "[PREVIEW] recompute obj=%p comp=%p -> %s validFrames=%u",
                (void*)object, (void*)rootComp.get(),
                frozenPage ? "page" : "NULL",
                frozenPage ? frozenPage->validFrames : 0u );

        if( frozenPage && frozenPage->validFrames > 0 ) {
            // Copy frozen preview samples into CapturePageData
            size_t samplesToCopy = std::min((size_t)frozenPage->validFrames, (size_t)page.PAGE_SIZE / sizeof(float));
            if( samplesToCopy > 0 ) {
                // Channel 0 of the frozen preview page into the CapturePageData,
                // as FLOAT SAMPLES. That is what a Preview aspect page contains
                // -- see the doc comment on CapturePageData, and proposal 36
                // trap 26, settled at B8: the one reader that treated this
                // buffer as preview_t probes (SPlainWave::getPreview) was
                // unreachable and has been removed rather than "fixed", because
                // this page carries no probe geometry to fix it against.
                //
                // Channel 0 and not a fold: nothing reads the payload at all,
                // so a wider or folded preview page would be width for its own
                // sake. The waveform the user SEES is the "preview.peaks"
                // probe array, which since B8 folds every channel -- computed
                // in SObject::straightCalcPreviewData, not here.
                memcpy(page.data, frozenPage->channelPtr(0), samplesToCopy * sizeof(float));
                page.validAspects |= Preview;
                succeeded |= Preview;
            }
        }
    }

    if (aspects & Metadata) {
        object->revalRecomputeMetadata(page);
        succeeded |= Metadata;
    }
    if (aspects & Export) {
        object->revalRecomputeExport(page);
        succeeded |= Export;
    }

    // Aspects requested but not handled above (e.g. Playback) keep the
    // historical behavior of being marked valid by the caller.
    succeeded |= (aspects & ~(Preview | Metadata | Export));

    return succeeded;
}

// (Dataflow stage 6: processComponentFreezingJob and its queue were retired —
// zero callers; page pre-computation is the graph scheduler's job.)
