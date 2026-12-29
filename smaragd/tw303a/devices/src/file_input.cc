#include "file_input.h"
#include "shared_driver_emulation.h"

#include "tw/core/twlog.h"
#include "tw/core/twsyslog.h"
#include "tw/core/twutf8path.h"
#include "tw/devices/midi_out_scheduler.h"

#if defined(__APPLE__)
#  include "mac_thread_deadline.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#if defined(_WIN32)
#include <windows.h>
#include <avrt.h>
#endif

namespace audio {

namespace {

// A minimal RIFF/WAVE reader.
//
// tw_devices depends on tw/core AND NOTHING ELSE (devices CONTRACT), and that
// is worth more than the ~120 lines below: libsndfile lives behind tw_sources /
// tw_sinks, and pulling it down here to read a test fixture would make the
// platform I/O layer depend on the codec stack. The formats handled are the
// ones this repo's fixtures and renders actually produce — PCM 16/24/32 and
// IEEE float32 — and anything else is refused loudly rather than misread.
struct WavData {
    std::vector<float> samples;     // interleaved
    std::uint32_t rate = 0;
    std::uint32_t channels = 0;
    std::size_t frames = 0;
};

std::uint32_t rdU32(const unsigned char *p)
{
    return (std::uint32_t)p[0] | ((std::uint32_t)p[1] << 8) |
           ((std::uint32_t)p[2] << 16) | ((std::uint32_t)p[3] << 24);
}
std::uint16_t rdU16(const unsigned char *p)
{
    return (std::uint16_t)((std::uint32_t)p[0] | ((std::uint32_t)p[1] << 8));
}

bool readWav(const std::string &path, WavData &out, std::string &err)
{
    // UTF-8 path (the `file:<wav>` selector): widened on Windows (QBX-399).
    std::FILE *f = twFopenUtf8(path, "rb");
    if (!f) { err = "cannot open '" + path + "'"; return false; }

    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size < 44) { std::fclose(f); err = "not a WAV (too short)"; return false; }

    std::vector<unsigned char> buf((std::size_t)size);
    const std::size_t got = std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    if (got != buf.size()) { err = "short read"; return false; }

    if (std::memcmp(buf.data(), "RIFF", 4) != 0 ||
        std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        err = "not a RIFF/WAVE file";
        return false;
    }

    std::uint16_t format = 0, bits = 0, channels = 0;
    std::uint32_t rate = 0;
    const unsigned char *data = nullptr;
    std::size_t dataBytes = 0;

    std::size_t p = 12;
    while (p + 8 <= buf.size()) {
        const char *id = (const char *)&buf[p];
        const std::uint32_t sz = rdU32(&buf[p + 4]);
        const std::size_t body = p + 8;
        if (body + sz > buf.size()) break;          // truncated chunk: stop here
        if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
            format   = rdU16(&buf[body]);
            channels = rdU16(&buf[body + 2]);
            rate     = rdU32(&buf[body + 4]);
            bits     = rdU16(&buf[body + 14]);
            if (format == 0xFFFE && sz >= 40)        // WAVE_FORMAT_EXTENSIBLE
                format = rdU16(&buf[body + 24]);     // the sub-format tag
        } else if (std::memcmp(id, "data", 4) == 0) {
            data = &buf[body];
            dataBytes = sz;
        }
        p = body + sz + (sz & 1);                    // chunks are word aligned
    }

    if (!data || !channels || !rate) { err = "no fmt/data chunk"; return false; }

    const std::size_t bytesPerSample = (std::size_t)bits / 8;
    if (bytesPerSample == 0) { err = "zero bit depth"; return false; }
    const std::size_t total = dataBytes / bytesPerSample;   // samples, all channels

    out.rate = rate;
    out.channels = channels;
    out.frames = total / channels;
    out.samples.resize(out.frames * channels);

    if (format == 1 && bits == 16) {
        for (std::size_t i = 0; i < out.samples.size(); ++i) {
            const std::int16_t v =
                (std::int16_t)rdU16(data + i * 2);
            out.samples[i] = (float)v / 32768.0f;
        }
    } else if (format == 1 && bits == 24) {
        for (std::size_t i = 0; i < out.samples.size(); ++i) {
            const unsigned char *s = data + i * 3;
            std::int32_t v = (std::int32_t)((std::uint32_t)s[0] << 8 |
                                            (std::uint32_t)s[1] << 16 |
                                            (std::uint32_t)s[2] << 24);
            out.samples[i] = (float)(v >> 8) / 8388608.0f;
        }
    } else if (format == 1 && bits == 32) {
        for (std::size_t i = 0; i < out.samples.size(); ++i)
            out.samples[i] = (float)(std::int32_t)rdU32(data + i * 4) / 2147483648.0f;
    } else if (format == 3 && bits == 32) {
        std::memcpy(out.samples.data(), data, out.samples.size() * sizeof(float));
    } else {
        char msg[128];
        std::snprintf(msg, sizeof(msg),
                      "unsupported WAV encoding (format %u, %u bit)",
                      (unsigned)format, (unsigned)bits);
        err = msg;
        return false;
    }
    return true;
}

