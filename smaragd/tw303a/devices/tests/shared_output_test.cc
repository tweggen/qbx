// tw/devices module test: WHOSE render callback a shared output device runs
// (QBX-456, devices CONTRACT inv. 25 as amended).
//
// On ASIO every facade shares ONE AsioDevice with ONE render callback. Before
// QBX-456 that callback was whatever had been installed last, and
// AsioBackend re-applied its own only at openDevice(), so after "Measure round
// trip" the speaker's next Play started the shared device with the closed
// measurement's stack lambda installed: SIGSEGV on the driver thread.
//
// AsioDevice and AsioBackend are Windows-only and never compiled here. What
// they share with this test is `shared_output.h`: AsioBackend's open/close/
// start/stop/setRenderCallback ARE SharedDeviceOutput's attach/detach/start/
// stop/setCallback, and AsioDevice's choice of callback IS SharedRenderSlot's.
// The fake device below models the rest of AsioDevice that matters here: one
// installed callback, a start refcount shared with the input facade, and a
// "bufferSwitch" (pump) that calls the installed callback while started.
//
// Measures nothing wall-clock and opens no device: NOT RUN_SERIAL.

#include "shared_output.h"

#include <cstdio>
#include <memory>
#include <vector>

static int failures = 0;
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (cond) { printf("ok   %s\n", msg); }                             \
        else      { printf("FAIL %s\n", msg); ++failures; }                 \
    } while (0)

using namespace audio;

namespace {

// AsioDevice, as far as the callback is concerned.
class FakeSharedDevice {
public:
    int startRef()
    {
        if (failNextStart) { failNextStart = false; return -1; }
        ++refs;
        return 0;
    }
    int stopRef()
    {
        if (refs > 0) --refs;
        return 0;
    }
    void setOutputCallback(const void *owner, RenderCallback cb)
    {
        slot.set(owner, std::move(cb));
        reconcile();
    }
    void setOutputStarted(const void *owner, bool started)
    {
        slot.setStarted(owner, started);
        reconcile();
    }
    void removeOutput(const void *owner)
    {
        slot.remove(owner);
        reconcile();
    }

    // One bufferSwitch: what the output half emits, or -1 when the driver is
    // not running. Silence (no callback) reads 0.
    float pump()
    {
        if (refs <= 0) return -1.0f;
        float buf[2 * 8] = {};
        if (installed) installed(buf, 8, 2);
        return buf[0];
    }

    bool hasCallback() const { return (bool) installed; }

    SharedRenderSlot slot;
    int  refs = 0;
    bool failNextStart = false;
    int  installsWhileRunning = 0;
    int  installs = 0;

private:
    void reconcile()
    {
        slot.reconcile([this](const RenderCallback &cb) {
            ++installs;
            if (refs > 0) ++installsWhileRunning;
            installed = cb;
        });
    }

