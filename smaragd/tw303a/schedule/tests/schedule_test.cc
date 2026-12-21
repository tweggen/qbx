// tw/schedule module test: CaptureRevalidator::retireObject() lifetime contract
// (proposal 19 crash fix). The reval queue holds BORROWED IRevalidatable*; an
// object destroyed while a worker still has a queued/in-flight job for it is a
// use-after-free (the observed crash: SCut::buildCapture_() locks a destroyed
// captureBuildMutex_ → std::mutex::lock() throws → terminate). retireObject(),
// called from the object's destructor, must (1) drop every queued job for it and
// (2) block until no worker is still processing it. This test verifies both,
// deterministically, without the app/UI.
#include "tw/schedule/capture_revalidator.h"
#include "tw/schedule/revalidatable.h"
#include "tw/schedule/capture_aspects.h"
#include "tw/pages/capture_page_pool.h"
#include "tw/graph/twcomponent.h"
#include "tw/graph/twlatch.h"
#include "tw/graph/tw303aenv.h"

#include <atomic>
#include <functional>
#include <chrono>
#include <thread>
#include <vector>
#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { printf("ok   %s\n", msg); }                             \
        else      { printf("FAIL %s\n", msg); ++failures; }                 \
    } while (0)

using namespace std::chrono_literals;

// Stub revalidatable mirroring SCut's crash site: revalPrepPreview() does
// "buildCapture_"-like work — it locks its OWN mutex and sleeps (tens of ms) —
// then returns false so the generic preview render (which would need a real
// twComponent) is skipped. A worker touching this object after it is destroyed
// would be a UAF; retireObject() must make that impossible.
class SlowReval : public IRevalidatable {
public:
    mutable std::mutex m_;
    std::mutex buildMutex_;                        // stands in for captureBuildMutex_
    std::shared_ptr<CapturePageData> next_;
    std::atomic<int>  refs_{0};
    std::atomic<bool> inPrep_{false};
    std::atomic<bool> prepDone_{false};
    std::atomic<int>  prepCount_{0};
    int prepSleepMs_ = 60;

    std::mutex& revalMutex() const override { return m_; }
    void revalAddRef() override { ++refs_; }
    void revalRemoveRef() override { --refs_; }
    bool revalNeeded_nolock(uint32_t) const override { return true; }
    std::shared_ptr<CapturePageData> revalGetNextPage_nolock() const override { return next_; }
    void revalSetNextPage_nolock(std::shared_ptr<CapturePageData> p) override { next_ = p; }
    void revalSwapPages_nolock() override {}
    std::shared_ptr<twComponent> revalRootComponent() override { return nullptr; }
    void revalRecomputeMetadata(CapturePageData&) override {}
    void revalRecomputeExport(CapturePageData&) override {}
    bool revalPrepPreview() override {
        inPrep_.store(true);
        {
            std::lock_guard<std::mutex> lk(buildMutex_);   // the crash-site lock
            std::this_thread::sleep_for(std::chrono::milliseconds(prepSleepMs_));
        }
        ++prepCount_;
        prepDone_.store(true);
        inPrep_.store(false);
        return false;   // skip generic render (no real component in this stub)
    }
};

// --- Dataflow stage 3 stubs -------------------------------------------------
// A minimal producer/consumer pair over the REAL latch plumbing, so the
// scheduler is exercised end-to-end: GraphSource renders a position ramp and
// exposes an output latch; GraphPass reads its input plug (readStreamingData
// -> copyData -> the bound-page seam) and passes it through.

static float rampVal(long long p) { return (float)((p % 977) + 1) / 1000.0f; }

class GraphSource : public twComponent {
public:
    explicit GraphSource(tw303aEnvironment &e) : twComponent(e) {}
    offset_t pos = 0;
    std::mutex logM;
    std::vector<offset_t> renderLog;   // start position of every real render
    // Render gate (the playback_test ToneComponent::renderDelayMs idea, made
    // deterministic instead of timed): a test can hold this component inside
    // renderFrames and act while its CONSUMER's node is planned but not yet
    // executed — the exact window a mid-render edit lands in.
    std::atomic<bool> inRender{false};
    std::atomic<bool> gateOpen{true};

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos = p; return 0; }
    void reset() override { pos = 0; }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        inRender.store(true);
        for (int i = 0; i < 5000 && !gateOpen.load(); ++i)
            std::this_thread::sleep_for(1ms);
        inRender.store(false);
        { std::lock_guard<std::mutex> l(logM); renderLog.push_back(pos); }
        for (length_t i = 0; i < n; ++i) out[i] = rampVal((long long)(pos + i));
        pos += (offset_t)n;
        return n;
    }
    void createOutputLatches() override {
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 0);
    }
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "src"; }
    int renders() { std::lock_guard<std::mutex> l(logM); return (int)renderLog.size(); }
};

class GraphPass : public twComponent {
public:
    explicit GraphPass(tw303aEnvironment &e) : twComponent(e) {}
    offset_t pos = 0;
    std::atomic<int> renders{0};

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos = p; return 0; }
    void reset() override { pos = 0; }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        ++renders;
        std::shared_ptr<twLatchOutput> plug =
            pInputPlugs_.empty() ? nullptr : pInputPlugs_[0];
        length_t got = 0;
        if (plug)
            got = static_cast<twLatchStreamingOutput *>(plug.get())
                      ->readStreamingData(out, n);
        for (length_t i = got; i < n; ++i) out[i] = 0.f;
        pos += (offset_t)n;
        return n;
    }
    void createOutputLatches() override {
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 0);
    }
    idx_t getNInputs() const override { return 1; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return "in"; }
    const char *getOutputName(idx_t) const override { return "out"; }
};

// QBX-477: a pass-through whose FIRST render can be held, so a test acts while
// the node is past its first render and before verify-at-publish - the window
// in which a live arm's exclusion stales the dep and its retirement takes it.
class HeldPass : public GraphPass {
public:
    explicit HeldPass(tw303aEnvironment &e) : GraphPass(e) {}
    std::atomic<bool> firstHeld{false};
    std::atomic<bool> gateOpen{false};
    length_t renderFrames(sample_t *out, length_t n, const sample_t *in,
                          length_t inN, idx_t ch) override {
        if (renders.load() == 0) {
            firstHeld.store(true);
            for (int i = 0; i < 5000 && !gateOpen.load(); ++i)
                std::this_thread::sleep_for(1ms);
        }
        return GraphPass::renderFrames(out, n, in, inN, ch);
    }
};

