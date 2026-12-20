// tw/graph module test.
//
// Two things, neither of which had a gate before:
//
//   1. releaseOldPages()'s RETENTION BOUNDARY. It compared
//      `it->first + twOutputPage::PAGE_SIZE < keepAfterPos` — PAGE_SIZE is the
//      page's size in BYTES (262144) while keepAfterPos and it->first are FRAME
//      positions, so the window was 4x too generous (262144 frames instead of
//      65536). The boundary is now pinned frame-exactly from both sides, so a
//      future edit that re-introduces a unit confusion fails here rather than
//      turning up as a memory figure nobody can explain.
//
//   2. PAGE-MEMORY ACCOUNTING. Resident pages and bytes, globally
//      (tw::pages::PageAccounting, which rides the page's own lifetime) and per
//      component (twComponent::pageStats / componentPageStats). It is the
//      instrument any future memory claim about this engine has to rest on, so
//      its own arithmetic is checked here against pages whose count the test
//      controls exactly.
#include "tw/graph/tw_freeze_context.h"
#include "tw/graph/twcomponent.h"
#include "tw/graph/twlatch.h"
#include "tw/graph/tw303aenv.h"
#include "tw/pages/tw_output_page.h"
#include "tw/pages/tw_page_accounting.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { printf("ok   %s\n", msg); }                             \
        else      { printf("FAIL %s\n", msg); ++failures; }                 \
    } while (0)

// The smallest thing that is a twComponent: it never renders, because nothing
// here is about rendering. getOrAllocatePage() is the page cache's own door and
// is all these tests need.
class BareComponent : public twComponent {
public:
    explicit BareComponent(tw303aEnvironment &e) : twComponent(e) {}
    void reset() override {}
    void createOutputLatches() override {
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 0);
    }
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "out"; }

    // mutex() is protected on twComponent; the contention check below needs
    // to hold it from outside, which only a derived class can grant.
    std::mutex &testMutex() { return mutex(); }
};

// A component that actually renders, so "the guard returned silence" can be
// told apart from "the component had nothing to say".
class TonyComponent : public twComponent {
public:
    explicit TonyComponent(tw303aEnvironment &e) : twComponent(e) {}
    std::atomic<int> renders{0};
    void reset() override {}
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        ++renders;
        for (length_t i = 0; i < n; ++i) out[i] = 1.0f;
        return n;
    }
    void createOutputLatches() override {
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 0);
    }
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "out"; }
};

// A one-input consumer, for the slot-publication gate (QBX-470). It never
// renders; it only exposes what a worker does with its input slot: lock
// mutex(), copy the plug, unlock.
class SinkComponent : public twComponent {
public:
    explicit SinkComponent(tw303aEnvironment &e) : twComponent(e) {}
    void reset() override {}
    void createOutputLatches() override {
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 0);
    }
    idx_t getNInputs() const override { return 1; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return "in"; }
    const char *getOutputName(idx_t) const override { return "out"; }

    std::mutex &testMutex() { return mutex(); }
    std::shared_ptr<twLatchOutput> snapshotPlug() {
        std::lock_guard<std::mutex> l(mutex());
        return pInputPlugs_.empty() ? nullptr : pInputPlugs_[0];
    }
};

