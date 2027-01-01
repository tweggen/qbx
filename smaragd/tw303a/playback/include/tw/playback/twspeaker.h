#ifndef _TWSPEAKER_H_
#define _TWSPEAKER_H_

#include "tw/graph/twcomponent.h"
#include "tw/sources/twresampler.h"
#include "tw/devices/audio_backend.h"
#include "tw/playback/audio_engine.h"
#include "tw/playback/playback_context.h"
#include "tw/playback/twliveclock.h"
#include "tw/playback/twlivering.h"
#include "tw/playback/twrtquiescence.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// ============================================================================
// THE DEVICE MONITORING RULE (proposal 36 B5) — requester decision, 2026-08-16.
//
// twSpeaker already owns the SAMPLE-RATE mismatch at the device boundary, so it
// owns the CHANNEL mismatch too. The rule is deliberately one line rather than a
// general N-to-M mapping, because monitoring is a stereo activity and a
// fold-down needs channel ROLES and a fold law that proposal 36 §8 names as an
// explicit non-goal:
//
//     L = ch0;   R = (projectWidth >= 2) ? ch1 : ch0;
//
// so a MONO project is standard mono-to-stereo, a stereo project is itself, and
// a project WIDER than two is monitored on its FIRST TWO CHANNELS — the rest
// are computed in full and DROPPED AT THE DEVICE, deliberately. That pair then
// meets the device's own channel count exactly as it always has, alternating
// across however many outputs the device has.
//
// THIS IS THE DEVICE PATH ONLY AND IT MUST NOT TOUCH THE FILE. A render is
// RenderSession, in tw/render, which shares no code with this: it writes the
// project's FULL width (AC B5.3 — a 6-channel project renders a 6-channel
// file). A 6-channel project that is monitored in stereo still renders six
// channels.
//
// It is a pure free function so it can be asserted without opening a device;
// playback_test does exactly that.
// ============================================================================
namespace twmonitor {

// How many channels to pull from the engine for monitoring: 1 or 2, never more.
inline std::size_t pullChannels( std::size_t projectWidth )
{
    return ( projectWidth >= 2 ) ? 2u : 1u;
}

// `src` holds pullChannels(projectWidth) planar buffers of `frames` frames.
// Writes frames * deviceChannels interleaved floats into `out`.
inline void interleave( float *out, std::size_t frames, unsigned deviceChannels,
                        const float *const *src, std::size_t srcChannels )
{
    if( !out || deviceChannels == 0 || srcChannels == 0 ) return;
    for( std::size_t i = 0; i < frames; ++i ) {
        const float l = src[0][i];
        const float r = ( srcChannels >= 2 ) ? src[1][i] : l;
        for( unsigned c = 0; c < deviceChannels; ++c )
            out[i * deviceChannels + c] = ( c % 2 == 0 ) ? l : r;
    }
}

}  // namespace twmonitor

// THE TWO-LANE MACHINE (proposal 21 L1a, design D5).
//
// twSpeaker used to have ONE state axis, because it had one job: play the
// arrangement. Monitoring an input while the transport is stopped is a SECOND
// producer with its own lifetime, so the machine becomes three independent
// axes:
//
//     device { CLOSED, OPEN } x frozen { IDLE, BUFFERING, PLAYING } x live { OFF, ON }
//
//     out = (frozen == PLAYING ? root : 0) + (live == ON ? ring : 0)
//
// and the transitions are:
//
//   arm while stopped   openLive()   -> device OPEN (callback RUNNING), live ON,
//                                       frozen IDLE. The callback zero-fills the
//                                       frozen half and sums the ring.
//   Play                startOutput()-> the frozen lane ATTACHES to the device
//                                       that is already open: no openDevice, no
//                                       second setRenderCallback, and a NEW
//                                       AudioEngine minted under the running
//                                       callback (the handle is swapped
//                                       atomically; engineMutex_ stays a leaf).
//   Stop                stopOutput() -> the frozen lane returns to IDLE and the
//                                       DEVICE STAYS OPEN while live is ON.
//   disarm all          closeLive()  -> live OFF; the device closes iff the
//                                       frozen lane is IDLE.
//
// WHAT DID NOT CHANGE, deliberately: with live OFF every path above is the one
// that was there before — Play opens the device, the readahead priming still
// defers the backend start (so a capture backend's frame 0 is still the first
// frame of real audio), Stop closes it. The priming gates THE FROZEN LANE'S
// PLAYING and never the ring: a monitored input must be audible immediately,
// and it has no readahead to wait for.
enum class DeviceState {
    CLOSED = 0,
    OPEN   = 1,    // openDevice() succeeded; the callback may be running
};

enum class LiveLaneState {
    OFF = 0,
    ON  = 1,
};

// Playback output state machine (Phase 6b: deferred backend startup until buffer ready)
enum class OutputState {
    STOPPED = 0,    // No output, no engine
    OPENING = 1,    // Device opening, engine creating
    BUFFERING = 2,  // Readahead buffering, callback not started
    PLAYING = 3,    // Audio flowing
    STOPPING = 4    // Shutting down
};