// The channel count the file's `fmt ` chunk declares, without decoding it: 0
// when the file cannot be read or has no fmt chunk in its first 64 KB. What
// listDevices() reports before openDevice() (QBX-457) -- a device picker is
// sized from the list, and a never-opened file input used to report the
// config's placeholder 2 whatever the file held.
std::uint32_t peekWavChannels(const std::string &path)
{
    std::FILE *f = twFopenUtf8(path, "rb");
    if (!f) return 0;
    std::vector<unsigned char> buf(64 * 1024);
    const std::size_t got = std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    if (got < 12 || std::memcmp(buf.data(), "RIFF", 4) != 0 ||
        std::memcmp(buf.data() + 8, "WAVE", 4) != 0)
        return 0;
    std::size_t p = 12;
    while (p + 8 <= got) {
        const char *id = (const char *)&buf[p];
        const std::uint32_t sz = rdU32(&buf[p + 4]);
        const std::size_t body = p + 8;
        if (std::memcmp(id, "fmt ", 4) == 0)
            return (sz >= 16 && body + 4 <= got) ? rdU16(&buf[body + 2]) : 0;
        p = body + sz + (sz & 1);
    }
    return 0;
}

}  // namespace

// --- the emulated shared ASIO driver (QBX-465, shared_driver_emulation.h) ---

namespace {
// QBX-529 test seam (setFileInputLateBlockForTest).
std::atomic<bool>          g_lateArmed{ false };
std::atomic<std::uint64_t> g_lateBlock{ 0 };
std::atomic<std::int64_t>  g_lateNs{ 0 };
std::atomic<std::uint64_t> g_lateFired{ 0 };
void takeLateBlockForTest_(std::uint64_t &block, std::int64_t &ns)
{
    block = ~std::uint64_t(0);
    ns    = 0;
    if (!g_lateArmed.exchange(false, std::memory_order_acq_rel)) return;
    block = g_lateBlock.load(std::memory_order_relaxed);
    ns    = g_lateNs.load(std::memory_order_relaxed);
}
}  // namespace

void setFileInputLateBlockForTest(std::uint64_t block, std::int64_t lateNs)
{
    g_lateBlock.store(block, std::memory_order_relaxed);
    g_lateNs.store(lateNs, std::memory_order_relaxed);
    g_lateArmed.store(lateNs > 0, std::memory_order_release);
}

std::uint64_t fileInputLateBlocksForTest()
{
    return g_lateFired.load(std::memory_order_relaxed);
}