// A source that also counts how often it was PLANNED. retireComponentNodes()
// promises that a later demand plans FRESH rather than adopting the node it
// just retired, and the plan count is the only place that is visible: a
// re-planned page renders identically to an adopted one.
class CountingSource : public GraphSource {
public:
    explicit CountingSource(tw303aEnvironment &e) : GraphSource(e) {}
    std::atomic<int> plans{0};
    twPagePlan planPage(offset_t pageStart) override {
        ++plans;
        return GraphSource::planPage(pageStart);
    }
};

// QBX-418: a source whose CONTENT is a level an edit can change, and whose
// renders can be held one at a time BY ORDINAL. The level is read at the top of
// renderFrames, before any hold, so a render that an edit lands in the middle
// of produces the PRE-edit content -- which is what a real upstream render that
// is already walking the old graph does. GraphSource's single gate cannot say
// "let the first render through, hold the second".
class LevelSource : public twComponent {
public:
    explicit LevelSource(tw303aEnvironment &e) : twComponent(e) {}
    offset_t pos = 0;
    std::atomic<float> level{0.25f};
    std::atomic<int> rendersStarted{0};   // ordinal of the render in progress
    std::atomic<int> allowedUpTo{1 << 30};   // renders past this ordinal wait

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos = p; return 0; }
    void reset() override { pos = 0; }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        const float lv = level.load();
        const int k = ++rendersStarted;
        for (int i = 0; i < 5000 && k > allowedUpTo.load(); ++i)
            std::this_thread::sleep_for(1ms);
        for (length_t i = 0; i < n; ++i) out[i] = lv;
        pos += (offset_t)n;
        return n;
    }
    void createOutputLatches() override {
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 0);
    }
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "lvl"; }
};

static bool waitFor(const std::function<bool()> &cond, int ms = 5000)
{
    for (int i = 0; i < ms && !cond(); ++i)
        std::this_thread::sleep_for(1ms);
    return cond();
}

// Bounded wait for a demand, so a broken retirement fails the test instead of
// hanging it (a hang is a failure too, but a named one is a better bug report).
static bool waitDemand(const std::shared_ptr<CaptureRevalidator::GraphDemand> &d,
                       int ms = 5000)
{
    for (int i = 0; i < ms && !d->done(); ++i)
        std::this_thread::sleep_for(1ms);
    return d->done();
}

// --- QBX-470: one revalidation in flight per object -------------------------
// Mirrors SObject's two-page model (swap publishes next_ as current_ and
// clears next_). Metadata blocks on a gate so a second job for the SAME object
// can be dequeued while the first is mid-recompute; every recompute records
// how many recomputes are running on this object and which page it writes.
class ClaimReval : public IRevalidatable {
public:
    mutable std::mutex m_;
    std::shared_ptr<CapturePageData> next_, current_;
    std::atomic<int>  refs_{0};
    std::atomic<uint32_t> computed_{0};
    std::atomic<int>  running_{0}, maxRunning_{0};
    std::atomic<int>  metaRuns_{0}, exportRuns_{0};
    std::atomic<bool> metaEntered_{false}, exportEntered_{false}, gateOpen_{false};
    std::atomic<CapturePageData *> metaPage_{nullptr}, exportPage_{nullptr};

    std::mutex& revalMutex() const override { return m_; }
    void revalAddRef() override { ++refs_; }
    void revalRemoveRef() override { --refs_; }
    bool revalNeeded_nolock(uint32_t a) const override { return (computed_.load() & a) != a; }
    std::shared_ptr<CapturePageData> revalGetNextPage_nolock() const override { return next_; }
    void revalSetNextPage_nolock(std::shared_ptr<CapturePageData> p) override { next_ = p; }
    void revalSwapPages_nolock() override { current_ = next_; next_ = nullptr; }
    std::shared_ptr<twComponent> revalRootComponent() override { return nullptr; }
    void enter() {
        const int r = ++running_;
        int m = maxRunning_.load();
        while (r > m && !maxRunning_.compare_exchange_weak(m, r)) {}
    }
    void revalRecomputeMetadata(CapturePageData &page) override {
        enter();
        metaPage_.store(&page);
        metaEntered_.store(true);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!gateOpen_.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        ++metaRuns_;
        computed_.fetch_or(Metadata);
        --running_;
    }
    void revalRecomputeExport(CapturePageData &page) override {
        enter();
        exportPage_.store(&page);
        exportEntered_.store(true);
        ++exportRuns_;
        computed_.fetch_or(Export);
        --running_;
    }
};

// --- QBX-474: a pool-exhaustion re-queue racing retireObject() --------------
// Like ClaimReval, plus a gate inside revalNeeded_nolock (the FIRST check a
// job makes, under revalMutex, before it claims and allocates) so a job can be
// held in flight at the top of CRITICAL SECTION 1, and a count of every
// revalNeeded_nolock call: each one is a job dequeued and run against this
// object, so a count that moves after retireObject() returned is a job that
// touched a retired object.
class RequeueReval : public IRevalidatable {
public:
    mutable std::mutex m_;
    std::shared_ptr<CapturePageData> next_, current_;
    std::atomic<int>  refs_{0};
    std::atomic<uint32_t> computed_{0};
    mutable std::atomic<int>  needCalls_{0};
    mutable std::atomic<bool> holdNeed_{false}, needEntered_{false};
    std::atomic<bool> needGate_{false};
    std::atomic<bool> metaEntered_{false}, metaGate_{false};
    std::atomic<int>  exportRuns_{0};

