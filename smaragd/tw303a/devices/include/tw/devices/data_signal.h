#ifndef _TW_DATA_SIGNAL_H_
#define _TW_DATA_SIGNAL_H_

#include <cstdint>

namespace audio {

// "Frames have arrived": the wake a capture device gives the thread that
// drains its ring (QBX-529).
//
// Why it exists. The capture bridge used to POLL the device ring with a
// timeout of half a block (10.7 ms at 1024 frames / 48 kHz) and nothing woke
// it when a block landed, so the delay from the device to the live ring swept
// uniformly over 0..10.7 ms (measured: p50 5.1 ms, p99 10.1 ms over 8470
// blocks). The live pump keeps less than one block of input margin, so once
// that sweep crossed the margin a pull found nothing: one silent block, and
// the monitored input one block later from then on.
//
// post() is called on the DEVICE'S thread - a CoreAudio IO proc, an ASIO
// buffer switch, a WASAPI or ALSA capture thread, the file pacer - so it is
// the one primitive each platform documents as safe there: sem_post (POSIX,
// async-signal-safe), dispatch_semaphore_signal (Apple), SetEvent (Windows).
// No lock, no allocation. waitFor() is the consumer's, one thread only.
//
// A post nobody waits for is not lost and does no harm: the next waitFor()
// returns at once and drains what accumulated, and the caller then finds the
// ring as it is. A spurious wake costs one empty read.
class DataSignal {
public:
    DataSignal();
    ~DataSignal();
    DataSignal(const DataSignal &)            = delete;
    DataSignal &operator=(const DataSignal &) = delete;

    // Producer, any thread, real-time safe.
    void post();

    // Consumer. Block until post() or `timeoutNs` has passed. True when woken
    // by a post (including one made before the call), false on timeout.
    bool waitFor(std::int64_t timeoutNs);

private:
    void *h_ = nullptr;   // the platform handle; void* so no OS header leaks
#if !defined(_WIN32) && !defined(__APPLE__)
    alignas(16) unsigned char sem_[64];   // a sem_t, in place
    bool ok_ = false;
#endif
};

}  // namespace audio

#endif