namespace shareddriver {
namespace {

std::mutex                 g_mutex;
int                        g_outputsRunning = 0;
int                        g_inputsRunning  = 0;
int                        g_inputsOpen     = 0;
std::uint64_t              g_want = 0;          // every bit asked for (grow-only)
std::uint64_t              g_open = 0;          // 0 = no buffers built yet
std::atomic<std::uint64_t> g_openNow{ 0 };      // the capture thread's copy

bool running_() { return g_outputsRunning + g_inputsRunning > 0; }
bool satisfied_() { return g_open != 0 && ( g_want & ~g_open ) == 0; }
void publish_() { g_openNow.store( g_open, std::memory_order_release ); }

// Buffers are built (createBuffers) with what has been asked, or input 0
// alone when nobody has -- AsioDevice::createBuffers_'s default.
void build_()
{
    if( g_open == 0 ) g_open = g_want ? g_want : 1u;
    publish_();
}

// The device is released when nobody holds it: its set starts afresh.
void maybeRelease_()
{
    if( g_inputsOpen == 0 && g_outputsRunning == 0 ) {
        g_want = 0;
        g_open = 0;
        publish_();
    }
}

// A driver START: the one moment a deferred set lands.
void applyAtStart_()
{
    if( running_() ) return;            // already running: nothing changes
    if( g_open == 0 ) { build_(); return; }
    if( !satisfied_() ) {
        g_open |= g_want;
        publish_();
        TW_LOGI( "devices", "file input (shared driver): driver start applies the "
                            "deferred input set 0x%llx", (unsigned long long) g_open );
    }
}

}  // namespace

bool enabled()
{
    static const bool on = [] {
        const char *v = std::getenv( "SMARAGD_AUDIO_INPUT_DEMAND_CHANNELS" );
        return v && *v && *v != '0';
    }();
    return on;
}

void outputStarted()
{
    std::lock_guard<std::mutex> lk( g_mutex );
    applyAtStart_();
    ++g_outputsRunning;
}

void outputStopped()
{
    std::lock_guard<std::mutex> lk( g_mutex );
    if( g_outputsRunning > 0 ) --g_outputsRunning;
    maybeRelease_();
}

int request( std::uint64_t mask )
{
    std::lock_guard<std::mutex> lk( g_mutex );
    g_want |= mask;
    if( satisfied_() ) return 0;
    if( running_() ) {
        TW_LOGI( "devices", "file input (shared driver): input channels 0x%llx "
                            "requested while the driver runs; open set is 0x%llx. "
                            "Applied at the next start",
                 (unsigned long long) g_want, (unsigned long long) g_open );
        return 1;
    }
    g_open |= g_want;
    publish_();
    return 0;
}

void opened()
{
    std::lock_guard<std::mutex> lk( g_mutex );
    ++g_inputsOpen;
    if( g_open == 0 ) build_();
}

void closed()
{
    std::lock_guard<std::mutex> lk( g_mutex );
    if( g_inputsOpen > 0 ) --g_inputsOpen;
    maybeRelease_();
}

void started()
{
    std::lock_guard<std::mutex> lk( g_mutex );
    applyAtStart_();
    ++g_inputsRunning;
}

void stopped()
{
    std::lock_guard<std::mutex> lk( g_mutex );
    if( g_inputsRunning > 0 ) --g_inputsRunning;
}

std::uint64_t openNow() { return g_openNow.load( std::memory_order_acquire ); }

}  // namespace shareddriver

FileAudioInput::FileAudioInput(std::string path) : path_(std::move(path))
{
    config_.sampleRate = 48000;
    config_.channels = 2;
    config_.bufferFrames = (std::uint32_t)kBlockFrames;
    config_.sampleType = twSampleType::Float32;
}

FileAudioInput::~FileAudioInput()
{
    closeDevice();
}

void FileAudioInput::setReportedLatencyFrames(std::uint32_t frames)
{
    config_.inputLatencyFrames = frames;
}

int FileAudioInput::openDevice(const std::string &, std::uint32_t preferredRate)
{
    if (open_) return 0;

    WavData w;
    std::string err;
    if (!readWav(path_, w, err)) {
        lastError_ = "file input: " + err;
        syslog(LOG_WARNING, "devices: %s", lastError_.c_str());
        return -1;
    }

    samples_ = std::move(w.samples);
    fileFrames_ = w.frames;
    config_.sampleRate = w.rate;
    config_.channels = w.channels;
    config_.bufferFrames = (std::uint32_t)kBlockFrames;

    // The file's rate is what it is. A caller asking for another one gets the
    // truth and resamples (RecordingSession already does exactly that for a
    // device whose shared engine refuses the project rate) — silently
    // relabelling the file would move every frame in time.
    if (preferredRate && preferredRate != w.rate) {
        TW_LOGI( "devices",
                "file input: '%s' is %u Hz; the caller asked for %u Hz and will "
                "resample", path_.c_str(), w.rate, preferredRate );
    }

    // 16 blocks of headroom: the consumer polls, and a scheduling hiccup on its
    // side must cost latency, not audio.
    ring_.reset(config_.channels, kBlockFrames * 16);
    open_ = true;
    if (shareddriver::enabled()) { shareddriver::opened(); emuOpen_ = true; }
    atEnd_.store(false, std::memory_order_relaxed);

    TW_LOGI( "devices", "file input: '%s' %zu frames, %u Hz, %u ch, "
                        "%s, reported latency %u frames",
            path_.c_str(), fileFrames_, config_.sampleRate, config_.channels,
            loop_ ? "looping" : "stop at end", config_.inputLatencyFrames );
    return 0;
}

int FileAudioInput::closeDevice()
{
    stopCapture();
    open_ = false;
    if (emuOpen_) { shareddriver::closed(); emuOpen_ = false; }
    samples_.clear();
    fileFrames_ = 0;
    return 0;
}