    std::mutex& revalMutex() const override { return m_; }
    void revalAddRef() override { ++refs_; }
    void revalRemoveRef() override { --refs_; }
    bool revalNeeded_nolock(uint32_t a) const override {
        ++needCalls_;
        if (holdNeed_.exchange(false)) {          // hold the first call only
            needEntered_.store(true);
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (!needGate_.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(1ms);
        }
        return (computed_.load() & a) != a;
    }
    std::shared_ptr<CapturePageData> revalGetNextPage_nolock() const override { return next_; }
    void revalSetNextPage_nolock(std::shared_ptr<CapturePageData> p) override { next_ = p; }
    void revalSwapPages_nolock() override { current_ = next_; next_ = nullptr; }
    std::shared_ptr<twComponent> revalRootComponent() override { return nullptr; }
    void revalRecomputeMetadata(CapturePageData &) override {
        metaEntered_.store(true);
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!metaGate_.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        computed_.fetch_or(Metadata);
    }
    void revalRecomputeExport(CapturePageData &) override {
        ++exportRuns_;
        computed_.fetch_or(Export);
    }
};

int main()
{
    // ---- Test 1: retireObject() DRAINS an in-flight job -------------------
    // Schedule a job, wait until a worker is inside revalPrepPreview(), then
    // retire. retireObject() must not return until that job has completed —
    // otherwise the subsequent destruction would race the worker.
    {
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto *s = new SlowReval();
        reval.scheduleRevalidation(s, Preview, 1);

        // Wait (bounded) until the worker is mid-prep.
        for (int i = 0; i < 2000 && !s->inPrep_.load(); ++i)
            std::this_thread::sleep_for(1ms);
        CHECK(s->inPrep_.load() && !s->prepDone_.load(),
              "a worker is in-flight (prep running) before we retire");

        reval.retireObject(s);
        CHECK(s->prepDone_.load(),
              "retireObject() blocked until the in-flight job finished");
        CHECK(s->refs_.load() == 0,
              "the drained job balanced its revalAddRef/revalRemoveRef");
        delete s;   // safe: no worker can be touching it anymore
    }

    // ---- Test 2: retireObject() DROPS queued jobs -------------------------
    // With workers paused, queue several jobs, retire, then resume: the dropped
    // jobs must never run.
    {
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto *s = new SlowReval();
        reval.pause();                              // no worker will dequeue
        reval.scheduleRevalidation(s, Preview, 1);
        reval.scheduleRevalidation(s, Preview, 1);
        reval.scheduleRevalidation(s, Preview, 1);

        reval.retireObject(s);                      // removes the queued jobs
        reval.resume();
        std::this_thread::sleep_for(80ms);          // ample time for a stray run

        CHECK(s->prepCount_.load() == 0,
              "retireObject() dropped all queued jobs (none ran after resume)");
        delete s;
    }

    // ---- Test 3: retireObject() on an object with NO jobs is a no-op ------
    {
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 2);
        auto *s = new SlowReval();
        reval.retireObject(s);                      // must return promptly
        CHECK(s->prepCount_.load() == 0, "retireObject() with no jobs is a safe no-op");
        delete s;
    }

    // ---- Test 4: shutdown() must return while the pool is PAUSED ----------
    // The reval lane is the one shutdown() used to leave standing, and the
    // worker exit test used to require every queue empty. Paused + one queued
    // job = each worker spinning between the wait predicate (true the moment
    // shutdown_ is set) and the paused `continue` below it, forever, while
    // shutdown()'s join() waits for threads that will never return. Observed
    // as a hung app in ~SProject on File -> Open.
    {
        auto *pool  = new CapturePagePool(16);
        auto *reval = new CaptureRevalidator(pool, 4);
        auto *s     = new SlowReval();

        reval->pause();                      // no worker will dequeue
        reval->scheduleRevalidation(s, Preview, 1);

        std::atomic<bool> done{false};
        std::thread t([&]() { delete reval; done.store(true); });
        // WALL CLOCK, not an iteration count: when this regresses the four
        // workers spin at 100 % CPU, a 1 ms sleep on Windows becomes ~15 ms,
        // and a 5000-iteration loop is a 78-second watchdog that CTest kills
        // first — the named failure would never be printed.
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!done.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        CHECK(done.load(),
              "shutdown() returns while the pool is paused with a queued job");
        if (!done.load()) {
            // The workers are spinning and the join will never return, so
            // there is nothing to join here either: report the named failure
            // instead of burning the whole CTest timeout on a hang.
            printf("%d test(s) failed\n", failures);
            fflush(stdout);
            std::_Exit(1);
        }
        t.join();
        CHECK(s->prepCount_.load() == 0,
              "the queued job was dropped by shutdown(), not run");
        // refs_ stays 1 on purpose: a dropped job is NOT unpinned, exactly as
        // retireObject() documents (the last unpin re-arms a deleteLater() on
        // an object that is already being destroyed).
        delete s;
        delete pool;
    }

    // ---- Test 5: after shutdown(), scheduling refuses and takes no pin -----
    {
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 2);
        auto *s = new SlowReval();

        reval.shutdown();                    // idempotent: the dtor repeats it
        reval.scheduleRevalidation(s, Preview, 1);