class twSpeaker
    : public twComponent
{
    virtual void reset() override;
private:
    std::unique_ptr<audio::AudioBackend> backend_;
    // THE ENGINE HANDLES (QBX-297; playback CONTRACT invariant 12).
    //  * audioEngine_ is the OWNING handle, guarded by engineMutex_. Non-RT
    //    callers (setCycle, requestSeek, the monitor thread) take an owning
    //    copy through engineSnapshot(), so a concurrent stop cannot free the
    //    engine under them.
    //  * rtEngine_ is what the RENDER CALLBACK reads: a raw pointer, loaded once
    //    per callback inside a callbackSeq_ block. It cannot be the last
    //    reference, so an engine is never destroyed on the RT, and reading it
    //    takes no lock (libstdc++'s atomic_load on a shared_ptr takes one).
    //  * publishEngine() is the ONE writer of both. It releases the engine it
    //    replaced only after callbackSeq_ shows the block that may have read it
    //    is over (bounded); past the bound the engine is parked in
    //    retiredEngines_ and released by a later publish, or with the speaker.
    std::shared_ptr<audio::AudioEngine> audioEngine_;
    std::atomic<audio::AudioEngine *> rtEngine_{nullptr};
    twRtQuiescence callbackSeq_;
    // Guarded by enginePublishMutex_.
    std::vector<std::shared_ptr<audio::AudioEngine>> retiredEngines_;
    std::atomic<std::size_t> retiredEngineCount_{0};   // its size, for the test seam
    // Atomic so isPlaying() is a lock-free read. The check-and-act transitions
    // (start/stop) are serialised by outputMutex_ below — atomicity of the flag
    // alone doesn't make "if (!isPlaying_) return; …flip + drive the backend"
    // safe against a concurrent/re-entrant caller.
    std::atomic<bool> isPlaying_;
    // Engine lifecycle: protects the audioEngine_ *handle* only.
    //
    // LOCK ORDER — engineMutex_ is a LEAF lock. It is never held while acquiring
    // mutex() or taskMutex_, and never held across blocking work. In particular:
    //   - ~AudioEngine joins the readahead thread, so the engine must be destroyed
    //     with no lock held: detach it with engineSnapshot()/releaseEngine() and let
    //     the last shared_ptr die outside the lock.
    //   - backend_ calls (openDevice/startOutput/closeDevice) block on the device and
    //     on the render thread; they must never run under engineMutex_.
    // Taking engineMutex_ inside mutex() and mutex() inside engineMutex_ in different
    // places is what previously made the order inverted (latent AB-BA); the leaf rule
    // removes the inversion by construction.
    //
    // The render callback never takes it: it reads rtEngine_ (see above).
    mutable std::mutex engineMutex_;
    // Serialises the engine's WRITERS (publishEngine). Taken before
    // engineMutex_, never inside it, never by the callback; held across the
    // bounded quiescence wait, which is why it is not engineMutex_ itself.
    mutable std::mutex enginePublishMutex_;

    // Task lifecycle: protects bufferingTask_ creation/joining. Brief hold.
    // Prevents race on std::thread assignment between startOutput() and stopOutput().
    mutable std::mutex taskMutex_;

    // Note: stateMutex_ (inherited from twComponent) protects outputState_ transitions.
    // Each lock scope is brief (no expensive I/O), preventing UI thread freezes.
    std::string outputDeviceId_ = "default";
    // The id the open device session was opened on ("" when closed). Its own
    // leaf mutex: written inside openLive()'s mutex() scope and read by the
    // app's main thread at any time (QBX-387).
    mutable std::mutex openDeviceIdMutex_;
    std::string        openDeviceId_;

    // Cycle (loop) playback. When enabled with a valid range, the render
    // callback seamlessly wraps the play cursor from loopEnd_ back to loopStart_
    // (the end frame itself is not played, so the loop is [start, end)). The
    // atomics are written from the UI thread (setCycle) and read on the audio
    // thread, so playback never tears on a mid-buffer toggle.
    std::atomic<bool>     cycleEnabled_{ false };
    std::atomic<offset_t> loopStart_{ 0 };
    std::atomic<offset_t> loopEnd_{ 0 };
    // Output frames produced per input (synth-time) frame consumed; 1.0 when the
    // device opened at the graph rate (resampler is a passthrough). Used to bound
    // a pull so it doesn't overshoot the loop end. Set in startOutput().
    double                rateRatio_ = 1.0;

    // App services (graph root, locator authority). Set once at startup via
    // setPlaybackContext(); read on UI and audio threads (the pointer itself
    // never changes after setup, so no synchronization is needed).
    audio::PlaybackContext *context_ = nullptr;
    // Stage 5: borrowed page scheduler for minted engines (see setPageScheduler).
    CaptureRevalidator *pageScheduler_ = nullptr;
    // The preamble warm-up's demand handle (see warmFrozenLane). Kept only to
    // report on; dropping it does not abort the demand.
    std::shared_ptr<CaptureRevalidator::GraphDemand> warmDemand_;
    std::atomic<int> primingPolls_{0};

    // Phase 6b: Output state machine (deferred backend startup until buffer ready)
    std::atomic<OutputState> outputState_{OutputState::STOPPED};
    std::thread bufferingTask_;          // Background thread monitoring readahead progress
    std::atomic<bool> bufferingTaskRunning_{false};  // Signal to stop buffering task
    // The project width the render callback last REPORTED (twmonitor rule
    // above). 0 = nothing reported yet, so the first callback of a session
    // always logs. An exchange per callback, a log line only when it changes —
    // the alternative is either a per-callback log or a decision the user
    // cannot discover.
    std::atomic<int> monitorWidthLogged_{0};

    // DIAGNOSTIC, and a PERMANENT one — the OUTPUT twin of the recorder's
    // effective-capture-rate check. The render callback counts the frames the
    // device actually consumes; stopOutput divides by wall clock. If that comes
    // out ~44100 while openDevice reported 48000, the device is draining slower
    // than we assume and 48 k content plays ~8.8 % slow and 1.47 semitones flat.
    // No other log can see it: every `rate diag` line is emitted BEFORE the
    // other stream exists, so a mismatch introduced by the second stream
    // opening is invisible to all of them.
    //
    // It is kept rather than removed with the investigation that prompted it
    // (2026-08-17) because the capture-side twin has already earned its keep
    // twice, it costs ONE relaxed atomic add per callback and one log line per
    // stop, and the failure it detects is otherwise reported by users as
    // "everything sounds slightly wrong" with nothing in the log to confirm it.
    // Counter is bumped on the AUDIO thread (relaxed atomic, nothing else);
    // both timestamps are taken on the control thread.
    std::atomic<std::uint64_t> outFramesDelivered_{0};
    std::chrono::steady_clock::time_point outputStartWall_{};
    // When the DEVICE actually began draining (set in monitorReadaheadBuffer
    // once backend_->startOutput() succeeds). The gap to outputStartWall_ is
    // the readahead priming, which is a DELAY; the rate measured from here on
    // is the device CLOCK. One ratio cannot tell those apart, and they call for
    // completely different fixes.
    std::chrono::steady_clock::time_point outputDeviceStartWall_{};

    // THE START DIAGNOSTIC (QBX-397), permanent like the rate check above and
    // for the same reason: a transport start that slips one block leaves the
    // recording one block longer and nothing else in the log. Armed by the
    // buffering task right before the frozen lane is let go; the callback
    // records the blocks it zero-filled while still armed and what the FIRST
    // frozen-lane pull found (relaxed stores, no lock, no log on the RT);
    // stopOutput logs it once, after the buffering task is joined.
    audio::AudioEngine::StartPageProbe startProbe_{};   // buffering task only
    bool                       startProbeTaken_ = false; // buffering task only
    std::atomic<bool>          startDiagArmed_{ false };
    std::atomic<int>           startDiagZeroBlocks_{ 0 };
    std::atomic<int>           startDiagFirstState_{ -1 };   // OutputState seen
    std::atomic<int>           startDiagFirstEngine_{ -1 };  // PlaybackState seen
    std::atomic<std::uint8_t>  startDiagLookup_{ 0 };
    std::atomic<std::uint8_t>  startDiagExit_{ 0 };
    std::atomic<long long>     startDiagFrames_{ -1 };
    std::atomic<long long>     startDiagBlock_{ 0 };

    // Helper: Background task that waits for readahead buffer, then starts backend output
    void monitorReadaheadBuffer();

    // Read the engine handle under engineMutex_ and return a copy. The caller works on
    // the copy with no lock held; the ref keeps the engine alive even if another thread
    // clears audioEngine_ meanwhile.
    std::shared_ptr<audio::AudioEngine> engineSnapshot() const;

    // Install `next` (null to clear) as the engine, for both handles, and release
    // the replaced one once the callback cannot be using it -- outside every lock
    // (~AudioEngine joins the readahead thread — see the lock-order note above).
    void publishEngine(std::shared_ptr<audio::AudioEngine> next);

    // publishEngine(nullptr), plus the clock invalidation a vanished engine needs.
    void releaseEngine();

protected:
    // Phase 3: IOVector-based interface (type-safe, page-backed)
    virtual length_t calcOutputTo(IOVector& dest, idx_t idx) override;

public:
    ~twSpeaker();
    twSpeaker(tw303aEnvironment &);

    virtual void createOutputLatches(void) override;

    virtual const char *getInputName(idx_t)  const override { return nullptr; }
    virtual const char *getOutputName(idx_t) const override { return nullptr; }
    // ONE input plug (proposal 36 B5). It was two, and neither carried audio:
    // the speaker's callback reads frozen pages through AudioEngine, which asks
    // the ROOT COMPONENT directly, so the plugs have only ever supplied the
    // WIRE FORMAT — startOutput() reads pInputPlugs_[0]->getFormat().sampleRate
    // to open the device, and the rate diagnostic prints it. Plug 1 was read by
    // nobody at all. It was there because a track used to be N parallel mono
    // wires; since B4 the graph is ONE wire N channels wide (twRewire is
    // single-plug above width 1), so a second plug could not be wired even in
    // principle. Keeping it would have been a port that says "the sink is
    // stereo" on the milestone that stops the sink being stereo.
    virtual idx_t getNInputs()  const override { return 1; }
    virtual idx_t getNOutputs() const override { return 0; }

    void setBufferSize(length_t) override {}

    bool isPlaying();

    // Enable/disable cycle (loop) playback and set its bounds (sample frames in
    // synth time). An empty/inverted range (end <= start) disables cycling. Safe
    // to call at any time, including during playback.
    void setCycle( bool enabled, offset_t startFrame, offset_t endFrame );

    // Reposition the playhead WHILE playing (click-to-seek / scrub). Forwards to
    // the live AudioEngine (RT-safe, adopted on the next pull); a no-op when not
    // playing — playback start does its own seek from the locator. Safe to call
    // from the UI thread at any time.
    // QBX-538 (plan 61 §3.7): returns the seek's TICKET (monotone, never 0;
    // 0 = no engine, nothing posted), which the engine records when the RT
    // adopts the seek and the live ring's seek run is adopted under.
    std::uint64_t requestSeek( offset_t frame );

    // PROPOSAL 60 M8 (D12): the graph's path latency was just re-published
    // while the transport may be running. Re-reads the path of the root the
    // engine plays and hands the engine the new read-ahead with the epoch its
    // pages carry; the RT then flips under the crossfade, the playhead stays
    // put. Main thread. A no-op while stopped. Returns the path read (0 when
    // no engine).
    std::uint64_t followPathLatency();
    // The running engine's read-ahead, for `assert-playback-readahead`:
    // "readAhead=<in force>|pending=<target>|flips=<running flips>|fade=<N of
    // the last flip>|timeline=<currentPosition()>|", or "engine=none" while
    // stopped. Fields are appended, never inserted.
    std::string describeReadAhead() const;

    // PROPOSAL 60 M10 (QBX-414, D3/D12): the live lane's BACKING DELAY D, as
    // the plan just built computed it (0 under constrain, or with no lane).
    // Every later start, locate and re-root reads the root at
    // P + path(root) - D; a running engine is retargeted at once under the
    // flip crossfade. Main thread. Returns the root's content epoch after the
    // path was re-published (0 while stopped): the epoch the flip waits for,
    // which the live plan's ring gate must use too (trap T4).
    //
    // `alignEpoch`: the plan's ring gate (the master's epoch after an arm or
    // disarm re-wired it), or 0. Pages older than it are the OLD wiring, and a
    // flip waits for newer ones; with 0 and no path change, any page will do.
    std::uint64_t setLiveBackingDelay( std::uint32_t frames, std::uint64_t alignEpoch = 0 );
    std::int64_t liveBackingDelay() const
    { return liveBackingDelay_.load( std::memory_order_acquire ); }
    // The live lane's crossfade in DEVICE frames (2.5 ms), for the plan's own
    // flips (the pump's delay-line and backing-read crossfades).
    std::uint32_t liveCrossfadeFrames() const
    { return liveCrossfadeFrames_.load( std::memory_order_relaxed ); }

    // Output device selection (for a device-picker UI). The id is a backend
    // device id from outputDevices(); "default" / empty means the system
    // default endpoint. It only STORES the id: the device is opened on it at
    // the next openDevice -- a Play from closed, or an openLive(). A device the
    // live lane holds open keeps running on the old id until the app re-opens
    // the lane (SLiveMonitor, QBX-387), which is why openOutputDevice() below
    // exists.
    void setOutputDevice( const std::string &id );
    const std::string &outputDevice() const { return outputDeviceId_; }
    // The id the CURRENT device session was opened on, "" while the device is
    // closed (QBX-387). Differs from outputDevice() exactly when the user has
    // picked another device while this one was held open.
    std::string openOutputDevice() const;
    std::vector<audio::AudioDeviceInfo> outputDevices() const;

    // Get the audio backend for querying configuration, latency, and buffer sizes.
    audio::AudioBackend *getBackend() const { return backend_.get(); }

    // Get the audio engine for readahead control and playback state management
    // A raw, NON-OWNING read of the published engine (QBX-297): it may be
    // released by the next stop. For a test or a status check; anything that
    // uses the engine across a call must not rely on it staying alive.
    audio::AudioEngine *getAudioEngine() const
    { return rtEngine_.load(std::memory_order_acquire); }

    // Test seam (QBX-297): engines publishEngine() could not yet prove the
    // callback had stopped using, and so still keeps alive.
    // Lock-free on purpose: a reader that took enginePublishMutex_ would wait
    // out the very publish it is asking about.
    std::size_t retiredEngineCountForTest() const
    { return retiredEngineCount_.load(std::memory_order_acquire); }

    // Get current output state (for UI status line display)
    OutputState getOutputState() const { return outputState_.load(std::memory_order_relaxed); }

    // App services (graph root, locator). Set once at startup, before any
    // startOutput(); the context must outlive this speaker. See
    // audio/playback_context.h for the threading contract.
    void setPlaybackContext(audio::PlaybackContext *ctx) { context_ = ctx; }

    // Proposal 19 dataflow stage 5: the page scheduler handed to every
    // AudioEngine this speaker mints (readahead becomes a demand consumer;
    // see AudioEngine::setScheduler). Set per project (the revalidator is
    // project-owned); null keeps the legacy pull. Takes effect on the next
    // startOutput().
    void setPageScheduler(CaptureRevalidator *scheduler) { pageScheduler_ = scheduler; }

    /**
     * WARM THE FROZEN LANE at `pos`, so that a later `startOutput()` from
     * there does not have to freeze anything before the first sample is heard.
     *
     * A transport start from stopped mints a NEW AudioEngine with an empty
     * readahead, and `AudioEngine::startPlayback()` holds the frozen lane
     * silent until the readahead has covered `primingFrames()` beyond the
     * playhead. On a heavy project that is seconds — measured at ~2.3 s on a
     * real one — during which the transport IS RUNNING and nothing is audible.
     *
     * A COUNT-IN is the case where that is intolerable rather than merely
     * annoying: the click establishes a tempo, the performer counts with it,
     * and then the music does not arrive on the beat it promised. It is also
     * the case with a REMEDY, because a count-in is dead time of known length
     * in front of a start position that is already known.
     *
     * So this demands the priming window through the page scheduler, from the
     * main thread, well before the transport moves. The pages land in the
     * components' own caches (freezePage publication semantics), and the
     * readahead then PROBES with `getPageIfExists` and advances its frontier
     * over them WITHOUT re-freezing — so the wait collapses to the walk.
     *
     * It never renders here and never blocks: the handle is kept only so the
     * demand can be reported on, and dropping it does not abort the work.
     * Harmless and free when the pages are already current — the scheduler
     * answers a demand for a resident page immediately.
     *
     * A no-op with no scheduler (the legacy pull), no playback context, or no
     * root component.
     */
    void warmFrozenLane(offset_t pos);

    /// Whether the last `warmFrozenLane()` demand has finished. False when
    /// none was ever issued. Diagnostics and the gate; never a wait.
    bool frozenLaneWarm() const;

    /// How many 50 ms polls the LAST transport start spent with the frozen
    /// lane held in BUFFERING — i.e. how long the readahead kept it silent
    /// after the transport was already running. 0 means it never waited.
    int lastPrimingPolls() const {
        return primingPolls_.load(std::memory_order_relaxed);
    }

    /// TEST SEAM (QBX-275): hold the main thread for `ms` right after a
    /// frozen-lane start has STARTED the new engine's readahead and before the
    /// handle is published. It widens the one window in which a readahead
    /// rooted at the wrong component could issue its first demand, so a case
    /// can watch the ordering fail instead of hoping a worker loses the race.
    /// 0 (the default) costs one relaxed load per transport start.
    void setAttachHoldMsForTest(int ms) {
        attachHoldMsForTest_.store(ms, std::memory_order_relaxed);
    }

    /// TEST SEAM (QBX-397): hold the buffering task for `ms` right after
    /// `backend_->startOutput()` returned, with the device already calling
    /// back -- the buffering task descheduled at the worst moment, made
    /// certain. A start whose frozen lane depended on anything the task does
    /// after the device start (it used to publish OutputState::PLAYING there)
    /// zero-fills a block per device period of the hold; a correct one plays
    /// from the first callback. The hold logs a line a case can assert-log.
    /// 0 (the default) costs one relaxed load per device start.
    void setDeviceStartHoldMsForTest(int ms) {
        deviceStartHoldMsForTest_.store(ms < 0 ? 0 : ms, std::memory_order_relaxed);
    }

    // --- the frozen lane's CLOCK (QBX-320) ----------------------------------
    //
    // The frozen lane is the transport clock as well as half the audio
    // (inv. 21), and a pull that comes up short stops that clock for the
    // missing frames. Three remedies, each counted here so a gate can say
    // which one acted:
    //   1. a stall is noted on the live clock (twEngineClock::noteStall) and
    //      the pump drops that much of its live-input backlog -- the CLASS;
    //   2. a re-root BELOW the master warms the new root's pages at the
    //      playhead before it is published -- the TRIGGER QBX-318 measured;
    //   3. under a Closure plan, where the frozen audio is discarded anyway, a
    //      short pull advances the playhead instead of stalling it.

    /// Frames the transport clock lost to short frozen pulls (remedy 1's
    /// input). Cumulative over the speaker's life.
    std::uint64_t frozenStallFrames() const { return engineClock_.stalledFrames(); }
    /// Frames a Closure-suppressed short pull ADVANCED instead of stalling
    /// (remedy 3). Cumulative.
    std::uint64_t frozenDiscardedMissFrames() const
    { return discardedMissFrames_.load(std::memory_order_relaxed); }
    /// Re-roots below the master published with the new root's page at the
    /// playhead CURRENT / NOT current (remedy 2). Probed right before the
    /// publication, independently of the warm-up, so a missing warm-up shows
    /// as a cold re-root rather than as nothing.
    std::uint64_t warmReroots() const { return warmReroots_.load(std::memory_order_relaxed); }
    std::uint64_t coldReroots() const { return coldReroots_.load(std::memory_order_relaxed); }

    /// QBX-522 (playback inv. 21 as amended): lane openings under a Closure whose frozen
    /// copy the RT crossfaded out against the ring's first fade-in, instead
    /// of dropping it hard (the whole mix dipped to 0 over the fade).
    std::uint64_t closureOpenFades() const
    { return closureOpenFades_.load(std::memory_order_relaxed); }

    /// TEST SEAM (QBX-320): the next `blocks` callbacks in which the frozen
    /// lane is PLAYING skip the pull, exactly as a miss leaves it (nothing
    /// produced, the engine position unmoved). It forces a stall by a trigger
    /// that is NOT a re-root, so remedies 1 and 3 can each be gated alone.
    void forceFrozenMissesForTest(int blocks) {
        forcedMisses_.store(blocks < 0 ? 0 : blocks, std::memory_order_relaxed);
    }
    /// TEST SEAM (QBX-320): make the next re-root below the master find the
    /// new root's pages STALE (one content-epoch bump on it, main thread,
    /// before the warm-up), so the warm-up has something to do on every run
    /// instead of on most of them.
    void setStaleRerootForTest(bool on) {
        staleRerootForTest_.store(on, std::memory_order_relaxed);
    }
    /// TEST SEAM (QBX-325): at the next re-root below the master, a helper
    /// thread HOLDS the new root's page-cache lock (twComponent::
    /// CacheLockForTests) from right before the publication for `ms`
    /// milliseconds, so every RT try-lock lookup on that root misses for that
    /// long - the state a descheduled readahead worker leaves the cache in,
    /// made certain instead of likely. One-shot. `atProbe` takes the hold
    /// earlier, right after the warm-up and before the warm/cold probe, so the
    /// probe itself has to read through it.
    void setRerootCacheHoldForTest(int ms, bool atProbe = false) {
        rerootCacheHoldAtProbe_.store(atProbe, std::memory_order_relaxed);
        rerootCacheHoldMs_.store(ms < 0 ? 0 : ms, std::memory_order_relaxed);
    }
    /// TEST SEAM (QBX-336): park the running engine's readahead after its
    /// next root copy (AudioEngine::holdReadaheadPassForTest) / let it go on
    /// with that copy. Both false when there is no engine.
    bool holdReadaheadPassForTest(int timeoutMs) {
        auto e = engineSnapshot();
        return e && e->holdReadaheadPassForTest(timeoutMs);
    }
    bool releaseReadaheadPassForTest() {
        auto e = engineSnapshot();
        return e && e->releaseReadaheadPassForTest();
    }
    /// TEST SEAM (QBX-333), MAIN THREAD: run `edit` once, at the next re-root
    /// below the master, after the warm/cold probe has taken the pages it
    /// hands to the pull and before the publication. It is where an edit made
    /// right after the plan flip lands when the first audio block after the
    /// re-root is late: the handed pages were current at the probe, and the
    /// edit decides whether they still are when the pull reads them.
    void setRerootGapEditForTest(std::function<void()> edit) {
        rerootGapEditForTest_ = std::move(edit);
    }

public:
    // THE FROZEN LANE. Unchanged in every respect except one: when the device is
    // already OPEN (the live lane opened it), it ATTACHES rather than re-opening
    // — and the engine it mints is published under the running callback.
    //
    // Returns true when playback actually started (or was already
    // starting/running — idempotent calls are not a failure), false when the
    // CONFIGURED device could not be opened. On false, no engine was created
    // and outputState_/isPlaying() are exactly as they were before the call —
    // this is the "fall back to no output" contract callers rely on: nothing
    // is blocked, nothing crashes, playback simply did not start. The caller
    // decides what a failed start MEANS for the UI (see SMainWindow's Play
    // handler and SApplication::setPlaybackRunning).
    bool startOutput();
    // Stops the FROZEN LANE. Closes the device only when the live lane is OFF.
    void stopOutput();

    // Non-invasive check: open the CONFIGURED output device and immediately
    // close it again, touching none of the state machine above (no
    // deviceState_/outputState_ transition, no callback registration, no
    // engine). Mirrors the Options dialog's input-device probe pattern
    // (loadAudioPage()). Meant for an interactive startup check — "will the
    // device Play is about to use actually open?" — run BEFORE the user ever
    // presses Play, so a stale/unplugged configured device can be reported
    // once, up front, rather than only discovered on first use. A real
    // startOutput() afterwards makes its own attempt exactly as before; this
    // never opens the device for real.
    //
    // Returns true immediately (no I/O) when the device is already open
    // (a live lane or a previous Play already proved it works).
    bool probeOutputDevice();

    // --- the live lane (proposal 21 L1a, design D5) -------------------------

    // Open the device for live monitoring, at `rate` (the project rate), and
    // turn the live lane ON. Idempotent. Returns 0 on success, -1 on refusal.
    //
    // Unlike startOutput() this starts the backend IMMEDIATELY: there is no
    // readahead to prime, and a performer must hear their input the moment they
    // arm. `channels` is the project width the ring will carry.
    //
    // IT REFUSES WHEN THE DEVICE RATE IS NOT THE PROJECT RATE (review fix 3).
    // The live lane stamps its entries in PROJECT frames and the RT sums them
    // straight into the device buffer, so the two only line up while the rates
    // are equal. The frozen lane has a resampler at this seam; the live lane
    // has nowhere to put one, because a ring entry has to carry a position and
    // a resampler makes the frame count fractional. Refusing loudly beats
    // monitoring at the wrong pitch: one log line naming both rates, a counter,
    // and the device closed again iff the frozen lane is not using it.
    // Resolution path (playback/CONTRACT.md known debt): a device-frame-stamped
    // ring, or opening the device at the project rate (ASIO, proposal 35).
    /**
     * PROPOSAL 45 M3 / D4b -- THE LIVE PLAN IS A CLOSURE, so the RT must pop
     * the ring ONLY and must not add the frozen root page.
     *
     * Under `LinearSplit` the ring carries the armed tracks and the frozen root
     * page carries everything else, and the two sum because
     * `master(a u b) == master(a) + master(b)` for a unity sum with an identity
     * map. Once the master lane does ANYTHING -- an insert, a fader, a mute --
     * that identity is gone (twlive::checkMasterShape), and the pump renders
     * the WHOLE master instead: the unarmed tracks reach it as `frozenInputs`,
     * per track, and it applies the master chain itself. Adding the root page
     * on top of that would play the arrangement TWICE, once raw and once
     * through the master chain.
     *
     * Set from the main thread when a plan is published; read on the RT.
     */
    void setLiveMasterClosure( bool closure )
    { setLiveMasterClosure( closure, std::shared_ptr<twComponent>() ); }
    /**
     * The Closure flag AND the frozen lane's re-rooting, together, because
     * they are one decision (proposal 45 AC3.1; design D4b option 1).
     *
     * `frozenRootUnderMaster` is the component the frozen lane must demand and
     * read WHILE this closure is live -- the mixer's bus sum, BELOW the master
     * chain -- so that freezing a root page stops running the master lane's
     * processors on a revalidation worker while the PUMP renders those same
     * instances. Null keeps the engine's own `synthOutput_`.
     *
     * IT IS STORED HERE RATHER THAN PUSHED STRAIGHT AT THE ENGINE because a
     * transport start from stopped MINTS A NEW AudioEngine (design D5's handle
     * swap, twspeaker.cc's atomic_store). An app that had pushed the re-rooting
     * at the old engine would silently lose it, and the new engine would freeze
     * root pages through the master again -- the hazard back, with no log line.
     * Holding it on the speaker means every engine this speaker attaches gets
     * it, including one minted after the plan was published.
     */
    void setLiveMasterClosure( bool closure,
                               const std::shared_ptr<twComponent> &frozenRootUnderMaster );
    bool liveMasterClosure() const
    { return liveMasterClosure_.load( std::memory_order_acquire ); }

    int  openLive( std::uint32_t rate, idx_t channels );

    // How many openLive() calls were refused for a rate mismatch. Process-wide
    // per speaker; the app reads it to explain itself to the user.
    std::uint64_t liveRateRefusals() const
    { return liveRateRefusals_.load( std::memory_order_relaxed ); }

    // Turn the live lane OFF and close the device if the frozen lane is idle.
    // The PUMP must already be stopped: this does not own it (the app does),
    // and closing the device under a running producer would leave it writing
    // into a ring nobody drains.
    void closeLive();

    bool liveActive() const
    { return liveLane_.load( std::memory_order_acquire ) == LiveLaneState::ON; }
    DeviceState deviceState() const
    { return deviceState_.load( std::memory_order_acquire ); }

    // The pump's producer handle. Valid for the lifetime of the speaker; sized
    // by openLive().
    twLiveMixRing &liveRing() { return liveRing_; }
    // QBX-481 (inv. 32): RT callbacks whose live-lane gate ran span by span,
    // because the pull served pages of more than one epoch.
    std::uint64_t liveSpanSplits() const
    { return liveSpanSplits_.load( std::memory_order_relaxed ); }
    // ...and the page boundaries among them that crossed the disarm cut's
    // epoch, where the ring went in or out at once with the page.
    std::uint64_t liveSpanHardEdges() const
    { return liveSpanHardEdges_.load( std::memory_order_relaxed ); }

    // THE LIVE CLOCK (design D2). Stamped by the render callback beside
    // publishPosition(); the pump reads it to decide what position to render.
    const twEngineClock &engineClock() const { return engineClock_; }

    // The arm/disarm crossfade, 2-3 ms (design D2). Applied by the RT sum.
    void setLiveCrossfadeMs( double ms );

    // The device buffer, in PROJECT frames — the publish-lag correction the
    // live clock applies (see twliveclock.h). 0 until a device is open.
    std::uint64_t outputBufferFramesProject() const
    { return bufferFramesProject_.load( std::memory_order_relaxed ); }

private:
    void adoptLiveSeek_( audio::AudioEngine *engine, bool liveOn, bool stamped );   // QBX-538
    // The ONE render callback, for both lanes. A member rather than a lambda so
    // it can be registered once, at device open, and keep working across a
    // frozen-lane start/stop underneath it.
    std::size_t renderCallbackBody( float *out, std::size_t frames,
                                    std::uint32_t channels );
    // Open the device and register the callback if it is not open already.
    // Returns 0 on success. Never starts the backend — the two lanes disagree
    // about when that should happen and each does it itself.
    int  ensureDeviceOpen( std::uint32_t rate );
    // Close the device. Caller must hold NO lock (closeDevice() waits for the
    // render thread) and must have stopped the backend if it was running.
    void closeDeviceNoLock();

    std::atomic<DeviceState>   deviceState_{ DeviceState::CLOSED };
    std::atomic<bool>          liveMasterClosure_{ false };  // proposal 45 M3
    std::atomic<int>           attachHoldMsForTest_{ 0 };   // QBX-275 seam
    std::atomic<int>           deviceStartHoldMsForTest_{ 0 }; // QBX-397 seam
    std::atomic<int>           forcedMisses_{ 0 };          // QBX-320 seam
    std::atomic<bool>          staleRerootForTest_{ false };// QBX-320 seam
    std::atomic<int>           rerootCacheHoldMs_{ 0 };     // QBX-325 seam
    std::atomic<bool>          rerootCacheHoldAtProbe_{ false };
    std::function<void()>      rerootGapEditForTest_;       // QBX-333 seam, main thread
    // Starts the seam's hold if one is armed for this point (main thread).
    void startRerootCacheHold(const std::shared_ptr<twComponent> &root, bool atProbe);
    std::thread                rerootCacheHold_;            // main thread only
    std::atomic<std::uint64_t> discardedMissFrames_{ 0 };   // QBX-320 remedy 3
    std::atomic<std::uint64_t> warmReroots_{ 0 };           // QBX-320 remedy 2
    std::atomic<std::uint64_t> coldReroots_{ 0 };
    // Remedy 2, main thread: demand the new root's pages at the playhead and
    // wait -- bounded -- until the one under the playhead is current.
    void warmRerootTarget( audio::AudioEngine &engine,
                           const std::shared_ptr<twComponent> &root );
    // The re-rooting that travels with that flag (AC3.1). Main-thread only:
    // written by setLiveMasterClosure, read when an engine is attached.
    std::shared_ptr<twComponent> liveFrozenRootUnderMaster_;
    std::atomic<bool>          deviceRunning_{ false };   // backend_->startOutput() done
    std::atomic<LiveLaneState> liveLane_{ LiveLaneState::OFF };

    twLiveMixRing  liveRing_;
    std::atomic<std::uint64_t> seekTickets_{ 0 };   // QBX-538, main thread
    // The RT's place in the ring's stream. It MUST live across callbacks: a
    // 480-frame callback leaves the cursor 480 frames into a 1024-frame entry
    // and the next one has to resume there (review fix 1).
    twLiveMixReader liveReader_;
    twLiveMixState liveFade_;          // RT-thread only
    // QBX-522 (inv. 21 as amended): THE CLOSURE'S OPENING SEAM. Armed by openLive(); the
    // first ring sum after it either finds the frozen lane under a Closure
    // (then the frozen copy fades out as the ring fades in, held in
    // cbFrozenHold_ for the block) or not (then nothing is owed). RT-only once
    // the lane is ON, like liveFade_.
    bool                closureOpenPending_ = false;
    std::vector<float>  cbFrozenHold_;
    std::atomic<std::uint64_t> closureOpenFades_{ 0 };
    twEngineClock  engineClock_;
    std::atomic<std::uint64_t> bufferFramesProject_{ 0 };
    std::atomic<std::uint32_t> liveCrossfadeFrames_{ 0 };
    // Proposal 60 M10: D, see setLiveBackingDelay().
    std::atomic<std::int64_t> liveBackingDelay_{ 0 };
    void retargetReadAhead_( audio::AudioEngine &engine,
                             const std::shared_ptr<twComponent> &root,
                             std::uint64_t path, std::uint64_t flipEpoch,
                             const char *why );
    // The same crossfade in milliseconds, for the engine's read-ahead flip
    // (proposal 60 M8), which counts engine frames rather than device ones.
    std::atomic<double> liveCrossfadeMs_{ 2.5 };
    std::atomic<std::uint64_t> liveRateRefusals_{ 0 };

    // The callback's planar scratch. Members since proposal 21 L1a: the ring
    // sum needs the pull's PLANAR buffers (it sums before the interleave), and
    // a per-callback std::vector on the RT path was recorded debt anyway. Sized
    // at device open; a callback larger than that grows it once and logs.
    std::vector<float>  cbBuf_;
    std::vector<float*> cbChans_;
    std::vector<float*> cbSpanChans_;   // QBX-481: cbChans_ offset to a span
    std::atomic<std::uint64_t> liveSpanSplits_{ 0 };
    std::atomic<std::uint64_t> liveSpanHardEdges_{ 0 };
    std::atomic<bool>   loggedCbGrow_{ false };
};

#endif
