// tw/record: runLoopback leaves no render callback behind (QBX-456).
//
// The author's crash: after Options > "Measure round trip" on ASIO, the next
// Play segfaulted on the driver thread inside the measurement's render lambda
// (loopback_runner.cc, the probe write). runLoopback had installed a callback
// capturing three of its stack locals BY REFERENCE and never removed it; on
// ASIO the device is shared, so the speaker's next start ran it against a dead
// frame.
//
// Gated here with a deterministic fake duplex device (no threads, no clock):
// the fake input's read() pumps the fake output's callback and feeds its first
// channel back `kDelay` frames late, like a cable. Two claims:
//
//   1. On EVERY return — success and each error after the install — the
//      backend holds NO callback, and the refusals before the run install
//      none.
//   2. The callback it installed owns the run's state: a copy that outlives
//      the run (WinMultiBackend keeps one to carry across a route change)
//      still emits the probe at the right frame afterwards, which a lambda
//      pointing into the dead stack frame cannot do.
//
// And one about WORDING (QBX-462): every error that names an input names it
// as the Options dialog's picker does, FROM 1 ("Input 9"), never as the
// 0-based channel index the runner is handed. Before it, picking "Input 9"
// on a device without it said "no channel 8".

#include "tw/record/loopback_runner.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { printf("ok   %s\n", msg); }                             \
        else      { printf("FAIL %s\n", msg); ++failures; }                 \
    } while (0)

using namespace audio;

namespace {

constexpr std::uint32_t kRate  = 48000;
constexpr std::uint32_t kOutCh = 2;
constexpr std::uint32_t kInCh  = 2;
constexpr std::uint32_t kDelay = 300;     // the cable's round trip, in frames

struct FakeDuplex {
    bool outputRunning = false;
    bool inputRunning  = false;
    bool deadOutput    = false;   // the output stream never calls back
    bool cable         = true;    // false: the capture is silence
    std::size_t outBlock = 256;   // frames per output callback
    std::vector<float> line;      // output channel 0, as emitted
    std::uint64_t inPos = 0;
};

class FakeBackend : public AudioBackend {
public:
    explicit FakeBackend(FakeDuplex &d) : d_(d) {}

    int  openDevice(const std::string &, std::uint32_t) override { open_ = true; return 0; }
    int  closeDevice() override { open_ = false; return 0; }
    int  startOutput() override
    {
        if (failStart) return -1;
        d_.outputRunning = true;
        return 0;
    }
    int  stopOutput() override { d_.outputRunning = false; return 0; }
    bool isRunning() const override { return d_.outputRunning; }

    void setRenderCallback(RenderCallback cb) override
    {
        ++setCalls;
        if (cb) retained = cb;    // a copy that outlives the run
        cb_ = std::move(cb);
    }
    AudioConfig getConfig() const override
    {
        AudioConfig c;
        c.sampleRate = open_ ? kRate : 0;
        c.channels   = kOutCh;
        c.bufferFrames = 256;
        c.outputLatencyFrames = 100;
        return c;
    }
    std::vector<std::uint32_t> supportedRates() const override { return {kRate}; }
    std::vector<AudioDeviceInfo> enumerateDevices() const override { return {}; }
    const char *name() const override { return "fake"; }

    // One output callback, as the device's bufferSwitch would make it.
    void pumpOutput()
    {
        std::vector<float> buf(d_.outBlock * kOutCh, -9.0f);
        std::size_t n = d_.outBlock;
        if (cb_ && d_.outputRunning && !d_.deadOutput)
            n = cb_(buf.data(), d_.outBlock, kOutCh);
        else
            std::fill(buf.begin(), buf.end(), 0.0f);
        for (std::size_t f = 0; f < n; ++f) d_.line.push_back(buf[f * kOutCh]);
    }

    bool holdsCallback() const { return (bool) cb_; }

    bool open_ = true;
    bool failStart = false;
    int  setCalls = 0;
    RenderCallback retained;

private:
    FakeDuplex    &d_;
    RenderCallback cb_;
};

class FakeInput : public AudioInput {
public:
    FakeInput(FakeDuplex &d, FakeBackend &be) : d_(d), be_(be)
    {
        cfg_.sampleRate = kRate;
        cfg_.channels   = kInCh;
        cfg_.inputLatencyFrames = 120;
    }
    int openDevice(const std::string &, std::uint32_t) override { return 0; }
    int closeDevice() override { return 0; }
    int startCapture() override
    {
        if (failStart) return -1;
        d_.inputRunning = true;
        return 0;
    }
    int stopCapture() override { d_.inputRunning = false; return 0; }