int main()
{
    const offset_t CAP = (offset_t) twOutputPage::FRAME_CAPACITY;   // 65536

    // --- 1. The retention boundary, frame-exactly -----------------------
    //
    // A page at startPos covers [startPos, startPos + CAP). It is released
    // exactly when that half-open range ENDS BEFORE keepAfterPos, i.e. when
    //     startPos + CAP < keepAfterPos.
    // Both sides of that `<` are checked, one frame apart, on real pages.
    {
        tw303aEnvironment env;
        auto c = std::make_shared<BareComponent>(env);
        c->init();

        for (int i = 0; i < 4; ++i) {
            c->getOrAllocatePage((offset_t) i * CAP);
        }
        CHECK(c->pageStats().pages == 4, "four pages allocated");

        // keepAfterPos exactly at page 0's end: page 0 is NOT yet strictly
        // before it, so nothing goes. This is the frame the old byte-based
        // expression could never have discriminated.
        c->releaseOldPages(CAP);
        CHECK(c->pageStats().pages == 4,
              "keepAfterPos == page 0 end: page 0 is retained (boundary, closed side)");

        // One frame past it: page 0 goes and only page 0.
        c->releaseOldPages(CAP + 1);
        CHECK(c->pageStats().pages == 3,
              "keepAfterPos == page 0 end + 1: page 0 is released (boundary, open side)");
        CHECK(c->getPageIfExists(0) == nullptr, "…and it is page 0 that went");
        CHECK(c->getPageIfExists(CAP) != nullptr, "…while page 1 stayed");

        // The old, byte-based expression kept a page until keepAfterPos passed
        // startPos + 262144, i.e. four pages' worth. At this position pages 0
        // AND 1 must both be gone; under the bug page 1 (and 0) would survive.
        c->releaseOldPages(3 * CAP);
        CHECK(c->pageStats().pages == 2,
              "retention window is one page wide, not four (the frames-vs-bytes bug)");
        CHECK(c->getPageIfExists(CAP) == nullptr, "page 1 released at 3*CAP");
        CHECK(c->getPageIfExists(2 * CAP) != nullptr, "page 2 retained at 3*CAP");

        // Everything before the very end goes; the last page never does.
        c->releaseOldPages(100 * CAP);
        CHECK(c->pageStats().pages == 0, "a far-future keepAfterPos empties the cache");
    }

    // --- 2. Global accounting rides the page's own lifetime -------------
    {
        const uint64_t basePages = tw::pages::PageAccounting::global().pages;
        const uint64_t baseBytes = tw::pages::PageAccounting::global().bytes;
        const size_t   PAGE_BYTES = twOutputPage::FRAME_CAPACITY * sizeof(float);

        {
            auto p = std::make_shared<twOutputPage>();
            CHECK(tw::pages::PageAccounting::global().pages == basePages + 1,
                  "a page constructed anywhere is counted");
            CHECK(tw::pages::PageAccounting::global().bytes == baseBytes + PAGE_BYTES,
                  "…for its sample bytes (65536 frames x 4 = 262144)");
            CHECK(p->accountedBytes() == PAGE_BYTES,
                  "the page reports the byte count it registered");
        }
        CHECK(tw::pages::PageAccounting::global().pages == basePages,
              "and uncounted when the last reference goes");
        CHECK(tw::pages::PageAccounting::global().bytes == baseBytes,
              "…bytes too, exactly");

        // The counter does NOT depend on a component owning the page: a page
        // bound into a scheduler node or held by an audio callback is resident
        // memory, and a pool-side counter would have missed exactly those.
        const uint64_t everBefore = tw::pages::PageAccounting::everAllocated();
        { auto a = std::make_shared<twOutputPage>();
          auto b = std::make_shared<twOutputPage>(); }
        CHECK(tw::pages::PageAccounting::everAllocated() == everBefore + 2,
              "the cumulative counter counts every page ever built");
        CHECK(tw::pages::PageAccounting::peakBytes() >= baseBytes + 2 * PAGE_BYTES,
              "the high-water mark saw both of them at once");
    }

    // --- 3. Per-component accounting ------------------------------------
    {
        tw303aEnvironment env;
        const size_t PAGE_BYTES = twOutputPage::FRAME_CAPACITY * sizeof(float);

        const size_t beforePages = twComponent::componentPageStats().pages;

        auto a = std::make_shared<BareComponent>(env);
        a->init();
        auto b = std::make_shared<BareComponent>(env);
        b->init();

        for (int i = 0; i < 3; ++i) a->getOrAllocatePage((offset_t) i * CAP);
        for (int i = 0; i < 5; ++i) b->getOrAllocatePage((offset_t) i * CAP);

        CHECK(a->pageStats().pages == 3 && b->pageStats().pages == 5,
              "each component reports its own resident pages");
        CHECK(a->pageStats().bytes == 3 * PAGE_BYTES,
              "…and their bytes");
        CHECK(a->pageStats().frozen == 0,
              "a merely allocated page is resident but not frozen");

        CHECK(twComponent::componentPageStats().pages == beforePages + 8,
              "the per-component total sums over the live registry");

        // The description is what a test hook prints; it must at least name the
        // component type and carry both totals, or it is not a diagnosis.
        const std::string text = twComponent::describePageMemory("graph_test");
        CHECK(text.find("inComponents=") != std::string::npos,
              "describePageMemory reports the in-component total");
        CHECK(text.find("global=") != std::string::npos,
              "…and the global total beside it");
        CHECK(text.find("BareComponent") != std::string::npos,
              "…and names the component type holding the pages");

        // The try-lock variant ADDS into its argument and reports whether it got
        // the lock. Both halves matter: the registry walk relies on the return
        // value to count what it skipped, and on the accumulation to sum without
        // a temporary per component.
        {
            twComponent::PageStats acc;
            const bool gotA = a->pageStatsTry(acc);
            const bool gotB = b->pageStatsTry(acc);
            CHECK(gotA && gotB, "pageStatsTry acquires an uncontended component mutex");
            CHECK(acc.pages == 8, "…and ACCUMULATES rather than overwriting");

            std::unique_lock<std::mutex> held(a->testMutex());
            twComponent::PageStats busy;
            CHECK(!a->pageStatsTry(busy),
                  "…and refuses a held mutex instead of waiting for it "
                  "(the walk holds the registry lock; waiting here would invert)");
            CHECK(busy.pages == 0, "…leaving the accumulator untouched when it refuses");
        }

        // A destroyed component leaves the registry, and its pages leave the
        // global counter with it. This is the check that a leaked registry entry
        // would fail — and a leak there is a dangling pointer, not a statistic.
        const uint64_t globalWithB = tw::pages::PageAccounting::global().pages;
        b.reset();
        CHECK(twComponent::componentPageStats().pages == beforePages + 3,
              "a destroyed component is out of the per-component total");
        CHECK(tw::pages::PageAccounting::global().pages == globalWithB - 5,
              "…and its pages are out of the global one");
    }

    // --- The per-thread RENDER POLICY (proposal 21 L0, AC3) -------------
    //
    // markLiveThread(): silence, counted, logged ONCE. Not an assert — the
    // live pump's arrival here is recoverable by design, unlike the RT
    // callback's, whose assert path is deliberately unchanged (and is not
    // exercised here: it would abort a debug build, which is the point of it).
    {
        tw303aEnvironment env;
        auto c = std::make_shared<TonyComponent>(env);
        c->init();

        twRtThreadGuard::resetLiveCounters();

        CHECK(twRtThreadGuard::mayRender() && !twRtThreadGuard::onRtThread() &&
                  !twRtThreadGuard::onLiveThread(),
              "an ordinary thread may render (the default policy is Any)");

        // The control: an unmarked thread renders normally.
        auto ok = c->freezePage(0, nullptr, 0, (length_t) CAP,
                                env.getSRate(), nullptr);
        CHECK(ok && ok->validFrames > 0 && c->renders.load() == 1,
              "an unmarked thread renders as before");

        std::atomic<int> silent{0};
        std::thread live([&] {
            twRtThreadGuard::markLiveThread();
            if (!twRtThreadGuard::mayRender() && twRtThreadGuard::onLiveThread() &&
                !twRtThreadGuard::onRtThread())
                ++silent;
            for (int i = 0; i < 3; ++i) {
                auto p = c->freezePage((offset_t)(i + 10) * CAP, nullptr, 0,
                                       (length_t) CAP, env.getSRate(), nullptr);
                if (p && p->validFrames == 0) ++silent;
            }
        });
        live.join();

        CHECK(silent.load() == 4,
              "a markLiveThread() thread is policy Never and every freezePage "
              "it attempts comes back as an empty (silent) page");
        CHECK(c->renders.load() == 1,
              "…and the component never rendered for it");
        CHECK(twRtThreadGuard::liveThreadRefusals() == 3,
              "every refusal is counted (liveThreadRefusals)");
        CHECK(twRtThreadGuard::liveThreadReports() == 1,
              "and exactly ONE log line was emitted, not one per block");

        // The marker is PER THREAD: this one is still allowed to render.
        CHECK(twRtThreadGuard::mayRender(),
              "marking another thread did not change this one's policy");
        auto still = c->freezePage(CAP, nullptr, 0, (length_t) CAP,
                                   env.getSRate(), nullptr);
        CHECK(still && still->validFrames > 0 && c->renders.load() == 2,
              "the calling thread still renders");

        // The RT marker's own semantics, without entering freezePage (that
        // path asserts on purpose): it sets policy Never and reports Rt.
        std::atomic<int> rtOk{0};
        std::thread rt([&] {
            twRtThreadGuard::markRtThread();
            if (twRtThreadGuard::onRtThread() && !twRtThreadGuard::mayRender() &&
                !twRtThreadGuard::onLiveThread())
                ++rtOk;
        });
        rt.join();
        CHECK(rtOk.load() == 1,
              "markRtThread() still means policy Never, kind Rt (the assert "
              "path is unchanged and is gated by the existing tests)");
        CHECK(twRtThreadGuard::liveThreadRefusals() == 3,
              "the RT thread does not touch the live counter");

        twRtThreadGuard::resetLiveCounters();
    }


    // --- QBX-470: setInput() PUBLISHES THE SLOT UNDER mutex() --------------
    //
    // Every worker that reads an input slot (fetchInputPage, seekInputStreams,
    // twRewire::seekTo_nolock, ...) copies the plug under mutex(). The writer
    // did not take it: STrack::wireAsReturnTrack re-pointed the return's
    // rewire on every routing pass while a capture worker read that slot, and
    // ThreadSanitizer saw a torn shared_ptr and a plug freed under its reader.
    // Graph CONTRACT invariant 14.
    //
    // Deterministic, not a stress test: another thread HOLDS the consumer's
    // mutex() (as a reader mid-snapshot would), and setInput() must not
    // complete until it lets go. The broken build completes at once.
    {
        tw303aEnvironment env;
        auto p1 = std::make_shared<BareComponent>(env);   p1->init();
        auto p2 = std::make_shared<BareComponent>(env);   p2->init();
        auto c  = std::make_shared<SinkComponent>(env);   c->init();

        c->setInput(0, p1->linkOutput(0));
        std::shared_ptr<twLatchOutput> before = c->snapshotPlug();
        CHECK(before && twProducerOf(before.get()) == p1,
              "QBX-470: the consumer is wired to p1");

        std::atomic<bool> held{false}, release{false}, done{false};
        std::thread holder([&] {
            std::lock_guard<std::mutex> l(c->testMutex());
            held.store(true);
            while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        while (!held.load()) std::this_thread::yield();

        std::thread writer([&] {
            c->setInput(0, p2->linkOutput(0));
            done.store(true);
        });
        // Generous for the broken build (which finishes in microseconds), and
        // harmless for the fixed one, which waits as long as the lock is held.
        for (int i = 0; i < 300 && !done.load(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(!done.load(),
              "QBX-470: setInput() waits for the consumer's mutex() before it "
              "writes the slot (a reader holding it is never written under)");

        release.store(true);
        holder.join();
        writer.join();
        CHECK(done.load(), "QBX-470: ...and completes once the lock is free");

        std::shared_ptr<twLatchOutput> after = c->snapshotPlug();
        CHECK(after && twProducerOf(after.get()) == p2,
              "QBX-470: the slot now names p2");
        // The snapshot a reader took before the rewire still owns its plug:
        // the old plug is detached from p1's latch but freed only when the
        // last reader lets go.
        CHECK(before.use_count() == 1 && twProducerOf(before.get()) == p1,
              "QBX-470: a reader's earlier snapshot keeps the old plug alive "
              "(sole owner now), still naming p1");
    }

    if (failures == 0) { printf("all graph tests passed\n"); return 0; }
    printf("%d graph test(s) FAILED\n", failures);
    return 1;
}