    RenderCallback installed;
};

using Facade = SharedDeviceOutput<FakeSharedDevice>;

// A callback that writes `v` everywhere and counts its calls.
RenderCallback writes(float v, int *calls = nullptr)
{
    return [v, calls](float *out, std::size_t frames, std::uint32_t ch) -> std::size_t {
        for (std::size_t i = 0; i < frames * ch; ++i) out[i] = v;
        if (calls) ++*calls;
        return frames;
    };
}

constexpr float SPEAKER  = 1.0f;
constexpr float LOOPBACK = 2.0f;

// --- 1. the reported crash ---------------------------------------------------

// The measurement exactly as SOptionsDialog::onMeasureLoopback + runLoopback
// drive it on ASIO, with the speaker's facade open (not started) beside it.
// `clear`: runLoopback clears its callback on return (QBX-456's other half).
// `close`: the dialog closes its facade.
void measureThenPlay(bool clear, bool close, const char *label)
{
    auto dev = std::make_shared<FakeSharedDevice>();

    Facade speaker;
    speaker.attach(dev);
    speaker.setCallback(writes(SPEAKER));

    int loopCalls = 0;
    auto dialog = std::make_unique<Facade>();
    dialog->attach(dev);
    dialog->setCallback(writes(LOOPBACK, &loopCalls));

    // INPUT FIRST (runLoopback's start order): the input facade's start
    // reference is what starts the driver, and the loopback callback must
    // already run on that first block — output frame N and input frame N
    // simultaneous is what makes the counters' difference a latency.
    dev->startRef();
    char m[200];
    std::snprintf(m, sizeof m, "%s: the input's start runs the loopback callback from the first block", label);
    CHECK(dev->pump() == LOOPBACK, m);
    CHECK(dialog->start() == 0, "the loopback output starts");
    CHECK(dev->pump() == LOOPBACK, "...and keeps running the loopback callback");
    dialog->stop();
    dev->stopRef();                                   // input->stopCapture()
    if (clear) dialog->setCallback(nullptr);
    if (close) dialog.reset();                        // be->closeDevice() + ~be

    const int callsBefore = loopCalls;
    CHECK(speaker.start() == 0, "the speaker starts");
    std::snprintf(m, sizeof m, "%s: the speaker's Play runs ITS callback, not the measurement's", label);
    CHECK(dev->pump() == SPEAKER, m);
    std::snprintf(m, sizeof m, "%s: the measurement's callback never runs after the measurement", label);
    CHECK(loopCalls == callsBefore, m);
    speaker.stop();
}

void testReportedCrash()
{
    printf("\n--- 1. measure round trip, then Play ---\n");
    measureThenPlay(true,  true,  "cleared and closed");
    measureThenPlay(false, true,  "closed, not cleared");
    measureThenPlay(true,  false, "cleared, not closed");
    // The heart of it: a second facade's startOutput runs ITS callback even
    // though the measurement's was installed LAST and is still registered.
    measureThenPlay(false, false, "neither cleared nor closed");
}

// --- 2. starting from refcount 0 swaps with the stream stopped ----------------

void testStartSwapsWhileStopped()
{
    printf("\n--- 2. the start's swap happens with the stream stopped ---\n");
    auto dev = std::make_shared<FakeSharedDevice>();
    Facade a, b;
    a.attach(dev);
    a.setCallback(writes(SPEAKER));
    b.attach(dev);
    b.setCallback(writes(LOOPBACK));       // installed last, so it is current

    dev->installsWhileRunning = 0;
    CHECK(a.start() == 0, "a starts from refcount 0");
    CHECK(dev->pump() == SPEAKER, "a's callback runs");
    CHECK(dev->installsWhileRunning == 0,
          "a's callback was installed BEFORE the start reference (asio_device.h: swap only while stopped)");
    a.stop();
    CHECK(dev->refs == 0, "a's stop gives its reference back");
    CHECK(dev->installsWhileRunning == 0,
          "a's stop changed the selection AFTER the stream stopped");
}

// --- 3. a facade that is not started does not steal a running stream ---------

void testNoSteal()
{
    printf("\n--- 3. a running facade keeps its stream; a stopped one gives it back ---\n");
    auto dev = std::make_shared<FakeSharedDevice>();
    Facade speaker, other;
    speaker.attach(dev);
    speaker.setCallback(writes(SPEAKER));
    CHECK(speaker.start() == 0, "the speaker runs (the live lane holds the device)");

    other.attach(dev);
    other.setCallback(writes(LOOPBACK));
    CHECK(dev->pump() == SPEAKER,
          "a facade that SETS a callback without starting does not take the running stream");

    CHECK(other.start() == 0, "the second facade starts");
    CHECK(dev->pump() == LOOPBACK, "the most recently started facade's callback runs");
    other.stop();
    CHECK(dev->refs == 1, "the speaker still holds the device");
    CHECK(dev->pump() == SPEAKER, "its stop hands the stream BACK to the speaker");
    other.detach();
    CHECK(dev->pump() == SPEAKER, "...and its close leaves it there");
    speaker.stop();
}

// --- 4. a started facade with no callback plays silence -----------------------

void testStartedWithoutCallbackIsSilent()
{
    printf("\n--- 4. a started facade without a callback runs silence ---\n");
    auto dev = std::make_shared<FakeSharedDevice>();
    Facade speaker, bare;
    speaker.attach(dev);
    speaker.setCallback(writes(SPEAKER));
    bare.attach(dev);
    CHECK(bare.start() == 0, "a facade with no callback starts");
    CHECK(dev->pump() == 0.0f, "it plays silence, not another facade's callback");
    bare.stop();
}

// --- 5. a closed facade leaves nothing behind ---------------------------------

void testDetachRemoves()
{
    printf("\n--- 5. close removes a facade's callback from the device ---\n");
    auto dev = std::make_shared<FakeSharedDevice>();
    {
        Facade f;
        f.attach(dev);
        f.setCallback(writes(LOOPBACK));
        CHECK(dev->hasCallback(), "an open facade's callback is installed");
        CHECK(dev->slot.registered(&f), "...and registered");
        f.detach();
        CHECK(!dev->slot.registered(&f), "closing deregisters it");
        CHECK(!dev->hasCallback(), "closing the only facade leaves NO callback on the device");
    }
    {
        auto f = std::make_unique<Facade>();
        f->attach(dev);
        f->setCallback(writes(LOOPBACK));
        CHECK(f->start() == 0, "a facade starts");
        f.reset();                                     // destroyed while started
        CHECK(dev->refs == 0, "destroying a started facade gives its reference back");
        CHECK(dev->slot.size() == 0 && !dev->hasCallback(),
              "...and takes its callback with it");
    }
}

// --- 6. the record start (input first) still runs the speaker ------------------

void testInputFirstRunsLatestSetter()
{
    printf("\n--- 6. with no facade started, the latest setter's callback runs ---\n");
    auto dev = std::make_shared<FakeSharedDevice>();
    Facade speaker;
    speaker.attach(dev);
    speaker.setCallback(writes(SPEAKER));
    dev->startRef();                                   // an AsioInput starts first
    CHECK(dev->pump() == SPEAKER,
          "an input-first start runs the open speaker's callback (main's behaviour, kept)");
    CHECK(speaker.start() == 0, "the speaker joins the running stream");
    CHECK(dev->pump() == SPEAKER, "...without a swap of a different callback");
    speaker.stop();
    dev->stopRef();
}

// --- 7. a failed start reverts ------------------------------------------------

void testFailedStartReverts()
{
    printf("\n--- 7. a failed start leaves the selection as it was ---\n");
    auto dev = std::make_shared<FakeSharedDevice>();
    Facade a, b;
    a.attach(dev);
    a.setCallback(writes(SPEAKER));
    CHECK(a.start() == 0, "a starts");
    b.attach(dev);
    b.setCallback(writes(LOOPBACK));
    dev->failNextStart = true;
    CHECK(b.start() != 0, "b's start fails");
    CHECK(!b.started(), "b does not count as started");
    CHECK(dev->pump() == SPEAKER, "a's callback still runs");
    a.stop();
}

}  // namespace

int main()
{
    testReportedCrash();
    testStartSwapsWhileStopped();
    testNoSteal();
    testStartedWithoutCallbackIsSilent();
    testDetachRemoves();
    testInputFirstRunsLatestSetter();
    testFailedStartReverts();

    if (failures) {
        printf("\n%d FAILED\n", failures);
        return 1;
    }
    printf("\nall passed\n");
    return 0;
}
