// tw/playback module test: AudioEngine page adoption under mid-playback edits
// (proposal 16). An edit bumps the producer's content epoch; the audio thread
// must keep serving the stale-but-consistent pre-edit pages as a fallback —
// never silence — until the readahead re-freezes them, and must switch to the
// new content as soon as it lands. Also covers the component-level mechanism:
// a placeholder replacing a stale-frozen page keeps it reachable via
// stalePredecessor until the replacement is stamped frozen.
#include "tw/playback/audio_engine.h"
#include "tw/playback/twspeaker.h"   // twmonitor:: — the device rule, as a pure function
#include "tw/graph/twcomponent.h"
#include "tw/graph/tw303aenv.h"
#include "tw/pages/tw_output_page.h"
#include "tw/pages/capture_page_pool.h"
#include "tw/schedule/capture_revalidator.h"
#include "tw/core/position_code.h"
// Proposal 21 L1a: the live lane engine.
#include "tw/playback/twliveclock.h"
#include "tw/playback/twliveplan.h"
#include "tw/playback/twlivepump.h"
#include "tw/playback/twlivejoin.h"
#include "tw/playback/twlivejob.h"
#include "tw/playback/twlivering.h"
#include "tw/playback/twmetronome.h"
#include "tw/devices/capture_backend.h"
#include "tw/devices/midi_in_fanout.h"
#include "tw/devices/twliveeventsource.h"
#include "tw/devices/midi_out_scheduler.h"
#include "tw/devices/precise_waiter.h"
#include "tw/plugins/twplugin.h"
#include "tw/plugins/twpluginevents.h"
#include "tw/events/tweventsource.h"
#include "tw/mix/twmixer.h"
#include "tw/mix/twrewire.h"
#include "tw/plugins/twplugindescriptor.h"
#include "tw/plugins/twplugininsert.h"
#include "tw/plugins/twpluginslotproc.h"
#include "tw/graph/twlatch.h"
#include "tw/graph/tw_freeze_context.h"   // twRtThreadGuard (QBX-297)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <vector>

using audio::twPluginInsert;
using audio::twPluginSlotProcessor;
using audio::twPluginIoLayout;
using audio::twPluginDescriptor;
using audio::pluginRegistry;
using audio::twPlugin;

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { printf("ok   %s\n", msg); }                             \
        else      { printf("FAIL %s\n", msg); ++failures; }                 \
    } while (0)

// pullBlock() takes N planar buffers since proposal 36 B5. Almost every case
// below wants exactly two, so the L/R shape stays here as a test-local shim
// rather than as an engine API that pins the sink at stereo.
static length_t pullLR(audio::AudioEngine &e, std::vector<float> &L,
                       std::vector<float> &R, length_t n)
{
    float *chans[2] = { L.data(), R.data() };
    return e.pullBlock(chans, 2, n);
}

// Constant-amplitude source whose renders can be made artificially slow, so a
// test can observe the window while a stale page's replacement is rendering.
class ToneComponent : public twComponent {
public:
    explicit ToneComponent(tw303aEnvironment &e) : twComponent(e) {}
    std::atomic<float> amp{0.25f};
    std::atomic<int> renderDelayMs{0};
    offset_t pos = 0;

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos = p; return 0; }
    void reset() override { pos = 0; }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        const int delay = renderDelayMs.load();
        if (delay > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        const float a = amp.load();
        for (length_t i = 0; i < n; ++i) out[i] = a;
        pos += (offset_t)n;
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "tone"; }
};

// QBX-287: a tone that knows which thread destroyed it, and that can HOLD the
// pull thread inside a block. getOutputChannels() is what updateFrozenPage()
// asks the block's root on every batch, so arming the gate parks the RT pull
// mid-block with the root in use -- the one window in which releasing that
// root would be a use-after-free. Everything the gate touches is static, so a
// sabotaged engine that frees the root under the parked pull is caught by the
// assertions below rather than by reading freed memory.
static std::atomic<std::thread::id> gRootPullThread{};
static std::atomic<bool> gRootGateArmed{false};
static std::atomic<bool> gRootGateEntered{false};
static std::atomic<int>  gRootsDestroyedOnPull{0};
static std::atomic<int>  gRootsDestroyed{0};

class TrackedTone : public ToneComponent {
public:
    explicit TrackedTone(tw303aEnvironment &e, bool gated = false)
        : ToneComponent(e), gated_(gated) {}
    ~TrackedTone() override {
        if (std::this_thread::get_id() == gRootPullThread.load())
            gRootsDestroyedOnPull.fetch_add(1);
        gRootsDestroyed.fetch_add(1);
    }
    idx_t getOutputChannels() const override {
        if (gated_ && std::this_thread::get_id() == gRootPullThread.load()) {
            gRootGateEntered.store(true);
            while (gRootGateArmed.load())
                std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return 1;
    }
private:
    const bool gated_;
};

// QBX-297: a tone that can HOLD twSpeaker's render callback inside its block.
// The callback asks its engine for the project width (graphChannels(), the
// context root's getOutputChannels()) right after it has read the engine, so
// arming the gate parks the callback with that engine in hand -- the window in
// which releasing the engine used to leave the callback the last owner. Only
// the thread twRtThreadGuard marks as the RT is held; the readahead is not.
static std::atomic<bool> gRtGateArmed{false};
static std::atomic<bool> gRtGateEntered{false};

class RtGatedTone : public ToneComponent {
public:
    explicit RtGatedTone(tw303aEnvironment &e) : ToneComponent(e) {}
    idx_t getOutputChannels() const override {
        if (twRtThreadGuard::onRtThread() && gRtGateArmed.load()) {
            gRtGateEntered.store(true);
            while (gRtGateArmed.load())
                std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return 1;
    }
};

// A WIDE tone whose declared width can be changed at runtime, for AC B4.5's
// RT half. `widestPageSeen` records the widest page it was ever asked to fill,
// so a test can prove the re-freeze really happened at the new width rather
// than merely that audio came back.
class WidthTone : public twComponent {
public:
    explicit WidthTone(tw303aEnvironment &e) : twComponent(e) {}
    std::atomic<int> width{2};
    std::atomic<float> amp{0.25f};
    std::atomic<int> widestPageSeen{0};
    // With `ladder` set, channel c carries amp/(c+1) — a 6 dB step per channel,
    // so a pull can tell WHICH channel it got rather than only that it got one
    // (proposal 36 B5). Off by default: the B4 cases below assert amp exactly.
    std::atomic<bool> ladder{false};

    idx_t getOutputChannels() const override { return (idx_t)width.load(); }

    bool isSeekable() const override { return true; }
    int seekTo(offset_t) override { return 0; }
    void reset() override {}

    length_t renderPageWide(twOutputPage &page, length_t frames,
                            const sample_t *, length_t) override {
        length_t n = frames;
        if (n > (length_t)page.channelFrames()) n = (length_t)page.channelFrames();
        const int nCh = (int)page.channels();
        int seen = widestPageSeen.load();
        while (nCh > seen && !widestPageSeen.compare_exchange_weak(seen, nCh)) {}
        const float a = amp.load();
        const bool  lad = ladder.load();
        for (idx_t c = 0; c < (idx_t)nCh; ++c) {
            sample_t *dst = page.channelPtr(c);
            const float v = lad ? (a / (float)(c + 1)) : a;
            for (length_t i = 0; i < n; ++i) dst[i] = v;
        }
        return n;
    }
    // The narrow degradation (proposal 36 §7 trap 18).
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        const float a = amp.load();
        for (length_t i = 0; i < n; ++i) out[i] = a;
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "widetone"; }
};

// Position-identifying, never-zero sample value (the mix_test pattern), so a
// pulled sample says WHICH absolute frame it came from and silence is
// distinguishable from content.
static float rampVal(long long p) { return (float)((p % 977) + 1) / 1000.0f; }

// A source whose every frame carries its own absolute position.
class RampComponent : public twComponent {
public:
    explicit RampComponent(tw303aEnvironment &e) : twComponent(e) {}
    offset_t pos = 0;

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos = p; return 0; }
    void reset() override { pos = 0; }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        for (length_t i = 0; i < n; ++i)
            out[i] = rampVal((long long)(pos + i));
        pos += (offset_t)n;
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "ramp"; }
};

// Proposal 60 M8: a root whose ALIGNMENT can change. Every sample names the
// material frame it carries: root(x) = sign * rampVal(x - lat), so a read at
// timeline P + lat hears the material frame P. A change of `lat` (with a
// content epoch bump) is a latency publication; `sign` makes the new
// alignment's pages DIFFERENT audio, so the flip's crossfade is visible per
// sample. Both are read ONCE per render, which is one whole page.
class AlignRampComponent : public twComponent {
public:
    explicit AlignRampComponent(tw303aEnvironment &e) : twComponent(e) {}
    offset_t pos = 0;
    std::atomic<long long> lat{0};
    std::atomic<int> sign{1};
    std::atomic<int> renderDelayMs{0};   // widens the window between pages

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos = p; return 0; }
    void reset() override { pos = 0; }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        const long long l = lat.load();
        const float s = (float) sign.load();
        if (const int d = renderDelayMs.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(d));
        for (length_t i = 0; i < n; ++i)
            out[i] = s * rampVal((long long)(pos + i) - l);
        pos += (offset_t)n;
        return n;
    }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "alignramp"; }
};

// QBX-459: SETTLE THE FROZEN LANE BEFORE A SEAM IS PULLED. The live-seam cases
// (QBX-439, QBX-444) bump the root's content epoch and then assert what ONE
// given pull does with the re-frozen page. Two things must hold for that pull
// to be the seam, and a wall-clock sleep ("re-frozen by now", 300 ms) made
// both only likely:
//   * every root page the case will read, from the playhead over `span`
//     frames, is frozen at content epoch >= `epoch`, and the readahead's
//     frontier is past them - under load the re-freeze took longer than the
//     sleep and the pull served the page in hand (QBX-453's sighting: "1023
//     bad sample(s), started=0");
//   * nothing else holds the root's cache lock while the case pulls: the
//     pull's lookup only TRY-locks it, and a busy lock rightly serves the
//     page in hand one block longer - the product's answer, but a moved seam
//     for an assertion about one pull. The readahead is the only other user
//     here (no scheduler), so it is PARKED (QBX-336's test seam, which holds
//     no graph lock) until the caller releases it.
// Bounded at `timeoutMs`; false if either did not happen.
static bool settleRefrozen(audio::AudioEngine &engine, twComponent &root,
                           std::uint64_t epoch, uint64_t span,
                           int timeoutMs = 30000)
{
    const uint64_t pageSize = twOutputPage::FRAME_CAPACITY;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const uint64_t from = engine.rootReadPosition();
        const uint64_t to = from + span;
        bool ok = engine.probeStartPage().frontier >= to;
        for (uint64_t ps = from - from % pageSize; ok && ps < to; ps += pageSize) {
            bool found = false;
            for (const auto &pg : root.getPagesInRange((offset_t) ps, (offset_t) (ps + pageSize)))
                if (pg && (uint64_t) pg->startPosition == ps && pg->validAspects != 0 &&
                    pg->contentEpoch.load() >= epoch) { found = true; break; }
            ok = found;
        }
        if (ok) return engine.holdReadaheadPassForTest(timeoutMs);
        if (std::chrono::steady_clock::now() > deadline) {
            printf("     settleRefrozen: epoch %llu not frozen over [%llu, %llu) "
                   "(frontier %llu) within %d ms\n", (unsigned long long) epoch,
                   (unsigned long long) from, (unsigned long long) to,
                   (unsigned long long) engine.probeStartPage().frontier, timeoutMs);
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// A source whose OUTPUT NAMES ITS OWN POSITION: it renders the integer-cycle
// tone staircase of tw/core/position_code.h as a function of the ABSOLUTE frame
// index it is being asked for, exactly as the on-disk fixture encodes source
// frames. Decode a block of what came out of the engine and you learn which
// position the engine actually pulled — not merely that it produced audio.
//
// This is the in-memory half of the harness. It shares the encoding with the
// fixture generator and the file decoder through position_code.h, so "the
// component agrees with the fixture" is true by construction rather than by
// two implementations happening to match.
class PositionCodedComponent : public twComponent {
public:
    explicit PositionCodedComponent(tw303aEnvironment &e) : twComponent(e) {}
    // Atomic because the seek-race stress test below deliberately writes it
    // from another thread while a render reads it; a plain offset_t would make
    // the very race under test formally undefined.
    std::atomic<offset_t> pos{0};
    std::atomic<int> renderCalls{0};
    // Widens the window between freezePage_nolock's seekTo(startPos) and the
    // point this render reads `pos` — the window an external seek cascade used
    // to land in. A real component's window is its DSP work; this is the same
    // window, made observable.
    std::atomic<int> renderDelayMs{0};

    bool isSeekable() const override { return true; }
    int seekTo(offset_t p) override { pos.store(p); return 0; }
    void reset() override { pos.store(0); }
    length_t renderFrames(sample_t *out, length_t n, const sample_t *,
                          length_t, idx_t) override {
        renderCalls.fetch_add(1);
        const int delay = renderDelayMs.load();
        if (delay > 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        const offset_t at = pos.load();
        for (length_t i = 0; i < n; ++i) {
            out[i] = (sample_t)tw::poscode::sampleAtFrame((int64_t)at + (int64_t)i);
        }
        pos.store(at + (offset_t)n);
        return n;
    }
    // It carries a play cursor written by seekTo() and advanced by
    // renderFrames() — the exact shape usesSerialCursor() describes, so freezes
    // of it must serialize on cursorMutex_ like twWavInput's do. Without this
    // the component would race ITSELF and the seek stress test below could not
    // attribute a wrong page to the external seek.
    bool usesSerialCursor() const override { return true; }
    void createOutputLatches() override {}
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "coded"; }
};

// Decode a float buffer straight out of pullBlock(). Thin wrapper over the
// shared decoder — the widening to double is the only thing that belongs here.
static tw::poscode::Decode decodeFloats(const float *x, int64_t n)
{
    std::vector<double> d((size_t)n);
    for (int64_t i = 0; i < n; ++i) d[(size_t)i] = (double)x[(size_t)i];
    return tw::poscode::decodeBuffer(d.data(), n);
}


// ---------------------------------------------------------------------------
// Proposal 21 L1a fixtures: everything the live-lane blocks in main() need.
// ---------------------------------------------------------------------------

// The app services twSpeaker needs, as the two-lane transitions exercise them.
class TestPlaybackContext : public audio::PlaybackContext {
public:
    std::shared_ptr<twComponent> root;
    std::atomic<std::uint64_t>   published{ 0 };
    std::atomic<int>             publishCount{ 0 };

    std::shared_ptr<twComponent> rootComponent() override { return root; }
    std::uint64_t locatorPosition() override { return 0; }
    void publishPosition(std::uint64_t absPos) override
    {
        published.store(absPos, std::memory_order_relaxed);
        publishCount.fetch_add(1, std::memory_order_relaxed);
    }
};

// A WIDE source whose sample is a pure function of (channel, absolute position)
// — "position-encoded" in the only sense the sample-exactness claim needs: two
// renderers that agree on where they are produce the same numbers, and two that
// do not cannot possibly agree by accident.
class PosSource : public twComponent {
public:
    PosSource(tw303aEnvironment &e, idx_t ch) : twComponent(e), channels_(ch) {}

    static float value(idx_t c, offset_t p)
    {
        return (float)(c + 1) * (float)((p % 17) + 1) * 0.01f;
    }

    idx_t getOutputChannels() const override { return channels_; }
    bool  isSeekable() const override { return true; }
    int   seekTo(offset_t p) override { pos_ = p; return 0; }
    void  reset() override { pos_ = 0; }

    length_t renderPageWide(twOutputPage &page, length_t frames, const sample_t *,
                            length_t) override
    {
        length_t n = frames;
        if (n > (length_t)page.channelFrames()) n = (length_t)page.channelFrames();
        for (idx_t c = 0; c < (idx_t)page.channels(); ++c) {
            sample_t *dst = page.channelPtr(c);
            for (length_t i = 0; i < n; ++i)
                dst[i] = value(c, page.startPosition + (offset_t)i);
        }
        return n;
    }
    // The narrow degradation (proposal 36 §7 trap 18): it must exist or the base
    // renderFrames/calcOutputTo pair recurses until the stack ends.
    length_t renderFrames(sample_t *out, length_t n, const sample_t *, length_t,
                          idx_t) override
    {
        for (length_t i = 0; i < n; ++i) out[i] = value(0, pos_ + (offset_t)i);
        pos_ += (offset_t)n;
        return n;
    }
    // It is PULLED THROUGH A LATCH by the insert above it, so it must publish
    // one (an empty override leaves linkOutput(0) null and the insert silent).
    void createOutputLatches() override
    {
        pOutputLatches_.resize(1);
        pOutputLatches_[0] =
            std::make_shared<twStreamingLatch>(shared_from_this(), 0, 4096);
    }
    bool usesSerialCursor() const override { return true; }
    idx_t getNInputs() const override { return 0; }
    idx_t getNOutputs() const override { return 1; }
    const char *getInputName(idx_t) const override { return nullptr; }
    const char *getOutputName(idx_t) const override { return "pos"; }

private:
    idx_t    channels_;
    offset_t pos_ = 0;
};

// The same material, as the live lane's INPUT. `pos` is what makes it a pure
// function of position rather than of call order — which is exactly the
// property a device ring does not have and does not need.
class PosInput : public twLiveInputSource {
public:
    std::size_t pull(float *const *out, std::size_t channels, std::size_t frames,
                     offset_t pos) override
    {
        for (std::size_t c = 0; c < channels; ++c)
            for (std::size_t i = 0; i < frames; ++i)
                out[c][i] = PosSource::value((idx_t)c, pos + (offset_t)i);
        return frames;
    }
};

// The review-fix fixture. A pure function of position that NEVER returns zero,
// so a zero in a recording is unambiguously a GAP and not a quiet sample. The
// period is 1000 frames, which is coprime with every block size the variable-
// grid tests use, so no partition can accidentally look right.
inline float rampAt(std::int64_t p)
{
    const std::int64_t m = ((p % 1000) + 1000) % 1000;
    return 0.25f + (float)m * 0.0005f;
}

class RampInput : public twLiveInputSource {
public:
    std::size_t pull(float *const *out, std::size_t channels, std::size_t frames,
                     offset_t pos) override
    {
        for (std::size_t c = 0; c < channels; ++c)
            for (std::size_t i = 0; i < frames; ++i)
                out[c][i] = rampAt((std::int64_t)pos + (std::int64_t)i);
        return frames;
    }
};

// WHAT THE RING HOLDS, AS THE RT WITH A ROOT PAGE SEES IT (QBX-447), for an RT
// whose next pull is `want`:
//   ahead      - entries not wholly behind `want`: what the RT can still PLAY,
//                and so what measures how far ahead the pump runs, whichever
//                run they belong to (an abandoned run's entries are counted
//                ahead too, so a pump that runs ahead and then repositions
//                cannot hide behind its new run);
//   dead       - entries wholly behind `want`, which the RT drops unplayed: a
//                block the pump committed after the RT had played past it;
//   misordered - an entry starting before the end of the one before it in
//                the SAME run. The pump commits a run in position order
//                (catch-ups only jump forward), so this is exactly 0 whatever
//                the scheduler does; it is what a consumer that skips what is
//                behind it can no longer see on its own (a block committed
//                twice, or out of order).
struct RingOccupancy {
    std::uint32_t raw = 0, ahead = 0, dead = 0, misordered = 0;
};
inline RingOccupancy ringOccupancy(const twLiveMixRing &ring, std::int64_t want)
{
    RingOccupancy o;
    bool          havePrev = false;
    std::uint64_t prevRun  = 0;
    std::int64_t  prevEnd  = 0;
    twLiveRingEntry e;
    for (std::uint32_t i = 0; i < ring.depth() && ring.peekAt(i, e); ++i) {
        const std::int64_t end = e.startPos + (std::int64_t)e.frames;
        ++o.raw;
        if (end <= want) ++o.dead;
        else             ++o.ahead;
        if (havePrev && e.runId == prevRun && e.startPos < prevEnd) ++o.misordered;
        havePrev = true;
        prevRun  = e.runId;
        prevEnd  = end;
    }
    return o;
}

class ConstInput : public twLiveInputSource {
public:
    explicit ConstInput(float v) : v_(v) {}
    std::size_t pull(float *const *out, std::size_t channels, std::size_t frames,
                     offset_t) override
    {
        for (std::size_t c = 0; c < channels; ++c)
            std::fill(out[c], out[c] + frames, v_);
        return frames;
    }
private:
    float v_;
};

// QBX-214: a 0-in / 2-out generator that COUNTS what the pump costs it. Its
// output is a constant per held note (the level is irrelevant here); what the
// gates read are reset() calls and processed frames, which tell a catch-up
// (the gap rendered, nothing reset) from a reposition (reset + chase +
// pre-roll) without a CLAP fixture.
class CountingGen : public audio::twPlugin {
public:
    CountingGen() { io_.audioInputs = 0; io_.audioOutputs = 2; }

    const audio::twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare(std::uint32_t, std::uint32_t) override {}
    void reset() override { notes_ = 0; resets_.fetch_add(1); }

    void process(const float *const *in, float *const *out,
                 std::uint32_t nframes) override
    {
        const audio::twEventList      none{};
        audio::twEventOut             sink;
        const audio::twProcessContext ctx{};
        float *const *const    buses[1] = { out };
        process(in, buses, nframes, none, sink, ctx);
    }
    void process(const float *const *, float *const *const *outBuses,
                 std::uint32_t nframes, const audio::twEventList &events,
                 audio::twEventOut &, const audio::twProcessContext &) override
    {
        frames_.fetch_add((std::int64_t)nframes);
        for (std::uint32_t k = 0; k < events.count; ++k) {
            if (events.events[k].kind == twEventKind::NoteOn)  ++notes_;
            if (events.events[k].kind == twEventKind::NoteOff && notes_ > 0) --notes_;
        }
        float *const *out = outBuses ? outBuses[0] : nullptr;
        if (out)
            for (std::uint32_t c = 0; c < 2; ++c)
                if (out[c]) std::fill(out[c], out[c] + nframes, notes_ > 0 ? 0.5f : 0.0f);
    }

    std::size_t       paramCount() const override { return 0; }
    audio::twPluginParamInfo paramInfo(std::size_t) const override { return {}; }
    double            getParam(std::uint32_t) const override { return 0.0; }
    void              setParam(std::uint32_t, double) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState(const std::vector<std::uint8_t> &) override { return true; }
    audio::twPluginCapabilities capabilities() const override
    {
        audio::twPluginCapabilities c;
        c.acceptsNotes = true;
        c.isInstrument = true;
        c.notePortsIn  = 1;
        return c;
    }

    int          resets() const { return resets_.load(); }
    std::int64_t frames() const { return frames_.load(); }

private:
    audio::twPluginIoLayout          io_{};
    int                       notes_ = 0;
    std::atomic<int>          resets_{ 0 };
    std::atomic<std::int64_t> frames_{ 0 };
};

// QBX-453: A HEAVY INSTRUMENT, DETERMINISTICALLY. A CountingGen with a
// configurable PER-FRAME COST that is CHARGED to a virtual device clock rather
// than burned on the CPU: every frame it processes - a block's, a pre-roll's,
// a catch-up's gap - hands `frames / speed` frames of device time to `charge`
// (`speed` = how many times faster than realtime the instrument renders; the
// QBX-445 report's prototype synth was ~27x). Its output is 0.25 per held
// note, so a sum with a CountingGen (0.5) tells which of the two sounds.
class HeavyGen : public CountingGen {
public:
    HeavyGen(std::function<void(double)> charge, double speed)
        : charge_(std::move(charge)), speed_(speed) {}
    using CountingGen::process;
    void process(const float *const *in, float *const *const *outBuses,
                 std::uint32_t nframes, const audio::twEventList &events,
                 audio::twEventOut &eo, const audio::twProcessContext &ctx) override
    {
        CountingGen::process(in, outBuses, nframes, events, eo, ctx);
        float *const *out = outBuses ? outBuses[0] : nullptr;
        if (out)
            for (std::uint32_t c = 0; c < 2; ++c)
                if (out[c]) for (std::uint32_t i = 0; i < nframes; ++i) out[c][i] *= 0.5f;
        if (charge_ && speed_ > 0.0) charge_((double)nframes / speed_);
    }
private:
    std::function<void(double)> charge_;
    double                      speed_;
};

// One note, as a twEventSource. Enough to tell "this source reached the
// instrument" from "it did not", which is the whole of the stopped-transport
// feed gate.
class OneNoteSource : public twEventSource {
public:
    OneNoteSource(std::int64_t start, std::int64_t len, std::int16_t key,
                  std::int32_t id)
        : start_(start), len_(len), key_(key), id_(id) {}

    void collect(std::int64_t startPos, std::int64_t len,
                 twEventBlock &out) const override
    {
        out.clear();
        const std::int64_t end = start_ + len_;
        if (start_ >= startPos && start_ < startPos + len) {
            twEvent e;
            e.time     = start_ - startPos;
            e.kind     = twEventKind::NoteOn;
            e.channel  = 0;
            e.key      = key_;
            e.noteId   = id_;
            e.value    = 100.0;      // MIDI domain; the processor normalizes
            e.duration = 0;
            out.events.push_back(e);
        } else if (start_ < startPos && end > startPos) {
            twHeldNote h;
            h.channel  = 0;
            h.key      = key_;
            h.noteId   = id_;
            h.velocity = 100.0;
            h.start    = start_;
            h.duration = 0;
            out.chase.notes.push_back(h);
        }
        if (end >= startPos && end < startPos + len) {
            twEvent e;
            e.time    = end - startPos;
            e.kind    = twEventKind::NoteOff;
            e.channel = 0;
            e.key     = key_;
            e.noteId  = id_;
            out.events.push_back(e);
        }
        out.sortEvents();
    }

private:
    std::int64_t start_, len_;
    std::int16_t key_;
    std::int32_t id_;
};

// A LIVE source, which is a different animal from OneNoteSource above and the
// difference is the whole point of the reposition test below: its note is NOT a
// function of position. A performer is holding a key; the only record of that is
// this object's own state. It emits the note-on once, then nothing — exactly
// like twLiveEventSource, whose held table is private to it — and re-states the
// held note only when the consumer asks through requestChase().
class HeldLiveSource : public twEventSource {
public:
    HeldLiveSource(std::int16_t key, std::int32_t id) : key_(key), id_(id) {}

    void collect(std::int64_t, std::int64_t, twEventBlock &out) const override
    {
        out.clear();
        if (!attacked_ || chaseReq_) {
            attacked_ = true;
            chaseReq_ = false;
            twEvent e;
            e.time     = 0;
            e.kind     = twEventKind::NoteOn;
            e.channel  = 0;
            e.key      = key_;
            e.noteId   = id_;
            e.value    = 100.0;
            e.duration = 0;
            out.events.push_back(e);
            ++attacks_;
        }
        // The held table, restated every block the way the real source does.
        twHeldNote h;
        h.channel  = 0;
        h.key      = key_;
        h.noteId   = id_;
        h.velocity = 100.0;
        h.start    = 0;
        h.duration = 0;
        out.chase.notes.push_back(h);
        out.sortEvents();
    }

    void requestChase() const override { chaseReq_ = true; }

    int attacks() const { return attacks_; }

private:
    std::int16_t              key_;
    std::int32_t              id_;
    mutable bool              attacked_ = false;
    mutable bool              chaseReq_ = false;
    mutable int               attacks_  = 0;
};

// QBX-430: a 0-in / 2-out generator whose output names WHICH VOICES are
// sounding and HOW FAR into each one it is, sample-accurately: every voice adds
// 0.25 + 0.001 * (age % 97), age counted in frames from its note-on. So a page
// played at the wrong timeline position, a voice re-attacked at the wrong
// frame, and a note doubled (two voices on one key, 0.5 and up) are all
// different samples from the right one. reset() drops every voice; the peak
// voice count over the run is kept for the "never doubled" check.
class VoiceGen : public audio::twPlugin {
public:
    VoiceGen() { io_.audioInputs = 0; io_.audioOutputs = 2; }

    static float voiceAt(std::int64_t age)
    {
        return 0.25f + 0.001f * (float)(age % 97);
    }

    const audio::twPluginIoLayout &ioLayout() const override { return io_; }
    void prepare(std::uint32_t, std::uint32_t) override {}
    void reset() override { ages_.clear(); keys_.clear(); ++resets_; }

    void process(const float *const *in, float *const *out,
                 std::uint32_t nframes) override
    {
        const audio::twEventList      none{};
        audio::twEventOut             sink;
        const audio::twProcessContext ctx{};
        float *const *const    buses[1] = { out };
        process(in, buses, nframes, none, sink, ctx);
    }
    void process(const float *const *, float *const *const *outBuses,
                 std::uint32_t nframes, const audio::twEventList &events,
                 audio::twEventOut &, const audio::twProcessContext &) override
    {
        float *const *out = outBuses ? outBuses[0] : nullptr;
        std::uint32_t ev = 0;
        for (std::uint32_t i = 0; i < nframes; ++i) {
            while (ev < events.count && events.events[ev].time <= (std::int64_t)i) {
                apply(events.events[ev]);
                ++ev;
            }
            float v = 0.0f;
            for (std::int64_t &a : ages_) v += voiceAt(a++);
            if (out)
                for (std::uint32_t c = 0; c < 2; ++c)
                    if (out[c]) out[c][i] = v;
        }
        for (; ev < events.count; ++ev) apply(events.events[ev]);
    }

    std::size_t       paramCount() const override { return 0; }
    audio::twPluginParamInfo paramInfo(std::size_t) const override { return {}; }
    double            getParam(std::uint32_t) const override { return 0.0; }
    void              setParam(std::uint32_t, double) override {}
    std::vector<std::uint8_t> saveState() const override { return {}; }
    bool loadState(const std::vector<std::uint8_t> &) override { return true; }
    audio::twPluginCapabilities capabilities() const override
    {
        audio::twPluginCapabilities c;
        c.acceptsNotes = true;
        c.isInstrument = true;
        c.notePortsIn  = 1;
        return c;
    }

    int         resets() const { return resets_; }
    int         noteOns() const { return noteOns_; }
    std::size_t peakVoices() const { return peak_; }

private:
    void apply(const twEvent &e)
    {
        if (e.kind == twEventKind::NoteOn) {
            ages_.push_back(0);
            keys_.push_back(e.key);
            ++noteOns_;
            peak_ = std::max(peak_, ages_.size());
        } else if (e.kind == twEventKind::NoteOff) {
            for (std::size_t k = keys_.size(); k-- > 0;)
                if (keys_[k] == e.key) {
                    keys_.erase(keys_.begin() + (std::ptrdiff_t)k);
                    ages_.erase(ages_.begin() + (std::ptrdiff_t)k);
                }
        }
    }

    audio::twPluginIoLayout   io_{};
    std::vector<std::int64_t> ages_;
    std::vector<std::int16_t> keys_;
    int                       resets_  = 0;
    int                       noteOns_ = 0;
    std::size_t               peak_    = 0;
};

// QBX-506 (plan 61 M7, §3.3, §3.6; playback inv. 29's job rule): THE ONE
// LIVE WORKER JOB, on its own, with members that only count their steps.
//   (P) THE PICK RULE: Departing, then Re-chased, then Arriving; round-robin
//       within a class; a member that naps gives its turn to the next.
//   (S) THE CAPACITY STAMP: a step stamps every OTHER ready member that
//       shares no resource with the one run - not one that shares one, not
//       one that is not ready.
//   (A) THE ACCOUNT: a stamped member's late frames are a capacity miss, an
//       unstamped one's a resource miss; 0 frames count nothing.
//   (F) THE TAIL WORKER'S INSTANCE: its one member is stepped whatever its
//       state, and its answer is the job's.
static void runQbx506Job()
{
    printf("\n=== QBX-506: one live worker job (twLiveJob) ===\n");
    struct M : twLiveJobMember {
        int id; bool ready = true, napping = false, done = false; bool more = true;
        std::vector<int> *log;
        M(int i, twLiveDirection d, std::vector<const audio::twPluginSlotProcessor *> r,
          std::vector<int> *l) : id(i), log(l) { setDirection(d); res_ = std::move(r); }
        bool memberReady() const override { return ready && !done; }
        bool memberStep(const twLivePlan &, bool &nap) override
        { log->push_back(id); nap = napping; return more; }
        bool memberFinished() const override { return done; }
        void memberCancel() override { done = true; }
        std::uint64_t memberProgress() const override { return (std::uint64_t)log->size(); }
    };
    // Distinct addresses stand for processors (never dereferenced).
    static char procs[4];
    const auto *p0 = reinterpret_cast<const audio::twPluginSlotProcessor *>(&procs[0]);
    const auto *p1 = reinterpret_cast<const audio::twPluginSlotProcessor *>(&procs[1]);
    const auto *p2 = reinterpret_cast<const audio::twPluginSlotProcessor *>(&procs[2]);
    auto plan = std::make_shared<twLivePlan>();
    std::vector<int> log;
    auto a1 = std::make_shared<M>(1, twLiveDirection::Arriving, std::vector<const audio::twPluginSlotProcessor *>{ p0 }, &log);
    auto a2 = std::make_shared<M>(2, twLiveDirection::Arriving, std::vector<const audio::twPluginSlotProcessor *>{ p1 }, &log);
    auto r3 = std::make_shared<M>(3, twLiveDirection::Rechased, std::vector<const audio::twPluginSlotProcessor *>{ p2 }, &log);
    auto a4 = std::make_shared<M>(4, twLiveDirection::Arriving, std::vector<const audio::twPluginSlotProcessor *>{ p0 }, &log);
    twLiveJob job;
    auto claimStep = [&](std::shared_ptr<M> m) { CHECK(job.handIn(m, plan), "QBX-506: a member is handed in"); (void)job.workerStep(*plan); };
    claimStep(a1);                     // a1 alone: steps a1
    claimStep(a2);                     // a1, a2 arriving: round-robin -> a2
    (void)job.workerStep(*plan);       // -> a1
    (void)job.workerStep(*plan);       // -> a2
    claimStep(r3);                     // re-chased first -> r3
    (void)job.workerStep(*plan);       // -> r3 (its class still has it alone)
    r3->napping = true;
    (void)job.workerStep(*plan);       // r3 naps, its turn goes on to the arrivals -> r3, a1
    r3->done = true;
    claimStep(a4);                     // a4 shares p0 with a1; arrivals in turn -> a2
    const std::vector<int> want = { 1, 2, 1, 2, 3, 3, 3, 1, 2 };
    std::string got;
    for (int k : log) got += std::to_string(k);
    printf("  (P) steps in order: %s (want 121233312)\n", got.c_str());
    CHECK(log == want, "QBX-506 (P): Departing > Re-chased > Arriving, round-robin within a class, "
                       "a napping member gives its turn to the next");
    // (S): every step of a1 stamped a2 (ready, disjoint) and the other way
    // round; r3 was stamped while it was ready.
    printf("  (S) stamps: a1=%llu a2=%llu r3=%llu a4=%llu\n",
           (unsigned long long)a1->disjointSteps(), (unsigned long long)a2->disjointSteps(),
           (unsigned long long)r3->disjointSteps(), (unsigned long long)a4->disjointSteps());
    CHECK(a1->disjointSteps() > 0 && a2->disjointSteps() > 0,
          "QBX-506 (S): a ready member is stamped while its worker runs a disjoint one");
    // a4 was claimed only before the last step (of a2, disjoint): stamped
    // once. Now step it against a1 only: they share p0, so neither stamps.
    a2->done = true;
    const std::uint64_t s1 = a1->disjointSteps(), s4 = a4->disjointSteps();
    (void)job.workerStep(*plan);
    (void)job.workerStep(*plan);
    CHECK(a1->disjointSteps() == s1 && a4->disjointSteps() == s4,
          "QBX-506 (S): members that share a resource never stamp each other");
    a1->ready = false;
    const std::uint64_t s1b = a1->disjointSteps();
    (void)job.workerStep(*plan);       // a4 alone ready
    CHECK(a1->disjointSteps() == s1b, "QBX-506 (S): a member that is not ready is not stamped");
    // (A)
    twLiveJob::MissAccount acct;
    auto lone = std::make_shared<M>(9, twLiveDirection::Arriving, std::vector<const audio::twPluginSlotProcessor *>{ p2 }, &log);
    CHECK(twLiveJob::noteLate(*a2, 100, acct) && !twLiveJob::noteLate(*lone, 50, acct) &&
          !twLiveJob::noteLate(*lone, 0, acct),
          "QBX-506 (A): a stamped member's late frames are a capacity miss, an unstamped one's a "
          "resource miss");
    CHECK(acct.capacity == 100 && acct.resource == 50 && acct.events == 2,
          "QBX-506 (A): one capacity miss of 100 frames and one resource miss of 50, two late "
          "points (0 frames count nothing)");
    // (F)
    log.clear();
    auto t = std::make_shared<M>(7, twLiveDirection::Departing, std::vector<const audio::twPluginSlotProcessor *>{ p1 }, &log);
    twLiveJob tj(t);
    t->ready = false;   // not "active": still stepped, as the worker always stepped a tail
    t->more  = false;
    CHECK(!tj.workerStep(*plan) && log.size() == 1 && tj.members() == 1 && !tj.handIn(a1, plan),
          "QBX-506 (F): the tail worker's instance steps its one member whatever its state, answers "
          "with it, and takes no hand-in");
}

// QBX-501 (plan 61 M3, §3.5; playback inv. 29 as amended): A SECOND ARRIVAL
// JOINS THE RUNNING JOIN. A deterministic harness on the QBX-460 model: the
// pump, its join worker (stepJoinWorkerForTest(), its own virtual clock) and
// the device on one thread, the instruments charging their cost to whoever
// renders them. Four tracks under one output, each at its own level on the
// left channel, so the last sample of every device block says who sounds:
// Stay 0.5 (light, always there), A 0.125, B 0.0625, C 0.03125.
//
// The cases, by `mode`:
//   0 JOINED: A (heavy, slow to catch up) arms, then B (20x) while A's job
//     runs - B is a member of the running job, heard before A is handed back
//     (the queued design, sabotage (b), hears it after);
//   2 COMBINED: B's member waits unclaimed in the slot when C arrives (the
//     worker held between the two adoptions) - one member is built for both;
//   3 OWN MEMBER: C arrives once B was claimed - a member of its own;
//   4 CANCEL, SLOT FULL: a seek while B waits in the slot - it is taken back
//     and freed, none leaked;
//   5 DISARM A CLAIMED MEMBER'S TRACK: B departs under a tail while its
//     member runs - the tail takes that member's part, A goes on;
//   8 ...AND OF A PENDING ONE: B departs while its member still waits in the
//     slot - the tail waits for it as for a running one (handed over at
//     once, the worker would claim and render B beside the tail);
//   6 AFTER COMPLETE: B arrives while A's member is Complete and not handed
//     back (the worker let the job go) - re-posted, claimed and heard;
//   7 TAKE-OVER: inside A's chase (the worker inside its block, A's lock
//     held) a seek cancels A and B arrives, the pump's wake on a SECOND
//     thread - a new job takes A over with B; the wake is never blocked, the
//     pump renders, chases and asks none of A, and A is reset exactly once,
//     by the worker.
static void runQbx501(tw303aEnvironment &env)
{
    printf("\n=== QBX-501: a second live arrival joins the running join ===\n");
    const length_t BLOCK = 1024;
    const int      rate  = (int)env.getSRate();

    struct Sim {
        twEngineClock &clock;
        twLiveMixRing &ring;
        length_t       B;
        double         t = 0.0, tw = 0.0, tt = 0.0;
        bool           inWorker = false, inTail = false;
        std::int64_t   played = 0, from = -1;
        twLiveMixReader rd;
        twLiveMixState  st;
        std::vector<float> o0, o1;
        std::int64_t   first[3] = { -1, -1, -1 };   // A, B, C first heard
        std::int64_t   stayDark = 0;
        std::vector<int> heard;                     // per block from `from`: the bits (-1 = a seam)
        Sim(twEngineClock &c, twLiveMixRing &r, length_t b)
            : clock(c), ring(r), B(b), o0((std::size_t)b), o1((std::size_t)b) {}
        void start(std::int64_t nf)
        {
            played = nf;
            t = tw = tt = (double)( nf - B );
            clock.stamp(nf - B, nf, 0);
        }
        void pull(std::int64_t p)
        {
            std::fill(o0.begin(), o0.end(), 0.0f);
            std::fill(o1.begin(), o1.end(), 0.0f);
            float *outs[2] = { o0.data(), o1.data() };
            twLiveMixGate g; g.wantPos = p; g.haveRoot = true;
            twLiveStreamStats stats;
            twlive::mixStream(outs, 2, (std::size_t)B, p, g, ring, rd, st, stats);
            if (from < 0 || p < from) return;
            const float v = o0[(std::size_t)B - 1];
            if (v < 0.49f) { stayDark += B; heard.push_back(-1); return; }
            const double x = ( (double)v - 0.5 ) / 0.03125;
            const long   k = std::lround(x);
            if (std::fabs(x - (double)k) > 0.1 || k < 0 || k > 7) { heard.push_back(-1); return; }
            heard.push_back((int)k);
            for (int b = 0; b < 3; ++b)
                if (( k & ( 4 >> b ) ) && first[b] < 0) first[b] = p;
        }
        void advance(double dt)
        {
            t += dt;
            while (t >= (double)played) {
                pull(played);
                clock.stamp(played, played + B, 0);
                played += B;
            }
        }
        void idle() { advance((double)played - t); }
    };

    // A generator at its own level (both channels), charging its cost to
    // whoever renders it, counting resets and renders by side.
    struct Gen : CountingGen {
        Sim *sim = nullptr;
        double level = 0.5, speed = 0.0;
        LiveGraphPump **pump = nullptr;
        const twPluginSlotProcessor *slot = nullptr;
        std::function<void()> hook;            // called once, on the worker
        std::atomic<int> resetsW{ 0 }, resetsP{ 0 }, resetsT{ 0 };
        std::atomic<std::int64_t> pumpRenders{ 0 }, pumpWhileJoined{ 0 };
        // Two renderers: a worker render after the tail rendered it.
        std::atomic<bool> tailRendered{ false };
        std::atomic<std::int64_t> workerAfterTail{ 0 };
        void reset() override
        {
            if (sim && sim->inWorker) ++resetsW;
            else if (sim && sim->inTail) ++resetsT;
            else ++resetsP;
            CountingGen::reset();
        }
        using CountingGen::process;
        void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                     const audio::twEventList &ev, audio::twEventOut &eo,
                     const audio::twProcessContext &ctx) override
        {
            if (sim && sim->inWorker && hook) { auto h = std::move(hook); hook = nullptr; h(); }
            CountingGen::process(in, ob, n, ev, eo, ctx);
            float *const *out = ob ? ob[0] : nullptr;
            if (out)
                for (int c = 0; c < 2; ++c)
                    if (out[c]) for (std::uint32_t i = 0; i < n; ++i) out[c][i] *= (float)( level / 0.5 );
            if (sim && sim->inTail) tailRendered = true;
            if (sim && sim->inWorker && tailRendered.load()) ++workerAfterTail;
            if (sim && !sim->inWorker && !sim->inTail) {
                ++pumpRenders;
                if (pump && *pump && slot && (*pump)->isJobProcessorForTest(slot)) ++pumpWhileJoined;
            }
            if (sim && speed > 0.0) {
                if (sim->inWorker)    sim->tw += (double)n / speed;
                else if (sim->inTail) sim->tt += (double)n / speed;
                else                  sim->advance((double)n / speed);
            }
        }
    };

    struct Outcome {
        std::uint64_t handIns = 0, combines = 0, takeOvers = 0, jobs = 0, claims = 0, maxLag = 0,
                      earlyReads = 0, startForgets = 0, joins = 0, cancels = 0, tailJoins = 0,
                      misses = 0, handBacks = 0, lateHandOvers = 0;
        std::uint64_t capMiss = 0, resMiss = 0, lateEvents = 0;   // QBX-506
        std::int64_t  first[3] = { -1, -1, -1 }, aBack = -1, stayDark = 0, armB = -1;
        int           resetsP[3] = { 0, 0, 0 }, resetsW[3] = { 0, 0, 0 }, aResetsAfter = -1;
        std::int64_t  pumpRendersAfter[3] = { 0, 0, 0 }, pumpWhileJoined[3] = { 0, 0, 0 };
        int           wakeBlocked = -1, pumpLocksOnA = 0, maxMembers = 0;
        long          joinsLeft = -1, jobsLeft = -1;
        std::int64_t  heardAAfterTakeOver = -1;
        bool          lostAfterHeard[3] = { false, false, false };
        bool          letGo = false;
        int           claimsAtDisarm = -1;
        std::int64_t  workerAfterTail[3] = { 0, 0, 0 };
    };

    // The observer for (i): a blocking take of A's lock by the pump role.
    struct Obs {
        const twPluginSlotProcessor *a = nullptr;
        LiveGraphPump *pump = nullptr;
        std::atomic<int> locks{ 0 };
        std::atomic<bool> on{ false };
    };
    static Obs obs;
    auto obsFn = [](const audio::twSlotCall &c, void *ctx) {
        Obs *o = static_cast<Obs *>(ctx);
        if (!o->on || c.proc != o->a || !audio::twSlotCall::isLock(c.method)) return;
        if (c.role != audio::twLiveRole::Pump || !o->pump) return;
        // Judged against the pump's owner table at the call (the sweep's
        // P5): a lock of A while the pump does not own it.
        twLiveOwnerEntry e;
        if (o->pump->ownerOfForTest(c.proc, e) && e.owner != twLiveOwner::Pump) ++o->locks;
    };

    auto run = [&](int mode) {
        Outcome o;
        if (getenv("Q501MODE") && atoi(getenv("Q501MODE")) != mode) return o;
        const long j0 = twLiveJoin::instancesForTest(), jj0 = twLiveJob::instancesForTest();
        {
            twEngineClock clock;
            twLiveMixRing ring;
            Sim sim(clock, ring, BLOCK);
            LiveGraphPump *pumpp = nullptr;
            auto make = [&](double level, double speed, Gen **raw, int key) {
                Gen **slotOut = new Gen *(nullptr);
                Sim *simp = &sim;
                LiveGraphPump **pp = &pumpp;
                auto proc = std::make_shared<twPluginSlotProcessor>(
                    env,
                    [slotOut, simp, level, speed, pp]() -> std::unique_ptr<twPlugin> {
                        Gen *g = new Gen();
                        g->sim = simp; g->level = level; g->speed = speed; g->pump = pp;
                        *slotOut = g;
                        return std::unique_ptr<twPlugin>(g);
                    },
                    twPluginIoLayout{ 0, 2 });
                proc->setChannelCount(2);
                *raw = *slotOut;
                delete slotOut;
                if (*raw) (*raw)->slot = proc.get();
                proc->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60 + key, key + 1));
                proc->setLiveOwned(true);
                return proc;
            };
            Gen *gS = nullptr, *gA = nullptr, *gB = nullptr, *gC = nullptr;
            // A: heavy and slow to catch up (2x: a 2 s chase, 2 s behind, 4 s
            // to be handed back); B and C: 20x (a 0.2 s chase). (6): A light.
            // (7): the member taking A over renders A and B in one step,
            // so A is lighter there (4x), or the member gives up its bound.
            const double aSpeed = mode == 6 ? 1000.0 : mode == 7 ? 4.0 : 2.0;
            auto pS = make(0.5, 0.0, &gS, 0);
            auto pA = make(0.125, aSpeed, &gA, 1);
            auto pB = make(0.0625, 20.0, &gB, 2);
            auto pC = make(0.03125, 20.0, &gC, 3);
            Gen *gens[3] = { gA, gB, gC };
            auto track = [&](const std::shared_ptr<twPluginSlotProcessor> &p, const char *name, std::uint64_t key) {
                twLiveTrackPlan f;
                f.name = name; f.channels = 2; f.key = key;
                f.inserts.push_back(p); f.insertLin.push_back(0);
                return f;
            };
            auto makePlan = [&](bool a, bool b, bool c, int tailOf) {
                auto plan = std::make_shared<twLivePlan>();
                plan->blockFrames = BLOCK;
                plan->sampleRate  = rate;
                plan->transport.playing = true;
                plan->tracks.push_back(track(pS, "stay", 0x5010));
                if (a) plan->tracks.push_back(track(pA, "a", 0x5011));
                if (b) plan->tracks.push_back(track(pB, "b", 0x5012));
                if (c) plan->tracks.push_back(track(pC, "c", 0x5013));
                twLiveTrackPlan out;
                out.name = "out"; out.channels = 2; out.key = 0x501f;
                const int outIndex = (int)plan->tracks.size();
                for (int i = 0; i < outIndex; ++i) {
                    plan->tracks[(std::size_t)i].parent = outIndex;
                    out.liveChildren.push_back(i);
                }
                plan->tracks.push_back(std::move(out));
                plan->outputTrack = outIndex;
                if (tailOf >= 0) {
                    plan->fluxTracks = { tailOf };
                    plan->fluxTag    = 11;
                    plan->tailTracks = { tailOf };
                }
                return plan;
            };
            auto p0  = makePlan(false, false, false, -1);
            auto pa  = makePlan(true, false, false, -1);
            auto pab = makePlan(true, true, false, -1);
            auto pabc = makePlan(true, true, true, -1);
            auto pabD = makePlan(true, true, false, 2);   // B departs
            if (!p0->finalize() || !pa->finalize(p0.get()) || !pab->finalize(pa.get()) ||
                !pabc->finalize(pab.get()) || !pabD->finalize(pab.get()))
                return o;
            auto tail = std::make_shared<twLiveTail>(2, (length_t)rate * 4, 120, false, (length_t)rate);
            pabD->tail = tail;
            ring.reset(2, (std::uint32_t)BLOCK, pabc->requiredRingDepth());
            LiveGraphPump pump(ring, clock);
            pump.setJoinStepForTest(true);
            pumpp = &pump;
            std::thread wakeThread;
            int guard = 0;
            bool holdWorker = false;
            auto runJoin = [&] {
                bool did = false;
                while (!holdWorker && sim.tw <= sim.t && guard < 4000000) {
                    sim.inWorker = true;
                    int n = 0;
                    {
                        audio::twLiveRoleScope role(audio::twLiveRole::Join);
                        n = pump.stepJoinWorkerForTest(1);
                    }
                    sim.inWorker = false;
                    if (wakeThread.joinable()) wakeThread.join();   // a blocked wake
                    ++guard;
                    if (n == 0) { sim.tw = sim.t; break; }
                    did = true;
                }
                return did;
            };
            auto runTail = [&] {
                bool did = false;
                while (sim.tt <= sim.t && guard < 4000000) {
                    sim.inTail = true;
                    int n = 0;
                    {
                        audio::twLiveRoleScope role(audio::twLiveRole::Tail);
                        n = pump.stepTailWorkerForTest(1);
                    }
                    sim.inTail = false;
                    ++guard;
                    if (n == 0) { sim.tt = sim.t; break; }
                    sim.tt += (double)BLOCK / 50.0;
                    did = true;
                }
                return did;
            };
            auto pumpOnce = [&] {
                audio::twLiveRoleScope role(audio::twLiveRole::Pump);
                return pump.renderOneBlock();
            };
            auto step = [&] {
                ++guard;
                const bool r = pumpOnce();
                o.maxMembers = std::max(o.maxMembers, pump.joinMembersForTest());
                if (r) { runJoin(); runTail(); return; }
                if (runJoin() | runTail()) return;
                sim.idle();
                runJoin();
                runTail();
            };
            auto seek = [&] {
                const std::int64_t to = sim.played + 2 * rate;
                sim.played = to;
                sim.t      = (double)( to - BLOCK );
                if (sim.tw < sim.t) sim.tw = sim.t;
                if (sim.tt < sim.t) sim.tt = sim.t;
                clock.stamp(to - BLOCK, to, 0);
                pump.requestReposition();
            };
            const std::int64_t nf = 480000;
            std::int64_t takeOverAt = -1;
            std::thread th([&] {
                sim.start(nf);
                pump.setPlan(p0);
                while (sim.played < nf + 8 * BLOCK && guard < 100000) step();
                const std::int64_t armA = sim.played;
                sim.from = armA;
                pump.resetStats();
                if (mode == 7) {
                    // Inside A's chase on the worker: the seek and B's arm,
                    // the pump's wake on a second thread.
                    obs.a = pA.get();
                    obs.pump = &pump;
                    gA->hook = [&] {
                        auto donep = std::make_shared<std::atomic<bool> >(false);
                        std::atomic<bool> &done = *donep;
                        wakeThread = std::thread([&, donep] {
                            std::atomic<bool> &done = *donep;
                            seek();
                            (void)pumpOnce();          // cancels A: the worker is inside it
                            obs.on = true;
                            pump.setPlan(pab, /*keptReposition=*/true);
                            o.armB = sim.played;
                            (void)pumpOnce();          // B arrives: the take-over
                            takeOverAt = sim.played;
                            done.store(true);
                        });
                        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                        while (!done.load() && std::chrono::steady_clock::now() < until)
                            std::this_thread::sleep_for(std::chrono::microseconds(100));
                        o.wakeBlocked = done.load() ? 0 : 1;
                        if (done.load()) wakeThread.join();
                    };
                }
                pump.setPlan(pa, /*keptReposition=*/true);
                bool armedB = false, armedC = false, disarmed = false, cancelled = false;
                const std::int64_t len = 9 * (std::int64_t)rate;
                while (sim.played < armA + len && guard < 4000000) {
                    const std::int64_t at = sim.played - armA;
                    if (mode != 7 && mode != 6 && !armedB && at >= rate / 4) {
                        armedB = true;
                        o.armB = sim.played;
                        pump.setPlan(pab, true);
                        if (mode == 8) {
                            // B's member stays PENDING in the slot (the
                            // worker held) while B departs under a tail.
                            holdWorker = true;
                            (void)pumpOnce();
                            disarmed = true;
                            pump.setPlan(pabD);
                            // The tail runs on past B's start meanwhile.
                            for (int q = 0; q < 12; ++q) step();
                            o.claimsAtDisarm = (int)pump.joinClaimsForTest();
                            holdWorker = false;
                        }
                        if (mode == 2 || mode == 4) {
                            // B's member waits in the slot: the worker held.
                            holdWorker = true;
                            (void)pumpOnce();
                            if (mode == 2) {
                                armedC = true;
                                pump.setPlan(pabc, true);
                                (void)pumpOnce();
                            } else {
                                cancelled = true;
                                seek();
                                (void)pumpOnce();
                            }
                            holdWorker = false;
                        }
                        continue;
                    }
                    if (mode == 6 && !armedB && pump.joinActiveForTest() && pump.joinStateForTest() == 2) {
                        // The worker lets the Complete job go first (the
                        // threaded loop's step; the stepped one stops short).
                        o.letGo = !pump.idleJoinWorkerForTest();
                        armedB = true;
                        o.armB = sim.played;
                        pump.setPlan(pab, true);
                    }
                    if (mode == 3 && armedB && !armedC && pump.joinClaimsForTest() >= 2) {
                        armedC = true;
                        pump.setPlan(pabc, true);
                    }
                    if (mode == 5 && armedB && !disarmed && pump.joinClaimsForTest() >= 2 &&
                        pump.joinMembersForTest() >= 2) {
                        disarmed = true;
                        pump.setPlan(pabD);
                    }
                    step();
                    if (o.aBack < 0 && gA && gA->pumpRenders.load() > 0 && pump.joinHandBacks() > 0)
                        o.aBack = sim.played;
                }
                (void)cancelled;
                o.handIns     = pump.joinHandIns();
                o.combines    = pump.joinCombines();
                o.takeOvers   = pump.joinTakeOvers();
                o.jobs        = pump.joinJobs();
                o.claims      = pump.joinClaimsForTest();
                o.maxLag      = pump.joinMaxClaimLagSteps();
                o.earlyReads  = pump.joinEarlyReadsForTest();
                o.startForgets = pump.joinStartForgetsForTest();
                o.joins       = pump.joins();
                o.cancels     = pump.joinCancels();
                o.tailJoins   = pump.tailJoins();
                o.misses      = pump.chaseMisses();
                o.handBacks   = pump.joinHandBacks();
                o.lateHandOvers = tail->joinLateHandOvers();
                o.capMiss     = pump.jobCapacityMissFrames();
                o.resMiss     = pump.jobResourceMissFrames();
                o.lateEvents  = pump.jobLateEvents();
                o.stayDark    = sim.stayDark;
                for (int b = 0; b < 3; ++b) {
                    o.first[b] = sim.first[b];
                    o.resetsP[b] = gens[b] ? gens[b]->resetsP.load() : -1;
                    o.resetsW[b] = gens[b] ? gens[b]->resetsW.load() : -1;
                    o.pumpWhileJoined[b] = gens[b] ? gens[b]->pumpWhileJoined.load() : -1;
                    o.workerAfterTail[b] = gens[b] ? gens[b]->workerAfterTail.load() : -1;
                }
                // Heard, then lost again (a member dropped or a hole).
                for (int b = 0; b < 3; ++b) {
                    bool seen = false;
                    for (int k : sim.heard) {
                        if (k < 0) continue;
                        if (k & ( 4 >> b )) seen = true;
                        else if (seen) o.lostAfterHeard[b] = true;
                    }
                }
            });
            th.join();
            if (wakeThread.joinable()) wakeThread.join();
            o.pumpLocksOnA = obs.locks.load();
            obs.on = false; obs.locks = 0; obs.a = nullptr; obs.pump = nullptr;
            if (mode == 7 && gA) o.aResetsAfter = gA->resetsW.load() + gA->resetsP.load();
            (void)takeOverAt;
            pumpp = nullptr;
        }
        o.joinsLeft = twLiveJoin::instancesForTest() - j0;
        o.jobsLeft  = twLiveJob::instancesForTest() - jj0;
        return o;
    };
    twPluginSlotProcessor::setObserverForTest(+obsFn, &obs);
    auto show = [&](const char *tag, const Outcome &o) {
        printf("  %s: handIns=%llu combines=%llu takeOvers=%llu jobs=%llu claims=%llu maxClaimLag=%llu "
               "earlyReads=%llu startForgets=%llu joins=%llu cancels=%llu tailJoins=%llu misses=%llu "
               "handBacks=%llu late=%llu stayDark=%lld armB=%lld firstA=%lld firstB=%lld firstC=%lld aBack=%lld "
               "resetsP=%d/%d/%d resetsW=%d/%d/%d pumpWhileJoined=%lld/%lld/%lld wakeBlocked=%d "
               "pumpLocksOnA=%d maxMembers=%d lost=%d/%d/%d left=%ld/%ld\n", tag,
               (unsigned long long)o.handIns, (unsigned long long)o.combines,
               (unsigned long long)o.takeOvers, (unsigned long long)o.jobs,
               (unsigned long long)o.claims, (unsigned long long)o.maxLag,
               (unsigned long long)o.earlyReads, (unsigned long long)o.startForgets,
               (unsigned long long)o.joins, (unsigned long long)o.cancels,
               (unsigned long long)o.tailJoins, (unsigned long long)o.misses,
               (unsigned long long)o.handBacks, (unsigned long long)o.lateHandOvers, (long long)o.stayDark, (long long)o.armB,
               (long long)o.first[0], (long long)o.first[1], (long long)o.first[2],
               (long long)o.aBack, o.resetsP[0], o.resetsP[1], o.resetsP[2], o.resetsW[0],
               o.resetsW[1], o.resetsW[2], (long long)o.pumpWhileJoined[0],
               (long long)o.pumpWhileJoined[1], (long long)o.pumpWhileJoined[2], o.wakeBlocked,
               o.pumpLocksOnA, o.maxMembers, (int)o.lostAfterHeard[0], (int)o.lostAfterHeard[1],
               (int)o.lostAfterHeard[2], o.joinsLeft, o.jobsLeft);
    };
    auto showMiss = [&](const char *tag, const Outcome &o) {
        printf("  %s: QBX-506 miss account: capacity=%llu resource=%llu frames, late points %llu\n",
               tag, (unsigned long long)o.capMiss, (unsigned long long)o.resMiss,
               (unsigned long long)o.lateEvents);
    };
    auto common = [&](const char *what, const Outcome &o, int heardMask) {
        char m[320];
        bool heard = true;
        for (int b = 0; b < 3; ++b)
            if (( heardMask & ( 4 >> b ) ) && ( o.first[b] < 0 || o.lostAfterHeard[b] )) heard = false;
        snprintf(m, sizeof m, "QBX-501 %s: every arrival is heard and stays heard", what);
        CHECK(heard, m);
        snprintf(m, sizeof m, "QBX-501 %s: no arrival is chased (reset) on the pump", what);
        CHECK(o.resetsP[0] == 0 && o.resetsP[1] == 0 && o.resetsP[2] == 0, m);
        snprintf(m, sizeof m, "QBX-501 %s: every member is CLAIMED by the worker through the slot "
                 "(claims = hand-ins + jobs), within one step of its hand-in (claim lag %llu <= 1)",
                 what, (unsigned long long)o.maxLag);
        CHECK(o.claims == o.handIns + o.jobs && o.maxLag <= 1, m);
        snprintf(m, sizeof m, "QBX-501 %s: no member's buffer is read before THAT member is Complete",
                 what);
        CHECK(o.earlyReads == 0, m);
        snprintf(m, sizeof m, "QBX-501 %s: the pump renders no processor a member holds", what);
        CHECK(o.pumpWhileJoined[0] == 0 && o.pumpWhileJoined[1] == 0 && o.pumpWhileJoined[2] == 0, m);
        snprintf(m, sizeof m, "QBX-501 %s: every member and job is freed (none leaked)", what);
        CHECK(o.joinsLeft == 0 && o.jobsLeft == 0, m);
    };

    {
        const Outcome o = run(0);
        show("(0) joined", o);
        common("(0)", o, 4 | 2);
        CHECK(o.handIns == 1 && o.jobs == 1 && o.maxMembers >= 2,
              "QBX-501 (0): the second arrival is HANDED IN to the running job (one job, two members)");
        CHECK(o.first[1] >= 0 && o.aBack > 0 && o.first[1] < o.aBack,
              "QBX-501 (0): the second arrival is heard BEFORE the first one is handed back "
              "(joined, not queued behind it)");
        CHECK(o.stayDark == 0 && o.misses == 0,
              "QBX-501 (0): the staying track is never dark, and the pump misses no chase");
        // QBX-506 (plan 61 M7, §3.6): THE CAPACITY-MISS ACCOUNT. B is ready
        // (claimed, its own processor free) while the one worker runs A's
        // chase, which shares nothing with it: B's frames past its deadline
        // are a CAPACITY miss - a second worker could have run it.
        showMiss("(0)", o);
        CHECK(o.capMiss > 0,
              "QBX-506 (0): an arrival ready while its worker ran a member sharing none of its "
              "resources is counted a CAPACITY miss");
    }
    {
        const Outcome o = run(2);
        show("(2) combined", o);
        common("(2)", o, 4 | 2 | 1);
        CHECK(o.combines == 1 && o.maxMembers == 2,
              "QBX-501 (2): a third arrival while the second waits UNCLAIMED is combined with it "
              "into one member");
        CHECK(o.first[1] < o.aBack && o.first[2] < o.aBack && o.stayDark == 0,
              "QBX-501 (2): ...and both are heard before the first is handed back; Stay never dark");
    }
    {
        const Outcome o = run(3);
        show("(3) own member", o);
        common("(3)", o, 4 | 2 | 1);
        CHECK(o.combines == 0 && o.handIns == 2 && o.maxMembers >= 2,
              "QBX-501 (3): a third arrival after the second was CLAIMED is a member of its own");
        CHECK(o.first[2] < o.aBack && o.stayDark == 0,
              "QBX-501 (3): ...heard before the first is handed back; Stay never dark");
    }
    {
        const Outcome o = run(4);
        show("(4) cancel, slot full", o);
        CHECK(o.joinsLeft == 0 && o.jobsLeft == 0 && o.claims == 1,
              "QBX-501 (4): a cancel with the slot full takes the unclaimed member back and frees "
              "it (never claimed, none leaked)");
        CHECK(o.first[0] >= 0 && o.first[1] >= 0,
              "QBX-501 (4): ...and both tracks sound again after the seek");
    }
    {
        const Outcome o = run(5);
        show("(5) disarm a claimed member's track", o);
        CHECK(o.tailJoins == 1 && o.cancels == 0 && o.handIns == 1 && o.lateHandOvers == 0,
              "QBX-501 (5): a departing track of a CLAIMED member is taken by the tail from that "
              "member (by member and entry); no member is cancelled");
        CHECK(o.first[0] >= 0 && !o.lostAfterHeard[0] && o.stayDark == 0 && o.resetsP[0] == 0,
              "QBX-501 (5): ...the first arrival goes on and is heard; Stay never dark");
        CHECK(o.pumpWhileJoined[1] == 0 && o.resetsP[1] == 0 && o.workerAfterTail[1] == 0,
              "QBX-501 (5): ...and the pump never renders the departing member's processor, nor "
              "the worker once the tail has");
    }
    {
        // (8) the same disarm while B's member is still PENDING (in the
        // slot, the worker inside A's chase): the tail waits for it as for a
        // running one - handed over at once, the worker would claim and
        // render B beside the tail.
        const Outcome o = run(8);
        show("(8) disarm a pending member's track", o);
        CHECK(o.claimsAtDisarm == 1,
              "QBX-501 (8): the departing track's member was still PENDING (unclaimed) through the "
              "disarm's adoption and the tail's hand-off");
        printf("  (8) worker renders of B after the tail rendered it: %lld\n", (long long)o.workerAfterTail[1]);
        CHECK(o.workerAfterTail[1] == 0,
              "QBX-501 (8): NEVER TWO RENDERERS - the worker renders the departing track no more once "
              "the tail has (a Pending member is waited for, never handed over before it ran)");
        CHECK(o.tailJoins == 1 && o.cancels == 0 && o.lateHandOvers == 0,
              "QBX-501 (8): a departing track of a PENDING member is taken by the tail from that "
              "member and played from its buffer: never handed over before the member runs");
        CHECK(o.first[0] >= 0 && !o.lostAfterHeard[0] && o.stayDark == 0 && o.resetsP[0] == 0 &&
              o.resetsP[1] == 0,
              "QBX-501 (8): ...the first arrival goes on and is heard; Stay never dark; the pump "
              "chases neither");
    }
    {
        const Outcome o = run(6);
        show("(6) hand-in after Complete", o);
        common("(6)", o, 4 | 2);
        CHECK(o.letGo,
              "QBX-501 (6): the worker had let the Complete job go before the arrival");
        CHECK(o.armB >= 0 && o.handIns == 1 && o.jobs == 1 && o.claims == 2,
              "QBX-501 (6): an arrival while the job is Complete and not handed back is handed in, "
              "the job RE-POSTED, and the member claimed");
        // QBX-506: A is alone in its job while it chases, and B comes after
        // A is Complete - neither ever waits for the other: whatever is late
        // is a RESOURCE miss (its own chase), never a capacity one.
        showMiss("(6)", o);
        CHECK(o.capMiss == 0 && o.resMiss > 0,
              "QBX-506 (6): a member late with no other member run meanwhile is a RESOURCE miss, "
              "never a capacity miss");
    }
    {
        const Outcome o = run(7);
        show("(7) take-over", o);
        common("(7)", o, 4 | 2);
        CHECK(o.wakeBlocked == 0 && o.pumpLocksOnA == 0,
              "QBX-501 (7): the pump's wake is never blocked during the take-over, and it asks no "
              "lock of the taken-over processor (no isGenerator(), channelCount(), "
              "forgetContinuity(), fade-out render)");
        CHECK(o.takeOvers >= 1 && o.jobs == 2 && o.handIns == 0,
              "QBX-501 (7): the arrival while the cancelled member's worker is inside its last "
              "block is a NEW job that takes the cancelled member's track over");
        CHECK(o.startForgets == 1 && o.aResetsAfter == 2 && o.resetsP[0] == 0,
              "QBX-501 (7): the taken-over processor is forgotten by the worker at the new "
              "member's first step and reset there exactly once (its first chase, then that one), "
              "never on the pump");
        CHECK(o.stayDark <= 2 * (std::int64_t)BLOCK && o.pumpWhileJoined[0] == 0,
              "QBX-501 (7): the pump renders none of it while a member holds it, and Stay is "
              "dark at most the seek's own blocks");
    }
    twPluginSlotProcessor::setObserverForTest(nullptr, nullptr);
}

// QBX-503 (plan 61 M4b, A5 `rechase-shrink-skipped-material-kept`; playback
// inv. 36 (b) as amended): A SHRINK'S SKIPPED RANGE KEEPS ITS MATERIAL. The
// join worker re-chases a generator at lag 4800; the plan SHRINKS it by S =
// 2400 (the material jumps forward over S frames), then, 4 blocks later
// (inside 1 s), GROWS it to 9600 - by more than S - so the job replays the
// difference from the generator's history, reaching back into the range the
// shrink skipped. Driven straight on twLiveJoin (memberStep(), on a thread
// marked live, no pump), against a REFERENCE slot of the same generator
// rendered continuously by material position.
//   (A) the shrink 8 blocks after the chase (on main the skipped ring indices
//       were never written: zeros) and (A2) 60 blocks after it, past the 1 s
//       history (on main: the material of one ring length earlier). The
//       job's output equals the reference frame for frame (the grow's seam
//       crossfade computed as the job computes it), the replay of the skipped
//       range included; no frame stale; missingFrames() 0.
//   (B) a generator whose state depends on its process() calls (a level
//       step per call, kept: a block-size-dependent plugin), shrink only:
//       the job's output after the shrink equals TODAY's run - the reference
//       slot driven through the live catch-up (catchUpLive(), output
//       discarded) - frame for frame, because the skipped range is rendered
//       in the slot's own chunks, the catch-up's calls.
//   (C) BEYOND THE BOUND (catchUpLive()'s test declines: the slot's run was
//       forgotten just before the shrink's block): today's path - the history
//       starts again at the new material (the grow's replay below it is
//       MISSING, counted), and the slot's own rule repositions the generator
//       there, not at the old material.
// ==================================================================
static void runQbx503(tw303aEnvironment &env)
{
    printf("\n=== QBX-503: a shrink's skipped range keeps its material ===\n");
    const length_t BLOCK = 1024;
    const int      rate  = (int)env.getSRate();
    const std::uint32_t L0 = 4800, S = 2400, LG = 9600;

    // A generator whose output is a function of its MATERIAL position (and,
    // with `mark`, of how many process() calls it has had: a plugin whose
    // state depends on its block sizes), 0 while no note.
    struct MatGen : CountingGen {
        bool mark = false;
        std::int64_t ncalls = 0;
        std::vector<std::int64_t> *calls = nullptr;   // each call's first material frame
        using CountingGen::process;
        void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                     const audio::twEventList &ev, audio::twEventOut &eo,
                     const audio::twProcessContext &ctx) override
        {
            CountingGen::process(in, ob, n, ev, eo, ctx);
            ++ncalls;
            if (calls) calls->push_back((std::int64_t)ctx.position);
            float *const *out = ob ? ob[0] : nullptr;
            if (!out || !ctx.has(audio::twCtxPosition)) return;
            for (int c = 0; c < 2; ++c)
                if (out[c])
                    for (std::uint32_t i = 0; i < n; ++i)
                        if (out[c][i] > 0.1f)
                            out[c][i] = 0.25f + 1e-6f * (float)( ( ctx.position + (std::int64_t)i ) % 100000 ) +
                                        ( mark ? 1e-3f * (float)( ncalls % 8 ) : 0.0f );
        }
    };
    struct Slot {
        std::shared_ptr<twPluginSlotProcessor> proc;
        MatGen *gen = nullptr;
    };
    auto makeSlot = [&](bool mark, std::vector<std::int64_t> *calls) {
        Slot s;
        MatGen **g = new MatGen *(nullptr);
        s.proc = std::make_shared<twPluginSlotProcessor>(
            env, [g, mark, calls]() -> std::unique_ptr<twPlugin> {
                MatGen *m = new MatGen(); m->mark = mark; m->calls = calls; *g = m;
                return std::unique_ptr<twPlugin>(m);
            },
            twPluginIoLayout{ 0, 2 });
        s.proc->setChannelCount(2);
        s.gen = *g;
        delete g;
        s.proc->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
        s.proc->setLiveOwned(true);
        return s;
    };

    struct Outcome {
        std::int64_t  compared = 0, mismatched = 0, firstBad = -1, replayed = 0, replayBad = 0;
        float         maxDiff = 0.0f, badGot = 0.0f, badWant = 0.0f;
        std::uint64_t missing = 0, held = 0, regrows = 0;
        int           resets = -1;
        // (C): after the forget, a render call starting at the new material
        // (the block, after the reposition's pre-roll) and none at the old.
        bool          callAtNeed = false, callAtOld = false;
        std::int64_t  needAtShrink = -1, matAtShrink = -1;
        bool          ran = false;
    };
    // `mode`: 0 (A), 1 (A2), 2 (B), 3 (C).
    auto run = [&](int mode) {
        Outcome o;
        std::thread th([&] {
            twRtThreadGuard::markLiveThread();
            const bool mark = mode == 2;
            std::vector<std::int64_t> calls;
            Slot gen = makeSlot(mark, mode == 3 ? &calls : nullptr);
            Slot ref = makeSlot(mark, nullptr);
            auto planp = std::make_shared<twLivePlan>();
            twLivePlan &plan = *planp;
            plan.blockFrames = BLOCK;
            plan.sampleRate  = rate;
            plan.transport.playing = true;
            twLiveTrackPlan t;
            t.name = "gen"; t.channels = 2; t.parent = 1;
            t.inserts.push_back(gen.proc);
            t.insertLin.push_back(L0);
            plan.tracks.push_back(t);
            twLiveTrackPlan out;
            out.name = "out"; out.channels = 2; out.liveChildren.push_back(0);
            plan.tracks.push_back(out);
            plan.outputTrack = 1;
            if (!plan.finalize()) return;
            const std::uint32_t fade = plan.fadeFrames;
            const std::int64_t pos0 = 480000;
            auto pumpRsp = std::make_unique<twLiveRenderState>();
            const twLiveRenderState &pumpRs = *pumpRsp;
            twLiveJoin::Rechase r;
            r.proc = gen.proc; r.lag = L0; r.channels = 2; r.track = 0; r.slot = 0;
            std::vector<twLiveJoin::Rechase> rv{ r };
            auto jp = std::make_unique<twLiveJoin>(plan, std::vector<char>(2, 0), std::vector<int>{}, pos0, pos0,
                                                   pumpRs, nullptr, nullptr, nullptr, nullptr, std::move(rv));
            twLiveJoin &j = *jp;
            const int shrinkBlk = mode == 1 ? 60 : 8;
            const int growBlk   = mode == 2 ? -1 : shrinkBlk + 4;
            const int blocks    = shrinkBlk + 4 + 24;
            const std::int64_t s = pos0 + (std::int64_t)shrinkBlk * BLOCK;
            const std::int64_t g = growBlk >= 0 ? pos0 + (std::int64_t)growBlk * BLOCK : -1;
            // THE JOB, block by block; its output read back below its frontier.
            std::vector<float> got((std::size_t)blocks * BLOCK * 2, 0.0f);
            std::vector<float> blk((std::size_t)BLOCK * 2, 0.0f);
            for (int b = 0; b < blocks; ++b) {
                const std::int64_t p = pos0 + (std::int64_t)b * BLOCK;
                if (b == shrinkBlk) {
                    if (mode == 3) { gen.proc->forgetContinuity(); calls.clear(); }
                    j.retargetRechase(0, L0 - S);
                }
                if (b == growBlk) j.retargetRechase(0, LG);
                j.setPumpAt(p);
                bool nap = false;
                if (!j.memberStep(plan, nap) || nap) return;
                if (!j.copyRechase(0, p, BLOCK, blk.data(), (std::size_t)BLOCK, /*running=*/true)) return;
                for (int c = 0; c < 2; ++c)
                    std::copy(blk.begin() + (std::ptrdiff_t)c * BLOCK, blk.begin() + (std::ptrdiff_t)( c + 1 ) * BLOCK,
                              got.begin() + (std::ptrdiff_t)c * blocks * BLOCK + (std::ptrdiff_t)b * BLOCK);
                if (mode == 3 && b == shrinkBlk)
                    for (std::int64_t at : calls) {
                        if (at == s - (std::int64_t)( L0 - S )) o.callAtNeed = true;
                        if (at == s - (std::int64_t)L0) o.callAtOld = true;
                    }
            }
            o.missing = j.missingFrames();
            o.held    = j.heldFrames();
            o.regrows = j.regrows();
            o.resets  = gen.gen ? gen.gen->resets() : -1;
            o.needAtShrink = s - (std::int64_t)( L0 - S );
            o.matAtShrink  = s - (std::int64_t)L0;
            // THE REFERENCE. (A)/(A2)/(C): the same generator rendered once,
            // continuously, over every material position the job reads, by
            // material (a block at a time). (B): TODAY's run of the job's
            // generator - blocks at lag 4800, the live catch-up over the
            // skipped range (output discarded), blocks at lag 2400.
            const std::int64_t m0 = pos0 - (std::int64_t)LG;
            const std::int64_t m1 = pos0 + (std::int64_t)blocks * BLOCK;
            std::vector<float> rf((std::size_t)( m1 - m0 ) * 2, 0.0f);   // by material, (B): by position
            std::vector<float> a((std::size_t)BLOCK), bb((std::size_t)BLOCK);
            float *outs[2] = { a.data(), bb.data() };
            auto keep = [&](std::int64_t at, length_t n) {
                for (length_t i = 0; i < n && at + (std::int64_t)i < m1; ++i) {
                    rf[(std::size_t)( at - m0 + i )] = a[(std::size_t)i];
                    rf[(std::size_t)( m1 - m0 ) + (std::size_t)( at - m0 + i )] = bb[(std::size_t)i];
                }
            };
            if (mode != 2) {
                for (std::int64_t m = m0; m < m1; m += BLOCK) {
                    std::fill(a.begin(), a.end(), 0.0f); std::fill(bb.begin(), bb.end(), 0.0f);
                    ref.proc->render(nullptr, outs, BLOCK, m, true, rate);
                    keep(m, BLOCK);
                }
            } else {
                for (std::int64_t p = pos0; p < m1; p += BLOCK) {
                    const std::uint32_t lag = p < s ? L0 : L0 - S;
                    if (p == s) (void)ref.proc->catchUpLive(p, rate, lag, S);
                    std::fill(a.begin(), a.end(), 0.0f); std::fill(bb.begin(), bb.end(), 0.0f);
                    ref.proc->render(nullptr, outs, BLOCK, p, true, rate, nullptr, nullptr, 0, nullptr, 0, lag);
                    keep(p, BLOCK);
                }
            }
            auto refAt = [&](int c, std::int64_t at) -> float {
                if (at < m0 || at >= m1) return -1.0f;
                return rf[(std::size_t)c * (std::size_t)( m1 - m0 ) + (std::size_t)( at - m0 )];
            };
            // Compare. The job's frame at position p plays material p - lag(p);
            // inside the grow's seam the job crossfades the old run's
            // continuation (p - 2400) into the new (p - 9600), as computed here.
            const std::int64_t from = mode == 2 ? s : pos0 + 4 * (std::int64_t)BLOCK;   // past the chase's start
            for (int b = 0; b < blocks; ++b)
                for (length_t i = 0; i < BLOCK; ++i) {
                    const std::int64_t p = pos0 + (std::int64_t)b * BLOCK + (std::int64_t)i;
                    if (p < from) continue;
                    if (mode == 3 && p >= g) continue;   // (C) is judged by its counts
                    for (int c = 0; c < 2; ++c) {
                        const float v = got[(std::size_t)c * (std::size_t)blocks * BLOCK + (std::size_t)( p - pos0 )];
                        float want;
                        if (mode == 2) want = refAt(c, p);
                        else {
                            const std::uint32_t lag = p < s ? L0 : ( g < 0 || p < g ) ? L0 - S : LG;
                            want = refAt(c, p - (std::int64_t)lag);
                            if (g >= 0 && p >= g && p < g + (std::int64_t)fade) {
                                const float gg = (float)( p - g ) / (float)fade;
                                want = refAt(c, p - (std::int64_t)( L0 - S )) * ( 1.0f - gg ) + want * gg;
                            }
                        }
                        ++o.compared;
                        const std::int64_t mat = p - (std::int64_t)LG;
                        const bool replay = g >= 0 && p >= g + (std::int64_t)fade && mat >= s - (std::int64_t)L0 &&
                                            mat < s - (std::int64_t)( L0 - S );
                        if (replay && c == 0) ++o.replayed;
                        const float d = std::fabs(v - want);
                        o.maxDiff = std::max(o.maxDiff, d);
                        if (d != 0.0f) {
                            ++o.mismatched;
                            if (replay && c == 0) ++o.replayBad;
                            if (o.firstBad < 0) { o.firstBad = p - pos0; o.badGot = v; o.badWant = want; }
                        }
                    }
                }
            o.ran = true;
        });
        th.join();
        return o;
    };
    const char *names[4] = { "(A) shrink 8 blocks after the chase, then grow", "(A2) shrink 60 blocks after the chase (past the 1 s history), then grow",
                             "(B) a call-dependent generator, shrink only: its run against today's",
                             "(C) beyond the bound: the slot's run forgotten before the shrink" };
    for (int m = 0; m < 4; ++m) {
        const Outcome o = run(m);
        printf("  %s: ran=%d compared=%lld mismatched=%lld (first at %lld: %.7f, want %.7f) maxDiff=%.3g "
               "replayed=%lld replayBad=%lld missing=%llu held=%llu regrows=%llu resets=%d "
               "callAtNeed=%d callAtOld=%d (need0 %lld, old material %lld)\n",
               names[m], (int)o.ran, (long long)o.compared, (long long)o.mismatched, (long long)o.firstBad,
               o.badGot, o.badWant, (double)o.maxDiff, (long long)o.replayed, (long long)o.replayBad,
               (unsigned long long)o.missing, (unsigned long long)o.held, (unsigned long long)o.regrows,
               o.resets, (int)o.callAtNeed, (int)o.callAtOld, (long long)o.needAtShrink, (long long)o.matAtShrink);
        CHECK(o.ran && o.compared > 0, "QBX-503: the case ran (every block stepped and read back)");
        if (m <= 1) {
            CHECK(o.replayed == (std::int64_t)S && o.regrows == 1 && o.held > 0,
                  "QBX-503 (A): the grow replays the whole range the shrink skipped");
            CHECK(o.mismatched == 0 && o.replayBad == 0,
                  "QBX-503 (A): the job plays the REAL material, frame for frame against a reference "
                  "render - the skipped range's replay included (no stale frame, no hole)");
            CHECK(o.missing == 0, "QBX-503 (A): nothing is missing (no added missingFrames)");
            CHECK(o.resets == 1, "QBX-503 (A): the generator is chased once, by the job");
        } else if (m == 2) {
            CHECK(o.mismatched == 0,
                  "QBX-503 (B): after the shrink the generator's run is TODAY's (the live catch-up's "
                  "calls), frame for frame, for a generator that depends on its block sizes");
        } else {
            const std::uint64_t below = (std::uint64_t)( o.needAtShrink - ( (std::int64_t)( 8 + 4 ) * BLOCK + 480000 - (std::int64_t)LG ) );
            CHECK(o.callAtNeed && !o.callAtOld && o.resets == 2,
                  "QBX-503 (C): beyond the bound the slot's own rule repositions the generator at the "
                  "NEW material (no render through the skipped range)");
            CHECK(o.missing == below,
                  "QBX-503 (C): beyond the bound the history starts again at the new material: the "
                  "grow's replay below it is MISSING, every frame counted");
            CHECK(o.mismatched == 0, "QBX-503 (C): before the grow, the real material");
        }
    }
}

// ==================================================================
// QBX-535 (playback inv. 36 (b) as amended): A SHRINK'S SKIPPED RANGE DOES NOT
// CONSUME THE LIVE SOURCE. The join worker re-chases a generator at lag 4800
// (driven straight on twLiveJoin, as QBX-503's case); at the block where the
// plan SHRINKS it by S = 2400 the performer's note-on is already in the live
// source's ring, MAPPED BEFORE that block's material: (0) before even the old
// material (the run's frontier), (1) inside the skipped range itself. The
// live source is the real twLiveEventSource (its own sink, a clock that maps
// the byte's host time straight to that frame). Since QBX-503 the worker
// renders the skipped range with its output kept; without the live source
// held back, that render collected it and the note sounded from inside the
// skipped range, nobody hearing its attack. Its placement must be the one it
// had before QBX-503, when the range was the live catch-up's (which never
// collects the live source): clamped to the block's first frame. The
// REFERENCE is that path, run on a second slot: blocks at 4800, the note
// pushed, catchUpLive() over the skipped range, blocks at 2400 - and the
// job's output equals it frame for frame, its onset at the block's first
// frame with the voice's first sample. VoiceGen's output is the voice's AGE,
// so an attack one frame elsewhere is a different sample.
// ==================================================================
static void runQbx535(tw303aEnvironment &env)
{
    printf("\n=== QBX-535: a shrink's skipped range does not consume the live source ===\n");
    const length_t BLOCK = 1024;
    const int      rate  = (int)env.getSRate();
    const std::uint32_t L0 = 4800, S = 2400;

    // Host time IS the frame (the byte "was pressed" at that frame).
    struct FrameClock : audio::twLiveFrameClock {
        offset_t frameForHostTime(std::int64_t hostNs, offset_t, length_t) const override
        { return (offset_t)hostNs; }
    };
    struct Slot {
        std::shared_ptr<twPluginSlotProcessor>  proc;
        std::unique_ptr<audio::MidiInFanout::Sink> sink;
        std::shared_ptr<audio::twLiveEventSource> live;
        void press(std::int64_t frame)
        {
            const std::uint8_t on[3] = { 0x90, 60, 100 };
            sink->ring.push(on, 3, frame);
        }
    };
    auto makeSlot = [&]() {
        Slot s;
        s.proc = std::make_shared<twPluginSlotProcessor>(
            env, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>(new VoiceGen()); },
            twPluginIoLayout{ 0, 2 });
        s.proc->setChannelCount(2);
        s.sink = std::make_unique<audio::MidiInFanout::Sink>();
        s.sink->active.store(true);
        s.live = std::make_shared<audio::twLiveEventSource>(s.sink.get(), rate);
        s.live->setClock(std::make_shared<FrameClock>());
        s.live->setLatencyFrames(0);
        s.proc->setLiveOwned(true);
        s.proc->setLiveEventSource(s.live);
        return s;
    };

    struct Outcome {
        bool ran = false;
        std::int64_t compared = 0, mismatched = 0, firstBad = -1, onset = -1, refOnset = -1;
        float badGot = 0.0f, badWant = 0.0f, atOnset = 0.0f;
        std::uint64_t emitted = 0, clamped = 0;
        std::int64_t block = 0, pressAt = 0;
    };
    // `mode` 0: mapped before the old material; 1: inside the skipped range.
    auto run = [&](int mode) {
        Outcome o;
        std::thread th([&] {
            twRtThreadGuard::markLiveThread();
            Slot gen = makeSlot();
            Slot ref = makeSlot();
            auto planp = std::make_shared<twLivePlan>();
            twLivePlan &plan = *planp;
            plan.blockFrames = BLOCK;
            plan.sampleRate  = rate;
            plan.transport.playing = true;
            twLiveTrackPlan t;
            t.name = "gen"; t.channels = 2; t.parent = 1;
            t.inserts.push_back(gen.proc);
            t.insertLin.push_back(L0);
            plan.tracks.push_back(t);
            twLiveTrackPlan out;
            out.name = "out"; out.channels = 2; out.liveChildren.push_back(0);
            plan.tracks.push_back(out);
            plan.outputTrack = 1;
            if (!plan.finalize()) return;
            const std::int64_t pos0 = 480000;
            auto pumpRsp = std::make_unique<twLiveRenderState>();
            twLiveJoin::Rechase r;
            r.proc = gen.proc; r.lag = L0; r.channels = 2; r.track = 0; r.slot = 0;
            std::vector<twLiveJoin::Rechase> rv{ r };
            auto jp = std::make_unique<twLiveJoin>(plan, std::vector<char>(2, 0), std::vector<int>{}, pos0, pos0,
                                                   *pumpRsp, nullptr, nullptr, nullptr, nullptr, std::move(rv));
            twLiveJoin &j = *jp;
            const int shrinkBlk = 8, blocks = shrinkBlk + 8;
            const std::int64_t s = pos0 + (std::int64_t)shrinkBlk * BLOCK;
            // The run's frontier at the shrink is s - L0; the block's
            // material is s - (L0 - S).
            const std::int64_t press = mode == 0 ? s - (std::int64_t)L0 - 1000
                                                 : s - (std::int64_t)L0 + 1000;
            o.block = s; o.pressAt = press;
            std::vector<float> got((std::size_t)blocks * BLOCK, 0.0f);
            std::vector<float> blk((std::size_t)BLOCK * 2, 0.0f);
            for (int b = 0; b < blocks; ++b) {
                const std::int64_t p = pos0 + (std::int64_t)b * BLOCK;
                if (b == shrinkBlk) {
                    gen.press(press);
                    j.retargetRechase(0, L0 - S);
                }
                j.setPumpAt(p);
                bool nap = false;
                if (!j.memberStep(plan, nap) || nap) return;
                if (!j.copyRechase(0, p, BLOCK, blk.data(), (std::size_t)BLOCK, /*running=*/true)) return;
                std::copy(blk.begin(), blk.begin() + (std::ptrdiff_t)BLOCK,
                          got.begin() + (std::ptrdiff_t)b * BLOCK);
            }
            o.emitted = gen.live->eventsEmitted();
            o.clamped = gen.live->lateClamped();
            // THE REFERENCE: the placement before QBX-503 - the live
            // catch-up over the skipped range (no live collect), the block
            // collecting the note.
            std::vector<float> rf((std::size_t)blocks * BLOCK, 0.0f);
            std::vector<float> a((std::size_t)BLOCK), bb((std::size_t)BLOCK);
            float *outs[2] = { a.data(), bb.data() };
            for (int b = 0; b < blocks; ++b) {
                const std::int64_t p = pos0 + (std::int64_t)b * BLOCK;
                const std::uint32_t lag = p < s ? L0 : L0 - S;
                if (p == s) {
                    ref.press(press);
                    (void)ref.proc->catchUpLive(p, rate, lag, S);
                }
                std::fill(a.begin(), a.end(), 0.0f); std::fill(bb.begin(), bb.end(), 0.0f);
                ref.proc->render(nullptr, outs, BLOCK, p, true, rate, nullptr, nullptr, 0, nullptr, 0, lag);
                std::copy(a.begin(), a.end(), rf.begin() + (std::ptrdiff_t)b * BLOCK);
            }
            for (std::size_t i = 0; i < got.size(); ++i) {
                if (o.onset < 0 && got[i] != 0.0f) { o.onset = pos0 + (std::int64_t)i; o.atOnset = got[i]; }
                if (o.refOnset < 0 && rf[i] != 0.0f) o.refOnset = pos0 + (std::int64_t)i;
                ++o.compared;
                if (got[i] != rf[i]) {
                    ++o.mismatched;
                    if (o.firstBad < 0) { o.firstBad = pos0 + (std::int64_t)i; o.badGot = got[i]; o.badWant = rf[i]; }
                }
            }
            o.ran = true;
        });
        th.join();
        return o;
    };
    const char *names[2] = { "(0) note mapped before the old material", "(1) note mapped inside the skipped range" };
    for (int m = 0; m < 2; ++m) {
        const Outcome o = run(m);
        printf("  %s: ran=%d block=%lld press=%lld onset=%lld (ref %lld) at onset %.6f compared=%lld "
               "mismatched=%lld (first at %lld: %.6f, want %.6f) emitted=%llu clamped=%llu\n",
               names[m], (int)o.ran, (long long)o.block, (long long)o.pressAt, (long long)o.onset,
               (long long)o.refOnset, o.atOnset, (long long)o.compared, (long long)o.mismatched,
               (long long)o.firstBad, o.badGot, o.badWant, (unsigned long long)o.emitted,
               (unsigned long long)o.clamped);
        CHECK(o.ran && o.compared > 0 && o.emitted == 1, "QBX-535: the case ran, the note-on emitted once");
        CHECK(o.refOnset == o.block,
              "QBX-535: (reference) before QBX-503 the note's onset was the shrink block's first frame");
        CHECK(o.onset == o.block && o.atOnset == VoiceGen::voiceAt(0) && o.clamped == 1,
              "QBX-535: the onset is the shrink block's first frame, its first sample the attack "
              "(clamped there, not sounded in the skipped range)");
        CHECK(o.mismatched == 0,
              "QBX-535: the job's output equals the pre-QBX-503 placement frame for frame");
    }
}

// ==================================================================
// QBX-504 (plan 61 M5, §3.2; playback invs. 44-46, 36 (b)): THE GENERATOR'S
// HISTORY IS ITS OWN-OUTPUT RECORD. The join worker re-chases a generator at
// lag 4800 (driven straight on twLiveJoin, as QBX-503's case), and the case
// reads the job's MATERIAL record of it (twLiveJoin::historyForTest()):
//   (F) FLOOR AND FRONTIER: the record is in the material domain; after the
//       chase its floor is the chase's material and its frontier the
//       material the run has reached; a read one frame below the floor and a
//       read at the frontier are both MISSING, the frames between them are
//       present and are the generator's real material (a reference render);
//       past the ring's length the floor follows the frontier by exactly the
//       capacity (at least kHistorySeconds).
//   (G) A GROW READS THE HISTORY ONCE: a grow of D = 4800 plays the frames
//       from the history exactly once - heldFrames() is D plus the seam's
//       crossfade, which the old run renders ahead - with nothing missing.
//   (W) NOTHING IS WRITTEN TWICE: over a chase, a shrink (whose skipped range
//       is brought forward into the record, QBX-503) and a grow, the floor
//       and the frontier never move back, and the frames ever written equal
//       the frontier minus the chase's material: every index once.
// ==================================================================
static void runQbx504(tw303aEnvironment &env)
{
    printf("\n=== QBX-504: the generator history is its own-output record ===\n");
    const length_t BLOCK = 1024;
    const int      rate  = (int)env.getSRate();
    const std::uint32_t L0 = 4800, S = 2400, LG = 9600;

    struct MatGen : CountingGen {
        using CountingGen::process;
        void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                     const audio::twEventList &ev, audio::twEventOut &eo,
                     const audio::twProcessContext &ctx) override
        {
            CountingGen::process(in, ob, n, ev, eo, ctx);
            float *const *out = ob ? ob[0] : nullptr;
            if (!out || !ctx.has(audio::twCtxPosition)) return;
            for (int c = 0; c < 2; ++c)
                if (out[c])
                    for (std::uint32_t i = 0; i < n; ++i)
                        if (out[c][i] > 0.1f)
                            out[c][i] = 0.25f + 1e-6f * (float)( ( ctx.position + (std::int64_t)i ) % 100000 ) +
                                        0.01f * (float)c;
        }
    };
    auto makeSlot = [&]() {
        auto p = std::make_shared<twPluginSlotProcessor>(
            env, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>(new MatGen()); },
            twPluginIoLayout{ 0, 2 });
        p->setChannelCount(2);
        p->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
        p->setLiveOwned(true);
        return p;
    };

    struct Outcome {
        bool ran = false, material = false;
        std::int64_t floor0 = 0, front0 = 0, wantFloor0 = 0, wantFront0 = 0;
        length_t belowMissing = 0, atMissing = 0, insideMissing = 1;
        std::int64_t inside = 0, insideBad = 0;
        std::int64_t capacity = 0, longFloorLag = -1;
        std::uint64_t held = 0, missing = 0, regrows = 0;
        std::uint32_t fade = 0;
        bool monotone = true, writtenOnce = true;
        std::int64_t start = 0, lastFront = 0;
        std::uint64_t written = 0;
    };
    // `mode`: 0 (F) chase and run; 1 (G)/(W) chase, shrink, grow.
    auto run = [&](int mode) {
        Outcome o;
        std::thread th([&] {
            twRtThreadGuard::markLiveThread();
            auto gen = makeSlot();
            auto ref = makeSlot();
            auto planp = std::make_shared<twLivePlan>();
            twLivePlan &plan = *planp;
            plan.blockFrames = BLOCK;
            plan.sampleRate  = rate;
            plan.transport.playing = true;
            twLiveTrackPlan t;
            t.name = "gen"; t.channels = 2; t.parent = 1;
            t.inserts.push_back(gen);
            t.insertLin.push_back(L0);
            plan.tracks.push_back(t);
            twLiveTrackPlan out;
            out.name = "out"; out.channels = 2; out.liveChildren.push_back(0);
            plan.tracks.push_back(out);
            plan.outputTrack = 1;
            if (!plan.finalize()) return;
            o.fade = plan.fadeFrames;
            const std::int64_t pos0 = 480000;
            auto pumpRsp = std::make_unique<twLiveRenderState>();
            twLiveJoin::Rechase r;
            r.proc = gen; r.lag = L0; r.channels = 2; r.track = 0; r.slot = 0;
            std::vector<twLiveJoin::Rechase> rv{ r };
            auto jp = std::make_unique<twLiveJoin>(plan, std::vector<char>(2, 0), std::vector<int>{}, pos0, pos0,
                                                   *pumpRsp, nullptr, nullptr, nullptr, nullptr, std::move(rv));
            twLiveJoin &j = *jp;
            const twLiveOutputRecord *h = j.historyForTest(0);
            if (!h || j.generators() != 1) return;
            o.material = h->domain == twLiveOutputRecord::Domain::Material && h->channels == 2;
            o.capacity = (std::int64_t)h->cap;
            const int shrinkBlk = 8, growBlk = 12;
            const int blocks = mode == 0 ? 8 : growBlk + 24;
            std::vector<float> blk((std::size_t)BLOCK * 2, 0.0f);
            std::int64_t lastFloor = std::numeric_limits<std::int64_t>::min();
            for (int b = 0; b < blocks; ++b) {
                const std::int64_t p = pos0 + (std::int64_t)b * BLOCK;
                if (mode == 1 && b == shrinkBlk) j.retargetRechase(0, L0 - S);
                if (mode == 1 && b == growBlk) j.retargetRechase(0, LG);
                j.setPumpAt(p);
                bool nap = false;
                if (!j.memberStep(plan, nap) || nap) return;
                if (!j.copyRechase(0, p, BLOCK, blk.data(), (std::size_t)BLOCK, /*running=*/true)) return;
                if (b == 0) o.start = (std::int64_t)h->floor;
                if ((std::int64_t)h->frontier < o.lastFront || (std::int64_t)h->floor < lastFloor)
                    o.monotone = false;
                o.lastFront = (std::int64_t)h->frontier;
                lastFloor   = (std::int64_t)h->floor;
                // Every index once: the frames written are the frontier's
                // advance since the chase (no restart, no rewrite).
                if (j.historyWrittenForTest(0) != (std::uint64_t)( (std::int64_t)h->frontier - o.start ))
                    o.writtenOnce = false;
            }
            o.written = j.historyWrittenForTest(0);
            o.held    = j.heldFrames();
            o.missing = j.missingFrames();
            o.regrows = j.regrows();
            o.floor0  = (std::int64_t)h->floor;
            o.front0  = (std::int64_t)h->frontier;
            o.wantFloor0 = pos0 - (std::int64_t)L0;
            o.wantFront0 = pos0 + (std::int64_t)blocks * BLOCK - (std::int64_t)L0;
            if (mode == 0) {
                // The material read of the record itself.
                std::vector<float> a((std::size_t)( o.front0 - o.floor0 ) + 1), bb(a.size());
                float *d[2] = { a.data(), bb.data() };
                o.belowMissing  = h->readMaterial(o.floor0 - 1, 1, d, 2);
                o.atMissing     = h->readMaterial(o.front0, 1, d, 2);
                o.insideMissing = h->readMaterial(o.floor0, (length_t)( o.front0 - o.floor0 ), d, 2);
                // Against the reference: the same generator by material.
                std::vector<float> ra((std::size_t)BLOCK), rb((std::size_t)BLOCK);
                float *ro[2] = { ra.data(), rb.data() };
                for (std::int64_t m = o.floor0; m < o.front0; m += BLOCK) {
                    const length_t k = (length_t)std::min<std::int64_t>(BLOCK, o.front0 - m);
                    std::fill(ra.begin(), ra.end(), 0.0f); std::fill(rb.begin(), rb.end(), 0.0f);
                    ref->render(nullptr, ro, k, m, true, rate);
                    for (length_t i = 0; i < k; ++i) {
                        ++o.inside;
                        if (a[(std::size_t)( m - o.floor0 + i )] != ra[(std::size_t)i] ||
                            bb[(std::size_t)( m - o.floor0 + i )] != rb[(std::size_t)i])
                            ++o.insideBad;
                    }
                }
                // Past the ring's length: the floor trails the frontier by cap.
                for (int b = blocks; b < blocks + (int)( o.capacity / BLOCK ) + 8; ++b) {
                    const std::int64_t p = pos0 + (std::int64_t)b * BLOCK;
                    j.setPumpAt(p);
                    bool nap = false;
                    if (!j.memberStep(plan, nap) || nap) return;
                }
                o.longFloorLag = (std::int64_t)( h->frontier - h->floor );
            }
            o.ran = true;
        });
        th.join();
        return o;
    };

    const Outcome f = run(0);
    printf("  (F) ran=%d material=%d floor=%lld (want %lld) frontier=%lld (want %lld) below=%lld at=%lld "
           "insideMissing=%lld inside=%lld insideBad=%lld cap=%lld long floor lag=%lld\n",
           (int)f.ran, (int)f.material, (long long)f.floor0, (long long)f.wantFloor0, (long long)f.front0,
           (long long)f.wantFront0, (long long)f.belowMissing, (long long)f.atMissing,
           (long long)f.insideMissing, (long long)f.inside, (long long)f.insideBad, (long long)f.capacity,
           (long long)f.longFloorLag);
    CHECK(f.ran && f.material, "QBX-504 (F): the generator's history is a MATERIAL record of its channels");
    CHECK(f.floor0 == f.wantFloor0 && f.front0 == f.wantFront0,
          "QBX-504 (F): floor = the chase's material, frontier = the material the run has reached");
    CHECK(f.belowMissing == 1 && f.atMissing == 1,
          "QBX-504 (F): a read below the floor and a read at the frontier are MISSING");
    CHECK(f.insideMissing == 0 && f.inside > 0 && f.insideBad == 0,
          "QBX-504 (F): [floor, frontier) is present and is the generator's real material");
    CHECK(f.capacity >= (std::int64_t)rate * twLiveJoin::kHistorySeconds && f.longFloorLag == f.capacity,
          "QBX-504 (F): at least kHistorySeconds held; past the ring the floor trails the frontier by it");

    const Outcome g = run(1);
    printf("  (G)/(W) ran=%d held=%llu (D %u + fade %u) missing=%llu regrows=%llu monotone=%d writtenOnce=%d "
           "written=%llu frontier-start=%lld\n",
           (int)g.ran, (unsigned long long)g.held, (unsigned)( LG - ( L0 - S ) ), (unsigned)g.fade,
           (unsigned long long)g.missing, (unsigned long long)g.regrows, (int)g.monotone, (int)g.writtenOnce,
           (unsigned long long)g.written, (long long)( g.lastFront - g.start ));
    CHECK(g.ran && g.regrows == 1, "QBX-504 (G): the case ran, one grow taken");
    CHECK(g.fade <= (std::uint32_t)BLOCK && g.held == (std::uint64_t)( LG - ( L0 - S ) ) + g.fade && g.missing == 0,
          "QBX-504 (G): a grow plays its difference from the history ONCE (heldFrames = D + the seam), "
          "nothing missing");
    CHECK(g.monotone && g.writtenOnce && g.written == (std::uint64_t)( g.lastFront - g.start ),
          "QBX-504 (W): nothing is written twice - floor and frontier never move back, and the frames "
          "written are the frontier's advance (the shrink's bring-forward included)");
}

// QBX-505 (plan 61 M6; playback invs. 22, 29, 36, 44-46): THE RENDERED-AHEAD
// BUFFERS ARE RECORDS. A rendered-ahead record (a join root's, a re-chase's,
// the tail's) is written on one thread and read on another through the bounds
// its writer PUBLISHED, [lo, hi): (A) a read is exactly the frames written at
// those indices, across the ring's end; nothing at or past the published
// frontier, even when the record's own frontier is further on (the writer has
// not published it yet); nothing below the run's start or below hi - cap (a
// block the ring has lapped); `whole` gives all or nothing, the partial read
// the held prefix. (N) A new run (restartAt, a tail restart) holds nothing of
// the old one. (S) A null channel writes silence at its index. (C) THE
// RE-CHASE RECORD HOLDS THE ASSEMBLED BLOCK (plan 61 N3): a re-chased
// generator (QBX-504's fixture) whose lag grows - at the seam block the job's
// record holds the crossfade from the old run's continuation into the
// replayed history, made by the job (both runs read back from the
// generator's own history), and after the seam the replay alone; a reader
// that made the seam itself (the readers' fade state, sabotage A9's class)
// would find the record raw.
static void runQbx505(tw303aEnvironment &env)
{
    printf("\n=== QBX-505: the rendered-ahead buffers are records ===\n");
    constexpr length_t CAP = 1000;
    std::vector<float> st(2u * (std::size_t)CAP, -7.0f);
    twLiveOutputRecord r;
    r.domain = twLiveOutputRecord::Domain::Stream;
    r.channels = 2; r.cap = (std::size_t)CAP; r.buf = st.data();
    r.restartAt(4700);                       // a run from `want` = 4700
    std::vector<float> a(256), b(256);
    const float *src[2] = { a.data(), b.data() };
    offset_t at = 4700;
    for (int blk = 0; blk < 6; ++blk) {       // [4700, 6236): past the ring's end twice
        for (int i = 0; i < 256; ++i) {
            a[(std::size_t)i] = rampVal(at + i);
            b[(std::size_t)i] = -rampVal(at + i);
        }
        r.write(src, 2, 256);
        at += 256;
    }
    const offset_t lo = 4700, hi = 6236 - 256;   // the writer has published one block less
    std::vector<float> d(2u * 300u, 9.0f);
    auto exact = [&](offset_t idx, length_t n) {
        bool ok = true;
        for (length_t i = 0; i < n; ++i)
            ok = ok && d[(std::size_t)i] == rampVal(idx + i) && d[300u + (std::size_t)i] == -rampVal(idx + i);
        return ok;
    };
    // Held and published: [max(lo, hi - cap), hi) = [4980, 5980).
    const length_t k1 = r.readAhead(5700, 280, d.data(), 300, 2, lo, hi, true);
    const bool a1 = k1 == 280 && exact(5700, 280);                   // across the ring's end (6000 % 1000)
    const length_t k2 = r.readAhead(5900, 256, d.data(), 300, 2, lo, hi, true);   // ends past hi
    const length_t k3 = r.readAhead(5900, 256, d.data(), 300, 2, lo, hi, false);  // the held prefix
    const bool a3 = k3 == 80 && exact(5900, 80);
    const length_t k4 = r.readAhead(hi, 1, d.data(), 300, 2, lo, hi, false);       // AT the frontier seen
    // (written: the record's own frontier is a block further on, unpublished)
    const length_t k6 = r.readAhead(4979, 10, d.data(), 300, 2, lo, hi, false);    // lapped
    const length_t k7 = r.readAhead(4600, 10, d.data(), 300, 2, 4700, 4800, false);   // before the run
    const length_t h8 = r.heldAhead(4980, 2000, lo, hi);
    CHECK(a1 && k2 == 0 && a3 && k4 == 0 && k6 == 0 && k7 == 0 && h8 == 1000,
          "QBX-505 (A): a rendered-ahead read is the frames written at those indices (across the "
          "ring's end), and only below the PUBLISHED frontier: nothing at or past it, nothing lapped "
          "(below hi - cap), nothing before the run; whole = all or nothing, else the held prefix");
    // (N) a new run.
    r.restartAt(200);
    const length_t n1 = r.heldAhead(200, 10, 200, 200);
    const length_t n2 = r.readAhead(5900, 10, d.data(), 300, 2, 200, 200, false);
    // (S) a null channel writes silence.
    for (int i = 0; i < 256; ++i) a[(std::size_t)i] = rampVal(200 + i);
    const float *half[2] = { a.data(), nullptr };
    r.write(half, 2, 256);
    std::fill(d.begin(), d.end(), 9.0f);
    const length_t s1 = r.readAhead(200, 256, d.data(), 300, 2, 200, 456, true);
    bool silent = s1 == 256;
    for (int i = 0; i < 256; ++i)
        silent = silent && d[(std::size_t)i] == rampVal(200 + i) && d[300u + (std::size_t)i] == 0.0f;
    CHECK(n1 == 0 && n2 == 0 && silent,
          "QBX-505 (N)/(S): a new run holds nothing of the old one; a null channel writes silence at its index");

    // (C) the re-chase record across a grow's seam.
    const length_t BLOCK = 1024;
    const int      rate  = (int)env.getSRate();
    const std::uint32_t L0 = 4800, LG = 9600;
    struct MatGen : CountingGen {
        using CountingGen::process;
        void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                     const audio::twEventList &ev, audio::twEventOut &eo,
                     const audio::twProcessContext &ctx) override
        {
            CountingGen::process(in, ob, n, ev, eo, ctx);
            float *const *out = ob ? ob[0] : nullptr;
            if (!out || !ctx.has(audio::twCtxPosition)) return;
            for (int c = 0; c < 2; ++c)
                if (out[c])
                    for (std::uint32_t i = 0; i < n; ++i)
                        if (out[c][i] > 0.1f)
                            out[c][i] = 0.25f + 1e-6f * (float)( ( ctx.position + (std::int64_t)i ) % 100000 ) +
                                        0.01f * (float)c;
        }
    };
    bool ran = false, isStream = false;
    std::int64_t seamBad = -1, afterBad = -1, seamFrames = 0, oldDiffers = 0;
    std::uint32_t fade = 0;
    std::thread th([&] {
        twRtThreadGuard::markLiveThread();
        auto gen = std::make_shared<twPluginSlotProcessor>(
            env, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>(new MatGen()); },
            twPluginIoLayout{ 0, 2 });
        gen->setChannelCount(2);
        gen->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
        gen->setLiveOwned(true);
        auto planp = std::make_shared<twLivePlan>();
        twLivePlan &plan = *planp;
        plan.blockFrames = BLOCK;
        plan.sampleRate  = rate;
        plan.transport.playing = true;
        twLiveTrackPlan t;
        t.name = "gen"; t.channels = 2; t.parent = 1;
        t.inserts.push_back(gen);
        t.insertLin.push_back(L0);
        plan.tracks.push_back(t);
        twLiveTrackPlan out;
        out.name = "out"; out.channels = 2; out.liveChildren.push_back(0);
        plan.tracks.push_back(out);
        plan.outputTrack = 1;
        if (!plan.finalize()) return;
        fade = plan.fadeFrames;
        const std::int64_t pos0 = 480000;
        auto pumpRsp = std::make_unique<twLiveRenderState>();
        twLiveJoin::Rechase r;
        r.proc = gen; r.lag = L0; r.channels = 2; r.track = 0; r.slot = 0;
        std::vector<twLiveJoin::Rechase> rv{ r };
        twLiveJoin j(plan, std::vector<char>(2, 0), std::vector<int>{}, pos0, pos0, *pumpRsp,
                     nullptr, nullptr, nullptr, nullptr, std::move(rv));
        const twLiveOutputRecord *rec = j.rechaseRecord(0);
        const twLiveOutputRecord *h   = j.historyForTest(0);
        if (!rec || !h || fade == 0 || fade > (std::uint32_t)BLOCK) return;
        isStream = rec->domain == twLiveOutputRecord::Domain::Stream && rec->channels == 2;
        const int growBlk = 12;
        std::vector<float> blk((std::size_t)BLOCK * 2, 0.0f);
        std::vector<float> oa((std::size_t)BLOCK), ob2((std::size_t)BLOCK), na((std::size_t)BLOCK), nb((std::size_t)BLOCK);
        for (int b = 0; b <= growBlk + 1; ++b) {
            const std::int64_t p = pos0 + (std::int64_t)b * BLOCK;
            if (b == growBlk) j.retargetRechase(0, LG);
            j.setPumpAt(p);
            bool nap = false;
            if (!j.memberStep(plan, nap) || nap) return;
            if (b < growBlk) continue;
            if (rec->readAhead(p, BLOCK, blk.data(), (std::size_t)BLOCK, 2, j.want(), j.written(), true) != BLOCK)
                return;
            // The two runs the job crossfades, read back from the history.
            float *od[2] = { oa.data(), ob2.data() };
            float *nd[2] = { na.data(), nb.data() };
            h->readMaterial(p - (std::int64_t)L0, BLOCK, od, 2);
            h->readMaterial(p - (std::int64_t)LG, BLOCK, nd, 2);
            std::int64_t bad = 0;
            for (int c = 0; c < 2; ++c) {
                const float *o = c ? ob2.data() : oa.data();
                const float *nn = c ? nb.data() : na.data();
                for (length_t i = 0; i < BLOCK; ++i) {
                    float want = nn[(std::size_t)i];
                    if (b == growBlk && (std::uint32_t)i < fade) {
                        const float gg = (float)i / (float)fade;
                        want = o[(std::size_t)i] * ( 1.0f - gg ) + want * gg;
                        ++seamFrames;
                        if (o[(std::size_t)i] != nn[(std::size_t)i]) ++oldDiffers;
                    }
                    if (blk[(std::size_t)c * BLOCK + (std::size_t)i] != want) ++bad;
                }
            }
            if (b == growBlk) seamBad = bad; else afterBad = bad;
        }
        ran = true;
    });
    th.join();
    printf("  (C) ran=%d stream=%d fade=%u seam frames=%lld (old != new in %lld) seam bad=%lld after bad=%lld\n",
           (int)ran, (int)isStream, (unsigned)fade, (long long)seamFrames, (long long)oldDiffers,
           (long long)seamBad, (long long)afterBad);
    CHECK(ran && isStream && seamFrames > 0 && oldDiffers > 0 && seamBad == 0 && afterBad == 0,
          "QBX-505 (C): the re-chase's own STREAM record holds the ASSEMBLED block - the job's seam "
          "crossfade from the old run into the replay, then the replay alone (plan 61 N3)");
}

// QBX-498 (plan 61 M0): the live-lane interleaving sweep, live_sweep.cc.
int runLiveSweep(int argc, char **argv);

// ==================================================================
// QBX-544 (plan 61 §3.7, playback inv. 34 (5)): THE SEEK RUN'S NOT-READY
// CASES, FORCED. The pump, the ring and the RT's stream consumption are
// stepped as L1a T2s steps them (no sleep, no racing thread, except the one
// real wait case 4 needs for kSeekAdoptMaxMs); the RT's callback that adopts
// a ticketed seek is modelled as the sweep's seekback event models it: the
// jump (the clock stamped at the target), then twLiveMixRing::adoptSeek()
// (twSpeaker::adoptLiveSeek_()), then the pump's wake, then the live pull.
// The input is a STREAM source (isStream(), QBX-530's rewind() recorded)
// whose frames are a pure function of position (rampAt), so every frame the
// RT plays is either silent or provably the material of its own position.
//   (3) THE OLD QUEUE RUNS DRY BEFORE THE JUMP: the RT HOLDS the armed seek
//       run's entries (silence, kept, counted starved) until it adopts; the
//       gap is exactly the frames past the old queue's end, and from the jump
//       the seek run plays gapless from its target.
//   (4) THE RT NEVER ADOPTS: no wake before kSeekAdoptMaxMs gives up; the
//       first wake after it drops the seek run (seekRunsAbandoned) and
//       repositions at the real clock; from that callback on, gapless on the
//       old timeline, and the seek run's material is never played.
//   (5) A SECOND SEEK FIRST: a seek run is armed for each ticket, the first
//       one's entries dropped; an adoption of the first ticket switches
//       nothing (the run stays the old one, the second still armed) until
//       the second is adopted, gapless from its target. (5b) the RT adopts
//       the second ticket only.
//   (R) QBX-530 ACROSS A SEEK RUN (§3.7 "Limits"): the old run's unplayed
//       frames at the adoption are counted (seekRunUnplayed, exactly) and
//       NOT served again (no restart replay, no rewind of the input).
//   QBX-545 (the author's decision: a replay across a seek is a defect):
//   (4) also gives nothing back at the give-up - the seek run's frames are
//       counted in seekRunUnplayed, restartUnplayedFrames stays, no rewind;
//   (L) A PLAIN SEEK, NO SEEK RUN (case 1): the RT jumps before the pump
//       sees the request; the reposition at the real clock drops the old
//       queue, counted with the seek, and replays nothing.
// ==================================================================
namespace {
class SeekRampStream : public twLiveInputSource {
public:
    std::size_t pull(float *const *out, std::size_t channels, std::size_t frames,
                     offset_t pos) override
    {
        for (std::size_t c = 0; c < channels; ++c)
            for (std::size_t i = 0; i < frames; ++i)
                out[c][i] = rampAt((std::int64_t)pos + (std::int64_t)i);
        return frames;
    }
    bool isStream() const override { return true; }
    std::size_t rewind(std::uint64_t, std::uint64_t) override { ++rewinds; return 0; }
    std::atomic<int> rewinds{ 0 };
};
}  // namespace

static void runQbx544(tw303aEnvironment &env)
{
    printf("\n=== QBX-544: the seek run's not-ready cases (plan 61 §3.7, 3-5 and QBX-530) ===\n");
    const length_t BLOCK = 1024;
    const length_t LEAD  = 2 * BLOCK;
    const int      rate  = (int)env.getSRate();
    const std::int64_t P0 = 480000;

    struct Out {
        bool ran = false;
        // counters (deltas over the case)
        std::uint64_t seekRuns = 0, adopted = 0, late = 0, abandoned = 0, unplayed = 0;
        std::uint64_t replays = 0, restartUnplayed = 0;
        int           rewinds = 0;
        // the RT's account
        std::int64_t  wrong = 0;             // a frame neither silent nor its position's material
        std::int64_t  silentBefore = 0;      // silent frames before the case's event
        std::int64_t  silentWindow = 0;      // silent frames inside the window the case allows
        std::int64_t  silentAfter = 0;       // silent frames after the window
        std::int64_t  heldPulls = 0, heldPullsAfter = 0;
        std::int64_t  starvedDelta = 0;
        std::int64_t  expectGap = -1;        // the gap §3.7 gives for the case
        std::int64_t  expectUnplayed = -1;
        std::int64_t  seekMaterial = 0;      // frames of the seek run's material played (case 4)
        // case 4
        std::uint64_t abandonedBeforeWait = 0;
        long long     wallMs = 0;
        // case 5
        bool          nothingSwitched = false;
    };

    // mode 3, 4, 5 (adopt first then second), 6 (5b: second only), 7 (R),
    // 8 (L, QBX-545: the RT jumped before the pump saw the seek)
    auto run = [&](int mode) {
        Out o;
        std::thread th([&] {
            const auto wall0 = std::chrono::steady_clock::now();
            auto input = std::make_shared<SeekRampStream>();
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->leadFrames  = LEAD;
            plan->outputTrack = 0;
            plan->transport.playing = true;
            {
                twLiveTrackPlan t;
                t.name = "ramp"; t.channels = 1; t.input = input;
                plan->tracks.push_back(std::move(t));
            }
            if (!plan->finalize()) return;
            twLiveMixRing   ring;
            twLiveMixReader reader;
            twLiveMixState  fade;
            ring.reset(1, (std::uint32_t)BLOCK, plan->requiredRingDepth());
            twEngineClock clock;
            LiveGraphPump pump(ring, clock);
            pump.setPlan(plan);
            std::vector<float> out((std::size_t)BLOCK, 0.0f);
            float *outs[1] = { out.data() };
            twLiveMixGate g; g.haveRoot = true;
            std::int64_t want = P0;
            int phase = 0;   // 0 before the event, 1 inside the window, 2 after it
            std::int64_t seekT = -1;   // the seek run's target whose material must not play (4)
            auto wake = [&] { while (pump.renderOneBlock()) {} };
            auto consume = [&] {
                std::fill(out.begin(), out.end(), 0.0f);
                g.wantPos = want;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, (std::size_t)BLOCK, want, g, ring, reader, fade, st);
                if (st.seekHeld) { ++o.heldPulls; if (phase == 2) ++o.heldPullsAfter; }
                for (length_t k = 0; k < BLOCK; ++k) {
                    const std::int64_t p = want + (std::int64_t)k;
                    if (out[k] == 0.0f) {
                        (phase == 0 ? o.silentBefore : phase == 1 ? o.silentWindow : o.silentAfter)++;
                    } else if (out[k] != rampAt(p)) {
                        ++o.wrong;
                        if (seekT >= 0) ++o.seekMaterial;
                    }
                }
                want += (std::int64_t)BLOCK;
            };
            // One RT callback on the timeline it is on.
            auto step = [&] { clock.stamp(want - (std::int64_t)BLOCK, want, 0); wake(); consume(); };
            // The callback that made the jump numbered `tk` to `to`.
            auto jump = [&](std::int64_t to, std::uint64_t tk) {
                want = to;
                clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                ring.adoptSeek(tk, clock.read().seq);
                wake();
                consume();
            };
            // The end of the current run's queue, and its frames the RT has
            // not reached (from `want` on).
            auto oldQueue = [&](std::int64_t &end, std::int64_t &ahead) {
                end = want; ahead = 0;
                twLiveRingEntry e;
                for (std::uint32_t i = 0; i < ring.capacity() && ring.peekAt(i, e); ++i) {
                    if (e.runId != ring.currentRun()) continue;
                    const std::int64_t eEnd = e.startPos + (std::int64_t)e.frames;
                    end = std::max(end, eEnd);
                    if (e.startPos >= want) ahead += (std::int64_t)e.frames;
                }
            };
            const std::uint64_t sr0 = pump.seekRuns(), ad0 = pump.seekRunsAdopted(),
                                la0 = pump.seekRunsLate(), ab0 = pump.seekRunsAbandoned(),
                                un0 = pump.seekRunUnplayed(), rp0 = pump.restartReplays(),
                                ru0 = pump.restartUnplayedFrames();
            for (int i = 0; i < 16; ++i) step();
            const std::uint64_t rp1 = pump.restartReplays(), ru1 = pump.restartUnplayedFrames();
            const int rw1 = input->rewinds.load();
            const std::int64_t starved0 = (std::int64_t)ring.starvedFrames();
            if (mode == 3 || mode == 4) {
                const std::int64_t T = want - 437;
                pump.requestSeekTo((offset_t)T, 1);
                phase = 1;
                std::int64_t end = 0, ahead = 0;
                oldQueue(end, ahead);
                // The RT plays on the old timeline past the old queue's end:
                // the pump's wakes see the seek pending and cover [T, T + lead).
                const int K = (int)((end - want) / BLOCK) + 3;
                for (int i = 0; i < K; ++i) step();
                o.expectGap = want - end;
                if (mode == 3) {
                    o.wallMs = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - wall0).count();
                    o.starvedDelta = (std::int64_t)ring.starvedFrames() - starved0;
                    phase = 2;
                    jump(T, 1);
                    for (int i = 0; i < 16; ++i) step();
                } else {
                    o.abandonedBeforeWait = pump.seekRunsAbandoned() - ab0;
                    o.wallMs = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - wall0).count();
                    o.starvedDelta = (std::int64_t)ring.starvedFrames() - starved0;
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(LiveGraphPump::kSeekAdoptMaxMs + 50));
                    // QBX-545: what the give-up drops - the armed seek run's
                    // own entries at T (the old queue has run dry) - is
                    // counted with the seek, never served again.
                    {
                        const std::uint64_t armed = ring.armedSeekRun();
                        std::int64_t f = 0;
                        twLiveRingEntry e;
                        for (std::uint32_t i = 0; i < ring.capacity() && ring.peekAt(i, e); ++i)
                            if (armed != 0 && e.runId == armed) f += (std::int64_t)e.frames;
                        o.expectUnplayed = f;
                    }
                    // The first callback after kSeekAdoptMaxMs: its wake gives up.
                    seekT = T;
                    clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                    wake();
                    phase = 2;
                    consume();
                    for (int i = 0; i < 16; ++i) step();
                }
            } else if (mode == 5 || mode == 6) {
                const std::int64_t T1 = want - 437;
                pump.requestSeekTo((offset_t)T1, 1);
                phase = 1;
                step();   // its wake arms the first seek run
                const std::int64_t T2 = want + 2 * (std::int64_t)rate + 137;
                pump.requestSeekTo((offset_t)T2, 2);
                const std::uint64_t oldRun = ring.currentRun();
                step();   // its wake arms the second, the first run's entries dropped
                const std::uint64_t armed2 = ring.armedSeekRun();
                if (mode == 5) {
                    jump(T1, 1);
                    step();
                    o.nothingSwitched = ring.currentRun() == oldRun && armed2 != 0 &&
                                        ring.armedSeekRun() == armed2 &&
                                        ring.lastAdoptedTicket() == 1;
                } else {
                    o.nothingSwitched = true;
                }
                phase = 2;
                jump(T2, 2);
                for (int i = 0; i < 16; ++i) step();
                o.expectGap = 0;
            } else if (mode == 8) {
                // QBX-545 (L): A PLAIN SEEK, OUTSIDE A SEEK RUN (§3.7 case 1):
                // the RT makes the jump before any wake has seen the request,
                // so no seek run is armed; the wake after it repositions at
                // the real clock. The old queue it drops is counted with the
                // seek and not served again.
                const std::int64_t T = want - 437;
                std::int64_t end = 0, ahead = 0;
                oldQueue(end, ahead);
                o.expectUnplayed = ahead;
                pump.requestSeekTo((offset_t)T, 1);
                phase = 2;
                jump(T, 1);
                for (int i = 0; i < 16; ++i) step();
                o.expectGap = 0;
            } else if (mode == 7) {
                const std::int64_t T = want - 437;
                pump.requestSeekTo((offset_t)T, 1);
                phase = 1;
                // The pump's wake between two callbacks arms the seek run and
                // pre-renders it; the old queue still holds what it covered.
                wake();
                std::int64_t end = 0, ahead = 0;
                oldQueue(end, ahead);
                o.expectUnplayed = ahead;
                phase = 2;
                jump(T, 1);
                for (int i = 0; i < 16; ++i) step();
                o.expectGap = 0;
            }
            o.seekRuns  = pump.seekRuns() - sr0;
            o.adopted   = pump.seekRunsAdopted() - ad0;
            o.late      = pump.seekRunsLate() - la0;
            o.abandoned = pump.seekRunsAbandoned() - ab0;
            o.unplayed  = pump.seekRunUnplayed() - un0;
            o.replays   = pump.restartReplays() - rp1;
            o.restartUnplayed = pump.restartUnplayedFrames() - ru1;
            o.rewinds   = input->rewinds.load() - rw1;
            (void)rp0; (void)ru0;
            o.ran = true;
        });
        th.join();
        return o;
    };
    auto show = [](const char *name, const Out &o) {
        printf("  %s: ran=%d seekRuns=%llu adopted=%llu late=%llu abandoned=%llu unplayed=%llu "
               "(expect %lld) replays=%llu restartUnplayed=%llu rewinds=%d wrong=%lld silent "
               "before=%lld window=%lld (expect %lld) after=%lld heldPulls=%lld (after %lld) "
               "starved=%lld seekMaterial=%lld wallMs=%lld\n",
               name, (int)o.ran, (unsigned long long)o.seekRuns, (unsigned long long)o.adopted,
               (unsigned long long)o.late, (unsigned long long)o.abandoned,
               (unsigned long long)o.unplayed, (long long)o.expectUnplayed,
               (unsigned long long)o.replays, (unsigned long long)o.restartUnplayed, o.rewinds,
               (long long)o.wrong, (long long)o.silentBefore, (long long)o.silentWindow,
               (long long)o.expectGap, (long long)o.silentAfter, (long long)o.heldPulls,
               (long long)o.heldPullsAfter, (long long)o.starvedDelta, (long long)o.seekMaterial,
               o.wallMs);
    };

    {
        const Out o = run(3);
        show("(3) the old queue runs dry before the jump", o);
        CHECK(o.ran && o.silentBefore == 0 && o.wrong == 0,
              "QBX-544 (3): the case ran, gapless before the seek, no foreign frame");
        CHECK(o.wallMs < LiveGraphPump::kSeekAdoptMaxMs,
              "QBX-544 (3): the hold lasted less than kSeekAdoptMaxMs (else it is case 4)");
        CHECK(o.seekRuns == 1 && o.adopted == 1 && o.late == 0 && o.abandoned == 0,
              "QBX-544 (3): one seek run, armed and adopted (not late, not abandoned)");
        CHECK(o.heldPulls > 0 && o.heldPullsAfter == 0,
              "QBX-544 (3): the RT HELD the armed seek run's entries, and only before the jump");
        CHECK(o.expectGap > 0 && o.silentWindow == o.expectGap && o.starvedDelta == o.expectGap,
              "QBX-544 (3): the gap is exactly the frames past the old queue's end, counted starved");
        CHECK(o.silentAfter == 0 && o.unplayed == 0,
              "QBX-544 (3): from the jump the seek run plays gapless from its target (its entries "
              "were kept), and no old-run frame went unplayed");
    }
    {
        const Out o = run(4);
        show("(4) the RT never adopts the seek", o);
        CHECK(o.ran && o.silentBefore == 0,
              "QBX-544 (4): the case ran, gapless before the seek");
        CHECK(o.wallMs < LiveGraphPump::kSeekAdoptMaxMs && o.abandonedBeforeWait == 0,
              "QBX-544 (4): no wake before kSeekAdoptMaxMs gave the seek run up");
        CHECK(o.seekRuns == 1 && o.adopted == 0 && o.late == 0 && o.abandoned == 1,
              "QBX-544 (4): the seek run was abandoned once, never adopted");
        CHECK(o.expectGap > 0 && o.silentWindow == o.expectGap,
              "QBX-544 (4): the RT was silent (held) exactly from the old queue's end until the "
              "abandoning wake");
        CHECK(o.silentAfter == 0 && o.heldPullsAfter == 0 && o.wrong == 0 && o.seekMaterial == 0,
              "QBX-544 (4): from the wake that gave up, the old timeline plays gapless at the real "
              "clock, and the seek run's material never plays");
        // QBX-545 (the author's decision): measured on main 9254fa46 the
        // give-up was a plain restart, restartUnplayed 2048 and one rewind.
        CHECK(o.replays == 0 && o.restartUnplayed == 0 && o.rewinds == 0,
              "QBX-545 (4): the give-up restarts at the real clock WITHOUT replaying the input "
              "(restartUnplayedFrames unchanged, no restart replay, the input never rewound)");
        CHECK(o.expectUnplayed > 0 && (std::int64_t)o.unplayed == o.expectUnplayed,
              "QBX-545 (4): ...the abandoned seek run's frames are counted with the seek, exactly");
    }
    {
        const Out o = run(8);
        show("(L) a plain seek the RT made first (no seek run)", o);
        CHECK(o.ran && o.silentBefore == 0 && o.wrong == 0 && o.silentAfter == 0,
              "QBX-545 (L): the case ran, gapless before the seek and from the jump");
        CHECK(o.seekRuns == 0 && o.late == 1 && o.adopted == 0 && o.abandoned == 0,
              "QBX-545 (L): no seek run armed, the seek made late at the real clock");
        CHECK(o.replays == 0 && o.restartUnplayed == 0 && o.rewinds == 0,
              "QBX-545 (L): the seek's restart replays no input (restartUnplayedFrames "
              "unchanged, the input never rewound)");
        CHECK(o.expectUnplayed > 0 && (std::int64_t)o.unplayed == o.expectUnplayed,
              "QBX-545 (L): ...the old queue it dropped is counted with the seek, exactly");
    }
    {
        const Out o = run(5);
        show("(5) a second seek first (the first ticket adopted on the way)", o);
        CHECK(o.ran && o.silentBefore == 0 && o.wrong == 0,
              "QBX-544 (5): the case ran, gapless before the seeks, no foreign frame");
        CHECK(o.seekRuns == 2 && o.adopted == 1 && o.late == 0 && o.abandoned == 0,
              "QBX-544 (5): a seek run per ticket, the second adopted, none late or abandoned");
        CHECK(o.nothingSwitched,
              "QBX-544 (5): adopting the first ticket switched nothing (the old run current, the "
              "second seek run still armed)");
        CHECK(o.silentAfter == 0 && o.heldPullsAfter == 0,
              "QBX-544 (5): from the second jump, gapless from the second target");
    }
    {
        const Out o = run(6);
        show("(5b) a second seek first (only the second adopted)", o);
        CHECK(o.ran && o.silentBefore == 0 && o.wrong == 0 && o.silentAfter == 0 &&
                  o.seekRuns == 2 && o.adopted == 1 && o.late == 0 && o.abandoned == 0,
              "QBX-544 (5b): two seek runs, the second adopted, gapless from its target");
    }
    {
        const Out o = run(7);
        show("(R) QBX-530 across a seek run", o);
        CHECK(o.ran && o.silentBefore == 0 && o.wrong == 0 && o.silentAfter == 0 &&
                  o.seekRuns == 1 && o.adopted == 1,
              "QBX-544 (R): the case ran, the seek run adopted, gapless from the jump");
        CHECK(o.expectUnplayed > 0 && (std::int64_t)o.unplayed == o.expectUnplayed,
              "QBX-544 (R): the old run's unplayed frames at the adoption are counted, exactly");
        CHECK(o.replays == 0 && o.restartUnplayed == 0 && o.rewinds == 0,
              "QBX-544 (R): ...and not served again (no restart replay, the input never rewound)");
    }
}

// ==================================================================
// QBX-542 (plan 61 O8, playback inv. 22): THE ADOPTION'S WAIT, COUNTED. A
// plan that drops a disarm tail whose worker is still inside a block waits,
// on the pump, for that block to end (the backstop: the monitor never
// publishes such a plan before the worker is done). That wait used to be an
// uncounted spin; it is a counted one now (LiveGraphPump::tailAdoptWaits(),
// tailAdoptWaitExpiries(); SLiveMonitor::describe()'s tailAdoptWaits= and
// tailAdoptWaitExpiries=).
// THE FIXTURE (stepped, no sleep in the pump's path): the pump is driven with
// renderOneBlock() and the RT by a virtual device clock, both on this thread
// (QBX-454's harness); the tail worker is stepped by stepTailWorkerForTest()
// on ONE extra thread, and the departing generator PARKS inside its
// process() - the worker inside its block, busy - until a chosen release:
//   (0) NO PARK: the worker idle at the adoption - no wait, nothing counted;
//   (a) RELEASED ON THE COUNT (the sweep's park, §3.4): the adoption waits,
//       is counted once, and returns only after the worker left its block;
//       not expired;
//   (b) RELEASED ONLY AFTER THE WAKE (the waits unbounded: the QBX-498
//       seam's hang limit): the wait runs out with the worker still in its
//       block - counted as a wait AND an expiry, the adoption goes on;
//   (c) as (b) under the product's own budget (kAdoptWaitSpins yields).
// In every case the dropped tail is cancelled and the wait is one the
// sweep's park sees (blockedWaitsForTest()).
// ==================================================================
static void runQbx542(tw303aEnvironment &env)
{
    printf("\n=== QBX-542: the pump's adoption wait on the tail's worker, counted ===\n");
    const length_t     BLOCK = 1024;
    const int          rate  = (int)env.getSRate();
    const std::int64_t NF    = 480000;

    enum Park { None, OnCount, AfterWake };
    struct Out {
        bool ran = false, parked = false, safetyRelease = false, cancelled = false;
        std::uint64_t waits = 0, expiries = 0, blocked = 0, cancels = 0;
        int leftSeq = -1, wakeSeq = -1;   // the order the worker left its block and the wake returned
    };

    auto run = [&](Park park, bool unbounded, int safetyMs) -> Out {
        Out out;
        twEngineClock clock;
        twLiveMixRing ring;
        twLiveMixReader rd;
        twLiveMixState  st;
        std::vector<float> o0((std::size_t)BLOCK), o1((std::size_t)BLOCK);
        std::int64_t played = NF;
        auto tick = [&] {
            std::fill(o0.begin(), o0.end(), 0.0f);
            std::fill(o1.begin(), o1.end(), 0.0f);
            float *outs[2] = { o0.data(), o1.data() };
            twLiveMixGate g; g.wantPos = played; g.haveRoot = true;
            twLiveStreamStats stats;
            twlive::mixStream(outs, 2, (std::size_t)BLOCK, played, g, ring, rd, st, stats);
            clock.stamp(played, played + BLOCK, 0);
            played += BLOCK;
        };

        // The departing generator: parks inside process() on the worker's
        // thread once armed.
        std::atomic<bool> armed{ false }, parked{ false }, wakeDone{ false }, safety{ false };
        std::atomic<int>  seq{ 0 }, leftSeq{ -1 };
        std::atomic<std::uint64_t> w0{ 0 };
        LiveGraphPump *pumpP = nullptr;
        struct ParkGen : CountingGen {
            std::function<void()> hook;
            using CountingGen::process;
            void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                         const audio::twEventList &ev, audio::twEventOut &eo,
                         const audio::twProcessContext &ctx) override
            {
                if (hook) hook();
                CountingGen::process(in, ob, n, ev, eo, ctx);
            }
        };
        static thread_local bool tlParkWorker = false;   // set on the stepping thread only
        auto hook = [&] {
            if (!tlParkWorker || !armed.exchange(false)) return;
            parked.store(true);
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(safetyMs);
            for (;;) {
                if (park == OnCount && pumpP && pumpP->tailAdoptWaits() > w0.load()) break;
                if (park == AfterWake && wakeDone.load()) break;
                if (std::chrono::steady_clock::now() >= until) { safety.store(true); break; }
                std::this_thread::yield();
            }
            leftSeq.store(++seq);
        };
        auto stay = std::make_shared<twPluginSlotProcessor>(
            env, [] { return std::unique_ptr<twPlugin>(new CountingGen()); }, twPluginIoLayout{ 0, 2 });
        stay->setChannelCount(2);
        stay->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
        stay->setLiveOwned(true);
        auto dep = std::make_shared<twPluginSlotProcessor>(
            env, [&hook]() -> std::unique_ptr<twPlugin> {
                auto *g = new ParkGen(); g->hook = hook; return std::unique_ptr<twPlugin>(g); },
            twPluginIoLayout{ 0, 2 });
        dep->setChannelCount(2);
        dep->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 64, 2));
        dep->setLiveOwned(true);

        auto track = [&](const std::shared_ptr<twPluginSlotProcessor> &p, const char *nm) {
            twLiveTrackPlan f; f.name = nm; f.channels = 2;
            f.inserts.push_back(p); f.insertLin.push_back(0);
            return f;
        };
        auto makePlan = [&](bool withDep, bool withTail) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->transport.playing = true;
            plan->tracks.push_back(track(stay, "stay"));
            if (withDep) plan->tracks.push_back(track(dep, "dep"));
            twLiveTrackPlan sum; sum.name = "live sum"; sum.channels = 2;
            for (int i = 0; i < (int)plan->tracks.size(); ++i) sum.liveChildren.push_back(i);
            plan->tracks.push_back(std::move(sum));
            plan->outputTrack = (int)plan->tracks.size() - 1;
            if (withDep && withTail) {
                plan->fluxTracks = { 1 };
                plan->fluxTag    = 7;
                plan->tailTracks = { 1 };
            }
            return plan;
        };
        auto p1 = makePlan(true, false);
        auto p2 = makePlan(true, true);
        auto p4 = makePlan(false, false);   // the plan that drops the tail
        if (!p1->finalize() || !p2->finalize(p1.get()) || !p4->finalize(p2.get())) return out;
        auto tail = std::make_shared<twLiveTail>(2, (length_t)rate * 4, 120, false, (length_t)rate);
        p2->tail = tail;

        ring.reset(2, (std::uint32_t)BLOCK, p1->requiredRingDepth());
        LiveGraphPump pump(ring, clock);
        pumpP = &pump;
        played = NF;
        clock.stamp(NF - BLOCK, NF, 0);
        clock.setCycle(0, -1);
        int guard = 0;
        auto pumpStep = [&] { if (!pump.renderOneBlock()) tick(); ++guard; };
        pump.setPlan(p1);
        while (played < NF + 16 * BLOCK && guard < 100000) pumpStep();
        pump.setPlan(p2);
        while (tail->state() == twLiveTail::State::Pending && guard < 200000) pumpStep();
        if (tail->state() != twLiveTail::State::Running) return out;
        pump.stepTailWorkerForTest(4);   // the hand-off's pre-roll and a few blocks, unparked
        for (int i = 0; i < 4; ++i) pumpStep();

        const std::uint64_t b0 = twLiveTail::blockedWaitsForTest();
        const std::uint64_t e0 = pump.tailAdoptWaitExpiries();
        const std::uint64_t c0 = pump.tailCancels();
        w0.store(pump.tailAdoptWaits());
        std::thread wk;
        if (park != None) {
            armed.store(true);
            wk = std::thread([&] {
                tlParkWorker = true;
                pump.stepTailWorkerForTest(1);
            });
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!parked.load() && std::chrono::steady_clock::now() < until)
                std::this_thread::yield();
            out.parked = parked.load();
            if (!out.parked) { armed.store(false); wk.join(); return out; }
        }
        twLiveTail::setUnboundedWaitsForTest(unbounded);
        pump.setPlan(p4);
        (void)pump.renderOneBlock();   // the adoption: the wait, if any, is here
        out.wakeSeq = ++seq;
        wakeDone.store(true);
        twLiveTail::setUnboundedWaitsForTest(false);
        if (wk.joinable()) wk.join();
        for (int i = 0; i < 8; ++i) pumpStep();

        out.ran           = true;
        out.leftSeq       = leftSeq.load();
        out.safetyRelease = safety.load();
        out.waits         = pump.tailAdoptWaits() - w0.load();
        out.expiries      = pump.tailAdoptWaitExpiries() - e0;
        out.blocked       = twLiveTail::blockedWaitsForTest() - b0;
        out.cancels       = pump.tailCancels() - c0;
        out.cancelled     = tail->state() == twLiveTail::State::Cancelled;
        return out;
    };
    auto show = [](const char *tag, const Out &o) {
        printf("  %s: ran=%d parked=%d safety=%d waits=%llu expiries=%llu blockedWaits=%llu "
               "cancels=%llu cancelled=%d workerLeft#%d wakeReturned#%d\n",
               tag, (int)o.ran, (int)o.parked, (int)o.safetyRelease,
               (unsigned long long)o.waits, (unsigned long long)o.expiries,
               (unsigned long long)o.blocked, (unsigned long long)o.cancels, (int)o.cancelled,
               o.leftSeq, o.wakeSeq);
    };

    {
        const Out o = run(None, false, 0);
        show("(0) no park", o);
        CHECK(o.ran && o.waits == 0 && o.expiries == 0 && o.blocked == 0,
              "QBX-542 (0): a plan dropping a tail whose worker is idle adopts with no wait, none counted");
        CHECK(o.cancels == 1 && o.cancelled,
              "QBX-542 (0): ...and the dropped tail is cancelled");
    }
    {
        const Out o = run(OnCount, true, 5000);
        show("(a) released on the count", o);
        CHECK(o.ran && o.parked && !o.safetyRelease,
              "QBX-542 (a): the worker parked inside its block and was released by the count");
        CHECK(o.waits == 1 && o.expiries == 0,
              "QBX-542 (a): the adoption's wait on the worker's block is COUNTED once, not expired");
        CHECK(o.leftSeq >= 0 && o.leftSeq < o.wakeSeq,
              "QBX-542 (a): ...and the adoption waited: the worker left its block before the wake returned");
        CHECK(o.blocked == 1 && o.cancels == 1 && o.cancelled,
              "QBX-542 (a): a counted wait for the sweep's park too, and the dropped tail cancelled");
    }
    {
        const Out o = run(AfterWake, true, 10000);
        show("(b) released after the wake (unbounded)", o);
        CHECK(o.ran && o.parked && !o.safetyRelease,
              "QBX-542 (b): the worker parked inside its block until the wake returned");
        CHECK(o.waits == 1 && o.expiries == 1,
              "QBX-542 (b): a wait that ran out with the worker in its block is counted as a wait AND an expiry");
        CHECK(o.wakeSeq >= 0 && o.wakeSeq < o.leftSeq && o.blocked == 1 && o.cancelled,
              "QBX-542 (b): ...the adoption went on (the wake returned first), the tail cancelled");
    }
    {
        const Out o = run(AfterWake, false, 30000);
        show("(c) released after the wake (product budget)", o);
        CHECK(o.ran && o.parked && !o.safetyRelease && o.waits == 1 && o.expiries == 1 &&
                  o.wakeSeq < o.leftSeq,
              "QBX-542 (c): under the product's budget (kAdoptWaitSpins) the expiry is counted the same");
    }
}

int main(int argc, char **argv)
{
    // `playback_test --sweep <context>.<event>` runs one pair of the sweep
    // family (one ctest entry each) and nothing else.
    if (argc > 1 && std::string(argv[1]) == "--sweep")
        return runLiveSweep(argc, argv);

    tw303aEnvironment env;
    // `playback_test --qbx501` runs only QBX-501's cases (a quicker loop).
    if (argc > 1 && std::string(argv[1]) == "--qbx501") {
        if (getenv("Q501LOG")) { ::tw::TwLog::instance().setMinLevel(::tw::LogLevel::Debug); ::tw::TwLog::instance().setConsole(true); }
        runQbx501(env);
        printf(failures ? "\n%d FAILURE(S)\n" : "\nall playback tests passed\n", failures);
        return failures ? 1 : 0;
    }
    // `playback_test --qbx544` runs only QBX-544's cases (the seek run).
    if (argc > 1 && std::string(argv[1]) == "--qbx544") {
        runQbx544(env);
        printf(failures ? "\n%d FAILURE(S)\n" : "\nall playback tests passed\n", failures);
        return failures ? 1 : 0;
    }
    // `playback_test --qbx542` runs only QBX-542's cases (the adoption wait).
    if (argc > 1 && std::string(argv[1]) == "--qbx542") {
        runQbx542(env);
        printf(failures ? "\n%d FAILURE(S)\n" : "\nall playback tests passed\n", failures);
        return failures ? 1 : 0;
    }
    // `playback_test --qbx503` runs only QBX-503's case (and QBX-504's, QBX-535's).
    if (argc > 1 && std::string(argv[1]) == "--qbx503") {
        runQbx503(env);
        runQbx504(env);
        runQbx535(env);
        runQbx505(env);
        printf(failures ? "\n%d FAILURE(S)\n" : "\nall playback tests passed\n", failures);
        return failures ? 1 : 0;
    }

    // ------------------------------------------------------------------
    // Engine-level: edit mid-playback must degrade to STALE audio, not
    // silence, and the new content must become audible without a dropout.
    {
        // twComponent uses shared_from_this() (createOutputLatches, freezePage),
        // and AudioEngine now takes a std::shared_ptr<twComponent>, so the
        // source must be heap-owned rather than a stack local.
        auto src = std::make_shared<ToneComponent>(env);
        src->init();

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        constexpr length_t BLOCK = 512;
        std::vector<float> L(BLOCK), R(BLOCK);

        // Wait for the readahead to buffer; then audio flows
        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { audible = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "playback starts and carries the original content");

        // The edit: new amplitude, and make the re-freeze slow enough that
        // the next pullBlock is guaranteed to land inside the re-render
        // window (readahead wakes within 20ms, then sleeps 300ms rendering).
        src->amp.store(0.5f);
        src->renderDelayMs.store(300);
        src->bumpContentEpoch();

        length_t n = pullLR(engine, L, R, BLOCK);
        CHECK(n == BLOCK,
              "pullBlock immediately after an edit still produces frames");
        CHECK(n == BLOCK && L[0] == 0.25f && L[BLOCK - 1] == 0.25f,
              "fallback frames carry the consistent PRE-edit content");

        // Keep pulling at roughly realtime pace: the post-edit content must
        // arrive, and no pull in between may come up short (silence).
        src->renderDelayMs.store(0);
        bool freshHeard = false, dropout = false;
        for (int i = 0; i < 500 && !freshHeard && !dropout; ++i) {
            length_t got = pullLR(engine, L, R, BLOCK);
            if (got != BLOCK) { dropout = true; break; }
            if (L[0] == 0.5f) { freshHeard = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(!dropout, "no dropout between the edit and the re-freeze");
        CHECK(freshHeard, "post-edit content becomes audible after re-freeze");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // QBX-464: A BUSY PAGE CACHE AT A PAGE CROSSING IS NOT A MISS.
    //
    // The RT looks a page up with the cache's TRY-lock (getPageIfExists): a
    // lookup that finds the lock held by another thread (the readahead, a
    // revalidator worker installing a page) returns nothing. Inside a page that
    // costs nothing - the held page still covers the position - but at the
    // CROSSING into the next page there is nothing held, and the pull came up
    // short: the frozen lane went silent for the rest of the block and the
    // engine clock stalled (playback inv. 16b/21), so the live lane after it
    // landed that many frames late. Main CI at b06b7ac9 measured exactly that
    // in live_folder_instrument_lag: `Page MISSING wants=262144` while the
    // readahead had computed to 458752, a 768-frame short pull, and the onset
    // difference across it 52800 + 768.
    //
    // The fix: the pull thread looks the NEXT page up ahead of the crossing
    // (the last quarter of the held page), and a crossing whose own lookup
    // finds the lock busy runs the SAME adoption ladder on the page it saw there
    // a moment ago - current, stale fallback, held back or not exactly as if
    // the lookup had returned it. The lock is made genuinely unavailable here
    // (CacheLockForTests on another thread), never hoped for.
    {
        auto src = std::make_shared<ToneComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        constexpr length_t BLOCK = 1024;
        const uint64_t CAP = (uint64_t)twOutputPage::FRAME_CAPACITY;
        std::vector<float> L(BLOCK), R(BLOCK);

        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { audible = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "QBX-464: playback starts");

        // Pages 1 and 2 frozen and current before the walk, so the look-ahead
        // has something to see on its way to each crossing.
        auto pageReady = [&](uint64_t at) {
            for (int i = 0; i < 500; ++i) {
                for (const std::shared_ptr<twOutputPage> &p :
                     src->getPagesInRange((offset_t)at, (offset_t)at + 1))
                    if (p && p->validAspects != 0 && p->startPosition == (offset_t)at &&
                        p->contentEpoch.load() >= src->contentEpochNow())
                        return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };
        CHECK(pageReady(CAP) && pageReady(2 * CAP), "QBX-464: pages 1 and 2 are frozen ahead");

        // Off the block grid by 256, so the crossing block straddles the
        // boundary: 768 frames of the held page, 256 of the next.
        (void)pullLR(engine, L, R, 256);
        // Walk to the block that crosses `boundary`; every walked pull is whole.
        auto walkTo = [&](uint64_t boundary) {
            bool whole = true;
            for (int i = 0; i < 200 && engine.currentPosition() + BLOCK <= boundary; ++i)
                if (pullLR(engine, L, R, BLOCK) != BLOCK) whole = false;
            return whole && engine.currentPosition() < boundary &&
                   engine.currentPosition() + BLOCK > boundary;
        };
        // The cache lock, held for real by another thread for one pull.
        auto pullWithCacheHeld = [&](length_t n) {
            std::atomic<bool> held{false}, release{false};
            std::thread holder([&] {
                twComponent::CacheLockForTests lk(*src);
                held.store(true);
                while (!release.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            });
            while (!held.load()) std::this_thread::yield();
            const length_t got = pullLR(engine, L, R, n);
            release.store(true);
            holder.join();
            return got;
        };

        // (A) the next page is current: the crossing is served whole, and the
        // clock moves by the whole block.
        CHECK(walkTo(CAP), "QBX-464 (A): walked to the block crossing page 1");
        const uint64_t servedBefore = audio::AudioEngine::busyCrossingsServed();
        uint64_t before = engine.currentPosition();
        length_t got = pullWithCacheHeld(BLOCK);
        char msgA[192];
        std::snprintf(msgA, sizeof(msgA),
                      "QBX-464 (A): a busy cache lock at a page crossing serves the whole "
                      "block (got %lld of %lld, clock +%lld)",
                      (long long)got, (long long)BLOCK,
                      (long long)(engine.currentPosition() - before));
        CHECK(got == BLOCK && engine.currentPosition() == before + (uint64_t)BLOCK &&
                  L[BLOCK - 1] == 0.25f, msgA);
        CHECK(engine.lastPageLookup() == audio::AudioEngine::PageLookup::Found &&
                  audio::AudioEngine::busyCrossingsServed() == servedBefore + 1,
              "QBX-464 (A): ...through the adoption ladder as a current page, and counted");

        // (B) an EDIT after the look-ahead saw page 2 (its re-freeze slowed
        // down): at a busy crossing the page seen there is STALE, and it is
        // served as proposal 16's stale fallback - pre-edit audio rather than
        // silence, retried every batch - exactly as a lookup that returned it.
        CHECK(walkTo(2 * CAP), "QBX-464 (B): walked to the block crossing page 2");
        src->renderDelayMs.store(300);
        src->amp.store(0.5f);
        src->bumpContentEpoch();
        before = engine.currentPosition();
        got = pullWithCacheHeld(BLOCK);
        CHECK(got == BLOCK && engine.currentPosition() == before + (uint64_t)BLOCK &&
                  L[BLOCK - 1] == 0.25f,
              "QBX-464 (B): a busy crossing onto a page gone stale serves the pre-edit audio whole");
        CHECK(engine.lastPageLookup() == audio::AudioEngine::PageLookup::StaleFallback,
              "QBX-464 (B): ...as the stale fallback, not as a current page");
        src->renderDelayMs.store(0);
        bool freshHeard = false, dropout = false;
        for (int i = 0; i < 500 && !freshHeard && !dropout; ++i) {
            const length_t g = pullLR(engine, L, R, BLOCK);
            if (g != BLOCK) { dropout = true; break; }
            if (L[0] == 0.5f) freshHeard = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(!dropout && freshHeard,
              "QBX-464 (B): the re-frozen page replaces it with no dropout");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // QBX-483: A SEEK ONTO FROZEN PAGES NEVER UNDERRUNS AT THE FRONTIER.
    //
    // A playhead JUMP restarts the readahead's chain at the playhead's page.
    // It stored its frontier there - at pageStart, BEHIND the playhead - and
    // only the window loop raised it again, page by page. pullBlock() reads
    // `pos >= frontier` as "not frozen yet": a callback landing between the
    // two came up short at the frontier test (PullExit::Frontier) although
    // the page it had just looked up was frozen and current, and outside a
    // Closure the clock stalled. On a loaded box the readahead is descheduled
    // there for a whole callback: `live_latent_rearm_siblings` (C) lost a
    // live block at its seek about 1 run in 15 under 10 spinners. The jump's
    // frontier is now probed like a re-root's (CONTRACT "The frozen lane
    // RE-ROOTS", property 7): stored once, at the end of the contiguous run
    // of current pages. The readahead is PARKED right after that store
    // (armReadaheadJumpHoldForTest), so the pull lands in the window for
    // certain.
    {
        auto src = std::make_shared<ToneComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        constexpr length_t BLOCK = 1024;
        const uint64_t CAP = (uint64_t)twOutputPage::FRAME_CAPACITY;
        std::vector<float> L(BLOCK), R(BLOCK);

        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { audible = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "QBX-483: playback starts");

        // Walk into page 2 and let the readahead see the playhead there, so
        // a seek back to page 0 is a jump it detects.
        bool whole = true;
        for (int i = 0; i < 2000 && engine.currentPosition() < 2 * CAP + BLOCK; ++i) {
            if (pullLR(engine, L, R, BLOCK) != BLOCK) {
                whole = false;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        bool seen = false;
        for (int i = 0; i < 500 && !seen; ++i) {
            seen = engine.probeStartPage().frontier >= 3 * CAP;
            if (!seen) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(60));   // > one 20 ms tick
        auto current = [&](uint64_t at) {
            for (const std::shared_ptr<twOutputPage> &p :
                 src->getPagesInRange((offset_t)at, (offset_t)at + 1))
                if (p && p->validAspects != 0 && p->startPosition == (offset_t)at &&
                    p->contentEpoch.load() >= src->contentEpochNow())
                    return true;
            return false;
        };
        CHECK(seen && current(0) && current(CAP),
              "QBX-483: in page 2, the readahead past it, pages 0 and 1 frozen and current");

        // The seek: the pull adopts it (the old frontier is far ahead, so this
        // block is whole either way), then the readahead sees the jump, stores
        // its restarted frontier and is parked right there.
        engine.armReadaheadJumpHoldForTest();
        engine.requestSeek(4096);
        const length_t first = pullLR(engine, L, R, BLOCK);
        const bool parked = engine.waitReadaheadParkedForTest(5000);
        // (`first` may be short on a busy cache lock at the seek's lookup -
        // inv. 23's NOT COVERED - which is not this case's question.)
        (void)first;
        CHECK(parked, "QBX-483: the readahead parks right after the jump's frontier store");

        const uint64_t before = engine.currentPosition();
        const length_t got = pullLR(engine, L, R, BLOCK);
        char msg[224];
        std::snprintf(msg, sizeof(msg),
                      "QBX-483: the block after the jump's frontier store is whole "
                      "(got %lld of %lld at %llu, frontier %llu, exit %d)",
                      (long long)got, (long long)BLOCK, (unsigned long long)before,
                      (unsigned long long)engine.probeStartPage().frontier,
                      (int)engine.lastPullExit());
        CHECK(got == BLOCK && engine.currentPosition() == before + (uint64_t)BLOCK &&
                  L[BLOCK - 1] == 0.25f &&
                  engine.lastPullExit() == audio::AudioEngine::PullExit::Full, msg);
        // The PROBE's own witness: pullBlock() no longer reads the frontier
        // (case (2)), so the pull above is whole even after a dip.
        CHECK(engine.probeStartPage().frontier >= 2 * CAP,
              "QBX-483: the jump stored its frontier past the current run, never at pageStart");
        (void)whole;

        engine.releaseReadaheadPassForTest();
        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // QBX-483 (2): A CURRENT PAGE IN HAND IS SERVED WHATEVER THE FRONTIER SAYS.
    //
    // The frontier lags whoever else freezes pages. Here the seek's page is
    // STALE when the readahead probes at the jump (an edit made every page
    // behind the playhead stale), so the restarted frontier is rightly
    // pageStart; then the page is re-frozen by someone other than the
    // readahead - in the product a demand worker, here the test thread while
    // the readahead is parked - and the pull finds it current. It used to
    // refuse it at the frontier test (PullExit::Frontier: a short pull and,
    // outside a Closure, a stalled clock) until the readahead's next pass
    // walked the page; `live_latent_rearm_siblings` (C) measured exactly that
    // under load (lookup Found, frontier 0, the in-order live read dropping
    // a block after it).
    {
        auto src = std::make_shared<ToneComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        constexpr length_t BLOCK = 1024;
        const uint64_t CAP = (uint64_t)twOutputPage::FRAME_CAPACITY;
        const length_t FULL = (length_t)twOutputPage::FRAME_CAPACITY;
        std::vector<float> L(BLOCK), R(BLOCK);

        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { audible = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "QBX-483 (2): playback starts");
        for (int i = 0; i < 2000 && engine.currentPosition() < 2 * CAP + BLOCK; ++i)
            if (pullLR(engine, L, R, BLOCK) != BLOCK)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
        bool seen = false;
        for (int i = 0; i < 500 && !seen; ++i) {
            seen = engine.probeStartPage().frontier >= 3 * CAP;
            if (!seen) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        CHECK(seen, "QBX-483 (2): in page 2, the readahead past it");

        // An edit: every page is stale now, page 0 (behind the playhead) stays so.
        src->bumpContentEpoch();
        engine.armReadaheadJumpHoldForTest();
        engine.requestSeek(4096);
        (void)pullLR(engine, L, R, BLOCK);   // adopts the seek
        const bool parked = engine.waitReadaheadParkedForTest(5000);
        const uint64_t pos = engine.currentPosition();
        CHECK(parked && engine.probeStartPage().frontier <= pos,
              "QBX-483 (2): parked after the jump with the frontier rightly at the stale page's start");

        // Before the re-freeze: the STALE page in hand (proposal 16's
        // fallback) is played whole too, not refused at the frontier.
        {
            const uint64_t at = engine.currentPosition();
            const length_t g = pullLR(engine, L, R, BLOCK);
            const auto lk = engine.lastPageLookup();
            CHECK(g == BLOCK && engine.currentPosition() == at + (uint64_t)BLOCK &&
                      L[BLOCK - 1] == 0.25f &&
                      engine.lastPullExit() == audio::AudioEngine::PullExit::Full &&
                      (lk == audio::AudioEngine::PageLookup::StaleHeld ||
                       lk == audio::AudioEngine::PageLookup::StaleFallback),
                  "QBX-483 (2): the stale page in hand is served whole behind the frontier");
        }
        // Someone else re-freezes the page under the playhead, current now.
        src->amp.store(0.5f);
        auto fresh = src->freezePage(0, nullptr, 0, FULL, env.getSRate(), nullptr);
        CHECK(fresh && fresh->validAspects != 0 &&
                  fresh->contentEpoch.load() >= src->contentEpochNow(),
              "QBX-483 (2): page 0 re-frozen current by another thread");

        const uint64_t pos2 = engine.currentPosition();
        const length_t got = pullLR(engine, L, R, BLOCK);
        char msg[224];
        std::snprintf(msg, sizeof(msg),
                      "QBX-483 (2): the current page is served whole although the frontier "
                      "(%llu) is behind it (got %lld of %lld at %llu, exit %d, lookup %d)",
                      (unsigned long long)engine.probeStartPage().frontier,
                      (long long)got, (long long)BLOCK, (unsigned long long)pos2,
                      (int)engine.lastPullExit(), (int)engine.lastPageLookup());
        CHECK(got == BLOCK && engine.currentPosition() == pos2 + (uint64_t)BLOCK &&
                  L[0] == 0.5f && L[BLOCK - 1] == 0.5f &&
                  engine.lastPullExit() == audio::AudioEngine::PullExit::Full, msg);

        // QBX-481 (inv. 32): THE SERVED SPANS. Page 0 is current now, page 1
        // still the stale page (the readahead is parked): a pull across their
        // boundary serves two epochs, and says so span by span - the live
        // lane's gate takes each span's verdict from its own page.
        {
            const uint64_t nowEpoch = src->contentEpochNow();
            engine.requestSeek(CAP - 512);
            const length_t g = pullLR(engine, L, R, BLOCK);
            const audio::AudioEngine::ServedSpan *sp = nullptr;
            const int ns = engine.servedSpans(sp);
            std::snprintf(msg, sizeof(msg),
                          "QBX-481 (inv. 32): a pull across a current and a stale page reports "
                          "two spans (got %lld frames, %d spans: %u@%llu %u@%llu, now %llu)",
                          (long long)g, ns, ns > 0 ? sp[0].frames : 0u,
                          ns > 0 ? (unsigned long long)sp[0].epoch : 0ull,
                          ns > 1 ? sp[1].frames : 0u,
                          ns > 1 ? (unsigned long long)sp[1].epoch : 0ull,
                          (unsigned long long)nowEpoch);
            CHECK(g == BLOCK && ns == 2 && sp[0].frames == 512 && sp[1].frames == 512 &&
                      sp[0].epoch == nowEpoch && sp[1].epoch < nowEpoch &&
                      engine.servedContentEpoch() == sp[1].epoch, msg);
            (void)pullLR(engine, L, R, BLOCK);
            CHECK(engine.servedSpans(sp) == 1 && sp[0].frames == BLOCK,
                  "QBX-481 (inv. 32): ...and a pull inside one page reports one span");
        }

        engine.releaseReadaheadPassForTest();
        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // AC B4.5 (proposal 36), THE RT HALF: a stale page of the WRONG WIDTH must
    // be a MISS on the audio thread, never audio.
    //
    // Why this half had to wait for B4. §4.5's rule is wired at three places —
    // twLevelProbe (proven in metering_test since B2), and the fast path plus
    // both stale fallbacks in AudioEngine::updateFrozenPage. The probe half
    // could be forced with a synthetic component; the RT half could not, because
    // "a page reaches the RT callback" needs a real engine, and until B4 nothing
    // the engine could be pointed at was ever wider than one channel. It is now.
    //
    // WHAT MAKES THIS A REAL FORCING, not a staged one: the width changes with
    // NO content-epoch bump. So every cached page is still CURRENT by the epoch
    // rule and by validAspects — proposal 16's stale fallback would happily
    // serve it — and the width check is the only thing standing between the
    // audio thread and reading channelPtr(1) of a page that has one channel.
    {
        auto src = std::make_shared<WidthTone>(env);
        src->width.store(2);
        src->init();

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        constexpr length_t BLOCK = 512;
        std::vector<float> L(BLOCK), R(BLOCK);

        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { audible = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "width: a 2-channel graph plays");

        // THE WIDTH CHANGE, with no epoch bump: the frozen pages stay valid and
        // current, and only their geometry is now wrong.
        src->width.store(4);

        bool servedOldWidth = false, sawSilence = false;
        for (int i = 0; i < 40; ++i) {
            std::fill(L.begin(), L.end(), -1.0f);
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { servedOldWidth = true; break; }
            if (n == 0 || L[0] == 0.0f) sawSilence = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        CHECK(!servedOldWidth,
              "AC B4.5 (RT): a page whose width no longer matches its producer is "
              "NOT served to the audio thread");
        CHECK(sawSilence,
              "AC B4.5 (RT): the RT path falls back to silence for that page");

        // And it is not a permanent poisoning: bumping the epoch lets the
        // readahead re-freeze at the new width, and audio returns.
        src->bumpContentEpoch();
        bool recovered = false;
        for (int i = 0; i < 500 && !recovered; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { recovered = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(recovered,
              "AC B4.5 (RT): re-freezing at the new width restores audio");
        CHECK(src->widestPageSeen.load() == 4,
              "…and the pages the readahead froze really were 4 channels wide");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // Proposal 36 B5 — pullBlock() serves N CHANNELS, and applies the §4.4
    // clamp when asked for more than the page has.
    //
    // This is the playback half of "the sink goes wide". Until B5 pullBlock
    // took (outL, outR) and filled BOTH from channelPtr(0), so a 4-channel
    // graph and a mono one produced the same two buffers. The three assertions
    // below separate the three things that could still be wrong: that the
    // channels arrive at all, that they arrive in the RIGHT ORDER (a ladder,
    // not merely "different"), and that a request wider than the page degrades
    // by the clamp rather than by reading out of bounds.
    {
        auto src = std::make_shared<WidthTone>(env);
        src->width.store(4);
        src->ladder.store(true);          // channel c == amp/(c+1)
        src->init();

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        CHECK(engine.graphChannels() == 4,
              "B5: the engine reports the graph's width (4)");

        constexpr length_t BLOCK = 512;
        // Ask for SIX buffers from a four-channel page: channels 4 and 5 must
        // come back as channel 3 (the clamp), not as garbage and not as zero.
        constexpr std::size_t ASK = 6;
        std::vector<std::vector<float>> bufs(ASK, std::vector<float>(BLOCK, -1.0f));
        std::vector<float *> chans(ASK);
        for (std::size_t c = 0; c < ASK; ++c) chans[c] = bufs[c].data();

        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = engine.pullBlock(chans.data(), ASK, BLOCK);
            if (n == BLOCK && bufs[0][0] == 0.25f) { audible = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "B5: a 4-channel graph plays");

        const float want[4] = { 0.25f, 0.125f, 0.25f / 3.0f, 0.0625f };
        bool ladderOk = audible;
        for (std::size_t c = 0; c < 4 && ladderOk; ++c)
            for (length_t i = 0; i < BLOCK && ladderOk; ++i)
                ladderOk = std::fabs(bufs[c][i] - want[c]) < 1e-6f;
        CHECK(ladderOk,
              "B5: destination channel c carries PAGE channel c (a 6 dB ladder, "
              "in order) — not channel 0 four times");

        bool clampOk = audible;
        for (std::size_t c = 4; c < ASK && clampOk; ++c)
            for (length_t i = 0; i < BLOCK && clampOk; ++i)
                clampOk = std::fabs(bufs[c][i] - want[3]) < 1e-6f;
        CHECK(clampOk,
              "B5: asking for more channels than the page has yields its LAST "
              "channel (the §4.4 clamp), never an out-of-bounds read");

        // …and a MONO page asked for two buffers gives the same audio on both:
        // "mono plays on every channel", which is what keeps a mono project
        // audible on a stereo device.
        src->ladder.store(false);
        src->width.store(1);
        src->bumpContentEpoch();
        std::vector<float> L(BLOCK, -1.0f), R(BLOCK, -1.0f);
        bool mono = false;
        for (int i = 0; i < 500 && !mono; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) { mono = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        bool bothOk = mono;
        for (length_t i = 0; i < BLOCK && bothOk; ++i) bothOk = (L[i] == R[i]);
        CHECK(mono && bothOk,
              "B5: a width-1 graph fans out to every destination channel");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // Proposal 36 B5 — THE DEVICE MONITORING RULE, asserted without a device.
    //
    //     L = ch0;  R = (projectWidth >= 2) ? ch1 : ch0
    //
    // and that pair meets the device's channel count as it always has. The rule
    // is a pure function in twspeaker.h for exactly this reason: "a width-6
    // graph reaching a stereo device yields exactly ch0 and ch1" is a one-line
    // assertion here and would need a real backend, a PlaybackContext and a
    // paced pump anywhere else.
    //
    // What this stops: a future refactor quietly fanning project channel 2 into
    // the right output, or a "positional" mapping that silently starts feeding
    // a 6-channel device six project channels. Monitoring is stereo, on
    // purpose; the DROPPING of channels 2..N is the decision, not an accident,
    // and it is confined to the device — a render still writes all N (that is
    // RenderSession, which shares no code with this, and render_test's
    // 6-channel case is where it is asserted).
    {
        const std::size_t N = 8;
        std::vector<std::vector<float>> src(6, std::vector<float>(N));
        std::vector<const float *> ptr(6);
        for (std::size_t c = 0; c < 6; ++c) {
            for (std::size_t i = 0; i < N; ++i)
                src[c][i] = 0.1f * (float)(c + 1);      // channel c == 0.1*(c+1)
            ptr[c] = src[c].data();
        }

        CHECK(twmonitor::pullChannels(1) == 1 &&
              twmonitor::pullChannels(2) == 2 &&
              twmonitor::pullChannels(6) == 2 &&
              twmonitor::pullChannels(8) == 2,
              "B5 device rule: monitoring pulls 1 channel from a mono project "
              "and exactly 2 from every wider one");

        // width 6 -> a STEREO device: L = ch0 (0.1), R = ch1 (0.2). Channels
        // 2..5 (0.3..0.6) must appear nowhere.
        std::vector<float> dev2(N * 2, -1.0f);
        twmonitor::interleave(dev2.data(), N, 2, ptr.data(), twmonitor::pullChannels(6));
        bool ok2 = true;
        for (std::size_t i = 0; i < N && ok2; ++i)
            ok2 = (dev2[i * 2] == 0.1f) && (dev2[i * 2 + 1] == 0.2f);
        CHECK(ok2,
              "AC B5 device rule: a 6-channel project on a STEREO device is "
              "exactly ch0/ch1; channels 2..5 are dropped at the device");

        // width 6 -> a SIX-channel device: still the pair, alternating, which
        // is what the device mapping has always done. NOT ch0..ch5.
        std::vector<float> dev6(N * 6, -1.0f);
        twmonitor::interleave(dev6.data(), N, 6, ptr.data(), twmonitor::pullChannels(6));
        bool ok6 = true;
        for (std::size_t i = 0; i < N && ok6; ++i)
            for (unsigned c = 0; c < 6 && ok6; ++c)
                ok6 = (dev6[i * 6 + c] == ((c % 2 == 0) ? 0.1f : 0.2f));
        CHECK(ok6,
              "AC B5 device rule: a 6-channel project on a 6-channel device is "
              "STILL the ch0/ch1 pair — monitoring is stereo, so channel 2 does "
              "not reach output 2");

        // width 1 -> stereo device: standard mono-to-stereo, L == R == ch0.
        std::vector<float> devMono(N * 2, -1.0f);
        twmonitor::interleave(devMono.data(), N, 2, ptr.data(), twmonitor::pullChannels(1));
        bool okM = true;
        for (std::size_t i = 0; i < N && okM; ++i)
            okM = (devMono[i * 2] == 0.1f) && (devMono[i * 2 + 1] == 0.1f);
        CHECK(okM, "AC B5 device rule: a MONO project is L = R = ch0");

        // width 2 -> stereo device: itself.
        std::vector<float> devSt(N * 2, -1.0f);
        twmonitor::interleave(devSt.data(), N, 2, ptr.data(), twmonitor::pullChannels(2));
        bool okS = true;
        for (std::size_t i = 0; i < N && okS; ++i)
            okS = (devSt[i * 2] == 0.1f) && (devSt[i * 2 + 1] == 0.2f);
        CHECK(okS, "AC B5 device rule: a STEREO project is L = ch0, R = ch1");
    }

    // ------------------------------------------------------------------
    // THE RESAMPLING BRANCH OF pullBlock(), PER CHANNEL — the coverage hole.
    //
    // Every headless run in this repo has device rate == project rate. The
    // capture backend honours whatever rate the app asks for
    // (CaptureBackend::openDevice: `if (preferredRate != 0) config_.sampleRate =
    // preferredRate`), so passthrough_ is true in every qxa case, in
    // render_test and in every case above — and pullBlock's `if (!passthrough_)`
    // half had never been executed by any test in the tree. On real hardware it
    // is the COMMON path: WASAPI shared mode is locked to the OS mix rate, so a
    // 44.1 kHz project on a 48 kHz endpoint (or the reverse) resamples on every
    // single callback.
    //
    // The assertion is per channel and in both directions, because the two
    // halves of the branch index `resampleBuf_` by a stride and the failure
    // mode of getting that wrong is not "wrong pitch" — it is one destination
    // channel carrying silence or another channel's audio, i.e. exactly the
    // "plays on the left only" shape. A constant tone resamples to the same
    // constant under linear interpolation, so the expected value is a closed
    // form rather than a tolerance.
    {
        struct RateCase { std::uint32_t in, out; const char *name; };
        const RateCase rates[] = {
            { 48000, 44100, "48k project -> 44.1k device (downsample)" },
            { 44100, 48000, "44.1k project -> 48k device (upsample)" },
        };

        for (const RateCase &rc : rates) {
            // --- width 2: the ladder must arrive per channel, in order -----
            {
                auto src = std::make_shared<WidthTone>(env);
                src->width.store(2);
                src->ladder.store(true);          // ch0 = 0.25, ch1 = 0.125
                src->init();

                audio::AudioEngine engine(src, rc.in);
                engine.configureResampling(rc.in, rc.out);
                engine.startReadahead();

                constexpr length_t BLOCK = 512;
                std::vector<float> L(BLOCK, -1.0f), R(BLOCK, -1.0f);

                bool audible = false;
                for (int i = 0; i < 500 && !audible; ++i) {
                    length_t n = pullLR(engine, L, R, BLOCK);
                    if (n == BLOCK && std::fabs(L[0] - 0.25f) < 1e-6f) audible = true;
                    else std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                char msg[256];
                std::snprintf(msg, sizeof(msg),
                              "resample %s: a width-2 graph plays", rc.name);
                CHECK(audible, msg);

                bool ch0ok = audible, ch1ok = audible;
                float ch1first = R[0], ch1worst = R[0];
                for (length_t i = 0; i < BLOCK; ++i) {
                    if (std::fabs(L[i] - 0.25f)  >= 1e-6f) ch0ok = false;
                    if (std::fabs(R[i] - 0.125f) >= 1e-6f) {
                        ch1ok = false;
                        if (std::fabs(R[i] - 0.125f) > std::fabs(ch1worst - 0.125f))
                            ch1worst = R[i];
                    }
                }
                std::snprintf(msg, sizeof(msg),
                              "resample %s: destination channel 0 carries page "
                              "channel 0", rc.name);
                CHECK(ch0ok, msg);
                std::snprintf(msg, sizeof(msg),
                              "resample %s: destination channel 1 carries page "
                              "channel 1 (want 0.125, got first=%.6f worst=%.6f) "
                              "-- NOT silence, NOT a copy of channel 0",
                              rc.name, (double)ch1first, (double)ch1worst);
                CHECK(ch1ok, msg);

                engine.stopReadahead();
            }

            // --- width 1: mono must still fan out to every destination -----
            {
                auto src = std::make_shared<WidthTone>(env);
                src->width.store(1);
                src->ladder.store(false);
                src->init();

                audio::AudioEngine engine(src, rc.in);
                engine.configureResampling(rc.in, rc.out);
                engine.startReadahead();

                constexpr length_t BLOCK = 512;
                std::vector<float> L(BLOCK, -1.0f), R(BLOCK, -1.0f);

                bool audible = false;
                for (int i = 0; i < 500 && !audible; ++i) {
                    length_t n = pullLR(engine, L, R, BLOCK);
                    if (n == BLOCK && std::fabs(L[0] - 0.25f) < 1e-6f) audible = true;
                    else std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                bool bothOk = audible;
                for (length_t i = 0; i < BLOCK && bothOk; ++i)
                    bothOk = (std::fabs(L[i] - 0.25f) < 1e-6f) && (L[i] == R[i]);
                char msg[256];
                std::snprintf(msg, sizeof(msg),
                              "resample %s: a width-1 graph fans out to every "
                              "destination channel (the mono-on-a-stereo-device "
                              "case)", rc.name);
                CHECK(bothOk, msg);

                engine.stopReadahead();
            }
        }
    }

    // ------------------------------------------------------------------
    // Live seek during playback (requestSeek): the RT pull thread adopts the
    // requested position without a restart/re-buffer, and playback resumes
    // from there. This is what click-to-seek routes through while playing.
    {
        auto src = std::make_shared<ToneComponent>(env);
        src->init();

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.startReadahead();

        constexpr length_t BLOCK = 512;
        std::vector<float> L(BLOCK), R(BLOCK);

        // Prime playback so the position has advanced away from 0.
        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) audible = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        for (int i = 0; i < 8; ++i) pullLR(engine, L, R, BLOCK);
        CHECK(audible && engine.currentPosition() > 0,
              "seek: playback running and advanced before the seek");

        // Forward live seek, page-aligned and far past the readahead frontier.
        const uint64_t TARGET = 4ull * (uint64_t)twOutputPage::FRAME_CAPACITY;
        engine.requestSeek(TARGET);
        // The very next pull adopts it (the RT pull is the sole writer of
        // currentPos_), even before any page at TARGET is frozen.
        pullLR(engine, L, R, BLOCK);
        uint64_t after = engine.currentPosition();
        CHECK(after >= TARGET && after < TARGET + 4 * BLOCK,
              "seek: RT pull adopts the requested position");

        // Playback resumes from the new position (tone flows again).
        bool resumed = false;
        for (int i = 0; i < 500 && !resumed; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == 0.25f) resumed = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(resumed && engine.currentPosition() > TARGET,
              "seek: playback resumes and advances from the sought position");

        // A backward live seek repositions just the same.
        engine.requestSeek(0);
        pullLR(engine, L, R, BLOCK);
        CHECK(engine.currentPosition() < TARGET,
              "seek: backward live seek repositions too");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // Cycle wrap INSIDE one page: the audio must restart at loopStart.
    //
    // The wrap in pullBlock rewrites the playhead (pos = loopStart) and clears
    // prevFrozenPage_, but it does not touch the page read cursor. When the loop
    // region fits inside a single 65536-frame page, updateFrozenPage(loopStart)
    // finds the very page it is already holding — so if the cursor were merely
    // CARRIED rather than derived, the RT thread would keep reading at the
    // pre-wrap offset while the playhead reported loopStart: wrong-position
    // audio on every single wrap. Each frame here names its own position, so the
    // assertion is what the listener would hear, not a proxy for it.
    {
        auto src = std::make_shared<RampComponent>(env);
        src->init();

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());

        constexpr length_t BLOCK = 4096;
        // Half a page: the wrap target lands inside the page already held.
        constexpr uint64_t LOOP_END = twOutputPage::FRAME_CAPACITY / 2;  // 32768
        static_assert(LOOP_END % BLOCK == 0,
                      "loop end must be block-aligned so the wrap falls on a "
                      "block boundary");
        constexpr int BLOCKS_TO_END = (int)(LOOP_END / BLOCK);

        engine.setLoopBoundaries(true, 0, LOOP_END);
        engine.startReadahead();

        std::vector<float> L(BLOCK), R(BLOCK);

        // Prime: wait for the readahead to freeze the first page.
        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] != 0.0f) audible = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "cycle: playback starts inside the loop region");

        // Put the playhead back on the loop start so the wrap is a known number
        // of blocks away. The next pullBlock adopts it.
        engine.requestSeek(0);

        // Walk up to the loop end, asserting position-exactness the whole way:
        // a post-wrap failure then cannot be blamed on the ramp itself.
        bool preWrapExact = true;
        int preWrapShort = 0;
        for (int b = 0; b < BLOCKS_TO_END; ++b) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n != BLOCK) { ++preWrapShort; break; }
            const uint64_t base = (uint64_t)b * BLOCK;
            for (length_t j = 0; j < BLOCK; ++j) {
                if (L[j] != rampVal((long long)(base + j))) {
                    preWrapExact = false;
                    break;
                }
            }
            if (!preWrapExact) break;
        }
        CHECK(preWrapShort == 0,
              "cycle: no dropout while playing up to the loop end");
        CHECK(preWrapExact,
              "cycle: pre-wrap frames decode to their own absolute positions");
        CHECK(engine.currentPosition() == LOOP_END,
              "cycle: playhead sits exactly on the loop end before wrapping");

        // THE WRAP. loopStart is inside the page still held, so this is the
        // fast path of updateFrozenPage — the branch that used to return
        // without re-deriving the cursor.
        length_t nWrap = pullLR(engine, L, R, BLOCK);
        CHECK(nWrap == BLOCK, "cycle: the wrapping block still produces frames");

        char msg[224];
        std::snprintf(msg, sizeof(msg),
                      "cycle: first post-wrap sample is loopStart's, not the "
                      "pre-wrap offset's (got %.4f, want %.4f, pre-wrap "
                      "offset would give %.4f)",
                      (double)L[0], (double)rampVal(0),
                      (double)rampVal((long long)LOOP_END));
        CHECK(nWrap == BLOCK && L[0] == rampVal(0), msg);

        bool wrapExact = (nWrap == BLOCK);
        for (length_t j = 0; j < nWrap && wrapExact; ++j)
            if (L[j] != rampVal((long long)j)) wrapExact = false;
        CHECK(wrapExact,
              "cycle: the whole post-wrap block replays from loopStart");

        // The product invariant behind all of the above: what is heard and what
        // the playhead reports are the same position.
        CHECK(engine.currentPosition() == BLOCK,
              "cycle: playhead and audio agree after the wrap");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // Cycle wrap ACROSS MULTIPLE PAGES (fix/loop-behaviour, issue h). The
    // single-page case above is BLIND TO THIS BY CONSTRUCTION: when the loop
    // fits inside one 65536-frame page, updateFrozenPage(loopStart) finds the
    // SAME page it is already holding, so the readahead's own window/demand
    // arithmetic around the wrap is never exercised at all — which is why
    // that case survived unchanged while this one shipped broken. Here the
    // loop spans THREE pages and playback is seeded NEAR THE LOOP END, so
    // loopStart_'s pages are untouched by ordinary forward playback: nothing
    // freezes them except EITHER the wrap actually happening OR the
    // readahead demanding them ahead of it (H1). The old readahead window
    // was purely linear in the playhead, so approaching loopEnd_ its whole
    // ~3s window was spent on pages PAST it that could never play, and no
    // page at loopStart_ was ever demanded before the wrap.
    {
        auto src = std::make_shared<RampComponent>(env);
        src->init();

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());

        constexpr length_t BLOCK = 4096;
        constexpr uint64_t LOOP_END = 3ull * twOutputPage::FRAME_CAPACITY;  // 196608
        static_assert(LOOP_END % BLOCK == 0,
                      "loop end must be block-aligned so the wrap falls on a "
                      "block boundary");
        // Four blocks short of the loop end: the wrap is close, but position
        // 0 (loopStart_) is a page and a half away from this seed and is
        // reached by NOTHING except the mechanism under test.
        const uint64_t SEEK_TARGET = LOOP_END - 4 * BLOCK;

        engine.setLoopBoundaries(true, 0, LOOP_END);
        // Adopted by the FIRST pull, before priming ever visits position 0 —
        // the point of seeding here rather than after: ordinary forward
        // playback from 0 would freeze loopStart_'s page "for free" and the
        // case would prove nothing.
        engine.requestSeek(SEEK_TARGET);
        engine.startReadahead();

        std::vector<float> L(BLOCK), R(BLOCK);

        bool audible = false;
        for (int i = 0; i < 500 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] != 0.0f) audible = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "multi-page cycle: playback starts near the loop end");
        CHECK(engine.currentPosition() >= SEEK_TARGET,
              "multi-page cycle: the seed seek landed before priming, not at 0");

        // Real wall-clock time for the BACKGROUND readahead thread to do its
        // pre-fetching (many 20ms ticks) — this is exactly what H1 buys.
        // Without it no amount of waiting here would help, because a
        // purely-linear readahead never looks past loopEnd_ at all.
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        // Walk across the wrap. A miss costs at least one whole block of
        // silence; the pre-fix failure (frontier collapsed by the jump
        // detector, nothing pre-fetched at loopStart_) costs a great deal
        // more, because recovery then means a COLD re-freeze from a
        // discontinuity. rampVal() is never exactly 0, so a 0.0f sample is
        // unambiguously a miss, not merely a quiet ramp value.
        constexpr int BLOCKS_TO_WALK = 40;   // comfortably past the wrap
        length_t silentOrShortFrames = 0;
        length_t framesSeen = 0;
        bool sawWrap = false;
        for (int b = 0; b < BLOCKS_TO_WALK; ++b) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n < BLOCK) silentOrShortFrames += (BLOCK - n);
            for (length_t j = 0; j < n; ++j) {
                if (L[j] == 0.0f) ++silentOrShortFrames;
                ++framesSeen;
            }
            if (n > 0 && L[0] == rampVal(0)) sawWrap = true;
        }

        CHECK(sawWrap, "multi-page cycle: the wrap to loopStart is actually "
                       "reached within the walked window");
        // H3's bound, restated for this harness: the house bound for a live
        // lane is 1024 frames (CLAUDE.md); this allows a few blocks of
        // scheduling margin on a loaded box while remaining an order of
        // magnitude below what an unfixed frontier collapse measures.
        char gapMsg[192];
        std::snprintf(gapMsg, sizeof(gapMsg),
                      "multi-page cycle: no more than 4096 silent/short "
                      "frames around the wrap (measured %lld of %lld seen)",
                      (long long)silentOrShortFrames, (long long)framesSeen);
        CHECK(silentOrShortFrames <= 4096, gapMsg);

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // Component-level: replacing a stale-frozen page keeps the pre-edit
    // page reachable (stalePredecessor) until the replacement is frozen.
    {
        auto src = std::make_shared<ToneComponent>(env);
        src->init();

        const length_t FULL = (length_t)twOutputPage::FRAME_CAPACITY;
        auto oldPage = src->freezePage(0, nullptr, 0, FULL, env.getSRate(),
                                       nullptr);
        CHECK(oldPage && oldPage->validAspects != 0 &&
                  oldPage->channelPtr(0)[0] == 0.25f,
              "initial page freezes with the original content");

        src->amp.store(0.75f);
        src->renderDelayMs.store(300);
        src->bumpContentEpoch();

        std::shared_ptr<twOutputPage> freshPage;
        std::thread rerender([&] {
            freshPage = src->freezePage(0, nullptr, 0, FULL, env.getSRate(),
                                        nullptr);
        });

        // The re-freeze replaces the map entry with a placeholder right away,
        // then spends 300ms rendering; observe the entry inside that window.
        std::shared_ptr<twOutputPage> placeholder;
        for (int i = 0; i < 200; ++i) {
            placeholder = src->getPageIfExists(0);
            if (placeholder && placeholder.get() != oldPage.get()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(placeholder && placeholder.get() != oldPage.get(),
              "re-freeze replaces the stale map entry with a placeholder");
        CHECK(placeholder && placeholder->validAspects == 0,
              "placeholder is not yet frozen while its render runs");
        auto predecessor = placeholder
            ? std::atomic_load(&placeholder->stalePredecessor)
            : std::shared_ptr<twOutputPage>{};
        CHECK(predecessor.get() == oldPage.get(),
              "placeholder keeps the pre-edit page reachable while rendering");

        rerender.join();
        CHECK(freshPage && freshPage->validAspects != 0 &&
                  freshPage->channelPtr(0)[0] == 0.75f,
              "re-frozen page carries the post-edit content");
        CHECK(freshPage &&
                  std::atomic_load(&freshPage->stalePredecessor) == nullptr,
              "pre-edit page is released once the replacement is frozen");
    }

    // ------------------------------------------------------------------
    // Position-coded playback under the SCHEDULER: what comes out of
    // pullBlock() must be the audio that belongs at the position the engine
    // says it is at.
    //
    // This is the first time the RT adoption ladder and the demand scheduler
    // are driven together from a unit test. Everything above proves the engine
    // produces frames (amplitude, no dropout, position arithmetic); none of it
    // could catch the engine serving the RIGHT-LOOKING audio from the WRONG
    // position, because a constant tone has nothing to say about where it came
    // from. The staircase does.
    {
        auto src = std::make_shared<PositionCodedComponent>(env);
        src->init();

        // Declared before the engine: AudioEngine only BORROWS the scheduler
        // pointer, so the revalidator has to outlive it.
        CapturePagePool pool(64);
        CaptureRevalidator reval(&pool, 4);

        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        engine.setScheduler(&reval);   // must precede startReadahead()
        engine.startReadahead();

        // Pull exactly one encoded block at a time: starting from 0 that keeps
        // every window inside one block, which is where the encoding decodes
        // exactly. A window straddling a boundary is DETECTED (low confidence)
        // rather than mis-decoded, and skipped below.
        constexpr length_t BLOCK = (length_t)tw::poscode::kBlockFrames;
        std::vector<float> L((size_t)BLOCK), R((size_t)BLOCK);

        bool audible = false;
        for (int i = 0; i < 1000 && !audible; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && !decodeFloats(L.data(), n).silent) audible = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(audible, "coded: scheduler-driven playback produces audio");

        int checked = 0, wrongPosition = 0, ambiguous = 0;
        for (int i = 0; i < 200 && checked < 8; ++i) {
            const uint64_t before = engine.currentPosition();
            const length_t n = pullLR(engine, L, R, BLOCK);
            if (n != BLOCK) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (before % (uint64_t)tw::poscode::kBlockFrames != 0) {
                continue;  // window straddles a block: nothing to conclude
            }
            const tw::poscode::Decode d = decodeFloats(L.data(), n);
            if (d.silent) continue;
            if (d.confidence < 100.0) { ++ambiguous; continue; }
            ++checked;
            if ((uint64_t)d.sourceFrame != before) {
                ++wrongPosition;
                printf("     pulled at position %llu but the audio decodes to "
                       "source frame %lld (block %lld, confidence %.1f)\n",
                       (unsigned long long)before, (long long)d.sourceFrame,
                       (long long)d.blockIndex, d.confidence);
            }
        }
        CHECK(checked >= 4,
              "coded: enough aligned blocks pulled to judge position");
        CHECK(wrongPosition == 0,
              "coded: pulled audio decodes to the engine's reported position");
        CHECK(ambiguous == 0,
              "coded: aligned windows decode unambiguously");

        // The scheduler really was the producer — if setScheduler() had been
        // ignored, the readahead would have frozen pages itself and the graph
        // node counter would sit at zero, and the checks above would still
        // pass. They are a position gate, not a plumbing gate; this is the
        // plumbing gate.
        CHECK(reval.graphStats().nodesExecuted > 0,
              "coded: pages came from the demand scheduler, not a local freeze");

        // A live seek must land on the audio OF the new position. This is the
        // assertion a seek-race regression trips: currentPosition() reports the
        // target the moment the RT pull adopts it, so a position-blind test sees
        // a correct seek even when the audio being served still belongs to the
        // old position.
        const uint64_t TARGET = 8ull * (uint64_t)twOutputPage::FRAME_CAPACITY;
        static_assert(twOutputPage::FRAME_CAPACITY % tw::poscode::kBlockFrames == 0,
                      "a page boundary must also be a coded-block boundary, or "
                      "no post-seek window is decodable");
        engine.requestSeek(TARGET);

        bool seekAudioCorrect = false;
        int64_t lastDecoded = -1;
        double lastConfidence = 0.0;
        for (int i = 0; i < 1000 && !seekAudioCorrect; ++i) {
            const uint64_t before = engine.currentPosition();
            const length_t n = pullLR(engine, L, R, BLOCK);
            if (n != BLOCK || before < TARGET
                || before % (uint64_t)tw::poscode::kBlockFrames != 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            const tw::poscode::Decode d = decodeFloats(L.data(), n);
            if (d.silent || d.confidence < 100.0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            lastDecoded = d.sourceFrame;
            lastConfidence = d.confidence;
            seekAudioCorrect = ((uint64_t)d.sourceFrame == before);
            if (!seekAudioCorrect) break;   // wrong audio: report, do not retry
        }
        if (!seekAudioCorrect) {
            printf("     after seek to %llu: decoded source frame %lld "
                   "(confidence %.1f)\n", (unsigned long long)TARGET,
                   (long long)lastDecoded, lastConfidence);
        }
        CHECK(seekAudioCorrect,
              "coded: after a live seek the audio belongs to the new position");

        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // The seek/freeze race, head-on: freezes running while the PUBLIC seek
    // path is hammered.
    //
    // A page freeze positions its component itself — freezePage_nolock does
    // reset()/restore, then seekTo(page->startPosition), then renderFrames() —
    // and serializes that on cursorMutex_. An outside seek takes a DIFFERENT
    // lock, so one landing between that seekTo and the render rewrites the
    // cursor the render is about to read: the whole 65536-frame page comes out
    // as the audio of the SEEK TARGET, cached under (and served for) its
    // original startPos, stamped valid and current. Nothing downstream can
    // notice — the page looks perfectly well-formed.
    //
    // Which is why this assertion needs position-coded content: it decodes
    // every page that came out of the storm and demands that each one carry the
    // audio of ITS OWN startPosition. AudioEngine::seekTo() is the hammer
    // because it is the seek entry point playback actually used, and the one
    // that used to cascade into the graph.
    {
        auto src = std::make_shared<PositionCodedComponent>(env);
        src->init();
        // Widen the seekTo→render window. Without this the race is real but
        // narrow (a page render is a few ms); with it a hammering seeker lands
        // inside essentially every freeze.
        src->renderDelayMs.store(2);

        // The engine is here only to own the seek entry point. No readahead is
        // started: this test drives the freezes itself, so nothing else
        // competes for pages and every produced page is accounted for.
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());

        constexpr int FREEZERS = 4;
        constexpr int ROUNDS   = 60;
        const length_t FULL = (length_t)twOutputPage::FRAME_CAPACITY;
        static_assert(twOutputPage::FRAME_CAPACITY % tw::poscode::kBlockFrames == 0,
                      "a page must span whole coded blocks or it cannot be "
                      "decoded window by window");

        // Distinct page positions in play. Capped so every probed window falls
        // inside the encoding's candidate range: decodeBuffer() only sweeps
        // kDefaultBlocks bins, so a window past that decodes to the wrong block
        // with low confidence — an artefact of the fixture's extent, not of the
        // engine, and it would make the storm unreadable.
        constexpr int SPREAD =
            (int)((tw::poscode::kDefaultBlocks * tw::poscode::kBlockFrames)
                  / (int64_t)twOutputPage::FRAME_CAPACITY);
        static_assert(SPREAD >= 4, "too few in-range page positions to storm");

        std::atomic<bool> stop{false};
        std::mutex collectMutex;
        std::vector<std::shared_ptr<twOutputPage>> produced;

        std::thread seeker([&] {
            uint64_t k = 0;
            while (!stop.load(std::memory_order_relaxed)) {
                // Sweep the same page positions the freezers use, so a leaked
                // cascade lands on a plausible-but-wrong position rather than
                // somewhere obviously out of range.
                engine.seekTo((++k % SPREAD) * (uint64_t)FULL);
            }
        });

        std::vector<std::thread> freezers;
        for (int t = 0; t < FREEZERS; ++t) {
            freezers.emplace_back([&, t] {
                std::vector<std::shared_ptr<twOutputPage>> mine;
                for (int r = 0; r < ROUNDS; ++r) {
                    const offset_t startPos =
                        (offset_t)((r * FREEZERS + t) % SPREAD) * (offset_t)FULL;
                    auto p = src->freezePage(startPos, nullptr, 0, FULL,
                                             env.getSRate(), nullptr);
                    if (p && p->validAspects != 0 && p->validFrames > 0)
                        mine.push_back(p);
                    // Force a genuine render next round instead of a cache hit:
                    // a cached page proves nothing about the race.
                    src->bumpContentEpoch();
                }
                std::lock_guard<std::mutex> lk(collectMutex);
                for (auto &p : mine) produced.push_back(std::move(p));
            });
        }
        for (auto &th : freezers) th.join();
        stop.store(true, std::memory_order_relaxed);
        seeker.join();

        // Decode two windows per page — the head, and one a third of the way in
        // — so a page that is only partly displaced is caught too.
        const int64_t PROBES[] = { 0, 8 * (int64_t)tw::poscode::kBlockFrames };
        int decoded = 0, displaced = 0, ambiguous = 0;
        int64_t firstBadAt = -1, firstBadTo = -1, firstBadWindow = -1;

        for (const auto &p : produced) {
            for (int64_t off : PROBES) {
                if (off + (int64_t)tw::poscode::kBlockFrames > (int64_t)p->validFrames)
                    continue;
                const tw::poscode::Decode d = decodeFloats(
                    p->channelPtr(0) + off, (int64_t)tw::poscode::kBlockFrames);
                if (d.silent || d.confidence < 100.0) { ++ambiguous; continue; }
                ++decoded;
                const int64_t expect = (int64_t)p->startPosition + off;
                if (d.sourceFrame != expect) {
                    ++displaced;
                    if (firstBadAt < 0) {
                        firstBadAt     = expect;
                        firstBadTo     = d.sourceFrame;
                        firstBadWindow = off;
                    }
                }
            }
        }

        if (displaced) {
            printf("     %d of %d decoded windows carry the wrong position; "
                   "first: page window at source frame %lld decodes to %lld "
                   "(probe offset %lld)\n",
                   displaced, decoded, (long long)firstBadAt,
                   (long long)firstBadTo, (long long)firstBadWindow);
        }
        CHECK(src->renderCalls.load() >= FREEZERS * ROUNDS / 2,
              "seek storm: the freezers really rendered (not served from cache)");
        CHECK(decoded >= FREEZERS * ROUNDS,
              "seek storm: enough pages decoded to judge");
        CHECK(ambiguous == 0, "seek storm: every probed window decodes cleanly");
        CHECK(displaced == 0,
              "seek storm: every frozen page carries the audio of its OWN "
              "start position");
    }

    // ==================================================================
    // PROPOSAL 21 L1a — the live lane engine.
    //
    // AC3 (the ring gate + the master-shape precondition), AC1 (the speaker's
    // two-lane transitions), AC2 (the synthetic-plan harness) and AC4 (the
    // ownership guard). The order matters in one respect only: the AC2 harness
    // MARKS ITS THREAD as the live pump, and that marker is sticky, so it runs
    // on a thread of its own and every frozen render it is compared against is
    // done here, on main, where the render policy is still Any.
    // ==================================================================

    // --- AC3a: the RT sum, as a pure function --------------------------
    {
        printf("\n=== 21 L1a AC3: the epoch-gated ring sum ===\n");

        constexpr std::size_t N = 8;
        std::vector<float> ring(2 * N, 0.5f);
        twLiveRingEntry e;
        e.startPos  = 1024;
        e.frames    = (std::uint32_t)N;
        e.channels  = 2;
        e.data      = ring.data();
        e.stride    = N;
        e.playing   = true;

        std::vector<float> a(N, 0.0f), b(N, 0.0f);
        float *outs[2] = { a.data(), b.data() };
        auto clear = [&] { std::fill(a.begin(), a.end(), 0.0f);
                           std::fill(b.begin(), b.end(), 0.0f); };

        twLiveMixState st;   // fadeFrames 0 == a plain sum

        // (1) POSITION. The block was rendered for frame 1024; the RT is on 2048.
        {
            clear();
            twLiveMixGate g; g.wantPos = 2048; g.haveRoot = true; g.rootEpoch = 100;
            const twLiveMixOutcome oc = twlive::mixRing(outs, 2, N, e, g, st);
            CHECK(oc == twLiveMixOutcome::PositionMismatch,
                  "L1a AC3: a ring entry stamped for another frame is NOT summed");
            CHECK(a[0] == 0.0f && b[0] == 0.0f,
                  "L1a AC3: ...and the output is left silent, not approximated");
        }

        // (2) ARM. flipEpoch 100: a root page older than the wiring bump still
        //     CONTAINS the armed track, so summing would double it.
        {
            clear();
            e.flipEpoch = 100; e.flipEpochPrime = 0;
            twLiveMixGate g; g.wantPos = 1024; g.haveRoot = true; g.rootEpoch = 99;
            CHECK(twlive::mixRing(outs, 2, N, e, g, st) ==
                      twLiveMixOutcome::EpochNotYetFlipped,
                  "L1a AC3 arm: rootEpoch < flipEpoch => NOT summed");
            CHECK(a[0] == 0.0f, "L1a AC3 arm: ...silent while the flip is pending");

            clear();
            g.rootEpoch = 100;
            CHECK(twlive::mixRing(outs, 2, N, e, g, st) == twLiveMixOutcome::Summed,
                  "L1a AC3 arm: rootEpoch == flipEpoch => summed");
            CHECK(a[0] == 0.5f && b[0] == 0.5f,
                  "L1a AC3 arm: ...and every channel carries the ring");
        }

        // (3) DISARM (the mirror). flipEpoch' 200: a root page older than the
        //     re-wiring still LACKS the track, so the ring must keep filling
        //     the hole until the re-summed page lands.
        {
            clear();
            e.flipEpoch = 100; e.flipEpochPrime = 200;
            twLiveMixGate g; g.wantPos = 1024; g.haveRoot = true; g.rootEpoch = 150;
            CHECK(twlive::mixRing(outs, 2, N, e, g, st) == twLiveMixOutcome::Summed,
                  "L1a AC3 disarm: rootEpoch < flipEpoch' => STILL summed");
            CHECK(a[0] == 0.5f, "L1a AC3 disarm: ...the hole is filled");

            clear();
            g.rootEpoch = 200;
            CHECK(twlive::mixRing(outs, 2, N, e, g, st) == twLiveMixOutcome::EpochResummed,
                  "L1a AC3 disarm: the re-summed page lands => the ring stops");
            CHECK(a[0] == 0.0f, "L1a AC3 disarm: ...and stops exactly then");
        }

        // (4) STOPPED: no root page at all, so out = ring whatever the epochs.
        {
            clear();
            e.flipEpoch = 100; e.flipEpochPrime = 0;
            twLiveMixGate g; g.wantPos = 1024; g.haveRoot = false; g.rootEpoch = 0;
            CHECK(twlive::mixRing(outs, 2, N, e, g, st) == twLiveMixOutcome::Summed,
                  "L1a AC3 stopped: with no root page the ring is the output");
        }

        // (5) THE CROSSFADE. 8 frames of ramp over an 8-frame block: the first
        //     sample is 0 and the last is 7/8 of the entry.
        {
            clear();
            e.flipEpoch = 0; e.flipEpochPrime = 0;
            twLiveMixState fade; fade.fadeFrames = (std::uint32_t)N;
            twLiveMixGate g; g.wantPos = 1024; g.haveRoot = false;
            twlive::mixRing(outs, 2, N, e, g, fade);
            CHECK(a[0] == 0.0f, "L1a AC3 fade-in: the first frame is silent");
            CHECK(std::fabs(a[N - 1] - 0.5f * 7.0f / 8.0f) < 1e-6f,
                  "L1a AC3 fade-in: the ramp is linear across the block");
            CHECK(fade.fadeDone == (std::uint32_t)N,
                  "L1a AC3 fade-in: the ramp is complete after one block");
            clear();
            fade.fadingOut = true; fade.fadeDone = 0;
            twlive::mixRing(outs, 2, N, e, g, fade);
            CHECK(a[0] == 0.5f && std::fabs(a[N - 1] - 0.5f / 8.0f) < 1e-6f,
                  "L1a AC3 fade-out: the mirror ramp");
        }

        // (6) The SPSC ring itself: FIFO, stamped, and full means DROP.
        {
            twLiveMixRing r;
            r.reset(1, 4, 2);
            float *w0 = r.beginWrite();
            CHECK(w0 != nullptr, "L1a AC3 ring: beginWrite yields a block");
            for (int i = 0; i < 4; ++i) w0[i] = 1.0f;
            r.commit(0, 4, 0, 0, true);
            float *w1 = r.beginWrite();
            CHECK(w1 != nullptr && w1 != w0, "L1a AC3 ring: the second slot differs");
            r.commit(4, 4, 0, 0, true);
            CHECK(r.beginWrite() == nullptr && r.overruns() == 1,
                  "L1a AC3 ring: a full ring DROPS and counts, never blocks or grows");
            twLiveRingEntry got;
            CHECK(r.peek(got) && got.startPos == 0, "L1a AC3 ring: FIFO order");
            CHECK(r.pending() == 2, "L1a AC3 ring: pending() counts what is readable");
            r.pop();
            CHECK(r.peek(got) && got.startPos == 4, "L1a AC3 ring: ...and it advances");
            // The drop-past is the READER's, not a separate dropBefore(): a
            // stream consumer that is at frame 8 walks past everything behind
            // it on its way to what it wants (review fix 1).
            {
                std::vector<float> o(4, 0.0f);
                float *outs[1] = { o.data() };
                twLiveMixReader   rd;
                twLiveMixState    fs;
                twLiveMixGate     g; g.wantPos = 8; g.haveRoot = true;   // positional authority
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, 4, 8, g, r, rd, fs, st);
                CHECK(st.dropped == 1 && st.starved == 1 && !r.peek(got),
                      "L1a AC3 ring: a consumer past an entry DROPS it and counts");
            }
        }

        // (6b) QBX-448: THE ENGINE'S POSITION WITHOUT A ROOT PAGE (a full
        //      frozen miss under a Closure, playback inv. 27). A dead entry at
        //      the head (0..4, the RT already past it) and the block's own
        //      entry (4..8, carrying an ARM epoch a root page would refuse).
        //      `enginePos` reads by position: the dead entry is dropped, the
        //      right one played - and summed, since without a root page the
        //      epoch gate stays off. The in-order read (neither flag) plays
        //      the dead entry in its place, the stopped rule.
        {
            auto fill = [](twLiveMixRing &r) {
                r.reset(1, 4, 4);
                float *w0 = r.beginWrite();
                for (int i = 0; i < 4; ++i) w0[i] = 1.0f;   // dead
                r.commit(0, 4, 0, 0, true);
                float *w1 = r.beginWrite();
                for (int i = 0; i < 4; ++i) w1[i] = 2.0f;   // the right block
                r.commit(4, 4, 500, 0, true);
            };
            twLiveMixRing r;
            fill(r);
            std::vector<float> o(4, 0.0f);
            float *outs[1] = { o.data() };
            twLiveMixReader   rd;
            twLiveMixState    fs;
            twLiveMixGate     g; g.wantPos = 4; g.haveRoot = false; g.enginePos = true;
            twLiveStreamStats st;
            twlive::mixStream(outs, 1, 4, 4, g, r, rd, fs, st);
            twLiveRingEntry got;
            CHECK(st.dropped == 1 && st.summed == 1 && st.framesSummed == 4 &&
                      o[0] == 2.0f && o[3] == 2.0f && !r.peek(got),
                  "QBX-448 ring: with the engine's position and no root page the dead "
                  "head entry is DROPPED and the block's own entry plays, ungated");

            twLiveMixRing r2;
            fill(r2);
            std::fill(o.begin(), o.end(), 0.0f);
            twLiveMixReader rd2;
            twLiveMixState  fs2;
            twLiveMixGate   g2; g2.wantPos = 4; g2.haveRoot = false;
            twlive::mixStream(outs, 1, 4, 4, g2, r2, rd2, fs2, st);
            CHECK(st.dropped == 0 && o[0] == 1.0f && r2.peek(got) && got.startPos == 4,
                  "QBX-448 ring: control - the in-order read (no authority) plays the "
                  "dead entry there and keeps the right one");
        }

        // (7b) QBX-481 (inv. 32): ONE PULL, PAGES OF TWO EPOCHS. A 16-frame
        //      pull crosses page boundaries every 4 frames: the stale page
        //      (epoch 150, LACKS the departing track: 0.0), the re-summed one
        //      (201, HAS it: 1.0), stale again (proposal 16's fallback for the
        //      next page), re-summed again. The ring holds the tail (1.0, its
        //      entries' disarm epoch 201). The track must be 1.0 on EVERY
        //      frame: gated span by span, and in or out with the page at once.
        //      MEASURED as main did it (one verdict, the LAST page's epoch):
        //      the ring faded out over the stale span - a dip to 0.
        {
            auto fill = [](twLiveMixRing &r) {
                r.reset(1, 8, 8);
                for (int i = 0; i < 2; ++i) {
                    float *w = r.beginWrite();
                    for (int k = 0; k < 8; ++k) w[k] = 1.0f;
                    r.commit(i * 8, 8, 0, 201, true, 2);
                }
                r.setDisarmCut(201, 2);
            };
            const float page[16] = { 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1 };
            const twlive::twLiveServedSpan spans[4] = { { 4, 150 }, { 4, 201 }, { 4, 150 }, { 4, 201 } };
            auto run = [&](bool bySpan, std::uint32_t *hardOut) {
                twLiveMixRing r; fill(r);
                std::vector<float> o(page, page + 16);
                float *outs[1] = { o.data() };
                float *scratch[1] = { nullptr };
                twLiveMixReader rd; twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4;
                twLiveMixGate g; g.wantPos = 0; g.haveRoot = true; g.rootEpoch = 201;
                twLiveStreamStats st;
                if (bySpan)
                    *hardOut = twlive::mixStreamSpans(outs, scratch, 1, 16, 0, g, spans, 4,
                                                      r, rd, fs, st);
                else
                    twlive::mixStream(outs, 1, 16, 0, g, r, rd, fs, st);
                return o;
            };
            std::uint32_t hard = 0;
            const std::vector<float> o = run(true, &hard);
            int bad = 0;
            for (int i = 0; i < 16; ++i)
                if (std::fabs(o[i] - 1.0f) > 1e-6f) {
                    if (bad < 4) printf("     spans: frame %d got %.3f want 1.000\n", i, o[i]);
                    ++bad;
                }
            const std::vector<float> one = run(false, nullptr);
            int badOne = 0;
            for (int i = 0; i < 16; ++i) if (std::fabs(one[i] - 1.0f) > 1e-6f) ++badOne;
            printf("  QBX-481 spans: %d frames off by span (hard edges %u); %d off with one verdict\n",
                   bad, hard, badOne);
            CHECK(bad == 0 && hard == 3,
                  "QBX-481 (inv. 32): a pull over pages of two epochs is gated span by span, "
                  "the ring in or out with the page at each epoch edge - the departing track "
                  "neither doubled nor dropped on any frame");
            CHECK(badOne > 0,
                  "QBX-481 (inv. 32): control - one verdict from the last page's epoch drops it");
        }

        // (7c) QBX-485 (inv. 34): THE RETAKE WINDOW. A disarm handed its
        //      members back at epoch 201 (the cut); a seek then TOOK THEM BACK
        //      at 210: root pages of [201, 210) hold them, pages from 210 on
        //      lack them again. A tail entry (flux tag 7, gated on 201, or on
        //      none once taken back) is right over a page that lacks them and
        //      wrong over one that holds them - every frame, across a pull
        //      that crosses both edges. Another flip's entry (tag 9) is not
        //      the window's.
        {
            auto entry = [](std::uint64_t prime, std::uint64_t tag) {
                static float buf[4] = { 1, 1, 1, 1 };
                twLiveRingEntry e; e.startPos = 0; e.frames = 4; e.channels = 1;
                e.data = buf; e.stride = 4; e.flipEpochPrime = prime; e.planGen = 3; e.fluxTag = tag;
                return e;
            };
            auto verdict = [&](std::uint64_t prime, std::uint64_t tag, std::uint64_t root, bool win) {
                twLiveMixGate g; g.haveRoot = true; g.rootEpoch = root;
                if (win) { g.retakeN = 1; g.retakeFrom[0] = 201; g.retakeTo[0] = 210; g.retakeTag[0] = 7; }
                return twlive::gateEpoch(entry(prime, tag), g);
            };
            const bool ok =
                verdict(201, 7, 150, true) == twLiveMixOutcome::Summed &&
                verdict(201, 7, 205, true) == twLiveMixOutcome::EpochResummed &&
                verdict(201, 7, 212, true) == twLiveMixOutcome::Summed &&
                verdict(0, 7, 150, true) == twLiveMixOutcome::Summed &&
                verdict(0, 7, 205, true) == twLiveMixOutcome::EpochResummed &&
                verdict(0, 7, 212, true) == twLiveMixOutcome::Summed &&
                verdict(201, 9, 212, true) == twLiveMixOutcome::EpochResummed;
            const bool control = verdict(201, 7, 212, false) == twLiveMixOutcome::EpochResummed &&
                                 verdict(0, 7, 205, false) == twLiveMixOutcome::Summed;
            CHECK(ok,
                  "QBX-485 (inv. 34): under a retake window the departing members' entries are "
                  "summed over pages that lack them (before the disarm, after the take-back) "
                  "and refused over pages that hold them; another flip's are not the window's");
            CHECK(control,
                  "QBX-485 (inv. 34): control - without the window the taken-back tail is "
                  "dropped after the take-back and doubled inside the window");
            // THE ARM WINDOW [1, A): a page frozen before the members armed
            // (epoch 120 < A 130) still holds them - a tail entry (no arm gate
            // of its own) is refused there, summed over a page since the arm.
            {
                auto armWin = [&](std::uint64_t root, std::uint64_t prime) {
                    twLiveMixGate g; g.haveRoot = true; g.rootEpoch = root; g.retakeN = 1;
                    g.retakeFrom[0] = 1; g.retakeTo[0] = 130; g.retakeTag[0] = 7;
                    return twlive::gateEpoch(entry(prime, 7), g);
                };
                CHECK(armWin(120, 0) == twLiveMixOutcome::EpochResummed &&
                      armWin(140, 0) == twLiveMixOutcome::Summed &&
                      armWin(120, 201) == twLiveMixOutcome::EpochResummed &&
                      armWin(205, 201) == twLiveMixOutcome::EpochResummed &&
                      armWin(150, 201) == twLiveMixOutcome::Summed,
                      "QBX-485 (inv. 34): the ARM window - a tail entry is refused over a page "
                      "frozen before its members armed (it holds them), summed since the arm and "
                      "before the hand-back, refused after it");
            }
            // A lane whose output IS the flipping member has no flux layer:
            // its entries carry the tag whole (wholeTag) and are gated whole.
            {
                auto whole = [&](std::uint64_t root) {
                    twLiveMixGate g; g.haveRoot = true; g.rootEpoch = root; g.retakeN = 1;
                    g.retakeFrom[0] = 1; g.retakeTo[0] = 130; g.retakeTag[0] = 7;
                    twLiveRingEntry e = entry(0, 0); e.wholeTag = 7;
                    return twlive::gateEpoch(e, g);
                };
                twLiveMixRing r; r.reset(1, 4, 2);
                static float blk[4] = { 1, 1, 1, 1 };
                if (float *w = r.beginWrite()) std::copy(blk, blk + 4, w);
                r.commit(0, 4, 0, 0, true, 3, 0, 7);
                twLiveRingEntry pe; const bool got = r.peek(pe);
                CHECK(whole(120) == twLiveMixOutcome::EpochResummed &&
                      whole(140) == twLiveMixOutcome::Summed &&
                      got && pe.wholeTag == 7 && pe.fluxTag == 0 && pe.flux == nullptr,
                      "QBX-485 (inv. 34): an entry that IS the flux (wholeTag, no layer) is gated "
                      "whole by the windows, and the ring carries the tag without a flux layer");
            }
            // The same across one pull: pages 150 | 205 | 212 | 205 (lacks,
            // holds, lacks, holds); the ring's tail 1.0, the pages' copy 1.0.
            twLiveMixRing r; r.reset(1, 8, 8);
            for (int i = 0; i < 2; ++i) {
                float *w = r.beginWrite();
                for (int k = 0; k < 8; ++k) w[k] = 1.0f;
                float *fx = r.fluxWrite();
                for (int k = 0; k < 8; ++k) fx[k] = 1.0f;
                r.commit(i * 8, 8, 0, 201, true, 2, 7);
            }
            r.setDisarmCut(201, 2, 7);
            r.setRetake(201, 210, 7);
            const float page[16] = { 0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1 };
            const twlive::twLiveServedSpan spans[4] = { { 4, 150 }, { 4, 205 }, { 4, 212 }, { 4, 205 } };
            std::vector<float> o(page, page + 16);
            float *outs[1] = { o.data() };
            float *scratch[1] = { nullptr };
            twLiveMixReader rd; twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4;
            twLiveMixGate g; g.wantPos = 0; g.haveRoot = true; g.rootEpoch = 205;
            twLiveStreamStats st;
            const std::uint32_t hard = twlive::mixStreamSpans(outs, scratch, 1, 16, 0, g, spans, 4,
                                                              r, rd, fs, st);
            int bad = 0;
            for (int i = 0; i < 16; ++i)
                if (std::fabs(o[i] - 1.0f) > 1e-6f) {
                    if (bad < 4) printf("     retake spans: frame %d got %.3f want 1.000\n", i, o[i]);
                    ++bad;
                }
            printf("  QBX-485 retake spans: %d frames off (hard edges %u)\n", bad, hard);
            CHECK(bad == 0 && hard == 3,
                  "QBX-485 (inv. 34): a pull over pages on both sides of a take-back is gated "
                  "span by span, hard at each edge - the departing track neither doubled nor "
                  "dropped on any frame");
        }

        // (7) QBX-437: THE DISARM CUT and THE VERDICT-KEYED FADE, frame by
        //     frame. Two entries of the PREVIOUS plan (generation 1, an arm
        //     gate at 100 and no disarm epoch: queued before the pump adopted
        //     the tail) and two TAIL entries (generation 2, flipEpoch' 201),
        //     every sample 1.0. The disarm published the cut (201, 2) before
        //     its bump.
        {
            auto fill = [](twLiveMixRing &r) {
                r.reset(1, 4, 8);
                for (int i = 0; i < 4; ++i) {
                    float *w = r.beginWrite();
                    for (int k = 0; k < 4; ++k) w[k] = 1.0f;
                    const bool tail = i >= 2;
                    r.commit(i * 4, 4, 100, tail ? 201 : 0, true, tail ? 2 : 1);
                }
                r.setDisarmCut(201, 2);
            };
            auto play = [](twLiveMixRing &r, std::uint64_t rootEpoch, twLiveMixState &fs,
                           std::vector<float> &o) {
                o.assign(16, 0.0f);
                twLiveMixReader rd;
                for (int b = 0; b < 4; ++b) {
                    float *outs[1] = { o.data() + b * 4 };
                    twLiveMixGate g; g.wantPos = b * 4; g.haveRoot = true;
                    g.rootEpoch = rootEpoch;
                    twLiveStreamStats st;
                    twlive::mixStream(outs, 1, 4, b * 4, g, r, rd, fs, st);
                }
            };
            twLiveMixRing r;
            std::vector<float> o;

            // (a) the page served still LACKS the track (epoch 150 < 201):
            //     every entry, old and tail, is summed at full level - the
            //     tail fills the hole, and is NOT faded out for carrying a
            //     disarm epoch (fade running: fadeDone == fadeFrames).
            fill(r);
            twLiveMixState fa; fa.fadeFrames = 4; fa.fadeDone = 4;
            play(r, 150, fa, o);
            int bad = 0;
            for (float v : o) if (v != 1.0f) ++bad;
            CHECK(bad == 0, "QBX-437: before the re-summed page, old AND tail entries "
                            "are summed at full level (the departing track is not dropped)");

            // (b) the re-summed page is served (epoch 201): it HAS the track.
            //     The old entries are gated by the cut exactly like the tail:
            //     a 4-frame fade-out over the first refused entry, then
            //     nothing - never 1.0 on top of the page (the doubling).
            fill(r);
            twLiveMixState fb; fb.fadeFrames = 4; fb.fadeDone = 4;
            play(r, 201, fb, o);
            const float want[16] = { 1.0f, 0.75f, 0.5f, 0.25f, 0, 0, 0, 0,
                                     0, 0, 0, 0, 0, 0, 0, 0 };
            bad = 0;
            for (int i = 0; i < 16; ++i)
                if (std::fabs(o[i] - want[i]) > 1e-6f) {
                    if (bad < 4) printf("     cut: frame %d got %.3f want %.3f\n", i, o[i], want[i]);
                    ++bad;
                }
            CHECK(bad == 0, "QBX-437: on the re-summed page the entries queued BEFORE "
                            "the tail are cut too (one fade-out, then silence: no doubling)");
            CHECK(r.gated() == 4, "QBX-437: ...all four entries counted as gated");

            // (c) the cut covers only the generations before it: a LATER plan
            //     with no disarm epoch (the next arm) is summed as before.
            r.reset(1, 4, 8);
            float *w = r.beginWrite();
            for (int k = 0; k < 4; ++k) w[k] = 1.0f;
            r.commit(0, 4, 0, 0, true, 3);
            r.setDisarmCut(201, 2);
            {
                std::vector<float> oc(4, 0.0f);
                float *outs[1] = { oc.data() };
                twLiveMixReader rd; twLiveMixState fs;
                twLiveMixGate g; g.wantPos = 0; g.haveRoot = true; g.rootEpoch = 500;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, 4, 0, g, r, rd, fs, st);
                CHECK(st.summed == 1 && st.gated == 0,
                      "QBX-437: a plan published after the cut is not gated by it");
            }

            // (d) after a refusal the next summed entry FADES IN (the ring
            //     comes back from silence, never with a step).
            r.reset(1, 4, 8);
            for (int i = 0; i < 2; ++i) {
                float *wi = r.beginWrite();
                for (int k = 0; k < 4; ++k) wi[k] = 1.0f;
                r.commit(i * 4, 4, i == 0 ? 300 : 0, 0, true, 5);
            }
            {
                std::vector<float> od(8, 0.0f);
                twLiveMixReader rd; twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4;
                for (int b = 0; b < 2; ++b) {
                    float *outs[1] = { od.data() + b * 4 };
                    twLiveMixGate g; g.wantPos = b * 4; g.haveRoot = true; g.rootEpoch = 299;
                    twLiveStreamStats st;
                    twlive::mixStream(outs, 1, 4, b * 4, g, r, rd, fs, st);
                }
                CHECK(od[0] == 0.0f && od[3] == 0.0f && od[4] == 0.0f &&
                      std::fabs(od[5] - 0.25f) < 1e-6f && od[7] == 0.75f,
                      "QBX-437: an arm refusal is silence, and the next sum fades in");
            }
        }

        // (8) QBX-438: THE FLUX LAYER and THE PAGE HOLD. Every entry's full
        //     sum is 1.0 = a STEADY member at 0.5 plus a FLIPPING member (the
        //     flux) at 0.5. The gate's verdict applies to the flux alone: a
        //     refusal sums full - flux = the steady member, and the crossfade
        //     fades the flux alone. 4-frame fades.
        {
            auto put = [](twLiveMixRing &r, int pos, std::uint64_t fe, std::uint64_t fep,
                          std::uint64_t gen, std::uint64_t tag) {
                float *w = r.beginWrite();
                for (int k = 0; k < 4; ++k) w[k] = 1.0f;
                if (tag) { float *fx = r.fluxWrite(); for (int k = 0; k < 4; ++k) fx[k] = 0.5f; }
                r.commit(pos, 4, fe, fep, true, gen, tag);
            };
            auto play = [](twLiveMixRing &r, int blocks, std::uint64_t rootEpoch,
                           twLiveMixState &fs, std::vector<float> &o, twLiveStreamStats *sum) {
                o.assign((std::size_t)blocks * 4, 0.0f);
                twLiveMixReader rd;
                for (int b = 0; b < blocks; ++b) {
                    float *outs[1] = { o.data() + b * 4 };
                    twLiveMixGate g; g.wantPos = b * 4; g.haveRoot = true; g.rootEpoch = rootEpoch;
                    twLiveStreamStats st;
                    twlive::mixStream(outs, 1, 4, b * 4, g, r, rd, fs, st);
                    if (sum) { sum->split += st.split; sum->gated += st.gated; sum->summed += st.summed; }
                }
            };
            auto same = [](const std::vector<float> &o, const float *want, const char *what) {
                int bad = 0;
                for (std::size_t i = 0; i < o.size(); ++i)
                    if (std::fabs(o[i] - want[i]) > 1e-6f) {
                        if (bad < 4) printf("     %s: frame %d got %.4f want %.4f\n", what, (int)i, o[i], want[i]);
                        ++bad;
                    }
                return bad == 0;
            };
            twLiveMixRing r;
            std::vector<float> o;

            // (a) ARM, the page in hand still HAS the arriving member (epoch
            //     99 < 100): the steady member is summed, not refused with it.
            r.reset(1, 4, 8);
            put(r, 0, 100, 0, 5, 7);
            put(r, 4, 100, 0, 5, 7);
            {
                twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4;
                twLiveStreamStats sum;
                play(r, 1, 99, fs, o, &sum);
                const float w[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
                CHECK(same(o, w, "arm refused") && sum.split == 1 && sum.gated == 1,
                      "QBX-438: an arm refusal keeps the STEADY member (full - flux), counted split");
                // ...and the page that lacks it lands: the flux fades IN alone.
                std::vector<float> o2(4, 0.0f);
                float *outs[1] = { o2.data() };
                twLiveMixReader rd; rd.cursor = 0;
                twLiveMixGate g; g.wantPos = 4; g.haveRoot = true; g.rootEpoch = 100;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, 4, 4, g, r, rd, fs, st);
                const float w2[4] = { 0.5f, 0.625f, 0.75f, 0.875f };
                CHECK(same(o2, w2, "arm fade-in"),
                      "QBX-438: ...then the flux fades in over the steady member, never a step");
            }

            // (b) DISARM tail entries on the re-summed page (201): the flux
            //     fades OUT, the steady member stays at full level.
            r.reset(1, 4, 8);
            put(r, 0, 0, 201, 6, 7);
            put(r, 4, 0, 201, 6, 7);
            {
                twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4;
                play(r, 2, 201, fs, o, nullptr);
                const float w[8] = { 1.0f, 0.875f, 0.75f, 0.625f, 0.5f, 0.5f, 0.5f, 0.5f };
                CHECK(same(o, w, "disarm fade-out"),
                      "QBX-438: a disarm refusal fades the flux out and keeps the steady member");
            }

            // (c) THE CUT takes a queued entry's flux alone only when that
            //     flux is the departing members' (the tag); any other flux
            //     is gated whole, as before QBX-438.
            for (int match = 0; match < 2; ++match) {
                r.reset(1, 4, 8);
                put(r, 0, 0, 0, 1, 7);
                r.setDisarmCut(201, 2, match ? 7 : 9);
                twLiveMixState fs; fs.fadeFrames = 0;
                play(r, 1, 201, fs, o, nullptr);
                const float wm[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
                const float ww[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                CHECK(same(o, match ? wm : ww, match ? "cut, same flux" : "cut, other flux"),
                      match ? "QBX-438: the cut gates the departing members' flux alone"
                            : "QBX-438: a cut over another flip's flux gates the entry whole");
            }

            // (d) AN ARM ENTRY UNDER A CUT (a disarm before the arm's page
            //     landed) is right only between its two epochs.
            {
                twLiveRingEntry e; float buf[4] = { 1, 1, 1, 1 };
                e.startPos = 0; e.frames = 4; e.channels = 1; e.data = buf; e.stride = 4;
                e.flipEpoch = 100; e.planGen = 1;
                twLiveMixGate g; g.haveRoot = true; g.cutEpoch = 201; g.cutBeforeGen = 2;
                g.rootEpoch = 50;
                const bool before = twlive::gateEpoch(e, g) == twLiveMixOutcome::EpochNotYetFlipped;
                g.rootEpoch = 150;
                const bool between = twlive::gateEpoch(e, g) == twLiveMixOutcome::Summed;
                g.rootEpoch = 201;
                const bool after = twlive::gateEpoch(e, g) == twLiveMixOutcome::EpochResummed;
                CHECK(before && between && after,
                      "QBX-438: an arm entry under a disarm cut is summed only between the two epochs");
            }

            // (e) THE PAGE HOLD: entries of generation 1 (queued before the
            //     flip) are played over pages older than 300; the flip's own
            //     (generation 2) over any page.
            r.reset(1, 4, 8);
            put(r, 0, 0, 0, 1, 0);
            put(r, 4, 0, 0, 1, 0);
            put(r, 8, 300, 0, 2, 7);
            put(r, 12, 300, 0, 2, 7);
            r.setPageHold(300, 2);
            {
                twLiveMixReader rd;
                const std::uint64_t h0 = twlive::pageHoldFor(r, rd, 0, 4);
                const std::uint64_t h1 = twlive::pageHoldFor(r, rd, 6, 10);   // straddles
                const std::uint64_t h2 = twlive::pageHoldFor(r, rd, 8, 16);
                CHECK(h0 == 300 && h1 == 300 && h2 == 0,
                      "QBX-438: the hold covers exactly the callbacks that play pre-flip entries");
                // A hold that outlives its entries is dropped at the cap.
                std::uint64_t last = 1;
                for (int i = 0; i < 20000 && last != 0; ++i) last = twlive::pageHoldFor(r, rd, 0, 4);
                CHECK(last == 0 && r.holdTimeouts() >= 1,
                      "QBX-438: a hold is dropped (and counted) after kPageHoldMaxFrames");
                twLiveMixReader rd2;
                r.setRun(1);
                CHECK(twlive::pageHoldFor(r, rd2, 0, 4) == 0,
                      "QBX-438: an abandoned run's entries hold nothing");
                r.clearPageHolds();
            }

            // (f) QBX-455: THE FLUX'S FADE DOES NOT LEAK INTO A WHOLE ENTRY.
            //     The last entry of the old plan (generation 1, flux = the
            //     departing member, tag 7) is under the disarm cut and the
            //     re-summed page (201) is in hand: its flux fades out, the
            //     steady member stays. The next entry is the disarm plan's
            //     (generation 2): the departing member is gone, NO flux, the
            //     steady member alone at 0.5 - summed whole. It must be at
            //     full level from its first frame; main faded it in from 0
            //     (0, 0.125, 0.25, 0.375) on the fade the flux left.
            r.reset(1, 4, 8);
            put(r, 0, 0, 0, 1, 7);
            {
                float *w = r.beginWrite();
                for (int k = 0; k < 4; ++k) w[k] = 0.5f;
                r.commit(4, 4, 0, 0, true, 2, 0);
            }
            r.setDisarmCut(201, 2, 7);
            {
                twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4;
                twLiveStreamStats sum;
                std::uint32_t handoffs = 0;
                o.assign(8, 0.0f);
                twLiveMixReader rd;
                for (int b = 0; b < 2; ++b) {
                    float *outs[1] = { o.data() + b * 4 };
                    twLiveMixGate g; g.wantPos = b * 4; g.haveRoot = true; g.rootEpoch = 201;
                    twLiveStreamStats st;
                    twlive::mixStream(outs, 1, 4, b * 4, g, r, rd, fs, st);
                    sum.split += st.split; sum.gated += st.gated; sum.summed += st.summed;
                    handoffs += st.fluxHandoffs;
                }
                const float w[8] = { 1.0f, 0.875f, 0.75f, 0.625f, 0.5f, 0.5f, 0.5f, 0.5f };
                CHECK(same(o, w, "flux gated, then whole") && sum.split == 1 && sum.gated == 1 &&
                      sum.summed == 1,
                      "QBX-455: a whole entry after a gated split one keeps the steady member at "
                      "full level on its first frame");
                CHECK(handoffs == 1 && r.fluxHandoffs() == 1,
                      "QBX-455: ...and the hand-off from the flux's fade is counted (fluxHandoffs)");
            }
            //     The same with the flux cut in the MIDDLE of its fade-out
            //     (the split entry ends 2 frames into the ramp): the whole
            //     entry still starts at unity, not on the flux's ramp.
            r.reset(1, 4, 8);
            put(r, 0, 0, 0, 1, 7);
            {
                float *w = r.beginWrite();
                for (int k = 0; k < 4; ++k) w[k] = 0.5f;
                r.commit(4, 4, 0, 0, true, 2, 0);
            }
            r.setDisarmCut(201, 2, 7);
            {
                twLiveMixState fs; fs.fadeFrames = 8; fs.fadeDone = 8;
                o.assign(8, 0.0f);
                twLiveMixReader rd;
                float *outs[1] = { o.data() };
                twLiveMixGate g; g.wantPos = 0; g.haveRoot = true; g.rootEpoch = 201;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, 8, 0, g, r, rd, fs, st);
                const float w[8] = { 1.0f, 0.9375f, 0.875f, 0.8125f, 0.5f, 0.5f, 0.5f, 0.5f };
                CHECK(same(o, w, "flux cut mid-fade, then whole"),
                      "QBX-455: a whole entry after a flux fade-out cut mid-ramp starts at unity");
            }
            //     THE ARM SEAM STILL WINS (QBX-444): a fade-in restarted after
            //     a split span (restartFadeIn) fades a whole entry in from 0.
            r.reset(1, 4, 8);
            put(r, 0, 0, 0, 1, 0);
            {
                twLiveMixState fs; fs.fadeFrames = 4; fs.fadeDone = 4; fs.fluxScope = true;
                fs.restartFadeIn();
                play(r, 1, 201, fs, o, nullptr);
                const float w[4] = { 0.0f, 0.25f, 0.5f, 0.75f };
                CHECK(same(o, w, "arm seam restart, whole"),
                      "QBX-455: the arm seam's restart still fades a whole entry in after a split span");
            }
        }
    }

    // --- AC3b: the master-shape precondition ---------------------------
    {
        printf("\n=== 21 L1a AC3: the master-shape precondition ===\n");

        // Constructed but NOT init()ed: the precondition is a question about
        // the master's SHAPE (widths, input levels, channel map), and asking it
        // must not need latches, plugs or a graph — that is the whole point of
        // it being an engine helper over the two components.
        // tw303aEnvironment::bufferSize has NO initialiser and no default (see
        // tw/graph/tw303aenv.h): the APP sets it at startup, and a unit test
        // that never does gets whatever was on the stack. twMixer's constructor
        // callocs from it, so it throws on a garbage value. Stated rather than
        // worked around silently — the engine's default is a graph concern, not
        // this phase's (proposal 21 L1a touches playback/plugins/mix).
        env.setBufferSize(4096);

        auto mixer = std::make_shared<twMixer>(env, 2);
        auto root  = std::make_shared<twRewire>(env);
        mixer->setNInputs(2);
        mixer->setChannels(2);
        root->setChannels(2);
        mixer->setInputLevel(0, 0.0);
        mixer->setInputLevel(1, 0.0);

        // Every case below is about the SUM and the MAP, so the master lane is
        // doing nothing in all of them. Named once rather than repeated.
        const twlive::twMasterChainState kNoChain;
        CHECK(kNoChain.unity(), "a default master chain state is unity");

        twlive::twMasterShape sh = twlive::checkMasterShape(mixer.get(), root.get(), 2, kNoChain);
        CHECK(sh.linear(),
              "L1a AC3: a unity twMixer into an identity twRewire is the LINEAR SPLIT");

        // A non-unity input level: the master is no longer a plain sum.
        mixer->setInputLevel(1, -6.0);
        sh = twlive::checkMasterShape(mixer.get(), root.get(), 2, kNoChain);
        CHECK(!sh.linear() && sh.mode == twlive::twMasterMode::Closure,
              "L1a AC3: a non-unity master input level selects CLOSURE mode");
        mixer->setInputLevel(1, 0.0);

        // A non-identity channel map: addition no longer commutes with it.
        root->setChannelMap({ 1, 0 });
        sh = twlive::checkMasterShape(mixer.get(), root.get(), 2, kNoChain);
        CHECK(!sh.linear(), "L1a AC3: a swapped master channel map selects CLOSURE mode");
        root->setChannelMap({ 0, 1 });
        CHECK(twlive::checkMasterShape(mixer.get(), root.get(), 2, kNoChain).linear(),
              "L1a AC3: an EXPLICIT identity map is still the linear split");

        // A width disagreement, and the null cases.
        CHECK(!twlive::checkMasterShape(mixer.get(), root.get(), 6, kNoChain).linear(),
              "L1a AC3: a master narrower than the project selects CLOSURE mode");
        CHECK(!twlive::checkMasterShape(nullptr, root.get(), 2, kNoChain).linear(),
              "L1a AC3: no mixer at all selects CLOSURE mode");
        CHECK(!twlive::checkMasterShape(mixer.get(), nullptr, 2, kNoChain).linear(),
              "L1a AC3: no root rewire selects CLOSURE mode");

        // --- proposal 45 M2 / AC2.7: the check SEES the master lane ---------
        // Before M2 a plugin chain and a gain stage interposed between the two
        // components were not arguments and were not inspected, so a limiter on
        // the master read LinearSplit: monitoring stayed on and the RT added a
        // frozen root page the live ring had never been through. Each control
        // is asserted SEPARATELY -- one combined "anything non-default" check
        // would pass with three of the four unread.
        {
            twlive::twMasterChainState c;
            c.insertCount = 1;
            CHECK(!twlive::checkMasterShape(mixer.get(), root.get(), 2, c).linear(),
                  "45 AC2.7: an insert on the master selects CLOSURE mode");
        }
        {
            twlive::twMasterChainState c;
            c.gainDb = -6.0;
            CHECK(!twlive::checkMasterShape(mixer.get(), root.get(), 2, c).linear(),
                  "45 AC2.7: a non-unity master fader selects CLOSURE mode");
        }
        {
            twlive::twMasterChainState c;
            c.gainDb = 6.0;
            CHECK(!twlive::checkMasterShape(mixer.get(), root.get(), 2, c).linear(),
                  "45 AC2.7: a master fader ABOVE unity selects CLOSURE mode");
        }
        {
            twlive::twMasterChainState c;
            c.muted = true;
            CHECK(!twlive::checkMasterShape(mixer.get(), root.get(), 2, c).linear(),
                  "45 AC2.7: a muted master selects CLOSURE mode");
        }
        {
            twlive::twMasterChainState c;
            c.automated = true;
            CHECK(!twlive::checkMasterShape(mixer.get(), root.get(), 2, c).linear(),
                  "45 AC2.7: an automated master volume selects CLOSURE mode");
        }
        // Proposal 49 D6 / T6: a PANNED master is a per-channel scale the split
        // cannot see either.
        {
            twlive::twMasterChainState c;
            c.pan = 0.5;
            const twlive::twMasterShape sh =
                twlive::checkMasterShape(mixer.get(), root.get(), 2, c);
            CHECK(!sh.linear() && sh.fromMasterLane,
                  "49 T6: a panned master selects the lane-caused CLOSURE mode");
        }
        // Proposal 49 M3: an AUTOMATED master pan is a SECOND term, and it has
        // to be one. A `self:Pan` lane whose curve happens to read 0 at the
        // instant the plan is built leaves `pan` at exactly 0.0, so a shape
        // check that looked only at the value would call this project LINEAR
        // and monitor it unpanned for the whole run — for every position the
        // curve is not 0 at, which is most of them.
        {
            twlive::twMasterChainState c;
            c.pan          = 0.0;      // the curve reads centre right now
            c.panAutomated = true;
            const twlive::twMasterShape sh =
                twlive::checkMasterShape(mixer.get(), root.get(), 2, c);
            CHECK(!sh.linear() && sh.fromMasterLane,
                  "49 M3: an AUTOMATED master pan reading 0 still selects "
                  "the lane-caused CLOSURE mode");
        }
        // ...and the boundary: a fader at exactly unity is NOT a refusal, or
        // every project would monitor in Closure mode.
        {
            twlive::twMasterChainState c;
            c.gainDb = 0.0;
            CHECK(twlive::checkMasterShape(mixer.get(), root.get(), 2, c).linear(),
                  "45 AC2.7: a master at unity with an empty chain stays LINEAR");
        }
    }

    // --- AC1: the speaker's two-lane transitions -----------------------
    {
        printf("\n=== 21 L1a AC1: device x frozen x live ===\n");

        // The capture backend is the only one a headless test may open, and it
        // is chosen at twSpeaker CONSTRUCTION (createAudioBackend reads the
        // environment), so the variable has to be set first.
#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;

        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());
        CHECK(cap != nullptr, "L1a AC1: the capture backend is selected");
        CHECK(spk->deviceState() == DeviceState::CLOSED && !spk->liveActive(),
              "L1a AC1: a fresh speaker is device CLOSED, live OFF");

        // CLOSED -> OPEN(live). No priming: the callback must run immediately.
        CHECK(spk->openLive((std::uint32_t)env.getSRate(), 1) == 0,
              "L1a AC1: openLive() succeeds");
        CHECK(spk->deviceState() == DeviceState::OPEN && spk->liveActive(),
              "L1a AC1: ...device OPEN, live ON");
        CHECK(spk->getOutputState() == OutputState::STOPPED,
              "L1a AC1: ...and the FROZEN lane is still IDLE");

        bool pumping = false;
        for (int i = 0; i < 200 && !pumping; ++i) {
            if (cap->capturedFrames() > 0) { pumping = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(pumping,
              "L1a AC1: the render callback RUNS with the transport stopped "
              "(the live lane needs no readahead priming)");
        // Let a few blocks accumulate so "the recording was not cleared" has
        // something to be about.
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        const std::size_t framesBeforePlay = cap->capturedFrames();
        CHECK(framesBeforePlay > 4096,
              "L1a AC1: ...and keeps producing frames while stopped");

        // PLAY ATTACHES: no second openDevice (which would clearCapture), and a
        // new engine minted under the running callback.
        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "L1a AC1: PLAY reaches the frozen lane's PLAYING");
        CHECK(spk->deviceState() == DeviceState::OPEN,
              "L1a AC1: ...the device is still the one the live lane opened");
        CHECK(cap->capturedFrames() >= framesBeforePlay,
              "L1a AC1: ...and the recording was NOT cleared, i.e. the device was "
              "NOT re-opened (clearCapture happens at DEVICE open)");
        CHECK(spk->getAudioEngine() != nullptr,
              "L1a AC1: ...an engine was minted under the running callback");

        // STOP keeps the device.
        spk->stopOutput();
        CHECK(spk->getOutputState() == OutputState::STOPPED,
              "L1a AC1: STOP returns the frozen lane to IDLE");
        CHECK(spk->deviceState() == DeviceState::OPEN && spk->liveActive(),
              "L1a AC1: ...and leaves the device OPEN while live is ON");
        const std::size_t afterStop = cap->capturedFrames();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(cap->capturedFrames() > afterStop,
              "L1a AC1: ...the callback keeps running after the transport stops");

        // Disarm closes.
        spk->closeLive();
        CHECK(spk->deviceState() == DeviceState::CLOSED && !spk->liveActive(),
              "L1a AC1: closeLive() closes the device");
    }

    // --- AC1b: PLAY WITHOUT LIVE is exactly what it always was ---------
    {
        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;

        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());

        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "L1a AC1b: PLAY without a live lane still reaches PLAYING");
        CHECK(spk->deviceState() == DeviceState::OPEN,
              "L1a AC1b: ...and opens the device itself");
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const std::size_t total1 = cap->capturedFrames();
        CHECK(total1 > 0, "L1a AC1b: ...and records");

        spk->stopOutput();
        CHECK(spk->getOutputState() == OutputState::STOPPED &&
                  spk->deviceState() == DeviceState::CLOSED,
              "L1a AC1b: STOP closes the device when live is OFF (today's behaviour)");
        // >= rather than ==: the callback keeps appending between the read of
        // total1 and the moment stopOutput() actually stops the pump. The claim
        // is that the close does NOT clear, which is what >= says.
        CHECK(cap->capturedFrames() >= total1,
              "L1a AC1b: the recording survives the close (dump-playback-capture "
              "reads it after stopping)");

        // CAPTURED FRAME 0 IS THE FIRST FRAME OF THE DEVICE SESSION (testkit
        // rule 1). startOutput() opens the device and returns BEFORE the
        // readahead has primed, so this is deterministic rather than a race.
        spk->startOutput();
        CHECK(cap->capturedFrames() == 0,
              "L1a AC1b: a second play re-opens the device and frame 0 is the "
              "first frame of THAT session");
        spk->stopOutput();
    }

#ifdef TW_TESTCLAP_PATH
    // --- AC2: the synthetic-plan harness -------------------------------
    //
    // A live plan over the REAL `tw.test.clap.gain` at 0.5 — LINEAR and
    // therefore PARTITION-INVARIANT, which is the ONLY reason a sample-exact
    // claim can be made at all: the pump renders 1024-frame blocks and the
    // freeze path renders 4096-frame chunks, and a stateful plugin would
    // legitimately differ between the two partitions.
    {
        printf("\n=== 21 L1a AC2: the synthetic-plan harness ===\n");

        const int      rate  = (int)env.getSRate();
        const length_t BLOCK = 1024;
        const int      NBLK  = 32;                 // 32768 frames, half a page

        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.gain";
        desc.path   = TW_TESTCLAP_PATH;
        desc.name   = "Smaragd Test Gain";

        auto factory = [desc]() -> std::unique_ptr<twPlugin> {
            return pluginRegistry().instantiate(desc);
        };
        auto setGain = [](twPluginSlotProcessor &p, double g) {
            for (twPlugin *pl : p.plugins()) if (pl) pl->setParam(0, g);
            p.bumpParamEpoch();
        };

        // (1) THE FROZEN REFERENCE, on THIS thread, while the render policy is
        //     still Any — the harness below marks its own thread as the pump.
        auto procRef = std::make_shared<twPluginSlotProcessor>(
            env, factory, twPluginIoLayout{ 2, 2 });
        procRef->setChannelCount(2);
        setGain(*procRef, 0.5);
        auto src = std::make_shared<PosSource>(env, 2);
        src->init();
        auto insert = std::make_shared<twPluginInsert>(env, procRef);
        insert->init();
        insert->setInput(0, src->linkOutput(0));
        std::shared_ptr<twOutputPage> ref = insert->requestPage(
            0, nullptr, 0, (length_t)twOutputPage::FRAME_CAPACITY, rate, nullptr);
        CHECK(ref && ref->channels() == 2 && ref->validFrames >= NBLK * BLOCK,
              "L1a AC2: the frozen reference page renders");

        // (2) THE LIVE PLAN over a SECOND processor with the same plugin at the
        //     same gain, fed by a synthetic input that is a pure function of
        //     position (the same one the reference source produces).
        auto procLive = std::make_shared<twPluginSlotProcessor>(
            env, factory, twPluginIoLayout{ 2, 2 });
        procLive->setChannelCount(2);
        setGain(*procLive, 0.5);
        procLive->setLiveOwned(true);

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = rate;
        // ONE block of lead and a clock stamped per block: the harness IS the
        // device, so it renders exactly the block the RT is about to pull and
        // then idles (review fix 2's pacing, driven synchronously).
        plan->leadFrames  = BLOCK;
        plan->outputTrack = 0;
        plan->transport.playing     = true;
        plan->transport.feedEnabled = true;
        {
            twLiveTrackPlan t;
            t.name     = "live";
            t.channels = 2;
            t.inserts.push_back(procLive);
            t.input = std::make_shared<PosInput>();
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "L1a AC2: the plan finalizes");

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t)BLOCK, 4);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);

        std::vector<float> got0(NBLK * BLOCK, 0.0f), got1(NBLK * BLOCK, 0.0f);
        std::uint64_t reposContiguous = 0, reposSeek = 0;
        std::vector<float> seek0(BLOCK, 0.0f);
        offset_t seekAt = 500000;
        bool     seekAligned = false;

        // THE HARNESS THREAD. Synchronous, unpaced: one block, one drain. It
        // marks itself the live pump (renderOneBlock does), and that marker is
        // sticky — which is why it is a thread of its own.
        std::thread harness([&] {
            for (int b = 0; b < NBLK; ++b) {
                // The device consuming: stamp what it will pull NEXT (and the
                // frame it is delivering, one buffer behind), then render.
                clock.stamp((std::int64_t)b * BLOCK - (std::int64_t)BLOCK,
                            (std::int64_t)b * BLOCK, 0);
                if (b == 1) pump.resetStats();   // drop the ADOPTION reposition
                if (!pump.renderOneBlock()) break;
                twLiveRingEntry e;
                if (!ring.peek(e)) break;
                std::copy(e.channel(0), e.channel(0) + BLOCK, got0.begin() + b * BLOCK);
                std::copy(e.channel(1), e.channel(1) + BLOCK, got1.begin() + b * BLOCK);
                ring.pop();
            }
            reposContiguous = pump.repositions();

            // A SEEK MID-RUN: one jump, then the device consuming from there.
            pump.resetStats();
            clock.stamp((std::int64_t)seekAt - (std::int64_t)BLOCK, seekAt, 0);
            if (pump.renderOneBlock()) {
                twLiveRingEntry e;
                if (ring.peek(e)) {
                    seekAligned = (e.startPos == (std::int64_t)seekAt);
                    std::copy(e.channel(0), e.channel(0) + BLOCK, seek0.begin());
                    ring.pop();
                }
            }
            // Two more blocks at the new position must NOT reposition again.
            for (int b = 1; b <= 2; ++b) {
                clock.stamp(seekAt + (std::int64_t)b * BLOCK - (std::int64_t)BLOCK,
                            seekAt + (std::int64_t)b * BLOCK, 0);
                if (!pump.renderOneBlock()) break;
                twLiveRingEntry e;
                if (ring.peek(e)) ring.pop();
            }
            reposSeek = pump.repositions();
        });
        harness.join();

        // (3) SAMPLE-EXACT over the contiguous run.
        std::size_t diffs = 0;
        std::size_t firstDiff = (std::size_t)-1;
        for (std::size_t i = 0; i < (std::size_t)(NBLK * BLOCK); ++i) {
            if (got0[i] != ref->channelPtr(0)[i] || got1[i] != ref->channelPtr(1)[i]) {
                if (!diffs) firstDiff = i;
                ++diffs;
            }
        }
        if (diffs)
            printf("     first difference at frame %llu: live (%g, %g) vs frozen (%g, %g)\n",
                   (unsigned long long)firstDiff, (double)got0[firstDiff],
                   (double)got1[firstDiff], (double)ref->channelPtr(0)[firstDiff],
                   (double)ref->channelPtr(1)[firstDiff]);
        CHECK(diffs == 0,
              "L1a AC2: the live blocks equal the frozen render of the same "
              "material through the same insert, SAMPLE FOR SAMPLE");
        CHECK(got0[100] != 0.0f, "L1a AC2: ...and the comparison is not over silence");

        CHECK(reposContiguous == 0,
              "L1a AC2: a contiguous run causes NO repositions after the first block");
        CHECK(reposSeek == 1,
              "L1a AC2: a seek mid-run causes EXACTLY ONE reposition");
        CHECK(seekAligned, "L1a AC2: ...and the next block is stamped at the seek target");
        bool realigned = true;
        for (std::size_t i = 0; i < 64; ++i)
            if (seek0[i] != PosSource::value(0, (offset_t)seekAt + (offset_t)i) * 0.5f)
                realigned = false;
        CHECK(realigned,
              "L1a AC2: ...and the output re-aligns to the material at the new position");
    }

    // --- QBX-519: a transport edge met with a FULL ring is ONE reposition ----
    // The unpaced reposition site applies the reposition before it claims a
    // ring slot, and a full ring returns there. Unless the decision is
    // recorded where it is applied, the next wake sees the same edge again
    // (playing != wasPlaying_) and applies it again, once per wake until the
    // RT drains the ring: live_heavy_arm_chase's stop edge was taken 4 - 9
    // times on a loaded runner (pumpRepositions 6 - 10 against 3).
    {
        printf("\n=== QBX-519: a transport edge with the ring full is ONE reposition ===\n");

        const int      rate  = (int)env.getSRate();
        const length_t BLOCK = 1024;
        const std::uint32_t DEPTH = 4;
        // QBX-530: an edge no longer waits for the RT to drop the abandoned
        // run - the new run is written beside it, up to the depth, and only
        // then is the ring full. So the first DEPTH wakes of an edge render
        // and the rest meet the full ring.
        const int      WAKES = (int)DEPTH + 6;   // wakes the RT leaves the ring undrained for

        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.gain";
        desc.path   = TW_TESTCLAP_PATH;
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env, [desc] { return pluginRegistry().instantiate(desc); },
            twPluginIoLayout{ 2, 2 });
        proc->setChannelCount(2);
        proc->setLiveOwned(true);

        auto makePlan = [&](bool playing) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames   = BLOCK;
            plan->sampleRate    = rate;
            // A lead as deep as the ring, so the PLAYING pump fills it too.
            plan->leadFrames    = (length_t)DEPTH * BLOCK;
            plan->outputTrack   = 0;
            plan->stoppedAnchor = 0;
            plan->transport.playing     = playing;
            plan->transport.feedEnabled = playing;
            twLiveTrackPlan t;
            t.name     = "fx";
            t.channels = 2;
            t.inserts.push_back(proc);
            t.input = std::make_shared<ConstInput>(1.0f);
            plan->tracks.push_back(std::move(t));
            plan->finalize();
            return plan;
        };

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t)BLOCK, DEPTH);
        twEngineClock clock;
        clock.invalidate();   // stopped: no anchor
        LiveGraphPump pump(ring, clock);

        int  stoppedFill = 0, playFill = 0, stopFill = 0;   // blocks rendered
        bool playRenders = false, stopRenders = false;
        std::uint64_t playRepos = 0, stopRepos = 0, playFull = 0, stopFull = 0;
        auto drain = [&] {
            twLiveRingEntry e;
            while (ring.peek(e)) ring.pop();
        };
        std::thread th([&] {
            // STOPPED: the pump is not paced and fills the ring.
            pump.setPlan(makePlan(false));
            while (stoppedFill < 16 && pump.renderOneBlock()) ++stoppedFill;

            // THE PLAY EDGE, the ring full of the stopped run. The clock comes
            // up one block in, inside what the stopped pump queued ([0, 4096))
            // and within the lead of its end, so the edge is decided at the
            // unpaced site (not adopted by the pace's idle branch).
            pump.resetStats();
            pump.setPlan(makePlan(true));
            clock.stamp(0, (std::int64_t)BLOCK, 0);
            for (int w = 0; w < WAKES; ++w)
                if (pump.renderOneBlock()) ++playFill;
            playRepos = pump.repositions();
            playFull  = pump.ringFull();
            drain();   // the RT drops the abandoned run
            playRenders = pump.renderOneBlock();
            // ...and the clock moves on: the pump fills the ring again, paced
            // by the deep lead, with no further reposition.
            clock.stamp((std::int64_t)3 * BLOCK, (std::int64_t)4 * BLOCK, 0);
            for (int w = 0; w < 8; ++w) (void)pump.renderOneBlock();
            playRepos = pump.repositions();

            // THE STOP EDGE, the ring full of the playing run.
            pump.resetStats();
            pump.setPlan(makePlan(false));
            for (int w = 0; w < WAKES; ++w)
                if (pump.renderOneBlock()) ++stopFill;
            stopRepos = pump.repositions();
            stopFull  = pump.ringFull();
            drain();
            stopRenders = pump.renderOneBlock();
            stopRepos   = pump.repositions();
        });
        th.join();
        printf("     stopped fill %d; play edge: fill %d, %llu reposition(s), %llu full-ring "
               "wake(s), renders after drain %d; stop edge: fill %d, %llu reposition(s), %llu "
               "full-ring wake(s), renders after drain %d\n",
               stoppedFill, playFill, (unsigned long long)playRepos, (unsigned long long)playFull,
               (int)playRenders, stopFill, (unsigned long long)stopRepos,
               (unsigned long long)stopFull, (int)stopRenders);

        CHECK(stoppedFill == (int)DEPTH,
              "QBX-519: the stopped pump fills the ring (the precondition)");
        // (The play edge renders the one block its standing clock lets it -
        // the block it rendered after the drain before QBX-530; the stop
        // edge, unpaced, fills the depth.)
        CHECK(playFill == 1 && stopFill == (int)DEPTH,
              "QBX-530: each edge writes its new run BESIDE the abandoned one "
              "without waiting for the RT to drop it (no starve at a full-ring restart)");
        // The play edge's new run is bounded by its pace (a lead as deep as
        // the ring, the clock standing), the stop edge's by the ring: there
        // the full-ring path is still reached, wake after wake.
        CHECK(stopFull >= (std::uint64_t)( WAKES - (int)DEPTH ),
              "QBX-519: ...and every later wake at the stop edge met the ring FULL "
              "(the test reaches the path)");
        CHECK(playRepos == 1,
              "QBX-519: the PLAY edge met with a full ring is EXACTLY ONE "
              "reposition, however many wakes the ring stays full for");
        CHECK(stopRepos == 1,
              "QBX-519: the STOP edge met with a full ring is EXACTLY ONE "
              "reposition (live_heavy_arm_chase's runner failure)");
        CHECK(stopRenders,
              "QBX-519: ...and the pump renders once the RT drains the ring");
    }

    // --- QBX-530: a restart counts what the RT will never play -------------
    // The ring's half of "a restart gives the input back": setRunCounting()
    // returns exactly the frames of the entries the consumer has not claimed,
    // the consumer refuses an old-run entry after the bump (claimHead()), a
    // second bump with nothing new counts nothing, the new run is written
    // beside a full abandoned one, and a starve is counted in frames.
    {
        printf("\n=== QBX-530: the restart's count, the claim, the room beside ===\n");
        const std::uint32_t F = 64, DEPTH = 4;
        twLiveMixRing r;
        r.reset(1, F, DEPTH);
        auto put = [&](std::int64_t pos) {
            float *w = r.beginWrite();
            if (!w) return false;
            for (std::uint32_t k = 0; k < F; ++k) w[k] = 0.25f;
            r.commit(pos, F, 0, 0, false, 1, 0);
            return true;
        };
        for (std::uint32_t i = 0; i < DEPTH; ++i) put((std::int64_t)i * F);
        CHECK(r.beginWrite() == nullptr, "QBX-530: the run is bounded by the depth");
        // The RT plays one entry (stopped: sequential).
        std::vector<float> out(F, 0.0f);
        float *outs[1] = { out.data() };
        twLiveMixGate gs; gs.haveRoot = false;
        twLiveMixReader rd;
        twLiveMixState  fs;
        twLiveStreamStats st;
        twlive::mixStream(outs, 1, F, 0, gs, r, rd, fs, st);
        CHECK(st.framesSummed == F, "QBX-530: (precondition) one entry played");
        std::uint64_t first = 0;
        const std::uint64_t unplayed = r.setRunCounting(r.currentRun() + 1, first);
        CHECK(unplayed == 3u * F && first == 1,
              "QBX-530: the restart counts the three entries the RT never claimed");
        std::uint64_t first2 = 0;
        CHECK(r.setRunCounting(r.currentRun() + 1, first2) == 0,
              "QBX-530: a second restart with nothing new counts nothing (no double replay)");
        twLiveRingEntry e;
        CHECK(r.peek(e) && !r.claimHead(e.runId),
              "QBX-530: an entry of the old run is refused after the bump");
        CHECK(r.pending() == 0, "QBX-530: pending() counts the current run only");
        int wrote = 0;
        for (std::uint32_t i = 0; i < DEPTH + 2; ++i) if (put(1000 + (std::int64_t)i * F)) ++wrote;
        CHECK(wrote == (int)DEPTH,
              "QBX-530: the new run is written BESIDE the abandoned one, up to the depth");
        st = twLiveStreamStats{};
        twlive::mixStream(outs, 1, F, 0, gs, r, rd, fs, st);
        CHECK(st.dropped == 3 && st.framesSummed == F && st.starved == 0,
              "QBX-530: the RT drops the abandoned run and plays the new one at once (no starve)");
        std::uint64_t f3 = 0;
        CHECK(r.setRunCounting(r.currentRun() + 1, f3) == 3u * F,
              "QBX-530: a restart counts the new run's unplayed entries (one was played)");
        const std::uint64_t s0 = r.starvedFrames();
        st = twLiveStreamStats{};
        twlive::mixStream(outs, 1, F, 0, gs, r, rd, fs, st);   // all abandoned: starve
        CHECK(st.starved == 1 && r.starvedFrames() - s0 == F,
              "QBX-530: a starve is counted in frames");
    }

    // --- AC2 (stopped): the feed gate, the live source, the automation hold ---
    {
        printf("\n=== 21 L1a AC2: STOPPED — feed masked, live heard, automation held ===\n");

        const int      rate  = (int)env.getSRate();
        const length_t BLOCK = 1024;

        twPluginDescriptor sineDesc;
        sineDesc.format = "clap";
        sineDesc.uid    = "tw.test.clap.sine";
        sineDesc.path   = TW_TESTCLAP_PATH;
        auto sineFactory = [sineDesc]() -> std::unique_ptr<twPlugin> {
            return pluginRegistry().instantiate(sineDesc);
        };

        auto feed = std::make_shared<OneNoteSource>(20, 200000, 60, 1);
        auto live = std::make_shared<OneNoteSource>(10, 200000, 67, 2);

        // `stopped` runs ONE block of a stopped plan and returns its peak.
        auto stoppedPeak = [&](bool feedEnabled, bool withLive) -> float {
            auto proc = std::make_shared<twPluginSlotProcessor>(
                env, sineFactory, twPluginIoLayout{ 0, 2 });
            proc->setChannelCount(2);
            proc->setEventSource(feed);
            proc->setLiveOwned(true);
            if (withLive) proc->setLiveEventSource(live);

            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames  = BLOCK;
            plan->sampleRate   = rate;
            plan->outputTrack  = 0;
            plan->stoppedAnchor = 0;
            plan->transport.playing          = false;
            plan->transport.feedEnabled      = feedEnabled;
            plan->transport.holdAutomationAt = 0;
            twLiveTrackPlan t;
            t.name     = "inst";
            t.channels = 2;
            t.inserts.push_back(proc);
            plan->tracks.push_back(std::move(t));
            plan->finalize();

            twLiveMixRing ring;
            ring.reset(2, (std::uint32_t)BLOCK, 4);
            twEngineClock clock;
            clock.invalidate();          // the transport is stopped: no anchor
            LiveGraphPump pump(ring, clock);
            pump.setPlan(plan);

            float peak = 0.0f;
            std::thread th([&] {
                pump.renderOneBlock();
                twLiveRingEntry e;
                if (ring.peek(e)) {
                    for (std::uint32_t i = 0; i < e.frames; ++i)
                        peak = std::max(peak, std::fabs(e.channel(0)[i]));
                    ring.pop();
                }
            });
            th.join();
            return peak;
        };

        const float withLiveOnly = stoppedPeak(/*feedEnabled=*/false, /*withLive=*/true);
        const float neither      = stoppedPeak(/*feedEnabled=*/false, /*withLive=*/false);
        const float feedOnly     = stoppedPeak(/*feedEnabled=*/true,  /*withLive=*/false);

        CHECK(neither < 1e-6f,
              "L1a AC2 stopped: with feedEnabled=false NO sequenced material "
              "reaches the processor — the block is EXACTLY silent");
        CHECK(withLiveOnly > 0.1f,
              "L1a AC2 stopped: ...while an injected LIVE event does sound");
        CHECK(feedOnly > 0.1f,
              "L1a AC2 stopped: ...and the masked feed is a real source (it sounds "
              "when feedEnabled is true), so the mask has teeth");

        // THE AUTOMATION HOLD. A ramp 0 -> 1 over [0, 100000) on the gain
        // plugin's param 0, a constant 1.0 input, and holdAutomationAt = 50000:
        // the whole block must read the value UNDER THE PLAYHEAD, not sweep.
        {
            twPluginDescriptor desc;
            desc.format = "clap";
            desc.uid    = "tw.test.clap.gain";
            desc.path   = TW_TESTCLAP_PATH;
            auto proc = std::make_shared<twPluginSlotProcessor>(
                env, [desc] { return pluginRegistry().instantiate(desc); },
                twPluginIoLayout{ 2, 2 });
            proc->setChannelCount(2);
            proc->setLiveOwned(true);

            std::vector<twCurvePoint> pts;
            pts.push_back(twCurvePoint{ 0,      0.0, twCurveShape::Linear, 0.0 });
            pts.push_back(twCurvePoint{ 100000, 1.0, twCurveShape::Linear, 0.0 });
            auto curve = std::make_shared<const twAutomationCurve>(pts, 0.0);
            std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > curves;
            curves[0] = curve;
            proc->setParamCurves(curves);
            CHECK(std::fabs(curve->valueAt(50000) - 0.5) < 1e-9,
                  "L1a AC2 hold: the curve really reads 0.5 at the held position");

            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames   = BLOCK;
            plan->sampleRate    = rate;
            plan->outputTrack   = 0;
            plan->stoppedAnchor = 0;
            plan->transport.playing          = false;
            plan->transport.feedEnabled      = false;
            plan->transport.holdAutomationAt = 50000;
            twLiveTrackPlan t;
            t.name     = "fx";
            t.channels = 2;
            t.inserts.push_back(proc);
            t.input = std::make_shared<ConstInput>(1.0f);
            plan->tracks.push_back(std::move(t));
            plan->finalize();

            twLiveMixRing ring;
            ring.reset(2, (std::uint32_t)BLOCK, 4);
            twEngineClock clock;
            clock.invalidate();
            LiveGraphPump pump(ring, clock);
            pump.setPlan(plan);

            float lo = 1e9f, hi = -1e9f;
            std::thread th([&] {
                pump.renderOneBlock();
                twLiveRingEntry e;
                if (ring.peek(e)) {
                    for (std::uint32_t i = 0; i < e.frames; ++i) {
                        lo = std::min(lo, e.channel(0)[i]);
                        hi = std::max(hi, e.channel(0)[i]);
                    }
                    ring.pop();
                }
            });
            th.join();
            CHECK(std::fabs(hi - lo) < 1e-6f,
                  "L1a AC2 hold: an automated parameter is CONSTANT across the "
                  "block while the transport is stopped");
            CHECK(std::fabs(lo - 0.5f) < 1e-5f,
                  "L1a AC2 hold: ...and constant at holdAutomationAt's value, not "
                  "at the pump's virtual position");
        }
    }

    // --- AC4: the live-ownership guard ---------------------------------
    {
        printf("\n=== 21 L1a AC4: liveOwnedRefusals ===\n");

        twPluginDescriptor desc;
        desc.format = "clap";
        desc.uid    = "tw.test.clap.gain";
        desc.path   = TW_TESTCLAP_PATH;
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env, [desc] { return pluginRegistry().instantiate(desc); },
            twPluginIoLayout{ 2, 2 });
        proc->setChannelCount(2);

        constexpr length_t N = 256;
        std::vector<float> inA(N, 0.25f), inB(N, 0.25f), outA(N, -1.0f), outB(N, -1.0f);
        const float *ins[2]  = { inA.data(), inB.data() };
        float       *outs[2] = { outA.data(), outB.data() };

        twPluginSlotProcessor::resetLiveOwnedCounters();
        const std::uint64_t before = twPluginSlotProcessor::liveOwnedRefusals();

        // A freeze-path render from a thread that is NOT the pump.
        proc->setLiveOwned(true);
        std::thread freezer([&] {
            proc->render(ins, outs, N, 0, /*positional=*/true, (int)env.getSRate());
        });
        freezer.join();
        CHECK(outA[0] == 0.0f && outB[0] == 0.0f,
              "L1a AC4: a render on a LIVE-OWNED processor from a non-pump thread "
              "answers SILENCE");
        CHECK(twPluginSlotProcessor::liveOwnedRefusals() == before + 1,
              "L1a AC4: ...and is counted exactly once");

        // Handed back, it renders again.
        proc->setLiveOwned(false);
        std::fill(outA.begin(), outA.end(), -1.0f);
        std::thread again([&] {
            proc->render(ins, outs, N, 0, /*positional=*/true, (int)env.getSRate());
        });
        again.join();
        CHECK(std::fabs(outA[0] - 0.25f) < 1e-6f,
              "L1a AC4: after setLiveOwned(false) the same call renders normally");
        CHECK(twPluginSlotProcessor::liveOwnedRefusals() == before + 1,
              "L1a AC4: ...and nothing further is counted");
    }

    // --- a REPOSITION must not silence a live HELD note -------------------
    //
    // The bug this pins: on any position discontinuity the instrument path
    // calls resetInstances_nolock(), which kills every voice — including the
    // note the performer is holding down. The pre-roll that follows restores
    // what the SEQUENCED feed was sounding, because that is a function of
    // position; a LIVE note is not, so it stayed dead until the key was
    // released and pressed again.
    //
    // Heard as: while RECORDING, every note played on a MIDI keyboard is cut
    // off a moment after it starts. Only while recording, because a STOPPED
    // pump runs a virtual counter that never repositions while a running one
    // follows the engine clock and repositions whenever it falls behind — which
    // a machine busy capturing, writing a WAV and freezing pages does often.
    {
        printf("\n=== live: a reposition must not silence a HELD live note ===\n");

        twPluginDescriptor sineDesc;
        sineDesc.format = "clap";
        sineDesc.uid    = "tw.test.clap.sine";
        sineDesc.path   = TW_TESTCLAP_PATH;

        auto live = std::make_shared<HeldLiveSource>(67, 7);
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env, [sineDesc] { return pluginRegistry().instantiate(sineDesc); },
            twPluginIoLayout{ 0, 2 });
        proc->setChannelCount(2);
        proc->setLiveOwned(true);
        proc->setLiveEventSource(live);

        constexpr length_t BLOCK = 512;
        std::vector<float> oA(BLOCK, 0.0f), oB(BLOCK, 0.0f);
        float *outs[2] = { oA.data(), oB.data() };

        auto renderAt = [&](offset_t pos) -> float {
            std::fill(oA.begin(), oA.end(), 0.0f);
            std::fill(oB.begin(), oB.end(), 0.0f);
            float peak = 0.0f;
            // The pump's own marker: a live-owned processor answers SILENCE to
            // any other thread (AC4 above), so measuring from one would measure
            // the guard rather than the note.
            std::thread th([&] {
                twRtThreadGuard::markLiveThread();
                proc->render(nullptr, outs, BLOCK, pos, /*positional=*/true,
                             (int)env.getSRate());
            });
            th.join();
            for (length_t i = 0; i < BLOCK; ++i)
                peak = std::max(peak, std::fabs(oA[i]));
            return peak;
        };

        const float p0 = renderAt(0);                 // the attack
        const float p1 = renderAt(BLOCK);             // contiguous: still held
        const float p2 = renderAt(BLOCK * 100);       // DISCONTINUOUS: reposition

        CHECK(p0 > 0.01f, "live: the held note sounds on its first block");
        CHECK(p1 > 0.01f, "live: ...and on a contiguous one");
        CHECK(p2 > 0.01f,
              "live: ...and SURVIVES a reposition (regression: it was silenced "
              "by the reset and never re-attacked)");
        CHECK(live->attacks() == 2,
              "live: the source is asked to re-state the note EXACTLY once — on "
              "the reposition, not on every block");
    }
#else
    printf("\n  note 21 L1a AC2/AC4 SKIPPED (built without the CLAP fixture)\n");
#endif

    // ==================================================================
    // PROPOSAL 21 L1a — ORCHESTRATOR REVIEW FIXES.
    //
    // T1 the ring consumed as a STREAM by a VARIABLE-block RT (fix 1);
    // T2 the pump PACED ON THE CLOCK (fix 2): T2s stepped, every count exact;
    //    T2 threaded, the frames and the thread (QBX-204);
    // T3 both of them end to end through the real render callback;
    // T4 the live lane REFUSES a device whose rate is not the project's (fix 3).
    // ==================================================================

    // --- T1: the stream consumer, variable blocks ----------------------
    {
        printf("\n=== 21 L1a T1: the ring is a STREAM (variable RT blocks) ===\n");

        constexpr std::uint32_t ENTRY = 1024;
        constexpr std::uint32_t DEPTH = 8;

        twLiveMixRing   ring;
        twLiveMixReader reader;
        twLiveMixState  fade;                 // fadeFrames 0 == a plain sum
        ring.reset(1, ENTRY, DEPTH);

        std::int64_t producePos = 0;
        auto produce = [&](std::int64_t upto, std::uint64_t flipEpoch) {
            while (producePos < upto) {
                float *w = ring.beginWrite();
                if (!w) break;
                for (std::uint32_t i = 0; i < ENTRY; ++i)
                    w[i] = rampAt(producePos + (std::int64_t)i);
                ring.commit(producePos, ENTRY, flipEpoch, 0, true);
                producePos += (std::int64_t)ENTRY;
            }
        };

        // THE IRREGULAR GRID. Nothing here is a multiple of the pump's block,
        // two of them are smaller than one entry and one spans two — which is
        // what a WASAPI callback asking for `bufferFrames - padding` looks like
        // (design F6), and what the old exact-equality gate could not serve at
        // all.
        const std::size_t BLOCKS[] = { 480, 1056, 33, 2048, 1024, 7 };
        std::vector<float> out(4096, 0.0f);
        float *outs[1] = { out.data() };

        std::int64_t want   = 0;
        std::size_t  bad    = 0, produced = 0;
        std::int64_t firstBad = -1;
        std::uint32_t gaps  = 0;

        twLiveMixGate g;
        // The RT is the POSITION AUTHORITY here (haveRoot): the seeks below are
        // measured against wantPos. Without a root the stream is consumed
        // sequentially and a "seek" is not a thing the consumer can see (that
        // path is asserted separately, right after this block). rootEpoch 0 and
        // flipEpoch 0 entries ⇒ every entry passes the epoch gate.
        g.haveRoot = true;

        for (int round = 0; round < 40; ++round) {
            const std::size_t n = BLOCKS[round % 6];
            produce(want + (std::int64_t)n + (std::int64_t)ENTRY, 0);
            std::fill(out.begin(), out.begin() + (std::ptrdiff_t)n, 0.0f);
            g.wantPos = want;
            twLiveStreamStats st;
            twlive::mixStream(outs, 1, n, want, g, ring, reader, fade, st);
            gaps += st.notYet + st.starved;
            for (std::size_t i = 0; i < n; ++i) {
                const float expect = rampAt(want + (std::int64_t)i);
                if (out[i] != expect) { if (firstBad < 0) firstBad = want + (std::int64_t)i; ++bad; }
                ++produced;
            }
            want += (std::int64_t)n;
        }
        if (bad)
            printf("     first wrong frame at %lld\n", (long long)firstBad);
        CHECK(bad == 0,
              "L1a T1: a VARIABLE-block RT reads the pump's fixed blocks "
              "SAMPLE-FOR-SAMPLE across every partition");
        CHECK(produced > 20000, "L1a T1: ...over enough frames to mean it");
        CHECK(gaps == 0, "L1a T1: ...with no gap, because the pump stayed ahead");
        CHECK(ring.mismatches() == 0,
              "L1a T1: the exact-position MISMATCH counter never fires on a "
              "stream — that was the defect");

        // A SEEK FORWARD past what the ring holds: the entries behind are
        // DROPPED and counted, and the audio at the new position is still exact.
        {
            const std::int64_t target = producePos + 4 * (std::int64_t)ENTRY;
            produce(target + 2 * (std::int64_t)ENTRY, 0);
            std::fill(out.begin(), out.begin() + 512, 0.0f);
            g.wantPos = target;
            twLiveStreamStats st;
            twlive::mixStream(outs, 1, 512, target, g, ring, reader, fade, st);
            bool ok = true;
            for (std::size_t i = 0; i < 512; ++i)
                if (out[i] != rampAt(target + (std::int64_t)i)) ok = false;
            CHECK(st.dropped >= 1,
                  "L1a T1 seek forward: the entries the RT passed are DROPPED and counted");
            CHECK(ok, "L1a T1 seek forward: ...and the new position reads exactly");
        }

        // A SEEK BACK with no pump reaction: the head is the FUTURE, so the RT
        // gets silence and counts notYet — and CRUCIALLY does not pop it, or
        // the audio the next callback needs would be gone.
        {
            const std::uint32_t before = ring.pending();
            std::fill(out.begin(), out.begin() + 256, 0.0f);
            const std::int64_t back = 0;
            g.wantPos = back;
            twLiveStreamStats st;
            twlive::mixStream(outs, 1, 256, back, g, ring, reader, fade, st);
            bool silent = true;
            for (std::size_t i = 0; i < 256; ++i) if (out[i] != 0.0f) silent = false;
            CHECK(st.notYet >= 1 && silent,
                  "L1a T1 seek back: the head is the FUTURE — silence, counted");
            CHECK(ring.pending() == before,
                  "L1a T1 seek back: ...and NOTHING is popped (the next callback needs it)");
        }

        // NO ROOT (STOPPED): the stream is its own authority and is consumed
        // SEQUENTIALLY -- the entry in hand IS the want. So a new RUN (a
        // reposition while stopped) plays from its first frame regardless of
        // where the abandoned run stood: no gap, no skipped head.
        {
            twLiveMixGate gs; gs.haveRoot = false;
            // Drain whatever the seek-back left queued (all still the old run).
            {
                std::vector<float> junk(65536, 0.0f);
                float *j[1] = { junk.data() };
                twLiveStreamStats st;
                twlive::mixStream(j, 1, 65536, 0, gs, ring, reader, fade, st);
            }
            ring.setRun(ring.currentRun() + 1);
            const std::int64_t newPos = 7;   // arbitrary, far from the old run
            producePos = newPos;
            produce(newPos + 3 * (std::int64_t)ENTRY, 0);
            std::fill(out.begin(), out.begin() + 300, 0.0f);
            twLiveStreamStats st;
            twlive::mixStream(outs, 1, 300, /*wantPos ignored*/ 123456, gs, ring, reader, fade, st);
            bool ok = true;
            for (std::size_t i = 0; i < 300; ++i)
                if (out[i] != rampAt(newPos + (std::int64_t)i)) ok = false;
            CHECK(ok && st.framesSummed == 300 && st.notYet == 0 && st.starved == 0,
                  "L1a T1 no-root: a new run is consumed sequentially from its frame 0");
        }

        // THE EPOCH GATE, PER ENTRY, ACROSS A PARTIAL CONSUMPTION. The verdict
        // comes from the entry's epochs against the ROOT PAGE IN HAND, so a
        // flip that lands mid-entry takes effect mid-entry — which is the whole
        // point of gating on the served page rather than on a block count.
        {
            twLiveMixRing   r2;
            twLiveMixReader rd2;
            twLiveMixState  f2;
            r2.reset(1, ENTRY, 4);
            float *w = r2.beginWrite();
            for (std::uint32_t i = 0; i < ENTRY; ++i) w[i] = 1.0f;
            r2.commit(0, ENTRY, /*flipEpoch=*/100, 0, true);

            std::vector<float> o(ENTRY, 0.0f);
            float *os[1] = { o.data() };
            twLiveMixGate gg; gg.haveRoot = true; gg.wantPos = 0;

            gg.rootEpoch = 99;
            twLiveStreamStats s1;
            twlive::mixStream(os, 1, 33, 0, gg, r2, rd2, f2, s1);
            CHECK(s1.gated == 1 && o[0] == 0.0f,
                  "L1a T1 epoch: a partial consumption before the flip is GATED");
            CHECK(rd2.cursor == 33,
                  "L1a T1 epoch: ...and still advances the cursor (the frames are spent)");

            gg.rootEpoch = 100;
            gg.wantPos   = 33;
            twLiveStreamStats s2;
            twlive::mixStream(os, 1, 64, 33, gg, r2, rd2, f2, s2);
            CHECK(s2.summed == 1 && o[0] == 1.0f,
                  "L1a T1 epoch: the REST of the same entry is summed once the "
                  "re-summed root page lands");
        }
    }

    // --- T2s: the pump's PACING, on a stepped clock (QBX-204) -------------
    //
    // WHAT SEPARATES THE PUMP DESIGNS IS A COUNT, AND A COUNT TAKEN AGAINST A
    // SLEEPING CLOCK MEASURES THE SCHEDULER. T2 below used to assert
    // `repositions == 0` over 500 blocks of a threaded pump against a 1 ms
    // pretend RT. A pump thread the OS does not wake in time falls behind and
    // repositions (since QBX-214: catches up) with the design working
    // perfectly: it failed one run in six under 24 spinners on 12 cores
    // (2026-10-20). After QBX-214's precise waiter it no longer reproduced at
    // that load (30/30, and 6/6 with the test pinned to two cores beside four
    // spinners), but it was still a claim about the scheduler, and the
    // property it stood for — the design's — was never in doubt.
    //
    // Here the same plan, ring and consumer run with no sleep and no thread
    // racing another. Every RT block is: stamp the clock, let the pump do all
    // a wake does (renderOneBlock() until it idles — loop() with the wait
    // taken out), then consume. The decision under test is the pump's own and
    // only the timing is gone, so every count is asserted EXACTLY. The pump
    // runs on a thread of its own because renderOneBlock() marks its caller a
    // live thread, and that marker is sticky (see the L1a AC2 note above).
    //
    // MEASURED (QBX-204, 12-core dev box), the steady run's 500 stamps. The
    // sabotages are one-line patches to twlivepump.cc:
    //                                           T2s (stepped)    T2 (threaded)
    //   this pump, idle                         repos 0, catch 0 repos 0, catch 0
    //   this pump, 60 runs under 24 spinners    repos 0, catch 0 56 runs 0/0; 3
    //     on 12 cores (the final binary)        in all 60        runs 1-2 catch-
    //                                                            ups; 1 run ONE
    //                                                            reposition, which
    //                                                            the old exact
    //                                                            zero failed on
    //   A: a reposition on every new stamp      repos 500        repos 494
    //   B: fill-until-full (the original bug)   repos 500,       repos 279,
    //                                           catch 500        catch 279
    //   C: loop()'s 1 ms nap made 30 ms         repos 0, catch 0 repos 18, and
    //                                           (cannot see it)  313,592 of 387,320
    //                                                            frames silent
    // So T2s is the gate on the DECISION, and only the threaded run's loose
    // starvation bound sees C, a defect of the THREAD (which is why T2 keeps
    // it). A and B fail both runs on several assertions each.
    {
        printf("\n=== 21 L1a T2s: the pump PACES on the clock (stepped, no sleep) ===\n");

        const length_t BLOCK = 1024;
        const length_t LEAD  = 4 * BLOCK;
        const std::uint32_t DEPTH = 6;          // ceil(LEAD/BLOCK) + 2

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)env.getSRate();
        plan->leadFrames  = LEAD;
        plan->outputTrack = 0;
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name     = "ramp";
            t.channels = 1;
            t.input    = std::make_shared<RampInput>();
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "L1a T2s: the plan finalizes");
        CHECK(plan->requiredRingDepth() == DEPTH,
              "L1a T2s: requiredRingDepth is ceil(lead/block) + 2");

        twLiveMixRing   ring;
        twLiveMixReader reader;
        twLiveMixState  fade;
        ring.reset(1, (std::uint32_t)BLOCK, DEPTH);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);

        // The same irregular grid T2 uses.
        const std::size_t BLOCKS[] = { 480, 1056, 33, 2048, 1024, 7 };
        std::vector<float> out(4096, 0.0f);
        float *outs[1] = { out.data() };
        // THE RT WITH A ROOT PAGE (QBX-447): while playing the engine's
        // position is the authority, so an entry wholly behind it is dropped
        // and a partly-behind one is read from the wanted frame on - what
        // twSpeaker's callback does (haveRoot = a pull that produced frames).
        // These two cases used to consume with haveRoot = false, i.e. in
        // order, which is the STOPPED rule: an entry committed after the RT
        // had played past it was then PLAYED, and every frame after it shifted.
        twLiveMixGate g; g.haveRoot = true;

        std::int64_t want = 0;
        std::size_t  bad = 0, summedFrames = 0, silentFrames = 0;
        std::uint32_t maxPending = 0, maxAhead = 0;

        struct Window {
            std::uint64_t repositions = 0, catchUps = 0, tornReads = 0, dropped = 0;
            std::size_t   bad = 0, summed = 0, silent = 0;
            std::uint32_t maxPending = 0, maxAhead = 0;
        };
        Window steady, fwdCont, backCont, torn1, tornRun, late;
        std::uint64_t seekFwd = 0, seekBack = 0, still = 0, requested = 0;

        // TORN CLOCK READS (QBX-446). At block `tornAt` of a window the pump's
        // next `tornN` clock reads come back torn (forceTornReadsForTest), as
        // they do when the RT is preempted inside stamp(). `tornOnIdle` puts
        // the single one on an EXTRA wake after the pump has already paced
        // itself on this stamp: the wake whose pace would say "idle", which is
        // the only one where a block rendered without the pace runs AHEAD.
        int           tornAt = -1;
        std::int64_t  tornN = 0;
        bool          tornOnIdle = false;
        std::uint32_t pendingBeforeTorn = 0;
        // The D2 control (a GENUINELY invalid clock while playing).
        std::uint64_t d2Blocks = 0, d2Repos = 0, d2Torn = 0;
        std::uint32_t d2Pending = 0, d2Before = 0;
        offset_t      d2First = 0, d2Last = 0;

        // ONE LATE COMMIT (QBX-447). From block `lateAt` of a window the next
        // block the pump decides on is committed only after the RT has played
        // past it (forceLateCommitForTest): inside the hook the RT plays on,
        // the pump not woken, until it wants a frame beyond the entry.
        int           lateAt = -1;
        offset_t      latePos = -1;
        std::int64_t  lateWant = -1;
        std::uint64_t lateCommits = 0;

        std::thread th([&] {
            auto wake = [&] { while (pump.renderOneBlock()) {} };
            // One RT block: the stream summed over [want, want + n), checked.
            auto consume = [&](std::size_t n) {
                std::fill(out.begin(), out.begin() + (std::ptrdiff_t)n, 0.0f);
                g.wantPos = want;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, n, want, g, ring, reader, fade, st);
                for (std::size_t k = 0; k < n; ++k) {
                    const float expect = rampAt(want + (std::int64_t)k);
                    if (out[k] == 0.0f)        ++silentFrames;
                    else if (out[k] != expect) ++bad;
                    else                       ++summedFrames;
                }
                want += (std::int64_t)n;
            };
            auto lateHook = [&](offset_t pos, length_t frames) {
                latePos = pos;
                for (int k = 0; want < (std::int64_t)(pos + frames); ++k) {
                    consume(BLOCKS[k % 6]);
                    clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                }
                lateWant = want;
            };
            auto runBlocks = [&](int count) {
                for (int i = 0; i < count; ++i) {
                    const std::size_t n = BLOCKS[i % 6];
                    clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                    if (i == tornAt && !tornOnIdle) pump.forceTornReadsForTest(tornN);
                    if (i == lateAt) pump.forceLateCommitForTest(lateHook);
                    wake();
                    if (i == tornAt && tornOnIdle) {
                        pendingBeforeTorn = ring.pending();
                        pump.forceTornReadsForTest(tornN);
                        wake();
                    }
                    const RingOccupancy occ = ringOccupancy(ring, want);
                    maxPending = std::max(maxPending, occ.raw);
                    maxAhead   = std::max(maxAhead, occ.ahead);
                    consume(n);
                }
            };
            // The RT standing still: stamping where it is, consuming nothing.
            auto holdStill = [&](int ticks) {
                for (int i = 0; i < ticks; ++i) {
                    clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                    wake();
                }
            };
            auto window = [&](int count) {
                pump.resetStats();
                bad = summedFrames = silentFrames = 0;
                maxPending = maxAhead = 0;
                const std::uint64_t dropped0 = ring.dropped();
                runBlocks(count);
                Window w;
                w.repositions = pump.repositions();
                w.catchUps    = pump.catchUps();
                w.tornReads   = pump.tornReads();
                w.dropped     = ring.dropped() - dropped0;
                w.bad = bad; w.summed = summedFrames; w.silent = silentFrames;
                w.maxPending  = maxPending;
                w.maxAhead    = maxAhead;
                return w;
            };

            runBlocks(40);                       // warm up: the adoption reposition
            steady = window(500);

            // ONE torn read, on the idle wake of block 10.
            tornAt = 10; tornN = 1; tornOnIdle = true;
            torn1 = window(60);
            // SIX in a row: the wakes of blocks 12..17 each meet one, so the
            // pump renders nothing for a whole BLOCKS cycle.
            tornAt = 12; tornN = 6; tornOnIdle = false;
            tornRun = window(60);
            tornAt = -1;

            // ONE LATE COMMIT, from block 10's wake on (QBX-447).
            const std::uint64_t lc0 = pump.lateCommitsForTest();
            lateAt = 10;
            late = window(60);
            lateAt = -1;
            lateCommits = pump.lateCommitsForTest() - lc0;

            pump.resetStats();
            want += 2000000;                     // far past the covered range
            holdStill(20);
            seekFwd = pump.repositions();
            fwdCont = window(30);

            pump.resetStats();
            want = 4096;                         // back, far behind the lead
            holdStill(20);
            seekBack = pump.repositions();
            backCont = window(30);

            pump.resetStats();
            holdStill(20);
            still = pump.repositions();

            pump.resetStats();
            pump.requestReposition();
            holdStill(20);
            requested = pump.repositions();

            // THE D2 CONTROL. A clock that is GONE (twSpeaker::releaseEngine()
            // invalidates it) is not a torn one: while the plan says playing,
            // the pump goes on from its own position on the virtual counter,
            // unpaced, until the ring is full - exactly as before QBX-446.
            // First a few moving blocks, so the abandoned run above is drained
            // and the ring has room again.
            runBlocks(12);
            pump.resetStats();
            const std::uint64_t c0 = ring.committed();
            d2First = pump.lastPosition() + (offset_t)BLOCK;
            d2Before = ring.pending();
            clock.invalidate();
            wake();
            d2Blocks  = ring.committed() - c0;
            d2Last    = pump.lastPosition();
            d2Repos   = pump.repositions();
            d2Torn    = pump.tornReads();
            d2Pending = ring.pending();
        });
        th.join();

        printf("     stepped steady: 500 blocks, %zu summed frames, %zu silent, %zu bad, "
               "maxPending=%u, repositions=%llu, catchUps=%llu\n",
               steady.summed, steady.silent, steady.bad, (unsigned)steady.maxPending,
               (unsigned long long)steady.repositions,
               (unsigned long long)steady.catchUps);

        CHECK(steady.repositions == 0,
              "L1a T2s: a steady run causes NO repositions — the old fill-until-full "
              "pump repositioned on every clock stamp (numbers in the header)");
        CHECK(steady.catchUps == 0,
              "L1a T2s: ...and NO catch-ups: a pump woken at every stamp is never late");
        CHECK(steady.bad == 0 && steady.silent == 0 && steady.summed > 0,
              "L1a T2s: every frame is delivered, and is the RIGHT frame");
        CHECK(steady.maxPending <= DEPTH - 1,
              "L1a T2s: the pump never runs further ahead than its lead "
              "(occupancy <= ceil(lead/block) + 1)");

        CHECK(seekFwd == 1, "L1a T2s: a seek FORWARD is exactly one reposition");
        CHECK(fwdCont.repositions == 0 && fwdCont.catchUps == 0 &&
              fwdCont.bad == 0 && fwdCont.silent == 0 && fwdCont.summed > 0,
              "L1a T2s: ...and continuity resumes at the new position, every frame");
        CHECK(seekBack == 1, "L1a T2s: a seek BACK is exactly one reposition");
        CHECK(backCont.repositions == 0 && backCont.catchUps == 0 &&
              backCont.bad == 0 && backCont.silent == 0 && backCont.summed > 0,
              "L1a T2s: ...and continuity resumes there too, every frame");
        CHECK(still == 0,
              "L1a T2s control: a clock that does not move causes NO reposition");
        CHECK(requested == 1,
              "L1a T2s: requestReposition() forces exactly one, with no clock jump");

        // --- QBX-446: a TORN clock read is "ask again", never "no clock" ----
        // Main's CI (be52a6ce) failed T2's occupancy bound with maxPending=6,
        // repositions=1, catchUps=1 and one RT block silent. The RT had been
        // preempted inside stamp(); read() gave up after four torn attempts
        // and returned "no reading", which the pump took for design D2's
        // invalid clock: it rendered one block on its virtual counter, past
        // its lead into the ring's last slot, and the next real reading put
        // its position more than lead + block ahead of the clock - the
        // clock-moved-back branch, a reposition. The RT dropped the whole
        // abandoned run (the silent block) and the pump's first block after
        // it landed behind the clock (the catch-up). On this stepped clock one
        // forced torn read reproduces it exactly; the fix skips the wake.
        //
        // MEASURED (QBX-446, 12-core dev box): main's pump with the seam
        //                         torn1                    tornRun
        //   main (torn = invalid)  see the PR's table      see the PR's table
        //   this pump              0/0, 0 silent, max 5    0 repositions, max 5
        printf("     stepped torn x1 (idle wake, %u pending before): %zu summed, "
               "%zu silent, %zu bad, maxPending=%u, repositions=%llu, catchUps=%llu, "
               "tornReads=%llu\n",
               (unsigned)pendingBeforeTorn, torn1.summed, torn1.silent, torn1.bad,
               (unsigned)torn1.maxPending, (unsigned long long)torn1.repositions,
               (unsigned long long)torn1.catchUps, (unsigned long long)torn1.tornReads);
        CHECK(pendingBeforeTorn == DEPTH - 1,
              "L1a T2s torn: precondition - the torn read meets a ring with ONE free "
              "slot, the slot an unpaced block runs ahead into");
        CHECK(torn1.tornReads == 1,
              "L1a T2s torn: the seam's one torn read reached the pump (witness)");
        CHECK(torn1.maxPending <= DEPTH - 1,
              "L1a T2s torn: a torn clock read does not run the pump past its lead "
              "(occupancy <= ceil(lead/block) + 1)");
        CHECK(torn1.repositions == 0 && torn1.catchUps == 0,
              "L1a T2s torn: ...nor reposition it, nor make it late");
        CHECK(torn1.bad == 0 && torn1.silent == 0 && torn1.summed > 0,
              "L1a T2s torn: ...and every frame is delivered, and right");

        // SIX TORN READS IN A ROW: the pump renders nothing from the wake of
        // block 11 (the last good one, paced to cover [want11, want11 + LEAD))
        // until the wake of block 18. The RT meanwhile consumes blocks 11..17,
        // so THE BOUND: silence <= max(0, n11 + ... + n17 - LEAD) - what the
        // lead could not cover, and nothing past it - and the first good wake
        // is behind by exactly the silent frames, which is a catch-up iff any
        // (<= 4096, so never a reposition). Running ahead is impossible: a
        // skipped wake renders nothing.
        std::int64_t blind = 0;
        for (int i = 11; i <= 17; ++i) blind += (std::int64_t)BLOCKS[i % 6];
        const std::size_t silentBound = (std::size_t)std::max<std::int64_t>(0, blind - (std::int64_t)LEAD);
        printf("     stepped torn x6 (blocks 12..17): %zu summed, %zu silent (bound %zu = "
               "%lld blind - %lld lead), %zu bad, maxPending=%u, repositions=%llu, "
               "catchUps=%llu, tornReads=%llu\n",
               tornRun.summed, tornRun.silent, silentBound, (long long)blind,
               (long long)LEAD, tornRun.bad, (unsigned)tornRun.maxPending,
               (unsigned long long)tornRun.repositions,
               (unsigned long long)tornRun.catchUps, (unsigned long long)tornRun.tornReads);
        CHECK(tornRun.tornReads == 6,
              "L1a T2s torn x6: all six torn reads reached the pump (witness)");
        CHECK(tornRun.maxPending <= DEPTH - 1,
              "L1a T2s torn x6: the pump never runs past its lead");
        CHECK(tornRun.silent <= silentBound && tornRun.bad == 0 && tornRun.summed > 0,
              "L1a T2s torn x6: silence is at most what the lead could not cover, "
              "and every frame delivered is right");
        CHECK(tornRun.repositions == 0 &&
              tornRun.catchUps == (tornRun.silent > 0 ? 1u : 0u),
              "L1a T2s torn x6: ...and the pump comes back with one catch-up iff it "
              "fell behind, never a reposition");

        // --- QBX-447: a LATE COMMIT is dropped, and the stream keeps its place
        // A threaded T2 run under 24 spinners (QBX-446's load loop) read
        // `0 summed frames, maxPending=6` once in 20: the pump had been
        // descheduled between deciding a block and committing it, the RT had
        // played past the block meanwhile, and the consumer - in order, the
        // stopped rule - PLAYED the dead entry, so every later frame was one
        // block off and the ring held one entry more than the pace. The RT
        // with a root page drops it (twlivering.cc, "WHOLLY BEHIND"). Here the
        // hook replays exactly that on the stepped clock: the RT plays on
        // inside the pump's call until it wants a frame past the entry. So:
        // the RT starves over [latePos, lateWant) and nowhere else, drops the
        // one dead entry, and plays every frame after it at its own position;
        // the pump's next wake is a catch-up iff the RT got past the entry's
        // end, never a reposition, and it never runs past its lead.
        printf("     stepped late commit (entry %lld..%lld, RT at %lld when it landed): "
               "%zu summed, %zu silent, %zu bad, dropped %llu, maxPending=%u "
               "(ahead of the RT %u), repositions=%llu, catchUps=%llu, lateCommits=%llu\n",
               (long long)latePos, (long long)(latePos + BLOCK), (long long)lateWant,
               late.summed, late.silent, late.bad, (unsigned long long)late.dropped,
               (unsigned)late.maxPending, (unsigned)late.maxAhead,
               (unsigned long long)late.repositions, (unsigned long long)late.catchUps,
               (unsigned long long)lateCommits);
        CHECK(lateCommits == 1 && latePos >= 0 && lateWant >= (std::int64_t)(latePos + BLOCK),
              "L1a T2s late: precondition - the seam's one late commit landed wholly "
              "behind the RT (a DEAD entry)");
        CHECK(late.dropped == 1,
              "L1a T2s late: the RT drops the dead entry, and nothing else");
        CHECK(late.bad == 0 && late.summed > 0,
              "L1a T2s late: ...and every frame it plays is the RIGHT frame - the "
              "stream does not shift");
        CHECK(late.silent == (std::size_t)(lateWant - (std::int64_t)latePos),
              "L1a T2s late: silence is exactly the frames the RT passed while the "
              "pump was off the CPU");
        CHECK(late.repositions == 0 &&
              late.catchUps == (lateWant > (std::int64_t)(latePos + BLOCK) ? 1u : 0u),
              "L1a T2s late: the pump comes back with one catch-up iff the RT got past "
              "the entry's end, never a reposition");
        CHECK(late.maxPending <= DEPTH - 1 && late.maxAhead <= DEPTH - 1,
              "L1a T2s late: the pump never runs past its lead, the dead entry "
              "included (occupancy <= ceil(lead/block) + 1)");

        printf("     stepped D2 control (clock invalidated while playing): %llu block(s) "
               "on the virtual counter, %lld..%lld, ring %u/%u, repositions=%llu, "
               "tornReads=%llu\n",
               (unsigned long long)d2Blocks, (long long)d2First, (long long)d2Last,
               (unsigned)d2Pending, (unsigned)DEPTH, (unsigned long long)d2Repos,
               (unsigned long long)d2Torn);
        CHECK(d2Before < DEPTH,
              "L1a T2s D2 control: precondition - the ring has room when the clock goes");
        CHECK(d2Blocks >= 1 && d2Pending == DEPTH &&
              d2Last == d2First + (offset_t)(d2Blocks - 1) * (offset_t)BLOCK,
              "L1a T2s D2 control: an INVALIDATED clock while playing still renders "
              "on the virtual counter, contiguously, until the ring is full");
        CHECK(d2Repos == 0 && d2Torn == 0,
              "L1a T2s D2 control: ...without a reposition, and is not counted as torn");
    }

    // --- T2: the pump paced on the clock, threaded ---------------------
    {
        printf("\n=== 21 L1a T2: the pump PACES on the clock (threaded) ===\n");

        const length_t BLOCK = 1024;
        const length_t LEAD  = 4 * BLOCK;
        const std::uint32_t DEPTH = 6;          // ceil(LEAD/BLOCK) + 2

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)env.getSRate();
        plan->leadFrames  = LEAD;
        plan->outputTrack = 0;
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name     = "ramp";
            t.channels = 1;
            t.input    = std::make_shared<RampInput>();
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "L1a T2: the plan finalizes");
        CHECK(plan->requiredRingDepth() == DEPTH,
              "L1a T2: requiredRingDepth is ceil(lead/block) + 2");

        twLiveMixRing   ring;
        twLiveMixReader reader;
        twLiveMixState  fade;
        ring.reset(1, (std::uint32_t)BLOCK, DEPTH);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);
        pump.start();

        // The pretend RT: a variable block every ~1 ms, stamping what it will
        // pull NEXT from its own counter. It is not the audio thread and does
        // not pretend to be one; what it reproduces is the SHAPE the pump has
        // to survive — an irregular grid and a clock it does not control.
        const std::size_t BLOCKS[] = { 480, 1056, 33, 2048, 1024, 7 };
        std::vector<float> out(4096, 0.0f);
        float *outs[1] = { out.data() };
        // The RT WITH A ROOT PAGE, as in T2s (QBX-447): the engine's position
        // is the authority and an entry wholly behind it is dropped, which is
        // what twSpeaker's callback does while the frozen lane plays.
        twLiveMixGate g; g.haveRoot = true;

        std::int64_t want = 0;
        // The RT's next pull, published for the late-commit hook below, which
        // runs on the PUMP's thread.
        std::atomic<std::int64_t> rtWant{ 0 };
        std::size_t  bad = 0, summedFrames = 0, silentFrames = 0;
        // THE OCCUPANCY, sampled right before each RT read (ringOccupancy()).
        // The exact bound is on the entries the RT can still PLAY: a dead one
        // (committed after the RT played past it - the pump descheduled between
        // deciding a block and committing it) is no lead at all, and the RT
        // drops it on this very read. The raw count is reported beside it.
        std::uint32_t maxPending = 0, maxAhead = 0, maxDead = 0;
        std::size_t   deadSightings = 0, misordered = 0;
        auto resetWindow = [&] {
            bad = summedFrames = silentFrames = 0;
            maxPending = maxAhead = maxDead = 0;
            deadSightings = misordered = 0;
        };
        auto sampleOccupancy = [&] {
            const RingOccupancy occ = ringOccupancy(ring, want);
            maxPending = std::max(maxPending, occ.raw);
            maxAhead   = std::max(maxAhead, occ.ahead);
            maxDead    = std::max(maxDead, occ.dead);
            if (occ.dead) ++deadSightings;
            misordered += occ.misordered;
        };

        // `realtime` paces the pretend RT at the rate a device would: a block of
        // n frames takes n/48 ms at 48 kHz. The fast 1 ms tick is a DELIBERATE
        // over-drive for the steady-state run — it consumes ~10x real time and
        // is the harshest pacing pressure the pump can be put under — but it is
        // the wrong instrument for a SEEK, where the pump has to shed the
        // abandoned run and refill a whole lead before the RT arrives. At 10x
        // real time it gets a tenth of the budget a real device would give it
        // and can legitimately need a second reposition; that would be
        // measuring the test's clock, not the pump.
        auto runBlocks = [&](int count, bool realtime = false) {
            for (int i = 0; i < count; ++i) {
                const std::size_t n = BLOCKS[i % 6];
                clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(
                    realtime ? (long long)std::max<std::size_t>(1, n / 48) : 1LL));
                sampleOccupancy();
                std::fill(out.begin(), out.begin() + (std::ptrdiff_t)n, 0.0f);
                g.wantPos = want;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, n, want, g, ring, reader, fade, st);
                for (std::size_t k = 0; k < n; ++k) {
                    const float expect = rampAt(want + (std::int64_t)k);
                    if (out[k] == 0.0f)        ++silentFrames;
                    else if (out[k] != expect) ++bad;
                    else                       ++summedFrames;
                }
                want += (std::int64_t)n;
                rtWant.store(want, std::memory_order_release);
            }
        };

        // The RT STANDING STILL: stamping where it is and consuming nothing,
        // so the pump can take a seek and re-cover its lead before the moving
        // window below starts. (It once also made "exactly one reposition"
        // countable here; that only held if the pump was woken inside the 20
        // ticks, so the count moved to T2s — QBX-204.)
        auto holdStill = [&](int ticks) {
            for (int i = 0; i < ticks; ++i) {
                clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };

        runBlocks(40);                 // warm up: let the pump reach its lead
        pump.resetStats();
        resetWindow();
        std::uint64_t dropped0 = ring.dropped();
        const auto steadyT0 = std::chrono::steady_clock::now();
        runBlocks(500);
        const long long steadyMs = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - steadyT0).count();
        const std::uint64_t passesSteady = pump.loopPasses();

        const std::uint64_t reposSteady = pump.repositions();
        const std::uint64_t catchSteady = pump.catchUps();
        printf("     steady: %llu blocks, %llu summed frames, %llu silent, "
               "maxPending=%u (ahead of the RT %u, dead %u, dead seen in %zu blocks, "
               "%llu dropped), repositions=%llu, catchUps=%llu, loop passes %llu in %lld ms\n",
               500ULL, (unsigned long long)summedFrames,
               (unsigned long long)silentFrames, (unsigned)maxPending, (unsigned)maxAhead,
               (unsigned)maxDead, deadSightings,
               (unsigned long long)(ring.dropped() - dropped0),
               (unsigned long long)reposSteady, (unsigned long long)catchSteady,
               (unsigned long long)passesSteady, steadyMs);

        CHECK(bad == 0,
              "L1a T2: every frame the stream delivered is the RIGHT frame "
              "(contiguous positions, no duplication)");
        // EXACT, and not load-sensitive (QBX-447): the pace bounds what the pump
        // holds AHEAD of the RT however late it is woken - a block decided on an
        // older stamp is only more conservative. What a late COMMIT adds is a
        // dead entry behind the RT, which the RT drops on this read: QBX-446's
        // load loop saw the raw count read ceil(lead/block) + 2 for exactly that
        // reason. Entries are counted ahead whatever their run, so a pump that
        // runs past its lead and then repositions (main before QBX-446, on a
        // torn read) is still counted: the torn window below forces it.
        CHECK(maxAhead <= DEPTH - 1,
              "L1a T2: the pump never runs further ahead than its lead "
              "(entries the RT can still play <= ceil(lead/block) + 1)");
        CHECK(misordered == 0,
              "L1a T2: the pump commits each run in position order (no block twice, "
              "none out of order)");
        // Timing-dependent, so it is REPORTED and bounded loosely rather than
        // asserted tightly: this is a 1 ms tick against a 2 ms pump nap on a
        // machine that is also running a test suite.
        CHECK(silentFrames * 20 < summedFrames,
              "L1a T2: starvation stays under 5% of frames on an idle box "
              "(reported above; a loose bound on purpose)");
        // QBX-204: THE EXACT COUNT IS T2s's, NOT THIS RUN's. `repositions == 0`
        // used to be asserted here, over a pump thread racing a 1 ms sleep, and
        // it failed whenever the OS did not wake the pump in time (one run in
        // six under load, measured before QBX-214) — a measurement of the
        // scheduler. T2s above asserts it, and catchUps == 0, exactly, with no
        // clock. What only THIS run can see is the thread: loop()'s idle wait
        // and its wake-up. So the late blocks of either kind — a catch-up
        // (QBX-214) or a reposition — are bounded here as loosely as the
        // starvation, a ceiling proportional to the run: a pump that
        // repositions on every stamp makes one per block (500; numbers in
        // T2s's header), this one makes 0. Load-sensitive in principle and
        // listed as such in docs/LINUX_GATE.md.
        CHECK((reposSteady + catchSteady) * 20 < 500ULL,
              "L1a T2: the pump is late (a reposition or a catch-up) in under 5% "
              "of blocks (reported above; a loose bound on purpose)");
        // A dead entry is a late commit, so it is bounded like lateness; the RT
        // drops it unplayed (the late window below gates that).
        CHECK(deadSightings * 20 < 500ULL,
              "L1a T2: a dead entry (committed after the RT played past it) is seen "
              "in under 5% of blocks (reported above; a loose bound on purpose)");
        // THE IDLE WAIT WAITS (QBX-447). Each pass of loop() ends in a 1 ms wait,
        // so passes cannot outrun the wall clock; a wait that returns at once
        // spins hundreds of thousands of times in this window. It used to be
        // caught only by an artifact of the in-order consumer (a reposition on
        // a stale stamp made the requestReposition window bad), which the RT
        // with a root page does not have. Loose: a starved pump makes fewer.
        CHECK(passesSteady <= 4ULL * (unsigned long long)steadyMs + 100ULL,
              "L1a T2: loop()'s idle wait waits (passes <= 4 per ms of the window; "
              "reported above, a loose bound on purpose)");

        // A TORN WINDOW, on the thread (QBX-446). Six torn ticks: the RT
        // stamps, waits until the pump has covered its lead from that stamp,
        // and only then forces one torn read, so it lands on an IDLE wake -
        // the one wake where a block rendered without the pace runs AHEAD.
        // The RT then holds its stamp for 3 ms (the pump wakes about three
        // times) and samples. A torn read skips the wake, so nothing can run
        // ahead; main before QBX-446 rendered that block, one past the lead
        // and then repositioned with the ring full. T2s gates that exactly;
        // this shows the occupancy above still sees it, whatever the run.
        auto tornTick = [&] {
            clock.stamp(want - (std::int64_t)BLOCK, want, 0);
            for (int k = 0; k < 500 &&
                            pump.lastPosition() + (offset_t)BLOCK < (offset_t)(want + LEAD); ++k)
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            pump.forceTornReadsForTest(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            sampleOccupancy();
        };
        pump.resetStats();
        resetWindow();
        for (int k = 0; k < 6; ++k) {
            tornTick();
            runBlocks(10);
        }
        const std::uint64_t tornThreaded = pump.tornReads();
        printf("     torn window: %llu torn read(s) met, %zu summed, %zu silent, %zu bad, "
               "maxPending=%u (ahead of the RT %u, dead %u), repositions=%llu, catchUps=%llu\n",
               (unsigned long long)tornThreaded, summedFrames, silentFrames, bad,
               (unsigned)maxPending, (unsigned)maxAhead, (unsigned)maxDead,
               (unsigned long long)pump.repositions(), (unsigned long long)pump.catchUps());
        CHECK(tornThreaded >= 1,
              "L1a T2 torn: the forced torn reads reached the pump (witness)");
        CHECK(maxAhead <= DEPTH - 1 && misordered == 0 && bad == 0,
              "L1a T2 torn: a torn read never runs the pump past its lead, and every "
              "frame is right");

        // ONE LATE COMMIT, on the thread (QBX-447). The hook holds the pump on
        // its own thread, between deciding a block and committing it, until the
        // RT has played past the block: exactly QBX-446's 1-in-20 event under
        // 24 spinners, and its forced 8 ms sleep. The RT must drop the dead
        // entry and play every frame after it at its own position.
        pump.resetStats();
        resetWindow();
        dropped0 = ring.dropped();
        const std::uint64_t lateC0 = pump.lateCommitsForTest();
        std::atomic<int> lateDone{ 0 };
        offset_t     tLatePos  = -1;
        std::int64_t tLateWant = -1;
        pump.forceLateCommitForTest([&](offset_t pos, length_t frames) {
            tLatePos = pos;
            for (int k = 0; k < 20000 &&
                            rtWant.load(std::memory_order_acquire) < (std::int64_t)(pos + frames); ++k)
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            tLateWant = rtWant.load(std::memory_order_acquire);
            lateDone.store(1, std::memory_order_release);
        });
        runBlocks(60);
        for (int k = 0; k < 100 && !lateDone.load(std::memory_order_acquire); ++k) runBlocks(6);
        const bool lateLanded = lateDone.load(std::memory_order_acquire) != 0;
        const std::uint64_t lateDropped = ring.dropped() - dropped0;
        printf("     late commit: entry %lld..%lld, RT at %lld when it landed; %zu summed, "
               "%zu silent, %zu bad, dropped %llu, maxPending=%u (ahead of the RT %u, "
               "dead %u), repositions=%llu, catchUps=%llu\n",
               (long long)tLatePos, (long long)(tLatePos + BLOCK), (long long)tLateWant,
               summedFrames, silentFrames, bad, (unsigned long long)lateDropped,
               (unsigned)maxPending, (unsigned)maxAhead, (unsigned)maxDead,
               (unsigned long long)pump.repositions(), (unsigned long long)pump.catchUps());
        CHECK(lateLanded && pump.lateCommitsForTest() - lateC0 == 1 &&
                  tLateWant >= (std::int64_t)(tLatePos + BLOCK),
              "L1a T2 late: precondition - the late commit landed wholly behind the RT "
              "(a DEAD entry)");
        CHECK(lateDropped >= 1 && bad == 0 && summedFrames > 0,
              "L1a T2 late: the RT drops the dead entry and every frame it plays is "
              "the RIGHT frame - the stream does not shift");
        CHECK(maxAhead <= DEPTH - 1 && misordered == 0,
              "L1a T2 late: ...and the pump never runs past its lead");

        // ONE SEEK FORWARD, then ONE SEEK BACK, then the explicit request — on
        // the THREAD. Their exact counts ("exactly one reposition" each, and
        // none for a clock that stands still) are T2s's: here they depended on
        // the pump being woken inside a 20 ms window, which is the scheduler
        // again (QBX-204). What is asserted here is what no amount of lateness
        // can excuse: after each seek the stream resumes at the new position
        // and every frame it delivers is the right one. The counts are printed.
        auto seekWindow = [&](const char *what) {
            const std::uint64_t r = pump.repositions();
            pump.resetStats();
            bad = summedFrames = silentFrames = 0;
            runBlocks(30, /*realtime=*/true);
            printf("     %s: %llu reposition(s) at the seek; after it %zu summed, "
                   "%zu silent, %zu bad, repositions=%llu, catchUps=%llu\n",
                   what, (unsigned long long)r, summedFrames, silentFrames, bad,
                   (unsigned long long)pump.repositions(),
                   (unsigned long long)pump.catchUps());
        };

        pump.resetStats();
        want += 2000000;                       // far past the covered range
        holdStill(20);
        seekWindow("seek forward");
        CHECK(bad == 0 && summedFrames > 0,
              "L1a T2: after a seek FORWARD the stream resumes at the new position, "
              "every frame right");

        pump.resetStats();
        want = 4096;                           // back, far behind the lead
        holdStill(20);
        seekWindow("seek back");
        CHECK(bad == 0 && summedFrames > 0,
              "L1a T2: ...and after a seek BACK too");

        pump.resetStats();
        pump.requestReposition();
        holdStill(20);
        seekWindow("requestReposition");
        CHECK(bad == 0 && summedFrames > 0,
              "L1a T2: ...and after requestReposition() too");

        pump.stop();
        CHECK(!pump.running(), "L1a T2: the pump thread joins");
    }

    // ==================================================================
    // QBX-214 — the pump at an ASIO-sized block.
    //
    // T5 a SMALL fall-behind is a catch-up: the instrument is not reset;
    // T6 the pump at BLOCK = 256 with the DEFAULT lead keeps up in real time.
    //
    // On ASIO the device block is 256 frames, so the plan's default lead is 2
    // blocks = 10.7 ms. The pump's idle nap was a sleep_for(2 ms) that Windows
    // stretches to its 15.6 ms tick, so every nap ended with the clock past the
    // pump: a reposition per wake, and for an instrument a reset + chase +
    // pre-roll per 256-frame block. T2 above runs BLOCK = 1024 with a 4-block
    // lead and could not see it.
    // ==================================================================

    // --- T5: a small fall-behind is a catch-up (synchronous, deterministic)
    {
        printf("\n=== QBX-214 T5: a pump 768 frames late CATCHES UP ===\n");

        const length_t BLOCK = 256;
        CountingGen **slot = new CountingGen *(nullptr);
        auto proc = std::make_shared<twPluginSlotProcessor>(
            env,
            [slot]() -> std::unique_ptr<twPlugin> {
                CountingGen *g = new CountingGen();
                *slot = g;
                return std::unique_ptr<twPlugin>(g);
            },
            twPluginIoLayout{ 0, 2 });
        proc->setChannelCount(2);
        CountingGen *gen = *slot;
        delete slot;
        // A note held over the whole test, so a reposition has to pre-roll and
        // its cost shows in the frame count.
        proc->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
        proc->setLiveOwned(true);

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)env.getSRate();
        plan->outputTrack = 0;
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name     = "inst";
            t.channels = 2;
            t.inserts.push_back(proc);
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "QBX-214 T5: the plan finalizes");

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t)BLOCK, plan->requiredRingDepth());
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);

        // The pump has to BE the pump: a live-owned processor answers silence to
        // any other thread, and the marker is sticky, so this is a thread of
        // its own (see the L1a AC2 note above).
        std::thread th([&] {
            auto drain = [&] { twLiveRingEntry e; while (ring.peek(e)) ring.pop(); };
            const std::int64_t base = 480000;    // 10 s in: a real pre-roll is 4 s
            clock.stamp(base - BLOCK, base, 0);
            while (pump.renderOneBlock()) {}     // the first reposition + the lead
            drain();
            pump.resetStats();

            const int          resets0 = gen ? gen->resets() : -1;
            const std::int64_t frames0 = gen ? gen->frames() : -1;
            // Late by three blocks: the shape of one Windows tick at 256 frames.
            const std::int64_t late = pump.lastPosition() + BLOCK + 3 * BLOCK;
            clock.stamp(late - BLOCK, late, 0);
            pump.renderOneBlock();
            drain();

            CHECK(gen && gen->resets() == resets0,
                  "QBX-214 T5: a pump 768 frames late does NOT reset the instrument");
            CHECK(pump.repositions() == 0 && pump.catchUps() == 1,
                  "QBX-214 T5: ...it is counted as ONE catch-up, not a reposition");
            CHECK(gen && gen->frames() - frames0 == 3 * BLOCK + BLOCK,
                  "QBX-214 T5: ...the instrument rendered the gap and the block, "
                  "and no pre-roll");
            CHECK(pump.lastPosition() == late,
                  "QBX-214 T5: ...and the block it rendered is where the clock is");

            // A SEEK is still a reposition, and still resets.
            pump.resetStats();
            const std::int64_t seek = late + 2000000;
            clock.stamp(seek - BLOCK, seek, 0);
            pump.renderOneBlock();
            drain();
            CHECK(pump.repositions() == 1,
                  "QBX-214 T5: a jump of 2,000,000 frames is exactly one reposition");
            CHECK(gen && gen->resets() == resets0 + 1,
                  "QBX-214 T5: ...and that one DOES reset the instrument");
        });
        th.join();
    }

    // --- T6: BLOCK = 256 with the default lead, threaded, in real time -----
    {
        printf("\n=== QBX-214 T6: the pump keeps up at an ASIO block of 256 ===\n");

        const length_t BLOCK = 256;
        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)env.getSRate();
        plan->outputTrack = 0;                   // leadFrames left at the DEFAULT
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name     = "ramp";
            t.channels = 1;
            t.input    = std::make_shared<RampInput>();
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "QBX-214 T6: the plan finalizes");
        CHECK(plan->leadFrames == 2 * BLOCK,
              "QBX-214 T6: the default lead is two blocks (10.7 ms at 48 kHz)");

        twLiveMixRing   ring;
        twLiveMixReader reader;
        twLiveMixState  fade;
        ring.reset(1, (std::uint32_t)BLOCK, plan->requiredRingDepth());
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);
        pump.start();

        // The pretend RT on an ABSOLUTE schedule (block k due at t0 + k * 256 /
        // 48000 s) through the same high-resolution waiter the pump now uses,
        // so the test's own clock cannot oversleep into running slow, which
        // would hide exactly the lateness this measures.
        audio::PreciseWaiter rt;
        rt.open();
        std::vector<float> out((std::size_t)BLOCK, 0.0f);
        float *outs[1] = { out.data() };
        twLiveMixGate g; g.haveRoot = true;
        std::int64_t want = 0;
        const std::int64_t blockNs = (std::int64_t)BLOCK * 1000000000LL / env.getSRate();
        std::int64_t due = audio::MidiOutScheduler::hostNowNs();
        std::size_t silent = 0, delivered = 0;

        auto runBlocks = [&](int count) {
            for (int i = 0; i < count; ++i) {
                due += blockNs;
                rt.waitUntil(due);
                clock.stamp(want - (std::int64_t)BLOCK, want, 0);
                std::fill(out.begin(), out.end(), 0.0f);
                g.wantPos = want;
                twLiveStreamStats st;
                twlive::mixStream(outs, 1, (std::size_t)BLOCK, want, g, ring, reader, fade, st);
                for (std::size_t k = 0; k < (std::size_t)BLOCK; ++k) {
                    if (out[k] == 0.0f) ++silent;
                    else                ++delivered;
                }
                want += BLOCK;
            }
        };

        runBlocks(40);                            // warm up
        pump.resetStats();
        silent = delivered = 0;
        const int STEADY = 375;                   // 2 s
        runBlocks(STEADY);
        const std::uint64_t late = pump.repositions() + pump.catchUps();
        printf("     steady: %d blocks, repositions=%llu, catchUps=%llu, "
               "silent=%zu delivered=%zu\n",
               STEADY, (unsigned long long)pump.repositions(),
               (unsigned long long)pump.catchUps(), silent, delivered);
        pump.stop();
        rt.close();

        // REPORTED everywhere, ASSERTED on Windows only: the bound is loose (the
        // test thread is not on MMCSS and can itself oversleep a tick), and on
        // Linux/macOS a 2 ms sleep was always accurate, so the unfixed pump
        // passes there too. This gate demonstrates the Windows failure.
#if defined(_WIN32)
        CHECK(late * 10 <= (std::uint64_t)STEADY,
              "QBX-214 T6: at BLOCK = 256 and the default lead the pump falls "
              "behind in at most 10% of blocks (unfixed: about one in three)");
#else
        printf("     (QBX-214 T6's bound is asserted on Windows only)\n");
#endif
    }

    // --- T3: end to end, through the REAL render callback --------------
    {
        printf("\n=== 21 L1a T3: the live lane through the real callback ===\n");

#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;

        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());

        const std::uint32_t rate = (std::uint32_t)env.getSRate();
        CHECK(spk->openLive(rate, 1) == 0, "L1a T3: openLive() succeeds at the project rate");
        const length_t BLOCK = (length_t)spk->getBackend()->getConfig().bufferFrames;

        // STOPPED: the pump runs its virtual counter from 0 and the RT consumes
        // the stream sequentially. No crossfade, so the assertion is about the
        // samples and not about a ramp.
        spk->setLiveCrossfadeMs(0.0);

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames   = BLOCK;
        plan->sampleRate    = (int)rate;
        plan->outputTrack   = 0;
        plan->stoppedAnchor = 0;
        plan->transport.playing     = false;
        plan->transport.feedEnabled = false;
        {
            twLiveTrackPlan t;
            t.name     = "ramp";
            t.channels = 1;
            t.input    = std::make_shared<RampInput>();
            plan->tracks.push_back(std::move(t));
        }
        plan->finalize();

        LiveGraphPump pump(spk->liveRing(), spk->engineClock());
        pump.setPlan(plan);
        pump.start();

        std::this_thread::sleep_for(std::chrono::milliseconds(400));

        audio::CaptureBackend::CaptureBuffer rec = cap->capturedAudio();
        const std::uint32_t nch = rec.channels ? rec.channels : 1;
        CHECK(rec.frames() > 4096,
              "L1a T3: the callback recorded while the transport was STOPPED");

        // The recording is the ramp: find where it starts, then require a long
        // CONTIGUOUS run of it. A gap would show as a zero (the ramp never is).
        std::size_t start = 0;
        while (start < rec.frames() && rec.samples[start * nch] == 0.0f) ++start;
        std::size_t run = 0, mismatched = 0;
        for (std::size_t i = start; i < rec.frames(); ++i) {
            const float got = rec.samples[i * nch];
            if (got == 0.0f) break;                 // a gap ends the run
            if (got != rampAt((std::int64_t)(i - start))) { ++mismatched; break; }
            ++run;
        }
        printf("     stopped: %llu frames recorded, ramp starts at %llu, "
               "contiguous run %llu\n",
               (unsigned long long)rec.frames(), (unsigned long long)start,
               (unsigned long long)run);
        CHECK(mismatched == 0 && run >= 4096,
              "L1a T3: the recording IS the ramp, contiguous, from the first "
              "block the pump produced");
        if (nch >= 2)
            CHECK(rec.samples[(start + 10) * nch + 1] == rec.samples[(start + 10) * nch],
                  "L1a T3: ...on both device channels (a mono project is L = R = ch0)");

        // NOW ATTACH THE FROZEN LANE. The plan goes to PLAYING so the pump
        // follows the engine clock (this is what L1b's rebuild does), and the
        // transport change is one explicit reposition.
        const std::size_t framesBeforePlay = cap->capturedFrames();
        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "L1a T3: PLAY attaches to the device the live lane opened");
        CHECK(cap->capturedFrames() >= framesBeforePlay,
              "L1a T3: ...with no re-open, so the recording has no hole");

        // Copying the plan the pump is rendering from (QBX-298): the copy must
        // NOT read the source's scratch, which the pump writes every block. It
        // comes out unfinalized; a TSan build names the copy constructor
        // against renderTrack if it reads the arena.
        auto plan2 = std::make_shared<twLivePlan>(*plan);
        CHECK(plan2->scratch(0, 0) == nullptr && plan->scratch(0, 0) != nullptr,
              "L1a T3: a copy of a published plan carries no scratch until its "
              "own finalize() (QBX-298)");
        plan2->transport.playing = true;
        plan2->leadFrames        = 2 * BLOCK;
        plan2->finalize();
        pump.requestReposition();
        pump.setPlan(plan2);

        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        rec = cap->capturedAudio();
        pump.stop();

        // The tone is a constant 0.25 and the ramp never leaves [0.25, 0.75],
        // so a SUMMED frame is >= 0.5 and either lane alone is < 0.5 + eps.
        // Counting them is what shows the two lanes are both in the output.
        std::size_t summed = 0, holes = 0;
        for (std::size_t i = framesBeforePlay; i < rec.frames(); ++i) {
            const float v = rec.samples[i * nch];
            if (v == 0.0f) ++holes;
            else if (v >= 0.4999f) ++summed;
        }
        printf("     playing: %llu frames after the attach, %llu carry BOTH lanes, "
               "%llu holes\n",
               (unsigned long long)(rec.frames() - framesBeforePlay),
               (unsigned long long)summed, (unsigned long long)holes);
        CHECK(summed > 4096,
              "L1a T3: after the attach the output carries the frozen material "
              "SUMMED with the ring (tone 0.25 + ramp >= 0.25)");
        spk->stopOutput();
        spk->closeLive();
    }

    // --- QBX-439: THE HAND-BACK SEAM THROUGH THE REAL CALLBACK -----------
    //
    // Shell inv. 97 item 3 (i), the author's live-handback-seam-is-a-crossfade.
    // A disarm tail: the ring's entries carry the disarm epoch T (they sum
    // while the page in hand is older than T) and the ring's disarm cut names
    // T. The frozen root is a constant 0.25 and the ring a constant 0.5: 0.75
    // while the tail plays. Then the "re-summed" page lands - and it carries
    // DIFFERENT material (-0.25, not 0.25 + the track): the differ half. The
    // engine must fade the page in over the frames the ring fades out, so the
    // output RAMPS from 0.75 to -0.25 (1/120 per frame), never steps:
    //   the hard cut (the rejected alternative) and no fade at all step 1.0,
    //   the ring's fade alone under a page that comes in hard steps 0.5.
    {
        printf("\n=== QBX-439: the hand-back seam through the real callback ===\n");
#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;
        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());
        const std::uint32_t rate = (std::uint32_t)env.getSRate();
        CHECK(spk->openLive(rate, 1) == 0, "QBX-439 seam: openLive() succeeds");
        const length_t BLOCK = (length_t)spk->getBackend()->getConfig().bufferFrames;
        spk->setLiveCrossfadeMs(2.5);
        const std::uint32_t N = spk->liveCrossfadeFrames();
        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "QBX-439 seam: the frozen lane plays");

        const std::uint64_t T = tone->contentEpochNow() + 1;
        spk->liveRing().setDisarmCut(T, 0);
        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames      = BLOCK;
        plan->sampleRate       = (int)rate;
        plan->outputTrack      = 0;
        plan->leadFrames       = 2 * BLOCK;
        plan->flipEpochPrime   = T;
        plan->transport.playing     = true;
        plan->transport.feedEnabled = true;
        {
            twLiveTrackPlan t;
            t.name     = "departing";
            t.channels = 1;
            t.input    = std::make_shared<ConstInput>(0.5f);
            plan->tracks.push_back(std::move(t));
        }
        plan->finalize();
        LiveGraphPump pump(spk->liveRing(), spk->engineClock());
        pump.setPlan(plan);
        pump.requestReposition();
        pump.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::size_t before = cap->capturedFrames();
        tone->amp.store(-0.25f);
        tone->bumpContentEpoch();
        CHECK(tone->contentEpochNow() == T, "QBX-439 seam: the re-summed page is epoch T");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        pump.stop();
        const audio::CaptureBackend::CaptureBuffer rec = cap->capturedAudio();
        const std::uint32_t nch = rec.channels ? rec.channels : 1;
        const std::uint64_t seamFades =
            spk->getAudioEngine() ? spk->getAudioEngine()->liveSeamFades() : 0;
        spk->stopOutput();
        spk->closeLive();

        // From the last 0.75 before the seam to the first steady -0.25 after it.
        std::size_t seam = 0, end = 0, tail = 0;
        for (std::size_t i = before; i < rec.frames(); ++i) {
            const float v = rec.samples[i * nch];
            if (!seam && v < 0.7499f && i > before) seam = i;
            if (seam && v > -0.2501f && v < -0.2499f) { end = i; break; }
        }
        for (std::size_t i = 0; i < seam; ++i)
            if (rec.samples[i * nch] > 0.7499f && rec.samples[i * nch] < 0.7501f) ++tail;
        float worst = 0.0f;
        for (std::size_t i = (seam > 4 ? seam - 4 : 0); seam && i + 1 < rec.frames() && i < end + 4; ++i)
            worst = std::max(worst, std::fabs(rec.samples[(i + 1) * nch] - rec.samples[i * nch]));
        printf("     tail %llu frames at 0.75, seam at %llu, steady -0.25 at %llu (%llu frames), "
               "largest step %.4f, %llu seam fade(s)\n",
               (unsigned long long)tail, (unsigned long long)seam, (unsigned long long)end,
               (unsigned long long)(end - seam), worst,
               (unsigned long long)seamFades);
        CHECK(tail > 4096 && seam > 0 && end > seam,
              "QBX-439 seam: the tail played (page + ring) and the re-summed page took over");
        CHECK(worst <= 2.0f / (float)N,
              "QBX-439 seam: page and ring CROSSFADE across the seam - a ramp of 1/N per "
              "frame, never a step, though the two carry different material");
        CHECK(end - seam + 1 >= N - 2,
              "QBX-439 seam: ...over the ring's whole fade");
        CHECK(seamFades == 1, "QBX-439 seam: ...one engine seam fade");
    }

    // --- QBX-444: THE ARM SEAM THROUGH THE REAL CALLBACK ------------------
    //
    // Shell inv. 97 item 3 (i), the mirror of the block above. An arm while
    // playing: the ring's entries carry the arm epoch A (refused while the
    // page in hand is older - it still HAS the arriving track). The frozen
    // root is a constant 0.25 and the ring a constant 0.5: 0.25 while held.
    // Then the page that ends the arm lands, with DIFFERENT material (-0.5,
    // not 0.25 less the track): the engine must fade it in from the page in
    // hand over the frames the ring fades in, so the output RAMPS from 0.25
    // to 0.0 (0.25/120 per frame), never steps: the page cut hard under the
    // ring's fade-in (main before QBX-444, and the rejected alternative)
    // steps 0.75, as does no fade at all.
    {
        printf("\n=== QBX-444: the arm seam through the real callback ===\n");
#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;
        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());
        const std::uint32_t rate = (std::uint32_t)env.getSRate();
        CHECK(spk->openLive(rate, 1) == 0, "QBX-444 arm seam: openLive() succeeds");
        const length_t BLOCK = (length_t)spk->getBackend()->getConfig().bufferFrames;
        spk->setLiveCrossfadeMs(2.5);
        const std::uint32_t N = spk->liveCrossfadeFrames();
        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "QBX-444 arm seam: the frozen lane plays");

        const std::uint64_t A = tone->contentEpochNow() + 1;
        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames      = BLOCK;
        plan->sampleRate       = (int)rate;
        plan->outputTrack      = 0;
        plan->leadFrames       = 2 * BLOCK;
        plan->flipEpoch        = A;
        plan->transport.playing     = true;
        plan->transport.feedEnabled = true;
        {
            twLiveTrackPlan t;
            t.name     = "arriving";
            t.channels = 1;
            t.input    = std::make_shared<ConstInput>(0.5f);
            plan->tracks.push_back(std::move(t));
        }
        plan->finalize();
        LiveGraphPump pump(spk->liveRing(), spk->engineClock());
        pump.setPlan(plan);
        pump.requestReposition();
        pump.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::size_t before = cap->capturedFrames();
        tone->amp.store(-0.5f);
        tone->bumpContentEpoch();
        CHECK(tone->contentEpochNow() == A, "QBX-444 arm seam: the page that ends the arm is epoch A");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        pump.stop();
        const audio::CaptureBackend::CaptureBuffer rec = cap->capturedAudio();
        const std::uint32_t nch = rec.channels ? rec.channels : 1;
        const std::uint64_t armFades =
            spk->getAudioEngine() ? spk->getAudioEngine()->liveArmSeamFades() : 0;
        const std::uint64_t disarmFades =
            spk->getAudioEngine() ? spk->getAudioEngine()->liveSeamFades() : 0;
        spk->stopOutput();
        spk->closeLive();

        // From the last 0.25 before the seam to the first steady 0.0 after it.
        std::size_t seam = 0, end = 0, held = 0;
        for (std::size_t i = before; i < rec.frames(); ++i) {
            const float v = rec.samples[i * nch];
            if (!seam && v < 0.2499f && i > before) seam = i;
            if (seam && v > -0.0001f && v < 0.0001f) { end = i; break; }
        }
        for (std::size_t i = 0; i < seam; ++i)
            if (rec.samples[i * nch] > 0.2499f && rec.samples[i * nch] < 0.2501f) ++held;
        float worst = 0.0f;
        for (std::size_t i = (seam > 4 ? seam - 4 : 0); seam && i + 1 < rec.frames() && i < end + 4; ++i)
            worst = std::max(worst, std::fabs(rec.samples[(i + 1) * nch] - rec.samples[i * nch]));
        printf("     held %llu frames at 0.25, seam at %llu, steady 0.0 at %llu (%llu frames), "
               "largest step %.4f, %llu arm seam fade(s), %llu disarm seam fade(s)\n",
               (unsigned long long)held, (unsigned long long)seam, (unsigned long long)end,
               (unsigned long long)(end - seam), worst,
               (unsigned long long)armFades, (unsigned long long)disarmFades);
        CHECK(held > 4096 && seam > 0 && end > seam,
              "QBX-444 arm seam: the ring was refused over the page in hand, then the new page took over");
        CHECK(worst <= 0.5f / (float)N,
              "QBX-444 arm seam: page and ring CROSSFADE across the seam - a ramp of 0.25/N per "
              "frame, never a step, though the two carry different material");
        CHECK(end - seam + 1 >= N - 2,
              "QBX-444 arm seam: ...over the ring's whole fade");
        CHECK(armFades == 1 && disarmFades == 0,
              "QBX-444 arm seam: ...one engine ARM seam fade, no disarm one");
    }

    // --- QBX-447: A LATE COMMIT THROUGH THE REAL CALLBACK -----------------
    //
    // What the PRODUCT's RT does with an entry the pump commits after the RT
    // has played past it (L1a T2/T2s model the consumer with a hand-built gate;
    // this is twSpeaker's own). The frozen root is a constant 2.0, so a frame
    // is "root page summed" (> 1.9) or not, and the live lane is the ramp, whose
    // value names its position: rampPos - captureIndex (mod 1000) is the live
    // lane's offset against the device, and it may move only where the engine
    // clock stalls - by exactly the frames the frozen lane did not produce.
    //   A: a late commit with a root page in hand. The RT starves that block,
    //      DROPS the dead entry (twlivering.cc "WHOLLY BEHIND") and plays on at
    //      the same offset.
    //   B: a late commit and then a FULL frozen miss (forceFrozenMissesForTest).
    //      twSpeaker's gate has no root that block (haveRoot = the pull produced
    //      frames), so it reads the ring IN ORDER and plays the dead entry there
    //      (measured, not asserted: one block of late live audio while the
    //      frozen lane is silent and the clock stalls); the next block with a
    //      root realigns by position.
    // So every root-page frame carrying live audio is at the offset the stalls
    // predict, through both. Measured (QBX-447, BLOCK 1024): A dropped +1,
    // offset 976 before and after; B dropped +0, 976 -> 952 across the one
    // stalled block, i.e. aligned.
    {
        printf("\n=== QBX-447: a late commit through the real callback ===\n");
#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        tone->amp.store(2.0f);
        TestPlaybackContext ctx;
        ctx.root = tone;
        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());
        const std::uint32_t rate = (std::uint32_t)env.getSRate();
        CHECK(spk->openLive(rate, 1) == 0, "QBX-447 callback: openLive() succeeds");
        const length_t BLOCK = (length_t)spk->getBackend()->getConfig().bufferFrames;
        spk->setLiveCrossfadeMs(0.0);
        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "QBX-447 callback: the frozen lane plays");
        const std::size_t from = cap->capturedFrames();

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)rate;
        plan->outputTrack = 0;
        plan->leadFrames  = 2 * BLOCK;
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name     = "ramp";
            t.channels = 1;
            t.input    = std::make_shared<RampInput>();
            plan->tracks.push_back(std::move(t));
        }
        plan->finalize();
        LiveGraphPump pump(spk->liveRing(), spk->engineClock());
        pump.setPlan(plan);
        pump.requestReposition();
        pump.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));

        // The hook holds the pump, between deciding a block and committing it,
        // until the engine clock's next frame is past the block.
        std::atomic<long long> posA{ -1 }, nfA{ -1 }, posB{ -1 }, nfB{ -1 };
        auto holdPast = [&](offset_t pos, length_t fr, std::atomic<long long> &nfOut) {
            for (int k = 0; k < 20000; ++k) {
                const twEnginePosition p = spk->engineClock().read();
                if (p.valid() && p.nextFrame >= (std::int64_t)(pos + fr)) break;
                std::this_thread::sleep_for(std::chrono::microseconds(100));
            }
            nfOut = (long long)spk->engineClock().read().nextFrame;
        };
        const std::uint64_t d0 = spk->liveRing().dropped();
        pump.forceLateCommitForTest([&](offset_t pos, length_t fr) {
            posA = (long long)pos;
            holdPast(pos, fr, nfA);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        const std::uint64_t d1 = spk->liveRing().dropped();
        pump.forceLateCommitForTest([&](offset_t pos, length_t fr) {
            posB = (long long)pos;
            holdPast(pos, fr, nfB);
            spk->forceFrozenMissesForTest(1);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        const std::uint64_t d2 = spk->liveRing().dropped();
        const std::uint64_t lateCommits = pump.lateCommitsForTest();
        pump.stop();
        const audio::CaptureBackend::CaptureBuffer rec = cap->capturedAudio();
        const std::uint32_t nch = rec.channels ? rec.channels : 1;
        spk->stopOutput();
        spk->closeLive();

        // Walk the recording. A frame without the root page is a frame the
        // engine clock did not advance for, so the expected offset moves by one
        // there; a root-page frame carrying live audio must be AT it.
        long expected = -1;
        std::size_t checked = 0, shifted = 0, stalled = 0;
        long firstOff = -1, lastOff = -1;
        for (std::size_t i = from; i < rec.frames(); ++i) {
            const float v = rec.samples[i * nch];
            if (!(v > 1.9f)) {
                ++stalled;
                if (expected >= 0) expected = (expected + 999) % 1000;
                continue;
            }
            const float live = v - 2.0f;
            if (std::fabs(live) < 1e-4f) continue;   // the live lane silent here
            const long rp  = std::lround((live - 0.25f) / 0.0005f);
            const long off = (((rp - (long)i) % 1000) + 1000) % 1000;
            if (expected < 0) expected = firstOff = off;
            ++checked;
            if (off != expected) ++shifted;
            lastOff = off;
        }
        printf("     BLOCK=%lld: A entry %lld, clock at %lld when it landed, dropped +%llu; "
               "B entry %lld, clock at %lld, dropped +%llu; %zu live root-page frames "
               "checked, %zu off their offset (first %ld, last %ld), %zu frames without "
               "the root page\n",
               (long long)BLOCK, posA.load(), nfA.load(), (unsigned long long)(d1 - d0),
               posB.load(), nfB.load(), (unsigned long long)(d2 - d1), checked, shifted,
               firstOff, lastOff, stalled);
        CHECK(lateCommits == 2 && posA.load() >= 0 && nfA.load() >= posA.load() + (long long)BLOCK &&
                  posB.load() >= 0 && nfB.load() >= posB.load() + (long long)BLOCK,
              "QBX-447 callback: precondition - both late commits landed wholly behind "
              "the engine clock (DEAD entries)");
        CHECK(d1 - d0 >= 1,
              "QBX-447 callback: with a root page the RT drops the dead entry");
        CHECK(checked > 8192 && shifted == 0,
              "QBX-447 callback: ...and the live lane never shifts against the engine - "
              "not after the dead entry, and not after one played in a frozen miss");
    }

    // --- QBX-448: A FULL MISS AFTER A LATE COMMIT, WITH AND WITHOUT A CLOSURE --
    //
    // playback inv. 27 (author, 2026-12-19). The setup is QBX-447's B: the
    // pump is held between deciding a block and committing it until the RT
    // has played past it (a DEAD entry), and the very next RT block is a FULL
    // frozen miss (forceFrozenMissesForTest). The live lane is the ramp, whose
    // value names its position.
    //   no Closure: the clock STALLS for the miss, and the ring is read IN
    //      ORDER that block - the dead entry is played during the stall (one
    //      block of live audio with no root page, at the dead entry's own
    //      frames), and the next root block realigns. Kept as it was.
    //   Closure:    the miss advances the clock (remedy 3), and the engine
    //      stays the position authority: the dead entry is DROPPED and every
    //      live frame is at the one offset. Before QBX-448 the dead entry was
    //      played in place of the block's own entry: 1 block at the wrong
    //      offset (BLOCK mod 1000 frames late).
    {
        printf("\n=== QBX-448: a full miss after a late commit, with and without a Closure ===\n");
#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        struct Result {
            long long pos = -1, nf = -1;
            std::uint64_t dropped = 0, lateCommits = 0, discarded = 0;
            length_t block = 0;
            std::size_t checked = 0, shifted = 0;
            // no Closure only: live frames heard WITHOUT the root page, and
            // how many of them are not the dead entry's own frames in order.
            std::size_t noRootLive = 0, noRootWrong = 0;
            long firstOff = -1, lastOff = -1;
        };
        auto runCase = [&](bool closure) {
            Result r;
            auto tone = std::make_shared<ToneComponent>(env);
            tone->init();
            tone->amp.store(2.0f);
            TestPlaybackContext ctx;
            ctx.root = tone;
            auto spk = std::make_shared<twSpeaker>(env);
            spk->init();
            spk->setPlaybackContext(&ctx);
            auto *cap = dynamic_cast<audio::CaptureBackend *>(spk->getBackend());
            const std::uint32_t rate = (std::uint32_t)env.getSRate();
            CHECK(spk->openLive(rate, 1) == 0, "QBX-448 callback: openLive() succeeds");
            const length_t BLOCK = (length_t)spk->getBackend()->getConfig().bufferFrames;
            r.block = BLOCK;
            spk->setLiveCrossfadeMs(0.0);
            if (closure) spk->setLiveMasterClosure(true);
            spk->startOutput();
            bool playing = false;
            for (int i = 0; i < 1500 && !playing; ++i) {
                if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(playing, "QBX-448 callback: the frozen lane plays");

            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = (int)rate;
            plan->outputTrack = 0;
            plan->leadFrames  = 2 * BLOCK;
            plan->transport.playing = true;
            {
                twLiveTrackPlan t;
                t.name     = "ramp";
                t.channels = 1;
                t.input    = std::make_shared<RampInput>();
                plan->tracks.push_back(std::move(t));
            }
            plan->finalize();
            LiveGraphPump pump(spk->liveRing(), spk->engineClock());
            pump.setPlan(plan);
            pump.requestReposition();
            pump.start();
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            const std::size_t from = cap->capturedFrames();

            std::atomic<long long> posB{ -1 }, nfB{ -1 };
            const std::uint64_t d0 = spk->liveRing().dropped();
            const std::uint64_t x0 = spk->frozenDiscardedMissFrames();
            pump.forceLateCommitForTest([&](offset_t pos, length_t fr) {
                posB = (long long)pos;
                for (int k = 0; k < 20000; ++k) {
                    const twEnginePosition p = spk->engineClock().read();
                    if (p.valid() && p.nextFrame >= (std::int64_t)(pos + fr)) break;
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                }
                nfB = (long long)spk->engineClock().read().nextFrame;
                spk->forceFrozenMissesForTest(1);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            r.dropped     = spk->liveRing().dropped() - d0;
            r.discarded   = spk->frozenDiscardedMissFrames() - x0;
            r.lateCommits = pump.lateCommitsForTest();
            r.pos = posB.load();
            r.nf  = nfB.load();
            pump.stop();
            const audio::CaptureBackend::CaptureBuffer rec = cap->capturedAudio();
            const std::uint32_t nch = rec.channels ? rec.channels : 1;
            spk->stopOutput();
            if (closure) spk->setLiveMasterClosure(false);
            spk->closeLive();

            // Without a Closure a frame without the root page is one the
            // clock did not advance for (the expected offset moves by one);
            // under a Closure the root is never heard and the clock never
            // stalls, so every live frame is at one offset.
            long expected = -1;
            long deadNext = -1;   // the dead entry's next ramp index, in order
            for (std::size_t i = from; i < rec.frames(); ++i) {
                const float v = rec.samples[i * nch];
                const bool root = !closure && v > 1.9f;
                if (!closure && !root) {
                    if (expected >= 0) expected = (expected + 999) % 1000;
                    if (std::fabs(v) > 1e-4f) {
                        const long rp = std::lround((v - 0.25f) / 0.0005f);
                        if (deadNext < 0) deadNext = (long)(((r.pos % 1000) + 1000) % 1000);
                        if (rp != deadNext) ++r.noRootWrong;
                        deadNext = (deadNext + 1) % 1000;
                        ++r.noRootLive;
                    }
                    continue;
                }
                const float live = root ? v - 2.0f : v;
                if (std::fabs(live) < 1e-4f) continue;
                const long rp  = std::lround((live - 0.25f) / 0.0005f);
                const long off = (((rp - (long)i) % 1000) + 1000) % 1000;
                if (expected < 0) expected = r.firstOff = off;
                ++r.checked;
                if (off != expected) ++r.shifted;
                r.lastOff = off;
            }
            printf("     %s, BLOCK=%lld: dead entry %lld, clock at %lld when it landed, "
                   "dropped +%llu, %llu miss frame(s) advanced without audio; %zu live "
                   "frames checked, %zu off their offset (first %ld, last %ld); %zu live "
                   "frames without the root page, %zu not the dead entry's\n",
                   closure ? "Closure" : "no Closure", (long long)BLOCK, r.pos, r.nf,
                   (unsigned long long)r.dropped, (unsigned long long)r.discarded,
                   r.checked, r.shifted, r.firstOff, r.lastOff, r.noRootLive, r.noRootWrong);
            return r;
        };

        const Result lin = runCase(false);
        CHECK(lin.lateCommits == 1 && lin.pos >= 0 &&
                  lin.nf >= lin.pos + (long long)lin.block && lin.discarded == 0,
              "QBX-448 no Closure: precondition - a DEAD entry, and the miss stalled the clock");
        CHECK(lin.noRootLive == (std::size_t)lin.block && lin.noRootWrong == 0 &&
                  lin.dropped == 0,
              "QBX-448 no Closure: the full miss reads the ring IN ORDER - the dead entry "
              "is played during the stall, whole and in order, and not dropped (kept)");
        CHECK(lin.checked > 8192 && lin.shifted == 0,
              "QBX-448 no Closure: ...and the next root block realigns: no root-page "
              "frame off its offset");

        const Result clos = runCase(true);
        CHECK(clos.lateCommits == 1 && clos.pos >= 0 &&
                  clos.nf >= clos.pos + (long long)clos.block &&
                  clos.discarded == (std::uint64_t)clos.block,
              "QBX-448 Closure: precondition - a DEAD entry, and the full miss advanced "
              "the clock without audio (remedy 3)");
        // `dropped` alone cannot tell the two apart: before QBX-448 the block's
        // own entry was dropped after the dead one played. The offset does.
        CHECK(clos.dropped >= 1 && clos.checked > 8192 && clos.shifted == 0,
              "QBX-448 Closure: the engine stays the position authority in the miss "
              "block - the dead entry is DROPPED, and no live frame is off the one "
              "offset (never played in place of the block's own entry)");
    }

    // --- T4: the rate scope ---------------------------------------------
    {
        printf("\n=== 21 L1a T4: the live lane refuses a rate mismatch ===\n");

        auto tone = std::make_shared<ToneComponent>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;

        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        const std::uint32_t rate = (std::uint32_t)env.getSRate();

        // (a) THE DEVICE IS OURS. Both synthetic backends ADOPT the rate they
        //     are opened with, so the only way to reach a closed-device
        //     mismatch is to ask for one they cannot adopt: rate 0 keeps their
        //     default, which is then not the rate we asked for.
        CHECK(spk->openLive(0, 1) == -1,
              "L1a T4: openLive() at a rate the device will not take is REFUSED");
        CHECK(spk->liveRateRefusals() == 1, "L1a T4: ...and counted");
        CHECK(!spk->liveActive() && spk->deviceState() == DeviceState::CLOSED,
              "L1a T4: ...and the device WE opened is closed again");

        // (b) THE DEVICE IS THE FROZEN LANE'S. A refused arm must leave it
        //     completely alone — the arrangement is playing through it.
        spk->startOutput();
        bool playing = false;
        for (int i = 0; i < 1500 && !playing; ++i) {
            if (spk->getOutputState() == OutputState::PLAYING) { playing = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(playing, "L1a T4: the frozen lane is playing");
        CHECK(spk->openLive(rate + 1000, 1) == -1,
              "L1a T4: arming at the wrong rate on a busy device is REFUSED");
        CHECK(spk->liveRateRefusals() == 2, "L1a T4: ...and counted");
        CHECK(!spk->liveActive() && spk->deviceState() == DeviceState::OPEN &&
                  spk->getOutputState() == OutputState::PLAYING,
              "L1a T4: ...and the frozen lane keeps its device, still playing");

        // ...and the matching rate is accepted on the very same device.
        CHECK(spk->openLive(rate, 1) == 0,
              "L1a T4: the project's own rate is accepted on the open device");
        CHECK(spk->liveActive() && spk->liveRateRefusals() == 2,
              "L1a T4: ...with no further refusal");
        spk->stopOutput();
        spk->closeLive();
        CHECK(spk->deviceState() == DeviceState::CLOSED, "L1a T4: everything closes");
    }

    // --- proposal 45 M3, AC3.6's unit half: A CLOSURE PLAN RENDERS AT EVERY
    // --- WIDTH, WITH NO DEVICE OPENED --------------------------------------
    //
    // The qxa cases measure a Closure through a real capture backend at the
    // project's own width and nothing else. This is the twmonitor::pullChannels
    // precedent applied to the master node: a pure statement about widths 1, 2
    // and 6, made against the pump alone.
    //
    // THE CLAIM. A plan whose OUTPUT track is a master node carrying a gain
    // envelope and summing one live child must deliver, on EVERY channel,
    // child x masterGain. That is the arithmetic AC3.2 put there and it is what
    // "the pump renders the master itself" means; a master node that summed its
    // children and applied nothing would read 0.5 here instead of 0.25, which
    // is precisely the defect the M3 diagnostic found in the plan builder.
    {
        const float kChild  = 0.5f;
        const float kMaster = 0.5f;
        for (idx_t width : { (idx_t)1, (idx_t)2, (idx_t)6 }) {
            const std::size_t BLOCK = 256;

            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = (length_t) BLOCK;
            plan->sampleRate  = 48000;
            plan->transport.playing = true;

            // Track 0: the live child, a constant at kChild.
            twLiveTrackPlan child;
            child.name     = "child";
            child.channels = width;
            child.input    = std::make_shared<ConstInput>(kChild);
            plan->tracks.push_back(std::move(child));

            // Track 1: the MASTER node. It sums track 0 and applies its own
            // fader -- no inserts, because a gain is the one thing whose
            // closed form needs no plugin fixture.
            twLiveTrackPlan master;
            master.name     = "master";
            master.channels = width;
            master.gain.base  = kMaster;
            master.gain.muted = false;
            master.liveChildren.push_back(0);
            plan->outputTrack = (int) plan->tracks.size();
            plan->tracks.push_back(std::move(master));

            plan->masterLinear = false;   // a CLOSURE
            CHECK(plan->finalize(), "M3 T-w: a Closure plan finalizes");

            twLiveMixRing ring;
            ring.reset(width, (std::uint32_t) BLOCK, 4);
            twEngineClock clock;
            clock.invalidate();
            LiveGraphPump pump(ring, clock);
            pump.setPlan(plan);

            float lo = 2.0f, hi = -2.0f;
            idx_t sawChannels = 0;
            std::thread th([&] {
                pump.renderOneBlock();
                twLiveRingEntry e;
                if (ring.peek(e)) {
                    sawChannels = (idx_t) e.channels;
                    for (idx_t c = 0; c < (idx_t) e.channels; ++c)
                        for (std::uint32_t i = 0; i < e.frames; ++i) {
                            lo = std::min(lo, e.channel(c)[i]);
                            hi = std::max(hi, e.channel(c)[i]);
                        }
                    ring.pop();
                }
            });
            th.join();

            const float want = kChild * kMaster;
            CHECK(sawChannels == width,
                  "M3 T-w: a Closure delivers the plan's full width");
            CHECK(std::fabs(lo - want) < 1e-6f && std::fabs(hi - want) < 1e-6f,
                  "M3 T-w: EVERY channel carries child x masterGain "
                  "(the master node applies its own fader, AC3.2)");
        }
    }

    // ------------------------------------------------------------------
    // QBX-287: THE FROZEN ROOT IS PUBLISHED, NOT ASSIGNED. setFrozenDemandRoot()
    // runs on the main thread while the RT pull and the readahead run (a live
    // plan flipping Linear <-> Closure during playback). Three claims:
    //   (a) the setter does not release the old root while a pull block may
    //       still be reading it -- it waits, bounded, for the block to end;
    //   (b) past the bound it PARKS the old root instead of freeing it, and the
    //       next swap that sees a quiescent pull releases it;
    //   (c) under a storm of swaps no root is ever destroyed on the pull thread
    //       and no block mixes two roots' audio.
    // (a) and (b) are deterministic: a gated root parks the pull inside
    // getOutputChannels(). (c) is the stress half, and the case TSan reads
    // (see the playback CONTRACT for what a non-TSan run can and cannot see).
    {
        constexpr length_t BLOCK = 256;
        auto base = std::make_shared<ToneComponent>(env);   // amp 0.25
        base->init();
        audio::AudioEngine engine(base, (uint32_t)env.getSRate());
        engine.startReadahead();
        {
            std::vector<float> L(BLOCK), R(BLOCK);
            bool audible = false;
            for (int i = 0; i < 500 && !audible; ++i) {
                if (pullLR(engine, L, R, BLOCK) == BLOCK && L[0] == 0.25f) audible = true;
                else std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(audible, "QBX-287: the base root plays");
        }

        // One gated pull: install `gatedRoot`, park the pull inside its block,
        // run `swap` on another thread, and report what happened while parked.
        auto parkedSwap = [&](int holdMs, bool &swapReturnedWhileParked,
                              bool &rootAliveWhileParked, std::weak_ptr<twComponent> &w) {
            auto gatedRoot = std::make_shared<TrackedTone>(env, /*gated*/ true);
            gatedRoot->amp.store(0.5f);
            gatedRoot->init();
            engine.setFrozenDemandRoot(gatedRoot);   // no pull running: no wait
            w = gatedRoot;
            gatedRoot.reset();                       // the engine is the owner now

            gRootGateEntered.store(false);
            gRootGateArmed.store(true);
            std::thread puller([&] {
                gRootPullThread.store(std::this_thread::get_id());
                std::vector<float> L(BLOCK), R(BLOCK);
                pullLR(engine, L, R, BLOCK);
            });
            for (int i = 0; i < 2000 && !gRootGateEntered.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(gRootGateEntered.load(), "QBX-287: the pull is parked inside a block of the gated root");

            std::atomic<bool> swapped{false};
            std::thread swapper([&] {
                engine.setFrozenDemandRoot(nullptr);   // back to the base root
                swapped.store(true);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(holdMs));
            swapReturnedWhileParked = swapped.load();
            rootAliveWhileParked = !w.expired();
            if (!rootAliveWhileParked) {
                // The engine released the root the parked pull is reading.
                // Un-parking it now would be a use-after-free, so report and
                // stop here: a deterministic FAIL rather than undefined
                // behaviour (QBX-287 sabotage: the setter's wait removed).
                printf("FAIL QBX-287: the old root was RELEASED under a pull block "
                       "still reading it (swap returned: %s); aborting before the "
                       "pull resumes on freed memory\n",
                       swapReturnedWhileParked ? "yes" : "no");
                fflush(stdout);
                std::_Exit(1);
            }
            gRootGateArmed.store(false);
            swapper.join();
            puller.join();
            gRootPullThread.store(std::thread::id{});
        };

        // (a) held for less than the bound: the swap waits for the block.
        {
            const int destroyedBefore = gRootsDestroyed.load();
            bool returned = true, alive = false;
            std::weak_ptr<twComponent> w;
            parkedSwap(100, returned, alive, w);
            CHECK(!returned,
                  "QBX-287 (a): the swap does not return while a pull block may still read the old root");
            CHECK(alive,
                  "QBX-287 (a): the old root is not released under the parked pull block");
            CHECK(engine.retiredRootCountForTest() == 0,
                  "QBX-287 (a): a block that ends within the bound leaves nothing parked");
            for (int i = 0; i < 2000 && !w.expired(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(w.expired() && gRootsDestroyed.load() == destroyedBefore + 1,
                  "QBX-287 (a): ...and the old root IS released once the block is over");
        }

        // (b) held past the bound: the swap returns, the root is parked alive,
        // and the next swap that finds the pull quiescent releases it.
        {
            bool returned = false, alive = false;
            std::weak_ptr<twComponent> w;
            parkedSwap(600, returned, alive, w);
            CHECK(returned,
                  "QBX-287 (b): past the bound the swap returns rather than hang on a stalled pull");
            CHECK(alive,
                  "QBX-287 (b): ...and the old root is still alive while the pull is parked");
            CHECK(engine.retiredRootCountForTest() == 1,
                  "QBX-287 (b): ...because it was parked, not dropped");
            auto other = std::make_shared<TrackedTone>(env);
            other->init();
            engine.setFrozenDemandRoot(other);       // pull idle: quiescent at once
            CHECK(engine.retiredRootCountForTest() == 0,
                  "QBX-287 (b): the next quiescent swap releases what was parked");
            engine.setFrozenDemandRoot(nullptr);
            // `other` too must be gone before (c) counts: the readahead's
            // per-pass owning copy can outlive the swap by a pass, and a late
            // death landing inside (c) read as 301 of 300 (QBX-297, measured).
            std::weak_ptr<twComponent> wOther = other;
            other.reset();
            for (int i = 0; i < 2000 && (!w.expired() || !wOther.expired()); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(w.expired(), "QBX-287 (b): ...and the parked root is gone");
        }

        // (c) the storm: fresh roots swapped in and out while the pull runs flat
        // out. Each fresh root is owned by the engine alone, so every swap away
        // from one is a candidate for its destruction.
        {
            std::atomic<bool> stop{false};
            std::atomic<int> blocks{0}, mixed{0}, baseBlocks{0}, freshBlocks{0};
            std::thread puller([&] {
                gRootPullThread.store(std::this_thread::get_id());
                std::vector<float> L(BLOCK), R(BLOCK);
                while (!stop.load()) {
                    const length_t n = pullLR(engine, L, R, BLOCK);
                    bool sawBase = false, sawFresh = false;
                    for (length_t i = 0; i < n; ++i) {
                        if (L[i] == 0.25f) sawBase = true;
                        else if (L[i] == 0.5f) sawFresh = true;
                    }
                    if (sawBase && sawFresh) mixed.fetch_add(1);
                    else if (sawBase) baseBlocks.fetch_add(1);
                    else if (sawFresh) freshBlocks.fetch_add(1);
                    blocks.fetch_add(1);
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                }
            });
            const int destroyedBefore = gRootsDestroyed.load();
            constexpr int FLIPS = 300;
            for (int i = 0; i < FLIPS; ++i) {
                auto fresh = std::make_shared<TrackedTone>(env);
                fresh->amp.store(0.5f);
                fresh->init();
                engine.setFrozenDemandRoot(fresh);
                fresh.reset();
                // Mostly too short for the readahead to freeze the fresh root's
                // pages; every 10th long enough that its audio is HEARD, so the
                // no-mixing claim below has both roots' audio to tell apart.
                std::this_thread::sleep_for(std::chrono::microseconds(i % 10 == 0 ? 30000 : 1500));
                engine.setFrozenDemandRoot(nullptr);
                std::this_thread::sleep_for(std::chrono::microseconds(500));
            }
            stop.store(true);
            puller.join();
            gRootPullThread.store(std::thread::id{});
            for (int i = 0; i < 2000 && gRootsDestroyed.load() < destroyedBefore + FLIPS; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));

            printf("     QBX-287 (c): %d blocks pulled across %d swaps (%d base, %d fresh), %d roots destroyed\n",
                   blocks.load(), 2 * FLIPS, baseBlocks.load(), freshBlocks.load(),
                   gRootsDestroyed.load() - destroyedBefore);
            CHECK(blocks.load() > FLIPS, "QBX-287 (c): the pull ran throughout the storm");
            CHECK(gRootsDestroyedOnPull.load() == 0,
                  "QBX-287 (c): no root was ever destroyed on the pull thread");
            CHECK(gRootsDestroyed.load() == destroyedBefore + FLIPS,
                  "QBX-287 (c): every swapped-out root was released (none leaked)");
            CHECK(baseBlocks.load() > 0 && freshBlocks.load() > 0,
                  "QBX-287 (c): both roots' audio was heard during the storm");
            CHECK(mixed.load() == 0, "QBX-287 (c): no pull block mixed two roots' audio");
            CHECK(engine.retiredRootCountForTest() == 0,
                  "QBX-287 (c): nothing left parked");
        }
        engine.stopReadahead();
    }

    // ------------------------------------------------------------------
    // QBX-297: THE SPEAKER'S ENGINE IS PUBLISHED TO THE CALLBACK, NOT OWNED BY
    // IT. With the live lane holding the device open, Play mints an engine and
    // Stop releases it WHILE THE CALLBACK RUNS. The callback used to take an
    // owning std::atomic_load copy, so a Stop landing mid-callback left it the
    // last owner and ~AudioEngine (which joins the readahead) ran on the RT.
    //   (a) a Stop under a callback parked mid-block does not return, and does
    //       not release the engine, until that block is over -- and then the
    //       engine dies on the stopping thread, not the callback's;
    //   (b) past the bound the Stop returns and PARKS the engine, which the
    //       next publish releases -- still not on the callback;
    //   (c) a storm of Play/Stop under the running callback: no engine is ever
    //       destroyed on the RT. (The case TSan reads.)
    {
        printf("\n=== QBX-297: the speaker's engine under a running callback ===\n");
#if defined(_WIN32)
        _putenv((char *)"SMARAGD_AUDIO_BACKEND=capture");
#else
        setenv("SMARAGD_AUDIO_BACKEND", "capture", 1);
#endif
        auto tone = std::make_shared<RtGatedTone>(env);
        tone->init();
        TestPlaybackContext ctx;
        ctx.root = tone;

        auto spk = std::make_shared<twSpeaker>(env);
        spk->init();
        spk->setPlaybackContext(&ctx);
        const std::uint32_t rate = (std::uint32_t)env.getSRate();
        CHECK(spk->openLive(rate, 1) == 0,
              "QBX-297: the live lane opens the device, so the callback runs throughout");
        const int rtDeadBefore = audio::AudioEngine::destroyedOnRtThreadCount();

        // Play, park the callback inside a block that holds the new engine,
        // then Stop from another thread and look while the block is held.
        auto parkedStop = [&](int holdMs, bool &stopReturnedWhileParked,
                              std::size_t &retiredWhileParked) {
            spk->startOutput();   // publishes an engine under the running callback
            gRtGateEntered.store(false);
            gRtGateArmed.store(true);
            for (int i = 0; i < 2000 && !gRtGateEntered.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            CHECK(gRtGateEntered.load(),
                  "QBX-297: the callback is parked inside a block, engine in hand");
            const int deadBefore = audio::AudioEngine::destroyedCount();
            std::atomic<bool> stopped{false};
            std::thread stopper([&] { spk->stopOutput(); stopped.store(true); });
            std::this_thread::sleep_for(std::chrono::milliseconds(holdMs));
            stopReturnedWhileParked = stopped.load();
            retiredWhileParked = spk->retiredEngineCountForTest();
            if (audio::AudioEngine::destroyedCount() != deadBefore) {
                // The engine the parked callback holds was destroyed under it.
                // Un-parking now would run the callback on freed memory, so
                // report and stop: a deterministic FAIL, not undefined
                // behaviour (QBX-297 sabotage: the publisher's wait removed).
                printf("FAIL QBX-297: the engine was DESTROYED under a callback block "
                       "still using it (Stop returned: %s); aborting before the "
                       "callback resumes on freed memory\n",
                       stopReturnedWhileParked ? "yes" : "no");
                fflush(stdout);
                std::_Exit(1);
            }
            gRtGateArmed.store(false);
            stopper.join();
            // Let the released callback finish the block it was in.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        };

        {   // (a) a block that ends within the bound
            bool returned = true;
            std::size_t retired = 99;
            parkedStop(100, returned, retired);
            if (audio::AudioEngine::destroyedOnRtThreadCount() != rtDeadBefore)
                printf("FAIL QBX-297: an engine was DESTROYED ON THE CALLBACK THREAD "
                       "(the RT owned it; sabotage: atomic_load on the RT)\n");
            CHECK(!returned,
                  "QBX-297 (a): Stop does not return while a callback block may still use the engine");
            CHECK(retired == 0,
                  "QBX-297 (a): ...it waits rather than parking, inside the bound");
            CHECK(audio::AudioEngine::destroyedOnRtThreadCount() == rtDeadBefore,
                  "QBX-297 (a): the engine is NOT destroyed on the callback thread");
            CHECK(spk->getAudioEngine() == nullptr && spk->retiredEngineCountForTest() == 0,
                  "QBX-297 (a): ...and it IS released, nothing kept");
        }
        {   // (b) a block that outlasts the bound
            bool returned = false;
            std::size_t retired = 0;
            parkedStop(600, returned, retired);
            CHECK(returned,
                  "QBX-297 (b): past the bound Stop returns rather than hang on a stalled callback");
            CHECK(retired == 1,
                  "QBX-297 (b): ...with the engine PARKED, not released under the block");
            CHECK(audio::AudioEngine::destroyedOnRtThreadCount() == rtDeadBefore,
                  "QBX-297 (b): the parked engine is not destroyed on the callback thread");
            CHECK(spk->retiredEngineCountForTest() == 1,
                  "QBX-297 (b): ...it stays parked after the block ends, until a publish");
            spk->startOutput();   // its releaseEngine() finds the callback quiescent
            CHECK(spk->retiredEngineCountForTest() == 0,
                  "QBX-297 (b): the next publish releases what was parked");
            spk->stopOutput();
            CHECK(audio::AudioEngine::destroyedOnRtThreadCount() == rtDeadBefore,
                  "QBX-297 (b): ...off the callback thread");
        }
        {   // (c) the storm
            constexpr int CYCLES = 60;
            for (int i = 0; i < CYCLES; ++i) {
                spk->startOutput();
                std::this_thread::sleep_for(std::chrono::milliseconds(i % 7));
                spk->stopOutput();
            }
            printf("     QBX-297 (c): %d Play/Stop cycles under the running callback, "
                   "%d engine(s) destroyed on it\n", CYCLES,
                   audio::AudioEngine::destroyedOnRtThreadCount() - rtDeadBefore);
            CHECK(audio::AudioEngine::destroyedOnRtThreadCount() == rtDeadBefore,
                  "QBX-297 (c): no engine was ever destroyed on the callback thread");
            CHECK(spk->retiredEngineCountForTest() == 0 && spk->getAudioEngine() == nullptr,
                  "QBX-297 (c): nothing left parked or published");
        }
        spk->closeLive();
    }

    // QBX-320 remedy 1: A CLOCK STALL IS REPAID OUT OF THE INPUT BACKLOG.
    // A STREAM input (a device ring's shape: sequential, `pos` ignored) under a
    // playing plan, paced by a hand-stamped clock. One block, the clock does
    // NOT advance and the RT notes the stall, exactly as twSpeaker does for a
    // short frozen pull. On the next rendered block the pump must have dropped
    // exactly that block of input, so the material it stamps at position P is
    // the same distance from P after the stall as before it -- in a device ring
    // that distance IS the monitoring latency. Without the resync it is one
    // block less: the stall's frames sit in the input for the rest of the arm.
    {
        printf("\n=== QBX-320: a clock stall is repaid out of the input backlog ===\n");
        const length_t BLOCK = 1024;

        class StreamInput : public twLiveInputSource {
        public:
            std::size_t pull(float *const *out, std::size_t channels,
                             std::size_t frames, offset_t) override {
                for (std::size_t c = 0; c < channels; ++c)
                    for (std::size_t i = 0; i < frames; ++i)
                        out[c][i] = (float)(next_ + i);
                next_ += frames;
                return frames;
            }
            bool isStream() const override { return true; }
            std::size_t discard(std::size_t frames) override {
                next_ += frames; discarded_ += frames; return frames;
            }
            std::uint64_t next_ = 0, discarded_ = 0;
        };
        auto in = std::make_shared<StreamInput>();

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)env.getSRate();
        plan->leadFrames  = 2 * BLOCK;
        plan->outputTrack = 0;
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name = "stream"; t.channels = 1; t.input = in;
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "QBX-320: the plan finalizes");

        twLiveMixRing ring;
        ring.reset(1, (std::uint32_t)BLOCK, 4);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);

        // entry start position -> (first sample value - position)
        std::vector<std::pair<std::int64_t, std::int64_t>> seen;
        std::thread harness([&] {
            std::int64_t nf = 0;
            for (int b = 0; b < 24; ++b) {
                if (b == 10) clock.noteStall((std::uint64_t)BLOCK);   // the RT stalled...
                else if (b > 0) nf += BLOCK;                          // ...and did not advance
                clock.stamp(nf - BLOCK, nf, 0);
                while (pump.renderOneBlock()) {}
                twLiveRingEntry e;
                // The RT drains exactly what it plays: everything wholly behind nf.
                while (ring.peek(e) && e.startPos < nf) {
                    seen.emplace_back(e.startPos, (std::int64_t)e.channel(0)[0] - e.startPos);
                    ring.pop();
                }
            }
        });
        harness.join();

        std::int64_t before = INT64_MIN, after = INT64_MIN;
        for (const auto &p : seen) {
            if (p.first < 8 * BLOCK) before = p.second;
            if (p.first >= 16 * BLOCK && after == INT64_MIN) after = p.second;
        }
        printf("     input offset before the stall %lld, after %lld; resynced %llu frame(s), "
               "discarded %llu\n", (long long)before, (long long)after,
               (unsigned long long)pump.resyncFrames(), (unsigned long long)in->discarded_);
        CHECK(before != INT64_MIN && after != INT64_MIN,
              "QBX-320: blocks were rendered on both sides of the stall");
        CHECK(after - before == (std::int64_t)BLOCK,
              "QBX-320: after the stall the input is exactly one block NEWER at the "
              "same position (the stalled block was dropped, not kept as latency)");
        CHECK(pump.resyncFrames() == (std::uint64_t)BLOCK && in->discarded_ == (std::uint64_t)BLOCK,
              "QBX-320: exactly the stalled frames were resynced, once");
    }

    // QBX-323: A PUMP CATCH-UP IS REPAID OUT OF THE INPUT BACKLOG, like a
    // stall. The same stream input and hand-stamped clock as QBX-320's case,
    // but the CLOCK never stands still: for three callbacks the pump is simply
    // not run (descheduled), the RT drains the ring, and the clock overtakes
    // the pump. On waking it CATCHES UP (nextPos_ jumps to the clock) and
    // pulls no input for the positions it skipped - so without the resync the
    // material it stamps at a position is that many frames OLDER for the rest
    // of the arm. With it, the offset is exactly what it was before, and
    // exactly the skipped frames were dropped, counted apart from a stall's.
    {
        printf("\n=== QBX-323: a pump catch-up is repaid out of the input backlog ===\n");
        const length_t BLOCK = 1024;

        class StreamInput : public twLiveInputSource {
        public:
            std::size_t pull(float *const *out, std::size_t channels,
                             std::size_t frames, offset_t) override {
                for (std::size_t c = 0; c < channels; ++c)
                    for (std::size_t i = 0; i < frames; ++i)
                        out[c][i] = (float)(next_ + i);
                next_ += frames;
                return frames;
            }
            bool isStream() const override { return true; }
            std::size_t discard(std::size_t frames) override {
                next_ += frames; discarded_ += frames; return frames;
            }
            std::uint64_t next_ = 0, discarded_ = 0;
        };
        auto in = std::make_shared<StreamInput>();

        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = (int)env.getSRate();
        plan->leadFrames  = 2 * BLOCK;
        plan->outputTrack = 0;
        plan->transport.playing = true;
        {
            twLiveTrackPlan t;
            t.name = "stream"; t.channels = 1; t.input = in;
            plan->tracks.push_back(std::move(t));
        }
        CHECK(plan->finalize(), "QBX-323: the plan finalizes");

        twLiveMixRing ring;
        ring.reset(1, (std::uint32_t)BLOCK, 4);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);

        std::vector<std::pair<std::int64_t, std::int64_t>> seen;
        std::thread harness([&] {
            std::int64_t nf = 0;
            for (int b = 0; b < 24; ++b) {
                if (b > 0) nf += BLOCK;
                clock.stamp(nf - BLOCK, nf, 0);
                const bool descheduled = (b >= 10 && b < 13);   // the pump is late
                if (!descheduled)
                    while (pump.renderOneBlock()) {}
                twLiveRingEntry e;
                while (ring.peek(e) && e.startPos < nf) {
                    seen.emplace_back(e.startPos, (std::int64_t)e.channel(0)[0] - e.startPos);
                    ring.pop();
                }
            }
        });
        harness.join();

        std::int64_t before = INT64_MIN, after = INT64_MIN;
        for (const auto &p : seen) {
            if (p.first < 8 * BLOCK) before = p.second;
            if (p.first >= 16 * BLOCK && after == INT64_MIN) after = p.second;
        }
        printf("     input offset before the catch-up %lld, after %lld; %llu catch-up(s), "
               "%llu reposition(s), catch-up resync %llu frame(s), stall resync %llu, "
               "discarded %llu\n", (long long)before, (long long)after,
               (unsigned long long)pump.catchUps(), (unsigned long long)pump.repositions(),
               (unsigned long long)pump.catchUpResyncFrames(),
               (unsigned long long)pump.resyncFrames(), (unsigned long long)in->discarded_);
        CHECK(pump.catchUps() == 1,
              "QBX-323: the late pump met exactly one catch-up (the fixture is what it claims)");
        CHECK(before != INT64_MIN && after != INT64_MIN,
              "QBX-323: blocks were rendered on both sides of the catch-up");
        CHECK(after == before,
              "QBX-323: after the catch-up the input is at the SAME offset from the "
              "position (the skipped positions' input was dropped, not kept as latency)");
        CHECK(pump.catchUpResyncFrames() == in->discarded_ && in->discarded_ > 0 &&
                  in->discarded_ % (std::uint64_t)BLOCK == 0,
              "QBX-323: exactly the skipped frames were dropped, whole blocks");
        CHECK(pump.resyncFrames() == 0,
              "QBX-323: ...and none of it is counted as a stall's resync");
    }

    // QBX-320 remedy 3's engine half: advanceWithoutAudio() moves the playhead
    // by exactly the frames asked for and wraps at the cycle end the way the
    // pull does -- a step never crosses loopEnd, a position at loopEnd goes to
    // loopStart.
    {
        printf("\n=== QBX-320: advanceWithoutAudio moves the clock, wrapping like the pull ===\n");
        auto base = std::make_shared<ToneComponent>(env);
        base->init();
        audio::AudioEngine engine(base, (uint32_t)env.getSRate());
        engine.seekTo(0);
        engine.advanceWithoutAudio(1024);
        CHECK(engine.currentPosition() == 1024, "QBX-320: no cycle: 0 + 1024 = 1024");
        engine.setLoopBoundaries(true, 1000, 5000);
        engine.seekTo(4500);
        engine.advanceWithoutAudio(1024);
        CHECK(engine.currentPosition() == 1524,
              "QBX-320: cycling: 4500 + 1024 wraps at 5000 to 1000 and lands on 1524");
        engine.seekTo(5000);
        engine.advanceWithoutAudio(100);
        CHECK(engine.currentPosition() == 1100,
              "QBX-320: cycling: a playhead AT loopEnd goes to loopStart first");
    }

    // PROPOSAL 60 M6 (QBX-411): THE ROOT IS READ AHEAD. Every position across
    // the engine's API is TIMELINE; inside, the root is read at timeline +
    // readAhead(), and the read-ahead is adopted only TOGETHER with a seek.
    // RampComponent names its own position in every sample, so the pulled
    // value says which root frame the engine read.
    {
        printf("\n=== proposal 60 M6: the engine reads the root at P + readAhead ===\n");
        auto src = std::make_shared<RampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        std::vector<float> L(BLOCK), R(BLOCK);

        // A start: seekTo() adopts the target set before it.
        engine.setReadAhead(1000);
        CHECK(engine.readAhead() == 0, "M6: setReadAhead alone adopts nothing (no seek yet)");
        engine.seekTo(5000);
        CHECK(engine.readAhead() == 1000, "M6: seekTo adopts the pending read-ahead");
        CHECK(engine.currentPosition() == 5000, "M6: currentPosition() is TIMELINE after a seek");
        CHECK(engine.rootReadPosition() == 6000, "M6: the root is read at P + readAhead");
        engine.startReadahead();
        bool got = false;
        uint64_t before = 0;
        for (int i = 0; i < 500 && !got; ++i) {
            before = engine.currentPosition();
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] != 0.0f) got = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got, "M6: playback from a read-ahead start produces audio");
        CHECK(got && L[0] == rampVal((long long)(before + 1000)),
              "M6: the first pulled frame is the ROOT's frame P + 1000");
        CHECK(engine.currentPosition() == before + BLOCK,
              "M6: the timeline position advances by the frames pulled");

        // A live locate: the RT adopts the seek and the new read-ahead at once.
        engine.setReadAhead(2000);
        engine.requestSeek(20000);
        got = false;
        for (int i = 0; i < 500 && !got; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && engine.readAhead() == 2000 && L[0] != 0.0f) got = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        // The first full block after the adoption starts at 20000, or later
        // if the readahead was still behind for a block or two; either way the
        // pulled frame is the root's frame timeline + 2000.
        const uint64_t after = engine.currentPosition();
        CHECK(got && after >= 20000 + BLOCK && after < 20000 + 64 * BLOCK,
              "M6: a live locate lands on the TIMELINE target");
        CHECK(got && L[0] == rampVal((long long)(after - BLOCK + 2000)),
              "M6: after a live locate the root is read at P + the NEW read-ahead");

        // Loop bounds are TIMELINE: a wrap returns to loopStart's timeline
        // frame, read at loopStart + readAhead.
        engine.setLoopBoundaries(true, 0, 3ull * BLOCK);
        engine.requestSeek(2ull * BLOCK);
        bool sawWrap = false;
        for (int i = 0; i < 2000 && !sawWrap; ++i) {
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && L[0] == rampVal(2000)) sawWrap = true;
            else if (n < BLOCK) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(sawWrap, "M6: a cycle wraps to the TIMELINE loop start, read ahead");
        engine.stopReadahead();
    }

    // PROPOSAL 60 M8 (QBX-413, D12): A READ-AHEAD CHANGE WHILE PLAYING FLIPS AT
    // ONCE, UNDER THE CROSSFADE, WITH THE PLAYHEAD UNMOVED. The root's
    // alignment changes (`lat`), its content epoch is bumped, and the engine
    // is handed the new read-ahead with that epoch -- what
    // twSpeaker::followPathLatency() does after a publication. `sign` flips
    // with every change, so the two alignments are DIFFERENT audio and every
    // pulled sample can be checked against the one thing it may be:
    //   * before the flip, the OLD alignment at the OLD offset: s0 * ramp(P);
    //   * inside the crossfade (frame d of N), the linear blend
    //     o + (d/N)(n - o) of that and the new stream;
    //   * after it, the NEW alignment at the NEW offset: s1 * ramp(P).
    // The new alignment read at the old offset (the HOLD broken) and the old
    // alignment at the new offset (a flip that did not wait for the new
    // pages) are both neither, and fail. The timeline advances by exactly
    // BLOCK on every pull and no pull is short: a flip never stalls.
    //   (1) SHRINK by more than a page (70000 -> 1000): the new position's
    //       page is BEHIND the playhead's, and only the readahead's widened
    //       window re-freezes it; without that the flip waits until the new
    //       position walks into a page the window covers, some 60 blocks.
    //   (2) GROW inside one page (1000 -> 1500).
    //   (3) GROW across a page boundary (1500 -> 65500) with SLOW pages: the
    //       old offset's page is re-frozen first and lands ~40 ms before the
    //       new one; the hold must keep the old offset on the old page.
    {
        printf("\n=== proposal 60 M8: a running read-ahead change flips under the crossfade ===\n");
        auto src = std::make_shared<AlignRampComponent>(env);
        src->init();
        src->lat.store(70000);
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        constexpr uint32_t FADE = 120;
        engine.setFlipCrossfadeFrames(FADE);
        std::vector<float> L(BLOCK), R(BLOCK);

        engine.setReadAhead(70000);
        engine.seekTo(63576);
        engine.startReadahead();
        bool got = false;
        for (int i = 0; i < 500 && !got; ++i) {
            const uint64_t at = engine.currentPosition();
            length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK) {
                got = true;
                CHECK(at == 63576, "M8: the first full block starts at the seek target");
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        CHECK(got && L[0] == rampVal(63576), "M8: the old alignment plays the material on time");

        auto change = [&](long long toLat, const char *what, int maxFlipBlock) {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));  // readahead idle
            const int fromSign = src->sign.load();
            const int toSign = -fromSign;
            src->lat.store(toLat);
            src->sign.store(toSign);
            src->bumpContentEpoch();
            const uint64_t flips0 = engine.readAheadFlips();
            engine.setReadAhead((uint64_t) toLat, src->contentEpochNow());
            int flipBlock = -1, bad = 0, shortPulls = 0, timelineJumps = 0;
            uint32_t d = 0;
            bool fading = false, done = false;
            for (int b = 0; b < 200 && !done; ++b) {
                const uint64_t at = engine.currentPosition();
                const uint64_t flipsBefore = engine.readAheadFlips();
                const length_t n = pullLR(engine, L, R, BLOCK);
                if (n != BLOCK) { ++shortPulls; break; }
                if (engine.currentPosition() != at + BLOCK) ++timelineJumps;
                if (engine.readAheadFlips() != flipsBefore) { fading = true; flipBlock = b; }
                for (length_t i = 0; i < BLOCK; ++i) {
                    const long long p = (long long) at + (long long) i;
                    const float o = (float) fromSign * rampVal(p);
                    const float nw = (float) toSign * rampVal(p);
                    float want;
                    if (!fading) want = o;
                    else if (d < FADE) { const float t = (float) d / (float) FADE;
                                         want = o + t * (nw - o); ++d; }
                    else want = nw;
                    if (L[i] != want) {
                        if (bad < 4)
                            printf("     %s: block %d frame %lld: got %.6f want %.6f (fading %d, d %u)\n",
                                   what, b, p, L[i], want, (int) fading, d);
                        ++bad;
                    }
                }
                if (fading && d >= FADE && b > flipBlock + 2) done = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            printf("     %s: flip at block %d, %d bad sample(s), %d short pull(s), "
                   "%d timeline jump(s), fade %u\n", what, flipBlock, bad, shortPulls,
                   timelineJumps, engine.lastFlipFadeFrames());
            CHECK(flipBlock >= 0, "M8: the running transport flips (no seek, no restart)");
            CHECK(flipBlock <= maxFlipBlock, "M8: ...as soon as the new pages are in");
            CHECK(engine.readAheadFlips() == flips0 + 1, "M8: exactly ONE flip per change");
            CHECK(engine.readAhead() == (uint64_t) toLat,
                  "M8: the read-ahead moved by exactly the difference");
            CHECK(engine.lastFlipFadeFrames() == FADE, "M8: one full crossfade");
            CHECK(bad == 0, "M8: every sample is old@old, the linear blend, or new@new");
            CHECK(shortPulls == 0, "M8: no pull is short -- the flip never stalls");
            CHECK(timelineJumps == 0, "M8: the timeline advances by exactly the frames pulled");
        };
        change(1000, "(1) shrink 70000 -> 1000, more than a page", 20);
        change(1500, "(2) grow 1000 -> 1500 inside a page", 20);
        src->renderDelayMs.store(40);
        change(65500, "(3) grow 1500 -> 65500 across a page, slow pages", 40);
        src->renderDelayMs.store(0);

        // A target set for a SEEK (M6's kAdoptAtSeek) is never flipped to.
        src->lat.store(700);
        src->bumpContentEpoch();
        const uint64_t f0 = engine.readAheadFlips();
        engine.setReadAhead(700);
        for (int i = 0; i < 10; ++i) pullLR(engine, L, R, BLOCK);
        CHECK(engine.readAhead() == 65500 && engine.readAheadFlips() == f0,
              "M8: a target set for a seek (M6) is NOT flipped to while playing");
        engine.stopReadahead();
    }

    // QBX-438: THE LIVE LANE'S PAGE HOLD in the engine. The root's content
    // changes (sign, epoch bumped, alignment unchanged): with the hold at the
    // new epoch the RT keeps serving the OLD page in hand - old content,
    // served epoch below the hold - however long the re-frozen page has been
    // there; the first pull without the hold adopts the new one. A hold with
    // NO older page covering the position (after a seek) is soft: the new
    // page is served, never silence, and counted (liveHoldMisses).
    {
        printf("\n=== QBX-438: the live page hold ===\n");
        auto src = std::make_shared<AlignRampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        std::vector<float> L(BLOCK), R(BLOCK);
        engine.seekTo(1000);
        engine.startReadahead();
        bool got = false;
        for (int i = 0; i < 500 && !got; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK) got = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got, "QBX-438 hold: the engine plays");
        src->sign.store(-1);
        src->bumpContentEpoch();
        const std::uint64_t e1 = src->contentEpochNow();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));   // re-frozen by now
        int oldWhileHeld = 0, held = 0, servedBelow = 0;
        for (int b = 0; b < 8; ++b) {
            const uint64_t at = engine.currentPosition();
            engine.setLiveHoldEpoch(e1);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            ++held;
            if (L[0] == rampVal((long long) at) && L[BLOCK - 1] == rampVal((long long) at + BLOCK - 1))
                ++oldWhileHeld;
            if (engine.servedContentEpoch() < e1) ++servedBelow;
        }
        CHECK(held == 8 && oldWhileHeld == 8 && servedBelow == 8,
              "QBX-438 hold: held, the page in hand plays on (old content, epoch below the hold)");
        engine.setLiveHoldEpoch(0);
        bool flipped = false;
        for (int b = 0; b < 20 && !flipped; ++b) {
            const uint64_t at = engine.currentPosition();
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            flipped = L[0] == -rampVal((long long) at);
        }
        CHECK(flipped && engine.servedContentEpoch() >= e1,
              "QBX-438 hold: released, the re-summed page is adopted at once");

        // Soft: a seek leaves no older page anywhere; the hold must not silence.
        src->sign.store(1);
        src->bumpContentEpoch();
        const std::uint64_t e2 = src->contentEpochNow();
        engine.seekTo(400000);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const std::uint64_t misses0 = engine.liveHoldMisses();
        bool heard = false;
        for (int i = 0; i < 50 && !heard; ++i) {
            const uint64_t at = engine.currentPosition();
            engine.setLiveHoldEpoch(e2);
            const length_t n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK) heard = L[0] == rampVal((long long) at);
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(heard && engine.liveHoldMisses() > misses0,
              "QBX-438 hold: with no older page the new one is served (soft), and counted");
        engine.setLiveHoldEpoch(0);
        engine.stopReadahead();
    }

    // QBX-439: THE LIVE HAND-BACK SEAM in the engine (setLiveSeam). The
    // re-summed page a disarm waits for (epoch >= the ring's disarm epoch T)
    // is CROSSFADED in from the page it replaces at the same root position,
    // over the frames the ring fades its copy out - the author's convention
    // live-handback-seam-is-a-crossfade. The content here CHANGES across the
    // seam (sign), which is the "differ" half: every sample of the fade must
    // be exactly the linear blend old + t(new - old), then the new page; one
    // seam is one fade, and a later page boundary is not another; with no
    // seam epoch the adoption stays hard (QBX-438's test, and every edit).
    {
        printf("\n=== QBX-439: the live hand-back seam crossfade ===\n");
        auto src = std::make_shared<AlignRampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        constexpr uint32_t FADE = 120;
        std::vector<float> L(BLOCK), R(BLOCK);
        engine.seekTo(1000);
        engine.startReadahead();
        bool got = false;
        for (int i = 0; i < 500 && !got; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK) got = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got, "QBX-439 seam: the engine plays");
        src->sign.store(-1);
        src->bumpContentEpoch();
        const std::uint64_t t1 = src->contentEpochNow();
        // Re-frozen over every block pulled below, readahead parked (QBX-459).
        CHECK(settleRefrozen(engine, *src, t1, 90 * BLOCK),
              "QBX-439 seam: the root is re-frozen ahead of the playhead, readahead parked");
        // The tail: the ring's queued entries hold the old page (QBX-438).
        int oldHeld = 0;
        for (int b = 0; b < 3; ++b) {
            const uint64_t at = engine.currentPosition();
            engine.setLiveHoldEpoch(t1);
            engine.setLiveSeam(t1, FADE);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            if (L[0] == rampVal((long long) at)) ++oldHeld;
        }
        CHECK(oldHeld == 3, "QBX-439 seam: the old page plays on while held");
        const std::uint64_t fades0 = engine.liveSeamFades();
        engine.setLiveHoldEpoch(0);
        engine.setLiveSeam(t1, FADE);
        const uint64_t at = engine.currentPosition();
        const length_t n = pullLR(engine, L, R, BLOCK);
        int bad = 0;
        for (length_t i = 0; i < BLOCK && n == BLOCK; ++i) {
            const long long p = (long long) at + (long long) i;
            const float o  = rampVal(p);
            const float nw = -rampVal(p);
            float want = nw;
            if ((uint32_t) i < FADE) { const float t = (float) i / (float) FADE;
                                       want = o + t * (nw - o); }
            if (L[i] != want) {
                if (bad < 4) printf("     frame %lld: got %.6f want %.6f\n", p, L[i], want);
                ++bad;
            }
        }
        printf("     seam at %llu: %d bad sample(s), %llu seam fade(s)\n",
               (unsigned long long) at, bad,
               (unsigned long long) (engine.liveSeamFades() - fades0));
        CHECK(n == BLOCK && bad == 0,
              "QBX-439 seam: the re-summed page fades in over the ring's 120 frames - "
              "every sample the exact blend old + t(new - old), then the new page");
        CHECK(engine.liveSeamFades() == fades0 + 1, "QBX-439 seam: exactly one seam fade");
        // On through the next page boundary: the new material, no second fade.
        int later = 0;
        for (int b = 0; b < 80; ++b) {
            const uint64_t a2 = engine.currentPosition();
            engine.setLiveSeam(t1, FADE);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            for (length_t i = 0; i < BLOCK; ++i)
                if (L[i] != -rampVal((long long) a2 + (long long) i)) { ++later; break; }
        }
        CHECK(later == 0 && engine.liveSeamFades() == fades0 + 1,
              "QBX-439 seam: past the seam (and a page boundary) the new page plays, unfaded");
        // An EDIT after the seam - the disarm epoch still set, as the ring's
        // cut stays until the next disarm - is adopted hard, as it always was:
        // the page in hand is already at least T.
        engine.releaseReadaheadPassForTest();
        src->sign.store(1);
        src->bumpContentEpoch();
        CHECK(settleRefrozen(engine, *src, src->contentEpochNow(), 24 * BLOCK),
              "QBX-439 seam: re-frozen for the edit, readahead parked");
        bool hard = false;
        for (int b = 0; b < 20 && !hard; ++b) {
            const uint64_t a3 = engine.currentPosition();
            engine.setLiveSeam(t1, FADE);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            hard = L[0] == rampVal((long long) a3);
        }
        CHECK(hard && engine.liveSeamFades() == fades0 + 1,
              "QBX-439 seam: an edit after the seam (T still set) is adopted hard, not faded");
        engine.releaseReadaheadPassForTest();
        engine.setLiveSeam(0, 0);
        engine.stopReadahead();
    }

    // QBX-444: THE ARM SEAM in the engine, the mirror (setLiveSeam's armEpoch).
    // The page that ends a held arm (epoch >= the arm epoch A of the entries
    // the pull plays) drops the arriving track while the ring fades it in, so
    // it is crossfaded in from the page in hand by the same rule, and the pull
    // REPORTS it (liveArmSeamStarted) so the caller fades the ring in over the
    // same frames. The content changes across the seam (the differ half):
    // every sample of the fade the exact blend old + t(new - old). Counted
    // apart from the disarm's seams; a disarm epoch alone reports no arm seam.
    {
        printf("\n=== QBX-444: the live arm seam crossfade ===\n");
        auto src = std::make_shared<AlignRampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        constexpr uint32_t FADE = 120;
        std::vector<float> L(BLOCK), R(BLOCK);
        engine.seekTo(1000);
        engine.startReadahead();
        bool got = false;
        for (int i = 0; i < 500 && !got; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK) got = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got, "QBX-444 arm seam: the engine plays");
        src->sign.store(-1);
        src->bumpContentEpoch();
        const std::uint64_t a1 = src->contentEpochNow();
        // Re-frozen over every block pulled below (3 held + the seam + 80),
        // and the readahead parked while they are pulled (QBX-459).
        CHECK(settleRefrozen(engine, *src, a1, 90 * BLOCK),
              "QBX-444 arm seam: the root is re-frozen ahead of the playhead, readahead parked");
        // The queued entries lack the arriving track: the page in hand (which
        // has it) is held until the arm's own entries are reached (QBX-438).
        int oldHeld = 0;
        for (int b = 0; b < 3; ++b) {
            const uint64_t at = engine.currentPosition();
            engine.setLiveHoldEpoch(a1);
            engine.setLiveSeam(0, FADE, a1);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            if (L[0] == rampVal((long long) at) && !engine.liveArmSeamStarted()) ++oldHeld;
        }
        CHECK(oldHeld == 3, "QBX-444 arm seam: the old page plays on while held, no seam reported");
        const std::uint64_t arms0 = engine.liveArmSeamFades();
        const std::uint64_t disarms0 = engine.liveSeamFades();
        engine.setLiveHoldEpoch(0);
        engine.setLiveSeam(0, FADE, a1);
        const uint64_t at = engine.currentPosition();
        const length_t n = pullLR(engine, L, R, BLOCK);
        const bool started = engine.liveArmSeamStarted();
        int bad = 0;
        for (length_t i = 0; i < BLOCK && n == BLOCK; ++i) {
            const long long p = (long long) at + (long long) i;
            const float o  = rampVal(p);
            const float nw = -rampVal(p);
            float want = nw;
            if ((uint32_t) i < FADE) { const float t = (float) i / (float) FADE;
                                       want = o + t * (nw - o); }
            if (L[i] != want) {
                if (bad < 4) printf("     frame %lld: got %.6f want %.6f\n", p, L[i], want);
                ++bad;
            }
        }
        printf("     arm seam at %llu: %d bad sample(s), started=%d, %llu arm seam fade(s), "
               "%llu disarm seam fade(s)\n",
               (unsigned long long) at, bad, (int) started,
               (unsigned long long) (engine.liveArmSeamFades() - arms0),
               (unsigned long long) (engine.liveSeamFades() - disarms0));
        CHECK(n == BLOCK && bad == 0,
              "QBX-444 arm seam: the page that ends the arm fades in over the ring's 120 "
              "frames - every sample the exact blend old + t(new - old), then the new page");
        CHECK(started, "QBX-444 arm seam: ...and the pull reports it, for the ring's fade-in");
        CHECK(engine.liveArmSeamFades() == arms0 + 1 && engine.liveSeamFades() == disarms0,
              "QBX-444 arm seam: exactly one ARM seam fade, counted apart from the disarm's");
        // On through a page boundary: the new material, no second fade, no report.
        int later = 0, reported = 0;
        for (int b = 0; b < 80; ++b) {
            const uint64_t a2 = engine.currentPosition();
            engine.setLiveSeam(0, FADE, a1);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            if (engine.liveArmSeamStarted()) ++reported;
            for (length_t i = 0; i < BLOCK; ++i)
                if (L[i] != -rampVal((long long) a2 + (long long) i)) { ++later; break; }
        }
        CHECK(later == 0 && reported == 0 && engine.liveArmSeamFades() == arms0 + 1,
              "QBX-444 arm seam: past the seam (and a page boundary) the new page plays, unfaded");
        // A DISARM seam (epoch T, no arm epoch) fades as QBX-439 has it and
        // reports no arm seam: the ring then fades OUT, on its own verdict.
        engine.releaseReadaheadPassForTest();
        src->sign.store(1);
        src->bumpContentEpoch();
        const std::uint64_t t1 = src->contentEpochNow();
        CHECK(settleRefrozen(engine, *src, t1, 24 * BLOCK),
              "QBX-444 arm seam: re-frozen for the disarm seam, readahead parked");
        bool disarmFaded = false, armReported = false;
        for (int b = 0; b < 20 && !disarmFaded; ++b) {
            engine.setLiveSeam(t1, FADE, a1);
            if (pullLR(engine, L, R, BLOCK) != BLOCK) break;
            armReported = armReported || engine.liveArmSeamStarted();
            disarmFaded = engine.liveSeamFades() == disarms0 + 1;
        }
        CHECK(disarmFaded && !armReported && engine.liveArmSeamFades() == arms0 + 1,
              "QBX-444 arm seam: a disarm seam is faded and counted as one, never reported "
              "as an arm seam");
        engine.releaseReadaheadPassForTest();
        engine.setLiveSeam(0, 0);
        engine.stopReadahead();
    }

    // PROPOSAL 60 M10 (QBX-414, D3): THE BACKING IS READ D LATE. The live
    // lane's backing delay makes the engine's read-ahead path(root) - D, which
    // is NEGATIVE over a dry mix: a root-read position below 0 is a LEAD-IN of
    // silence (the root has no material there), the timeline still advances
    // by every frame pulled, and the root's frame 0 follows it exactly.
    {
        printf("\n=== proposal 60 M10: a negative read-ahead is a lead-in of silence ===\n");
        auto src = std::make_shared<RampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        engine.setFlipCrossfadeFrames(0);   // the exact sample checks below
        std::vector<float> L(BLOCK), R(BLOCK);

        // (1) A START: timeline 1000 read at 1000 - 3000 = -2000.
        engine.setReadAhead(-3000);
        engine.seekTo(1000);
        CHECK(engine.readAhead() == -3000, "M10: seekTo adopts a NEGATIVE read-ahead");
        CHECK(engine.currentPosition() == 1000, "M10: the timeline is the seek target");
        CHECK(engine.rootReadPosition() == 0 && engine.leadInFrames() == 2000,
              "M10: root-read -2000 = position 0 with 2000 frames of lead-in owed");
        engine.startReadahead();
        // Wait for page 0, then pull: frames [0, 2000) silent, then the root.
        std::vector<float> got;
        uint64_t tl0 = engine.currentPosition();
        int shortPulls = 0;
        for (int i = 0; i < 400 && got.size() < 6000; ++i) {
            const uint64_t before = engine.currentPosition();
            const length_t n = pullLR(engine, L, R, BLOCK);
            if (n < BLOCK) {
                // Only before page 0 is in (the readahead's first page): a
                // short pull then must not have consumed the lead-in wrongly.
                ++shortPulls;
                got.clear();
                tl0 = engine.currentPosition();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            CHECK(engine.currentPosition() == before + BLOCK,
                  "M10: the timeline advances by every frame pulled, lead-in included");
            got.insert(got.end(), L.begin(), L.end());
        }
        // The pull that first succeeded started at tl0; its root-read was
        // tl0 - 3000.
        bool ok = got.size() >= 6000;
        int bad = 0;
        for (std::size_t i = 0; ok && i < got.size(); ++i) {
            const long long rr = (long long) tl0 + (long long) i - 3000;
            const float want = rr < 0 ? 0.0f : rampVal(rr);
            if (got[i] != want) ++bad;
        }
        CHECK(ok && bad == 0,
              "M10: silence until root frame 0, then the root's frame P + readAhead exactly");
        (void) shortPulls;

        // (2) A RUNNING FLIP INTO A LEAD-IN (arming a latent chain at timeline
        // T < D): readAhead 0 -> -100000. The timeline does not move; the
        // root-read position jumps back below 0 and the stream is silence
        // until root frame 0 again (the backing repeats from its start).
        engine.setReadAhead(0);
        engine.requestSeek(20000);
        for (int i = 0; i < 400; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK && engine.readAhead() == 0 && L[0] != 0.0f) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const uint64_t flips0 = engine.readAheadFlips();
        const uint64_t t1 = engine.currentPosition();
        engine.setReadAhead(-100000, 0);   // a D-only change: any page will do
        length_t n = pullLR(engine, L, R, BLOCK);
        CHECK(n == BLOCK && engine.readAheadFlips() == flips0 + 1 && engine.readAhead() == -100000,
              "M10: a running flip to a negative read-ahead is taken at once");
        CHECK(engine.currentPosition() == t1 + BLOCK,
              "M10: the flip does not move the timeline");
        CHECK(engine.leadInFrames() == (uint64_t) (100000 - (long long) t1 - BLOCK),
              "M10: the flip owes exactly the new root-read position's lead-in");
        bool silent = true;
        for (length_t i = 0; i < BLOCK; ++i) if (L[i] != 0.0f) silent = false;
        CHECK(silent, "M10: the flipped-to lead-in is silence");

        // (3) ...and back: readAhead -100000 -> 0 while inside the lead-in.
        const uint64_t t2 = engine.currentPosition();
        engine.setReadAhead(0, 0);
        bool back = false;
        for (int i = 0; i < 400 && !back; ++i) {
            const uint64_t before = engine.currentPosition();
            n = pullLR(engine, L, R, BLOCK);
            if (n == BLOCK && engine.readAhead() == 0) {
                back = true;
                CHECK(L[0] == rampVal((long long) before) && engine.leadInFrames() == 0,
                      "M10: out of the lead-in, the root is read at the timeline again");
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        CHECK(back && engine.currentPosition() > t2, "M10: the flip back is taken");

        // (4) A CYCLE THAT STARTS IN THE LEAD-IN: [0, 3000) timeline at
        // readAhead -2000 is root-read [-2000, 1000): every pass is 2000
        // frames of silence and then root frames 0..999.
        engine.setReadAhead(-2000);
        engine.setLoopBoundaries(true, 0, 3000);
        engine.requestSeek(0);
        std::vector<float> pass;
        for (int i = 0; i < 400 && pass.size() < 9000; ++i) {
            n = pullLR(engine, L, R, BLOCK);
            if (n < BLOCK) { pass.clear(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
            if (pass.empty() && engine.readAhead() != -2000) continue;
            pass.insert(pass.end(), L.begin(), L.end());
        }
        // Find the pass structure: 2000 zeros then rampVal(0..999), repeating.
        int cycBad = 0, cycSeen = 0;
        for (std::size_t i = 0; i + 1 < pass.size(); ++i) {
            if (pass[i] == 0.0f && pass[i + 1] == rampVal(0)) {
                ++cycSeen;
                for (int k = 0; k < 1000 && i + 1 + k < pass.size(); ++k)
                    if (pass[i + 1 + k] != rampVal(k)) ++cycBad;
                for (int k = 1; k <= 2000 && i + 1 + 1000 + k - 1 < pass.size(); ++k)
                    if (pass[i + 1000 + k] != 0.0f) ++cycBad;
            }
        }
        CHECK(cycSeen >= 2 && cycBad == 0,
              "M10: a cycle starting below root 0 replays its lead-in on every pass");
        engine.setLoopBoundaries(false, 0, 0);
        engine.stopReadahead();
    }

    // PROPOSAL 60 M10 (D14, D12): THE LIVE LANE'S DELAY LINES. Exact delays
    // across block boundaries; a history carried into a new plan's line; a
    // moved tap crossfaded from the old one; a new line with no history is
    // silence, then fades in, never a click.
    {
        printf("\n=== proposal 60 M10: the live plan's delay lines ===\n");
        constexpr length_t BLOCK = 256;
        auto feed = [&](twLivePlan::DelayLine &l, long long from) {
            std::vector<float> b(BLOCK);
            for (length_t i = 0; i < BLOCK; ++i) b[(std::size_t)i] = rampVal(from + i);
            float *io[1] = { b.data() };
            twLivePlan::runDelayLine(l, io, 1, BLOCK);
            return b;
        };
        auto line = [&](std::vector<float> &store, std::uint32_t delay) {
            twLivePlan::DelayLine l;
            l.channels = 1;
            l.delay = delay;
            l.cap = (std::size_t) delay + (std::size_t) BLOCK;
            store.assign(l.cap, 0.0f);
            l.buf = store.data();
            return l;
        };
        for (std::uint32_t d : { 100u, 256u, 700u }) {
            std::vector<float> st;
            twLivePlan::DelayLine l = line(st, d);
            int bad = 0;
            for (long long b = 0; b < 12; ++b) {
                const std::vector<float> out = feed(l, b * BLOCK);
                for (length_t i = 0; i < BLOCK; ++i) {
                    const long long src = b * BLOCK + i - (long long) d;
                    const float want = src < 0 ? 0.0f : rampVal(src);
                    if (out[(std::size_t)i] != want) ++bad;
                }
            }
            CHECK(bad == 0, "M10: a delay line delays by exactly its delay, across blocks");
        }
        // Carry 300 -> 300: the new plan's line continues the stream exactly.
        {
            std::vector<float> s0, s1;
            twLivePlan::DelayLine a = line(s0, 300), b = line(s1, 300);
            for (long long k = 0; k < 6; ++k) feed(a, k * BLOCK);
            twLivePlan::carryDelayLine(&a, b, 64);
            int bad = 0;
            for (long long k = 6; k < 10; ++k) {
                const std::vector<float> out = feed(b, k * BLOCK);
                for (length_t i = 0; i < BLOCK; ++i)
                    if (out[(std::size_t)i] != rampVal(k * BLOCK + i - 300)) ++bad;
            }
            CHECK(bad == 0, "M10: a carried line continues the stream with no seam");
        }
        // Carry 300 -> 500: the first 64 frames blend the old tap into the new.
        {
            std::vector<float> s0, s1;
            twLivePlan::DelayLine a = line(s0, 300), b = line(s1, 500);
            for (long long k = 0; k < 6; ++k) feed(a, k * BLOCK);
            twLivePlan::carryDelayLine(&a, b, 64);
            const long long at = 6 * BLOCK;
            const std::vector<float> out = feed(b, at);
            int bad = 0;
            for (length_t i = 0; i < BLOCK; ++i) {
                const float o = rampVal(at + i - 300), nn = rampVal(at + i - 500);
                const float want = i < 64 ? o + ((float) i / 64.0f) * (nn - o) : nn;
                if (out[(std::size_t)i] != want) ++bad;
            }
            CHECK(bad == 0, "M10: a moved tap is crossfaded from the old one, o + t(n - o)");
        }
        // No line before (the stream ran undelayed): fade out of tap 0, the
        // delay's worth of silence, then a fade in.
        {
            std::vector<float> s1;
            twLivePlan::DelayLine b = line(s1, 400);
            twLivePlan::carryDelayLine(nullptr, b, 64);
            std::vector<float> all;
            for (long long k = 0; k < 4; ++k) {
                const std::vector<float> out = feed(b, k * BLOCK);
                all.insert(all.end(), out.begin(), out.end());
            }
            int bad = 0;
            for (std::size_t i = 0; i < all.size(); ++i) {
                const long long g = (long long) i;
                float want;
                if (g < 64) want = rampVal(g) + ((float) g / 64.0f) * (0.0f - rampVal(g));
                else if (g < 400) want = 0.0f;
                else if (g < 464) want = rampVal(g - 400) * ((float) (g - 400) / 64.0f);
                else want = rampVal(g - 400);
                if (all[i] != want) ++bad;
            }
            CHECK(bad == 0, "M10: a new line with no history fades out, is silent, then fades in");
        }
        // QBX-452: TWO PLANS ADOPTED BACK TO BACK. The pump adopts a plan at
        // the top of renderOneBlock and may return without rendering (a full
        // ring, an idle pace); the next call adopts the next plan, carrying
        // from a line that was never run. The history it was handed is still
        // history: the line counts it itself, never derives it from the
        // frames run since adoption. A -> B -> C with no block on B continues
        // the stream exactly; so does one with a single block on B (the count
        // grows by what was written, not reset to it); and a line that has
        // written fewer frames than its delay reports exactly those, so the
        // count never claims frames it does not hold.
        {
            std::vector<float> s0, s1, s2;
            twLivePlan::DelayLine a = line(s0, 300), b = line(s1, 300), c = line(s2, 300);
            for (long long k = 0; k < 6; ++k) feed(a, k * BLOCK);
            twLivePlan::carryDelayLine(&a, b, 64);
            twLivePlan::carryDelayLine(&b, c, 64);   // no runDelayLine on b
            int bad = 0;
            for (long long k = 6; k < 10; ++k) {
                const std::vector<float> out = feed(c, k * BLOCK);
                for (length_t i = 0; i < BLOCK; ++i)
                    if (out[(std::size_t)i] != rampVal(k * BLOCK + i - 300)) ++bad;
            }
            printf("  back-to-back carry A->B->C (300): %d of %d frames off the stream, "
                   "C validFrom=%llu\n", bad, (int)(4 * BLOCK),
                   (unsigned long long)c.validFrom);
            CHECK(bad == 0 && c.validFrom == 0,
                  "QBX-452: a history carried into a plan adopted back to back survives the next carry");
        }
        {
            std::vector<float> s0, s1, s2;
            twLivePlan::DelayLine a = line(s0, 700), b = line(s1, 700), c = line(s2, 700);
            for (long long k = 0; k < 8; ++k) feed(a, k * BLOCK);
            twLivePlan::carryDelayLine(&a, b, 64);
            feed(b, 8 * BLOCK);                       // ONE block on b (256 < 700)
            twLivePlan::carryDelayLine(&b, c, 64);
            int bad = 0;
            for (long long k = 9; k < 13; ++k) {
                const std::vector<float> out = feed(c, k * BLOCK);
                for (length_t i = 0; i < BLOCK; ++i)
                    if (out[(std::size_t)i] != rampVal(k * BLOCK + i - 700)) ++bad;
            }
            printf("  carry A->B, one block, B->C (700): %d frames off, C validFrom=%llu\n",
                   bad, (unsigned long long)c.validFrom);
            CHECK(bad == 0 && c.validFrom == 0,
                  "QBX-452: a carried history grows by each written block, not reset to it");
        }
        {
            std::vector<float> s1, s2;
            twLivePlan::DelayLine b = line(s1, 400), c = line(s2, 400);
            twLivePlan::carryDelayLine(nullptr, b, 64);
            feed(b, 0);                               // 256 frames written, of 400
            twLivePlan::carryDelayLine(&b, c, 64);
            CHECK(c.held() == (std::uint64_t) BLOCK && c.validFrom == 400u - (std::uint64_t) BLOCK,
                  "QBX-452: a line's history counts only the frames really written into it");
        }
    }

    // QBX-493 (shell inv. 98 item 4 as amended; the author's `live-alignment-
    // history-always-running`): EVERY LIVE TRACK'S ALIGNMENT LINE KEEPS ITS
    // HISTORY, AT DELAY 0 TOO. finalize() gives every keyed, non-positional
    // track a line holding alignHistoryFrames() (4 s), so a delay that grows
    // while playing - 0 -> N (a first latent arm), N -> M by more than a
    // block - reads real history at once and crossfades from the old tap,
    // with no silent run; at delay 0 the line passes its block through
    // unchanged. Measured before the change: a 0 -> 4800 grow read silence
    // for 4800 frames and faded in (no line before), a 4800 -> 9600 grow
    // for 9600 - (4800 + block) (the old line held only its delay + block).
    {
        printf("\n=== QBX-493: alignment history always running ===\n");
        constexpr length_t BLOCK = 256;
        constexpr int RATE = 48000;
        const double w = 2.0 * 3.14159265358979323846 * 437.0 / (double)RATE;
        auto src = [&](long long g) { return g < 0 ? 0.0f : (float)(0.5 * std::sin(w * (double)g)); };
        auto makePlan = [&](std::uint32_t stayDelay, bool stayIsOutput) {
            auto p = std::make_shared<twLivePlan>();
            p->blockFrames = BLOCK;
            p->sampleRate  = RATE;
            p->fadeFrames  = 120;
            twLiveTrackPlan stay;
            stay.name = "stay"; stay.channels = 1; stay.key = 0x493a;
            if (stayIsOutput) {
                // One top-level member: the plan's output itself (no sum).
                p->tracks.push_back(std::move(stay));
                p->outputTrack = 0;
                return p;
            }
            stay.alignDelay = stayDelay;
            stay.parent = 1;
            p->tracks.push_back(std::move(stay));
            twLiveTrackPlan out;
            out.name = "sum"; out.channels = 1; out.key = 0x493b;
            out.liveChildren = { 0 };
            p->tracks.push_back(std::move(out));
            p->outputTrack = 1;
            return p;
        };
        long long g = 0;
        std::vector<float> got;   // the line's output, from g = 0
        auto run = [&](twLivePlan::DelayLine &l, int blocks) {
            std::vector<float> b(BLOCK);
            for (int k = 0; k < blocks; ++k) {
                for (length_t i = 0; i < BLOCK; ++i) b[(std::size_t)i] = src(g + i);
                float *io[1] = { b.data() };
                twLivePlan::runDelayLine(l, io, 1, BLOCK);
                got.insert(got.end(), b.begin(), b.end());
                g += BLOCK;
            }
        };
        auto p0 = makePlan(0, true);     // Stay alone: the output
        auto p1 = makePlan(0, false);    // a second member arrives: Stay at 0
        auto p1b = makePlan(0, false);   // a fader move: adopted with no block
        auto p2 = makePlan(4800, false); // a latent arm: 0 -> 4800
        auto p3 = makePlan(9600, false); // a second one: 4800 -> 9600
        auto p4 = makePlan(4u * RATE + 4800u, false);   // past the 4 s history
        const bool fin = p0->finalize() && p1->finalize(p0.get()) && p1b->finalize(p1.get()) &&
                         p2->finalize(p1b.get()) && p3->finalize(p2.get()) &&
                         p4->finalize(p3.get());
        CHECK(fin, "QBX-493: the plans finalize");
        twLivePlan::DelayLine *l0 = fin ? p0->findDelayLine(0, -1) : nullptr;
        twLivePlan::DelayLine *l1 = fin ? p1->findDelayLine(0, -1) : nullptr;
        twLivePlan::DelayLine *l1b = fin ? p1b->findDelayLine(0, -1) : nullptr;
        twLivePlan::DelayLine *l2 = fin ? p2->findDelayLine(0, -1) : nullptr;
        twLivePlan::DelayLine *l3 = fin ? p3->findDelayLine(0, -1) : nullptr;
        twLivePlan::DelayLine *l4 = fin ? p4->findDelayLine(0, -1) : nullptr;
        const std::size_t hist = (std::size_t)RATE * 4u;
        CHECK(l0 && l1 && l1b && l2 && l3 && l4 && l0->delay == 0 && l1->delay == 0 &&
              l0->cap >= hist && l1->cap >= hist && l2->cap >= hist && l3->cap >= hist &&
              p1->findDelayLine(1, -1) != nullptr,
              "QBX-493: every keyed track has an alignment line holding 4 s, at delay 0 and "
              "as the plan's output too");
        if (l0 && l1 && l1b && l2 && l3 && l4) {
            // 2 s as the output, then 1 s at delay 0 under a sum: passed through.
            run(*l0, 375);
            unsigned r1 = twLivePlan::carryDelayLine(l0, *l1, 120);
            run(*l1, 188);
            int bad = 0;
            for (long long i = 0; i < (long long)got.size(); ++i)
                if (got[(std::size_t)i] != src(i)) ++bad;
            CHECK(bad == 0 && r1 == 0u,
                  "QBX-493: a line at delay 0 passes its block through unchanged, across a carry");
            // The fader move's plan, adopted and replaced with no block, then
            // the latent arm: 0 -> 4800.
            (void)twLivePlan::carryDelayLine(l1, *l1b, 120);
            const long long at2 = g;
            const unsigned r2 = twLivePlan::carryDelayLine(l1b, *l2, 120);
            run(*l2, 188);
            // ...and 4800 -> 9600, by far more than a block.
            const long long at3 = g;
            const unsigned r3 = twLivePlan::carryDelayLine(l2, *l3, 120);
            run(*l3, 188);
            // Expected: the old tap crossfaded into the new over 120 frames,
            // o + t(n - o), then the new tap exactly. Never a silent run.
            auto expect = [&](long long i) -> float {
                if (i < at2) return src(i);
                if (i < at3) {
                    const long long k = i - at2;
                    const float o = src(i), nn = src(i - 4800);
                    return k < 120 ? o + ((float)k / 120.0f) * (nn - o) : nn;
                }
                const long long k = i - at3;
                const float o = src(i - 4800), nn = src(i - 9600);
                return k < 120 ? o + ((float)k / 120.0f) * (nn - o) : nn;
            };
            int off = 0;
            long long run0 = 0, worstRun = 0;
            double worst2 = 0.0;
            for (long long i = 0; i < (long long)got.size(); ++i) {
                if (std::fabs(got[(std::size_t)i] - expect(i)) > 1e-6f) ++off;
                if (i >= 4800) {
                    if (std::fabs(got[(std::size_t)i]) < 0.002f) worstRun = std::max(worstRun, ++run0);
                    else run0 = 0;
                }
                if (i >= 2)
                    worst2 = std::max(worst2, (double)std::fabs(got[(std::size_t)i] -
                                                   2.0f * got[(std::size_t)i - 1] +
                                                   got[(std::size_t)i - 2]));
            }
            printf("  0 -> 4800 at %lld, 4800 -> 9600 at %lld: %d frames off the crossfade, "
                   "longest silent run %lld, largest second difference %.4f, r2=%u r3=%u\n",
                   at2, at3, off, worstRun, worst2, r2, r3);
            CHECK(off == 0 && r2 == twLivePlan::kCarryGrew && r3 == twLivePlan::kCarryGrew,
                  "QBX-493: a grow 0 -> N and N -> M reads real history at once, crossfaded "
                  "from the old tap (the undelayed signal at 0), no hole");
            CHECK(worstRun <= 2 && worst2 <= 0.01,
                  "QBX-493: no silent run and no step > 0.01 across the two grows");
            // Past the 4 s history the part never held is still silence then a
            // fade-in: the documented limit, reported as a hole.
            const unsigned r4 = twLivePlan::carryDelayLine(l3, *l4, 120);
            CHECK(r4 == (twLivePlan::kCarryGrew | twLivePlan::kCarryHole) && l4->validFrom > 0,
                  "QBX-493: a grow past the 4 s history is a hole there (the bound), and says so");

            // THE RING MOVES (CarryMode::Swap, the pump's): the same sequence on
            // fresh plans whose rings are filled with NaN first - a pooled ring
            // is not zero-filled, so a line must never read a frame it was not
            // written - gives the same output sample for sample, copies no
            // frame, and leaves each `from` line holding nothing.
            auto q0 = makePlan(0, true), q1 = makePlan(0, false), q1b = makePlan(0, false),
                 q2 = makePlan(4800, false), q3 = makePlan(9600, false);
            const bool qf = q0->finalize() && q1->finalize(q0.get()) && q1b->finalize(q1.get()) &&
                            q2->finalize(q1b.get()) && q3->finalize(q2.get());
            CHECK(qf, "QBX-493: the swap plans finalize");
            if (qf) {
                for (auto *q : { q0.get(), q1.get(), q1b.get(), q2.get(), q3.get() })
                    for (std::size_t i = 0; i < q->delayLineCount(); ++i) {
                        twLivePlan::DelayLine *l = q->delayLine(i);
                        std::fill(l->buf, l->buf + l->cap * (std::size_t)l->channels,
                                  std::numeric_limits<float>::quiet_NaN());
                    }
                const std::vector<float> want = got;
                got.clear();
                g = 0;
                twLivePlan::DelayLine *m0 = q0->findDelayLine(0, -1), *m1 = q1->findDelayLine(0, -1),
                                      *m1b = q1b->findDelayLine(0, -1), *m2 = q2->findDelayLine(0, -1),
                                      *m3 = q3->findDelayLine(0, -1);
                const std::uint64_t c0 = twLivePlan::carryCopiedFrames(), w0 = twLivePlan::carrySwaps();
                using CM = twLivePlan::CarryMode;
                run(*m0, 375);
                const float *b0 = m0->buf;
                twLivePlan::carryDelayLine(m0, *m1, 120, CM::Swap);
                const bool moved = m1->buf == b0 && m0->held() == 0 && m0->buf != b0;
                run(*m1, 188);
                twLivePlan::carryDelayLine(m1, *m1b, 120, CM::Swap);
                twLivePlan::carryDelayLine(m1b, *m2, 120, CM::Swap);
                run(*m2, 188);
                twLivePlan::carryDelayLine(m2, *m3, 120, CM::Swap);
                run(*m3, 188);
                const std::uint64_t copied = twLivePlan::carryCopiedFrames() - c0,
                                    swaps  = twLivePlan::carrySwaps() - w0;
                int diff = 0, nonFinite = 0;
                for (std::size_t i = 0; i < got.size() && i < want.size(); ++i) {
                    if (!std::isfinite(got[i])) ++nonFinite;
                    else if (got[i] != want[i]) ++diff;
                }
                printf("  swap path: %zu frames, %d differ from the copy path, %d non-finite, "
                       "copied=%llu swaps=%llu\n", got.size(), diff, nonFinite,
                       (unsigned long long)copied, (unsigned long long)swaps);
                CHECK(got.size() == want.size() && diff == 0 && nonFinite == 0,
                      "QBX-493: a moved ring plays exactly what a copied one does, and a line "
                      "never reads a frame it was not written (rings full of NaN)");
                CHECK(copied == 0 && swaps == 4 && moved,
                      "QBX-493: CarryMode::Swap moves the ring (O(1), no frame copied) and the "
                      "line it left holds nothing");
                // The crossfade's OLD tap reaches past the history too: a line
                // new at 4800 (2048 frames held) grows to 9600 - both taps are
                // unwritten frames for a while, and both read as silence.
                auto q5 = makePlan(4800, false), q6 = makePlan(9600, false);
                if (q5->finalize() && q6->finalize(q5.get())) {
                    twLivePlan::DelayLine *m5 = q5->findDelayLine(0, -1), *m6 = q6->findDelayLine(0, -1);
                    for (twLivePlan::DelayLine *l : { m5, m6 })
                        std::fill(l->buf, l->buf + l->cap * (std::size_t)l->channels,
                                  std::numeric_limits<float>::quiet_NaN());
                    twLivePlan::carryDelayLine(nullptr, *m5, 120, CM::Swap);
                    got.clear();
                    run(*m5, 8);
                    twLivePlan::carryDelayLine(m5, *m6, 120, CM::Swap);
                    run(*m6, 8);
                    int bad = 0;
                    for (float v : got) if (!std::isfinite(v)) ++bad;
                    CHECK(bad == 0, "QBX-493: neither tap of a crossfade reads a frame the line was "
                                    "not written");
                }
            }
        }
    }

    // QBX-502 (plan 61 M4, §3.2; playback invs. 44-46): THE LIVE OUTPUT
    // RECORD. The alignment line is the track output's record and the bypass
    // line the insert input's, both STREAM records read through a tap. A
    // representation change: (R) a stream read equals the delay line this
    // replaced, sample for sample - a copy of main's runDelayLine(),
    // carryDelayLine() (copy mode) and the bypass history read, kept here as
    // the reference - over random delays, carries (grows, shrinks, 0 -> N,
    // past the history, from no line), block sizes and timeline cuts, with
    // the crossfade and the fade-in both exercised; (T) the timeline count is
    // zeroed by leaveTimeline() and the history it offers is then silence
    // while the frames stay held (the pump's reposition: QBX-442 (3) below);
    // (M) a material read reports MISSING outside [floor, frontier) and
    // nothing else; (C) carry is by identity, (key, slot), not by a line's
    // place in the plan - directly and through the pump's adoption.
    // Sabotage (QBX-502's PR): (a) read by material instead of stream fails
    // (R); (b) drop the fade-in below validFrom fails (R) and QBX-493's no-hole
    // case; (c) carry by plan index fails (C).
    {
        printf("\n=== QBX-502: the live output record (stream reads) ===\n");
        constexpr length_t BLOCK = 256;
        constexpr idx_t    CH    = 2;
        // --- the reference: main's delay line, verbatim in its arithmetic.
        struct RefLine {
            idx_t channels = CH;
            std::uint32_t delay = 0;
            std::size_t cap = 0, write = 0;
            std::uint32_t fadeFromDelay = 0, fadeLen = 0, fadeDone = 0;
            std::uint64_t run = 0, validFrom = 0, history = 0, timeline = 0;
            std::vector<float> buf;
        };
        auto refRun = [](RefLine &line, float *const *io, idx_t channels, length_t frames) {
            if (line.buf.empty() || line.cap == 0 || frames <= 0) return;
            const std::size_t cap = line.cap;
            const std::size_t n   = (std::size_t)frames;
            const idx_t       nch = std::min<idx_t>(channels, line.channels);
            const bool fadeTap = line.fadeDone < line.fadeLen &&
                                 (std::size_t)line.fadeFromDelay + n <= cap;
            const bool fadeIn  = line.validFrom > 0 && line.fadeLen > 0 &&
                                 line.run < line.validFrom + line.fadeLen;
            const std::uint64_t hb = std::min<std::uint64_t>(line.history, (std::uint64_t)cap);
            for (idx_t c = 0; c < nch; ++c) {
                float *ring = line.buf.data() + (std::size_t)c * cap;
                float *x    = io[c];
                std::size_t w = line.write;
                for (std::size_t i = 0; i < n; ++i) { ring[w] = x[i]; if (++w == cap) w = 0; }
                std::size_t r = (line.write + cap - (std::size_t)line.delay) % cap;
                std::size_t o = (line.write + cap - std::min<std::size_t>(line.fadeFromDelay, cap - 1)) % cap;
                for (std::size_t i = 0; i < n; ++i) {
                    float v = (std::uint64_t)line.delay <= hb + i ? ring[r] : 0.0f;
                    if (fadeIn) {
                        const std::uint64_t g = line.run + i;
                        if (g < line.validFrom) v = 0.0f;
                        else if (g < line.validFrom + line.fadeLen)
                            v *= (float)(g - line.validFrom) / (float)line.fadeLen;
                    }
                    if (fadeTap && line.fadeDone + i < line.fadeLen) {
                        const float old = (std::uint64_t)line.fadeFromDelay <= hb + i ? ring[o] : 0.0f;
                        const float t = (float)(line.fadeDone + i) / (float)line.fadeLen;
                        v = old + t * (v - old);
                    }
                    x[i] = v;
                    if (++r == cap) r = 0;
                    if (++o == cap) o = 0;
                }
            }
            line.write = (line.write + n) % cap;
            line.run  += n;
            line.history  = std::min<std::uint64_t>((std::uint64_t)cap, line.history + n);
            line.timeline = std::min<std::uint64_t>((std::uint64_t)cap, line.timeline + n);
            if (line.fadeDone < line.fadeLen)
                line.fadeDone = (std::uint32_t)std::min<std::size_t>(line.fadeLen, line.fadeDone + n);
        };
        auto refCarry = [](const RefLine *from, RefLine &to, std::uint32_t fadeFrames) {
            std::size_t h = 0;
            std::uint64_t tl = 0;
            if (from && !from->buf.empty() && from->cap > 0) {
                h = (std::size_t)std::min<std::uint64_t>(std::min(from->cap, to.cap), from->history);
                const idx_t nch = std::min(from->channels, to.channels);
                for (idx_t c = 0; c < nch; ++c) {
                    const float *src = from->buf.data() + (std::size_t)c * from->cap;
                    float       *dst = to.buf.data() + (std::size_t)c * to.cap;
                    std::size_t r = (from->write + from->cap - h) % from->cap, wi = to.cap - h, left = h;
                    while (left > 0) {
                        const std::size_t k = std::min({ left, from->cap - r, to.cap - wi });
                        std::copy(src + r, src + r + k, dst + wi);
                        left -= k; r = (r + k) % from->cap; wi = (wi + k) % to.cap;
                    }
                }
                tl = std::min<std::uint64_t>((std::uint64_t)h, from->timeline);
            }
            to.write = 0; to.run = 0; to.history = h; to.timeline = tl;
            const std::uint32_t oldDelay = from ? from->delay : 0u;
            to.validFrom = to.delay > h ? (std::uint64_t)(to.delay - h) : 0u;
            to.fadeFromDelay = 0; to.fadeLen = 0; to.fadeDone = 0;
            if (fadeFrames > 0 && (oldDelay != to.delay || to.validFrom > 0)) {
                to.fadeFromDelay = oldDelay;
                to.fadeLen       = fadeFrames;
                to.fadeDone      = oldDelay != to.delay ? 0u : fadeFrames;
            }
        };
        auto refBack = [](const RefLine &l, float *const *dst, idx_t channels, length_t back, length_t n) {
            const std::size_t cap = l.cap;
            for (idx_t c = 0; c < channels; ++c) {
                float *d = dst[c];
                if (c >= l.channels || cap == 0 || back <= 0 || (std::size_t)back > cap) {
                    std::fill(d, d + n, 0.0f);
                    continue;
                }
                const float *ring = l.buf.data() + (std::size_t)c * cap;
                const std::uint64_t held = std::min<std::uint64_t>(l.timeline, (std::uint64_t)cap);
                std::size_t r = (l.write + cap - (std::size_t)back) % cap;
                for (length_t i = 0; i < n; ++i) {
                    d[i] = (std::uint64_t)(back - i) <= held ? ring[r] : 0.0f;
                    if (++r == cap) r = 0;
                }
            }
        };

        // (R) THE STREAM READ EQUALS THE DELAY LINE, over a seeded random walk.
        {
            std::uint64_t seed = 0x502502u;
            auto rnd = [&seed](std::uint64_t m) {
                seed = seed * 6364136223846793005ull + 1442695040888963407ull;
                return (seed >> 33) % m;
            };
            const std::uint32_t delays[] = { 0, 37, 100, 255, 256, 700, 1500, 4000 };
            std::vector<std::vector<float>> store;   // the records' borrowed storage
            store.reserve(256);
            auto mkRec = [&](std::uint32_t delay, std::size_t cap) {
                twLivePlan::DelayLine l;
                l.channels = CH; l.delay = delay; l.cap = cap;
                // NaN: a record that reads a frame it was not written shows it.
                store.emplace_back((std::size_t)CH * cap, std::numeric_limits<float>::quiet_NaN());
                l.buf = store.back().data();
                return l;
            };
            auto mkRef = [&](std::uint32_t delay, std::size_t cap) {
                RefLine l; l.delay = delay; l.cap = cap;
                l.buf.assign((std::size_t)CH * cap, 0.0f);
                return l;
            };
            twLivePlan::DelayLine rec = mkRec(0, (std::size_t)BLOCK);
            RefLine ref = mkRef(0, (std::size_t)BLOCK);
            long long g = 0;
            std::uint64_t frames = 0, off = 0, xfadeFrames = 0, fadeInFrames = 0, holes = 0,
                          backReads = 0, backOff = 0, cuts = 0, steps = 0;
            std::vector<float> a((std::size_t)BLOCK), b((std::size_t)BLOCK),
                               ra((std::size_t)BLOCK), rb((std::size_t)BLOCK);
            for (int plan = 0; plan < 160; ++plan) {
                // A new plan: a new tap, a capacity as finalize() sizes it
                // (the delay, or 3000 of history, plus a block, wide enough
                // for the old tap), carried from the line before - or from
                // none (an arrival: the stream ran undelayed).
                const std::uint32_t d = delays[rnd(8)];
                std::size_t cap = std::max<std::size_t>(d, rnd(2) ? 3000u : 0u) + (std::size_t)BLOCK;
                cap = std::max<std::size_t>(cap, (std::size_t)rec.delay + (std::size_t)BLOCK);
                const bool none = rnd(8) == 0;
                twLivePlan::DelayLine nrec = mkRec(d, cap);
                RefLine nref = mkRef(d, cap);
                twLivePlan::carryDelayLine(none ? nullptr : &rec, nrec, 64);
                refCarry(none ? nullptr : &ref, nref, 64);
                rec = std::move(nrec);
                ref = std::move(nref);
                if (rec.validFrom > 0) ++holes;
                const int blocks = 1 + (int)rnd(12);
                for (int k = 0; k < blocks; ++k) {
                    const length_t n = 1 + (length_t)rnd((std::uint64_t)BLOCK);
                    for (length_t i = 0; i < n; ++i) {
                        a[(std::size_t)i] = rampVal(g + i);
                        b[(std::size_t)i] = -0.5f * rampVal(3 * (g + i) + 11);
                    }
                    std::copy(a.begin(), a.begin() + n, ra.begin());
                    std::copy(b.begin(), b.begin() + n, rb.begin());
                    const bool inX = ref.fadeDone < ref.fadeLen && ref.fadeFromDelay != ref.delay;
                    const bool inF = ref.validFrom > 0 && ref.fadeLen > 0 &&
                                     ref.run + (std::uint64_t)n > ref.validFrom &&
                                     ref.run < ref.validFrom + ref.fadeLen;
                    float *io[2] = { a.data(), b.data() };
                    float *rio[2] = { ra.data(), rb.data() };
                    twLivePlan::runDelayLine(rec, io, CH, n);
                    refRun(ref, rio, CH, n);
                    for (length_t i = 0; i < n; ++i) {
                        if (!(a[(std::size_t)i] == ra[(std::size_t)i])) ++off;
                        if (!(b[(std::size_t)i] == rb[(std::size_t)i])) ++off;
                    }
                    if (inX) xfadeFrames += (std::uint64_t)n;
                    if (inF) fadeInFrames += (std::uint64_t)n;
                    frames += (std::uint64_t)n;
                    g += n;
                    ++steps;
                    // The input history a refill would read, at this block's end.
                    if (rnd(3) == 0) {
                        const length_t back = 1 + (length_t)rnd(cap + 8);
                        const length_t m = 1 + (length_t)rnd((std::uint64_t)back);
                        std::vector<float> x0((std::size_t)m), x1((std::size_t)m),
                                           y0((std::size_t)m), y1((std::size_t)m);
                        float *xd[2] = { x0.data(), x1.data() }, *yd[2] = { y0.data(), y1.data() };
                        twLiveOutputRecord &rr = rec;
                        rr.readBack(xd, CH, back, m);
                        refBack(ref, yd, CH, back, m);
                        if (rr.timelineFrames() != (length_t)std::min<std::uint64_t>(ref.timeline, ref.cap)) ++backOff;
                        for (length_t i = 0; i < m; ++i)
                            if (!(x0[(std::size_t)i] == y0[(std::size_t)i]) ||
                                !(x1[(std::size_t)i] == y1[(std::size_t)i])) ++backOff;
                        ++backReads;
                    }
                    // A reposition that leaves the timeline.
                    if (rnd(17) == 0) { rec.leaveTimeline(); ref.timeline = 0; ++cuts; }
                    if (rec.held() != std::min<std::uint64_t>(ref.history, ref.cap) ||
                        rec.timeline != ref.timeline || rec.validFrom != ref.validFrom)
                        ++off;
                }
            }
            printf("  %llu frames in %llu blocks over 160 plans: %llu off the delay line; "
                   "%llu in a crossfade, %llu in a fade-in, %llu holes, %llu history reads "
                   "(%llu off), %llu timeline cuts\n",
                   (unsigned long long)frames, (unsigned long long)steps, (unsigned long long)off,
                   (unsigned long long)xfadeFrames, (unsigned long long)fadeInFrames,
                   (unsigned long long)holes, (unsigned long long)backReads,
                   (unsigned long long)backOff, (unsigned long long)cuts);
            CHECK(off == 0, "QBX-502 (R): a stream read equals the delay line sample for sample "
                            "(crossfade and fade-in included)");
            CHECK(backOff == 0, "QBX-502 (R): the input history read of the record equals the "
                                "bypass line's, and offers the same timeline");
            CHECK(xfadeFrames > 1000 && fadeInFrames > 100 && holes > 3 && backReads > 50 && cuts > 3,
                  "QBX-502 (R): ...and the walk reached the crossfade, the fade-in, holes, "
                  "history reads and timeline cuts");
        }

        // (T) THE TIMELINE: zeroed, the history offers nothing, frames stay held.
        {
            std::vector<float> st((std::size_t)CH * 2048u, 0.0f);
            twLiveOutputRecord r;
            r.channels = CH; r.cap = 2048; r.buf = st.data();
            std::vector<float> x((std::size_t)BLOCK, 0.25f);
            const float *src[2] = { x.data(), x.data() };
            for (int k = 0; k < 4; ++k) r.write(src, CH, BLOCK);
            const bool before = r.held() == 4u * (std::uint64_t)BLOCK && r.timelineFrames() == 4 * BLOCK;
            r.leaveTimeline();
            std::vector<float> d0((std::size_t)BLOCK, 9.0f), d1((std::size_t)BLOCK, 9.0f);
            float *dst[2] = { d0.data(), d1.data() };
            r.readBack(dst, CH, BLOCK, BLOCK);
            bool silent = true;
            for (length_t i = 0; i < BLOCK; ++i) if (d0[(std::size_t)i] != 0.0f || d1[(std::size_t)i] != 0.0f) silent = false;
            const bool zeroed = r.timelineFrames() == 0 && r.held() == 4u * (std::uint64_t)BLOCK && silent;
            r.write(src, CH, 100);
            const bool grows = r.timelineFrames() == 100 && r.held() == 4u * (std::uint64_t)BLOCK + 100u;
            CHECK(before && zeroed && grows,
                  "QBX-502 (T): leaving the timeline zeroes the count; the history then offers "
                  "nothing (silence) while the frames stay held, and grows from the cut");
        }

        // (M) THE MATERIAL DOMAIN: only [floor, frontier) is defined; the rest
        // is missing (O6). The join's generator history reads it (M5: "QBX-504").
        {
            std::vector<float> st(1000u, 0.0f);
            twLiveOutputRecord r;
            r.domain = twLiveOutputRecord::Domain::Material;
            r.channels = 1; r.cap = 1000; r.buf = st.data();
            r.restartAt(5000);
            std::vector<float> x(600);
            for (int i = 0; i < 600; ++i) x[(std::size_t)i] = rampVal(5000 + i);
            const float *src[1] = { x.data() };
            r.write(src, 1, 600);              // [5000, 5600)
            std::vector<float> d(200, 9.0f);
            float *dst[1] = { d.data() };
            const length_t miss1 = r.readMaterial(4900, 200, dst, 1);   // 100 missing below
            bool ok1 = miss1 == 100;
            for (int i = 0; i < 200; ++i)
                ok1 = ok1 && d[(std::size_t)i] == (i < 100 ? 0.0f : rampVal(4900 + i));
            const length_t miss2 = r.readMaterial(5500, 200, dst, 1);   // 100 at the frontier
            bool ok2 = miss2 == 100;
            for (int i = 0; i < 200; ++i)
                ok2 = ok2 && d[(std::size_t)i] == (i < 100 ? rampVal(5500 + i) : 0.0f);
            for (int i = 0; i < 600; ++i) x[(std::size_t)i] = rampVal(5600 + i);
            r.write(src, 1, 600);              // [5600, 6200): floor moves to 5200
            const length_t miss3 = r.readMaterial(5100, 200, dst, 1);
            bool ok3 = miss3 == 100 && r.floor == 5200 && r.held() == 1000u;
            for (int i = 0; i < 200; ++i)
                ok3 = ok3 && d[(std::size_t)i] == (i < 100 ? 0.0f : rampVal(5100 + i));
            r.restartAt(9000);                 // a skip moves floor: nothing stale stays readable
            const length_t miss4 = r.readMaterial(6000, 200, dst, 1);
            CHECK(ok1 && ok2 && ok3 && miss4 == 200,
                  "QBX-502 (M): a material read is defined only inside [floor, frontier); "
                  "below the floor, at the frontier and after a skip it is missing");
        }

        // (C) CARRY BY IDENTITY. The plan before holds A and the output; the
        // next puts a new member B FIRST, so every line's index moves. By
        // identity A continues A's record, the output the output's, and B
        // starts with nothing; by index B would take A's history.
        {
            constexpr int RATE = 48000;
            auto mk = [&](bool withB) {
                auto p = std::make_shared<twLivePlan>();
                p->blockFrames = BLOCK; p->sampleRate = RATE; p->fadeFrames = 120;
                p->transport.playing = true; p->transport.feedEnabled = true;
                twLiveTrackPlan out; out.name = "out"; out.channels = 1; out.key = 0x5023;
                if (withB) {
                    twLiveTrackPlan bt; bt.name = "B"; bt.channels = 1; bt.key = 0x5022;
                    p->tracks.push_back(std::move(bt));
                    out.liveChildren.push_back(0);
                }
                twLiveTrackPlan at; at.name = "A"; at.channels = 1; at.key = 0x5021;
                p->tracks.push_back(std::move(at));
                out.liveChildren.push_back((int)p->tracks.size() - 1);
                p->tracks.push_back(std::move(out));
                p->outputTrack = (int)p->tracks.size() - 1;
                p->computeLatency(false);
                return p;
            };
            auto p1 = mk(false), p2 = mk(true);
            const bool fin = p1->finalize() && p2->finalize(p1.get());
            twLivePlan::DelayLine *a1 = fin ? p1->findDelayLine(0, -1) : nullptr;
            twLivePlan::DelayLine *a2 = fin ? p2->findDelayLine(1, -1) : nullptr;
            twLivePlan::DelayLine *b2 = fin ? p2->findDelayLine(0, -1) : nullptr;
            twLivePlan::DelayLine *o1 = fin ? p1->findDelayLine(1, -1) : nullptr;
            twLivePlan::DelayLine *o2 = fin ? p2->findDelayLine(2, -1) : nullptr;
            CHECK(a1 && a2 && b2 && o1 && o2 &&
                  twLivePlan::carrySource(p1.get(), a2->key, a2->slot) == a1 &&
                  twLivePlan::carrySource(p1.get(), o2->key, o2->slot) == o1 &&
                  twLivePlan::carrySource(p1.get(), b2->key, b2->slot) == nullptr,
                  "QBX-502 (C): carrySource() finds the line of the same (key, slot)");
            if (a1 && a2 && b2 && o1 && o2) {
                twLiveMixRing ring;
                ring.reset(1, (std::uint32_t)BLOCK, p2->requiredRingDepth());
                twEngineClock clock;
                LiveGraphPump pump(ring, clock);
                pump.setPlan(p1);
                std::thread th([&] {
                    std::int64_t nf = 100000;
                    auto play = [&](int blocks) {
                        for (int i = 0; i < blocks; ++i) {
                            nf += BLOCK;
                            clock.stamp(nf - BLOCK, nf, 0);
                            while (pump.renderOneBlock()) {}
                            twLiveRingEntry e;
                            while (ring.peek(e)) ring.pop();
                        }
                    };
                    play(10);
                    const std::uint64_t hA = a1->held(), hO = o1->held();
                    const float *ringA = a1->buf;
                    pump.setPlan(p2, /*keptReposition=*/true);
                    play(4);
                    const std::uint64_t since = b2->held();
                    printf("  before: A held %llu, out %llu; after 4 blocks: A %llu, out %llu, "
                           "B %llu, A's ring moved %d\n",
                           (unsigned long long)hA, (unsigned long long)hO,
                           (unsigned long long)a2->held(), (unsigned long long)o2->held(),
                           (unsigned long long)since, (int)(a2->buf == ringA));
                    CHECK(hA > 0 && since > 0 && a2->held() == hA + since &&
                          o2->held() == hO + since && a2->buf == ringA && a1->held() == 0,
                          "QBX-502 (C): an adoption carries each record by identity: A "
                          "continues A's (its ring moved), the output the output's, and the "
                          "new member B starts empty, though every line's index moved");
                });
                th.join();
            }
        }
    }

    // PROPOSAL 60 M10, TRAP T4: AN ARM CHANGES THE WIRING AND D TOGETHER, AND
    // THE RING'S GATE MUST NOT OPEN BEFORE THE ROOT'S FLIP. The arm re-wires
    // the master (epoch e1, the plan's gate as SLiveMonitor reads it), pages
    // re-freeze at e1, then the path publication re-aligns the root (e2: the
    // excluded latent track took its latency with it) and D reaches the engine
    // with the flip epoch twlive::backingFlipEpoch() gives it. The engine HOLDS
    // e1 pages at the OLD offset until e2 pages are in. The ring gate is
    // twlive::ringGateEpoch(e1, e2); on every pull the RT asks the gate with
    // the epoch it served, exactly as twSpeaker's callback does. A gate that
    // opens while the engine still reads the old offset sums entries built for
    // the new D onto the old backing: every such pull is counted.
    {
        printf("\n=== proposal 60 M10: the ring gate opens with the root's flip (T4) ===\n");
        auto src = std::make_shared<AlignRampComponent>(env);
        src->init();
        src->lat.store(1000);
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        engine.setFlipCrossfadeFrames(120);
        std::vector<float> L(BLOCK), R(BLOCK);
        engine.setReadAhead(1000);
        engine.seekTo(20000);
        engine.startReadahead();
        for (int i = 0; i < 400; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        // The wiring: a new epoch, the same alignment; let the pages re-freeze.
        src->bumpContentEpoch();
        const uint64_t e1 = src->contentEpochNow();
        for (int i = 0; i < 40; ++i) {
            pullLR(engine, L, R, BLOCK);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (engine.servedContentEpoch() >= e1) break;
        }
        CHECK(engine.servedContentEpoch() >= e1, "M10 T4: the re-wired pages are being served");
        // The publication: the root re-aligned (lat 1000 -> 0) with SLOW pages,
        // and D = 600 reaching the engine: read-ahead 0 - 600.
        src->renderDelayMs.store(60);
        const uint64_t before = src->contentEpochNow();
        src->lat.store(0);
        src->sign.store(-1);
        src->bumpContentEpoch();
        const uint64_t e2 = src->contentEpochNow();
        const uint64_t fe = twlive::backingFlipEpoch(before, e2, e1, engine.servedContentEpoch());
        CHECK(fe == e2, "M10 T4: the flip waits for the re-aligned pages");
        const uint64_t gate = twlive::ringGateEpoch(e1, e2);
        engine.setReadAhead(-600, fe);
        std::vector<float> one(4, 1.0f);
        int early = 0, summedAfter = 0, pulls = 0;
        bool flipped = false;
        for (int b = 0; b < 300 && summedAfter < 3; ++b) {
            pullLR(engine, L, R, BLOCK);
            ++pulls;
            twLiveRingEntry e;
            e.startPos = (std::int64_t) engine.currentPosition();
            e.frames = 1; e.channels = 1; e.data = one.data(); e.stride = 1;
            e.flipEpoch = gate;
            twLiveMixGate g;
            g.haveRoot = true;
            g.rootEpoch = engine.servedContentEpoch();
            const bool summed = twlive::gateEpoch(e, g) == twLiveMixOutcome::Summed;
            flipped = engine.readAhead() == -600;
            if (summed && !flipped) ++early;
            if (summed && flipped) ++summedAfter;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        printf("     T4: %d pull(s), the gate open before the root flipped on %d\n", pulls, early);
        CHECK(flipped, "M10 T4: the engine flips to path - D");
        CHECK(summedAfter > 0, "M10 T4: the gate opens once the root has flipped");
        CHECK(early == 0, "M10 T4: the ring gate never opens on the OLD offset");
        engine.stopReadahead();
    }

    // PROPOSAL 60 M10: A CHANGE OF D ALONE HOLDS NO PAGE. The alignment is
    // unchanged, so backingFlipEpoch() is 0; the flip waits only for the
    // readahead frontier (a grow far ahead of it here), and meanwhile the OLD
    // offset keeps playing across a page boundary. Holding the current epoch
    // instead refuses the very pages the old offset reads: short pulls, a
    // stopped clock.
    {
        printf("\n=== proposal 60 M10: a D-only change holds nothing ===\n");
        auto src = std::make_shared<AlignRampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        engine.setFlipCrossfadeFrames(0);
        std::vector<float> L(BLOCK), R(BLOCK);
        engine.setReadAhead(0);
        engine.seekTo(60000);   // 5536 frames before the page at 65536
        engine.startReadahead();
        for (int i = 0; i < 400; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));   // readahead idle
        const uint64_t E = src->contentEpochNow();
        const uint64_t fe = twlive::backingFlipEpoch(E, E, 0, engine.servedContentEpoch());
        CHECK(fe == 0, "M10: a D-only change flips on epoch 0");
        // D shrinks by more than the readahead's window: the flip must wait.
        engine.setReadAhead(1000000, fe);
        int shortPulls = 0, bad = 0;
        for (int b = 0; b < 12; ++b) {
            const uint64_t at = engine.currentPosition();
            const length_t n = pullLR(engine, L, R, BLOCK);
            if (n != BLOCK) { ++shortPulls; continue; }
            for (length_t i = 0; i < BLOCK; ++i)
                if (L[i] != rampVal((long long) at + i)) ++bad;
        }
        printf("     D-only: %d short pull(s) while the flip waits\n", shortPulls);
        CHECK(engine.readAhead() == 0, "M10: the flip is still waiting for the frontier");
        CHECK(shortPulls == 0 && bad == 0,
              "M10: the old offset plays on across a page boundary while it waits");
        engine.stopReadahead();
    }

    // QBX-475 (playback inv. 28): A D-ONLY FLIP FADES FROM THE PAGE IN HAND.
    // A change of D alone flips on epoch 0 (twlive::backingFlipEpoch): no page
    // moved, so the page the old offset is playing IS the old stream. The old
    // stream's test was `contentEpoch < flipEpoch`, never true for 0, so the
    // flip faded the backing in from SILENCE: measured end to end in
    // live_flip_staying_latent, the re-summed departing track 0 at the first
    // frame after a latent disarm's tail (D 4800 -> 0) and back over the fade
    // (residual 0.064 / 0.090). Here every sample across the flip must be
    // old@old, the linear blend of old@old and new@new, or new@new.
    {
        printf("\n=== QBX-475: a D-only flip fades from the page in hand ===\n");
        auto src = std::make_shared<RampComponent>(env);
        src->init();
        audio::AudioEngine engine(src, (uint32_t)env.getSRate());
        constexpr length_t BLOCK = 1024;
        constexpr uint32_t FADE = 120;
        engine.setFlipCrossfadeFrames(FADE);
        std::vector<float> L(BLOCK), R(BLOCK);
        engine.setReadAhead(0);
        engine.seekTo(20000);
        engine.startReadahead();
        bool got = false;
        for (int i = 0; i < 400 && !got; ++i) {
            if (pullLR(engine, L, R, BLOCK) == BLOCK) got = true;
            else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(got, "QBX-475: the transport plays");
        std::this_thread::sleep_for(std::chrono::milliseconds(150));   // readahead idle
        const uint64_t E = src->contentEpochNow();
        const uint64_t fe = twlive::backingFlipEpoch(E, E, 0, engine.servedContentEpoch());
        CHECK(fe == 0, "QBX-475: a D-only change flips on epoch 0");
        constexpr long long SHIFT = 4800;   // D 4800 -> 0: read 4800 further ahead
        const uint64_t flips0 = engine.readAheadFlips();
        engine.setReadAhead(SHIFT, fe);
        int flipBlock = -1, bad = 0, shortPulls = 0, fromSilence = 0;
        uint32_t d = 0;
        bool fading = false, done = false;
        for (int b = 0; b < 200 && !done; ++b) {
            const uint64_t at = engine.currentPosition();
            const uint64_t flipsBefore = engine.readAheadFlips();
            const length_t n = pullLR(engine, L, R, BLOCK);
            if (n != BLOCK) { ++shortPulls; break; }
            if (engine.readAheadFlips() != flipsBefore) { fading = true; flipBlock = b; }
            for (length_t i = 0; i < BLOCK; ++i) {
                const long long p = (long long) at + (long long) i;
                const float o  = rampVal(p);
                const float nw = rampVal(p + SHIFT);
                float want;
                if (!fading) want = o;
                else if (d < FADE) {
                    const float t = (float) d / (float) FADE;
                    want = o + t * (nw - o);
                    if (d == 0 && L[i] == 0.0f) ++fromSilence;
                    ++d;
                } else want = nw;
                if (L[i] != want) {
                    if (bad < 4)
                        printf("     block %d frame %lld: got %.6f want %.6f (fading %d, d %u)\n",
                               b, p, L[i], want, (int) fading, d);
                    ++bad;
                }
            }
            if (fading && d >= FADE && b > flipBlock + 2) done = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        printf("     D-only flip at block %d: %d bad sample(s), %d short pull(s), fade %u\n",
               flipBlock, bad, shortPulls, engine.lastFlipFadeFrames());
        CHECK(flipBlock >= 0 && engine.readAheadFlips() == flips0 + 1 &&
              engine.readAhead() == SHIFT, "QBX-475: the D-only change flips once, by the difference");
        CHECK(engine.lastFlipFadeFrames() == FADE, "QBX-475: one full crossfade");
        CHECK(fromSilence == 0, "QBX-475: the fade does not start from silence");
        CHECK(bad == 0 && shortPulls == 0,
              "QBX-475: every sample is old@old, the blend from the page in hand, or new@new");
        engine.stopReadahead();
    }

    // PROPOSAL 60 M10 (D12): A FROZEN READ THE ADOPTED PLAN MOVED IS
    // CROSSFADED. One plan track sums a frozen root (RampComponent, every
    // frame its own position) at a read offset; the next plan moves the offset
    // from 0 to -500 (its D grew by 500). The first fadeFrames of the first
    // block after the adoption are o + t(n - o) of the old read and the new;
    // the rest is the new read. A hard cut is a click.
    {
        printf("\n=== proposal 60 M10: a moved frozen read is crossfaded in the pump ===\n");
        constexpr length_t BLOCK = 256;
        constexpr std::uint32_t FADE = 64;
        auto src = std::make_shared<RampComponent>(env);
        src->init();
        const int rate = (int) env.getSRate();
        for (offset_t ps = 0; ps < 3 * (offset_t) twOutputPage::FRAME_CAPACITY;
             ps += (offset_t) twOutputPage::FRAME_CAPACITY)
            src->freezePage(ps, nullptr, 0, (length_t) twOutputPage::FRAME_CAPACITY, rate, nullptr);
        auto mk = [&](std::int64_t off) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->leadFrames  = BLOCK;
            plan->outputTrack = 0;
            plan->fadeFrames  = FADE;
            plan->transport.playing     = true;
            plan->transport.feedEnabled = true;
            twLiveTrackPlan t;
            t.name = "folder";
            t.key  = 0x51;
            t.channels = 1;
            t.frozenInputs.push_back(src);
            t.frozenOffsets.push_back(off);
            plan->tracks.push_back(std::move(t));
            plan->finalize();
            return plan;
        };
        auto planA = mk(0), planB = mk(-500);
        twLiveMixRing ring;
        ring.reset(1, (std::uint32_t) BLOCK, 4);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(planA);
        const offset_t base = 70000;
        std::vector<float> blk0(BLOCK), blk1(BLOCK);
        bool ok0 = false, ok1 = false;
        std::thread harness([&] {
            for (int b = 0; b < 2; ++b) {
                const std::int64_t p = base + (std::int64_t) b * BLOCK;
                clock.stamp(p - (std::int64_t) BLOCK, p, 0);
                if (b == 1) pump.setPlan(planB);
                if (!pump.renderOneBlock()) return;
                twLiveRingEntry e;
                if (!ring.peek(e)) return;
                std::copy(e.channel(0), e.channel(0) + BLOCK, (b ? blk1 : blk0).begin());
                (b ? ok1 : ok0) = (e.startPos == p);
                ring.pop();
            }
        });
        harness.join();
        int bad0 = 0, bad1 = 0;
        for (length_t i = 0; i < BLOCK; ++i)
            if (blk0[(std::size_t) i] != rampVal(base + i)) ++bad0;
        const long long p1 = base + BLOCK;
        for (length_t i = 0; i < BLOCK; ++i) {
            const float o = rampVal(p1 + i), nn = rampVal(p1 + i - 500);
            const float want = (std::uint32_t) i < FADE
                ? o + ((float) i / (float) FADE) * (nn - o) : nn;
            if (blk1[(std::size_t) i] != want) ++bad1;
        }
        CHECK(ok0 && bad0 == 0, "M10: the frozen input read at its offset");
        CHECK(ok1 && bad1 == 0, "M10: the moved read is crossfaded from the old offset, then the new");
    }

    // QBX-426 (PROPOSAL 60 D10 IN THE LIVE LANE): THE LIVE PUMP'S AUTOMATION
    // FOLLOWS THE MATERIAL, AS THE FROZEN CHAIN'S DOES. One chain, built twice:
    // tw.test.clap.latency (its default Latency, 1000) then tw.test.clap.gain
    // with a STEP lane on its gain (0 until T1, then 1), then a fader whose
    // self:Volume lane (Read) steps from 0 dB to -6.0206 dB at T2. The FROZEN
    // chain (twPluginInsert x2 -> twGainStage, published by the latency walk)
    // evaluates the gain lane and the fader at P - 1000 (M4, M5); the LIVE
    // plan over two more processors, fed by the same pure function of
    // position, must produce the same frames, sample for sample, across the
    // pump's 1024-frame blocks (both plugins are partition-invariant: a delay
    // line and a sample-accurate gain). Main's pump (automationLag 0, the
    // fader at the block position) opened the gain and dropped the fader 1000
    // frames early in the material.
    {
        printf("\n=== QBX-426: the live pump's automation follows the material ===\n");
        const int      rate  = (int) env.getSRate();
        constexpr length_t BLOCK = 1024;
        constexpr int      NBLK  = 32;
        constexpr offset_t T1 = 9500, T2 = 21700, LAT = 1000;

        auto mkDesc = [](const char *uid, const char *name) {
            twPluginDescriptor d;
            d.format = "clap";
            d.uid    = uid;
            d.path   = TW_TESTCLAP_PATH;
            d.name   = name;
            return d;
        };
        const twPluginDescriptor dLat  = mkDesc("tw.test.clap.latency", "Smaragd Test Latency");
        const twPluginDescriptor dGain = mkDesc("tw.test.clap.gain", "Smaragd Test Gain");
        auto mkProc = [&](const twPluginDescriptor &d) {
            auto p = std::make_shared<twPluginSlotProcessor>(
                env, [d] { return pluginRegistry().instantiate(d); },
                twPluginIoLayout{ 2, 2 });
            p->setChannelCount(2);
            return p;
        };
        std::map<std::uint32_t, std::shared_ptr<const twAutomationCurve> > gainLane;
        gainLane[0] = std::make_shared<const twAutomationCurve>(
            std::vector<twCurvePoint>{ twCurvePoint{ 0,  0.0, twCurveShape::Step, 0.0 },
                                       twCurvePoint{ T1, 1.0, twCurveShape::Step, 0.0 } },
            0.0);
        auto volLane = std::make_shared<const twAutomationCurve>(
            std::vector<twCurvePoint>{ twCurvePoint{ 0,  0.0,     twCurveShape::Step, 0.0 },
                                       twCurvePoint{ T2, -6.0206, twCurveShape::Step, 0.0 } },
            0.0);

        // (1) THE FROZEN CHAIN, on this thread (render policy Any).
        auto latF  = mkProc(dLat);
        auto gainF = mkProc(dGain);
        gainF->setParamCurves(gainLane);
        auto src = std::make_shared<PosSource>(env, 2);
        src->init();
        auto insA = std::make_shared<twPluginInsert>(env, latF);
        insA->init();
        insA->setInput(0, src->linkOutput(0));
        auto insB = std::make_shared<twPluginInsert>(env, gainF);
        insB->init();
        insB->setInput(0, insA->linkOutput(0));
        auto gs = std::make_shared<twGainStage>(env);
        gs->init();
        gs->setChannels(2);
        gs->setInput(0, insB->linkOutput(0));
        gs->setVolumeCurve(volLane, true);
        const std::uint32_t pathF = twComponent::publishPathLatency(gs);
        CHECK(latF->latencyFrames() == (std::uint32_t) LAT && pathF == (std::uint32_t) LAT &&
              insB->inputLatencyFrames() == (std::uint32_t) LAT &&
              gs->inputLatencyFrames() == (std::uint32_t) LAT,
              "QBX-426: the frozen chain's gain slot and fader have Lin 1000");
        std::shared_ptr<twOutputPage> ref = gs->freezePage(
            0, nullptr, 0, (length_t) twOutputPage::FRAME_CAPACITY, rate, nullptr);
        CHECK(ref && ref->channels() == 2 && ref->validFrames >= NBLK * BLOCK,
              "QBX-426: the frozen reference page renders");

        // (2) THE LIVE PLAN over the same chain.
        auto latL  = mkProc(dLat);
        auto gainL = mkProc(dGain);
        gainL->setParamCurves(gainLane);
        latL->setLiveOwned(true);
        gainL->setLiveOwned(true);
        auto plan = std::make_shared<twLivePlan>();
        plan->blockFrames = BLOCK;
        plan->sampleRate  = rate;
        plan->leadFrames  = BLOCK;
        plan->outputTrack = 0;
        plan->transport.playing     = true;
        plan->transport.feedEnabled = true;
        {
            twLiveTrackPlan t;
            t.name     = "live";
            t.key      = 0x426;
            t.channels = 2;
            t.inserts.push_back(latL);
            t.inserts.push_back(gainL);
            t.gain  = gs->envelope();
            t.input = std::make_shared<PosInput>();
            plan->tracks.push_back(std::move(t));
        }
        plan->computeLatency(false);
        const twLiveTrackPlan &lt = plan->tracks[0];
        CHECK(lt.insertLin.size() == 2 && lt.insertLin[0] == 0 &&
              lt.insertLin[1] == (std::uint32_t) LAT && lt.faderLin == (std::uint32_t) LAT,
              "QBX-426: the plan's lags are the live path in front of each slot and the fader");
        {
            // THE CONSTRAIN RULE (shell inv. 98): constrain moves the backing
            // (D = 0), never the live lane's processing, so the lags stay.
            twLivePlan con = *plan;
            con.computeLatency(true);
            const twLiveTrackPlan &ct = con.tracks[0];
            CHECK(con.backingDelay == 0 && ct.insertLin == lt.insertLin && ct.faderLin == lt.faderLin,
                  "QBX-426: constrain on keeps every lag (automation follows the material)");
        }
        CHECK(plan->finalize(), "QBX-426: the plan finalizes");

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t) BLOCK, 4);
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(plan);
        std::vector<float> got0(NBLK * BLOCK, 0.0f), got1(NBLK * BLOCK, 0.0f);
        std::thread harness([&] {
            for (int b = 0; b < NBLK; ++b) {
                clock.stamp((std::int64_t) b * BLOCK - (std::int64_t) BLOCK,
                            (std::int64_t) b * BLOCK, 0);
                if (!pump.renderOneBlock()) break;
                twLiveRingEntry e;
                if (!ring.peek(e)) break;
                std::copy(e.channel(0), e.channel(0) + BLOCK, got0.begin() + b * BLOCK);
                std::copy(e.channel(1), e.channel(1) + BLOCK, got1.begin() + b * BLOCK);
                ring.pop();
            }
        });
        harness.join();

        // (3) LIVE == FROZEN, and where the steps land.
        std::size_t diffs = 0, firstDiff = (std::size_t) -1;
        for (std::size_t i = 0; ref && i < (std::size_t)(NBLK * BLOCK); ++i)
            if (got0[i] != ref->channelPtr(0)[i] || got1[i] != ref->channelPtr(1)[i]) {
                if (!diffs) firstDiff = i;
                ++diffs;
            }
        if (diffs)
            printf("     first difference at frame %llu: live (%g, %g) vs frozen (%g, %g)\n",
                   (unsigned long long) firstDiff, (double) got0[firstDiff],
                   (double) got1[firstDiff], (double) ref->channelPtr(0)[firstDiff],
                   (double) ref->channelPtr(1)[firstDiff]);
        CHECK(diffs == 0, "QBX-426: the live chain equals the frozen chain, sample for sample");
        // The gain opens on the MATERIAL's frame T1, which leaves the latent
        // chain at T1 + 1000 (silent before it: the lane is 0, and the delay
        // line held silence for its first 1000 frames).
        std::size_t open = (std::size_t) -1;
        for (std::size_t i = 0; i < got0.size(); ++i)
            if (got0[i] != 0.0f) { open = i; break; }
        CHECK(open == (std::size_t)(T1 + LAT),
              "QBX-426: the live gain step opens on the material's frame (T1 + Lin)");
        if (open != (std::size_t)(T1 + LAT))
            printf("     first sounding frame %lld, want %lld\n", (long long) open,
                   (long long)(T1 + LAT));
        // The fader halves on the material's frame T2: frame T2 + 1000 is the
        // first at half the unfaded material (the material there is the source
        // 1000 frames back, through a gain of 1).
        const sample_t g = (sample_t) std::pow(10., -6.0206 / 20.);
        const std::size_t f = (std::size_t)(T2 + LAT);
        CHECK(got0[f - 1] == PosSource::value(0, (offset_t) f - 1 - LAT) &&
              got0[f] == PosSource::value(0, (offset_t) f - LAT) * g,
              "QBX-426: the live fader step lands on the material's frame (T2 + Lin)");
    }

    // QBX-430 (PROPOSAL 60 D10, QBX-425 x QBX-426): A LIVE FOLDER INSTRUMENT
    // OVER A LATENT LIVE CHILD RUNS ON ITS MATERIAL, P - insertLin[0]. The pump
    // hands slot 0 of the folder the latest live child's path as automationLag
    // (QBX-426), and an instrument consumes it for its whole render (QBX-425):
    // feed, context, continuity, chase and pre-roll at P - Lin.
    //   (1) STATIC: a live child (PosInput -> VoiceGen instrument with its own
    //       note -> tw.test.clap.latency at 1000) under a live folder whose
    //       slot 0 is a VoiceGen with a note. The FROZEN chain (the same
    //       processors as twPluginInsert x3, published by the latency walk:
    //       the folder instrument's Lin is 1000, the child's instrument's 0)
    //       is the reference; the live plan's output must equal it, sample for
    //       sample: the folder instrument's hit lands on its material, and the
    //       child's own instrument (a live track instrument: no live children
    //       in front of it) keeps lag 0.
    //   (2) THE LAG MOVES WHILE PLAYING: the latent child is armed (plan 0,
    //       lag 0 -> plan 1, lag 1000) and disarmed (back to plan 0) under a
    //       HELD note. 0 -> 1000 moves the material back: one reposition (reset,
    //       then a pre-roll from the note's own start rebuilds the voice, so
    //       it is ONE voice at the age it has on the material); 1000 -> 0
    //       moves it forward by 1000 <= kLiveCatchUpMaxFrames: a catch-up, no
    //       reset. Every frame equals the cold render at that frame's lag; the
    //       voice is never doubled. AUDIBLE AT THE FLIP: the instrument's
    //       material repeats 1000 frames (0 -> 1000) or skips 1000 (1000 -> 0)
    //       with a hard cut -- no crossfade, unlike a frozen input's moved
    //       read (inv. 98 item 4); D12's repeat/skip for a change of D.
    // Sabotage (QBX-430's PR): the pump passing 0 for slot 0 fails (1) at the
    // hit and the sample-for-sample check, and (2) after the first flip.
    {
        printf("\n=== QBX-430: a live folder instrument over a latent live child ===\n");
        const int      rate  = (int) env.getSRate();
        constexpr length_t BLOCK = 1024;
        constexpr offset_t LAT = 1000;

        twPluginDescriptor dLat;
        dLat.format = "clap";
        dLat.uid    = "tw.test.clap.latency";
        dLat.path   = TW_TESTCLAP_PATH;
        dLat.name   = "Smaragd Test Latency";
        auto mkLat = [&] {
            auto p = std::make_shared<twPluginSlotProcessor>(
                env, [dLat] { return pluginRegistry().instantiate(dLat); },
                twPluginIoLayout{ 2, 2 });
            p->setChannelCount(2);
            return p;
        };
        struct Gen {
            std::shared_ptr<twPluginSlotProcessor> proc;
            VoiceGen                              *gen = nullptr;
        };
        auto mkGen = [&](std::int64_t start, std::int64_t len, std::int16_t key) {
            Gen g;
            auto holder = std::make_shared<VoiceGen *>(nullptr);
            g.proc = std::make_shared<twPluginSlotProcessor>(
                env,
                [holder]() -> std::unique_ptr<twPlugin> {
                    VoiceGen *v = new VoiceGen();
                    *holder = v;
                    return std::unique_ptr<twPlugin>(v);
                },
                twPluginIoLayout{ 0, 2 });
            g.proc->setChannelCount(2);
            g.gen = *holder;
            g.proc->setEventSource(std::make_shared<OneNoteSource>(start, len, key, (std::int32_t) key));
            return g;
        };
        // Pump `nblk` blocks of `plan` (switching to plans[b] where given) on a
        // thread of its own: a live-owned slot answers silence to any other.
        auto runPump = [&](std::vector<std::shared_ptr<const twLivePlan> > plans,
                           int nblk, std::vector<float> &out0, std::vector<float> &out1,
                           std::vector<std::function<void(int)> > atBlock = {}) {
            twLiveMixRing ring;
            ring.reset(2, (std::uint32_t) BLOCK, 4);
            twEngineClock clock;
            LiveGraphPump pump(ring, clock);
            pump.setPlan(plans[0]);
            out0.assign((std::size_t) nblk * BLOCK, -99.0f);
            out1.assign((std::size_t) nblk * BLOCK, -99.0f);
            bool posOk = true;
            std::thread harness([&] {
                for (int b = 0; b < nblk; ++b) {
                    for (auto &f : atBlock) f(b);
                    if (b > 0 && (std::size_t) b < plans.size() && plans[(std::size_t) b])
                        pump.setPlan(plans[(std::size_t) b]);
                    clock.stamp((std::int64_t) b * BLOCK - (std::int64_t) BLOCK,
                                (std::int64_t) b * BLOCK, 0);
                    if (!pump.renderOneBlock()) { posOk = false; break; }
                    twLiveRingEntry e;
                    if (!ring.peek(e)) { posOk = false; break; }
                    if (e.startPos != (offset_t) b * BLOCK) posOk = false;
                    std::copy(e.channel(0), e.channel(0) + BLOCK, out0.begin() + b * BLOCK);
                    std::copy(e.channel(1), e.channel(1) + BLOCK, out1.begin() + b * BLOCK);
                    ring.pop();
                }
            });
            harness.join();
            return posOk;
        };

        // ---- (1) static: live == frozen --------------------------------------
        {
            constexpr int NBLK = 32;
            constexpr std::int64_t NC = 3000, NF = 9000;
            // The frozen chain: src -> child instrument -> latency -> folder
            // instrument (its input, the child's path, carries Lin 1000).
            Gen genCF = mkGen(NC, 4000, 62);
            Gen genFF = mkGen(NF, 12000, 60);
            auto latF = mkLat();
            auto src = std::make_shared<PosSource>(env, 2);
            src->init();
            auto insC = std::make_shared<twPluginInsert>(env, genCF.proc);
            insC->init();
            insC->setInput(0, src->linkOutput(0));
            auto insA = std::make_shared<twPluginInsert>(env, latF);
            insA->init();
            insA->setInput(0, insC->linkOutput(0));
            auto insG = std::make_shared<twPluginInsert>(env, genFF.proc);
            insG->init();
            insG->setInput(0, insA->linkOutput(0));
            const std::uint32_t pathF = twComponent::publishPathLatency(insG);
            CHECK(latF->latencyFrames() == (std::uint32_t) LAT && pathF == (std::uint32_t) LAT &&
                  insC->inputLatencyFrames() == 0 &&
                  insG->inputLatencyFrames() == (std::uint32_t) LAT,
                  "QBX-430: the frozen folder instrument has Lin 1000, the child's instrument 0");
            std::shared_ptr<twOutputPage> ref = insG->freezePage(
                0, nullptr, 0, (length_t) twOutputPage::FRAME_CAPACITY, rate, nullptr);
            CHECK(ref && ref->channels() == 2 && ref->validFrames >= NBLK * BLOCK,
                  "QBX-430: the frozen reference page renders");

            // The live plan over the same shapes.
            Gen genCL = mkGen(NC, 4000, 62);
            Gen genFL = mkGen(NF, 12000, 60);
            auto latL = mkLat();
            genCL.proc->setLiveOwned(true);
            latL->setLiveOwned(true);
            genFL.proc->setLiveOwned(true);
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->leadFrames  = BLOCK;
            plan->outputTrack = 1;
            plan->transport.playing     = true;
            plan->transport.feedEnabled = true;
            {
                twLiveTrackPlan c;
                c.name     = "child";
                c.key      = 0x4301;
                c.channels = 2;
                c.input    = std::make_shared<PosInput>();
                c.inserts.push_back(genCL.proc);
                c.inserts.push_back(latL);
                plan->tracks.push_back(std::move(c));
                twLiveTrackPlan f;
                f.name     = "folder";
                f.key      = 0x4302;
                f.channels = 2;
                f.liveChildren.push_back(0);
                f.inserts.push_back(genFL.proc);
                plan->tracks.push_back(std::move(f));
            }
            plan->computeLatency(false);
            const twLiveTrackPlan &ct = plan->tracks[0];
            const twLiveTrackPlan &ft = plan->tracks[1];
            CHECK(ft.insertLin.size() == 1 && ft.insertLin[0] == (std::uint32_t) LAT &&
                  ft.faderLin == (std::uint32_t) LAT && ct.alignDelay == 0,
                  "QBX-430: the live folder instrument's lag is the latent child's path");
            CHECK(ct.insertLin.size() == 2 && ct.insertLin[0] == 0 && ct.insertLin[1] == 0,
                  "QBX-430: a live track's own instrument (no live children) keeps lag 0");
            {
                twLivePlan con = *plan;
                con.computeLatency(true);
                CHECK(con.backingDelay == 0 && con.tracks[1].insertLin == ft.insertLin &&
                      con.tracks[0].insertLin == ct.insertLin,
                      "QBX-430: constrain on keeps the folder instrument's lag");
            }
            CHECK(plan->finalize(), "QBX-430: the plan finalizes");

            std::vector<float> got0, got1;
            const bool posOk = runPump({ plan }, NBLK, got0, got1);
            CHECK(posOk, "QBX-430: every block lands at its position");
            std::size_t diffs = 0, firstDiff = (std::size_t) -1;
            for (std::size_t i = 0; ref && i < (std::size_t)(NBLK * BLOCK); ++i)
                if (got0[i] != ref->channelPtr(0)[i] || got1[i] != ref->channelPtr(1)[i]) {
                    if (!diffs) firstDiff = i;
                    ++diffs;
                }
            if (diffs)
                printf("     %llu frame(s) differ, the first at %llu: live (%g, %g) vs frozen (%g, %g)\n",
                       (unsigned long long) diffs, (unsigned long long) firstDiff,
                       (double) got0[firstDiff], (double) got1[firstDiff],
                       (double) ref->channelPtr(0)[firstDiff], (double) ref->channelPtr(1)[firstDiff]);
            CHECK(diffs == 0,
                  "QBX-430: the live folder instrument equals the frozen chain, sample for sample");
            // Where the folder's hit lands: on its material's frame, NF + Lin
            // (the child's own note, NC..NC+4000 before the line, is over by then).
            const std::size_t h = (std::size_t)(NF + LAT);
            const float m1 = PosSource::value(0, (offset_t) h - 1 - LAT);
            const float m0 = PosSource::value(0, (offset_t) h - LAT);
            CHECK(got0[h - 1] == m1 && got0[h] == m0 + VoiceGen::voiceAt(0),
                  "QBX-430: the folder instrument's hit lands on its material (NF + Lin), not Lin early");
            if (!(got0[h - 1] == m1 && got0[h] == m0 + VoiceGen::voiceAt(0)))
                printf("     at NF + Lin - 1: %g (material %g); at NF + Lin: %g (want %g)\n",
                       (double) got0[h - 1], (double) m1, (double) got0[h],
                       (double)(m0 + VoiceGen::voiceAt(0)));
            // The child's own instrument at lag 0: its note sounds from NC, and
            // leaves the line at NC + Lin.
            const std::size_t c0 = (std::size_t)(NC + LAT);
            CHECK(got0[c0] == PosSource::value(0, (offset_t) NC) + VoiceGen::voiceAt(0) &&
                  got0[c0 - 1] == PosSource::value(0, (offset_t) NC - 1),
                  "QBX-430: the live track's own instrument plays at P (lag 0)");
        }

        // ---- (2) the lag moves under a held note ------------------------------
        {
            constexpr int NBLK = 48;
            constexpr int ARM = 16, DISARM = 32;     // the flips, in blocks
            constexpr std::int64_t NS = 5000;       // held from here to the end
            Gen genL = mkGen(NS, 10000000, 60);
            auto latL = mkLat();
            genL.proc->setLiveOwned(true);
            latL->setLiveOwned(true);
            auto mkPlan = [&](bool armed) {
                auto p = std::make_shared<twLivePlan>();
                p->blockFrames = BLOCK;
                p->sampleRate  = rate;
                p->leadFrames  = BLOCK;
                p->transport.playing     = true;
                p->transport.feedEnabled = true;
                twLiveTrackPlan b;                  // the plain armed child
                b.name = "plain"; b.key = 0x4311; b.channels = 2;
                p->tracks.push_back(std::move(b));
                if (armed) {                        // the latent child
                    twLiveTrackPlan c;
                    c.name = "latent"; c.key = 0x4312; c.channels = 2;
                    c.inserts.push_back(latL);
                    p->tracks.push_back(std::move(c));
                }
                twLiveTrackPlan f;
                f.name = "folder"; f.key = 0x4313; f.channels = 2;
                f.liveChildren.push_back(0);
                if (armed) f.liveChildren.push_back(1);
                f.inserts.push_back(genL.proc);
                p->tracks.push_back(std::move(f));
                p->outputTrack = (int) p->tracks.size() - 1;
                p->computeLatency(false);
                p->finalize();
                return p;
            };
            auto plan0 = mkPlan(false), plan1 = mkPlan(true);
            CHECK(plan0->tracks.back().insertLin == std::vector<std::uint32_t>{ 0 } &&
                  plan1->tracks.back().insertLin == std::vector<std::uint32_t>{ (std::uint32_t) LAT },
                  "QBX-430: arming the latent child moves the folder instrument's lag 0 -> 1000");
            std::vector<std::shared_ptr<const twLivePlan> > plans((std::size_t) NBLK);
            plans[0] = plan0;
            plans[ARM] = plan1;
            plans[DISARM] = plan0;
            int resetsAt[NBLK + 1] = {}, onsAt[NBLK + 1] = {};
            VoiceGen *g = genL.gen;
            std::vector<std::function<void(int)> > probe{ [&](int b) {
                resetsAt[b] = g ? g->resets() : -1;
                onsAt[b]    = g ? g->noteOns() : -1;
            } };
            std::vector<float> got0, got1;
            const bool posOk = runPump(plans, NBLK, got0, got1, probe);
            CHECK(posOk, "QBX-430: every block lands at its position across the flips");
            // Every frame is the cold render at that frame's lag: the voice at
            // the age it has on the material, f - lag - NS.
            std::size_t diffs = 0, firstDiff = (std::size_t) -1;
            for (std::size_t i = 0; i < got0.size(); ++i) {
                const int b = (int)(i / (std::size_t) BLOCK);
                const offset_t lag = (b >= ARM && b < DISARM) ? LAT : 0;
                const offset_t mat = (offset_t) i - lag;
                const float want = mat >= NS ? VoiceGen::voiceAt(mat - NS) : 0.0f;
                if (got0[i] != want || got1[i] != want) {
                    if (!diffs) firstDiff = i;
                    ++diffs;
                }
            }
            if (diffs)
                printf("     %llu frame(s) differ, the first at %llu (%g)\n",
                       (unsigned long long) diffs, (unsigned long long) firstDiff,
                       (double) got0[firstDiff]);
            CHECK(diffs == 0,
                  "QBX-430: before, between and after the flips every frame is the "
                  "cold render at its lag (the held note on its material)");
            CHECK(g && resetsAt[ARM + 1] - resetsAt[ARM] == 1 && onsAt[ARM + 1] - onsAt[ARM] == 1,
                  "QBX-430: arming the latent child is ONE reposition: the held note "
                  "rebuilt once (one reset, one note-on from the pre-roll)");
            CHECK(g && resetsAt[DISARM + 1] == resetsAt[DISARM] && onsAt[DISARM + 1] == onsAt[DISARM],
                  "QBX-430: disarming it (1000 frames forward) is a catch-up: no reset, "
                  "no new note-on");
            CHECK(g && g->peakVoices() == 1, "QBX-430: the held note is never doubled");
            if (g)
                printf("     resets %d -> %d -> %d, note-ons %d -> %d -> %d, peak voices %zu\n",
                       resetsAt[ARM], resetsAt[ARM + 1], resetsAt[DISARM + 1],
                       onsAt[ARM], onsAt[ARM + 1], onsAt[DISARM + 1], g->peakVoices());
        }
    }

    // QBX-428: THE METRONOME ACROSS A CHANGE OF D. The pump pulls a POSITIONAL
    // input at pos + inputOffset; a plan that moves the offset (a change of D)
    // used to jump the read, so a beat inside the moved stretch sounded twice
    // (D grew) or not at all (D shrank), and a click in flight was cut. The
    // rule (shell inv. 97, item 5): EVERY BEAT SOUNDS ONCE AND WHOLE -- at the
    // new read only when its onset is at or after the flip under both reads,
    // otherwise at the old read. Built bit-exactly from single clicks.
    {
        printf("\n=== QBX-428: the metronome across a change of D ===\n");
        constexpr length_t BLOCK = 256;
        constexpr int RATE = 48000;
        twMetronomeConfig mc;
        mc.tempo.setBpm(240.0);                    // a beat is 12000 frames
        mc.sampleRate = RATE;
        auto metro = std::make_shared<twMetronomeSource>(mc);
        const std::int64_t beat = metro->frameOfBeat(1) - metro->frameOfBeat(0);
        const std::int64_t click = (std::int64_t) metro->clickFrames();
        CHECK(beat == 12000 && click == 960, "QBX-428: 240 BPM, a 960-frame click");
        // One click, alone: beat k pulled over its own click.
        auto clickOf = [&](twMetronomeSource &m, std::int64_t k) {
            std::vector<float> w((std::size_t) click, 0.0f);
            float *p = w.data();
            m.pull(&p, 1, (std::size_t) click, m.frameOfBeat(k));
            return w;
        };
        auto mkPlan = [&](std::shared_ptr<twLiveInputSource> src, std::int64_t off,
                          bool playing) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = RATE;
            plan->leadFrames  = BLOCK;
            plan->outputTrack = 0;
            plan->transport.playing     = playing;
            plan->transport.feedEnabled = playing;
            plan->stoppedAnchor = 0;
            twLiveTrackPlan t;
            t.name = "metronome";
            t.key  = 0x4D;
            t.channels = 1;
            t.input = src;
            t.positional  = true;
            t.inputOffset = off;
            plan->tracks.push_back(std::move(t));
            plan->finalize();
            return plan;
        };
        // Render `nBlocks` from `base`; before block b, adopt plans[b] if set.
        // Playing: the clock paces it. Stopped: the virtual counter from 0.
        struct Step { int block; std::shared_ptr<twLivePlan> plan; };
        auto run = [&](std::shared_ptr<twLivePlan> first, const std::vector<Step> &steps,
                       offset_t base, int nBlocks, bool playing, offset_t &start) {
            std::vector<float> out((std::size_t) nBlocks * BLOCK, 0.0f);
            twLiveMixRing ring;
            ring.reset(1, (std::uint32_t) BLOCK, 4);
            twEngineClock clock;
            LiveGraphPump pump(ring, clock);
            pump.setPlan(first);
            start = -1;
            bool ok = true;
            std::thread harness([&] {
                for (int b = 0; b < nBlocks; ++b) {
                    const std::int64_t p = base + (std::int64_t) b * BLOCK;
                    if (playing) clock.stamp(p - (std::int64_t) BLOCK, p, 0);
                    for (const Step &s : steps) if (s.block == b) pump.setPlan(s.plan);
                    if (!pump.renderOneBlock()) { ok = false; return; }
                    twLiveRingEntry e;
                    if (!ring.peek(e)) { ok = false; return; }
                    if (b == 0) start = (offset_t) e.startPos;
                    else if ((offset_t) e.startPos != start + (offset_t) b * BLOCK) ok = false;
                    std::copy(e.channel(0), e.channel(0) + BLOCK,
                              out.begin() + (std::ptrdiff_t) b * BLOCK);
                    ring.pop();
                }
            });
            harness.join();
            if (!ok) out.clear();
            return out;
        };
        // The expected buffer: beat k's whole click at heard frame s(k).
        auto expect = [&](twMetronomeSource &m, offset_t start, std::size_t n,
                          std::int64_t from, std::int64_t to, offset_t at) {
            std::vector<float> want(n, 0.0f);
            const std::int64_t lo = std::min(from, to), hi = std::max(from, to);
            const std::int64_t k0 = m.beatAtOrBefore(start - click + lo);
            for (std::int64_t k = k0; m.frameOfBeat(k) < start + (std::int64_t) n + hi; ++k) {
                const std::int64_t b = m.frameOfBeat(k);
                if (b < m.config().rangeStart || b >= m.config().rangeEnd) continue;
                const std::int64_t ho = b - from, hn = b - to;
                const std::int64_t s = (ho >= at && hn >= at) ? hn : ho;
                const std::vector<float> w = clickOf(m, k);
                for (std::int64_t i = 0; i < click; ++i) {
                    const std::int64_t f = s + i - start;
                    if (f >= 0 && f < (std::int64_t) n) want[(std::size_t) f] += w[(std::size_t) i];
                }
            }
            return want;
        };
        auto same = [](const std::vector<float> &a, const std::vector<float> &b) {
            if (a.size() != b.size() || a.empty()) return false;
            for (std::size_t i = 0; i < a.size(); ++i) if (a[i] != b[i]) return false;
            return true;
        };
        // Clicks in a buffer: runs of non-zero samples split by > one click
        // of silence. Independent of the rule: "once" is a count.
        auto countClicks = [&](const std::vector<float> &v) {
            int n = 0; std::int64_t lastNz = -1000000;
            for (std::size_t i = 0; i < v.size(); ++i)
                if (v[i] != 0.0f) {
                    if ((std::int64_t) i - lastNz > click) ++n;
                    lastNz = (std::int64_t) i;
                }
            return n;
        };
        const offset_t base = 115200;              // 450 blocks
        const int N = 120;                         // 30720 frames
        offset_t st = 0;
        // (1) D GREW by 9600 at 120320, with beat 10 (120000) in flight:
        //     it finishes at the old read and is not started again at the
        //     new one (main: cut at the flip, then replayed at 129600).
        {
            auto a = mkPlan(metro, 0, true), b = mkPlan(metro, -9600, true);
            const auto got = run(a, {{20, b}}, base, N, true, st);
            const auto want = expect(*metro, st, got.size(), 0, -9600, st + 20 * BLOCK);
            CHECK(st == base && same(got, want),
                  "QBX-428: D grew -- the click in flight finishes, no beat twice");
            CHECK(countClicks(got) == 2, "QBX-428: D grew -- two beats, two clicks (120000, 141600)");
        }
        // (2) D SHRANK by 9600 at 120320: beat 10 (120000) is passed over by
        //     the jump (its new onset behind the flip, its old one ahead) and
        //     sounds at the old read, 129600; beat 11 at the new, 132000
        //     (main: beat 10 never sounds).
        {
            auto a = mkPlan(metro, -9600, true), b = mkPlan(metro, 0, true);
            const auto got = run(a, {{20, b}}, base, N, true, st);
            const auto want = expect(*metro, st, got.size(), -9600, 0, st + 20 * BLOCK);
            CHECK(st == base && same(got, want),
                  "QBX-428: D shrank -- the passed-over beat sounds at the old read");
            CHECK(countClicks(got) == 4, "QBX-428: D shrank -- four beats, none dropped (117600, 129600, 132000, 144000)");
        }
        // (3) D SHRANK at 117760 with beat 9 (old onset 117600) in flight: it
        //     finishes (main: cut 160 frames in).
        {
            auto a = mkPlan(metro, -9600, true), b = mkPlan(metro, 0, true);
            const auto got = run(a, {{10, b}}, base, N, true, st);
            const auto want = expect(*metro, st, got.size(), -9600, 0, st + 10 * BLOCK);
            CHECK(st == base && same(got, want),
                  "QBX-428: D shrank with a click in flight -- it finishes");
        }
        // (4) The move survives a republish that does not move the read (a
        //     fader move rebuilds the plan as readily as an arm).
        {
            auto a = mkPlan(metro, 0, true), b = mkPlan(metro, -9600, true),
                 b2 = mkPlan(metro, -9600, true);
            const auto got = run(a, {{20, b}, {22, b2}}, base, N, true, st);
            const auto want = expect(*metro, st, got.size(), 0, -9600, st + 20 * BLOCK);
            CHECK(st == base && same(got, want),
                  "QBX-428: a republish at the same offset keeps the move");
        }
        // (4b) An ARM publishes and repositions in one go (SLiveMonitor,
        //      step 7): an explicit reposition onto the timeline the RT is
        //      playing, with the clock inside what was rendered. It is not a
        //      seek, so the move adopted with it begins there.
        {
            auto a = mkPlan(metro, 0, true), b = mkPlan(metro, -9600, true);
            twLiveMixRing ring;
            ring.reset(1, (std::uint32_t) BLOCK, 4);
            twEngineClock clock;
            LiveGraphPump pump(ring, clock);
            pump.setPlan(a);
            std::vector<float> got;
            offset_t first = -1;
            std::thread harness([&] {
                for (int bk = 0; bk < N; ++bk) {
                    const std::int64_t p = base + (std::int64_t) bk * BLOCK;
                    clock.stamp(p - (std::int64_t) BLOCK, p, 0);
                    if (bk == 20) { pump.setPlan(b); pump.requestReposition(); }
                    if (!pump.renderOneBlock()) return;
                    twLiveRingEntry e;
                    if (!ring.peek(e)) return;
                    if (bk == 0) first = (offset_t) e.startPos;
                    got.insert(got.end(), e.channel(0), e.channel(0) + BLOCK);
                    ring.pop();
                }
            });
            harness.join();
            const auto want = expect(*metro, first, got.size(), 0, -9600, base + 20 * BLOCK);
            CHECK(first == base && same(got, want),
                  "QBX-428: an arm's reposition onto the playing timeline keeps the move");
        }
        // (5) A COUNT-IN (stopped: the virtual counter from 0, one bar of
        //     click in [0, 48000)) keeps its four beats through a shrink
        //     (beat 1 passed over: main drops it) and through a grow (beat 2
        //     sounded before the flip: main sounds it again at 33600).
        {
            twMetronomeConfig ci = mc;
            ci.rangeStart = 0;
            ci.rangeEnd   = 4 * beat;
            auto cm = std::make_shared<twMetronomeSource>(ci);
            {
                auto a = mkPlan(cm, -9600, false), b = mkPlan(cm, 0, false);
                const auto got = run(a, {{51, b}}, 0, 260, false, st);   // at 13056
                    const auto want = expect(*cm, st, got.size(), -9600, 0, st + 51 * BLOCK);
                CHECK(st == 0 && countClicks(got) == 4 && same(got, want),
                      "QBX-428: a count-in through a shrink keeps its 4 beats");
            }
            {
                auto a = mkPlan(cm, 0, false), c = mkPlan(cm, -9600, false);
                const auto got = run(a, {{100, c}}, 0, 260, false, st);  // at 25600
                    const auto want = expect(*cm, st, got.size(), 0, -9600, st + 100 * BLOCK);
                CHECK(st == 0 && countClicks(got) == 4 && same(got, want),
                      "QBX-428: a count-in through a grow keeps its 4 beats");
            }
        }
        // (6) A SEEK ENDS THE MOVE: after a seek back, the click is the
        //     plain read at the new offset (a stale move would put the beats
        //     before the old flip at the old read).
        {
            auto a = mkPlan(metro, 0, true), b = mkPlan(metro, -9600, true);
            twLiveMixRing ring;
            ring.reset(1, (std::uint32_t) BLOCK, 4);
            twEngineClock clock;
            LiveGraphPump pump(ring, clock);
            pump.setPlan(a);
            std::vector<float> after;
            offset_t seekStart = -1;
            std::thread harness([&] {
                for (int bk = 0; bk < 40 + N; ++bk) {
                    // blocks 0..39 from base; then a seek back to base - 12800
                    const std::int64_t p = bk < 40
                        ? base + (std::int64_t) bk * BLOCK
                        : base - 12800 + (std::int64_t) (bk - 40) * BLOCK;
                    clock.stamp(p - (std::int64_t) BLOCK, p, 0);
                    if (bk == 20) pump.setPlan(b);
                    if (!pump.renderOneBlock()) return;
                    twLiveRingEntry e;
                    if (!ring.peek(e)) return;
                    if (bk >= 40) {
                        if (bk == 40) seekStart = (offset_t) e.startPos;
                        after.insert(after.end(), e.channel(0), e.channel(0) + BLOCK);
                    }
                    ring.pop();
                }
            });
            harness.join();
            std::vector<float> plain(after.size(), 0.0f);
            float *pp = plain.data();
            twMetronomeSource ref(mc);
            ref.pull(&pp, 1, plain.size(), seekStart - 9600);
            CHECK(seekStart == base - 12800 && same(after, plain),
                  "QBX-428: a seek ends the move (the plain read after it)");
        }
    }

    // ==================================================================
    // QBX-449 (kept-live-run-is-not-re-chased; amends inv. 17's QBX-436
    // wording): a KEPT plan reposition (requestPlanReposition() on the
    // timeline already playing - an arm, a disarm, a flip of another member)
    // leaves a processor whose MAPPING did not change alone: no
    // forgetContinuity(), so no reset, no chase and no pre-roll. Only a
    // processor whose mapping changed - here its lag, insertLin, moved - or
    // which the pump did not render under the plan before is repositioned.
    //
    // Two CountingGens, each with a note held over the whole test:
    //   Stay  insertLin 0 in both plans                  -> KEPT
    //   Lag   insertLin 2048 -> 0 (a lag that SHRINKS by less than
    //         kLiveCatchUpMaxFrames: the material moves 2048 frames FORWARD,
    //         which the slot's own continuity rule would take for a live
    //         catch-up - so only the pump's mapping test repositions it)
    //                                                    -> repositioned
    // and then a plain requestReposition() (a seek's), which still forgets
    // every processor. Sabotage arms: forgetContinuity() for every processor
    // again (Stay resets: the first check fails); "kept" without the lag
    // test (Lag catches up instead of resetting: the second fails).
    // ==================================================================
    {
        printf("\n=== QBX-449: a kept plan reposition does not re-chase a kept run ===\n");

        const length_t BLOCK = 1024;
        auto makeGen = [&](CountingGen *&gen) {
            CountingGen **slot = new CountingGen *(nullptr);
            auto proc = std::make_shared<twPluginSlotProcessor>(
                env,
                [slot]() -> std::unique_ptr<twPlugin> {
                    CountingGen *g = new CountingGen();
                    *slot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            proc->setChannelCount(2);
            gen = *slot;
            delete slot;
            proc->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            proc->setLiveOwned(true);
            return proc;
        };
        CountingGen *stayGen = nullptr, *lagGen = nullptr;
        auto stay = makeGen(stayGen);
        auto lag  = makeGen(lagGen);

        auto makePlan = [&](std::uint32_t lagLin) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = (int)env.getSRate();
            plan->transport.playing = true;
            twLiveTrackPlan out;
            out.name     = "out";
            out.channels = 2;
            twLiveTrackPlan s;
            s.name     = "stay";
            s.channels = 2;
            s.inserts.push_back(stay);
            s.insertLin.push_back(0);
            s.parent = 2;
            twLiveTrackPlan l;
            l.name     = "lag";
            l.channels = 2;
            l.inserts.push_back(lag);
            l.insertLin.push_back(lagLin);
            l.parent = 2;
            out.liveChildren = { 0, 1 };
            plan->tracks.push_back(std::move(s));
            plan->tracks.push_back(std::move(l));
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = 2;
            return plan;
        };
        auto p1 = makePlan(2048);
        auto p2 = makePlan(0);
        CHECK(p1->finalize() && p2->finalize(), "QBX-449: the plans finalize");

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t)BLOCK, p1->requiredRingDepth());
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(p1);

        std::thread th([&] {
            auto drain = [&] { twLiveRingEntry e; while (ring.peek(e)) ring.pop(); };
            const std::int64_t base = 480000;    // 10 s in: a re-chase pre-rolls 4 s
            clock.stamp(base - BLOCK, base, 0);
            while (pump.renderOneBlock()) {}     // the first reposition + the lead
            drain();
            // Play on a few blocks, so both runs are well established.
            std::int64_t nf = base;
            for (int i = 0; i < 4; ++i) {
                nf += BLOCK;
                clock.stamp(nf - BLOCK, nf, 0);
                while (pump.renderOneBlock()) {}
                drain();
            }
            pump.resetStats();
            const std::uint64_t kept0     = pump.keptRepositions();
            const std::uint64_t keptCont0 = pump.keptContinuities();
            const int          stayResets0 = stayGen ? stayGen->resets() : -1;
            const int          lagResets0  = lagGen  ? lagGen->resets()  : -1;
            const std::int64_t stayFrames0 = stayGen ? stayGen->frames() : -1;

            // THE REPUBLISH: the same Stay, Lag's lag shrunk by 2048.
            pump.setPlan(p2);
            pump.requestPlanReposition();
            nf += BLOCK;
            clock.stamp(nf - BLOCK, nf, 0);
            int rendered = 0;
            while (pump.renderOneBlock()) ++rendered;
            drain();

            CHECK(pump.keptRepositions() - kept0 == 1 && pump.repositions() == 1,
                  "QBX-449: the republish is ONE kept reposition");
            CHECK(stayGen && stayGen->resets() == stayResets0,
                  "QBX-449: the processor whose mapping did not change is NOT reset "
                  "(no forgetContinuity, no re-chase)");
            CHECK(stayGen && stayGen->frames() - stayFrames0 == (std::int64_t)rendered * BLOCK,
                  "QBX-449: ...it rendered its blocks and no pre-roll");
            CHECK(pump.keptContinuities() - keptCont0 == 1,
                  "QBX-449: ...and the pump counts it as the one kept continuity");
            CHECK(lagGen && lagGen->resets() == lagResets0 + 1,
                  "QBX-449: the processor whose LAG changed (by less than a catch-up) "
                  "IS repositioned: reset + chase + pre-roll");

            // A SEEK'S REPOSITION still forgets every processor.
            pump.resetStats();
            pump.requestReposition();
            nf += BLOCK;
            clock.stamp(nf - BLOCK, nf, 0);
            while (pump.renderOneBlock()) {}
            drain();
            CHECK(pump.repositions() == 1 && pump.keptRepositions() - kept0 == 1 &&
                  pump.keptContinuities() - keptCont0 == 1,
                  "QBX-449: requestReposition() is a plain reposition, nothing kept");
            CHECK(stayGen && stayGen->resets() == stayResets0 + 1 &&
                  lagGen && lagGen->resets() == lagResets0 + 2,
                  "QBX-449: ...and it resets every processor, as before");
        });
        th.join();
    }

    // ==================================================================
    // QBX-442 (playback inv. 24, plugins inv. 72; the author's
    // `live-latent-effect-is-pre-rolled-at-arm`): A LIVE LATENT EFFECT NEVER
    // STARTS ON SILENCE OR ON STALE STATE.
    //
    // Flip: a VoiceGen with one note from NS, then tw.test.clap.latency at
    // its default 1000. Stay: a CountingGen with no note (silent), live from
    // the start, so Flip's arms are KEPT plan repositions. Flip's output at
    // every frame x is known in closed form - voiceAt(x - L - NS) from
    // NS + L, 0 before - and every ring entry after each event must equal it:
    //   (1) THE ARM: Flip arrives (a fresh latency ring); the chain is
    //       pre-rolled over [P - L, P) at adoption.
    //   (2) A RESTART WHILE LIVE: the plugin is reset (which makes the fixture
    //       ask for a restart) and the slot's latency poll honours it - the
    //       ring empty mid-stream, no reposition; the slot refills it from the
    //       bypass line (the insert's input history).
    //   (3) A SEEK BACK: every chain starts over at the new position; the
    //       bypass line's history is the old timeline's and is not read.
    //   (4) A RE-ARM after the slot was released and rendered elsewhere (the
    //       freeze path's out-of-order page leaves other material in its ring).
    // Sabotage (QBX-442's PR): no chain pre-roll fails (1), (3), (4); no
    // refill fails (2).
    // ==================================================================
    {
        printf("\n=== QBX-442: a live latent effect never starts on silence or stale state ===\n");
        const length_t BLOCK = 1024;
        const offset_t L     = 1000;
        const std::int64_t NS = 300000;
        const int rate = (int)env.getSRate();

        twPluginDescriptor dLat;
        dLat.format = "clap";
        dLat.uid    = "tw.test.clap.latency";
        dLat.path   = TW_TESTCLAP_PATH;
        dLat.name   = "Smaragd Test Latency";
        auto lat = std::make_shared<twPluginSlotProcessor>(
            env, [dLat] { return pluginRegistry().instantiate(dLat); },
            twPluginIoLayout{ 2, 2 });
        lat->setChannelCount(2);
        CHECK(lat->latencyFrames() == (std::uint32_t)L, "QBX-442: the fixture reports 1000");

        VoiceGen **vslot = new VoiceGen *(nullptr);
        auto gen = std::make_shared<twPluginSlotProcessor>(
            env,
            [vslot]() -> std::unique_ptr<twPlugin> {
                VoiceGen *v = new VoiceGen();
                *vslot = v;
                return std::unique_ptr<twPlugin>(v);
            },
            twPluginIoLayout{ 0, 2 });
        gen->setChannelCount(2);
        delete vslot;
        gen->setEventSource(std::make_shared<OneNoteSource>(NS, 100000000, 69, 69));

        CountingGen *cslot = nullptr;
        CountingGen **cs = new CountingGen *(nullptr);
        auto stay = std::make_shared<twPluginSlotProcessor>(
            env,
            [cs]() -> std::unique_ptr<twPlugin> {
                CountingGen *g = new CountingGen();
                *cs = g;
                return std::unique_ptr<twPlugin>(g);
            },
            twPluginIoLayout{ 0, 2 });
        stay->setChannelCount(2);
        cslot = *cs;
        delete cs;
        (void)cslot;
        stay->setLiveOwned(true);

        auto makePlan = [&](bool withFlip) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->transport.playing     = true;
            plan->transport.feedEnabled = true;
            twLiveTrackPlan s;
            s.name = "stay"; s.key = 0x4421; s.channels = 2;
            s.inserts.push_back(stay);
            plan->tracks.push_back(std::move(s));
            twLiveTrackPlan out;
            out.name = "out"; out.key = 0x4423; out.channels = 2;
            out.liveChildren.push_back(0);
            if (withFlip) {
                twLiveTrackPlan f;
                f.name = "flip"; f.key = 0x4422; f.channels = 2;
                f.inserts.push_back(gen);
                f.inserts.push_back(lat);
                plan->tracks.push_back(std::move(f));
                out.liveChildren.push_back(1);
            }
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = (int)plan->tracks.size() - 1;
            plan->computeLatency(false);
            return plan;
        };
        auto p1 = makePlan(false);
        auto p2 = makePlan(true);
        CHECK(p1->finalize() && p2->finalize(), "QBX-442: the plans finalize");
        CHECK(p2->tracks[1].ownLatency == (std::uint32_t)L && p2->tracks[0].alignDelay == (std::uint32_t)L,
              "QBX-442: Flip's path is the latency, Stay is aligned to it");
        auto expect = [&](offset_t x) -> float {
            return ( x - L >= NS ) ? VoiceGen::voiceAt(x - L - NS) : 0.0f;
        };

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t)BLOCK, p2->requiredRingDepth());
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(p1);

        struct Phase { std::size_t entries = 0, bad = 0; offset_t firstBad = -1; float got = 0, want = 0; };
        std::thread th([&] {
            Phase ph;
            auto drain = [&] {
                twLiveRingEntry e;
                while (ring.peek(e)) {
                    ++ph.entries;
                    for (std::uint32_t i = 0; i < e.frames; ++i) {
                        const offset_t x = e.startPos + (offset_t)i;
                        const float w = expect(x);
                        for (std::size_t c = 0; c < 2; ++c) {
                            const float g = e.channel(c)[i];
                            if (std::fabs(g - w) > 1e-6f) {
                                if (!ph.bad) { ph.firstBad = x; ph.got = g; ph.want = w; }
                                ++ph.bad;
                            }
                        }
                    }
                    ring.pop();
                }
            };
            auto quiet = [&] { twLiveRingEntry e; while (ring.peek(e)) ring.pop(); };
            std::int64_t nf = NS + 20000;
            auto play = [&](int blocks, bool check) {
                for (int i = 0; i < blocks; ++i) {
                    nf += BLOCK;
                    clock.stamp(nf - BLOCK, nf, 0);
                    while (pump.renderOneBlock()) {}
                    if (check) drain(); else quiet();
                }
            };
            auto report = [&](const char *what) {
                if (ph.bad)
                    printf("     %s: %zu bad sample(s) in %zu entries, the first at %lld: %g (want %g)\n",
                           what, ph.bad, ph.entries, (long long)ph.firstBad, (double)ph.got,
                           (double)ph.want);
                const bool ok = ph.entries > 0 && ph.bad == 0;
                ph = Phase{};
                return ok;
            };
            clock.stamp(nf - BLOCK, nf, 0);
            while (pump.renderOneBlock()) {}
            quiet();
            play(8, false);

            // (1) THE ARM.
            gen->setLiveOwned(true);
            lat->setLiveOwned(true);
            pump.setPlan(p2, /*keptReposition=*/true);
            play(12, true);
            CHECK(report("arm"), "QBX-442 (1): the arriving latent chain plays its material from "
                                 "its first frame (pre-rolled at the arm, no silence)");
            CHECK(pump.preRolls() >= 1, "QBX-442 (1): ...one chain pre-roll counted");

            // (2) A RESTART WHILE LIVE, between two blocks.
            const std::uint64_t refills0 = twPluginSlotProcessor::liveRefills();
            lat->resetInstances();   // the fixture now asks for a restart
            const twPluginSlotProcessor::LatencyRead r = lat->pollLatency(false);
            CHECK(r.restarted, "QBX-442 (2): the slot honoured the fixture's restart");
            play(12, true);
            CHECK(report("restart"), "QBX-442 (2): a restart of the live latent effect leaves no "
                                     "hole (refilled from its input history)");
            CHECK(twPluginSlotProcessor::liveRefills() > refills0,
                  "QBX-442 (2): ...counted as a live refill");

            // QBX-476 (plugins inv. 73): (2) IS ONE RESTART, NOT A LOOP. The
            // refill used to reset the instances the restart had just reset;
            // the fixture asks for a restart on every reset, the poll honoured
            // it, the run was forgotten again, and the next block reset and
            // refilled again - a restart at every poll for as long as the
            // track was live (every ~100 ms in live_flip_staying_latent).
            {
                int again = 0;
                const std::uint64_t refills1 = twPluginSlotProcessor::liveRefills();
                for (int i = 0; i < 6; ++i) {
                    play(2, true);
                    if (lat->pollLatency(false).restarted) ++again;
                }
                if (again)
                    printf("     %d of 6 polls after the restart restarted the effect again\n",
                           again);
                CHECK(again == 0, "QBX-476: after a restart's refill no poll restarts the live "
                                  "latent effect again (the refill does not reset it twice)");
                CHECK(twPluginSlotProcessor::liveRefills() == refills1,
                      "QBX-476: ...and no further refill");
                CHECK(report("after the restart"), "QBX-476: ...the chain plays on exactly");
            }

            // (3) A SEEK BACK while playing.
            // QBX-502 (T, plan 61 M4): the seek ZEROES the records' timeline
            // counts. Stay's alignment line holds 4 s, far more than this run
            // wrote, so after the seek its count is exactly what was written
            // since (the pre-roll and the blocks), while it still holds the
            // frames from before. (Before QBX-502 a sabotage that skipped the
            // zeroing passed every gate, inv. 24.)
            const twLivePlan::DelayLine *stayLine = p2->findDelayLine(0, -1);
            const std::uint64_t heldBeforeSeek = stayLine ? stayLine->held() : 0;
            pump.requestReposition();
            nf = NS + 8000;
            play(12, true);
            CHECK(report("seek"), "QBX-442 (3): after a seek the chain plays the new position's "
                                  "material from its first frame, not the old timeline's");
            if (stayLine)
                printf("     seek: Stay's record held %llu before, %llu after, timeline %llu\n",
                       (unsigned long long)heldBeforeSeek, (unsigned long long)stayLine->held(),
                       (unsigned long long)stayLine->timeline);
            CHECK(stayLine && heldBeforeSeek > 0 && stayLine->held() < stayLine->cap &&
                  stayLine->timeline > 0 && stayLine->timeline < stayLine->held() &&
                  stayLine->timeline == stayLine->held() - heldBeforeSeek,
                  "QBX-502 (T): a seek zeroes the record's timeline: it counts only the frames "
                  "written since, while the frames before stay held");

            // (4) DISARM, RELEASE, A FOREIGN RENDER, RE-ARM.
            pump.setPlan(p1, true);
            play(4, false);
            gen->setLiveOwned(false);
            lat->setLiveOwned(false);
            {
                std::vector<float> a((std::size_t)BLOCK, 0.9f), b((std::size_t)BLOCK, 0.9f);
                std::vector<float> o0((std::size_t)BLOCK), o1((std::size_t)BLOCK);
                const float *in[2] = { a.data(), b.data() };
                float *out[2] = { o0.data(), o1.data() };
                for (int k = 0; k < 4; ++k)
                    lat->render(in, out, BLOCK, 900000 + (offset_t)k * BLOCK, true, rate);
            }
            play(4, false);
            gen->setLiveOwned(true);
            lat->setLiveOwned(true);
            pump.setPlan(p2, true);
            play(12, true);
            CHECK(report("re-arm"), "QBX-442 (4): a re-arm plays the material from its first frame "
                                    "(no stale ring, no silence)");

            // (5) A SEEK TO FRAME 0: there is nothing before 0 to pre-roll, so
            // the chain starts fresh there and plays silence until the note -
            // never the old timeline's material out of the effect's buffer.
            pump.requestReposition();
            nf = -(std::int64_t)BLOCK;
            play(8, true);
            CHECK(report("seek to 0"), "QBX-442 (5): after a seek to 0 the chain starts fresh "
                                       "(silence, not the old timeline's material)");
        });
        th.join();
    }

    // ==================================================================
    // QBX-476 (playback inv. 25, plugins inv. 73 (c)): A RESTART INSIDE THE
    // CHAIN PRE-ROLL RUNS IT AGAIN. Flip (a VoiceGen with one note, then
    // tw.test.clap.latency at 1000) arrives into a running plan, so its chain
    // is pre-rolled over [want - 1000, want) - four 256-frame blocks. From
    // inside the SECOND block (the event source's collect, under the
    // generator's lock; the effect's is free) the effect is reset and the
    // latency poll honours the restart the fixture then asks for, as the
    // main thread's poll may. Before the fix the effect kept only the last
    // three blocks of the pre-roll and Flip was silent for the first 256
    // frames at `want` (under load in live_flip_staying_latent: 2953 at
    // 98423). Sabotage (QBX-476's PR): no rerun fails it.
    // ==================================================================
    {
        printf("\n=== QBX-476: a restart inside the chain pre-roll runs it again ===\n");
        const length_t BLOCK = 256;
        const offset_t L     = 1000;
        const std::int64_t NS = 300000;
        const int rate = (int)env.getSRate();

        twPluginDescriptor dLat;
        dLat.format = "clap";
        dLat.uid    = "tw.test.clap.latency";
        dLat.path   = TW_TESTCLAP_PATH;
        dLat.name   = "Smaragd Test Latency";
        auto lat = std::make_shared<twPluginSlotProcessor>(
            env, [dLat] { return pluginRegistry().instantiate(dLat); },
            twPluginIoLayout{ 2, 2 });
        lat->setChannelCount(2);
        CHECK(lat->latencyFrames() == (std::uint32_t)L, "QBX-476: the fixture reports 1000");

        // The note source, with a hook on the collects of BLOCK frames (the
        // pump's blocks; the generator's own chase pre-roll collects other
        // lengths) once armed.
        struct HookSource : public twEventSource {
            OneNoteSource inner{ 300000, 100000000, 69, 69 };
            mutable std::vector<std::int64_t> seen;
            bool armed = false;
            std::function<void()> hook;
            void collect(std::int64_t startPos, std::int64_t len, twEventBlock &out) const override
            {
                if (armed && len == 256) {
                    seen.push_back(startPos);
                    if (seen.size() == 2 && hook) hook();
                }
                inner.collect(startPos, len, out);
            }
        };
        auto src = std::make_shared<HookSource>();

        auto gen = std::make_shared<twPluginSlotProcessor>(
            env, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>(new VoiceGen()); },
            twPluginIoLayout{ 0, 2 });
        gen->setChannelCount(2);
        gen->setEventSource(src);

        auto stay = std::make_shared<twPluginSlotProcessor>(
            env, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>(new CountingGen()); },
            twPluginIoLayout{ 0, 2 });
        stay->setChannelCount(2);
        stay->setLiveOwned(true);

        auto makePlan = [&](bool withFlip) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->transport.playing     = true;
            plan->transport.feedEnabled = true;
            twLiveTrackPlan s;
            s.name = "stay"; s.key = 0x4761; s.channels = 2;
            s.inserts.push_back(stay);
            plan->tracks.push_back(std::move(s));
            twLiveTrackPlan out;
            out.name = "out"; out.key = 0x4763; out.channels = 2;
            out.liveChildren.push_back(0);
            if (withFlip) {
                twLiveTrackPlan f;
                f.name = "flip"; f.key = 0x4762; f.channels = 2;
                f.inserts.push_back(gen);
                f.inserts.push_back(lat);
                plan->tracks.push_back(std::move(f));
                out.liveChildren.push_back(1);
            }
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = (int)plan->tracks.size() - 1;
            plan->computeLatency(false);
            return plan;
        };
        auto p1 = makePlan(false);
        auto p2 = makePlan(true);
        CHECK(p1->finalize() && p2->finalize(), "QBX-476: the plans finalize");
        auto expect = [&](offset_t x) -> float {
            return ( x - L >= NS ) ? VoiceGen::voiceAt(x - L - NS) : 0.0f;
        };

        twLiveMixRing ring;
        ring.reset(2, (std::uint32_t)BLOCK, p2->requiredRingDepth());
        twEngineClock clock;
        LiveGraphPump pump(ring, clock);
        pump.setPlan(p1);

        bool restarted = false;
        std::thread th([&] {
            std::size_t entries = 0, bad = 0;
            offset_t firstBad = -1;
            float gotB = 0, wantB = 0;
            std::int64_t nf = NS + 20000;
            auto play = [&](int blocks, bool check) {
                for (int i = 0; i < blocks; ++i) {
                    nf += BLOCK;
                    clock.stamp(nf - BLOCK, nf, 0);
                    while (pump.renderOneBlock()) {}
                    twLiveRingEntry e;
                    while (ring.peek(e)) {
                        if (check) {
                            ++entries;
                            for (std::uint32_t k = 0; k < e.frames; ++k) {
                                const offset_t x = e.startPos + (offset_t)k;
                                const float w = expect(x);
                                for (std::size_t c = 0; c < 2; ++c)
                                    if (std::fabs(e.channel(c)[k] - w) > 1e-6f) {
                                        if (!bad) { firstBad = x; gotB = e.channel(c)[k]; wantB = w; }
                                        ++bad;
                                    }
                            }
                        }
                        ring.pop();
                    }
                }
            };
            clock.stamp(nf - BLOCK, nf, 0);
            while (pump.renderOneBlock()) {}
            play(16, false);

            const std::uint64_t reruns0 = pump.preRollReruns();
            src->hook = [&] {
                lat->resetInstances();   // the fixture now asks for a restart
                restarted = lat->pollLatency(false).restarted;
            };
            src->armed = true;
            gen->setLiveOwned(true);
            lat->setLiveOwned(true);
            pump.setPlan(p2, /*keptReposition=*/true);
            play(24, true);
            src->armed = false;
            src->hook = nullptr;
            CHECK(src->seen.size() >= 2 && src->seen[1] == src->seen[0] + BLOCK,
                  "QBX-476: the hook fired in the pre-roll's second block");
            CHECK(restarted, "QBX-476: ...where the slot honoured the fixture's restart");
            if (bad)
                printf("     %zu bad sample(s) in %zu entries, the first at %lld: %g (want %g)\n",
                       bad, entries, (long long)firstBad, (double)gotB, (double)wantB);
            CHECK(entries > 0 && bad == 0,
                  "QBX-476: the arriving latent chain still plays its material from its first "
                  "frame (no silence where the restart emptied the effect)");
            CHECK(pump.preRollReruns() == reruns0 + 1,
                  "QBX-476: ...because the pre-roll ran again, once, counted");
        });
        th.join();
    }

    // ==================================================================
    // QBX-443 (the author's decision `live-flip-chase-early-missed-block-
    // is-a-bound`; inv. 17 as amended): A KEPT REPOSITION THAT CHANGES A
    // PROCESSOR'S MAPPING CHASES IT WHEN THE PLAN IS ADOPTED, NOT IN THE
    // BLOCK THE PACE RENDERS ONE BLOCK BEFORE THE CLOCK; a chase still too
    // slow for that is COUNTED (chaseMisses / chaseMissFrames).
    //
    // A SLOW CHASE, DETERMINISTICALLY: the processor's live-chase hook
    // stamps the engine clock forward by X frames from inside the chase, so
    // the chase "took" X frames of device time whatever the box does. With
    // the lead of 2 x 1024 the pump idles with its queue ending exactly a
    // lead (2048) ahead of the clock; adopting there, an early chase has
    // 2048 frames before the RT needs its block, while the chase the block
    // makes has 1024 (the block is rendered once the clock is one block
    // nearer). So:
    //   (A) X = 1536: early, NO miss - the chase is done at adoption (the
    //       pre-roll is counted before any block is rendered) and the first
    //       block reaches the ring with the clock short of it. On main
    //       (the chase at the block) this is a dead block: ONE miss of 1024.
    //   (B) X = 2560, more than any early slack: one miss of 512 frames
    //       (a catch-up skipped the chased position), counted, and the
    //       processor is NOT chased again for its own chase's lateness (its
    //       catch-up rule takes the 512, QBX-453's road stays closed here).
    //   (C) chaseLive() then the block renders bit-identically to the chase
    //       render() makes at the block: same output, resets and frames.
    // Sabotage arms: the chase left to the block (applyReposition()
    // forgetting instead of chaseLive) fails (A); the miss not counted in
    // settleChaseAccount() fails (B).
    // ==================================================================
    {
        printf("\n=== QBX-443: a kept reposition chases early; a late chase is counted ===\n");

        const length_t BLOCK = 1024;
        auto makeGen = [&](CountingGen *&gen) {
            CountingGen **slot = new CountingGen *(nullptr);
            auto proc = std::make_shared<twPluginSlotProcessor>(
                env,
                [slot]() -> std::unique_ptr<twPlugin> {
                    CountingGen *g = new CountingGen();
                    *slot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            proc->setChannelCount(2);
            gen = *slot;
            delete slot;
            proc->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            proc->setLiveOwned(true);
            return proc;
        };
        auto makePlan = [&](const std::shared_ptr<twPluginSlotProcessor> &proc,
                            std::uint32_t lagLin) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = (int)env.getSRate();
            plan->transport.playing = true;
            twLiveTrackPlan out;
            out.name     = "out";
            out.channels = 2;
            twLiveTrackPlan f;
            f.name     = "fold";
            f.channels = 2;
            f.inserts.push_back(proc);
            f.insertLin.push_back(lagLin);   // D 0 <-> 4800: beyond a catch-up
            f.parent = 1;
            out.liveChildren = { 0 };
            plan->tracks.push_back(std::move(f));
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = 1;
            return plan;
        };

        struct Outcome {
            std::uint64_t early = 0, misses = 0, missFrames = 0, blocksAtAdopt = 0;
            int           resets = 0;
            std::int64_t  preFrames = 0;   // frames the gen ran at adoption, no block
            std::int64_t  firstPos = -1;   // the first entry after the flip
            std::int64_t  clockAtFirst = -1;
        };
        // One run: establish at lag 0, then a KEPT republish at lag 4800 with
        // the chase taking X frames of clock.
        auto run = [&](std::int64_t X) {
            Outcome o;
            CountingGen *gen = nullptr;
            auto proc = makeGen(gen);
            auto p1 = makePlan(proc, 0);
            auto p2 = makePlan(proc, 4800);
            if (!p1->finalize() || !p2->finalize()) return o;
            twLiveMixRing ring;
            ring.reset(2, (std::uint32_t)BLOCK, p1->requiredRingDepth());
            twEngineClock clock;
            LiveGraphPump pump(ring, clock);
            pump.setPlan(p1);
            std::thread th([&] {
                auto drain = [&] { twLiveRingEntry e; while (ring.peek(e)) ring.pop(); };
                std::int64_t nf = 480000;           // 10 s in: the chase pre-rolls 4 s
                clock.stamp(nf - BLOCK, nf, 0);
                while (pump.renderOneBlock()) {}
                drain();
                for (int i = 0; i < 4; ++i) {
                    nf += BLOCK;
                    clock.stamp(nf - BLOCK, nf, 0);
                    while (pump.renderOneBlock()) {}
                    drain();
                }
                const std::int64_t queueEnd = pump.lastPosition() + BLOCK;
                // The slow chase: the clock moves X while it runs.
                proc->setLiveChaseHookForTest([&](offset_t) {
                    nf += X;
                    clock.stamp(nf - BLOCK, nf, 0);
                });
                pump.resetStats();
                const int          resets0 = gen ? gen->resets() : -1;
                const std::int64_t frames0 = gen ? gen->frames() : -1;

                // THE FLIP: the plan and its kept reposition together.
                const std::int64_t nfBefore = nf;
                pump.setPlan(p2, /*keptReposition=*/true);
                (void)pump.renderOneBlock();        // adoption: the pace says idle
                o.blocksAtAdopt = pump.blocks();
                o.preFrames = gen ? gen->frames() - frames0 : -1;
                // Play on: the clock at least one block further (the block the
                // pace renders), then as the RT would, block by block.
                if (nf < nfBefore + BLOCK) { nf = nfBefore + BLOCK; clock.stamp(nf - BLOCK, nf, 0); }
                for (int i = 0; i < 6; ++i) {
                    while (pump.renderOneBlock()) {}
                    twLiveRingEntry e;
                    while (ring.peek(e)) {
                        if (o.firstPos < 0 && e.startPos >= queueEnd) {
                            o.firstPos = e.startPos;
                            o.clockAtFirst = nf;
                        }
                        ring.pop();
                    }
                    nf += BLOCK;
                    clock.stamp(nf - BLOCK, nf, 0);
                }
                proc->setLiveChaseHookForTest(nullptr);
                o.early      = pump.earlyChases();
                o.misses     = pump.chaseMisses();
                o.missFrames = pump.chaseMissFrames();
                o.resets     = gen ? gen->resets() - resets0 : -1;
            });
            th.join();
            return o;
        };

        const Outcome a = run(1536);
        printf("  (A) X=1536: early=%llu blocksAtAdopt=%llu preFrames=%lld misses=%llu "
               "missFrames=%llu resets=%d\n",
               (unsigned long long)a.early, (unsigned long long)a.blocksAtAdopt,
               (long long)a.preFrames, (unsigned long long)a.misses,
               (unsigned long long)a.missFrames, a.resets);
        CHECK(a.early == 1 && a.blocksAtAdopt == 0 && a.preFrames >= 4096,
              "QBX-443 (A): the kept reposition CHASES at adoption - reset + pre-roll "
              "with no block rendered");
        CHECK(a.misses == 0 && a.missFrames == 0 && a.resets == 1,
              "QBX-443 (A): a chase of 1536 frames (more than the 1024 the block's own "
              "chase has) misses NOTHING and is not repeated");

        const Outcome b = run(2560);
        printf("  (B) X=2560: early=%llu misses=%llu missFrames=%llu resets=%d\n",
               (unsigned long long)b.early, (unsigned long long)b.misses,
               (unsigned long long)b.missFrames, b.resets);
        CHECK(b.early == 1 && b.misses == 1 && b.missFrames == 512,
              "QBX-443 (B): a chase slower than the early slack is ONE counted miss of "
              "the 512 frames the RT went without");
        CHECK(b.resets == 1,
              "QBX-443 (B): ...and its own lateness does not chase it again (a catch-up)");

        // (C) bit-identity: chaseLive() + the block == the block's own chase.
        {
            CountingGen *g1 = nullptr, *g2 = nullptr;
            auto e1 = makeGen(g1);
            auto e2 = makeGen(g2);
            bool same = true, chased = false;
            std::thread th([&] {
                twRtThreadGuard::markLiveThread();
                std::vector<float> o1(2 * BLOCK), o2(2 * BLOCK);
                float *p1[2] = { o1.data(), o1.data() + BLOCK };
                float *p2[2] = { o2.data(), o2.data() + BLOCK };
                const int rate = (int)env.getSRate();
                offset_t pos = 480000;
                for (int i = 0; i < 3; ++i, pos += BLOCK) {
                    e1->render(nullptr, p1, BLOCK, pos, true, rate);
                    e2->render(nullptr, p2, BLOCK, pos, true, rate);
                }
                pos += BLOCK;   // the flip: lag 4800 from here
                chased = e1->chaseLive(pos, rate, 4800);
                e2->forgetContinuity();
                for (int i = 0; i < 3; ++i, pos += BLOCK) {
                    e1->render(nullptr, p1, BLOCK, pos, true, rate, nullptr, nullptr, 0,
                               nullptr, 0, 4800);
                    e2->render(nullptr, p2, BLOCK, pos, true, rate, nullptr, nullptr, 0,
                               nullptr, 0, 4800);
                    if (o1 != o2) same = false;
                }
            });
            th.join();
            CHECK(chased && same && g1 && g2 && g1->resets() == g2->resets() &&
                      g1->frames() == g2->frames(),
                  "QBX-443 (C): chaseLive() then the block renders exactly what the "
                  "block's own chase renders (output, resets, frames)");
        }
    }

    // ==================================================================
    // QBX-453 (playback inv. 17 / plugins inv. 45a as amended): THE PUMP
    // NEVER REPOSITIONS A PROCESSOR BECAUSE ITS OWN CHASE MADE IT LATE, and
    // an arm on a heavy instrument sounds within a bounded time.
    //
    // THE FIXTURE: HeavyGen charges every frame it renders to a VIRTUAL
    // device clock (`speed` x realtime), and a simulated RT pulls one device
    // block from the ring (twlive::mixStream) every time that clock crosses
    // a block boundary - from inside the pump's own render, exactly when the
    // cost is paid - then stamps the engine clock. An idle pump waits for the
    // next boundary. Nothing depends on the box: the same numbers every run.
    // A note held since 0, 10 s in, so a chase pre-rolls the 4 s cap.
    //   (1) speed 20, an ARM onto a playing pump (a kept reposition, chased
    //       at adoption): the chase costs 9600 frames of clock, more than the
    //       queue's lead (up to a lead plus a block, 3072) plus
    //       kLiveCatchUpMaxFrames. (At 27x, 7111 frames, the kept arm lands
    //       4039 behind - just inside the bound - and main survives it; the
    //       FIRST arm, (2), has no lead to spend and loops at 27x.) On main
    //       the next block is a
    //       fall-behind reposition, every processor forgotten and chased
    //       again in the block, which is as late again: the loop of the
    //       report - the heavy track never sounds and the staying one is
    //       silenced with it. Fixed: ONE reposition, ONE reset of the heavy
    //       generator, none of the staying one, an excused catch-up, both
    //       audible within the chase's cost plus a few blocks, ONE counted
    //       chase miss; then a genuine lateness (forceLateForTest, nothing
    //       chased) past the bound still repositions.
    //   (2) speed 27, the FIRST arm (a fresh pump: the chase is in the block
    //       at the clock): one reposition, one reset, audible in bound.
    //   (3) speed 4: the catch-up after the chase is itself late past the
    //       bound (~48000 frames of gap cost ~12000) - excused as the pump's
    //       own work too; converges, one reset, audible in bound.
    //   (4) speed 0.8, an instrument slower than realtime: every catch-up
    //       costs more than the gap it closes, so excused gaps would grow
    //       for ever; past the 4 s cap the pump repositions as before (the
    //       cap bounds what one catch-up renders).
    // Sabotage arms (each from its own saved bytes): no excuse (main) fails
    // (1)-(3); catchUpLive() not called (the slot's own 4096 bound then
    // re-chases) fails the reset counts; the excuse not renewed by a catch-up
    // fails (3) only; the bound dropped (every lateness excused, not only
    // what came before the work ended) fails (1)'s genuine-lateness check;
    // the cap removed fails (4).
    // ==================================================================
    {
        printf("\n=== QBX-453: a heavy instrument's own chase never makes the pump re-chase it ===\n");

        const length_t BLOCK = 1024;
        const int      rate  = (int)env.getSRate();
        const std::int64_t preRoll = (std::int64_t)rate * twPluginSlotProcessor::kMaxPreRollSeconds;

        struct Sim {
            twEngineClock &clock;
            twLiveMixRing &ring;
            length_t       B;
            double         t      = 0.0;   // virtual device time, frames
            std::int64_t   played = 0;     // the next block the RT pulls
            std::int64_t   from   = -1;    // record blocks from here
            twLiveMixReader rd;
            twLiveMixState  st;
            std::vector<float> o0, o1;
            std::int64_t firstHeavy = -1;  // first block the heavy track is heard
            bool         heavyHeld  = true;
            std::int64_t stayDark   = 0;   // frames with the staying track unheard
            std::int64_t heavyDark  = 0;   // frames after firstHeavy without it
            std::uint64_t silent    = 0;
            bool         stayInPlan = true;
            Sim(twEngineClock &c, twLiveMixRing &r, length_t b)
                : clock(c), ring(r), B(b), o0((std::size_t)b), o1((std::size_t)b) {}
            void start(std::int64_t nf)
            {
                played = nf;
                t      = (double)( nf - B );
                clock.stamp(nf - B, nf, 0);
            }
            void pull(std::int64_t p)
            {
                std::fill(o0.begin(), o0.end(), 0.0f);
                std::fill(o1.begin(), o1.end(), 0.0f);
                float *outs[2] = { o0.data(), o1.data() };
                twLiveMixGate g; g.wantPos = p; g.haveRoot = true;
                twLiveStreamStats stats;
                twlive::mixStream(outs, 2, (std::size_t)B, p, g, ring, rd, st, stats);
                if (from < 0 || p < from) return;
                silent += stats.framesSilent;
                const float v = o0[(std::size_t)B - 1];
                const bool heavy = std::fabs(v - 0.25f) < 0.01f || std::fabs(v - 0.75f) < 0.01f;
                const bool stay  = v > 0.49f;
                if (heavy && firstHeavy < 0) firstHeavy = p;
                if (firstHeavy >= 0 && !heavy) { heavyHeld = false; heavyDark += B; }
                if (stayInPlan && !stay) stayDark += B;
            }
            void advance(double dt)
            {
                t += dt;
                while (t >= (double)played) {
                    pull(played);
                    clock.stamp(played, played + B, 0);
                    played += B;
                }
            }
            void idle() { advance((double)played - t); }
        };

        struct Outcome {
            std::uint64_t repositions = 0, kept = 0, catchUps = 0, excused = 0,
                          excusedFrames = 0, misses = 0, missFrames = 0, early = 0;
            int           heavyResets = -1, stayResets = -1;
            std::int64_t  heardAfter = -1;   // frames from the arm to the heavy track heard
            bool          heavyHeld = false;
            std::int64_t  stayDark = 0, heavyDark = 0;
            std::uint64_t silent = 0;
            std::uint64_t repositionsAfterLate = 0, excusedAfterLate = 0;
        };

        auto liveTrack = [&](const std::shared_ptr<twPluginSlotProcessor> &proc, const char *name) {
            twLiveTrackPlan f;
            f.name     = name;
            f.channels = 2;
            f.inserts.push_back(proc);
            f.insertLin.push_back(0);
            return f;
        };
        auto makePlan = [&](std::vector<twLiveTrackPlan> members) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->transport.playing = true;
            twLiveTrackPlan out;
            out.name     = "out";
            out.channels = 2;
            const int outIndex = (int)members.size();
            for (std::size_t i = 0; i < members.size(); ++i) {
                members[i].parent = outIndex;
                out.liveChildren.push_back((int)i);
                plan->tracks.push_back(std::move(members[i]));
            }
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = outIndex;
            return plan;
        };

        // `firstArm`: a fresh pump adopts the heavy track's plan at the clock;
        // otherwise a staying light track plays first and the heavy one is
        // armed onto it (setPlan(..., keptReposition = true), as the app does).
        // `lateAfter` > 0: once the heavy track has played that long, force a
        // GENUINE lateness of 8192 frames (nothing chased).
        auto run = [&](double speed, bool firstArm, std::int64_t simFrames,
                       std::int64_t lateAfter) {
            Outcome o;
            twEngineClock clock;
            twLiveMixRing ring;
            Sim sim(clock, ring, BLOCK);
            sim.stayInPlan = !firstArm;

            CountingGen **staySlot = new CountingGen *(nullptr);
            auto stay = std::make_shared<twPluginSlotProcessor>(
                env,
                [staySlot]() -> std::unique_ptr<twPlugin> {
                    CountingGen *g = new CountingGen();
                    *staySlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            stay->setChannelCount(2);
            CountingGen *stayGen = *staySlot;
            delete staySlot;
            stay->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            stay->setLiveOwned(true);

            HeavyGen **heavySlot = new HeavyGen *(nullptr);
            Sim *simp = &sim;
            auto heavy = std::make_shared<twPluginSlotProcessor>(
                env,
                [heavySlot, simp, speed]() -> std::unique_ptr<twPlugin> {
                    HeavyGen *g = new HeavyGen([simp](double dt) { simp->advance(dt); }, speed);
                    *heavySlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            heavy->setChannelCount(2);
            HeavyGen *heavyGen = *heavySlot;
            delete heavySlot;
            heavy->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 64, 2));
            heavy->setLiveOwned(true);

            std::vector<twLiveTrackPlan> m1, m2;
            m1.push_back(liveTrack(stay, "stay"));
            if (!firstArm) m2.push_back(liveTrack(stay, "stay"));
            m2.push_back(liveTrack(heavy, "heavy"));
            auto p1 = makePlan(std::move(m1));
            auto p2 = makePlan(std::move(m2));
            if (!p1->finalize() || !p2->finalize()) return o;
            ring.reset(2, (std::uint32_t)BLOCK, p2->requiredRingDepth());
            LiveGraphPump pump(ring, clock);

            std::thread th([&] {
                const std::int64_t nf = 480000;   // 10 s in: a chase pre-rolls the 4 s cap
                sim.start(nf);
                int guard = 0;
                auto step = [&] {
                    if (!pump.renderOneBlock()) sim.idle();
                    ++guard;
                };
                if (!firstArm) {
                    pump.setPlan(p1);
                    while (sim.played < nf + 8 * BLOCK && guard < 100000) step();
                }
                const std::int64_t armAt = sim.played;
                sim.from = armAt;
                pump.resetStats();
                const int hr0 = heavyGen ? heavyGen->resets() : 0;
                const int sr0 = stayGen ? stayGen->resets() : 0;
                if (firstArm) pump.setPlan(p2);
                else          pump.setPlan(p2, /*keptReposition=*/true);
                bool lateForced = false;
                std::uint64_t repAtLate = 0, excAtLate = 0;
                // What the ARM phase did, snapshotted when the genuine
                // lateness is forced (or at the end): the lateness after it
                // repositions and chases, as it must.
                auto snapshot = [&] {
                    o.repositions   = pump.repositions();
                    o.kept          = pump.keptRepositions();
                    o.catchUps      = pump.catchUps();
                    o.excused       = pump.excusedCatchUps();
                    o.excusedFrames = pump.excusedCatchUpFrames();
                    o.misses        = pump.chaseMisses();
                    o.missFrames    = pump.chaseMissFrames();
                    o.early         = pump.earlyChases();
                    o.heavyResets   = heavyGen ? heavyGen->resets() - hr0 : -1;
                    o.stayResets    = stayGen ? stayGen->resets() - sr0 : -1;
                    o.heardAfter    = sim.firstHeavy >= 0 ? sim.firstHeavy - armAt : -1;
                    o.heavyHeld     = sim.firstHeavy >= 0 && sim.heavyHeld;
                    o.stayDark      = sim.stayDark;
                    o.heavyDark     = sim.heavyDark;
                    o.silent        = sim.silent;
                };
                while (sim.played < armAt + simFrames && guard < 2000000) {
                    if (lateAfter > 0 && !lateForced && sim.firstHeavy >= 0 &&
                        sim.played >= sim.firstHeavy + lateAfter) {
                        lateForced = true;
                        snapshot();
                        repAtLate = pump.repositions();
                        excAtLate = pump.excusedCatchUps();
                        pump.forceLateForTest(8192);
                    }
                    step();
                }
                if (!lateForced) snapshot();
                if (lateForced) {
                    o.repositionsAfterLate = pump.repositions() - repAtLate;
                    o.excusedAfterLate     = pump.excusedCatchUps() - excAtLate;
                }
            });
            th.join();
            return o;
        };
        auto show = [&](const char *tag, const Outcome &o) {
            printf("  %s: repositions=%llu kept=%llu catchUps=%llu excused=%llu excusedFrames=%llu "
                   "early=%llu misses=%llu missFrames=%llu heavyResets=%d stayResets=%d "
                   "heardAfter=%lld heavyHeld=%d heavyDark=%lld stayDark=%lld silent=%llu "
                   "afterLate: repositions=%llu excused=%llu\n",
                   tag, (unsigned long long)o.repositions, (unsigned long long)o.kept,
                   (unsigned long long)o.catchUps, (unsigned long long)o.excused,
                   (unsigned long long)o.excusedFrames, (unsigned long long)o.early,
                   (unsigned long long)o.misses, (unsigned long long)o.missFrames,
                   o.heavyResets, o.stayResets, (long long)o.heardAfter, (int)o.heavyHeld,
                   (long long)o.heavyDark, (long long)o.stayDark, (unsigned long long)o.silent,
                   (unsigned long long)o.repositionsAfterLate,
                   (unsigned long long)o.excusedAfterLate);
        };

        // The bound "sounds within": the chase's own cost and what its
        // catch-ups cost after it (a geometric series), plus a few blocks.
        auto soundsBy = [&](double speed) {
            const double chase = (double)preRoll / speed;
            return (std::int64_t)( chase * speed / ( speed - 1.0 ) ) + 6 * (std::int64_t)BLOCK;
        };

        // (1) speed 20, an arm onto a playing pump.
        {
            const Outcome a = run(20.0, false, 3 * rate, rate / 2);
            show("(1) speed 20, arm", a);
            CHECK(a.heavyResets == 1 && a.stayResets == 0,
                  "QBX-453 (1): the heavy instrument is chased ONCE, the staying one never "
                  "(no reposition because the pump's own chase made it late)");
            CHECK(a.excused >= 1 && a.excusedFrames > (std::uint64_t)twPluginSlotProcessor::kLiveCatchUpMaxFrames,
                  "QBX-453 (1): ...the lateness past kLiveCatchUpMaxFrames is an EXCUSED catch-up");
            CHECK(a.heardAfter >= 0 && a.heardAfter <= soundsBy(20.0) && a.heavyHeld,
                  "QBX-453 (1): the armed heavy track SOUNDS within the chase's cost plus a few "
                  "blocks, and stays sounding");
            CHECK(a.stayDark <= soundsBy(20.0),
                  "QBX-453 (1): the staying track goes without only for the chase's miss");
            CHECK(a.misses == 1 && a.missFrames <= (std::uint64_t)soundsBy(20.0),
                  "QBX-453 (1): the RT's loss is ONE counted chase miss (QBX-443's account)");
            CHECK(a.repositions == 1 && a.kept == 1,
                  "QBX-453 (1): ONE reposition (the arm's kept one) until the forced lateness");
            CHECK(a.repositionsAfterLate == 1,
                  "QBX-453 (1): a GENUINE lateness past the bound (nothing chased) still "
                  "repositions - the excuse is the pump's own work only - and that "
                  "reposition's own chase is not chased again");
        }
        // (2) speed 27, the first arm (a fresh pump).
        {
            const Outcome b = run(27.0, true, 3 * rate, 0);
            show("(2) speed 27, first arm", b);
            CHECK(b.repositions == 1 && b.heavyResets == 1,
                  "QBX-453 (2): a fresh pump's in-block chase is not repeated (one reposition, "
                  "one reset)");
            CHECK(b.heardAfter >= 0 && b.heardAfter <= soundsBy(27.0) && b.heavyHeld,
                  "QBX-453 (2): ...and the heavy track sounds within the bound");
        }
        // (3) speed 4: the catch-up after the chase is late past the bound too.
        {
            const Outcome c = run(4.0, false, 4 * rate, 0);
            show("(3) speed 4, arm", c);
            CHECK(c.repositions == 1 && c.heavyResets == 1 && c.stayResets == 0,
                  "QBX-453 (3): one reposition, one chase, however many catch-ups follow");
            CHECK(c.excused >= 2,
                  "QBX-453 (3): the catch-up's own lateness is excused as well (chained)");
            CHECK(c.heardAfter >= 0 && c.heardAfter <= soundsBy(4.0) && c.heavyHeld,
                  "QBX-453 (3): ...and the heavy track sounds within the bound");
        }
        // (4) speed 0.8: slower than realtime, nothing to excuse past the cap.
        {
            const Outcome d = run(0.8, false, 14 * rate, 0);
            show("(4) speed 0.8, arm", d);
            CHECK(d.repositions >= 2,
                  "QBX-453 (4): past the 4 s cap a fall-behind is not excused; the pump "
                  "repositions as before (an instrument that slow cannot play live), so no "
                  "catch-up grows without bound");
        }
    }

    // ==================================================================
    // QBX-460 (playback inv. 29; the author's `live-heavy-chase-off-
    // critical-path`): AN ARRIVING INSTRUMENT'S CHASE RUNS ON THE PUMP'S JOIN
    // WORKER, so only the arriving track waits - the staying track (and so a
    // monitored input) is rendered on every block through another track's
    // arm.
    //
    // THE FIXTURE is QBX-453's: HeavyGen charges each rendered frame to a
    // virtual device clock, and a simulated RT pulls one device block through
    // mixStream() at every block boundary. The pump and its join worker are
    // TWO virtual threads on the test thread: what the pump renders advances
    // the device clock (and so the RT), what the worker renders advances the
    // WORKER's own clock, and the worker is stepped (stepJoinWorkerForTest)
    // only while its clock is not ahead of the device's - two cores, run
    // deterministically. A note held since 0, 10 s in, so the arriving
    // heavy instrument's chase pre-rolls the 4 s cap.
    //   join OFF (setJoinStepForTest(false): no worker, QBX-453's path on
    //   main) and join ON, for an arm at 20x, 27x and 4x onto a playing pump
    //   with a staying light track: the staying track's dark frames, the
    //   chase misses, the RT's silent frames, the heavy track's first sound
    //   after the arm, its resets, and the pump's renders of it while the
    //   worker held it.
    //   (L) a LIGHT arrival (no cost): the pump waits at `want` for the
    //   worker, which is done at once - the RT's output BIT-IDENTICAL to the
    //   join off, no fade.
    //   (R) a REPUBLISH while the join runs (a new plan object, the same
    //   tracks): the job is kept and hands back once.
    //   (S) a SEEK while the join runs: the job is cancelled, the tracks come
    //   back to the pump, and the heavy track still sounds.
    // ==================================================================
    {
        printf("\n=== QBX-460: an arriving instrument's chase runs on the join worker ===\n");

        const length_t BLOCK = 1024;
        const int      rate  = (int)env.getSRate();
        const std::int64_t preRoll = (std::int64_t)rate * twPluginSlotProcessor::kMaxPreRollSeconds;

        struct Sim {
            twEngineClock &clock;
            twLiveMixRing &ring;
            length_t       B;
            double         t      = 0.0;   // virtual device time, frames
            double         tw     = 0.0;   // the join worker's own time
            bool           inWorker = false;
            std::int64_t   played = 0;
            std::int64_t   from   = -1;
            twLiveMixReader rd;
            twLiveMixState  st;
            std::vector<float> o0, o1;
            std::vector<float> rec;        // channel 0 from `from` on
            std::int64_t firstHeavy = -1;
            bool         heavyHeld  = true;
            std::int64_t stayDark   = 0;
            std::uint64_t silent    = 0;
            Sim(twEngineClock &c, twLiveMixRing &r, length_t b)
                : clock(c), ring(r), B(b), o0((std::size_t)b), o1((std::size_t)b) {}
            void start(std::int64_t nf)
            {
                played = nf;
                t      = (double)( nf - B );
                tw     = t;
                clock.stamp(nf - B, nf, 0);
            }
            void pull(std::int64_t p)
            {
                std::fill(o0.begin(), o0.end(), 0.0f);
                std::fill(o1.begin(), o1.end(), 0.0f);
                float *outs[2] = { o0.data(), o1.data() };
                twLiveMixGate g; g.wantPos = p; g.haveRoot = true;
                twLiveStreamStats stats;
                twlive::mixStream(outs, 2, (std::size_t)B, p, g, ring, rd, st, stats);
                if (from < 0 || p < from) return;
                silent += stats.framesSilent;
                rec.insert(rec.end(), o0.begin(), o0.end());
                const float v = o0[(std::size_t)B - 1];
                const bool heavy = std::fabs(v - 0.75f) < 0.01f;
                const bool stay  = v > 0.49f;
                if (heavy && firstHeavy < 0) firstHeavy = p;
                if (firstHeavy >= 0 && !heavy) heavyHeld = false;
                if (!stay) stayDark += B;
            }
            void advance(double dt)
            {
                t += dt;
                while (t >= (double)played) {
                    pull(played);
                    clock.stamp(played, played + B, 0);
                    played += B;
                }
            }
            void idle() { advance((double)played - t); }
        };

        struct Outcome {
            std::uint64_t repositions = 0, kept = 0, misses = 0, missFrames = 0, excused = 0,
                          joins = 0, handBacks = 0, joinLate = 0, joinCancels = 0, joinWaits = 0,
                          joinFadeIns = 0, workerBlocks = 0, catchUps = 0;
            int           heavyResets = -1, stayResets = -1;
            std::int64_t  heardAfter = -1;
            bool          heavyHeld = false;
            std::int64_t  stayDark = 0;
            std::uint64_t silent = 0;
            std::int64_t  pumpRendersWhileJoined = 0;
            float         joinStep = 0.0f;   // largest sample step around the first sound
            std::vector<float> rec;
            // QBX-493: the arm's ADOPTION on the pump (the test holds no
            // reference to the plan it replaces): frames copied by carries,
            // rings swapped, plans destroyed and rings freed or pooled on
            // the pump during it, plans it retired, and those freed by the
            // owner's drain after it.
            std::uint64_t adoptCopied = 0, adoptSwaps = 0, adoptDestroyed = 0, adoptRingGone = 0,
                          adoptRetired = 0, drainDestroyed = 0;
            // (R): at the republish inside the join, the worker's line kept
            // its ring (1) and the pump's line moved into the new plan (1).
            int           workerRingKept = -1, pumpRingMoved = -1;
        };

        auto liveTrack = [&](const std::shared_ptr<twPluginSlotProcessor> &proc, const char *name) {
            twLiveTrackPlan f;
            f.name     = name;
            f.channels = 2;
            // QBX-493: keyed, so each track has its (always-on) alignment
            // line and the pump carries it - by moving its ring.
            f.key      = name[0] == 's' ? 0x460au : 0x460bu;
            f.inserts.push_back(proc);
            f.insertLin.push_back(0);
            return f;
        };
        auto makePlan = [&](std::vector<twLiveTrackPlan> members) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->transport.playing = true;
            twLiveTrackPlan out;
            out.name     = "out";
            out.channels = 2;
            out.key      = 0x460cu;
            const int outIndex = (int)members.size();
            for (std::size_t i = 0; i < members.size(); ++i) {
                members[i].parent = outIndex;
                out.liveChildren.push_back((int)i);
                plan->tracks.push_back(std::move(members[i]));
            }
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = outIndex;
            return plan;
        };

        // `mode`: 0 plain arm, 1 republish while joining, 2 seek while joining.
        auto run = [&](double speed, bool join, std::int64_t simFrames, int mode) {
            Outcome o;
            twEngineClock clock;
            twLiveMixRing ring;
            Sim sim(clock, ring, BLOCK);

            CountingGen **staySlot = new CountingGen *(nullptr);
            auto stay = std::make_shared<twPluginSlotProcessor>(
                env,
                [staySlot]() -> std::unique_ptr<twPlugin> {
                    CountingGen *g = new CountingGen();
                    *staySlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            stay->setChannelCount(2);
            CountingGen *stayGen = *staySlot;
            delete staySlot;
            stay->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            stay->setLiveOwned(true);

            LiveGraphPump *pumpp = nullptr;
            std::int64_t  *pumpRenders = &o.pumpRendersWhileJoined;
            HeavyGen **heavySlot = new HeavyGen *(nullptr);
            Sim *simp = &sim;
            LiveGraphPump **pumppp = &pumpp;
            auto heavy = std::make_shared<twPluginSlotProcessor>(
                env,
                [heavySlot, simp, speed, pumppp, pumpRenders]() -> std::unique_ptr<twPlugin> {
                    HeavyGen *g = new HeavyGen([simp, pumppp, pumpRenders](double dt) {
                        if (simp->inWorker) { simp->tw += dt; return; }
                        if (*pumppp && (*pumppp)->joinActiveForTest()) ++*pumpRenders;
                        simp->advance(dt);
                    }, speed > 0.0 ? speed : 1e12);
                    *heavySlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            heavy->setChannelCount(2);
            HeavyGen *heavyGen = *heavySlot;
            delete heavySlot;
            heavy->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 64, 2));
            heavy->setLiveOwned(true);

            std::vector<twLiveTrackPlan> m1, m2, m3;
            m1.push_back(liveTrack(stay, "stay"));
            m2.push_back(liveTrack(stay, "stay"));
            m2.push_back(liveTrack(heavy, "heavy"));
            m3.push_back(liveTrack(stay, "stay"));
            m3.push_back(liveTrack(heavy, "heavy"));
            auto p1 = makePlan(std::move(m1));
            auto p2 = makePlan(std::move(m2));
            auto p3 = makePlan(std::move(m3));
            if (!p1->finalize() || !p2->finalize() || !p3->finalize()) return o;
            ring.reset(2, (std::uint32_t)BLOCK, p2->requiredRingDepth());
            LiveGraphPump pump(ring, clock);
            pump.setJoinStepForTest(join);
            pumpp = &pump;

            std::thread th([&] {
                const std::int64_t nf = 480000;
                sim.start(nf);
                int guard = 0;
                // The worker runs while its clock is not ahead of the device's.
                auto runWorker = [&] {
                    bool did = false;
                    while (sim.tw <= sim.t && guard < 4000000) {
                        sim.inWorker = true;
                        const int n = pump.stepJoinWorkerForTest(1);
                        sim.inWorker = false;
                        ++guard;
                        if (n == 0) { sim.tw = sim.t; break; }
                        did = true;
                    }
                    return did;
                };
                auto step = [&] {
                    ++guard;
                    if (pump.renderOneBlock()) { runWorker(); return; }
                    if (runWorker()) return;
                    sim.idle();
                    runWorker();
                };
                pump.setPlan(p1);
                while (sim.played < nf + 8 * BLOCK && guard < 100000) step();
                const std::int64_t armAt = sim.played;
                sim.from = armAt;
                pump.resetStats();
                const int hr0 = heavyGen ? heavyGen->resets() : 0;
                const int sr0 = stayGen ? stayGen->resets() : 0;
                pump.setPlan(p2, /*keptReposition=*/true);
                // QBX-493: the pump is now the plan p1's last owner. Its
                // adoption must copy no ring frame, move the rings, and free
                // nothing: p1 is retired, freed by the owner's drain.
                p1.reset();
                {
                    const std::uint64_t c0 = twLivePlan::carryCopiedFrames(),
                                        w0 = twLivePlan::carrySwaps(),
                                        d0 = twLivePlan::plansDestroyed(),
                                        g0 = twLiveRingPool::frees() + twLiveRingPool::returns();
                    step();
                    o.adoptCopied    = twLivePlan::carryCopiedFrames() - c0;
                    o.adoptSwaps     = twLivePlan::carrySwaps() - w0;
                    o.adoptDestroyed = twLivePlan::plansDestroyed() - d0;
                    o.adoptRingGone  = twLiveRingPool::frees() + twLiveRingPool::returns() - g0;
                    o.adoptRetired   = pump.retirePending();
                    const std::uint64_t d1 = twLivePlan::plansDestroyed();
                    pump.drainRetired();
                    o.drainDestroyed = twLivePlan::plansDestroyed() - d1;
                }
                bool did = false;
                bool checkR = false;
                void *heavyRing = nullptr, *stayRing = nullptr;
                while (sim.played < armAt + simFrames && guard < 4000000) {
                    if (!did && mode != 0 && pump.joinActiveForTest() &&
                        sim.played >= armAt + 4 * BLOCK) {
                        did = true;
                        if (mode == 1) {
                            // QBX-493: the join plan (p2) holds the worker's
                            // line (heavy) and the pump's (stay).
                            const twLivePlan::DelayLine *hl = p2->findDelayLine(1, -1);
                            const twLivePlan::DelayLine *sl = p2->findDelayLine(0, -1);
                            heavyRing = hl ? hl->buf : nullptr;
                            stayRing  = sl ? sl->buf : nullptr;
                            checkR    = heavyRing && stayRing;
                            pump.setPlan(p3);
                        }
                        else if (mode == 3) {
                            // A plain catch-up inside the join: the device
                            // clock skips 1536 frames (an xrun's jump, not a
                            // whole block and inside the catch-up bound), so
                            // the pump's block grid moves under the worker.
                            const std::int64_t to = sim.played + 1536;
                            sim.played = to;
                            sim.t      = (double)( to - BLOCK );
                            if (sim.tw < sim.t) sim.tw = sim.t;
                            clock.stamp(to - BLOCK, to, 0);
                        } else {
                            // A seek forward of 2 s: the clock jumps, the app asks.
                            const std::int64_t to = sim.played + 2 * rate;
                            sim.played = to;
                            sim.t      = (double)( to - BLOCK );
                            if (sim.tw < sim.t) sim.tw = sim.t;
                            clock.stamp(to - BLOCK, to, 0);
                            pump.requestReposition();
                        }
                    }
                    step();
                    if (checkR) {
                        // The adoption of p3 ran in that step, the join still on.
                        checkR = false;
                        if (pump.joinActiveForTest()) {
                            const twLivePlan::DelayLine *hl = p2->findDelayLine(1, -1);
                            const twLivePlan::DelayLine *s3 = p3->findDelayLine(0, -1);
                            o.workerRingKept = hl && hl->buf == heavyRing ? 1 : 0;
                            o.pumpRingMoved  = s3 && s3->buf == stayRing ? 1 : 0;
                        }
                    }
                }
                o.repositions  = pump.repositions();
                o.kept         = pump.keptRepositions();
                o.misses       = pump.chaseMisses();
                o.missFrames   = pump.chaseMissFrames();
                o.excused      = pump.excusedCatchUps();
                o.joins        = pump.joins();
                o.handBacks    = pump.joinHandBacks();
                o.joinLate     = pump.joinLate();
                o.joinCancels  = pump.joinCancels();
                o.joinWaits    = pump.joinWaits();
                o.joinFadeIns  = pump.joinFadeIns();
                o.workerBlocks = pump.joinWorkerBlocks();
                o.catchUps     = pump.catchUps();
                o.heavyResets  = heavyGen ? heavyGen->resets() - hr0 : -1;
                o.stayResets   = stayGen ? stayGen->resets() - sr0 : -1;
                o.heardAfter   = sim.firstHeavy >= 0 ? sim.firstHeavy - armAt : -1;
                o.heavyHeld    = sim.firstHeavy >= 0 && sim.heavyHeld;
                o.stayDark     = sim.stayDark;
                o.silent       = sim.silent;
                o.rec          = sim.rec;
                if (sim.firstHeavy >= 0) {
                    // The step across the join: the first heard block and
                    // the one before it, sample to sample.
                    const std::int64_t i0 = std::max<std::int64_t>( sim.firstHeavy - armAt - 2 * BLOCK, 1 );
                    const std::int64_t i1 = std::min<std::int64_t>( sim.firstHeavy - armAt + BLOCK,
                                                                     (std::int64_t)sim.rec.size() );
                    for (std::int64_t i = i0; i < i1; ++i)
                        o.joinStep = std::max(o.joinStep, std::fabs(sim.rec[(std::size_t)i] -
                                                                    sim.rec[(std::size_t)i - 1]));
                }
            });
            th.join();
            pumpp = nullptr;
            return o;
        };
        auto show = [&](const char *tag, const Outcome &o) {
            printf("  %s: repositions=%llu kept=%llu misses=%llu missFrames=%llu excused=%llu "
                   "joins=%llu handBacks=%llu joinLate=%llu joinCancels=%llu joinWaits=%llu "
                   "fadeIns=%llu workerBlocks=%llu heavyResets=%d stayResets=%d heardAfter=%lld "
                   "heavyHeld=%d stayDark=%lld silent=%llu pumpRendersWhileJoined=%lld "
                   "joinStep=%.4f\n",
                   tag, (unsigned long long)o.repositions, (unsigned long long)o.kept,
                   (unsigned long long)o.misses, (unsigned long long)o.missFrames,
                   (unsigned long long)o.excused, (unsigned long long)o.joins,
                   (unsigned long long)o.handBacks, (unsigned long long)o.joinLate,
                   (unsigned long long)o.joinCancels, (unsigned long long)o.joinWaits,
                   (unsigned long long)o.joinFadeIns, (unsigned long long)o.workerBlocks,
                   o.heavyResets, o.stayResets, (long long)o.heardAfter, (int)o.heavyHeld,
                   (long long)o.stayDark, (unsigned long long)o.silent,
                   (long long)o.pumpRendersWhileJoined, o.joinStep);
        };
        // The bound on the first sound: the chase's cost on the worker, its
        // catch-up to the pump (a geometric series, as QBX-453's), the
        // worker's margin, plus a few blocks.
        auto soundsBy = [&](double speed) {
            const double chase = (double)preRoll / speed;
            return (std::int64_t)( chase * speed / ( speed - 1.0 ) ) + 12 * (std::int64_t)BLOCK;
        };

        const double speeds[3] = { 20.0, 27.0, 4.0 };
        for (double sp : speeds) {
            char tag[64];
            snprintf(tag, sizeof tag, "speed %g, join OFF (main)", sp);
            const Outcome off = run(sp, false, 4 * rate, 0);
            show(tag, off);
            snprintf(tag, sizeof tag, "speed %g, join ON", sp);
            const Outcome on = run(sp, true, 4 * rate, 0);
            show(tag, on);
            CHECK(on.stayDark == 0 && on.misses == 0 && on.silent == 0,
                  "QBX-460: the staying track is NEVER interrupted by another track's heavy arm "
                  "(no dark frame, no chase miss, the RT never silent)");
            CHECK(on.joins == 1 && on.handBacks == 1 && on.joinLate == 0 && on.joinCancels == 0,
                  "QBX-460: the arrival is ONE join, handed back once, on time");
            CHECK(on.heavyResets == 1 && on.stayResets == 0 && on.repositions == 1 && on.kept == 1,
                  "QBX-460: the heavy instrument is chased once (on the worker), the staying one "
                  "never, one kept reposition");
            CHECK(on.heardAfter >= 0 && on.heardAfter <= soundsBy(sp) && on.heavyHeld,
                  "QBX-460: the arriving heavy track sounds within the bound, and stays sounding");
            CHECK(on.pumpRendersWhileJoined == 0,
                  "QBX-460: the pump renders the arriving processor on NO block while the worker "
                  "holds it (never two renderers)");
            CHECK(on.joinFadeIns == 1 && on.joinStep < 0.01f,
                  "QBX-460: a late join FADES IN (largest step < 0.01; a cut steps 0.25)");
            printf("  QBX-493 arm adoption: copied=%llu swaps=%llu destroyed=%llu ringsGone=%llu "
                   "retired=%llu drainDestroyed=%llu\n",
                   (unsigned long long)on.adoptCopied, (unsigned long long)on.adoptSwaps,
                   (unsigned long long)on.adoptDestroyed, (unsigned long long)on.adoptRingGone,
                   (unsigned long long)on.adoptRetired, (unsigned long long)on.drainDestroyed);
            CHECK(on.adoptCopied == 0 && on.adoptSwaps == 2,
                  "QBX-493: the pump's adoption touches no ring memory - its two lines' rings "
                  "MOVE into the new plan, no frame copied");
            CHECK(on.adoptDestroyed == 0 && on.adoptRingGone == 0 && on.adoptRetired == 1 &&
                      on.drainDestroyed == 1,
                  "QBX-493: the pump's adoption frees nothing - the plan it replaces (its last "
                  "reference) is retired and freed by the owner's drain");
        }
        // (L) a light arrival: bit-identical to the join off.
        {
            const Outcome off = run(0.0, false, 2 * rate, 0);
            const Outcome on  = run(0.0, true, 2 * rate, 0);
            show("(L) light, join OFF", off);
            show("(L) light, join ON", on);
            std::int64_t differ = 0;
            const std::size_t n = std::min(off.rec.size(), on.rec.size());
            for (std::size_t i = 0; i < n; ++i)
                if (off.rec[i] != on.rec[i]) ++differ;
            printf("  (L) frames compared %zu, differ %lld\n", n, (long long)differ);
            CHECK(n > 0 && differ == 0 && on.joins == 1 && on.joinFadeIns == 0,
                  "QBX-460 (L): a light arrival - the pump waits at `want` for the worker - is "
                  "BIT-IDENTICAL to the join off, with no fade");
        }
        // (R) a republish while the join runs.
        {
            const Outcome r = run(20.0, true, 4 * rate, 1);
            show("(R) speed 20, republish while joining", r);
            CHECK(r.joins == 1 && r.handBacks == 1 && r.joinCancels == 0 && r.stayDark == 0 &&
                      r.heavyResets == 1 && r.heavyHeld && r.pumpRendersWhileJoined == 0,
                  "QBX-460 (R): a republish of the same tracks keeps the join; one hand-back, one "
                  "chase, the staying track never dark");
            printf("  QBX-493 (R): workerRingKept=%d pumpRingMoved=%d\n", r.workerRingKept,
                   r.pumpRingMoved);
            CHECK(r.workerRingKept == 1 && r.pumpRingMoved == 1,
                  "QBX-493 (R): an adoption inside a join moves the pump's line's ring and never "
                  "the line the join worker owns");
        }
        // (G) a plain catch-up of the pump's while the join runs: its block
        // grid moves by 1536 frames, and the worker's frontier must move with
        // it, so the hand-back still lands where the pump renders a block.
        {
            const Outcome g = run(20.0, true, 4 * rate, 3);
            show("(G) speed 20, a catch-up while joining", g);
            printf("  (G) catchUps=%llu\n", (unsigned long long)g.catchUps);
            CHECK(g.catchUps >= 1 && g.joins == 1 && g.handBacks == 1 && g.joinLate == 0 &&
                      g.joinCancels == 0 && g.heavyResets == 1 && g.stayResets == 0 &&
                      g.heavyHeld && g.pumpRendersWhileJoined == 0,
                  "QBX-460 (G): a catch-up inside the join moves the worker's frontier onto the "
                  "pump's grid; one on-time hand-back, one chase, the run continued");
        }
        // (S) a seek while the join runs.
        {
            const Outcome s = run(20.0, true, 4 * rate, 2);
            show("(S) speed 20, seek while joining", s);
            CHECK(s.joins == 1 && s.joinCancels == 1 && s.handBacks == 0 && s.heavyHeld &&
                      s.pumpRendersWhileJoined == 0,
                  "QBX-460 (S): a seek cancels the join, the tracks come back to the pump and the "
                  "heavy track sounds after it");
        }
    }

    // ==================================================================
    // QBX-482 (playback inv. 33; the author's `live-rechase-of-staying-
    // track-on-join-worker`): A STAYING TRACK WHOSE MAPPING CHANGED IS
    // RE-CHASED ON THE JOIN WORKER, so only that track waits - it fades out
    // at the republish and back in when the worker has caught it up - and
    // the rest of the lane is rendered on every block.
    //
    // THE FIXTURE is QBX-460's (QBX-453's virtual clock, the pump and its
    // join worker as two virtual threads). Both members play from the start;
    // the republish moves the HEAVY member's lag 0 -> 4800 (a folder
    // instrument's when another member's latent arm moves D), which the
    // pump must re-chase (QBX-443). Each member's note is held since 0, so
    // the chase pre-rolls the 4 s cap. join OFF (no worker: QBX-443's early
    // chase on the pump, main's path) against ON, at 20x, 27x and 4x: the
    // staying light track's dark frames, the chase misses, the RT's silent
    // frames, the heavy track's gap (frames below its full level from the
    // republish on), the largest sample step (a cut of the heavy track
    // steps 0.25; the fades step 0.25 / 120), its resets, and the pump's
    // renders of it while the worker held it.
    //   (L) a LIGHT re-chase (no cost): the pump waits at `want`, the worker
    //   is done - BIT-IDENTICAL to the join off, no fade either way.
    //   (R) a republish with the same mapping while the re-chase runs: kept.
    //   (S) a seek while it runs: cancelled, and the heavy track sounds after.
    // ==================================================================
    {
        printf("\n=== QBX-482: a staying track's re-chase runs on the join worker ===\n");

        const length_t BLOCK = 1024;
        const int      rate  = (int)env.getSRate();
        const std::int64_t preRoll = (std::int64_t)rate * twPluginSlotProcessor::kMaxPreRollSeconds;

        struct Sim {
            twEngineClock &clock;
            twLiveMixRing &ring;
            length_t       B;
            double         t      = 0.0;
            double         tw     = 0.0;
            bool           inWorker = false;
            std::int64_t   played = 0;
            std::int64_t   from   = -1;
            twLiveMixReader rd;
            twLiveMixState  st;
            std::vector<float> o0, o1;
            std::vector<float> rec;
            std::int64_t   stayDark = 0;
            std::uint64_t  silent   = 0;
            Sim(twEngineClock &c, twLiveMixRing &r, length_t b)
                : clock(c), ring(r), B(b), o0((std::size_t)b), o1((std::size_t)b) {}
            void start(std::int64_t nf)
            {
                played = nf;
                t      = (double)( nf - B );
                tw     = t;
                clock.stamp(nf - B, nf, 0);
            }
            void pull(std::int64_t p)
            {
                std::fill(o0.begin(), o0.end(), 0.0f);
                std::fill(o1.begin(), o1.end(), 0.0f);
                float *outs[2] = { o0.data(), o1.data() };
                twLiveMixGate g; g.wantPos = p; g.haveRoot = true;
                twLiveStreamStats stats;
                twlive::mixStream(outs, 2, (std::size_t)B, p, g, ring, rd, st, stats);
                if (from < 0 || p < from) return;
                silent += stats.framesSilent;
                rec.insert(rec.end(), o0.begin(), o0.end());
                for (std::size_t i = 0; i < (std::size_t)B; ++i)
                    if (o0[i] < 0.49f) ++stayDark;
            }
            void advance(double dt)
            {
                t += dt;
                while (t >= (double)played) {
                    pull(played);
                    clock.stamp(played, played + B, 0);
                    played += B;
                }
            }
            void idle() { advance((double)played - t); }
        };

        struct Outcome {
            std::uint64_t repositions = 0, kept = 0, misses = 0, missFrames = 0, earlyChases = 0,
                          joins = 0, handBacks = 0, joinLate = 0, joinCancels = 0,
                          rechases = 0, fadeOuts = 0, fadeIns = 0, gapFrames = 0, catchUps = 0,
                          selfKept = 0;
            int           heavyResets = -1, stayResets = -1;
            std::int64_t  stayDark = 0;
            std::uint64_t silent = 0;
            std::int64_t  heavyGap = 0;          // frames below the full level (0.75 - 0.01)
            std::int64_t  heavyGapFrom = -1, heavyGapTo = -1;   // first / last such frame, from the republish
            std::int64_t  heavyBackBy = -1;      // the heavy track at full level again, from the republish
            float         maxStep = 0.0f;
            std::int64_t  pumpRendersWhileJoined = 0;
            std::vector<float> rec;
        };

        auto liveTrack = [&](const std::shared_ptr<twPluginSlotProcessor> &proc, const char *name,
                             std::uint32_t lag) {
            twLiveTrackPlan f;
            f.name     = name;
            f.channels = 2;
            f.inserts.push_back(proc);
            f.insertLin.push_back(lag);
            return f;
        };
        auto makePlan = [&](std::vector<twLiveTrackPlan> members) {
            auto plan = std::make_shared<twLivePlan>();
            plan->blockFrames = BLOCK;
            plan->sampleRate  = rate;
            plan->transport.playing = true;
            twLiveTrackPlan out;
            out.name     = "out";
            out.channels = 2;
            const int outIndex = (int)members.size();
            for (std::size_t i = 0; i < members.size(); ++i) {
                members[i].parent = outIndex;
                out.liveChildren.push_back((int)i);
                plan->tracks.push_back(std::move(members[i]));
            }
            plan->tracks.push_back(std::move(out));
            plan->outputTrack = outIndex;
            return plan;
        };

        // `mode`: 0 plain re-chase, 1 republish (same mapping) while it runs,
        // 2 seek while it runs, 3 the moved plan published WITHOUT a kept
        // reposition (a folder child's disarm publishes one so).
        auto run = [&](double speed, bool join, std::int64_t simFrames, int mode) {
            Outcome o;
            twEngineClock clock;
            twLiveMixRing ring;
            Sim sim(clock, ring, BLOCK);

            CountingGen **staySlot = new CountingGen *(nullptr);
            auto stay = std::make_shared<twPluginSlotProcessor>(
                env,
                [staySlot]() -> std::unique_ptr<twPlugin> {
                    CountingGen *g = new CountingGen();
                    *staySlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            stay->setChannelCount(2);
            CountingGen *stayGen = *staySlot;
            delete staySlot;
            stay->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            stay->setLiveOwned(true);

            LiveGraphPump *pumpp = nullptr;
            std::int64_t  *pumpRenders = &o.pumpRendersWhileJoined;
            HeavyGen **heavySlot = new HeavyGen *(nullptr);
            Sim *simp = &sim;
            LiveGraphPump **pumppp = &pumpp;
            auto heavy = std::make_shared<twPluginSlotProcessor>(
                env,
                [heavySlot, simp, speed, pumppp, pumpRenders]() -> std::unique_ptr<twPlugin> {
                    HeavyGen *g = new HeavyGen([simp, pumppp, pumpRenders](double dt) {
                        if (simp->inWorker) { simp->tw += dt; return; }
                        if (*pumppp && (*pumppp)->joinActiveForTest()) ++*pumpRenders;
                        simp->advance(dt);
                    }, speed > 0.0 ? speed : 1e12);
                    *heavySlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            heavy->setChannelCount(2);
            HeavyGen *heavyGen = *heavySlot;
            delete heavySlot;
            heavy->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 64, 2));
            heavy->setLiveOwned(true);

            std::vector<twLiveTrackPlan> m1, m2, m3;
            m1.push_back(liveTrack(stay, "stay", 0));
            m1.push_back(liveTrack(heavy, "heavy", 0));
            m2.push_back(liveTrack(stay, "stay", 0));
            m2.push_back(liveTrack(heavy, "heavy", 4800));
            m3.push_back(liveTrack(stay, "stay", 0));
            m3.push_back(liveTrack(heavy, "heavy", 4800));
            auto p1 = makePlan(std::move(m1));
            auto p2 = makePlan(std::move(m2));
            auto p3 = makePlan(std::move(m3));
            if (!p1->finalize() || !p2->finalize() || !p3->finalize()) return o;
            ring.reset(2, (std::uint32_t)BLOCK, p2->requiredRingDepth());
            LiveGraphPump pump(ring, clock);
            pump.setJoinStepForTest(join);
            pumpp = &pump;

            std::thread th([&] {
                const std::int64_t nf = 480000;
                int guard = 0;
                auto runWorker = [&] {
                    bool did = false;
                    while (sim.tw <= sim.t && guard < 4000000) {
                        sim.inWorker = true;
                        const int n = pump.stepJoinWorkerForTest(1);
                        sim.inWorker = false;
                        ++guard;
                        if (n == 0) { sim.tw = sim.t; break; }
                        did = true;
                    }
                    return did;
                };
                auto step = [&] {
                    ++guard;
                    if (pump.renderOneBlock()) { runWorker(); return; }
                    if (runWorker()) return;
                    sim.idle();
                    runWorker();
                };
                // The first plan's chase (a fresh pump, QBX-453 (2)) is
                // costed like any; its catch-up settles before the republish.
                sim.start(nf);
                pump.setPlan(p1);
                while (sim.played < nf + 6 * rate && guard < 4000000) step();
                const std::int64_t at = sim.played;
                sim.from = at;
                pump.resetStats();
                const int hr0 = heavyGen ? heavyGen->resets() : 0;
                const int sr0 = stayGen ? stayGen->resets() : 0;
                pump.setPlan(p2, /*keptReposition=*/mode != 3);
                bool did = false;
                while (sim.played < at + simFrames && guard < 4000000) {
                    if (!did && (mode == 1 || mode == 2) && pump.joinActiveForTest() &&
                        sim.played >= at + 4 * BLOCK) {
                        did = true;
                        if (mode == 1) pump.setPlan(p3);
                        else {
                            const std::int64_t to = sim.played + 2 * rate;
                            sim.played = to;
                            sim.t      = (double)( to - BLOCK );
                            if (sim.tw < sim.t) sim.tw = sim.t;
                            clock.stamp(to - BLOCK, to, 0);
                            pump.requestReposition();
                        }
                    }
                    step();
                }
                o.repositions  = pump.repositions();
                o.kept         = pump.keptRepositions();
                o.misses       = pump.chaseMisses();
                o.missFrames   = pump.chaseMissFrames();
                o.earlyChases  = pump.earlyChases();
                o.joins        = pump.joins();
                o.handBacks    = pump.joinHandBacks();
                o.joinLate     = pump.joinLate();
                o.joinCancels  = pump.joinCancels();
                o.rechases     = pump.rechases();
                o.fadeOuts     = pump.rechaseFadeOuts();
                o.fadeIns      = pump.rechaseFadeIns();
                o.gapFrames    = pump.rechaseGapFrames();
                o.catchUps     = pump.catchUps();
                o.selfKept     = pump.selfKeptRepositions();
                o.heavyResets  = heavyGen ? heavyGen->resets() - hr0 : -1;
                o.stayResets   = stayGen ? stayGen->resets() - sr0 : -1;
                o.stayDark     = sim.stayDark;
                o.silent       = sim.silent;
                o.rec          = sim.rec;
                for (std::size_t i = 0; i < sim.rec.size(); ++i) {
                    if (i > 0)
                        o.maxStep = std::max(o.maxStep, std::fabs(sim.rec[i] - sim.rec[i - 1]));
                    if (sim.rec[i] < 0.74f) {
                        ++o.heavyGap;
                        if (o.heavyGapFrom < 0) o.heavyGapFrom = (std::int64_t)i;
                        o.heavyGapTo = (std::int64_t)i;
                    }
                }
                o.heavyBackBy = o.heavyGapTo + 1;
            });
            th.join();
            pumpp = nullptr;
            return o;
        };
        auto show = [&](const char *tag, const Outcome &o) {
            printf("  %s: repositions=%llu kept=%llu earlyChases=%llu misses=%llu missFrames=%llu "
                   "joins=%llu handBacks=%llu joinLate=%llu joinCancels=%llu rechases=%llu "
                   "fadeOuts=%llu fadeIns=%llu gapFrames=%llu heavyResets=%d stayResets=%d "
                   "stayDark=%lld silent=%llu heavyGap=%lld [%lld, %lld] maxStep=%.4f "
                   "pumpRendersWhileJoined=%lld\n",
                   tag, (unsigned long long)o.repositions, (unsigned long long)o.kept,
                   (unsigned long long)o.earlyChases, (unsigned long long)o.misses,
                   (unsigned long long)o.missFrames, (unsigned long long)o.joins,
                   (unsigned long long)o.handBacks, (unsigned long long)o.joinLate,
                   (unsigned long long)o.joinCancels, (unsigned long long)o.rechases,
                   (unsigned long long)o.fadeOuts, (unsigned long long)o.fadeIns,
                   (unsigned long long)o.gapFrames, o.heavyResets, o.stayResets,
                   (long long)o.stayDark, (unsigned long long)o.silent, (long long)o.heavyGap,
                   (long long)o.heavyGapFrom, (long long)o.heavyGapTo, o.maxStep,
                   (long long)o.pumpRendersWhileJoined);
        };
        // QBX-460's bound: the chase on the worker, its catch-up to the pump
        // (a geometric series), the worker's margin, plus a few blocks.
        auto backBy = [&](double speed) {
            const double chase = (double)preRoll / speed;
            return (std::int64_t)( chase * speed / ( speed - 1.0 ) ) + 12 * (std::int64_t)BLOCK;
        };

        const double speeds[3] = { 20.0, 27.0, 4.0 };
        for (double sp : speeds) {
            char tag[64];
            snprintf(tag, sizeof tag, "speed %g, join OFF (main)", sp);
            const Outcome off = run(sp, false, 4 * rate, 0);
            show(tag, off);
            snprintf(tag, sizeof tag, "speed %g, join ON", sp);
            const Outcome on = run(sp, true, 4 * rate, 0);
            show(tag, on);
            CHECK(on.stayDark == 0 && on.misses == 0 && on.silent == 0,
                  "QBX-482: the staying light track is NEVER interrupted by another staying "
                  "track's heavy re-chase (no dark frame, no chase miss, the RT never silent)");
            CHECK(on.rechases == 1 && on.earlyChases == 0 && on.handBacks == 1 && on.joinLate == 0 &&
                      on.joinCancels == 0 && on.joins == 0,
                  "QBX-482: the re-chase is ONE job on the join worker, handed back on time; the "
                  "pump chases nothing early and no arrival is counted");
            CHECK(on.heavyResets == 1 && on.stayResets == 0 && on.repositions == 1 && on.kept == 1,
                  "QBX-482: the heavy generator is chased once (on the worker), the light one "
                  "never; one kept reposition");
            CHECK(on.heavyGap > 0 && on.heavyGap == on.heavyGapTo - on.heavyGapFrom + 1 &&
                      on.heavyGap <= backBy(sp),
                  "QBX-482: the heavy track's gap is ONE run, BOUNDED (the chase on the worker, "
                  "its catch-up, the margin)");
            CHECK(on.fadeOuts == 1 && on.fadeIns == 1 && on.maxStep < 0.01f,
                  "QBX-482: it FADES out at the republish and back in (largest step < 0.01; a cut "
                  "steps 0.25)");
            CHECK(on.pumpRendersWhileJoined == 0,
                  "QBX-482: the pump renders the re-chased generator on NO block while the worker "
                  "holds it (never two renderers)");
            CHECK(off.misses == 1 && off.stayDark > 0,
                  "QBX-482: (main's path) the early chase on the pump darkens the whole lane, one "
                  "counted chase miss");
        }
        // (L) a light re-chase: bit-identical to the join off.
        {
            const Outcome off = run(0.0, false, 2 * rate, 0);
            const Outcome on  = run(0.0, true, 2 * rate, 0);
            show("(L) light, join OFF", off);
            show("(L) light, join ON", on);
            std::int64_t differ = 0;
            const std::size_t n = std::min(off.rec.size(), on.rec.size());
            for (std::size_t i = 0; i < n; ++i)
                if (off.rec[i] != on.rec[i]) ++differ;
            printf("  (L) frames compared %zu, differ %lld\n", n, (long long)differ);
            CHECK(n > 0 && differ == 0 && on.rechases == 1 && on.fadeOuts == 0 && on.fadeIns == 0 &&
                      on.heavyGap == 0,
                  "QBX-482 (L): a light re-chase - the pump waits at `want` for the worker - is "
                  "BIT-IDENTICAL to the pump's own, with no fade and no gap");
        }
        // (R) a republish with the same mapping while the re-chase runs.
        {
            const Outcome r = run(20.0, true, 4 * rate, 1);
            show("(R) speed 20, republish while re-chasing", r);
            CHECK(r.rechases == 1 && r.handBacks == 1 && r.joinCancels == 0 && r.stayDark == 0 &&
                      r.misses == 0 && r.heavyResets == 1 && r.pumpRendersWhileJoined == 0 &&
                      r.heavyGap <= backBy(20.0) && r.maxStep < 0.01f,
                  "QBX-482 (R): a republish of the same mapping keeps the re-chase; one hand-back, "
                  "one chase, the staying track never dark");
        }
        // (U) the moved plan published without a kept reposition: the
        // adoption asks for one itself, so the re-chase still goes to the
        // worker (CI's `live_heavy_rechase` disarm: the generator chased in
        // its own block on the pump, the whole lane dark 34816 frames).
        {
            const Outcome u = run(20.0, true, 4 * rate, 3);
            show("(U) speed 20, published without a kept reposition", u);
            printf("  (U) selfKeptRepositions=%llu\n", (unsigned long long)u.selfKept);
            CHECK(u.selfKept == 1 && u.kept == 1 && u.rechases == 1 && u.handBacks == 1 &&
                      u.stayDark == 0 && u.misses == 0 && u.silent == 0 &&
                      u.pumpRendersWhileJoined == 0 && u.maxStep < 0.01f,
                  "QBX-482 (U): a plan that moves a staying generator's mapping is a kept "
                  "reposition however it was published; the re-chase is the worker's");
        }
        // (S) a seek while the re-chase runs.
        {
            const Outcome s = run(20.0, true, 4 * rate, 2);
            show("(S) speed 20, seek while re-chasing", s);
            const bool backAtEnd = !s.rec.empty() && s.rec.back() > 0.74f;
            CHECK(s.rechases == 1 && s.joinCancels == 1 && s.handBacks == 0 && backAtEnd &&
                      s.pumpRendersWhileJoined == 0,
                  "QBX-482 (S): a seek cancels the re-chase, the generator comes back to the pump "
                  "and the heavy track sounds after it");
        }
    }

    // ==================================================================
    // QBX-486 (playback inv. 35), QBX-488 (inv. 36): A DISARM OF A TRACK
    // THE JOIN WORKER STILL RENDERS PART OF, WHILE THE JOB RUNS - the
    // generator it re-chases (inv. 33), or the arriving track itself
    // (inv. 29).
    //
    // QBX-488 (the author's `disarm-mid-rechase-hands-join-buffer-to-tail`):
    // the job is NOT cancelled. The adoption gives the departing part to the
    // tail, which is handed off at once (no deferral) and plays the job's
    // buffer for it up to the job's frontier, where the join hands the
    // processor to the tail - which renders on from there, continuing the
    // job's run: no second chase, never two renderers.
    //
    // THE FIXTURE is QBX-482's (QBX-453's virtual clock), with three virtual
    // threads: the pump, its join worker and its tail worker, each worker on
    // a virtual clock of its own that may not run ahead of the device. Stay
    // (CountingGen, 0.5) stays; Dep (HeavyGen at 20x, 0.25) is re-chased (its
    // lag 0 -> 4800, a folder instrument's when an arm moves D); New (0.25 on
    // the RIGHT channel only) ARRIVES in the same republish (the latent arm
    // that moved D), so the join's job renders New first and Dep's re-chase
    // after it in each of its blocks. The disarm is made from INSIDE New's
    // render on the join worker - the pump's thread running while the worker
    // is in the middle of a block, before it renders Dep there (S6 of
    // QBX-482). LEFT is Stay + Dep; RIGHT adds New.
    //   (1) Dep disarmed inside the job's first block (Dep not chased yet);
    //   (3) inside its third (Dep chased, catching up);
    //   (B) between two blocks of the job (the worker idle);
    //   (S) inside the first block, with a seek made at the same wake
    //       (inv. 34: the seek ends the job; the restart re-chases);
    //   (N) NEW disarmed inside the first block: the arriving track departs
    //       while it arrives - the tail plays the job's root buffer for it;
    //   (L) New LEAVES the plan without a tail (a child of a member that
    //       stays): dropped from the job, which goes on with Dep's re-chase;
    //   (P) the product's two passes (QBX-486's qxa): New leaves and D moves
    //       back (Dep's lag 4800 -> 0: the job is RETARGETED, the worker
    //       renders Dep's material forward by 4800, no second chase), and
    //       the next wake's plan disarms Dep with a tail.
    // Each: the disarm's adoption never waits for the worker's lock (the
    // wake runs on a real second thread, given 2 s: D1); the job is never
    // cancelled (but by (S)'s seek), the tail never deferred; NEVER TWO
    // RENDERERS - the tail renders a job's processor only after the join
    // handed it over, the join never after that, the pump never after the
    // disarm; each processor is chased ONCE (the job's) - (S): once more at
    // the seek; the departing track's gap (its re-chase's) is within the
    // join's bound (QBX-482's backBy: chase + catch-up + 12 blocks), it comes
    // back faded and never leaves again until the end; Stay never goes
    // without, no chase miss, nothing doubled, no step above 0.01.
    // ==================================================================
    {
        printf("\n=== QBX-486/488: a disarm while the join worker renders part of the departing track ===\n");

        const length_t BLOCK = 1024;
        const int      rate  = (int)env.getSRate();
        const std::int64_t preRoll = (std::int64_t)rate * twPluginSlotProcessor::kMaxPreRollSeconds;

        enum Who { kNone = 0, kPump = 1, kJoin = 2, kTail = 3 };
        // Which virtual thread is rendering, per REAL thread: the disarm's
        // wake runs on a thread of its own (below), beside the worker's.
        static thread_local int who486 = kNone;

        struct Sim {
            twEngineClock &clock;
            twLiveMixRing &ring;
            length_t       B;
            double         t  = 0.0;   // the device
            double         tj = 0.0;   // the join worker
            double         tt = 0.0;   // the tail worker
            std::int64_t   played = 0;
            std::int64_t   from   = -1;
            twLiveMixReader rd;
            twLiveMixState  st;
            std::vector<float> o0, o1;
            std::vector<float> rec0, rec1;
            Sim(twEngineClock &c, twLiveMixRing &r, length_t b)
                : clock(c), ring(r), B(b), o0((std::size_t)b), o1((std::size_t)b) {}
            void start(std::int64_t nf)
            {
                played = nf;
                t      = (double)( nf - B );
                tj = tt = t;
                clock.stamp(nf - B, nf, 0);
            }
            void pull(std::int64_t p)
            {
                std::fill(o0.begin(), o0.end(), 0.0f);
                std::fill(o1.begin(), o1.end(), 0.0f);
                float *outs[2] = { o0.data(), o1.data() };
                twLiveMixGate g; g.wantPos = p; g.haveRoot = true;
                twLiveStreamStats stats;
                twlive::mixStream(outs, 2, (std::size_t)B, p, g, ring, rd, st, stats);
                if (from < 0 || p < from) return;
                rec0.insert(rec0.end(), o0.begin(), o0.end());
                rec1.insert(rec1.end(), o1.begin(), o1.end());
            }
            void advance(double dt)
            {
                t += dt;
                while (t >= (double)played) {
                    pull(played);
                    clock.stamp(played, played + B, 0);
                    played += B;
                }
            }
            void idle() { advance((double)played - t); }
            void charge(double dt)
            {
                if (who486 == kJoin) tj += dt;
                else if (who486 == kTail) tt += dt;
                else advance(dt);
            }
        };

        // Who renders a processor, in order. QBX-488: `tailWhileJoined` - the
        // tail rendered it while the join still held it (the tail had not
        // been handed it over: two renderers).
        struct DepLog {
            std::int64_t tailRenders = 0, joinAfterTail = 0, tailWhileJoined = 0,
                         pumpAfterDisarm = 0, tailResets = 0, joinResets = 0;
            bool         tailSeen = false, disarmed = false;
            const twLiveTail *tail = nullptr;
            void onReset()
            {
                if (who486 == kTail) ++tailResets;
                if (who486 == kJoin) ++joinResets;
            }
            void onRender()
            {
                if (who486 == kTail) {
                    ++tailRenders;
                    tailSeen = true;
                    if (tail && tail->joinHeld()) ++tailWhileJoined;
                } else if (who486 == kJoin) {
                    if (tailSeen) ++joinAfterTail;
                } else if (who486 == kPump && disarmed && !LiveGraphPump::inTailRestartForTest()) {
                    ++pumpAfterDisarm;
                }
            }
        };
        struct DepGen : HeavyGen {
            Sim *sim = nullptr; DepLog *log = nullptr; LiveGraphPump **pump = nullptr;
            // QBX-490: a MATERIAL TAG - 1e-5 x (material position % 500) on
            // top of the note's level, so which material plays where can be
            // read back from the output (the grow modes only).
            bool tag = false;
            DepGen(std::function<void(double)> c, double sp) : HeavyGen(std::move(c), sp) {}
            void reset() override
            {
                if (sim && log) log->onReset();
                HeavyGen::reset();
            }
            using HeavyGen::process;
            void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                         const audio::twEventList &ev, audio::twEventOut &eo,
                         const audio::twProcessContext &ctx) override
            {
                if (sim && log) log->onRender();
                HeavyGen::process(in, ob, n, ev, eo, ctx);
                float *const *out = ob ? ob[0] : nullptr;
                if (tag && out && ctx.has(audio::twCtxPosition))
                    for (int c = 0; c < 2; ++c)
                        if (out[c])
                            for (std::uint32_t i = 0; i < n; ++i)
                                if (out[c][i] > 0.1f)
                                    out[c][i] += 1e-5f * (float)( ( ( ctx.position + (std::int64_t)i ) % 500 + 500 ) % 500 );
            }
        };
        // The arriving generator: 0.25 on the right channel only, and the
        // hook the disarm is made from.
        struct NewGen : CountingGen {
            std::function<void()> hook;
            DepLog *log = nullptr;
            // QBX-492: New's material tag (as DepGen's), the arrival modes.
            bool tag = false;
            void reset() override
            {
                if (log) log->onReset();
                CountingGen::reset();
            }
            using CountingGen::process;
            void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                         const audio::twEventList &ev, audio::twEventOut &eo,
                         const audio::twProcessContext &ctx) override
            {
                if (hook) hook();
                if (log) log->onRender();
                CountingGen::process(in, ob, n, ev, eo, ctx);
                float *const *out = ob ? ob[0] : nullptr;
                if (out) {
                    if (out[0]) std::fill(out[0], out[0] + n, 0.0f);
                    if (out[1]) for (std::uint32_t i = 0; i < n; ++i) out[1][i] *= 0.5f;
                    if (tag && out[1] && ctx.has(audio::twCtxPosition))
                        for (std::uint32_t i = 0; i < n; ++i)
                            if (out[1][i] > 0.1f)
                                out[1][i] += 1e-5f * (float)( ( ( ctx.position + (std::int64_t)i ) % 500 + 500 ) % 500 );
                }
            }
        };

        struct Outcome {
            std::uint64_t rechases = 0, joinCancels = 0, handBacks = 0, deferrals = 0,
                          handoffs = 0, tailCancels = 0, tailRestarts = 0, pumpRestarts = 0,
                          restartFadeIns = 0, misses = 0;
            int           hookDeferrals = -1, hookState = -1, depResetsTotal = 0;
            bool          pumpBlocked = false;   // the disarm's wake waited for the worker's lock
            DepLog        dep, nw;
            std::uint64_t joinDrops = 0;
            int           nwResetsTotal = 0;
            // QBX-488: the departing track's frames below its level after the
            // disarm (LEFT: Dep; RIGHT - LEFT: New), as one run [from, to].
            std::int64_t  depLow = 0, depLowFrom = -1, depLowTo = -1;
            std::int64_t  nwLow = 0, nwLowFrom = -1, nwLowTo = -1, nwAfter = 0;
            bool          depAtEnd = false, nwAtEnd = false;
            std::int64_t  lowEnd = 0;
            float         maxStep1 = 0.0f;
            std::int64_t  disarmAt = -1, handoffAt = -1;   // from `from`
            std::int64_t  stayDark = 0, doubled = 0, depBackAt = -1, depGapAfter = 0;
            float         maxStep = 0.0f, maxStepAt = 0.0f;
            std::int64_t  maxStepIdx = -1;
            std::vector<float> rec0;
            // QBX-488: the tail's part of the job.
            std::uint64_t tJoinHandOvers = 0, tJoinLate = 0, tJoinGap = 0, tJoinWaits = 0,
                          tJoinSilent = 0, tailJoins = 0, joinRetargets = 0;
            // QBX-537: the lane's miss account and the tail's join-part late frames.
            std::uint64_t capMiss = 0, resMiss = 0, lateEvents = 0, tJoinLateFrames = 0;
            std::uint64_t pJoinSound = 0, pRechaseGap = 0;
            std::int64_t  marginFrames = 0;   // the join member's deadline past its `want`
            int           tailState = -1;
            std::int64_t  tailWritten = 0;
            // QBX-490: the grow modes. The departing/staying generator's frames
            // below level from the job's start (one run [from, to]); the
            // material tag read back after the job (offset = (pos - material)
            // mod 500 per frame: 4800 -> 300, 9600 -> 100), counted per offset
            // from the first frame at level on; tagAt100 counts the GROWN
            // lag's offset (9600 -> 100, (GC)'s 14400 -> 400).
            std::int64_t  allLow = 0, allLowFrom = -1, allLowTo = -1;
            std::int64_t  tagAt300 = 0, tagAt100 = 0, tagOther = 0, tagFirstOther = -1;
            std::int64_t  tag100From = -1, tag300AfterGrow = 0;
            std::uint64_t joinHandBacksPump = 0, joinLate = 0, joinWorkerBlocks = 0;
            std::uint64_t joinGrows = 0, joinReopens = 0, joinReopenSilent = 0, regrows = 0,
                          heldFrames = 0, missingFrames = 0;
            // QBX-492: the arrival modes. New's frames below level from the
            // job's start (runs, the first one's [from, to], frames below
            // level after it), and New's material tag after the arrival
            // (offset 0: lag 0; nTagNew: the grown lag's offset).
            std::uint64_t joinArrivalMoves = 0;
            std::int64_t  nAllLow = 0, nAllLowFrom = -1, nAllLowTo = -1, nLowRuns = 0;
            std::int64_t  nTagOld = 0, nTagNew = 0, nTagOther = 0, nTagNewFrom = -1, nTagOldAfterNew = 0;
            // QBX-511 (NC): the disarm came with the job Complete and active.
            bool          ncCompleteAtDisarm = false;
            // ... and New's alignment line in the disarm's plan at the end
            // (the tail renders New through it): its delay and the first
            // frame its tap read real history (0: carried, no hole).
            std::int64_t  ncDelay = -1, ncValidFrom = -1;
        };

        // `mode`: 1 / 3 the disarm inside the job's first / third block, 0
        // between blocks (B), 4 inside the first block with a seek (S);
        // QBX-488: 5 New disarmed inside the first block (N), 6 New leaves
        // without a tail (L), 7 the two passes (P).
        // QBX-490: 9 (G) Dep's lag GROWS 4800 -> 9600 ((GC): 14400) inside a block after its
        // chase (another member's latent arm), Dep staying; 10 (GD) the same
        // grow, then Dep departs with a tail; 11 (GC) the grow once the pump
        // plays the finished job's buffer; 12 (R) Dep departs in a plan whose
        // tail is already HANDED OFF (Stay's: Running, or Complete - Stay costs
        // the tail worker nothing, so it renders its cap at once); 13 (C2) mode 8
        // with a crossfade three blocks long (the pump's fade-in is still
        // ramping when the tail takes Dep over). QBX-511: 17 (NC) the
        // ARRIVING New disarmed once its job is Complete, before the
        // hand-back (the adoption's prev is the job's own plan).
        auto run = [&](int mode, std::int64_t simFrames) {
            Outcome o;
            twEngineClock clock;
            twLiveMixRing ring;
            Sim sim(clock, ring, BLOCK);
            LiveGraphPump *pumpp = nullptr;
            LiveGraphPump **pumppp = &pumpp;
            Sim *simp = &sim;

            auto stay = std::make_shared<twPluginSlotProcessor>(
                env, []() -> std::unique_ptr<twPlugin> { return std::unique_ptr<twPlugin>(new CountingGen()); },
                twPluginIoLayout{ 0, 2 });
            stay->setChannelCount(2);
            stay->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            stay->setLiveOwned(true);

            DepGen **depSlot = new DepGen *(nullptr);
            DepLog *logp = &o.dep;
            auto dep = std::make_shared<twPluginSlotProcessor>(
                env,
                [depSlot, simp, logp, pumppp, mode]() -> std::unique_ptr<twPlugin> {
                    DepGen *g = new DepGen([simp](double dt) { simp->charge(dt); },
                                           mode == 14 ? 1e6 : 20.0);
                    g->sim = simp; g->log = logp; g->pump = pumppp;
                    *depSlot = g;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            dep->setChannelCount(2);
            DepGen *depGen = *depSlot;
            delete depSlot;
            if (depGen && ( ( mode >= 9 && mode <= 11 ) || mode == 14 )) depGen->tag = true;
            dep->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 64, 2));
            dep->setLiveOwned(true);

            NewGen **newSlot = new NewGen *(nullptr);
            auto nw = std::make_shared<twPluginSlotProcessor>(
                env,
                [newSlot, nwLog = &o.nw]() -> std::unique_ptr<twPlugin> {
                    NewGen *g = new NewGen(); *newSlot = g; g->log = nwLog;
                    return std::unique_ptr<twPlugin>(g);
                },
                twPluginIoLayout{ 0, 2 });
            nw->setChannelCount(2);
            NewGen *newGen = *newSlot;
            delete newSlot;
            if (newGen && ( mode == 15 || mode == 16 )) newGen->tag = true;
            nw->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 67, 3));
            nw->setLiveOwned(true);

            auto liveTrack = [&](const std::shared_ptr<twPluginSlotProcessor> &proc, const char *name,
                                 std::uint32_t lag) {
                twLiveTrackPlan f;
                f.name     = name;
                f.channels = 2;
                f.inserts.push_back(proc);
                f.insertLin.push_back(lag);
                return f;
            };
            // Dep is track 1 in every plan; New (when there) track 2.
            auto makePlan = [&](std::uint32_t depLag, bool withNew, int tail, int tail2 = -1,
                                std::uint32_t newLag = 0) {
                auto plan = std::make_shared<twLivePlan>();
                plan->blockFrames = BLOCK;
                if (mode == 13) plan->fadeFrames = 3 * (std::uint32_t)BLOCK;
                plan->sampleRate  = rate;
                plan->transport.playing = true;
                plan->tracks.push_back(liveTrack(stay, "stay", 0));
                plan->tracks.push_back(liveTrack(dep, "dep", depLag));
                if (withNew) plan->tracks.push_back(liveTrack(nw, "new", newLag));
                twLiveTrackPlan out;
                out.name     = "out";
                out.channels = 2;
                const int outIndex = (int)plan->tracks.size();
                for (int i = 0; i < outIndex; ++i) {
                    plan->tracks[(std::size_t)i].parent = outIndex;
                    out.liveChildren.push_back(i);
                }
                plan->tracks.push_back(std::move(out));
                plan->outputTrack = outIndex;
                // QBX-511 (NC): keyed tracks, as the product's are, so each
                // keeps its always-on alignment line (shell inv. 98 item 4)
                // and New is aligned by 2400 (the sweep's Heavy), so its
                // line holds history the job wrote.
                if (mode == 17) {
                    for (std::size_t i = 0; i < plan->tracks.size(); ++i)
                        plan->tracks[i].key = 5110 + (std::uint64_t)i;
                    if (withNew) plan->tracks[2].alignDelay = 2400;
                }
                if (tail >= 0) {
                    plan->fluxTracks = { tail };
                    plan->fluxTag    = 7;
                    plan->tailTracks = { tail };
                    if (tail2 >= 0) {
                        plan->fluxTracks.push_back(tail2);
                        plan->tailTracks.push_back(tail2);
                    }
                }
                return plan;
            };
            auto p1 = makePlan(0, false, -1);
            auto p2 = makePlan(4800, true, -1);
            // The disarm's plans, by mode: Dep departs (p3); New departs
            // (p3n); New leaves (p6); New leaves and D moves back, then Dep
            // departs (p7a, p7b).
            auto p3  = makePlan(4800, true, 1);
            auto p3n = makePlan(4800, true, 2);
            auto p6  = makePlan(4800, false, -1);
            auto p7a = makePlan(0, false, -1);
            auto p7b = makePlan(0, false, 1);
            // QBX-490: Dep's lag grows (p9); then Dep departs at it (p10); Stay
            // departs (p12a), then Dep too, under the same - running - tail.
            // (GC) grows by MORE than the job's buffer holds (9600 > 8192):
            // the worker must not run ahead of what the pump has read while
            // the generator plays its history.
            const std::uint32_t growLag = mode == 11 ? 14400u : 9600u;
            auto p9   = makePlan(growLag, true, -1);
            auto p10  = makePlan(growLag, true, 1);
            auto p12a = makePlan(4800, true, 0);
            auto p12b = makePlan(4800, true, 0, 1);
            // QBX-492: the ARRIVING New's lag grows (another member's latent
            // arm below an arriving folder): 0 -> 4800, (AC) 0 -> 9600.
            const std::uint32_t newGrow = mode == 16 ? 9600u : 4800u;
            auto p15  = makePlan(4800, true, -1, -1, newGrow);
            if (!p1->finalize() || !p2->finalize(p1.get()) || !p3->finalize(p2.get()) ||
                !p3n->finalize(p2.get()) || !p6->finalize(p2.get()) || !p7a->finalize(p2.get()) ||
                !p7b->finalize(p7a.get()) || !p9->finalize(p2.get()) || !p10->finalize(p9.get()) ||
                !p12a->finalize(p2.get()) || !p12b->finalize(p12a.get()) ||
                !p15->finalize(p2.get()))
                return o;
            auto tail = std::make_shared<twLiveTail>(2, (length_t)rate * 4, 120, false, (length_t)rate);
            p3->tail = tail;
            p3n->tail = tail;
            p7b->tail = tail;
            p10->tail  = tail;
            p12a->tail = tail;
            p12b->tail = tail;
            o.dep.tail = tail.get();
            o.nw.tail  = tail.get();
            std::vector<std::shared_ptr<twLivePlan> > disarmPlans;
            if (mode == 5 || mode == 17) disarmPlans = { p3n };
            else if (mode == 6) disarmPlans = { p6 };
            else if (mode == 7) disarmPlans = { p7a, p7b };
            else if (mode == 9 || mode == 11 || mode == 14) disarmPlans = { p9 };
            else if (mode == 10) disarmPlans = { p9, p10 };
            else if (mode == 12) disarmPlans = { p12b };
            else if (mode == 15 || mode == 16) disarmPlans = { p15 };
            else                disarmPlans = { p3 };
            DepLog &departing = ( mode == 5 || mode == 17 ) ? o.nw : o.dep;
            ring.reset(2, (std::uint32_t)BLOCK, p2->requiredRingDepth());
            LiveGraphPump pump(ring, clock);
            pump.setJoinStepForTest(true);
            pumpp = &pump;

            std::thread th([&] {
                const std::int64_t nf = 480000;
                int guard = 0;
                std::thread wakeThread;   // the disarm's wake (below)
                auto runJoin = [&] {
                    bool did = false;
                    while (sim.tj <= sim.t && guard < 4000000) {
                        const int was = who486;
                        who486 = kJoin;
                        const int n = pump.stepJoinWorkerForTest(1);
                        who486 = was;
                        if (wakeThread.joinable()) wakeThread.join();   // a blocked wake
                        ++guard;
                        if (n == 0) { sim.tj = sim.t; break; }
                        did = true;
                    }
                    return did;
                };
                auto runTail = [&] {
                    bool did = false;
                    while (sim.tt <= sim.t && guard < 4000000) {
                        const int was = who486;
                        who486 = kTail;
                        const int n = pump.stepTailWorkerForTest(1);
                        who486 = was;
                        ++guard;
                        if (n == 0) { sim.tt = sim.t; break; }
                        did = true;
                    }
                    return did;
                };
                auto runWorkers = [&] { const bool a = runJoin(); const bool b = runTail(); return a || b; };
                auto pumpOnce = [&] {
                    const int was = who486;
                    who486 = kPump;
                    const bool r = pump.renderOneBlock();
                    who486 = was;
                    return r;
                };
                auto step = [&] {
                    ++guard;
                    if (pumpOnce()) { runWorkers(); return; }
                    if (runWorkers()) return;
                    sim.idle();
                    runWorkers();
                };
                // THE DISARM (and with (S) the seek), made where `mode` says.
                bool disarmed = false;
                auto disarm = [&](bool nested) {
                    disarmed      = true;
                    if (mode != 6 && mode != 9 && mode != 11 && mode != 14 && mode != 15 && mode != 16)
                        departing.disarmed = true;
                    o.disarmAt    = sim.played - sim.from;
                    if (mode == 4) {
                        const std::int64_t to = sim.played + 2 * rate;
                        sim.played = to;
                        sim.t      = (double)( to - BLOCK );
                        if (sim.tj < sim.t) sim.tj = sim.t;
                        if (sim.tt < sim.t) sim.tt = sim.t;
                        clock.stamp(to - BLOCK, to, 0);
                        pump.requestReposition();
                    }
                    if (!nested) { pump.setPlan(disarmPlans.front()); return; }
                    for (std::size_t pi = 0; pi < disarmPlans.size(); ++pi) {
                    pump.setPlan(disarmPlans[pi]);
                    // The PUMP'S THREAD runs while the worker is inside its
                    // block - a real second thread, since the worker holds
                    // the lock of the processor it is rendering (New's) and a
                    // pump that takes it waits for the worker's whole render
                    // (a heavy instrument's chase and pre-roll): one wake,
                    // the adoption and the tail decision, given 2 s. Then the
                    // tail worker gets its chance, still inside the block.
                    std::atomic<bool> woke{ false };
                    wakeThread = std::thread([&] {
                        who486 = kPump;
                        pump.renderOneBlock();
                        woke.store(true);
                    });
                    for (int ms = 0; ms < 2000 && !woke.load(); ++ms)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    if (!woke.load()) {
                        // Blocked on the worker's lock: the rest of the wake
                        // runs once this block lets go of it.
                        o.pumpBlocked = true;
                        return;
                    }
                    wakeThread.join();
                    }
                    o.hookDeferrals = (int)pump.tailDeferrals();
                    o.hookState     = (int)tail->state();
                    const int was = who486;
                    who486 = kTail;
                    pump.stepTailWorkerForTest(4);
                    who486 = was;
                };
                // New is rendered before Dep in each of the job's blocks: (1)
                // and (S) disarm in the first (Dep not chased yet), (3) in
                // the first block after Dep's chase on the worker.
                newGen->hook = [&] {
                    // QBX-492 (A): inside a worker block once New and Dep
                    // were both chased on it.
                    if (mode == 15 && !disarmed && who486 == kJoin && o.nw.joinResets > 0 &&
                        o.dep.joinResets > 0) {
                        disarm(true);
                        return;
                    }
                    if (disarmed || who486 != kJoin || mode == 0 || mode == 8 || mode >= 11) return;
                    if ((mode == 3 || mode == 9 || mode == 10) && o.dep.joinResets == 0) return;
                    disarm(true);
                };

                sim.start(nf);
                pump.setPlan(p1);
                while (sim.played < nf + 6 * rate && guard < 4000000) step();
                const std::int64_t at = sim.played;
                sim.from = at;
                pump.resetStats();
                const int dr0 = depGen ? depGen->resets() : 0;
                const int nr0 = newGen ? newGen->resets() : 0;
                pump.setPlan(p2, /*keptReposition=*/true);
                while (sim.played < at + simFrames && guard < 4000000) {
                    // (C): once the pump plays the finished job's buffer.
                    if (!disarmed && ( mode == 8 || mode == 11 || mode == 13 || mode == 16 ) &&
                        pump.joinActiveForTest() && pump.rechaseFadeIns() > 0)
                        disarm(false);
                    // (GL): a light re-chase is heard at `want` itself (no
                    // fade): once the pump has played two blocks of it.
                    if (!disarmed && mode == 14 && pump.joinActiveForTest() &&
                        sim.played >= at + 2 * BLOCK)
                        disarm(false);
                    // (R): Stay departs first (its tail handed off), then Dep
                    // departs under the same tail.
                    if (mode == 12 && !disarmed && pump.joinActiveForTest() &&
                        sim.played >= at + 2 * BLOCK && tail->state() == twLiveTail::State::Pending &&
                        o.handoffAt < 0 && !pump.plan().get()->tail)
                        pump.setPlan(p12a);
                    if (mode == 12 && !disarmed && pump.joinActiveForTest() && o.handoffAt >= 0 &&
                        tail->state() != twLiveTail::State::Pending)
                        disarm(false);
                    if (!disarmed && mode == 0 && pump.joinActiveForTest() &&
                        sim.played >= at + 4 * BLOCK)
                        disarm(false);
                    // QBX-511 (NC): the job Complete, not handed back yet.
                    if (!disarmed && mode == 17 && pump.joinActiveForTest() &&
                        pump.joinStateForTest() == 2) {
                        o.ncCompleteAtDisarm = true;
                        disarm(false);
                    }
                    step();
                    if (o.handoffAt < 0 && tail->state() != twLiveTail::State::Pending)
                        o.handoffAt = tail->startPos() - at;
                }
                o.rechases       = pump.rechases();
                o.joinCancels    = pump.joinCancels();
                o.handBacks      = pump.joinHandBacks();
                o.deferrals      = pump.tailDeferrals();
                o.handoffs       = pump.tailHandoffs();
                o.tailCancels    = pump.tailCancels();
                o.tailRestarts   = pump.tailRestarts();
                o.pumpRestarts   = pump.tailPumpRestarts();
                o.restartFadeIns = pump.tailRestartFadeIns();
                o.misses         = pump.chaseMisses();
                o.depResetsTotal = depGen ? depGen->resets() - dr0 : -1;
                o.nwResetsTotal  = newGen ? newGen->resets() - nr0 : -1;
                o.joinDrops      = pump.joinDrops();
                o.rec0           = sim.rec0;
                o.tJoinHandOvers = tail->joinHandOvers();
                o.tJoinLate      = tail->joinLateHandOvers();
                o.tJoinGap       = tail->joinGapFrames();
                o.tJoinWaits     = tail->joinWaits();
                o.tJoinSilent    = tail->joinSilentBlocks();
                o.capMiss        = pump.jobCapacityMissFrames();
                o.resMiss        = pump.jobResourceMissFrames();
                o.lateEvents     = pump.jobLateEvents();
                o.tJoinLateFrames = tail->joinLateFrames();
                o.pJoinSound     = pump.joinSoundFrames();
                o.pRechaseGap    = pump.rechaseGapFrames();
                o.marginFrames   = ( 3 + ( (std::int64_t)p1->fadeFrames + BLOCK - 1 ) / BLOCK ) * BLOCK;
                o.tailJoins      = pump.tailJoins();
                o.joinRetargets  = pump.joinRetargets();
                o.tailState      = (int)tail->state();
                o.tailWritten    = (std::int64_t)tail->written();
                if (mode == 17)
                    if (const twLivePlan::DelayLine *nl = p3n->findDelayLine(2, -1)) {
                        o.ncDelay     = (std::int64_t)nl->delay;
                        o.ncValidFrom = (std::int64_t)nl->validFrom;
                    }
                const std::int64_t dA = o.disarmAt;
                // The departing track's window: up to two blocks before its
                // tail's end (the tail's 4 s cap; the freeze path, which this
                // fixture has not, takes it on from there).
                std::int64_t lowEnd = (std::int64_t)std::min(sim.rec0.size(), sim.rec1.size());
                if (mode != 6 && tail->state() != twLiveTail::State::Pending)
                    lowEnd = std::min<std::int64_t>(lowEnd, tail->startPos() - at +
                                                                (std::int64_t)tail->written() -
                                                                2 * (std::int64_t)BLOCK);
                o.lowEnd = lowEnd;
                for (std::size_t i = 0; i < sim.rec0.size() && i < sim.rec1.size(); ++i) {
                    const float v = sim.rec0[i];
                    const float nv = sim.rec1[i] - v;   // New
                    if (v < 0.49f) ++o.stayDark;
                    if (v > 0.76f || sim.rec1[i] > 1.01f) ++o.doubled;
                    if (i > 0) {
                        const float s = std::fabs(v - sim.rec0[i - 1]);
                        if (s > o.maxStep) { o.maxStep = s; o.maxStepIdx = (std::int64_t)i; o.maxStepAt = v; }
                        o.maxStep1 = std::max(o.maxStep1, std::fabs(sim.rec1[i] - sim.rec1[i - 1]));
                    }
                    if (dA >= 0 && (std::int64_t)i >= dA && (std::int64_t)i < lowEnd) {
                        if (v > 0.74f) { if (o.depBackAt < 0) o.depBackAt = (std::int64_t)i - dA; }
                        else if (o.depBackAt >= 0) ++o.depGapAfter;
                        if (v < 0.74f) {
                            ++o.depLow;
                            if (o.depLowFrom < 0) o.depLowFrom = (std::int64_t)i;
                            o.depLowTo = (std::int64_t)i;
                        }
                        if (nv < 0.24f) {
                            ++o.nwLow;
                            if (o.nwLowFrom < 0) o.nwLowFrom = (std::int64_t)i;
                            o.nwLowTo = (std::int64_t)i;
                        }
                        if (nv > 0.01f) ++o.nwAfter;
                    }
                }
                if (lowEnd > 0) {
                    const std::size_t e = (std::size_t)( lowEnd - 1 );
                    o.depAtEnd = sim.rec0[e] > 0.74f;
                    o.nwAtEnd  = sim.rec1[e] - sim.rec0[e] > 0.24f;
                }
                // QBX-490: Dep from the job's start (mode 9 / 11: it stays).
                o.joinHandBacksPump = pump.joinHandBacks();
                o.joinLate          = pump.joinLate();
                o.joinGrows         = pump.joinGrows();
                o.joinReopens       = pump.joinReopens();
                o.joinReopenSilent  = pump.joinReopenSilent();
                o.regrows           = pump.joinRegrowsForTest();
                o.heldFrames        = pump.joinHeldFramesForTest();
                o.missingFrames     = pump.joinMissingFramesForTest();
                o.joinArrivalMoves  = pump.joinArrivalMoves();
                if (newGen && newGen->tag) {
                    // New = RIGHT - LEFT (0.25 + its tag when sounding).
                    bool low = false;
                    std::int64_t sinceN = 0;
                    const long offNew = (long)( newGrow % 500 );
                    for (std::size_t i = 0; i < sim.rec0.size() && i < sim.rec1.size(); ++i) {
                        const float nv = sim.rec1[i] - sim.rec0[i];
                        if (nv < 0.24f) {
                            if (!low) ++o.nLowRuns;
                            low = true;
                            sinceN = 0;
                            ++o.nAllLow;
                            if (o.nAllLowFrom < 0) o.nAllLowFrom = (std::int64_t)i;
                            if (o.nLowRuns == 1) o.nAllLowTo = (std::int64_t)i;
                            continue;
                        }
                        low = false;
                        if (++sinceN < 122) continue;   // past a fade-in: exact only at full level
                        const long k   = std::lround((double)( nv - 0.25f ) / 1e-5);
                        const long off = (long)( ( ( ( at + (std::int64_t)i ) - k ) % 500 + 500 ) % 500 );
                        if (off == 0) {
                            ++o.nTagOld;
                            if (o.nTagNewFrom >= 0) ++o.nTagOldAfterNew;
                        } else if (off == offNew) {
                            ++o.nTagNew;
                            if (o.nTagNewFrom < 0) o.nTagNewFrom = (std::int64_t)i;
                        } else {
                            ++o.nTagOther;
                        }
                    }
                }
                std::int64_t sinceLow = 0;
                const std::int64_t settle = (std::int64_t)( mode == 13 ? 3 * BLOCK : 120 ) + 2;
                for (std::size_t i = 0; i < (std::size_t)lowEnd && i < sim.rec0.size(); ++i) {
                    const float v = sim.rec0[i];
                    if (v < 0.74f) {
                        sinceLow = 0;
                        ++o.allLow;
                        if (o.allLowFrom < 0) o.allLowFrom = (std::int64_t)i;
                        o.allLowTo = (std::int64_t)i;
                        continue;
                    }
                    if (!depGen || !depGen->tag || o.allLowFrom < 0) continue;   // from the job on
                    // Past a fade-in: the tag is exact only at full level.
                    if (++sinceLow < settle) continue;
                    const long k   = std::lround((double)( v - 0.75f ) / 1e-5);
                    const long off = (long)( ( ( ( at + (std::int64_t)i ) - k ) % 500 + 500 ) % 500 );
                    if (off == 300) {
                        ++o.tagAt300;
                        if (o.tag100From >= 0) ++o.tag300AfterGrow;
                    } else if (off == (long)( growLag % 500 )) {
                        ++o.tagAt100;
                        if (o.tag100From < 0) o.tag100From = (std::int64_t)i;
                    } else {
                        ++o.tagOther;
                        if (o.tagFirstOther < 0) o.tagFirstOther = (std::int64_t)i;
                    }
                }
            });
            th.join();
            pumpp = nullptr;
            return o;
        };
        auto show = [&](const char *tag, const Outcome &o) {
            printf("  %s: rechases=%llu joinCancels=%llu handBacks=%llu deferrals=%llu (in the "
                   "worker's block: %d, tail state %d) handoffs=%llu tailCancels=%llu "
                   "tailRestarts=%llu pumpRestarts=%llu restartFadeIns=%llu misses=%llu "
                   "pumpBlocked=%d\n"
                   "    dep: tailRenders=%lld tailWhileJoined=%lld joinAfterTail=%lld "
                   "pumpAfterDisarm=%lld tailResets=%lld joinResets=%lld resets=%d\n"
                   "    disarmAt=%lld handoffAt=%lld depBackAt=%lld (after the disarm) "
                   "depGapAfter=%lld stayDark=%lld doubled=%lld maxStep=%.4f at %lld (to %.4f)\n",
                   tag, (unsigned long long)o.rechases, (unsigned long long)o.joinCancels,
                   (unsigned long long)o.handBacks, (unsigned long long)o.deferrals,
                   o.hookDeferrals, o.hookState, (unsigned long long)o.handoffs,
                   (unsigned long long)o.tailCancels, (unsigned long long)o.tailRestarts,
                   (unsigned long long)o.pumpRestarts, (unsigned long long)o.restartFadeIns,
                   (unsigned long long)o.misses, (int)o.pumpBlocked,
                   (long long)o.dep.tailRenders, (long long)o.dep.tailWhileJoined,
                   (long long)o.dep.joinAfterTail, (long long)o.dep.pumpAfterDisarm,
                   (long long)o.dep.tailResets, (long long)o.dep.joinResets, o.depResetsTotal,
                   (long long)o.disarmAt, (long long)o.handoffAt, (long long)o.depBackAt,
                   (long long)o.depGapAfter, (long long)o.stayDark, (long long)o.doubled,
                   o.maxStep, (long long)o.maxStepIdx, o.maxStepAt);
            printf("    tail: joins=%llu handOvers=%llu late=%llu gap=%llu waits=%llu silentBlocks=%llu "
                   "retargets=%llu state=%d written=%lld\n",
                   (unsigned long long)o.tailJoins, (unsigned long long)o.tJoinHandOvers,
                   (unsigned long long)o.tJoinLate, (unsigned long long)o.tJoinGap,
                   (unsigned long long)o.tJoinWaits, (unsigned long long)o.tJoinSilent,
                   (unsigned long long)o.joinRetargets, o.tailState, (long long)o.tailWritten);
            printf("    QBX-537 account: capacity=%llu resource=%llu late points=%llu; tail join-part "
                   "late frames=%llu (pump: joinSound=%llu rechaseGap=%llu; margin=%lld)\n",
                   (unsigned long long)o.capMiss, (unsigned long long)o.resMiss,
                   (unsigned long long)o.lateEvents, (unsigned long long)o.tJoinLateFrames,
                   (unsigned long long)o.pJoinSound, (unsigned long long)o.pRechaseGap,
                   (long long)o.marginFrames);
        };
        // QBX-482's bound for a re-chase's gap: chase + catch-up + 12 blocks.
        const std::int64_t gapBound =
            (std::int64_t)( ( (double)preRoll / 20.0 ) * 20.0 / 19.0 ) + 12 * (std::int64_t)BLOCK;
        const char *tags[18] = { "(B) disarm between the job's blocks", "(1) disarm inside its first block",
                                "", "(3) disarm inside a block after Dep's chase",
                                "(S) disarm and seek inside its first block",
                                "(N) the ARRIVING track disarmed inside the first block",
                                "(L) the arriving track leaves without a tail",
                                "(P) two passes: New leaves and D moves back, then Dep departs",
                                "(C) Dep disarmed once the pump plays the finished job's buffer",
                                "(G) Dep's lag GROWS 4800 -> 9600 inside a block after its chase",
                                "(GD) the grow, then Dep departs with a tail",
                                "(GC) the grow once the pump plays the finished job's buffer",
                                "(R) Dep departs under a tail already RUNNING (Stay's)",
                                "(C2) (C) with a crossfade three blocks long",
                                "(GL) (GC) with a LIGHT Dep (done at the margin, heard at want)",
                                "(A) the ARRIVING New's lag grows 0 -> 4800 inside a worker block",
                                "(AC) New's lag grows 0 -> 9600 once the pump plays the finished job",
                                "(NC) the ARRIVING New disarmed once its job is Complete" };
        const int modes[9] = { 1, 3, 0, 4, 5, 6, 7, 8, 13 };
        for (int m : modes) {
            const Outcome o = run(m, 4 * rate);
            show(tags[m], o);
            printf("    joinDrops=%llu newResets=%d depLow=%lld [%lld, %lld] atEnd=%d newLow=%lld "
                   "[%lld, %lld] atEnd=%d newAfter=%lld maxStepRight=%.4f gapBound=%lld (to %lld)\n"
                   "    new: tailRenders=%lld tailWhileJoined=%lld joinAfterTail=%lld "
                   "pumpAfterDisarm=%lld tailResets=%lld joinResets=%lld\n",
                   (unsigned long long)o.joinDrops, o.nwResetsTotal, (long long)o.depLow,
                   (long long)o.depLowFrom, (long long)o.depLowTo, (int)o.depAtEnd,
                   (long long)o.nwLow, (long long)o.nwLowFrom, (long long)o.nwLowTo, (int)o.nwAtEnd,
                   (long long)o.nwAfter, o.maxStep1, (long long)gapBound, (long long)o.lowEnd,
                   (long long)o.nw.tailRenders, (long long)o.nw.tailWhileJoined,
                   (long long)o.nw.joinAfterTail, (long long)o.nw.pumpAfterDisarm,
                   (long long)o.nw.tailResets, (long long)o.nw.joinResets);
            const bool seek    = m == 4;
            const bool depGoes = m == 0 || m == 1 || m == 3 || m == 4 || m == 7 || m == 8 || m == 13;
            const bool tailed  = m != 6;
            const DepLog &dl   = m == 5 ? o.nw : o.dep;
            CHECK(o.rechases == 1 && o.joinCancels == ( seek ? 1u : 0u ) && o.deferrals == 0 &&
                      o.handoffs == ( tailed ? 1u : 0u ) && o.tailJoins == ( tailed ? 1u : 0u ),
                  "QBX-488: the job is NOT cancelled by the disarm (only by (S)'s seek), the tail is "
                  "never deferred and is handed the job's departing part");
            CHECK(!o.pumpBlocked,
                  "QBX-486: the disarm's adoption never takes the lock of a processor the join "
                  "worker is rendering (the pump would wait for the worker's whole render, and "
                  "the lane with it)");
            if (tailed)
                CHECK(seek ? ( o.tJoinHandOvers == 0 && o.tJoinLate == 1 )
                           : ( o.tJoinHandOvers == 1 && o.tJoinLate == 0 &&
                               ( m == 8 || m == 13 ? o.tJoinGap == 0 : o.tJoinGap > 0 ) &&
                               (std::int64_t)o.tJoinGap <= gapBound ),
                      "QBX-488: the join hands its processors to the tail AT ITS FRONTIER, the "
                      "tail having played the job's buffer from within the join's bound ((S): the "
                      "seek ended the job; the tail's restart took them back, counted late)");
            {
                // QBX-537 (playback inv. 29's account): the tail's join part,
                // first heard past the join member's deadline (`want` + the
                // margin), is a late point - in the account by exactly that
                // much, beside the pump's own first-heard point of the same
                // member. The member is alone in its job (its worker ran no
                // other member while it was ready): a RESOURCE miss.
                const std::int64_t pumpFirst = (std::int64_t)std::max(o.pJoinSound, o.pRechaseGap);
                const std::int64_t pumpLate  = std::max<std::int64_t>(0, pumpFirst - o.marginFrames);
                const std::int64_t tailLate  = std::max<std::int64_t>(0, (std::int64_t)o.tJoinGap - o.marginFrames);
                const bool tailJoinLate = tailed && !seek && m != 8 && m != 13;
                CHECK(( !tailJoinLate || ( tailLate > 0 && (std::int64_t)o.tJoinLateFrames == tailLate ) ) &&
                          ( tailJoinLate || o.tJoinLateFrames == 0 ) && o.capMiss == 0 &&
                          (std::int64_t)o.resMiss == pumpLate + tailLate &&
                          o.lateEvents == (std::uint64_t)( pumpLate > 0 ) + (std::uint64_t)( tailLate > 0 ),
                      "QBX-537: a tail's join part first heard past the join member's deadline is in "
                      "the lane's miss account by exactly its late frames, classified by the join "
                      "member's stamp (alone in its job: a resource miss)");
            }
            CHECK(o.joinDrops == ( m == 6 || m == 7 ? 1u : 0u ) &&
                      o.joinRetargets == ( m == 7 ? 1u : 0u ),
                  "QBX-488: an arriving track that leaves the plan is DROPPED from the job, which "
                  "goes on; a held re-chase whose lag shrinks is RETARGETED, not cancelled");
            CHECK(dl.tailWhileJoined == 0 && dl.joinAfterTail == 0 && dl.pumpAfterDisarm == 0 &&
                      ( !tailed || dl.tailRenders > 0 ) &&
                      o.dep.tailWhileJoined == 0 && o.nw.tailWhileJoined == 0,
                  "QBX-486/488: NEVER TWO RENDERERS - the tail renders a job's processor only once "
                  "the join handed it over, the join never after the tail did, the pump never "
                  "after the disarm");
            CHECK(o.dep.joinResets == 1 && o.dep.tailResets == ( seek ? 1 : 0 ) &&
                      o.depResetsTotal == ( seek ? 2 : 1 ) &&
                      ( seek || ( o.nwResetsTotal == 1 && o.nw.tailResets == 0 ) ),
                  "QBX-488: each processor is chased ONCE, by the job ((S): once more, at the "
                  "seek's restart)");
            if (!seek && m != 6)
                CHECK(m == 5 ? ( o.nwLow > 0 && o.nwLow == o.nwLowTo - o.nwLowFrom + 1 &&
                                 o.nwLow <= gapBound && o.nwAtEnd )
                             : ( o.depLow == 0 || ( o.depLow == o.depLowTo - o.depLowFrom + 1 &&
                                                    o.depLow <= gapBound ) ) && o.depAtEnd,
                      "QBX-488: the departing track's own material comes back within the join's "
                      "bound and plays on to the end - nothing dark after it, never a second gap");
            if (m == 6)
                CHECK(o.nwAfter == 0 && o.depAtEnd && o.depLow <= gapBound,
                      "QBX-488 (L): the track that left is not heard; the job's re-chase of the "
                      "staying generator completes");
            CHECK(( seek || o.stayDark == 0 ) && o.misses == 0 && o.doubled == 0 &&
                      ( seek || ( o.maxStep < 0.01f && o.maxStep1 < 0.01f ) ),
                  "QBX-486/488: the staying track never goes without, no chase miss, nothing "
                  "doubled, no step (faded out and in)");
        }

        // QBX-490: A LAG THAT GROWS WHILE THE JOB RUNS, and a departure under
        // a tail that is already running.
        for (int m : { 9, 10, 11, 12, 14 }) {
            const Outcome o = run(m, 4 * rate);
            show(tags[m], o);
            printf("    joinDrops=%llu newResets=%d allLow=%lld [%lld, %lld] depLow=%lld [%lld, %lld] "
                   "atEnd=%d newLow=%lld [%lld, %lld] atEnd=%d maxStepRight=%.4f gapBound=%lld\n"
                   "    tag: at300=%lld at100=%lld other=%lld (first %lld) 100From=%lld "
                   "300AfterGrow=%lld pumpHandBacks=%llu pumpLate=%llu\n",
                   (unsigned long long)o.joinDrops, o.nwResetsTotal, (long long)o.allLow,
                   (long long)o.allLowFrom, (long long)o.allLowTo, (long long)o.depLow,
                   (long long)o.depLowFrom, (long long)o.depLowTo, (int)o.depAtEnd,
                   (long long)o.nwLow, (long long)o.nwLowFrom, (long long)o.nwLowTo, (int)o.nwAtEnd,
                   o.maxStep1, (long long)gapBound, (long long)o.tagAt300, (long long)o.tagAt100,
                   (long long)o.tagOther, (long long)o.tagFirstOther, (long long)o.tag100From,
                   (long long)o.tag300AfterGrow, (unsigned long long)o.joinHandBacksPump,
                   (unsigned long long)o.joinLate);
            printf("    grows=%llu reopens=%llu reopenSilent=%llu regrows=%llu held=%llu missing=%llu\n",
                   (unsigned long long)o.joinGrows, (unsigned long long)o.joinReopens,
                   (unsigned long long)o.joinReopenSilent, (unsigned long long)o.regrows,
                   (unsigned long long)o.heldFrames, (unsigned long long)o.missingFrames);
            const bool grow = m != 12;
            CHECK(o.rechases == 1 && o.joinCancels == 0 && o.misses == 0 && !o.pumpBlocked &&
                      o.joinLate == 0 && o.joinHandBacksPump == 1,
                  "QBX-490: the job is NOT cancelled - by a lag that grows, nor by a departure under a "
                  "tail already handed off - no chase miss, handed back on time");
            CHECK(o.depResetsTotal == 1 && o.dep.joinResets == 1 && o.nwResetsTotal == 1,
                  "QBX-490: each processor is chased ONCE, by the job (no second chase, on the "
                  "worker, the pump or the tail)");
            // (GL): New and the light Dep arrive at `want` with no fade (the
            // arm seam's rule for a light arrival): the right channel steps
            // there, as on main.
            CHECK(o.stayDark == 0 && o.doubled == 0 && o.maxStep < 0.01f && ( m == 14 || o.maxStep1 < 0.01f ),
                  "QBX-490: the staying track never goes without, nothing doubled, no step (the "
                  "grow's seam crossfaded)");
            if (grow) {
                CHECK(o.joinGrows == 1 && o.joinRetargets == 1 && o.regrows == 1 &&
                          o.joinReopens == ( m == 11 || m == 14 ? 1u : 0u ) && o.joinReopenSilent == 0,
                      "QBX-490: the grown lag RETARGETS the job (the worker takes it once); a job "
                      "already Complete is reopened for it");
                CHECK(o.tagAt100 > 0 && o.tag300AfterGrow == 0 && o.tagOther <= 120,
                      "QBX-490: after the grow the generator plays its material at the NEW lag "
                      "(material tag), the old one never again; only the seam's crossfade between");
                CHECK(o.depAtEnd && o.nwAtEnd && o.nwResetsTotal == 1,
                      "QBX-490: the generator and the arriving track sound to the end");
            }
            if (m == 9 || m == 10)
                CHECK(o.allLow > 0 && o.allLow == o.allLowTo - o.allLowFrom + 1 && o.allLow <= gapBound,
                      "QBX-490 (G)/(GD): the generator's gap is ONE run within the join's bound (the "
                      "grow inside it costs nothing heard)");
            if (m == 11)
                CHECK(o.heldFrames > 0 && o.missingFrames == 0 && o.tagAt300 > 0 && o.tagOther >= 100 &&
                          o.allLow == o.allLowTo - o.allLowFrom + 1 &&
                          o.allLowTo < o.disarmAt + 2 * (std::int64_t)BLOCK,
                      "QBX-490 (GC): reopened, the generator holds its run and plays the difference "
                      "again from its history - no frame below level after the grow");
            if (m == 14)
                CHECK(o.heldFrames > 0 && o.missingFrames <= 9600 - 4800 &&
                          o.allLow <= ( 9600 - 4800 ) + 2 * 120,
                      "QBX-490 (GL): a light generator whose history does not reach back far enough "
                      "is silent only for the material it never rendered, faded out and in");
            if (m == 10)
                CHECK(o.handoffs == 1 && o.tailJoins == 1 && o.tJoinHandOvers == 1 && o.tJoinLate == 0 &&
                          (std::int64_t)o.tJoinGap <= gapBound && o.dep.tailWhileJoined == 0 &&
                          o.dep.joinAfterTail == 0 && o.dep.pumpAfterDisarm == 0 &&
                          o.dep.tailResets == 0 && o.dep.tailRenders > 0 && o.deferrals == 0,
                      "QBX-490 (GD): the grown generator departs: the tail plays the job's buffer and "
                      "takes it over at the frontier, never two renderers");
            if (m == 12)
                CHECK(o.joinDrops == 1 && o.dep.pumpAfterDisarm == 0 && o.nwAtEnd &&
                          o.nwLow == o.nwLowTo - o.nwLowFrom + 1 && o.nwLow <= gapBound &&
                          o.deferrals == 0,
                      "QBX-490 (R): Dep departing under a tail already handed off is DROPPED from the "
                      "job, which goes on: the arriving track comes in from the job once, never "
                      "re-chased on the pump");
        }

        // QBX-511 (shell inv. 98 item 4, playback inv. 15 as amended): THE
        // ARRIVING TRACK DISARMED ONCE ITS JOB IS COMPLETE. The disarm's
        // plan hands New's part of the job to a still-Pending tail, so New is
        // neither join-held in it nor skipped by the adoption's carry - yet
        // the plan the adoption replaces IS the job's plan, and New's
        // alignment line there is the worker's. Moved (QBX-497 / #596), the
        // tail's join hand-over then carried from the emptied line: New cut
        // hard to silence for its alignDelay + 1 frames, then faded in (the
        // sweep's arriving.complete.disarm). Copied, New plays on.
        {
            const Outcome o = run(17, 4 * rate);
            show(tags[17], o);
            printf("    NC: completeAtDisarm=%d newLow=%lld [%lld, %lld] atEnd=%d maxStepRight=%.4f "
                   "newResets=%d gapBound=%lld line delay=%lld validFrom=%lld\n",
                   (int)o.ncCompleteAtDisarm, (long long)o.nwLow, (long long)o.nwLowFrom,
                   (long long)o.nwLowTo, (int)o.nwAtEnd, o.maxStep1, o.nwResetsTotal,
                   (long long)gapBound, (long long)o.ncDelay, (long long)o.ncValidFrom);
            CHECK(o.ncCompleteAtDisarm && o.disarmAt >= 0 && o.handoffs == 1 && o.tailJoins == 1 &&
                      o.tJoinHandOvers == 1 && o.tJoinLate == 0 && o.joinCancels == 0,
                  "QBX-511 (NC): the disarm lands with the job Complete and not handed back; the "
                  "tail is handed the job's part and the join hands New over at its frontier");
            CHECK(o.nw.tailWhileJoined == 0 && o.nw.joinAfterTail == 0 && o.nw.pumpAfterDisarm == 0 &&
                      o.nw.tailRenders > 0 && o.nwResetsTotal == 1,
                  "QBX-511 (NC): never two renderers, New chased once (by the job)");
            // New has not sounded yet at the disarm (the job's buffer is
            // played from the hand-off on): its arrival's own gap goes on past
            // the disarm as ONE run, within the join's bound. With the fault
            // a SECOND run follows at the tail's join hand-over (the cut).
            // ... and that gap ends with the tail's hand-off (its fade-in):
            // with the fault the tail's line held nothing, so New stayed
            // silent for its delay past it, then faded in.
            CHECK(o.nwAtEnd && ( o.nwLow == 0 || ( o.nwLow == o.nwLowTo - o.nwLowFrom + 1 &&
                                                   o.nwLowFrom <= o.disarmAt &&
                                                   o.nwLowTo < o.handoffAt + 2 * (std::int64_t)BLOCK ) ),
                  "QBX-511 (NC): after the disarm New is below level only in its arrival's one gap, "
                  "which ends at the tail's hand-off - no cut at the tail's join hand-over");
            CHECK(o.ncDelay > 0 && o.ncValidFrom == 0,
                  "QBX-511 (NC): New's alignment line (delay > 0) in the tail's plan read real history "
                  "from its first frame - carried from the job's line, never from an emptied one");
            CHECK(o.maxStep1 < 0.01f && o.stayDark == 0 && o.doubled == 0,
                  "QBX-511 (NC): no step on New's channel, the staying track never goes without, "
                  "nothing doubled");
        }

        // QBX-492 (playback inv. 29 as amended): THE ARRIVING TRACK'S LAG
        // MOVES WHILE THE JOB RUNS - another member's latent arm below an
        // arriving folder with an instrument, or a plugin's latency raised in
        // the arriving subtree. On main the job was cancelled and New chased
        // again on the pump.
        for (int m : { 15, 16 }) {
            const Outcome o = run(m, 4 * rate);
            show(tags[m], o);
            printf("    arrivalMoves=%llu grows=%llu reopens=%llu reopenSilent=%llu regrows=%llu held=%llu "
                   "missing=%llu newResets=%d newLow=%lld runs=%lld [%lld, %lld] maxStepRight=%.4f "
                   "gapBound=%lld\n    newTag: old=%lld new=%lld (from %lld) other=%lld oldAfterNew=%lld "
                   "pumpHandBacks=%llu pumpLate=%llu\n",
                   (unsigned long long)o.joinArrivalMoves, (unsigned long long)o.joinGrows,
                   (unsigned long long)o.joinReopens, (unsigned long long)o.joinReopenSilent,
                   (unsigned long long)o.regrows, (unsigned long long)o.heldFrames,
                   (unsigned long long)o.missingFrames, o.nwResetsTotal, (long long)o.nAllLow,
                   (long long)o.nLowRuns, (long long)o.nAllLowFrom, (long long)o.nAllLowTo, o.maxStep1,
                   (long long)gapBound, (long long)o.nTagOld, (long long)o.nTagNew,
                   (long long)o.nTagNewFrom, (long long)o.nTagOther, (long long)o.nTagOldAfterNew,
                   (unsigned long long)o.joinHandBacksPump, (unsigned long long)o.joinLate);
            CHECK(o.joinCancels == 0 && o.misses == 0 && !o.pumpBlocked && o.joinLate == 0 &&
                      o.joinHandBacksPump == 1,
                  "QBX-492: the arriving track's moved lag does NOT cancel the job - no chase miss, "
                  "handed back once, on time");
            CHECK(o.depResetsTotal == 1 && o.nwResetsTotal == 1 && o.nw.joinResets == 1,
                  "QBX-492: each processor is chased ONCE, by the job (the arriving generator is "
                  "held, not chased again on the worker or the pump)");
            CHECK(o.stayDark == 0 && o.doubled == 0 && o.maxStep < 0.01f && o.maxStep1 < 0.01f,
                  "QBX-492: the staying track never goes without, nothing doubled, no step on either "
                  "channel (the grow's seam crossfaded, the arrival faded in)");
            CHECK(o.joinArrivalMoves == 1 && o.joinGrows == 1 && o.regrows == 1 &&
                      o.joinReopens == ( m == 16 ? 1u : 0u ) && o.joinReopenSilent == 0,
                  "QBX-492: the moved lag RETARGETS the job's arriving generator (the worker takes "
                  "it once); a job already Complete is reopened for it");
            CHECK(o.nTagNew > 0 && o.nTagOldAfterNew == 0 && o.nTagOther <= 120 && o.nwAtEnd,
                  "QBX-492: after the grow the arriving generator plays its material at the NEW "
                  "lag (material tag), the old one never again but the seam's crossfade, and "
                  "sounds to the end");
            if (m == 15)
                CHECK(o.nLowRuns == 1 && o.nAllLow == o.nAllLowTo - o.nAllLowFrom + 1 &&
                          o.nAllLow <= gapBound,
                      "QBX-492 (A): the arriving track's gap is ONE run within the join's bound (the "
                      "grow inside it costs nothing heard)");
            if (m == 16)
                CHECK(o.heldFrames > 0 && o.missingFrames == 0 && o.nLowRuns == 1 && o.nTagOld > 0,
                      "QBX-492 (AC): reopened, the arriving generator holds its run and plays the "
                      "difference again from its history - nothing missing, no frame below level "
                      "after the arrival");
        }
    }

    // ==================================================================
    // QBX-454 (design S; playback inv. 22): THE HAND-BACK TAIL IS PRE-RENDERED
    // by the pump's worker, and the pump never renders a departing member
    // after it handed it off.
    //
    // THE FIXTURE (synchronous, deterministic): the pump is driven with
    // renderOneBlock() on this thread, the worker with
    // stepTailWorkerForTest() on this thread too, and a simulated RT pulls
    // one device block through twlive::mixStream() each time a virtual
    // device clock crosses a block boundary (QBX-453's harness). Stay is a
    // CountingGen (0.5 while its note is held); the departing member is a
    // VoiceGen (0.25 + 0.001 * (age % 97): a frame out of place, a voice
    // re-attacked or doubled is a different sample) or, in (5), QBX-453's
    // HeavyGen at 27x realtime, whose cost is charged to the clock only when
    // the PUMP renders it (the worker and the freeze path run beside the
    // device, not on its critical path). Played from 10 s in, the notes held
    // from 0, so any chase pre-rolls the 4 s cap.
    //   (1) the tail is the live run's own continuation: the RT's output
    //       through the hand-back is bit-identical to a run in which the pump
    //       renders the departing member throughout, and the pump renders it
    //       on no block after the hand-off (the worker does);
    //   (2) the buffer capped short (twLiveTail::setCapForTest): its end is a
    //       linear fade to the staying member alone - never a step;
    //   (3) the worker falling behind: the pump waits while the RT has a
    //       block queued, then plays what there is with its last block faded
    //       out (the run-out fallback) - Stay never goes without;
    //   (4) a seek forward INTO the buffer's range cancels the tail: none of
    //       it is played at the new position and the worker stops;
    //   (5) a 27x departing instrument released to a freeze path that renders
    //       it between the pump's blocks: the staying track is never dark,
    //       never reset, and the pump never re-chases the released member.
    // ==================================================================
    {
        printf("\n=== QBX-454: the hand-back tail is pre-rendered by the pump's worker ===\n");

        const length_t     BLOCK = 1024;
        const int          rate  = (int)env.getSRate();
        const std::int64_t NF    = 480000;

        struct Sim {
            twEngineClock &clock;
            twLiveMixRing &ring;
            length_t       B;
            double         t      = 0.0;
            std::int64_t   played = 0;
            std::int64_t   from   = -1;   // the disarm's block
            bool           recOn  = false;// record every pull from `from` on (QBX-481: a wrap goes back)
            bool           charge = true; // HeavyGen's cost advances the clock
            twLiveMixReader rd;
            twLiveMixState  st;
            std::vector<float> o0, o1, rec;
            Sim(twEngineClock &c, twLiveMixRing &r, length_t b)
                : clock(c), ring(r), B(b), o0((std::size_t)b), o1((std::size_t)b) {}
            void start(std::int64_t nf)
            {
                played = nf;
                t      = (double)( nf - B );
                clock.stamp(nf - B, nf, 0);
            }
            void pull(std::int64_t p)
            {
                std::fill(o0.begin(), o0.end(), 0.0f);
                std::fill(o1.begin(), o1.end(), 0.0f);
                float *outs[2] = { o0.data(), o1.data() };
                twLiveMixGate g; g.wantPos = p; g.haveRoot = true;
                twLiveStreamStats stats;
                twlive::mixStream(outs, 2, (std::size_t)B, p, g, ring, rd, st, stats);
                if (recOn) rec.insert(rec.end(), o0.begin(), o0.end());
            }
            void tick()
            {
                pull(played);
                clock.stamp(played, played + B, 0);
                played += B;
            }
            void advance(double dt)
            {
                if (!charge) return;
                t += dt;
                while (t >= (double)played) tick();
            }
            void idle() { t = (double)played; tick(); }
        };

        struct Opt {
            double      heavy      = 0.0;  // > 0: the departing member is a HeavyGen at that speed
            bool        flat       = false;// the departing member is a constant 0.25 (HeavyGen, no cost)
            bool        tail       = true; // false: the reference (the pump renders it throughout)
            int         workerStep = 64;   // worker blocks per sim step (0: never after the first `workerFirst`)
            int         workerFirst = 64;  // worker blocks right after the hand-off
            length_t    cap        = 0;    // twLiveTail::setCapForTest
            std::int64_t seekFwd   = 0;    // > 0: seek forward by this much `seekAfter` blocks after the disarm
            std::int64_t seekBack  = 0;    // > 0 (QBX-481): the clock moves back this much there - a loop wrap, no request
            int          seekAfter = 6;    // blocks after the disarm (and after the release, with `release`)
            bool         release   = false;// QBX-481: the monitor's half without the freeze renders
            int          takeBack  = 0;    // QBX-485, with `release`: 1 the monitor takes the tail back
                                           // BEFORE the seek (aboutToSeek()), 2 when the pump asks
                                           // (a wrap: the monitor's poll), `takeBackDelay` blocks later
            int          takeBackDelay = 1;
            bool         claimRace = false;// QBX-485: CI's order - the tail done, the seek announced
                                           // (holdForSeek()), the monitor's claim tried BEFORE the
                                           // pump sees the jump
            std::int64_t seekWhen  = -1;   // >= 0: seek once the sim has played this far (a reference
                                           // seeking where the run it is compared with did)
            bool         latent    = false;// QBX-481: the departing chain is the VoiceGen + the CLAP latency fixture (1000)
            bool        freeze     = false;// release the member and render it from a freeze thread
            int         afterBlocks = 160; // sim blocks after the disarm
            // QBX-487: THE CYCLE END the clock carries (twEngineClock::
            // setCycle()), `cycleEnd` blocks after the disarm (0: none);
            // with `seekBack` the wrap is made there, where the RT reaches it
            // (no other seek timing). `cycleOffAt` (blocks after the disarm,
            // 0: never): the cycle switched off there - the wrap never comes.
            // `reclaim`: the monitor's poll claims a tail Complete again
            // (after an unretake()) and hands the member back once more.
            int         cycleEnd   = 0;
            int         cycleLen   = 0;    // the cycle's length in blocks (0: 400)
            int         cycleOffAt = 0;
            bool        reclaim    = false;
            // QBX-500 (plan 61 M2, T3): keyed tracks, so each carries an
            // alignment line from plan to plan, and `republishAfter` blocks
            // after the hand-off the same tail plan is republished (p3, a
            // fader move) while the tail runs (0: never).
            bool        keyed      = false;
            int         republishAfter = 0;
            // QBX-540 (playback inv. 34 (1)): `unretakeSeek` - the monitor's
            // aboutToSeek() takes the claimed tail back 2 blocks before the
            // seek (seekWhen), while the pump has just WITHDRAWN its ask for a
            // wrap that did not come; a pump wake runs in between, then the
            // monitor's seeked() (holdForSeek()) and the seek.
            bool        unretakeSeek = false;
            // QBX-540 (inv. 34 (6)): `jumpInWake` - an unticketed seek's OWN
            // REQUEST first (requestReposition(), the clock not moved), and
            // the RT's jump made while the pump renders the staying member in
            // its next wake (the RT jumping while the pump works).
            bool        jumpInWake = false;
            // `jumpInRestart` (> 0): the pump's ask after a wrap not seen
            // coming is followed, before the monitor's answer, by an
            // unticketed seek's own request; the RT jumps forward by this much
            // while the pump renders the departing member inside the restart
            // the answer lets it make.
            std::int64_t jumpInRestart = 0;
        };
        struct Out {
            std::vector<float> rec;
            std::int64_t  disarmAt = -1, handoffAt = -1, seekAt = -1, seekFrom = -1;
            std::size_t   seekRec = 0;     // rec's index at the seek (QBX-481)
            std::uint64_t restarts = 0, tailRestarts = 0, restartFadeIns = 0,
                          blocksAtRelease = 0, writtenAtRelease = 0;
            bool          releasedAtSeek = false;
            int           claimTriedInRace = -1;   // QBX-485: the claim's result inside the race
            // QBX-485: the frames (and resets) the pump rendered of the
            // departing member INSIDE its own tail restart, apart from
            // pumpFramesOnD (every other render of it on the pump).
            std::uint64_t restartFramesOnD = 0, pumpRestarts = 0, takeBacks = 0,
                          lateTakeBacks = 0, takeBackAsks = 0;
            int           restartResets = 0;
            // QBX-487: the tail's wrap counters, its take-backs, the claims
            // the monitor made, and whether one was tried and failed (held).
            std::uint64_t wrapHoldsAtSeek = 0, wrapHolds = 0, wrapAsks = 0, wrapNoShows = 0, tailLateTB = 0,
                          tailTakeBacksN = 0;
            int           claims = 0, heldClaimTries = 0;
            bool          releasedAtEnd = false;
            std::uint64_t pumpFramesOnD = 0, workerBlocks = 0, waits = 0,
                          runOutFades = 0, starved = 0, cancels = 0, handoffs = 0,
                          repositions = 0, catchUps = 0, played = 0, written = 0,
                          writtenAtSeek = 0, writtenAfter = 0, released = 0, capFramesSeen = 0;
            int           stayResets = -1, dResetsInPump = -1;
            bool          complete = false, cancelled = false, capEnd = false;
            // QBX-500: the alignment lines' carried history (`history`) at
            // the hand-off plan (Dep, its tail still Pending) and at the
            // republish under the running tail (Dep, Stay); -1 = not seen.
            std::int64_t  depLineHandoff = -1, depLineRepublish = -1, stayLineRepublish = -1;
            bool          republishedRunning = false;
            // QBX-540: (8u) the tail's state when the seek reaches the pump
            // (-1 = not seen) and whether the take-back was made; (11a) the
            // hook fired inside the pump's wake; (11b) the first restart's
            // reach (frames written from its start) once it returned, and
            // whether the clock jumped inside it.
            int           stateAtSeek = -1;
            bool          unretakeTookBack = false, hookFired = false;
            std::int64_t  restartReach = -1, restartAt = -1;
        };

        auto run = [&](const Opt &o) {
            Out out;
            twLiveTail::setCapForTest(o.cap);
            twEngineClock clock;
            twLiveMixRing ring;
            Sim sim(clock, ring, BLOCK);
            Sim *simp = &sim;
            bool inPump = false;
            bool *inPumpP = &inPump;

            // QBX-540: a hook run once at the top of a render, armed by the
            // case: `stayHook` on the staying member's render inside a pump
            // wake, `restartHook` on the departing member's inside the pump's
            // own tail restart. Each disarms itself before it runs.
            std::function<void()> stayHook, restartHook;
            std::function<void()> *stayHookP = &stayHook;
            std::function<void()> *restartHookP = &restartHook;
            struct HookedCounting : CountingGen {
                std::function<void()> *hook; bool *inPump;
                using CountingGen::process;
                void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                             const audio::twEventList &ev, audio::twEventOut &eo,
                             const audio::twProcessContext &ctx) override
                {
                    if (*inPump && *hook) { auto h = std::move(*hook); *hook = nullptr; h(); }
                    CountingGen::process(in, ob, n, ev, eo, ctx);
                }
            };
            CountingGen **staySlot = new CountingGen *(nullptr);
            auto stay = std::make_shared<twPluginSlotProcessor>(
                env, [staySlot, stayHookP, inPumpP]() -> std::unique_ptr<twPlugin> {
                    HookedCounting *g = new HookedCounting(); *staySlot = g;
                    g->hook = stayHookP; g->inPump = inPumpP;
                    return std::unique_ptr<twPlugin>(g); },
                twPluginIoLayout{ 0, 2 });
            stay->setChannelCount(2);
            CountingGen *stayGen = *staySlot; delete staySlot;
            stay->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 60, 1));
            stay->setLiveOwned(true);

            // The departing member, counting what the PUMP renders of it.
            std::atomic<std::int64_t> pumpFrames{ 0 }, restartFrames{ 0 };
            std::atomic<int>          pumpResets{ 0 }, restartResets{ 0 };
            std::atomic<std::int64_t> *pumpFramesP = &pumpFrames;
            std::atomic<int>          *pumpResetsP = &pumpResets;
            std::atomic<std::int64_t> *restartFramesP = &restartFrames;
            std::atomic<int>          *restartResetsP = &restartResets;
            struct CountedVoice : VoiceGen {
                std::atomic<std::int64_t> *pf; std::atomic<int> *pr; bool *inPump;
                std::atomic<std::int64_t> *rf; std::atomic<int> *rr;
                std::function<void()> *hook = nullptr;
                void reset() override
                {
                    if (*inPump) (LiveGraphPump::inTailRestartForTest() ? rr : pr)->fetch_add(1);
                    VoiceGen::reset();
                }
                using VoiceGen::process;
                void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                             const audio::twEventList &ev, audio::twEventOut &eo,
                             const audio::twProcessContext &ctx) override
                {
                    if (*inPump && hook && *hook && LiveGraphPump::inTailRestartForTest()) {
                        auto h = std::move(*hook); *hook = nullptr; h();
                    }
                    if (*inPump)
                        (LiveGraphPump::inTailRestartForTest() ? rf : pf)->fetch_add((std::int64_t)n);
                    VoiceGen::process(in, ob, n, ev, eo, ctx);
                }
            };
            struct CountedHeavy : HeavyGen {
                std::atomic<std::int64_t> *pf; std::atomic<int> *pr; bool *inPump;
                std::atomic<std::int64_t> *rf; std::atomic<int> *rr;
                CountedHeavy(std::function<void(double)> c, double sp) : HeavyGen(std::move(c), sp) {}
                void reset() override
                {
                    if (*inPump) (LiveGraphPump::inTailRestartForTest() ? rr : pr)->fetch_add(1);
                    HeavyGen::reset();
                }
                using HeavyGen::process;
                void process(const float *const *in, float *const *const *ob, std::uint32_t n,
                             const audio::twEventList &ev, audio::twEventOut &eo,
                             const audio::twProcessContext &ctx) override
                {
                    if (*inPump)
                        (LiveGraphPump::inTailRestartForTest() ? rf : pf)->fetch_add((std::int64_t)n);
                    HeavyGen::process(in, ob, n, ev, eo, ctx);
                }
            };
            const double heavy = o.heavy;
            const bool   flat  = o.flat;
            auto dep = std::make_shared<twPluginSlotProcessor>(
                env, [=]() -> std::unique_ptr<twPlugin> {
                    if (heavy > 0.0 || flat) {
                        auto *g = new CountedHeavy([simp, inPumpP](double dt) {
                            if (*inPumpP) simp->advance(dt); }, heavy);
                        g->pf = pumpFramesP; g->pr = pumpResetsP; g->inPump = inPumpP;
                        g->rf = restartFramesP; g->rr = restartResetsP;
                        return std::unique_ptr<twPlugin>(g);
                    }
                    auto *g = new CountedVoice();
                    g->pf = pumpFramesP; g->pr = pumpResetsP; g->inPump = inPumpP;
                    g->rf = restartFramesP; g->rr = restartResetsP;
                    g->hook = restartHookP;
                    return std::unique_ptr<twPlugin>(g); },
                twPluginIoLayout{ 0, 2 });
            dep->setChannelCount(2);
            dep->setEventSource(std::make_shared<OneNoteSource>(0, 100000000, 64, 2));
            dep->setLiveOwned(true);
            std::shared_ptr<twPluginSlotProcessor> lat;
            if (o.latent) {
                twPluginDescriptor dLat;
                dLat.format = "clap";
                dLat.uid    = "tw.test.clap.latency";
                dLat.path   = TW_TESTCLAP_PATH;
                dLat.name   = "Smaragd Test Latency";
                lat = std::make_shared<twPluginSlotProcessor>(
                    env, [dLat] { return pluginRegistry().instantiate(dLat); },
                    twPluginIoLayout{ 2, 2 });
                lat->setChannelCount(2);
                lat->setLiveOwned(true);
            }

            auto track = [&](const std::shared_ptr<twPluginSlotProcessor> &p, const char *nm) {
                twLiveTrackPlan f; f.name = nm; f.channels = 2;
                f.inserts.push_back(p); f.insertLin.push_back(0);
                return f;
            };
            auto makePlan = [&](bool withDep, bool withTail) {
                auto plan = std::make_shared<twLivePlan>();
                plan->blockFrames = BLOCK;
                plan->sampleRate  = rate;
                plan->transport.playing = true;
                plan->tracks.push_back(track(stay, "stay"));
                if (withDep) {
                    plan->tracks.push_back(track(dep, "dep"));
                    if (lat) {
                        plan->tracks.back().inserts.push_back(lat);
                        plan->tracks.back().insertLin.push_back(0);
                    }
                }
                twLiveTrackPlan sum; sum.name = "live sum"; sum.channels = 2;
                for (int i = 0; i < (int)plan->tracks.size(); ++i) sum.liveChildren.push_back(i);
                plan->tracks.push_back(std::move(sum));
                plan->outputTrack = (int)plan->tracks.size() - 1;
                if (o.keyed)   // QBX-500: Stay 4540, Dep 4541, the sum 4542
                    for (std::size_t i = 0; i < plan->tracks.size(); ++i)
                        plan->tracks[i].key = 4540 + (std::uint64_t)( i == 0 ? 0 : withDep ? i : i + 1 );
                if (lat) plan->computeLatency(false);
                if (withDep && withTail) {
                    plan->fluxTracks = { 1 };
                    plan->fluxTag    = 7;
                    plan->tailTracks = { 1 };
                }
                return plan;
            };
            auto p1 = makePlan(true, false);
            auto p2 = makePlan(true, o.tail);
            auto p3 = makePlan(true, o.tail);   // the republish after the release
            auto p4 = makePlan(false, false);   // the re-summed page served
            if (!p1->finalize() || !p2->finalize(p1.get()) || !p3->finalize(p2.get()) ||
                !p4->finalize(p3.get()))
                return out;
            std::shared_ptr<twLiveTail> tail;
            if (o.tail) {
                tail = std::make_shared<twLiveTail>(2, (length_t)rate * 4, 120, false, (length_t)rate);
                p2->tail = tail;
                p3->tail = tail;
            }
            ring.reset(2, (std::uint32_t)BLOCK, p1->requiredRingDepth());
            LiveGraphPump pump(ring, clock);
            const std::uint64_t released0 = twPluginSlotProcessor::liveReleasedRenders();

            sim.start(NF);
            clock.setCycle(0, -1);
            int guard = 0;
            auto pumpStep = [&] {
                inPump = true;
                const bool r = pump.renderOneBlock();
                inPump = false;
                if (!r) sim.idle();
                ++guard;
            };
            pump.setPlan(p1);
            while (sim.played < NF + 16 * BLOCK && guard < 100000) pumpStep();

            out.disarmAt = sim.played;
            sim.from     = sim.played;
            sim.recOn    = true;
            const int sr0 = stayGen ? stayGen->resets() : 0;
            // What the pump renders of the departing member from the hand-off
            // plan's adoption on (nothing is rendered between setPlan() and
            // the adoption at the top of the next block).
            const std::int64_t pf0 = pumpFrames.load();
            const int          pr0 = pumpResets.load();
            pump.resetStats();
            pump.setPlan(p2);
            // QBX-487: the cycle end, known ahead as twSpeaker::setCycle()
            // makes it known.
            const std::int64_t cycleEndAt =
                o.cycleEnd > 0 ? out.disarmAt + (std::int64_t)o.cycleEnd * BLOCK : -1;
            if (cycleEndAt >= 0)
                clock.setCycle(cycleEndAt - (std::int64_t)( o.cycleLen > 0 ? o.cycleLen : 400 ) * BLOCK,
                               cycleEndAt);
            bool cycleOff = false;
            bool released = false, freezeDone = false, served = false, seeked = false;
            std::int64_t completeAt = -1, takeBackSeenAt = -1;
            while (sim.played < out.disarmAt + (std::int64_t)o.afterBlocks * BLOCK && guard < 200000) {
                pumpStep();
                // QBX-540 (11b): the reach of the first restart the pump made
                // after the ask, read as it returned (before the next wake).
                if (o.jumpInRestart > 0 && tail && out.restartReach < 0 && pump.tailPumpRestarts() >= 1)
                    out.restartReach = (std::int64_t)tail->written();
                if (tail && out.handoffAt < 0 && tail->state() != twLiveTail::State::Pending) {
                    if (const twLivePlan::DelayLine *l = p2->findDelayLine(1, -1))
                        out.depLineHandoff = (std::int64_t)l->held();
                    out.handoffAt = tail->startPos();
                    sim.charge = false;
                    pump.stepTailWorkerForTest(o.workerFirst);
                    sim.charge = true;
                } else if (tail && tail->memberReady() && o.workerStep > 0) {
                    sim.charge = false;
                    pump.stepTailWorkerForTest(o.workerStep);
                    sim.charge = true;
                }
                // QBX-500 (T3): the same tail plan republished while the
                // tail RUNS: the departing member's line is the worker's (in
                // the hand-off plan) and must not be carried into p3.
                if (o.republishAfter > 0 && tail && out.handoffAt >= 0 && out.depLineRepublish < 0 &&
                    sim.played >= out.disarmAt + (std::int64_t)o.republishAfter * BLOCK) {
                    out.republishedRunning = tail->state() == twLiveTail::State::Running;
                    pump.setPlan(p3);
                    pumpStep();
                    const twLivePlan::DelayLine *dl = p3->findDelayLine(1, -1);
                    const twLivePlan::DelayLine *sl = p3->findDelayLine(0, -1);
                    out.depLineRepublish  = dl ? (std::int64_t)dl->held() : -2;
                    out.stayLineRepublish = sl ? (std::int64_t)sl->held() : -2;
                }
                // (4) a seek forward into the buffer's range; QBX-481: or the
                // clock moving back (a loop wrap), or either after the release.
                if (o.cycleOffAt > 0 && !cycleOff &&
                    sim.played >= out.disarmAt + (std::int64_t)o.cycleOffAt * BLOCK) {
                    cycleOff = true;
                    clock.setCycle(0, -1);
                }
                // QBX-540 (8u): the monitor's aboutToSeek(), 2 blocks before the
                // seek: the claimed tail TAKEN BACK (re-owned, Restart with no
                // position, the tail plan republished) while the pump has just
                // withdrawn its ask ahead of a wrap that did not come. The
                // pump's wakes in between see it out of the wrap window.
                if (o.unretakeSeek && tail && released && !out.unretakeTookBack && !seeked &&
                    o.seekWhen >= 0 && sim.played >= o.seekWhen - 2 * (std::int64_t)BLOCK) {
                    out.unretakeTookBack = tail->state() == twLiveTail::State::Released;
                    dep->setLiveOwned(true);
                    (void)tail->retake(-1);
                    pump.setPlan(p3);
                }
                if ((o.seekFwd > 0 || o.seekBack > 0) && !seeked &&
                    ( o.seekWhen >= 0
                          ? sim.played >= o.seekWhen
                          : cycleEndAt >= 0
                                ? sim.played >= cycleEndAt
                                : sim.played >= ( o.release ? completeAt : out.disarmAt ) +
                                                    (std::int64_t)o.seekAfter * BLOCK &&
                                      ( !o.release || released ) )) {
                    seeked = true;
                    out.seekFrom = sim.played;
                    out.writtenAtSeek = tail ? (std::uint64_t)tail->written() : 0;
                    out.releasedAtSeek = released;
                    out.wrapHoldsAtSeek = tail ? tail->wrapHolds() : 0;
                    out.seekRec = sim.rec.size();
                    out.seekAt = o.seekFwd > 0 ? sim.played + o.seekFwd : sim.played - o.seekBack;
                    // QBX-485: CI's order (live_handback_no_doubling on the fast
                    // runner): the seek announced, then the monitor's poll
                    // tries the claim before the pump has seen the jump.
                    if (o.claimRace && tail) {
                        tail->holdForSeek();
                        out.claimTriedInRace = tail->finished() && tail->claimForHandBack() ? 1 : 0;
                        if (out.claimTriedInRace == 1) { released = true; dep->setLiveOwned(false); }
                    }
                    // QBX-485: the monitor's aboutToSeek(), emulated: a claimed
                    // tail TAKEN BACK before the engine jumps (re-owned, the
                    // tail moved on to Restart, the tail plan republished).
                    if (o.takeBack == 1 && released && tail) {
                        dep->setLiveOwned(true);
                        (void)tail->retake(-1);
                        pump.setPlan(p3);
                    }
                    // QBX-540 (8u): then the monitor's seeked(): the claim held
                    // for the seek unless the tail waits in Restart.
                    if (o.unretakeSeek && tail && out.unretakeTookBack) {
                        out.stateAtSeek = (int)tail->state();
                        if (!tail->seekHeld() && tail->state() != twLiveTail::State::Restart)
                            tail->holdForSeek();
                    }
                    if (o.jumpInWake && o.seekFwd > 0) {
                        // QBX-540 (11a): the seek's own request first (the RT not
                        // moved), the jump while the pump renders its next wake.
                        pump.requestReposition();
                        const std::int64_t to = out.seekAt;
                        stayHook = [&out, &sim, to] {
                            out.hookFired = true;
                            out.seekRec   = sim.rec.size();
                            sim.start(to);
                        };
                    } else {
                        sim.start(out.seekAt);
                        if (o.seekFwd > 0) pump.requestReposition();
                    }
                }
                // QBX-485: the monitor's poll, emulated: the pump ASKED for the
                // members back (a reposition it saw after the claim); the
                // monitor answers `takeBackDelay` blocks later.
                // QBX-487: answered whenever asked - ahead of a wrap too.
                if (o.takeBack == 2 && released && tail && tail->takeBackWanted() >= 0) {
                    if (takeBackSeenAt < 0 && o.jumpInRestart > 0 && !restartHook && !out.hookFired) {
                        // QBX-540 (11b): an unticketed seek's own request while
                        // the ask waits (the RT not moved); its jump lands
                        // while the pump renders the restart the answer allows.
                        pump.requestReposition();
                        const std::int64_t by = o.jumpInRestart;
                        restartHook = [&out, &sim, by] {
                            out.hookFired = true;
                            out.restartAt = sim.played;
                            sim.start(sim.played + by);
                        };
                    }
                    if (takeBackSeenAt < 0) takeBackSeenAt = sim.played;
                    if (sim.played >= takeBackSeenAt + (std::int64_t)o.takeBackDelay * BLOCK) {
                        dep->setLiveOwned(true);
                        (void)tail->retake(-1);
                        pump.setPlan(p3);
                        takeBackSeenAt = -1;
                    }
                }
                // QBX-487: a tail Complete again (the wrap it was taken back
                // for never came: unretake()) is claimed again.
                if (o.reclaim && released && tail &&
                    tail->state() == twLiveTail::State::Complete && tail->claimForHandBack()) {
                    ++out.claims;
                    dep->setLiveOwned(false);
                    pump.setPlan(p3);
                }
                // The monitor's half, emulated: the worker done, the member
                // is released and the tail plan republished; a freeze path
                // then renders it between the pump's blocks; later its
                // re-summed page is "served" and the plan drops it.
                // QBX-481: CLAIMED, as the monitor does (a restart may win).
                if ((o.freeze || o.release) && tail && !released && !seeked && tail->finished() &&
                    ( tail->claimForHandBack() ||
                      ( ++out.heldClaimTries, false ) )) {
                    ++out.claims;
                    released = true;
                    completeAt = sim.played;
                    out.blocksAtRelease  = pump.tailWorkerBlocks();
                    out.writtenAtRelease = (std::uint64_t)tail->written();
                    dep->setLiveOwned(false);
                    pump.setPlan(p3);
                }
                if (o.freeze && released && !freezeDone && sim.played >= completeAt + 4 * BLOCK) {
                    freezeDone = true;
                    // Two re-frozen pages, from a NON-live thread, ahead of the
                    // clock - each a reposition of the released member.
                    std::thread fz([&] {
                        std::vector<float> l(4096), r(4096);
                        float *outs[2] = { l.data(), r.data() };
                        const offset_t pg = ( ( sim.played / 65536 ) + 1 ) * 65536;
                        dep->render(nullptr, outs, 4096, pg, true, rate);
                        dep->render(nullptr, outs, 4096, pg + 65536, true, rate);
                    });
                    fz.join();
                }
                if (o.freeze && freezeDone && !served && sim.played >= completeAt + 40 * BLOCK) {
                    served = true;
                    pump.setPlan(p4);
                }
            }
            out.rec          = sim.rec;
            out.pumpFramesOnD = (std::uint64_t)( pumpFrames.load() - pf0 );
            out.dResetsInPump = pumpResets.load() - pr0;
            out.restartFramesOnD = (std::uint64_t)restartFrames.load();
            out.restartResets    = restartResets.load();
            out.pumpRestarts     = pump.tailPumpRestarts();
            out.takeBacks        = pump.tailTakeBacks();
            out.lateTakeBacks    = pump.tailLateTakeBacks();
            out.takeBackAsks     = pump.tailTakeBackAsks();
            out.stayResets   = stayGen ? stayGen->resets() - sr0 : -1;
            out.repositions  = pump.repositions();
            out.catchUps     = pump.catchUps();
            out.handoffs     = pump.tailHandoffs();
            out.cancels      = pump.tailCancels();
            out.workerBlocks = pump.tailWorkerBlocks();
            out.released     = twPluginSlotProcessor::liveReleasedRenders() - released0;
            out.tailRestarts   = pump.tailRestarts();
            out.restartFadeIns = pump.tailRestartFadeIns();
            if (tail) {
                out.waits       = tail->waits();
                out.runOutFades = tail->runOutFades();
                out.starved     = tail->starved();
                out.played      = tail->framesPlayed();
                out.written     = (std::uint64_t)tail->written();
                out.capFramesSeen = (std::uint64_t)tail->capFrames();
                out.complete    = tail->state() == twLiveTail::State::Complete ||
                                  tail->state() == twLiveTail::State::Released;
                out.cancelled   = tail->state() == twLiveTail::State::Cancelled;
                out.capEnd      = tail->cappedEnd();
                out.restarts    = tail->restarts();
                out.wrapHolds   = tail->wrapHolds();
                out.wrapAsks    = tail->wrapAsks();
                out.wrapNoShows = tail->wrapNoShows();
                out.tailLateTB  = tail->lateTakeBacks();
                out.tailTakeBacksN = tail->takeBacks();
                out.releasedAtEnd  = tail->state() == twLiveTail::State::Released;
                pump.stepTailWorkerForTest(8);   // a cancelled worker renders nothing more
                out.writtenAfter = (std::uint64_t)tail->written();
            }
            twLiveTail::setCapForTest(0);
            return out;
        };
        auto show = [&](const char *tag, const Out &o) {
            printf("  %s: disarm=%lld handoff=%lld pumpFramesOnD=%llu dResetsInPump=%d "
                   "workerBlocks=%llu played=%llu written=%llu waits=%llu runOutFades=%llu "
                   "starved=%llu cancels=%llu repositions=%llu catchUps=%llu stayResets=%d "
                   "complete=%d cancelled=%d capEnd=%d released=%llu\n",
                   tag, (long long)o.disarmAt, (long long)o.handoffAt,
                   (unsigned long long)o.pumpFramesOnD, o.dResetsInPump,
                   (unsigned long long)o.workerBlocks, (unsigned long long)o.played,
                   (unsigned long long)o.written, (unsigned long long)o.waits,
                   (unsigned long long)o.runOutFades, (unsigned long long)o.starved,
                   (unsigned long long)o.cancels, (unsigned long long)o.repositions,
                   (unsigned long long)o.catchUps, o.stayResets, (int)o.complete,
                   (int)o.cancelled, (int)o.capEnd, (unsigned long long)o.released);
        };
        // The largest frame-to-frame step of the RT's output over [a, b).
        auto maxStep = [](const std::vector<float> &v, std::size_t a, std::size_t b) {
            float m = 0.0f;
            for (std::size_t i = std::max<std::size_t>(a, 1); i < b && i < v.size(); ++i)
                m = std::max(m, std::fabs(v[i] - v[i - 1]));
            return m;
        };

        // (1) bit-identical to the pump's own run; no pump render of it after the hand-off.
        {
            Opt ref; ref.tail = false; ref.afterBlocks = 120;
            Opt tl;  tl.afterBlocks = 120;
            const Out r = run(ref);
            const Out t = run(tl);
            show("(1) reference", r);
            show("(1) tail     ", t);
            std::size_t diff = 0, firstDiff = (std::size_t)-1;
            const std::size_t n = std::min(r.rec.size(), t.rec.size());
            for (std::size_t i = 0; i < n; ++i)
                if (r.rec[i] != t.rec[i]) { if (firstDiff == (std::size_t)-1) firstDiff = i; ++diff; }
            printf("  (1) %zu frames compared, %zu differ (first at +%lld)\n", n,
                   diff, firstDiff == (std::size_t)-1 ? -1LL : (long long)firstDiff);
            CHECK(t.handoffs == 1 && t.handoffAt >= t.disarmAt && t.workerBlocks > 0,
                  "QBX-454 (1): the departing member is handed to the worker at the hand-off "
                  "plan's adoption, and the worker renders it");
            CHECK(n >= (std::size_t)( 100 * BLOCK ) && diff == 0,
                  "QBX-454 (1): the RT's output through the hand-back is BIT-IDENTICAL to the "
                  "pump rendering the departing member itself - the tail is the live run's "
                  "own continuation");
            CHECK(t.pumpFramesOnD == 0 && t.dResetsInPump == 0,
                  "QBX-454 (1): the pump renders the departing member on NO block after the "
                  "hand-off (the reader: its frames are the worker's)");
            CHECK(t.played >= (std::uint64_t)( 100 * BLOCK ) && t.runOutFades == 0 && t.starved == 0,
                  "QBX-454 (1): ...and plays the worker's buffer in its place, with no run-out");
            CHECK(r.pumpFramesOnD > 0,
                  "QBX-454 (1): (the reference's pump does render it - the counter counts)");
        }
        // (1b) QBX-500 (plan 61 M2, T3, inv. 43): THE CARRY ASKS WHO OWNS THE
        // TRACK. A republish of the same tail plan while the tail runs (a
        // fader move) carries the staying member's alignment line and NOT
        // the departing one's: that line is the tail worker's, in the plan it
        // was handed off with. The hand-off plan itself (the tail still
        // Pending) DOES carry the departing line, so the worker continues it.
        {
            Opt k; k.keyed = true; k.republishAfter = 12; k.afterBlocks = 40;
            k.workerFirst = 4; k.workerStep = 1;   // the worker a few blocks ahead: still Running
            const Out t = run(k);
            show("(1b) keyed, republished under the running tail", t);
            printf("  (1b) Dep's line history: at the hand-off plan %lld, at the republish %lld; "
                   "Stay's at the republish %lld (running=%d)\n",
                   (long long)t.depLineHandoff, (long long)t.depLineRepublish,
                   (long long)t.stayLineRepublish, (int)t.republishedRunning);
            CHECK(t.handoffs == 1 && t.republishedRunning && t.stayLineRepublish > 0,
                  "QBX-500 (1b): the republish lands while the tail runs, and the staying "
                  "member's line is carried into it (the probe sees a carry)");
            CHECK(t.depLineHandoff > 0,
                  "QBX-500 (1b): the hand-off plan carries the departing member's line (the tail "
                  "still Pending: the worker continues it)");
            CHECK(t.depLineRepublish == 0,
                  "QBX-500 (1b): a republish under the RUNNING tail carries nothing into the "
                  "departing member's line - it is the worker's (inv. 43, T3)");
        }
        // (2) the buffer capped short: its end fades to the staying member alone.
        {
            Opt c; c.cap = 8 * BLOCK; c.afterBlocks = 40; c.flat = true;
            const Out t = run(c);
            show("(2) cap 8 blocks", t);
            const std::size_t endAt = (std::size_t)( t.handoffAt - t.disarmAt ) + 8 * (std::size_t)BLOCK;
            bool tailAfterIsStay = endAt + 4 * BLOCK <= t.rec.size();
            for (std::size_t i = endAt; tailAfterIsStay && i < endAt + 4 * BLOCK; ++i)
                if (std::fabs(t.rec[i] - 0.5f) > 1e-6f) tailAfterIsStay = false;
            const float stepAtEnd = maxStep(t.rec, endAt - 200, endAt + 200);
            printf("  (2) after the buffer: Stay alone=%d; largest step over the fade %.6f\n",
                   (int)tailAfterIsStay, stepAtEnd);
            CHECK(t.complete && t.capEnd && t.runOutFades == 0 && t.starved == 0,
                  "QBX-454 (2): a buffer that reaches its cap completes, faded by the worker");
            CHECK(tailAfterIsStay && stepAtEnd < 0.01f,
                  "QBX-454 (2): its end is a FADE to the staying member alone (largest step "
                  "under 0.01 where a cut steps 0.25), never a step");
        }
        // (3) the worker falls behind: the pump waits while it may, then fades out.
        {
            Opt b; b.workerFirst = 3; b.workerStep = 0; b.afterBlocks = 40; b.flat = true;
            const Out t = run(b);
            show("(3) worker behind", t);
            const std::size_t runOutAt = (std::size_t)( t.handoffAt - t.disarmAt ) + 3 * (std::size_t)BLOCK;
            bool stayAlways = true;
            for (std::size_t i = 0; i < t.rec.size(); ++i)
                if (t.rec[i] < 0.49f) { stayAlways = false; break; }
            const float stepAtEnd = maxStep(t.rec, runOutAt - 2 * BLOCK, runOutAt + 2 * BLOCK);
            printf("  (3) Stay always heard=%d; largest step around the run-out %.6f\n",
                   (int)stayAlways, stepAtEnd);
            CHECK(t.waits > 0,
                  "QBX-454 (3): the pump WAITS for the worker while the RT has a block queued");
            CHECK(t.runOutFades == 1 && t.starved == 0 && t.cancelled,
                  "QBX-454 (3): ...then plays the last published block FADED OUT (the run-out "
                  "fallback) and cancels the tail");
            CHECK(stayAlways && stepAtEnd < 0.01f,
                  "QBX-454 (3): the staying member never goes without, and the departing one "
                  "goes out under the fade (largest step under 0.01)");
        }
        // (4)/(6)/(7)/(8) QBX-481 (playback inv. 31): A SEEK OR A WRAP WHILE
        // THE WORKER STILL HOLDS THE DEPARTING MEMBER RESTARTS THE TAIL at the
        // new position. QBX-485 (inv. 34): THE PUMP MAKES THE RESTART ITSELF,
        // before the block at the new position (the worker's block in flight
        // awaited, the member repositioned, pre-rolled and rendered two blocks
        // ahead on the pump's thread, then handed back to the worker), so the
        // RT's output from the seek on is BIT-IDENTICAL to the pump rendering
        // the departing member itself through the same seek - no come-in, no
        // fade, not one frame missing (QBX-481 allowed 3 blocks and the fade).
        // Once the monitor has CLAIMED the tail (the member released), a seek
        // TAKES IT BACK (8): announced (aboutToSeek()), with no gap either.
        // MEASURED ON MAIN 3f2ef321 ((4) as QBX-454 wrote it): the tail was
        // cancelled at the seek and none of the member was heard at the new
        // position (the qxa half, live_handback_no_doubling (D)/(W), measures
        // what that costs end to end: 38912 frames of silence).
        auto restartCase = [&](const char *tag, Opt o, bool expectRestart) {
            const Out t = run(o);
            // The reference seeks where this run did (a claimed tail's seek
            // waits for the claim, which the reference has none of).
            Opt ref = o; ref.tail = false; ref.release = false; ref.takeBack = 0;
            ref.seekWhen = t.seekFrom;
            ref.unretakeSeek = false; ref.jumpInWake = false; ref.jumpInRestart = 0;   // QBX-540
            const Out r = run(ref);
            show(tag, t);
            const std::size_t at = t.seekRec;
            std::size_t diffEarly = 0, diffLate = 0, nLate = 0;
            // The come-in window: the block at the seek, the worker's two
            // (three for a latent chain, whose restart pre-rolls first) and
            // the fade into the next.
            const std::size_t comeIn = at + 4 * (std::size_t)BLOCK;
            const std::size_t n = std::min(r.rec.size(), t.rec.size());
            for (std::size_t i = at; i < n; ++i) {
                const bool d = r.rec[i] != t.rec[i];
                if (i < comeIn) diffEarly += d ? 1 : 0;
                else {
                    ++nLate;
                    if (d && diffLate < 3)
                        printf("  %s: differs at rec %zu (seek + %zu): %.6f vs ref %.6f\n", tag, i,
                               i - at, (double)t.rec[i], (double)r.rec[i]);
                    diffLate += d ? 1 : 0;
                }
            }
            const float step = maxStep(t.rec, at + 1, n);
            const float refStep = maxStep(r.rec, at + 1, n);
            printf("  %s: seekRec=%zu (ref %zu) differ in the come-in %zu, after it %zu of %zu; "
                   "largest step after the seek %.6f (ref %.6f); restarts=%llu/%llu fadeIns=%llu\n",
                   tag, at, r.seekRec, diffEarly, diffLate, nLate, step, refStep,
                   (unsigned long long)t.restarts, (unsigned long long)t.tailRestarts,
                   (unsigned long long)t.restartFadeIns);
            printf("  %s: pump restarts %llu, rendered %llu frames of it in the restart "
                   "(%d resets), elsewhere on the pump %llu\n", tag,
                   (unsigned long long)t.pumpRestarts, (unsigned long long)t.restartFramesOnD,
                   t.restartResets, (unsigned long long)t.pumpFramesOnD);
            if (expectRestart) {
                CHECK(t.tailRestarts == 1 && t.restarts == 1 && !t.cancelled && t.cancels == 0,
                      "QBX-481: the seek / wrap RESTARTS the tail, never cancels it");
                CHECK(t.pumpRestarts == 1 && t.restartFramesOnD > 0 && t.restartFadeIns == 0,
                      "QBX-485: ...the PUMP makes the restart, on its own thread before the "
                      "block at the new position, and nothing comes in faded");
                CHECK(at == r.seekRec && nLate >= (std::size_t)( 20 * BLOCK ) && diffLate == 0,
                      "QBX-481: from the come-in on, the RT's output is BIT-IDENTICAL to the pump "
                      "rendering the departing member itself through the same seek");
                CHECK(diffEarly == 0,
                      "QBX-485: ...and from the FIRST frame after the seek too: the departing "
                      "member is not missing for one frame (seek-inside-handback-no-gap)");
                CHECK(step < 0.01f || step <= refStep + 1e-6f,
                      "QBX-481: it comes in under a fade - no step larger than the reference's own");
                CHECK(t.pumpFramesOnD == 0 && t.dResetsInPump == 0 && t.released == 0,
                      "QBX-481/485: the pump renders the departing member on no block but "
                      "inside its own restart (the worker renders the rest), and nothing "
                      "renders a released processor");
            }
            return t;
        };
        // (4) a seek forward INTO the buffer's range, the worker still rendering.
        {
            Opt k; k.seekFwd = 20 * BLOCK; k.afterBlocks = 60; k.workerFirst = 40; k.workerStep = 1;
            (void)restartCase("(4) seek forward, worker rendering", k, true);
        }
        // (6) a loop WRAP: the clock moves back, no request.
        {
            Opt k; k.seekBack = 30 * BLOCK; k.afterBlocks = 60; k.workerFirst = 40; k.workerStep = 1;
            (void)restartCase("(6) wrap back, worker rendering", k, true);
        }
        // (7) the worker DONE (Complete, not yet claimed) when the seek lands.
        {
            Opt k; k.seekFwd = 50 * BLOCK; k.afterBlocks = 110; k.seekAfter = 6;
            k.workerFirst = 400; k.workerStep = 64;
            const Out t = restartCase("(7) seek, tail complete", k, true);
            CHECK(t.complete,
                  "QBX-481 (7): the restarted tail completes again (the claim then hands it back)");
        }
        // (7h) QBX-485: CI'S ORDER, deterministically. The tail is complete
        // when the seek comes; the monitor is told of the seek first
        // (aboutToSeek(): the claim HELD) and its poll tries the claim before
        // the pump sees the jump. MEASURED ON MAIN e123e03b (CI's log of
        // live_handback_no_doubling): the claim won, the members went back to
        // the freeze path, and the pump ended the tail at the jump (0
        // restarts, 1 cancel). Held, the claim fails and the pump restarts it.
        {
            Opt k; k.seekFwd = 50 * BLOCK; k.afterBlocks = 110; k.seekAfter = 6;
            k.workerFirst = 400; k.workerStep = 64; k.claimRace = true;
            const Out t = restartCase("(7h) the claim raced by an announced seek", k, true);
            printf("  (7h) the claim inside the race: %d (1 = it won)\n", t.claimTriedInRace);
            CHECK(t.claimTriedInRace == 0,
                  "QBX-485 (7h): a seek announced before the pump sees it HOLDS the claim: the "
                  "monitor cannot hand the members back under it");
        }
        // (8) CLAIMED before the seek (released to the freeze path).
        // MEASURED ON MAIN cdca4281 (QBX-481's (8)): the seek ENDED the tail -
        // cancelled, none of it played at the new position, the departing
        // member silent until its re-summed page landed. QBX-485 (the
        // author's seek-after-handback-claim-takes-tail-back): the seek TAKES
        // IT BACK. (8) announced, as SApplication does (the monitor's
        // aboutToSeek() re-owns the member and moves the tail on before the
        // engine jumps): the pump restarts it at the seek - no gap, bit for bit
        // the pump's own run. (8l) a WRAP after the claim the pump does NOT
        // see coming (a cycle of 8 blocks, under twice the wrap window - the
        // same fallback as a monitor answering after the wrap): the pump asks
        // at the wrap, the
        // monitor answers at its next poll (one block here), and the restart
        // comes in FADED where it is made - the blocks in between go without
        // the member. QBX-485's (8w) was that, for every wrap; QBX-487's (8w)
        // below sees the wrap coming.
        {
            Opt k; k.seekFwd = 20 * BLOCK; k.afterBlocks = 60; k.seekAfter = 2;
            k.workerFirst = 400; k.workerStep = 64; k.release = true; k.takeBack = 1;
            const Out t = restartCase("(8) seek after the claim, taken back", k, true);
            printf("  (8) released at the seek=%d; take-back asks %llu, take-backs %llu (late %llu)\n",
                   (int)t.releasedAtSeek, (unsigned long long)t.takeBackAsks,
                   (unsigned long long)t.takeBacks, (unsigned long long)t.lateTakeBacks);
            CHECK(t.releasedAtSeek && t.lateTakeBacks == 0,
                  "QBX-485 (8): the tail was CLAIMED (its member released) when the seek came, "
                  "and was taken back before the jump - no late come-in");
        }
        {
            Opt k; k.seekBack = 8 * BLOCK; k.afterBlocks = 70; k.cycleEnd = 8; k.cycleLen = 8;
            k.workerFirst = 400; k.workerStep = 64; k.release = true; k.takeBack = 2;
            k.takeBackDelay = 1;
            const Out t = run(k);
            Opt ref = k; ref.tail = false; ref.release = false; ref.takeBack = 0;
            ref.seekWhen = t.seekFrom;
            const Out r = run(ref);
            show("(8l) wrap after the claim, not seen coming", t);
            const std::size_t at = t.seekRec;
            const std::size_t n = std::min(r.rec.size(), t.rec.size());
            // Restarted LATE, the member is chased where the restart is made:
            // a note held past the 4 s pre-roll cap is chased from the cap
            // (QBX-445), so its copy runs `shift` behind the reference's,
            // which chased at the wrap - frame for frame the same signal.
            std::size_t shift = (std::size_t)-1, diffAfter = 0;
            for (std::size_t k = 0; k <= 8 * (std::size_t)BLOCK && shift == (std::size_t)-1; k += BLOCK) {
                bool same = at + k + 4 * BLOCK < n;
                for (std::size_t q = at + k + 4 * BLOCK; same && q < n; ++q)
                    if (t.rec[q] != r.rec[q - k]) same = false;
                if (same) shift = k;
            }
            std::size_t alone = 0;   // frames of the staying member alone after the wrap
            for (std::size_t q = at; q < n && std::fabs(t.rec[q] - 0.5f) < 1e-6f; ++q) ++alone;
            const float step = maxStep(t.rec, at + 1, n), refStep = maxStep(r.rec, at + 1, n);
            printf("  (8l) the member absent for %zu frames after the wrap, then its own run "
                   "%lld frames behind the reference's chase; take-back asks %llu, take-backs "
                   "%llu (late %llu); largest step %.6f (ref %.6f)\n",
                   alone, shift == (std::size_t)-1 ? -1LL : (long long)shift,
                   (unsigned long long)t.takeBackAsks, (unsigned long long)t.takeBacks,
                   (unsigned long long)t.lateTakeBacks, step, refStep);
            (void)diffAfter;
            CHECK(t.releasedAtSeek && t.takeBackAsks == 1 && t.takeBacks == 1 && !t.cancelled &&
                  t.cancels == 0 && t.wrapHoldsAtSeek == 0 && t.wrapAsks == 0,
                  "QBX-485/487 (8l): a wrap after the claim (a loop too short to see coming: no hold, no ask ahead) does not end the tail: the pump ASKS "
                  "for the member back and restarts the tail once it is taken back");
            CHECK(shift != (std::size_t)-1 && n - at >= (std::size_t)( 20 * BLOCK ),
                  "QBX-485 (8l): ...and from its come-in on the member plays on, frame for frame "
                  "its own chased run");
            CHECK(alone <= (std::size_t)( 2 * BLOCK ) && t.lateTakeBacks == 1,
                  "QBX-485 (8l): the member goes without for at most the monitor's answer (one "
                  "block here) and the block it is restarted in, then comes in faded");
            CHECK(step < 0.01f || step <= refStep + 1e-6f,
                  "QBX-485 (8l): it comes in under a fade - no step");
            CHECK(t.pumpFramesOnD == 0 && t.dResetsInPump == 0 && t.released == 0,
                  "QBX-485 (8l): the pump renders the member only inside its restart, and "
                  "nothing renders a released processor");
        }
        // (8w)/(8n)/(8x) QBX-487 (playback inv. 34 as amended; the author's
        // seek-inside-handback-no-gap): A WRAP SEEN COMING. The clock carries
        // the cycle end (twSpeaker::setCycle() puts it there), so the pump
        // knows the wrap LiveGraphPump::kWrapWindowMs ahead.
        // MEASURED ON MAIN 03c68f43 ((8w) as QBX-485 wrote it, (8l) above):
        // the member absent 2048 frames after the wrap, then faded in.
        // (8w) the tail claimed long before the cycle end: the pump asks for
        // the member back AHEAD of the wrap, the monitor answers one block
        // later (still before it), and the wrap's restart is a seek's - the
        // RT's output BIT-IDENTICAL to the pump rendering the member itself
        // through the same wrap, from the first frame after it.
        {
            Opt k; k.seekBack = 30 * BLOCK; k.afterBlocks = 80; k.cycleEnd = 30;
            k.workerFirst = 400; k.workerStep = 64; k.release = true; k.takeBack = 2;
            k.takeBackDelay = 1;
            const Out t = restartCase("(8w) wrap after the claim, seen coming", k, true);
            printf("  (8w) released at the wrap=%d; wrap asks %llu, take-backs %llu (late %llu / "
                   "%llu), wrap holds %llu, no-shows %llu\n",
                   (int)t.releasedAtSeek, (unsigned long long)t.wrapAsks,
                   (unsigned long long)t.tailTakeBacksN, (unsigned long long)t.lateTakeBacks,
                   (unsigned long long)t.tailLateTB, (unsigned long long)t.wrapHolds,
                   (unsigned long long)t.wrapNoShows);
            CHECK(t.claims == 1 && t.wrapAsks == 1 && t.tailTakeBacksN == 1 &&
                  t.lateTakeBacks == 0 && t.tailLateTB == 0 && t.wrapNoShows == 0,
                  "QBX-487 (8w): the tail was CLAIMED long before the cycle end; the pump asked "
                  "for the member back AHEAD of the wrap and the monitor took it back before it "
                  "- no late take-back");
        }
        // (8n) the claim due NEAR the cycle end (inside the window): the WRAP
        // HOLD keeps the monitor from claiming it, the wrap finds the member
        // the tail's and the pump restarts it there - bit-identical, and no
        // take-back at all.
        {
            Opt k; k.seekBack = 30 * BLOCK; k.afterBlocks = 60; k.cycleEnd = 6;
            k.workerFirst = 400; k.workerStep = 64; k.release = true;
            const Out t = restartCase("(8n) the claim held for a wrap seen coming", k, true);
            printf("  (8n) released at the wrap=%d; claims tried while held %d, wrap holds %llu "
                   "before the wrap, take-backs %llu\n", (int)t.releasedAtSeek, t.heldClaimTries,
                   (unsigned long long)t.wrapHoldsAtSeek, (unsigned long long)t.tailTakeBacksN);
            CHECK(!t.releasedAtSeek && t.heldClaimTries > 0 && t.wrapHoldsAtSeek == 1 &&
                  t.tailTakeBacksN == 0,
                  "QBX-487 (8n): inside the wrap window the claim is HELD (tried, refused) until "
                  "the wrap's restart: nothing to take back");
        }
        // (8x) the take-back made AHEAD of a wrap that never comes (the cycle
        // switched off inside the window): the pump UNRETAKES the tail (the
        // old buffer complete again, which nobody rendered meanwhile) and the
        // monitor claims it again - the member never goes without: the RT's
        // output is bit-identical to the pump rendering it with no wrap.
        {
            Opt k; k.afterBlocks = 60; k.cycleEnd = 30; k.cycleOffAt = 26;
            k.workerFirst = 400; k.workerStep = 64; k.release = true; k.takeBack = 2;
            k.takeBackDelay = 1; k.reclaim = true;
            const Out t = run(k);
            Opt ref = k; ref.tail = false; ref.release = false; ref.takeBack = 0; ref.reclaim = false;
            const Out r = run(ref);
            show("(8x) a wrap that never came", t);
            const std::size_t n = std::min(r.rec.size(), t.rec.size());
            std::size_t diff = 0;
            for (std::size_t i = 0; i < n; ++i) diff += r.rec[i] != t.rec[i] ? 1 : 0;
            printf("  (8x) wrap asks %llu, take-backs %llu, no-shows %llu, claims %d, released at "
                   "the end %d; %zu of %zu frames differ from the reference\n",
                   (unsigned long long)t.wrapAsks, (unsigned long long)t.tailTakeBacksN,
                   (unsigned long long)t.wrapNoShows, t.claims, (int)t.releasedAtEnd, diff, n);
            CHECK(t.wrapAsks == 1 && t.tailTakeBacksN == 1 && t.wrapNoShows == 1 && t.claims == 2 &&
                  t.releasedAtEnd && !t.cancelled && t.cancels == 0,
                  "QBX-487 (8x): the wrap a take-back was made for never came: the tail is "
                  "unretaken (Complete again) and handed back once more, never cancelled");
            CHECK(n >= (std::size_t)( 50 * BLOCK ) && diff == 0,
                  "QBX-487 (8x): ...and the member never goes without: bit-identical to the pump "
                  "rendering it throughout");
            CHECK(t.pumpFramesOnD == 0 && t.restartFramesOnD == 0 && t.released == 0,
                  "QBX-487 (8x): no one renders the member while it waits (no restart was made), "
                  "and nothing renders a released processor");
        }
        // (8u) QBX-540 (playback inv. 34 (1), [NC-34.3]): A TAKE-BACK
        // aboutToSeek() MAKES WHILE THE PUMP WITHDRAWS AN ASK. The tail
        // claimed long before the cycle end; the pump asks for the member
        // back ahead of the wrap, the monitor does not answer (its poll is
        // late), and the cycle is switched off inside the window: the pump
        // WITHDRAWS the ask (Released, nothing taken back yet). Then a seek is
        // announced: aboutToSeek() takes the member back (Restart, no
        // position), and the pump's next wake - out of the window, not the
        // seek's - UNRETAKES it too (Complete, the old buffer as it was); the
        // monitor's seeked() holds the claim, and the seek restarts the tail
        // from Complete, as a seek before the claim: bit-identical to the pump
        // rendering the member through the same seek. Why stepped, not a sweep
        // cell: the sweep's wrap carries no cycle end on the clock (plan 61
        // §7 sweep-model-limits), so anticipateWrap() - the ask and its
        // withdrawal - never runs in it.
        {
            Opt k; k.afterBlocks = 100; k.cycleEnd = 30; k.cycleOffAt = 26;
            k.workerFirst = 400; k.workerStep = 64; k.release = true; k.takeBack = 2;
            k.takeBackDelay = 1000;   // the monitor never answers the ask
            k.unretakeSeek = true; k.seekFwd = 20 * BLOCK;
            k.seekWhen = NF + 16 * (std::int64_t)BLOCK + 30 * (std::int64_t)BLOCK;
            const Out t = restartCase("(8u) a take-back while the pump withdraws an ask", k, true);
            printf("  (8u) took back %d; state at the seek %d (Complete %d); wrap asks %llu, "
                   "no-shows %llu, take-backs %llu (late %llu)\n",
                   (int)t.unretakeTookBack, t.stateAtSeek, (int)twLiveTail::State::Complete,
                   (unsigned long long)t.wrapAsks, (unsigned long long)t.wrapNoShows,
                   (unsigned long long)t.tailTakeBacksN, (unsigned long long)t.lateTakeBacks);
            CHECK(t.unretakeTookBack && t.wrapAsks == 1 && t.tailTakeBacksN == 1 &&
                  t.wrapNoShows == 2 && t.stateAtSeek == (int)twLiveTail::State::Complete,
                  "QBX-540 (8u): the ask withdrawn (Released, the cycle off), the take-back "
                  "aboutToSeek() made then is UNRETAKEN too: the seek finds the tail Complete");
            CHECK(t.lateTakeBacks == 0 && t.takeBackAsks == 0,
                  "QBX-540 (8u): ...and restarts it from there as a seek before the claim: no "
                  "ask at the seek, no late take-back");
        }
        // (11a)/(11b) QBX-540 (playback inv. 34 (6), [NC-34.8]): THE TWO
        // DEFENSIVE GUARDS AT AN UNTICKETED SEEK (a re-root's seek, a caller
        // that moves the engine without setGlobalLocatorPos(): (a)'s rules).
        // The seek's own request reaches the pump first and keeps the queued
        // run (tailSeekExpected_); the RT's jump follows.
        // (11a) the jump lands WHILE THE PUMP RENDERS the wake that read the
        // request, so the pump's own work ends past it (noteOwnWorkEnded()):
        // the next wake sees a jump beyond the catch-up bound but within it of
        // the pump's own work - QBX-453's excused catch-up, were it not that
        // seek. It is never excused: a reposition, the tail restarted at the
        // seek on the pump, bit-identical to the pump rendering the member.
        {
            Opt k; k.seekFwd = 20 * BLOCK; k.afterBlocks = 60; k.workerFirst = 40; k.workerStep = 1;
            k.jumpInWake = true;
            const Out t = restartCase("(11a) an unticketed seek's jump inside the pump's wake", k, true);
            printf("  (11a) the jump made inside the wake: %d; catch-ups %llu, repositions %llu\n",
                   (int)t.hookFired, (unsigned long long)t.catchUps,
                   (unsigned long long)t.repositions);
            CHECK(t.hookFired && t.catchUps == 0,
                  "QBX-540 (11a): the jump after an unticketed seek's own request is never "
                  "excused into a catch-up, though the pump's own work ended past it");
        }
        // (11b) the pump's ask after a wrap it did not see coming, an
        // unticketed seek's own request before the monitor answers, and the
        // RT's jump (forward 20 blocks) landing INSIDE the restart the answer
        // lets the pump make: the restart renders its two blocks and stops -
        // never on to the jumped clock (which would be the old timeline's
        // frames, rendered on the live thread for nothing); the pump's next
        // wake restarts the tail at the seek. Why stepped, not a sweep cell
        // for (11a) and (11b): the sweep's seek requests AFTER its jump (the
        // product's unticketed order is the request first), and both guards
        // act only when the jump lands inside a chosen pump step - a
        // position relative to the pump's own work the sweep's generated
        // events do not choose.
        {
            Opt k; k.seekBack = 8 * BLOCK; k.afterBlocks = 90; k.cycleEnd = 8; k.cycleLen = 8;
            k.workerFirst = 400; k.workerStep = 64; k.release = true; k.takeBack = 2;
            k.takeBackDelay = 2; k.jumpInRestart = 20 * BLOCK;
            const Out t = run(k);
            show("(11b) an unticketed seek's jump inside the pump's restart", t);
            printf("  (11b) the jump made inside the restart: %d (at %lld); the restart's reach "
                   "%lld frames; pump restarts %llu, take-backs %llu (late %llu)\n",
                   (int)t.hookFired, (long long)t.restartAt, (long long)t.restartReach,
                   (unsigned long long)t.pumpRestarts, (unsigned long long)t.takeBacks,
                   (unsigned long long)t.lateTakeBacks);
            CHECK(t.hookFired && t.takeBacks == 1 && t.restartReach >= 2 * (std::int64_t)BLOCK &&
                  t.restartReach <= 3 * (std::int64_t)BLOCK,
                  "QBX-540 (11b): a restart made after an unticketed seek's own request does "
                  "not render on past a clock that jumped by more than the catch-up bound");
            CHECK(t.pumpRestarts == 2 && !t.cancelled && t.cancels == 0,
                  "QBX-540 (11b): ...the pump's next wake restarts the tail at the seek, "
                  "never cancelled");
        }
        // (9) QBX-481: a LATENT departing chain (the instrument into the CLAP
        // latency fixture, 1000 frames; Stay aligned to it): the worker
        // pre-rolls the chain at the restart (inv. 24's formula, own latency
        // plus alignment), so from the come-in on the output is the pump's own
        // through the seek, bit for bit - not 1000 frames of an empty insert.
        {
            Opt k; k.seekFwd = 20 * BLOCK; k.afterBlocks = 60; k.workerFirst = 40; k.workerStep = 1;
            k.latent = true;
            (void)restartCase("(9) seek, latent departing chain", k, true);
        }
        // (10) QBX-485: THE COST OF THE PUMP'S RESTART. A 27x-realtime
        // departing instrument (HeavyGen, its cost charged to the clock when
        // the PUMP renders it), the seek while the worker renders it: the
        // pump now repositions and pre-rolls it (4 s cap) on its own thread at
        // the seek - what it costs the pump when the track is still ARMED
        // (the reference: the pump renders it throughout, its seek chase
        // included). The staying track may go dark no longer than there.
        {
            Opt k; k.heavy = 27.0; k.seekFwd = 20 * BLOCK; k.afterBlocks = 80;
            k.workerFirst = 40; k.workerStep = 1;
            const Out t = run(k);
            Opt ref = k; ref.tail = false; ref.seekWhen = t.seekFrom;
            const Out r = run(ref);
            show("(10) heavy 27x seek", t);
            auto dark = [&](const Out &o) {
                std::int64_t d = 0;
                for (std::size_t i = o.seekRec; i + BLOCK <= o.rec.size(); i += BLOCK)
                    if (o.rec[i + BLOCK - 1] < 0.49f) d += BLOCK;
                return d;
            };
            const std::int64_t dt = dark(t), dr = dark(r);
            printf("  (10) Stay dark after the seek: %lld frames with the tail restarted on the "
                   "pump, %lld with the track armed (the pump's own chase); restart rendered "
                   "%llu frames on the pump\n", (long long)dt, (long long)dr,
                   (unsigned long long)t.restartFramesOnD);
            CHECK(t.pumpRestarts == 1 && dt <= dr,
                  "QBX-485 (10): the pump's restart of a heavy departing instrument costs the "
                  "staying track no more than the same seek with the track armed");
            CHECK(!t.cancelled && t.cancels == 0 && t.starved == 0 && t.runOutFades == 0,
                  "QBX-485 (10): ...and the tail goes on after it: the restart renders past "
                  "where the clock moved meanwhile, so the catch-up does not run it out");
        }
        // (5) a heavy departing instrument handed to a freeze path that renders it.
        {
            Opt h; h.heavy = 27.0; h.freeze = true; h.afterBlocks = 160;
            const Out t = run(h);
            show("(5) heavy 27x + freeze path", t);
            bool stayAlways = true;
            std::int64_t stayDark = 0;
            for (std::size_t i = 0; i + BLOCK <= t.rec.size(); i += BLOCK)
                if (t.rec[i + BLOCK - 1] < 0.49f) { stayAlways = false; stayDark += BLOCK; }
            printf("  (5) Stay dark %lld frames\n", (long long)stayDark);
            CHECK(t.pumpFramesOnD == 0 && t.dResetsInPump == 0 && t.released == 0,
                  "QBX-454 (5): the pump never renders (nor re-chases) the departing heavy "
                  "instrument after the hand-off, released or not");
            CHECK(stayAlways && t.stayResets == 0 && t.repositions == 0,
                  "QBX-454 (5): the staying track is never dark, never reset, and the pump "
                  "never repositions, while the freeze path re-freezes the departing one");
            CHECK(t.complete && t.runOutFades == 0 && t.starved == 0,
                  "QBX-454 (5): the worker's tail completed and played without a run-out");
        }
    }

    // QBX-506 (plan 61 M7): one live worker job, on its own.
    runQbx506Job();

    // QBX-501 (plan 61 M3): a second live arrival joins the running join.
    runQbx501(env);

    // QBX-503 (plan 61 M4b): a shrink's skipped range keeps its material.
    runQbx503(env);

    // QBX-504 (plan 61 M5): the generator history is its own-output record.
    runQbx504(env);

    // QBX-535: a shrink's skipped range does not consume the live source.
    runQbx535(env);

    // QBX-505 (plan 61 M6): the rendered-ahead buffers are records.
    runQbx505(env);

    // QBX-544 (plan 61 §3.7): the seek run's not-ready cases, forced.
    runQbx544(env);

    // QBX-542 (plan 61 O8): the pump's adoption wait on the tail's worker, counted.
    runQbx542(env);

    // QBX-499 (plan 61 M1, playback inv. 38): over EVERY case above, the
    // pumps' owner tables agreed with the masks at the end of every wake, and
    // no adopted plan held two tracks of one identity.
    CHECK(LiveGraphPump::ownerShadowDisagreementsTotal() == 0,
          "QBX-499: the owner table never disagreed with the masks (shadow mode)");
    CHECK(LiveGraphPump::ownerIdentityDuplicatesTotal() == 0,
          "QBX-499: no adopted plan held a duplicate track identity");
    printf("QBX-499: owner table shadow disagreements %llu, identity duplicates %llu\n",
           (unsigned long long)LiveGraphPump::ownerShadowDisagreementsTotal(),
           (unsigned long long)LiveGraphPump::ownerIdentityDuplicatesTotal());

    printf(failures ? "\n%d FAILURE(S)\n" : "\nall playback tests passed\n",
           failures);
    return failures ? 1 : 0;
}