        CHECK(s->refs_.load() == 0,
              "scheduleRevalidation() after shutdown() takes no pin");
        CHECK(reval.jobsQueued() == 0,
              "scheduleRevalidation() after shutdown() queues nothing");
        std::this_thread::sleep_for(20ms);
        CHECK(s->prepCount_.load() == 0,
              "scheduleRevalidation() after shutdown() runs nothing");
        delete s;
    }

    // ---- Dataflow stage 3: the dependency-counting page scheduler ---------
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);
        const uint64_t CAP = twOutputPage::FRAME_CAPACITY;

        auto src = std::make_shared<GraphSource>(env);
        src->init();
        auto pass = std::make_shared<GraphPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        // S3-1: chained demand — the source's nodes freeze first (dependency
        // counters), the consumer renders from the BOUND pages; render counts
        // are exact (the bound-serve seam prevented any double render).
        auto d1 = reval.requestGraphPages(pass, 0, 2);
        d1->wait();
        CHECK(d1->done(), "graph demand completes");
        CHECK(src->renders() == 2, "source rendered exactly once per page");
        CHECK(pass->renders.load() == 2, "consumer rendered exactly once per page");
        {
            std::lock_guard<std::mutex> l(src->logM);
            bool ordered = src->renderLog.size() == 2 &&
                           src->renderLog[0] == 0 &&
                           src->renderLog[1] == (offset_t)CAP;
            CHECK(ordered, "predecessor edge forces in-position-order rendering");
        }

        // Scheduled pages land in the components' own caches: the legacy pull
        // is now a cache hit — and the content is correct.
        auto p0 = pass->freezePage(0, nullptr, 0, (length_t)CAP,
                                   env.getSRate(), nullptr);
        CHECK(p0 && p0->validAspects != 0 &&
                  pass->renders.load() == 2 && src->renders() == 2,
              "scheduled pages serve the legacy pull as cache hits");
        CHECK(p0->channelPtr(0)[100] == rampVal(100), "scheduled content is correct");

        // S3-2: overlapping re-demands — dedup + cache hits, no re-renders.
        auto d2 = reval.requestGraphPages(pass, 0, 2);
        auto d3 = reval.requestGraphPages(pass, 0, 2);
        d2->wait();
        d3->wait();
        CHECK(src->renders() == 2 && pass->renders.load() == 2,
              "re-demanded pages are cache hits (no duplicate renders)");

        // S3-3: pause() gates the scheduler; resume() completes the demand.
        // With both components staled, exactly one re-render each.
        reval.pause();
        src->bumpContentEpoch();
        pass->bumpContentEpoch();
        auto d4 = reval.requestGraphPages(pass, 0, 1);
        std::this_thread::sleep_for(50ms);
        CHECK(!d4->done(), "paused scheduler executes nothing");
        reval.resume();
        d4->wait();
        CHECK(d4->done(), "resume completes the pending demand");
        CHECK(src->renders() == 3 && pass->renders.load() == 3,
              "stale pages re-render exactly once each after the epoch bump");

        // Stage 6 — completeness metrics (assert-first retirement of the
        // legacy pull): complete plans over current deps execute with ZERO
        // misses and ZERO retries.
        auto stats = reval.graphStats();
        CHECK(stats.nodesExecuted >= 6,
              "graph stats count the executed nodes");
        CHECK(stats.missPages == 0,
              "no bound-set misses across all scheduled renders");
        CHECK(stats.nodeRetries == 0,
              "no verify-at-publish retries across all scheduled renders");
    }

    // ---- Verify-at-publish: SELF staleness (an outdated PLAN) -------------
    // A node's plan — which deps exist, and for a track mix which clip resolves
    // to which component at which position — is captured by planPage() at
    // expansion time. An edit landing between then and the node's execution
    // means the node renders the PRE-EDIT arrangement. It must not be left
    // readable as current: a page stamped with the epoch its render happened to
    // read looks fresh to every consumer, and the moved clip stays audible at
    // its old position until something unrelated invalidates it.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<GraphSource>(env);
        src->init();
        auto pass = std::make_shared<GraphPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        // Hold the SOURCE inside its render. The consumer's node is planned
        // (requestGraphPages expanded the whole DAG up front) but blocked on
        // the dependency counter, so it cannot have executed yet.
        src->gateOpen.store(false);
        auto d = reval.requestGraphPages(pass, 0, 1);
        bool entered = false;
        for (int i = 0; i < 5000 && !(entered = src->inRender.load()); ++i)
            std::this_thread::sleep_for(1ms);
        CHECK(entered, "the dep is mid-render while the consumer node waits");

        // THE EDIT: the consumer's own content changes after its plan was made.
        const uint64_t planEpoch = pass->contentEpochNow();
        pass->bumpContentEpoch();
        src->gateOpen.store(true);
        d->wait();

        auto p = pass->getPageIfExists(0);
        CHECK(p && p->validAspects != 0,
              "the outdated-plan page is still PUBLISHED (no dropout: the RT "
              "stale-page fallback serves it while the re-plan runs)");
        CHECK(p && p->contentEpoch.load() < pass->contentEpochNow(),
              "a page rendered from an outdated plan does NOT read as current");
        CHECK(pass->contentEpochNow() > planEpoch + 1,
              "publishing it re-staled the position, so the epoch-scoped "
              "readahead supersession re-demands and re-plans it");

        auto st = reval.graphStats();
        CHECK(st.selfStale == 1, "exactly one self-stale publish was recorded");
        CHECK(st.nodeRetries == 0,
              "an outdated PLAN is not retried: the same dep set would rebuild "
              "the same wrong structure");
        CHECK(src->renders() == 1,
              "and the dep was rendered exactly once (no extra work)");
    }

    // ---- Converse: no edit ⇒ published current, nothing over-invalidated --
    // Guards the other direction. Self-staleness that fired on its own bumps
    // would re-stale every page it published, and the readahead would re-demand
    // them forever.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<GraphSource>(env);
        src->init();
        auto pass = std::make_shared<GraphPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        const uint64_t before = pass->contentEpochNow();
        auto d = reval.requestGraphPages(pass, 0, 3);
        d->wait();

        bool allCurrent = true;
        for (int i = 0; i < 3; ++i) {
            auto p = pass->getPageIfExists((offset_t)i * twOutputPage::FRAME_CAPACITY);
            if (!p || p->validAspects == 0 ||
                p->contentEpoch.load() < pass->contentEpochNow())
                allCurrent = false;
        }
        CHECK(allCurrent, "with no edit, every published page reads as current");
        CHECK(pass->contentEpochNow() == before,
              "no edit ⇒ the scheduler bumped nothing (no over-invalidation)");

        auto st = reval.graphStats();
        CHECK(st.selfStale == 0, "no self-stale publishes without an edit");
        CHECK(st.nodeRetries == 0 && st.missPages == 0,
              "and no retries or bound-set misses");
        CHECK(src->renders() == 3 && pass->renders.load() == 3,
              "each page rendered exactly once");
    }

    // ---- QBX-418: an edit DURING the retry's dep fetch must not publish ----
    // the pre-edit page as current.
    //
    // Verify-at-publish retries a node whose dep went stale ONCE, with deps it
    // re-fetches through the legacy pull. That fetch renders the upstream graph
    // as it stands WHILE it runs; an edit landing in the middle of it leaves
    // the fetched page holding PRE-edit content, and the edit's root walk bumps
    // the consumer too. The retry used to re-observe the consumer's epoch AFTER
    // the fetch, so the observation already contained the edit's bump, the
    // self-staleness test compared equal, and the page built from the pre-edit
    // input was published reading as CURRENT -- the shape of
    // qxa.rec_union_cycle_inside's silent master page 65536 (CI run
    // 48300472972). The rule this asserts: whatever the retry publishes, a page
    // that reads current carries the post-edit content.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<LevelSource>(env);
        src->init();
        auto pass = std::make_shared<GraphPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        // Hold the source's FIRST render (its own node), and make the dep
        // stale under it: the consumer's node will see a stale dep and retry.
        src->allowedUpTo.store(0);
        auto d = reval.requestGraphPages(pass, 0, 1);
        CHECK(waitFor([&]{ return src->rendersStarted.load() >= 1; }),
              "QBX-418: the source's node is inside its render");
        src->bumpContentEpoch();                 // edit #1: forces the retry

        // Let render 1 finish, hold render 2: that is the retry's own fetch.
        src->allowedUpTo.store(1);
        CHECK(waitFor([&]{ return src->rendersStarted.load() >= 2; }),
              "QBX-418: the consumer retried and is fetching a fresh dep");

        // EDIT #2, inside the fetch: new content, and the root walk bumps the
        // input first and the consumer after it, as SObject's walk does.
        src->level.store(0.75f);
        src->bumpContentEpoch();
        pass->bumpContentEpoch();
        src->allowedUpTo.store(1 << 30);
        CHECK(waitDemand(d), "QBX-418: the demand completes");

        std::shared_ptr<twOutputPage> p;
        for (const auto &c : pass->getPagesInRange(0, (offset_t)twOutputPage::FRAME_CAPACITY))
            if (c && c->startPosition == 0) p = c;
        const bool readsCurrent = p && p->validAspects != 0 &&
                                  p->contentEpoch.load() >= pass->contentEpochNow();
        const float got = (p && p->validFrames > 0) ? p->channelPtr(0)[0] : -1.f;
        if (readsCurrent)
            printf("     page 0 reads CURRENT with level %.2f (post-edit is 0.75)\n", got);
        CHECK(!readsCurrent || got == 0.75f,
              "QBX-418: a page the retry built from a PRE-edit fetch does not "
              "read as current");
        CHECK(!readsCurrent,
              "QBX-418: ...it reads STALE, so the next demand re-plans it");

        auto st = reval.graphStats();
        CHECK(st.nodeRetries == 1, "QBX-418: exactly one retry ran");
        // Two self-stale publishes: the SOURCE's own node (edit #1 landed in
        // its render) and the consumer's retry (edit #2 landed in its fetch).
        // On the pre-fix order the second is missing: 1.
        CHECK(st.selfStale == 2,
              "QBX-418: and the retry was caught by the self-staleness test");

        // ...and the consumer's next read is the post-edit content.
        auto again = pass->requestPage(0, nullptr, 0,
                                       (length_t)twOutputPage::FRAME_CAPACITY,
                                       env.getSRate(), nullptr);
        CHECK(again && again->validFrames > 0 && again->channelPtr(0)[0] == 0.75f,
              "QBX-418: the re-render reads the edited source");
    }

    // ---- QBX-418 converse: a retry with NO edit during the fetch publishes
    // current. The reorder must not make every retrying node self-stale (that
    // is the livelock the re-observation exists to prevent).
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<LevelSource>(env);
        src->init();
        auto pass = std::make_shared<GraphPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        src->allowedUpTo.store(0);
        auto d = reval.requestGraphPages(pass, 0, 1);
        CHECK(waitFor([&]{ return src->rendersStarted.load() >= 1; }),
              "QBX-418 converse: the source's node is inside its render");
        src->level.store(0.5f);
        src->bumpContentEpoch();                 // the only edit
        src->allowedUpTo.store(1 << 30);
        CHECK(waitDemand(d), "QBX-418 converse: the demand completes");

        std::shared_ptr<twOutputPage> p;
        for (const auto &c : pass->getPagesInRange(0, (offset_t)twOutputPage::FRAME_CAPACITY))
            if (c && c->startPosition == 0) p = c;
        CHECK(p && p->validAspects != 0 &&
                  p->contentEpoch.load() >= pass->contentEpochNow() &&
                  p->validFrames > 0 && p->channelPtr(0)[0] == 0.5f,
              "QBX-418 converse: the retried page is current and holds the "
              "edited content");
        auto st = reval.graphStats();
        // One self-stale publish, the SOURCE's own (the edit landed in its
        // render); the consumer's retry must add none.
        CHECK(st.nodeRetries == 1 && st.selfStale == 1,
              "QBX-418 converse: one retry, and the retry is not self-stale");
    }

    // ---- Proposal 21 L0 / design §5: retireComponentNodes() ---------------
    //
    // The live lane takes a track's processors out of the frozen graph, so the
    // nodes already planned for those components must stop — without pause(),
    // which would drain import-time analysis and stop the graph everywhere.

    // R-1: QUEUED nodes are dropped and NEVER execute; their demands complete
    // as "not produced"; a re-demand plans fresh.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<CountingSource>(env);
        src->init();

        reval.pause();                       // nothing will be dequeued
        auto d = reval.requestGraphPages(src, 0, 3);
        const int plansAfterDemand = src->plans.load();
        CHECK(plansAfterDemand == 3, "three pages planned");

        reval.retireComponentNodes({ (const twComponent *) src.get() });
        reval.resume();

        CHECK(waitDemand(d), "the demand completes after its nodes were retired");
        CHECK(d->notProduced() == 3,
              "all three root pages completed as NOT PRODUCED (the consumer's "
              "miss signal), rather than waiting for a page nobody will make");
        std::this_thread::sleep_for(60ms);   // ample time for a stray execution
        CHECK(src->renders() == 0,
              "no node of the retired component ever executed");

        // A later demand re-PLANS: the dedup entries went with the nodes.
        auto d2 = reval.requestGraphPages(src, 0, 3);
        CHECK(waitDemand(d2), "the re-demand completes");
        CHECK(src->plans.load() == plansAfterDemand + 3,
              "a demand after retirement plans FRESH (dedup entries removed)");
        CHECK(d2->notProduced() == 0 && src->renders() == 3,
              "and it really renders this time");
    }

    // R-2: a RUNNING node is WAITED FOR — the call does not return while a
    // worker is still inside the component.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<GraphSource>(env);
        src->init();
        src->gateOpen.store(false);          // hold the render open

        auto d = reval.requestGraphPages(src, 0, 1);
        for (int i = 0; i < 5000 && !src->inRender.load(); ++i)
            std::this_thread::sleep_for(1ms);
        CHECK(src->inRender.load(), "a worker is inside the component's render");

        std::thread opener([&src] {
            std::this_thread::sleep_for(120ms);
            src->gateOpen.store(true);
        });
        const auto t0 = std::chrono::steady_clock::now();
        reval.retireComponentNodes({ (const twComponent *) src.get() });
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - t0).count();
        opener.join();

        CHECK(elapsed >= 100,
              "retireComponentNodes() blocked until the running node finished");
        CHECK(!src->inRender.load() && src->renders() == 1,
              "the running node completed rather than being abandoned");
        CHECK(waitDemand(d) && d->notProduced() == 0,
              "its demand completed WITH a page (it had already been produced)");
    }

    // R-3: other components are untouched — same revalidator, same instant.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto victim = std::make_shared<CountingSource>(env);
        victim->init();
        auto bystander = std::make_shared<CountingSource>(env);
        bystander->init();

        reval.pause();
        auto dv = reval.requestGraphPages(victim, 0, 3);
        auto db = reval.requestGraphPages(bystander, 0, 3);

        reval.retireComponentNodes({ (const twComponent *) victim.get() });
        reval.resume();

        CHECK(waitDemand(dv) && waitDemand(db), "both demands complete");
        CHECK(db->notProduced() == 0 && bystander->renders() == 3,
              "the OTHER component's nodes ran normally and produced every page");
        CHECK(dv->notProduced() == 3 && victim->renders() == 0,
              "while the retired component produced nothing");
        CHECK(bystander->plans.load() == 3,
              "and the bystander was not re-planned");
    }

    // R-4: a consumer whose input was retired sees a MISS, not a wait. The
    // dependent node loses the edge, becomes runnable, and renders with that
    // input unbound (design §5: "in-flight dependents of old plans see a miss").
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<GraphSource>(env);
        src->init();
        auto pass = std::make_shared<GraphPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        reval.pause();
        auto d = reval.requestGraphPages(pass, 0, 2);
        reval.retireComponentNodes({ (const twComponent *) src.get() });
        reval.resume();

        CHECK(waitDemand(d), "the consumer's demand still completes");
        CHECK(d->notProduced() == 0,
              "the consumer's OWN pages were produced (only its input was retired)");
        CHECK(pass->renders.load() == 2,
              "the dependent ran (once per page) rather than waiting on a node "
              "that will never come");
        // And it saw the retirement AS A MISS: its plan wanted the retired
        // component's page, the bound set did not have it, which is exactly the
        // signal verify-at-publish counts. A miss is NOT retried (schedule
        // CONTRACT inv. 7, fix/stateful-insert-retry): the retry re-binds the
        // same deps, so it could not bind the retired one either, and before
        // that change it re-requested the RETIRED component from a worker.
        // Content stays correct through the legacy fallback inside the render.
        CHECK(reval.graphStats().missPages > 0,
              "the retired input shows up as a bound-set MISS, not as a wait");
        CHECK(reval.graphStats().nodeRetries == 0,
              "and a miss alone costs no retry");
        // QBX-451: "covered for content" means the legacy fallback RENDERS the
        // retired input, on a worker, after the retirement returned. So the
        // retirement protects a component only from consumers whose edge is
        // already cut: the live arm wires its exclusion BEFORE the drain
        // (shell inv. 104), or a released consumer pulls the chain the arm is
        // about to own. Pinned here so a reader of R-5's "nothing executes
        // after the call" does not take it for more than it says.
        CHECK(src->renders() == 2,
              "the released dependent's legacy pull rendered the RETIRED input "
              "(once per page): retirement does not cut a consumer's edge");
    }

    // R-5: 100 randomized interleavings. The retirement lands at an arbitrary
    // point in the run — before the first dequeue, mid-render, after some pages
    // are done — and the invariant is the same every time: nothing of that
    // component executes after the call returns, and the demand completes.
    {
        int badExec = 0, badDone = 0, badCount = 0;
        unsigned seed = 12345u;
        for (int iter = 0; iter < 100; ++iter) {
            tw303aEnvironment env;
            CapturePagePool pool(16);
            CaptureRevalidator reval(&pool, (iter % 4) + 1);

            auto src = std::make_shared<GraphSource>(env);
            src->init();

            auto d = reval.requestGraphPages(src, 0, 4);

            // xorshift: deterministic across runs, arbitrary against the
            // scheduler. 0..3 ms covers "before anything ran" through "most of
            // it ran" for a 4-page demand of this stub.
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            const int delayUs = (int)(seed % 3000);
            std::this_thread::sleep_for(std::chrono::microseconds(delayUs));

            reval.retireComponentNodes({ (const twComponent *) src.get() });
            const int atReturn = src->renders();

            if (!waitDemand(d)) ++badDone;
            std::this_thread::sleep_for(20ms);
            if (src->renders() != atReturn) ++badExec;
            // Every root page is accounted for exactly once, either way.
            if (d->notProduced() < 0 || d->notProduced() > 4) ++badCount;
        }
        CHECK(badExec == 0,
              "100 randomized interleavings: no node executed after the call returned");
        CHECK(badDone == 0,
              "100 randomized interleavings: every demand completed (no hang)");
        CHECK(badCount == 0,
              "100 randomized interleavings: the not-produced count stays in range");
    }

    // ---- QBX-336: a demand asked "still wanted?" under the expansion lock --
    //
    // The readahead copies its root once per pass, and a pass that copied the
    // rewire before a Closure flip must not plan it after SLiveMonitor retired
    // the master lane's nodes. requestGraphPages(..., stillWanted) asks under
    // the lock retireComponentNodes() also takes, so a retirement is either
    // wholly before the question or wholly after the planning.
    {
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);

        auto src = std::make_shared<CountingSource>(env);
        src->init();
        auto other = std::make_shared<CountingSource>(env);
        other->init();

        // S-1: refused - nothing planned, nothing rendered, done at once.
        auto d = reval.requestGraphPages(src, 0, 3, 9, [] { return false; });
        CHECK(d->done() && d->superseded(),
              "a demand whose stillWanted() answers false comes back done and superseded");
        std::this_thread::sleep_for(60ms);
        CHECK(src->plans.load() == 0 && src->renders() == 0,
              "a superseded demand plans and renders nothing");

        // S-2: wanted - an ordinary demand.
        auto d2 = reval.requestGraphPages(src, 0, 2, 9, [] { return true; });
        CHECK(waitDemand(d2) && !d2->superseded() && d2->notProduced() == 0 &&
              src->renders() == 2,
              "a demand whose stillWanted() answers true is planned and produced");

        // S-3: THE QUESTION IS ASKED UNDER THE EXPANSION LOCK. A retirement
        // started while stillWanted() runs cannot complete until the demand
        // has finished planning; asked before the lock, it would.
        std::atomic<bool> retireReturned{false};
        bool retiredDuringQuestion = true;
        std::thread retirer;
        auto d3 = reval.requestGraphPages(other, 0, 1, 9, [&] {
            retirer = std::thread([&] {
                reval.retireComponentNodes({ (const twComponent *) src.get() });
                retireReturned.store(true);
            });
            std::this_thread::sleep_for(150ms);
            retiredDuringQuestion = retireReturned.load();
            return true;
        });
        // Joinable only if the question was asked at all; a build that never
        // asks it fails S-1 above and must not abort here.
        const bool asked = retirer.joinable();
        if (asked) retirer.join();
        CHECK(asked, "stillWanted() is asked");
        CHECK(!retiredDuringQuestion,
              "retireComponentNodes() cannot run while stillWanted() is being asked");
        CHECK(retireReturned.load(), "and it does run once the demand is planned");
        CHECK(waitDemand(d3) && !d3->superseded(), "the wanted demand completes");
    }

    // ---- Test 11: a prep RETRY is silent; a STUCK object reports once -----
    //
    // QBX-259. revalPrepPreview() returning false is the designed retry, and
    // logging it at ERROR made the ordinary first-touch transient look like a
    // failure while the case that IS a defect -- a preview source that never
    // materializes, i.e. a clip permanently drawn as a grey box -- produced
    // the identical line. The policy that tells them apart is asserted HERE
    // rather than by scraping the log, because the log line is the symptom and
    // the counter is the rule: a test over the text would pass on a build that
    // counted wrongly and happened to print once anyway.
    //
    // SlowReval::revalPrepPreview() always returns false, so it IS the stuck
    // object, which is why this stub needs no new variant.
    {
        SlowReval stuck;
        int reports = 0;
        for (int i = 1; i < IRevalidatable::kMaxPrepAttempts; ++i)
            if (stuck.notePrepRetry()) ++reports;
        CHECK(reports == 0,
              "a prep retry below the bound says nothing at all");
        CHECK(stuck.prepAttempts() == IRevalidatable::kMaxPrepAttempts - 1,
              "the streak counts every attempt below the bound");

        CHECK(stuck.notePrepRetry(),
              "the attempt that REACHES the bound reports");
        for (int i = 0; i < 50; ++i)
            if (stuck.notePrepRetry()) ++reports;
        CHECK(reports == 0,
              "and it reports exactly ONCE, not once per attempt thereafter");

        // Converging forgets the streak, which is what keeps this a streak
        // rather than a lifetime total: an object that blips once per project
        // load must never accumulate its way to the stuck report.
        stuck.notePrepConverged();
        CHECK(stuck.prepAttempts() == 0,
              "converging resets the streak");
        int second = 0;
        for (int i = 1; i < IRevalidatable::kMaxPrepAttempts; ++i)
            if (stuck.notePrepRetry()) ++second;
        CHECK(second == 0,
              "after a convergence the next retries are silent again");
        CHECK(stuck.notePrepRetry(),
              "a SECOND stuck streak reports again (the flag was reset too)");
    }


    // ---- QBX-470: a second job for a CLAIMED object does not compute ------
    // Two jobs, two aspects, one object, four workers. Before QBX-470 the
    // second worker passed revalNeeded, took the SAME parked nextPage and
    // wrote it while the first was still writing it (and after the first had
    // published it as currentPage). Now it defers its aspect to the claim
    // holder and unpins, and the holder runs it after its own. Schedule
    // CONTRACT invariant 14. Deterministic: the first recompute is HELD on a
    // gate until the second job has visibly gone one way or the other.
    {
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);
        ClaimReval o;

        reval.scheduleRevalidation(&o, Metadata, 5);
        const auto t0 = std::chrono::steady_clock::now();
        while (!o.metaEntered_.load() && std::chrono::steady_clock::now() - t0 < 5s)
            std::this_thread::sleep_for(1ms);
        CHECK(o.metaEntered_.load(), "QBX-470: the first job is mid-recompute (held)");

        reval.scheduleRevalidation(&o, Export, 2);
        // Either the second job unpins without computing (fixed: refs back to
        // the first job's one) or it starts its own recompute (broken).
        const auto t1 = std::chrono::steady_clock::now();
        while (o.refs_.load() != 1 && !o.exportEntered_.load() &&
               std::chrono::steady_clock::now() - t1 < 5s)
            std::this_thread::sleep_for(1ms);
        CHECK(!o.exportEntered_.load() && o.refs_.load() == 1,
              "QBX-470: the second job for a claimed object deferred and unpinned "
              "instead of recomputing beside the first");

        o.gateOpen_.store(true);
        const auto t2 = std::chrono::steady_clock::now();
        while ((o.refs_.load() != 0 || o.exportRuns_.load() == 0) &&
               std::chrono::steady_clock::now() - t2 < 5s)
            std::this_thread::sleep_for(1ms);
        CHECK(o.metaRuns_.load() == 1 && o.exportRuns_.load() == 1,
              "QBX-470: the claim holder ran the deferred aspect after its own, "
              "each exactly once");
        CHECK(o.maxRunning_.load() == 1,
              "QBX-470: never two recomputes on one object at once");
        CHECK(o.metaPage_.load() != nullptr && o.exportPage_.load() != nullptr &&
              o.metaPage_.load() != o.exportPage_.load(),
              "QBX-470: the deferred round built a fresh nextPage (the first was "
              "published), never the published page");
        {
            std::lock_guard<std::mutex> l(o.m_);
            CHECK(!o.revalInFlight_nolock() && o.current_ &&
                  (o.current_->validAspects & Export) == Export,
                  "QBX-470: the claim is released and the last round is published");
        }
        CHECK(o.refs_.load() == 0, "QBX-470: every pin was balanced");
    }

    // ---- QBX-477 (inv. 17): a retry never re-renders a dep retired since ----
    // A node past its first render finds a dep stale at verify-at-publish and
    // its one retry re-rendered EVERY dep through the legacy pull, on the
    // worker - outside any node of the dep's component, so a retirement of
    // that component neither dropped it nor waited for it. The live arm's own
    // exclusion is what stales the member, so the retry reached the slot the
    // arm had just taken (live_flip_staying_latent under load: Stay's
    // instrument at 131072, `liveOwnedRefusals 1`).
    {
        // (a) the retry STARTS after the retirement: it must keep the page.
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);
        auto src = std::make_shared<GraphSource>(env);
        src->init();
        auto pass = std::make_shared<HeldPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        auto d = reval.requestGraphPages(pass, 0, 1);
        CHECK(waitFor([&]() { return pass->firstHeld.load(); }, 5000),
              "QBX-477/a: the consumer is held in its first render");
        CHECK(src->renders() == 1, "QBX-477/a: its dep rendered once, as a node");
        src->bumpContentEpoch();            // the exclusion's stale
        pass->setInput(0, nullptr);         // the exclusion's cut
        reval.retireComponentNodes({ (const twComponent *) src.get() });
        const int ownedAt = src->renders(); // the arm owns it from here
        pass->gateOpen.store(true);
        CHECK(waitDemand(d) && d->notProduced() == 0,
              "QBX-477/a: the consumer's page is produced");
        CHECK(reval.graphStats().nodeRetries == 1,
              "QBX-477/a: the stale dep made the consumer retry");
        CHECK(src->renders() == ownedAt,
              "QBX-477/a: the retry did NOT re-render the retired dep");
        CHECK(reval.graphStats().retiredRefetchSkips == 1,
              "QBX-477/a: ...it kept the page the dep had produced (counted)");
    }
    {
        // (b) the retry is ALREADY re-rendering the dep: the retirement waits.
        tw303aEnvironment env;
        CapturePagePool pool(16);
        CaptureRevalidator reval(&pool, 4);
        auto src = std::make_shared<GraphSource>(env);
        src->init();
        auto pass = std::make_shared<HeldPass>(env);
        pass->init();
        pass->setInput(0, src->linkOutput(0));

        auto d = reval.requestGraphPages(pass, 0, 1);
        CHECK(waitFor([&]() { return pass->firstHeld.load(); }, 5000),
              "QBX-477/b: the consumer is held in its first render");
        src->bumpContentEpoch();
        src->gateOpen.store(false);         // hold the retry's re-render
        pass->gateOpen.store(true);
        CHECK(waitFor([&]() { return src->inRender.load(); }, 5000),
              "QBX-477/b: the retry is re-rendering the dep (held)");
        std::atomic<bool> retired{false};
        std::thread t([&]() {
            reval.retireComponentNodes({ (const twComponent *) src.get() });
            retired.store(true);
        });
        std::this_thread::sleep_for(100ms);
        CHECK(!retired.load(),
              "QBX-477/b: the retirement waits for the retry's re-render of it");
        src->gateOpen.store(true);
        t.join();
        CHECK(!src->inRender.load() && src->renders() == 2,
              "QBX-477/b: ...and returns once that render is done");
        CHECK(waitDemand(d) && d->notProduced() == 0,
              "QBX-477/b: the consumer's page is produced");
    }

    // ---- QBX-474: a re-queue on pool exhaustion never outlives a retirement --
    // retireObject() drops the object's queue ONCE and then waits for its
    // in-flight job. That job, finding the page pool exhausted, re-queues the
    // object (inv. 2) -- after the drop. Before QBX-474 the re-queued job
    // stayed queued past the retirement: a borrowed pointer to a destroyed
    // object, dequeued later (a use-after-free; here, with the pool still
    // exhausted, a job spinning dequeue -> re-queue on the retired object).
    // Schedule CONTRACT invariant 16. Both re-queue sites, each held on a gate
    // until the retirement is visibly waiting for it. The object outlives the
    // revalidator here (declared first), so the broken case stays observable
    // instead of crashing.
    //
    // Site 1: CRITICAL SECTION 1 (the job's own first allocation).
    {
        RequeueReval o;
        CapturePagePool pool(1);
        CaptureRevalidator reval(&pool, 4);
        auto hold = pool.allocatePage();          // the pool is now exhausted
        CHECK(hold && !pool.allocatePage(), "QBX-474/CS1: the page pool is exhausted");

        o.holdNeed_.store(true);
        reval.scheduleRevalidation(&o, Metadata, 5);
        CHECK(waitFor([&] { return o.needEntered_.load(); }),
              "QBX-474/CS1: the job is in flight (held before it allocates)");

        std::atomic<bool> retired{false};
        std::thread t([&] { reval.retireObject(&o); retired.store(true); });
        CHECK(waitFor([&] { return reval.retirementsInProgress() == 1; }),
              "QBX-474/CS1: the retirement dropped the queue and waits for the job");
        CHECK(!retired.load(), "QBX-474/CS1: ...and has not returned");

        o.needGate_.store(true);                  // the job allocates, fails, re-queues
        t.join();
        const int calls = o.needCalls_.load();
        std::this_thread::sleep_for(50ms);        // a queued job would run in here
        CHECK(o.needCalls_.load() == calls && reval.jobsQueued() == 0,
              "QBX-474/CS1: no job for the object is queued or run after "
              "retireObject() returned");
        CHECK(o.refs_.load() == 0,
              "QBX-474/CS1: the refused re-queue took no pin (every pin balanced)");
        CHECK(reval.retirementsInProgress() == 0,
              "QBX-474/CS1: the retiring mark does not outlive the call");
        o.computed_.fetch_or(Metadata);           // stop a broken build's spinner
    }

    // Site 2: CRITICAL SECTION 3 (a claim holder's deferred round, QBX-470).
    {
        RequeueReval o;
        CapturePagePool pool(1);                  // the first round takes the only page
        CaptureRevalidator reval(&pool, 4);

        reval.scheduleRevalidation(&o, Metadata, 5);
        CHECK(waitFor([&] { return o.metaEntered_.load(); }),
              "QBX-474/CS3: the claim holder is mid-recompute (held)");
        reval.scheduleRevalidation(&o, Export, 2);  // defers to the holder
        CHECK(waitFor([&] { return o.refs_.load() == 1; }),
              "QBX-474/CS3: the second job deferred its aspect and unpinned");

        std::atomic<bool> retired{false};
        std::thread t([&] { reval.retireObject(&o); retired.store(true); });
        CHECK(waitFor([&] { return reval.retirementsInProgress() == 1; }),
              "QBX-474/CS3: the retirement dropped the queue and waits for the holder");
        CHECK(!retired.load(), "QBX-474/CS3: ...and has not returned");

        // The holder publishes Metadata (its page becomes current_, so the pool
        // stays exhausted), takes the deferred Export, fails to allocate and
        // re-queues it.
        o.metaGate_.store(true);
        t.join();
        const int calls = o.needCalls_.load();
        std::this_thread::sleep_for(50ms);
        CHECK(o.needCalls_.load() == calls && reval.jobsQueued() == 0,
              "QBX-474/CS3: no job for the object is queued or run after "
              "retireObject() returned");
        CHECK(o.refs_.load() == 0 && o.exportRuns_.load() == 0,
              "QBX-474/CS3: the deferred aspect was refused, not run, and took no pin");
        {
            std::lock_guard<std::mutex> l(o.m_);
            CHECK(!o.revalInFlight_nolock(), "QBX-474/CS3: the claim was released");
        }
        o.computed_.fetch_or(Export);             // stop a broken build's spinner
    }

    // A retirement ends: the same address schedules normally again (a new
    // object may reuse it), so the mark is per call, not a tombstone.
    {
        RequeueReval o;
        CapturePagePool pool(4);
        CaptureRevalidator reval(&pool, 2);
        reval.retireObject(&o);
        reval.scheduleRevalidation(&o, Export, 2);
        CHECK(waitFor([&] { return o.exportRuns_.load() == 1 && o.refs_.load() == 0; }),
              "QBX-474: an address whose retirement has returned schedules normally");
    }

    if (failures == 0) { printf("all schedule tests passed\n"); return 0; }
    printf("%d schedule test(s) FAILED\n", failures);
    return 1;
}