int FileAudioInput::startCapture()
{
    if (!open_) { lastError_ = "file input: device not open"; return -1; }
    if (running_.load(std::memory_order_acquire)) return 0;

    resetCaptureState_();
    takeLateBlockForTest_(lateBlock_, lateNs_);   // QBX-529 seam, one shot

    waiter_.open();
    // The schedule is anchored HERE, on the control-plane call, not inside the
    // thread: a caller that wants to check the pacing (or, later, convert a
    // block index to a host time) must be able to read the anchor the instant
    // startCapture() returns, and a thread that has not been scheduled yet
    // would still be reporting 0.
    startHostNs_.store(MidiOutScheduler::hostNowNs(), std::memory_order_release);
    if (shareddriver::enabled()) shareddriver::started();
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this] { captureThreadMain(); });
    return 0;
}

int FileAudioInput::stopCapture()
{
    if (!thread_.joinable()) {
        running_.store(false, std::memory_order_release);
        return 0;
    }
    running_.store(false, std::memory_order_release);
    waiter_.wake();
    thread_.join();                 // Qt-free join (THREADING.md rule 1)
    waiter_.close();
    if (shareddriver::enabled()) shareddriver::stopped();
    startHostNs_.store(0, std::memory_order_release);
    return 0;
}

void FileAudioInput::captureThreadMain()
{
    tw::TwLog::markNonBlocking();
    tw::TwLog::nameThread( "audio-in-file" );

    // MMCSS "Pro Audio", exactly as the WASAPI RENDER thread does
    // (wasapi_backend.cc). A device's capture thread runs at device priority;
    // this one is standing in for a device, and without the promotion an
    // ordinary desktop scheduling hiccup shows up as delivery jitter that the
    // real thing would not have had. Failure is ignored — the pacing is then
    // merely worse, never wrong.
#if defined(_WIN32)
    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
#endif
    // The macOS sibling of that promotion, and the same bargain: macOS coalesces
    // timers by a PROPORTION of the sleep, so this thread's 21.3 ms period woke
    // ~5 ms late and devices_input_test measured 5.03 ms against its 2 ms bound.
    // Failure is ignored here for the reason the comment above already gives.
#if defined(__APPLE__)
    audio::twMacRequestDeadlineScheduling( "audio-in-file", (double) kBlockFrames
                                               * 1e9 / 48000.0,
                                           500'000.0, 2'000'000.0 );
#endif

    // The real clock: the steady host clock CaptureBackend stamps with, and
    // this device's high-resolution waitable timer (inv. 13). The loop itself
    // is paceLoop_(), which a test also drives on a fake clock (QBX-473).
    struct RealClock final : PacerClock {
        explicit RealClock(PreciseWaiter &w) : waiter(w) {}
        PreciseWaiter &waiter;
        std::int64_t nowNs() override { return MidiOutScheduler::hostNowNs(); }
        void waitUntil(std::int64_t deadlineNs) override { waiter.waitUntil(deadlineNs); }
    } clock(waiter_);
    paceLoop_(clock, startHostNs_.load(std::memory_order_acquire),
              ~std::uint64_t(0));

#if defined(_WIN32)
    if (mmcss) AvRevertMmThreadCharacteristics(mmcss);
#endif
}

void FileAudioInput::resetCaptureState_()
{
    ring_.clear();
    ring_.resetStats();
    blocksDelivered_.store(0, std::memory_order_relaxed);
    wakeups_.store(0, std::memory_order_relaxed);
    atEnd_.store(false, std::memory_order_relaxed);

    blockLog_.assign(kMaxBlockLog, 0);
    blockLogCount_.store(0, std::memory_order_release);
}

long long FileAudioInput::runPacerForTest(PacerClock &clock, std::int64_t t0,
                                          std::uint64_t maxBlocks)
{
    if (!open_ || thread_.joinable() || running_.load(std::memory_order_acquire))
        return -1;
    resetCaptureState_();
    running_.store(true, std::memory_order_release);
    paceLoop_(clock, t0, maxBlocks);
    running_.store(false, std::memory_order_release);
    return (long long) blocksDelivered_.load(std::memory_order_relaxed);
}

void FileAudioInput::paceLoop_(PacerClock &clock, std::int64_t t0,
                               std::uint64_t maxBlocks)
{
    const std::int64_t period =
        (std::int64_t)((double)kBlockFrames * 1e9 / (double)config_.sampleRate);

    std::size_t cursor = 0;                       // frame index into the file
    std::uint64_t block = 0;
    std::vector<float> scratch(kBlockFrames * config_.channels, 0.0f);

    while (running_.load(std::memory_order_acquire) && block < maxBlocks) {
        // Block i is DUE one period after the previous one: a device hands over
        // audio it has already recorded, so nothing can arrive at t0 itself.
        // The grid is ABSOLUTE: a late wake delays its own block only, never
        // the ones after it (QBX-473 gates this on a fake clock).
        const std::int64_t due = t0 + (std::int64_t)(block + 1) * period;
        if (block == lateBlock_ && lateNs_ > 0) {
            // QBX-529 TEST SEAM: this one block late; the next keeps `due`.
            clock.waitUntil(due + lateNs_);
            g_lateFired.fetch_add(1, std::memory_order_relaxed);
        } else {
            clock.waitUntil(due);
        }
        if (!running_.load(std::memory_order_acquire)) break;

        if (fileFrames_ == 0) break;

        // Fill one block from the file, wrapping when looping.
        std::size_t filled = 0;
        while (filled < kBlockFrames) {
            if (cursor >= fileFrames_) {
                if (!loop_) break;
                cursor = 0;
            }
            const std::size_t n =
                std::min(kBlockFrames - filled, fileFrames_ - cursor);
            std::memcpy(&scratch[filled * config_.channels],
                        &samples_[cursor * config_.channels],
                        n * config_.channels * sizeof(float));
            filled += n;
            cursor += n;
        }

        // QBX-465: under the shared-driver emulation a channel outside the
        // open input set never reaches the stream - it is delivered silent.
        if (filled > 0 && shareddriver::enabled()) {
            const std::uint64_t open = shareddriver::openNow();
            for (std::uint32_t c = 0; c < config_.channels; ++c) {
                if (c < 64 && (open & (std::uint64_t(1) << c))) continue;
                for (std::size_t f = 0; f < filled; ++f)
                    scratch[f * config_.channels + c] = 0.0f;
            }
        }

        if (filled > 0) {
            // Stamp BEFORE the push: the push is the delivery, and a stamp
            // taken after it would fold the memcpy into the pacing number.
            const std::int64_t at = clock.nowNs();
            const std::size_t n = blockLogCount_.load(std::memory_order_relaxed);
            if (n < kMaxBlockLog) {
                blockLog_[n] = at;
                blockLogCount_.store(n + 1, std::memory_order_release);
            }
            ring_.push(scratch.data(), filled);
            wakeups_.fetch_add(1, std::memory_order_relaxed);
            blocksDelivered_.fetch_add(1, std::memory_order_relaxed);
        }
        ++block;

        if (!loop_ && cursor >= fileFrames_) {
            // Played out. Stay alive (the consumer may still be draining the
            // ring) but deliver nothing further — a stopped device, not a
            // closed one.
            atEnd_.store(true, std::memory_order_release);
            break;
        }
    }
}

std::size_t FileAudioInput::blockLog(std::vector<std::int64_t> &out) const
{
    const std::size_t n = blockLogCount_.load(std::memory_order_acquire);
    out.assign(blockLog_.begin(), blockLog_.begin() + (std::ptrdiff_t) n);
    return n;
}

int FileAudioInput::requestChannels(std::uint64_t mask)
{
    if (!shareddriver::enabled() || mask == 0) return 0;
    return shareddriver::request(mask);
}

std::int32_t FileAudioInput::read(float *interleaved, std::size_t frameCount)
{
    if (!interleaved) return -1;
    return (std::int32_t)ring_.pop(interleaved, frameCount);
}

int FileAudioInput::waitForData(std::int64_t timeoutNs)
{
    // QBX-529: the capture thread's push wakes the bridge (AudioRing).
    return ring_.waitForData(timeoutNs) ? 1 : 0;
}

AudioInputStats FileAudioInput::stats() const
{
    AudioInputStats s;
    s.framesPushed = ring_.framesPushed();
    s.framesPopped = ring_.framesPopped();
    s.overrunFrames = ring_.overrunFrames();
    s.underrunFrames = ring_.underrunFrames();
    s.captureWakeups = wakeups_.load(std::memory_order_relaxed);
    return s;
}

std::vector<AudioInputDeviceInfo> FileAudioInput::listDevices() const
{
    // The file's own width (QBX-457): the decoded one once open, the header's
    // before -- never the config's placeholder, which a picker would offer.
    std::uint32_t channels = open_ ? config_.channels : peekWavChannels(path_);
    if (channels == 0) channels = config_.channels;
    return {{deviceId_, "File input (" + path_ + ")", channels}};
}

}  // namespace audio