    // ONE device block per read: the output is pumped first (one clock, as on
    // a full-duplex ASIO driver), then the input sees channel 0 of the output
    // `kDelay` frames late on every input channel.
    std::int32_t read(float *interleaved, std::size_t frameCount) override
    {
        if (!d_.inputRunning) return 0;
        const std::size_t n = std::min<std::size_t>(frameCount, 256);
        while (d_.line.size() < d_.inPos + n) be_.pumpOutput();
        for (std::size_t f = 0; f < n; ++f) {
            const std::uint64_t i = d_.inPos + f;
            const float v = (d_.cable && i >= kDelay) ? d_.line[i - kDelay] : 0.0f;
            for (std::uint32_t c = 0; c < kInCh; ++c) interleaved[f * kInCh + c] = v;
        }
        d_.inPos += n;
        return (std::int32_t) n;
    }
    const AudioInputConfig &getConfig() const override { return cfg_; }
    std::vector<AudioInputDeviceInfo> listDevices() const override { return {}; }
    const char *errorMessage() const override { return ""; }
    const char *backendName() const override { return "fake"; }

    bool failStart = false;

private:
    FakeDuplex      &d_;
    FakeBackend     &be_;
    AudioInputConfig cfg_;
};

LoopbackRunParams params()
{
    LoopbackRunParams p;
    p.outputDeviceId = "asio:fake";
    p.inputDeviceId  = "asio:fake";
    p.inputChannel   = 0;
    p.runFrames      = 12000;
    p.emitAtFrame    = 3000;
    return p;
}

struct Rig {
    FakeDuplex  d;
    FakeBackend be{d};
    FakeInput   in{d, be};
};

void expectNothingLeft(const Rig &r, const LoopbackRun &run, const char *path, bool installed)
{
    char m[256];
    std::snprintf(m, sizeof m, "%s: returns an error ('%s')", path, run.error.c_str());
    if (std::strcmp(path, "success") != 0) CHECK(!run.error.empty(), m);
    std::snprintf(m, sizeof m, "%s: the backend holds NO render callback afterwards", path);
    CHECK(!r.be.holdsCallback(), m);
    if (installed) {
        std::snprintf(m, sizeof m, "%s: the callback was installed, then cleared", path);
        CHECK(r.be.setCalls == 2, m);
    } else {
        std::snprintf(m, sizeof m, "%s: no callback was ever installed", path);
        CHECK(r.be.setCalls == 0, m);
    }
}

// --- 1. success ---------------------------------------------------------------

void testSuccess()
{
    printf("\n--- 1. a successful run ---\n");
    Rig r;
    const LoopbackRun run = runLoopback(&r.be, &r.in, params());
    CHECK(run.result.found, "the probe is found");
    CHECK(run.result.roundTripFrames == kDelay, "the round trip is the cable's, to the frame");
    expectNothingLeft(r, run, "success", true);
}

// --- 2. the refusals before the run -------------------------------------------

void testRefusals()
{
    printf("\n--- 2. refusals install nothing ---\n");
    {
        Rig r;
        LoopbackRunParams p = params();
        p.inputDeviceId = "asio:other";
        expectNothingLeft(r, runLoopback(&r.be, &r.in, p), "two devices", false);
    }
    {
        Rig r;
        r.be.open_ = false;
        expectNothingLeft(r, runLoopback(&r.be, &r.in, params()), "output not open", false);
    }
    {
        Rig r;
        LoopbackRunParams p = params();
        p.inputChannel = 7;
        expectNothingLeft(r, runLoopback(&r.be, &r.in, p), "no such input channel", false);
    }
}

// --- 2b. the wording names inputs from 1 (QBX-462) -----------------------------

void expectError(const LoopbackRun &run, const std::string &want, const char *what)
{
    char m[512];
    std::snprintf(m, sizeof m, "%s: error is '%s' (got '%s')", what, want.c_str(),
                  run.error.c_str());
    CHECK(run.error == want, m);
}

void testWording()
{
    printf("\n--- 2b. an input is named from 1, as the picker names it ---\n");
    {
        // Channel index 7 is the picker's "Input 8"; the fake opened 2.
        Rig r;
        LoopbackRunParams p = params();
        p.inputChannel = 7;
        expectError(runLoopback(&r.be, &r.in, p),
                    "the input device has no input 8 (it opened inputs 1 to 2)",
                    "index 7 on a 2-input device");
    }
    {
        // The boundary: index 2 == the width is the first one refused, and it
        // is "Input 3" -- an off-by-one in either direction changes the text.
        Rig r;
        LoopbackRunParams p = params();
        p.inputChannel = kInCh;
        expectError(runLoopback(&r.be, &r.in, p),
                    "the input device has no input 3 (it opened inputs 1 to 2)",
                    "index 2 (the width) on a 2-input device");
    }
    {
        // ...and index 1, "Input 2", is not refused at all.
        Rig r;
        LoopbackRunParams p = params();
        p.inputChannel = kInCh - 1;
        const LoopbackRun run = runLoopback(&r.be, &r.in, p);
        CHECK(run.result.found && run.error.empty(), "index 1 (Input 2) measures");
    }
    {
        // No cable: the refusal names the input it listened on, from 1.
        Rig r;
        r.d.cable = false;
        LoopbackRunParams p = params();
        p.inputChannel = 1;
        expectError(runLoopback(&r.be, &r.in, p),
                    "no probe found on input 2 \xE2\x80\x94 check the cable, that it "
                    "is plugged into input 2, and that the output is not muted",
                    "no cable, listening on index 1");
    }
}

// --- 3. each error after the install ------------------------------------------

void testErrorsAfterInstall()
{
    printf("\n--- 3. every error after the install clears the callback ---\n");
    {
        Rig r;
        r.in.failStart = true;
        expectNothingLeft(r, runLoopback(&r.be, &r.in, params()), "startCapture failed", true);
    }
    {
        Rig r;
        r.be.failStart = true;
        const LoopbackRun run = runLoopback(&r.be, &r.in, params());
        expectNothingLeft(r, run, "startOutput failed", true);
        CHECK(!r.d.inputRunning, "startOutput failed: the capture was stopped again");
    }
    {
        Rig r;
        r.d.deadOutput = true;
        expectNothingLeft(r, runLoopback(&r.be, &r.in, params()), "probe never emitted", true);
    }
    {
        // The output runs ahead of the capture (one 2048-frame callback per
        // device block), so the probe IS emitted but the capture ends before
        // the point it was emitted at.
        Rig r;
        r.d.outBlock = 2048;
        LoopbackRunParams p = params();
        p.runFrames   = 1000;
        p.emitAtFrame = 990;
        expectNothingLeft(r, runLoopback(&r.be, &r.in, p), "capture too short", true);
    }
    {
        Rig r;
        r.d.cable = false;
        expectNothingLeft(r, runLoopback(&r.be, &r.in, params()), "no probe in the capture", true);
    }
}

// --- 4. the callback owns its state --------------------------------------------

// Overwrites the stack region the run's frame occupied, so a callback that
// still points into it reads zeros rather than yesterday's values.
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void scribbleStack()
{
    volatile unsigned char junk[64 * 1024];
    for (std::size_t i = 0; i < sizeof junk; ++i) junk[i] = 0;
}

void testCallbackOwnsState()
{
    printf("\n--- 4. a copy that outlives the run refers to nothing that died ---\n");
    // The run ends BEFORE the probe is due: 4096 frames captured, the probe
    // planned at 8192. So the run's own state — the probe and the output
    // counter, at 4096 — is exactly what decides where a later call puts it.
    Rig r;
    LoopbackRunParams p = params();
    p.runFrames   = 4096;
    p.emitAtFrame = 8192;
    const LoopbackRun run = runLoopback(&r.be, &r.in, p);
    CHECK(!run.error.empty(), "the run ends before the probe is due (an error, as designed)");
    CHECK(!r.be.holdsCallback(), "the backend holds no callback");
    CHECK((bool) r.be.retained, "the fake kept a copy of the installed callback");
    if (!r.be.retained) return;

    scribbleStack();
    std::vector<float> out(8192 * kOutCh, -1.0f);
    r.be.retained(out.data(), 8192, kOutCh);
    const std::size_t at = 8192 - 4096;   // emitAt minus the frames already emitted
    CHECK(out[at * kOutCh] == p.probeAmplitude && out[at * kOutCh + 1] == p.probeAmplitude,
          "the copy, called after the run returned, emits the probe exactly where the run's own state puts it");
    CHECK(out[(at - 1) * kOutCh] == 0.0f, "...and silence before it");
}

}  // namespace

int main()
{
    testSuccess();
    testRefusals();
    testWording();
    testErrorsAfterInstall();
    testCallbackOwnsState();

    if (failures) {
        printf("\n%d FAILED\n", failures);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
