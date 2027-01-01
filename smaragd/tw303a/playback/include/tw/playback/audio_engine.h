#ifndef AUDIO_ENGINE_H
#define AUDIO_ENGINE_H

#include "tw/core/twtypes.h"
#include <cstdint>
#include <memory>
#include <vector>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>

#include "tw/sources/twresampler.h"
#include "tw/schedule/capture_revalidator.h"  // stage 5: demand consumer
#include "tw/playback/twrtquiescence.h"

class twComponent;
class twLatchStreamingOutput;
struct twOutputPage;

namespace audio {

// Playback state for Phase 6b: minimum buffering before playback starts
enum class PlaybackState {
    STOPPED = 0,    // Not playing
    BUFFERING = 1,  // Readahead building initial buffer (3sec)
    PLAYING = 2     // Sufficient buffer; audio flowing
};


/**
 * AudioEngine: Unified audio pull from component graph with sequential frozen pages.
 *
 * Tier 1 Enhancement: Playback Path Refactoring
 * Uses sequential freezePage() rendering (like export) instead of seekTo(),
 * preserving component state during playback looping.
 *
 * Solves: Reverb/delay state loss during playback (correctness issue)
 *
 * Replaces duplicated pull logic in twspeaker.cc and render_session.cc.
 * Handles:
 * - Component graph traversal with frozen pages (no seekTo corruption)
 * - Position management (playhead tracking, loop cycling)
 * - Channel wiring: N planar output buffers, one per PROJECT channel
 * - Loop cycling with state preservation
 *
 * WIDTH (proposal 36 B5). pullBlock() takes N destination buffers, not
 * (outL, outR): the width of a pull is the width of the page the graph froze,
 * and the caller decides how that maps onto its device (twSpeaker owns that
 * rule, exactly as it already owns the rate mismatch). A channel the page does
 * not have is served by the §4.4 clamp — "mono plays on every channel" — so a
 * caller may always ask for as many channels as it has buffers for.
 */
class AudioEngine {
public:
    /**
     * Create an engine for the given synth component.
     *
     * \param synthOutput Component to pull audio from (e.g., rewire root)
     * \param sampleRate  Sample rate for the engine
     */
    AudioEngine(std::shared_ptr<twComponent> synthOutput, uint32_t sampleRate);
    ~AudioEngine();

    /**
     * Pull a block of audio from the component graph into N planar buffers.
     *
     * Safe to call from realtime thread (callback) or render thread. Every
     * buffer is written for the full nFrames on every path, including the miss
     * paths (which zero it) — a caller never has to clear its own scratch.
     *
     * \param outChannels  nChannels pointers, each holding at least nFrames floats
     * \param nChannels    How many destination buffers (>= 1)
     * \param nFrames      Number of frames to pull
     * \return             Number of frames actually produced (0 on error)
     */
    length_t pullBlock(float* const* outChannels, std::size_t nChannels,
                       length_t nFrames);

    /**
     * Move the playhead `nFrames` forward WITHOUT reading a page, wrapping at
     * the cycle end exactly as pullBlock() does (QBX-320, remedy 3).
     *
     * For the one caller whose pull came up short and whose audio it was
     * going to DISCARD anyway: under a Closure plan the frozen lane is not
     * heard, it is only the transport CLOCK (playback inv. 21). A miss there
     * used to stop that clock for the missing frames, and the monitored input
     * then played a block of silence and stayed a block late. Advancing the
     * position keeps "where the playhead is" == "how much the device has
     * played", which is all the frozen lane is for while the pump renders the
     * master. RT pull thread only -- the same thread that owns currentPos_ and
     * the page cursor; updateFrozenPage() re-derives the cursor from the new
     * position on the next pull (inv. 6).
     */
    void advanceWithoutAudio(length_t nFrames);

    /**
     * The width the graph is currently producing — synthOutput_'s declared
     * channel count. A caller sizes its buffers from this; it may still ask
     * pullBlock() for more or fewer (see the §4.4 clamp above).
     */
    std::size_t graphChannels() const;

    /**
     * Seek to an absolute position in the component graph.
     *
     * Called before rendering a time range, or (before the readahead thread is
     * running) at playback start. Resets component state and the readahead
     * frontier, so it MUST NOT be called while startReadahead() is active — it
     * would race the readahead/RT threads. For a live seek during playback use
     * requestSeek() instead.
     *
     * \param offsetSamples  Absolute position in samples
     */
    void seekTo(uint64_t offsetSamples);

    /**
     * Request a live reposition WHILE playing (scrubbing / click-to-seek).
     *
     * Realtime-safe and callable from the UI thread: it only posts the target
     * position. The RT pull thread adopts it at the top of the next pullBlock()
     * — the sole writer of currentPos_ and the frozen-page cursor, so there is
     * no data race — and the readahead thread notices the playhead jump on its
     * next tick and restarts its chain from there (see readaheadLoop). Playback
     * stays PLAYING (no re-buffering); there may be a brief gap until the target
     * pages are frozen. Does NOT touch the component graph directly; the
     * discontinuity is resolved by freezePage()'s reset()+seekTo() at the first
     * page frozen from the new position.
     *
     * \param offsetSamples  Absolute position in samples
     * \param ticket         QBX-538 (plan 61 §3.7): the seek's number
     *                       (twSpeaker's), recorded when the RT adopts it;
     *                       0 = untracked.
     */
    void requestSeek(uint64_t offsetSamples, uint64_t ticket = 0);

    /**
     * QBX-538 (plan 61 §3.7): RT PULL THREAD ONLY. True once after the
     * pullBlock() that adopted a requestSeek(), with that seek's ticket (0 =
     * untracked, or torn by a second request landing inside the adoption).
     */
    bool takeAdoptedSeek(uint64_t &ticket)
    {
        if (!seekAdoptedInPull_) return false;
        seekAdoptedInPull_ = false;
        ticket = adoptedSeekTicket_;
        return true;
    }

    /**
     * Get the current playback position.
     * Lock-free (safe to call from any thread).
     */
    uint64_t currentPosition() const;

    /**
     * Set loop boundaries and enable/disable looping.
     *
     * Unlike seeking, looping uses sequential frozen pages to preserve state.
     * This ensures reverb/delay/grain components maintain state across loop wraps.
     *
     * \param enabled   Whether to loop
     * \param start     Loop start position (samples)
     * \param end       Loop end position (samples)
     */
    void setLoopBoundaries(bool enabled, uint64_t start, uint64_t end);

    // --- THE ROOT IS READ AHEAD (proposal 60 D11, M6 = QBX-411) -------------
    //
    // Every sum of the frozen graph is aligned (D1), so the ROOT's output is
    // the timeline delayed by path(root). The engine therefore reads the root
    // at P + path(root) for timeline position P, and that is the WHOLE of M6:
    // inside the engine every position -- currentPos_, the page cursor, the
    // readahead frontier, the loop bounds, the seek target once adopted -- is
    // a ROOT-READ position (timeline + readAhead()), while every position that
    // crosses the engine's API -- seekTo(), requestSeek(), setLoopBoundaries(),
    // currentPosition() -- is TIMELINE. So the transport, the locator, the
    // published playhead, the live lane's gate and the record anchor all keep
    // speaking timeline, and none of them moved (docs/contracts/
    // POSITION_DOMAINS.md, "the root-read position").
    //
    // setReadAhead() (main thread) only records the TARGET; it is ADOPTED by
    // the next seek, together with the seek's position, by whoever applies
    // the seek (seekTo() on its caller, a requestSeek() on the RT at the top
    // of pullBlock()), so currentPosition() never mixes an old internal
    // position with a new offset. Loop bounds are kept in timeline and
    // re-derived at every adoption. twSpeaker publishes the path of the root
    // it plays (twComponent::publishPathLatency) and sets it before every
    // start, locate and re-root. 0 -- every project with no latent plugin --
    // is the pre-M6 engine, byte for byte.
    //
    // PROPOSAL 60 M8 (QBX-413, D12): A RUNNING TRANSPORT FOLLOWS A CHANGE AT
    // ONCE, UNDER THE FLIP CROSSFADE. `flipEpoch` says which pages are aligned
    // for the new target: the root's content epoch right after the latency
    // publication that produced it. While it is set, the RT keeps reading the
    // root at the OLD offset from pages OLDER than it (the stale-page fallback
    // of proposal 16 already serves them), and refuses to adopt a page of the
    // new alignment at the old offset; the moment a page of epoch >= flipEpoch
    // covers the NEW root-read position (and the readahead frontier is past
    // it), the RT moves to it with the TIMELINE position unchanged -- the
    // read-ahead jumps, the playhead does not -- and blends the first
    // flipCrossfadeFrames() frames linearly from the old stream into the new
    // one: out[i] = (1 - i/N) * old[i] + (i/N) * new[i], i < N, the live
    // lane's flip ramp (twlivering.cc). Never a seek, so nothing is dropped
    // and the transport never stops. kAdoptAtSeek (the default) is M6's
    // contract: only a seek adopts the target.
    //
    // PROPOSAL 60 M10 (QBX-414, D3): THE READ-AHEAD IS SIGNED. The live lane
    // delays the BACKING by D, so the root is read at P + path(root) - D, and
    // with an armed latent chain over a dry mix that is BEHIND the timeline.
    // A root-read position below 0 is silence (the root has no material there,
    // in any alignment): the engine keeps currentPos_ at 0 and owes the
    // difference as a LEAD-IN of silence (leadInFrames()), which the pull
    // serves before it reads page 0. A flip may land in it, and a cycle start
    // may begin in it. With D = 0 the read-ahead is path(root) >= 0 and there
    // is never a lead-in: M6/M8 byte for byte.
    static constexpr uint64_t kAdoptAtSeek = UINT64_MAX;
    void setReadAhead(int64_t frames, uint64_t flipEpoch = kAdoptAtSeek);
    // The flip crossfade's length in engine frames (twSpeaker sets it to the
    // live lane's 2.5 ms). 0 is a hard cut.
    void setFlipCrossfadeFrames(uint32_t frames)
    { flipFadeFrames_.store(frames, std::memory_order_relaxed); }
    uint32_t flipCrossfadeFrames() const
    { return flipFadeFrames_.load(std::memory_order_relaxed); }
    // How many running-transport flips the RT has made (the M8 seam), and the
    // length of the last one's crossfade.
    uint64_t readAheadFlips() const { return readAheadFlips_.load(std::memory_order_relaxed); }
    uint32_t lastFlipFadeFrames() const { return lastFlipFade_.load(std::memory_order_relaxed); }
    int64_t readAhead() const { return readAhead_.load(std::memory_order_acquire); }
    // The read-ahead the NEXT seek adopts (what setReadAhead() last set).
    int64_t pendingReadAhead() const { return pendingReadAhead_.load(std::memory_order_acquire); }
    // The engine's own position: where it reads the ROOT (timeline +
    // readAhead()), clamped at 0 while a lead-in is owed. For the page
    // warm-ups and probes that must name the root page the next pull reads;
    // never for a transport consumer.
    uint64_t rootReadPosition() const { return currentPos_.load(std::memory_order_relaxed); }
    // M10: frames of silence still owed before the root is read from
    // rootReadPosition() (a root-read position below 0). 0 unless D > path.
    uint64_t leadInFrames() const { return leadIn_.load(std::memory_order_relaxed); }

    /**
     * Configure the resampler sample rate.
     * Called after device open or when sample rate changes.
     *
     * \param inRate   Input sample rate (component graph rate)
     * \param outRate  Output sample rate (device or render rate)
     */
    void configureResampling(uint32_t inRate, uint32_t outRate);

    /**
     * Start playback after buffering.
     * Phase 6b: Waits for readahead to build minimum 3-second buffer before transitioning to PLAYING.
     * Returns BUFFERING if not ready, PLAYING when buffer threshold met.
     *
     * \return Playback state: BUFFERING (still waiting) or PLAYING (ready)
     */
    /**
     * HOW MUCH READAHEAD `startPlayback()` WAITS FOR before it will let the
     * frozen lane play — published so that a WARM-UP can demand exactly this
     * window and no more.
     *
     * It is the whole reason a transport start from stopped has an audible
     * lead-in on a heavy project: the readahead is created empty at
     * `startOutput()`, so this many frames of the WHOLE graph have to be
     * frozen before one sample is heard. Anything that can freeze them
     * EARLIER (see `twSpeaker::warmFrozenLane`) turns that wait into a walk
     * over cache hits, because the readahead probes with `getPageIfExists`
     * and advances its frontier without re-freezing a page that is current.
     */
    static constexpr uint64_t primingFrames() { return minBufferFrames_; }

    PlaybackState startPlayback();

    /**
     * Get current playback state.
     * \return Current state: STOPPED, BUFFERING, or PLAYING
     */
    PlaybackState getPlaybackState() const;

    /**
     * Get the condition variable that signals when playback is ready.
     * Used by twSpeaker to wait until readahead has buffered enough.
     * \return Reference to playbackReadyCv
     */
    std::condition_variable& getPlaybackReadyCv() { return playbackReadyCv_; }

    // Read-ahead thread management
    void startReadahead();   // Start pre-computing pages in background
    void stopReadahead();    // Stop read-ahead thread

    // Proposal 19 dataflow stage 5 — readahead as a DEMAND CONSUMER. When a
    // scheduler is set (before startReadahead()), the readahead thread no
    // longer executes freezes: on the first page of its window that is not
    // frozen-and-current it issues ONE demand for the remaining contiguous
    // window (pages predecessor-chained within the demand) and re-checks on
    // the next tick — it never blocks and never renders. Already-valid pages
    // are never demanded (a re-demand would re-render non-caching components
    // out of position order — the stage-4 lesson). The RT callback path is
    // untouched: cache reads + the proposal-16 stale fallback. Null (default)
    // keeps the legacy synchronous requestPage pull.
    void setScheduler(CaptureRevalidator *scheduler) { scheduler_ = scheduler; }

    /**
     * The content epoch of the ROOT PAGE the last pull actually served, or 0
     * when it served none (a miss, or the engine is not PLAYING).
     *
     * Added by proposal 21 L1a for the EPOCH-GATED FLIP (design D2). The RT
     * callback sums a live-lane ring entry onto the root page only once that
     * page is at least as new as the arm's `flipEpoch` — because a stale root
     * page STILL CONTAINS the newly armed track's audio and summing would
     * double it. The RT already holds the page; this is simply the number it
     * is holding, published so the sum can be a pure function of it rather
     * than a second lookup.
     *
     * Lock-free; written by the pull thread, read by the same one.
     */
    std::uint64_t servedContentEpoch() const
    { return servedEpoch_.load( std::memory_order_relaxed ); }

    /**
     * THE EPOCH OF EVERY SPAN THE LAST PULL SERVED (QBX-481, playback inv. 32).
     * One pull can serve two pages - it crosses a page boundary - and they
     * need not be of one epoch: the re-summed page that brings a departing
     * track back may end at the boundary while the next page is still the
     * stale fallback that lacks it, or the other way round. servedContentEpoch()
     * is the LAST page's, so a live-lane verdict taken from it alone sums the
     * ring over the first page as if it were the second: the track doubled (or
     * dropped) up to the boundary. The spans cover the pull's frames in order,
     * each with the epoch of the page (or lead-in) served there; adjacent
     * batches of one epoch are merged, and frames the pull did not produce are
     * not covered (the caller extends the last span). Recorded on the
     * passthrough path only: the resampling path reports none (0), and its
     * caller takes the one verdict as before. Pull thread only.
     */
    struct ServedSpan { std::uint32_t frames = 0; std::uint64_t epoch = 0; };
    static constexpr int kMaxServedSpans = 4;
    int servedSpans( const ServedSpan *&spans ) const
    { spans = servedSpans_; return servedSpanCount_; }

    /**
     * THE LIVE LANE'S PAGE HOLD (QBX-438). Set by the RT callback before every
     * pull: while the live ring still plays entries queued BEFORE a flip, the
     * frozen lane must not ADOPT a root page of epoch >= `epoch` (the flip's
     * re-summed page) - the queued entries are right only over the page they
     * were queued for. The page in hand (or the stale fallback, proposal 16)
     * is served instead, and a running M8 flip whose pages are that new waits
     * too. It is SOFT: when no older page covers the position at all, the new
     * one is adopted rather than going silent (counted, liveHoldMisses()). 0
     * == no hold, which is every pull outside a flip. Pull thread only.
     */
    void setLiveHoldEpoch(std::uint64_t epoch) { liveHoldEpoch_ = epoch; }
    std::uint64_t liveHoldMisses() const
    { return liveHoldMisses_.load( std::memory_order_relaxed ); }

    /**
     * THE LIVE HAND-BACK SEAM (QBX-439, shell inv. 97 item 3 (i); the author's
     * convention live-handback-seam-is-a-crossfade). Set by the RT callback
     * before every pull: `epoch` is the live ring's disarm epoch T (0: none),
     * `fadeFrames` the ring's own crossfade length. When the frozen lane, having
     * served a page OLDER than T, ADOPTS one at least that new - the re-summed
     * page that brings the departing track back while the ring fades its copy
     * out over the same frames - the new page is CROSSFADED in from the page it
     * replaces at the same root position (M8's fadeOldPage_/blendFlipFade_):
     *     out = old + t (new - old) + (1 - t) ring
     * which is the old page plus the track exactly when the ring's copy and the
     * page's are the same material, and a linear 2.5 ms crossfade when they
     * differ. Before, the page came in hard while the ring faded: the track
     * doubled for those frames. Only the page IN HAND at that position is an
     * old stream (a frozen page carries no stale predecessor), so a seam fades
     * once and an edit's re-freeze afterwards is adopted hard; none while an
     * M8 flip fade runs. Pull thread only.
     *
     * THE ARM SEAM (QBX-444) is the mirror: `armEpoch` is the arm epoch A of
     * the ring entries the coming pull plays (0: none). The page that ENDS a
     * held arm (epoch >= A) drops the arriving track while the ring brings it
     * in, so it is crossfaded in from the page in hand at that position by the
     * same rule, and the pull reports it (liveArmSeamStarted()) so the caller
     * fades the ring IN over the same frames:
     *     out = old + t (new - old) + t ring
     * It used to come in hard while the ring faded in: a dip of the arriving
     * track over the ring's fade. Counted apart, liveArmSeamFades().
     */
    // QBX-485 (playback inv. 34): THE RETAKE SEAM, the arm seam's twin for a
    // take-back (twLiveMixRing::setRetake): the page in hand at this position
    // is of [retakeFrom, retakeTo) - it HOLDS the departing members, the ring
    // refuses them - and this one is at least retakeTo and lacks them while
    // the ring sums them again: crossfaded in from the page in hand, the ring
    // faded in over the same frames (reported as liveArmSeamStarted()). A page
    // in hand older than retakeFrom lacks them as the new one does: no seam.
    void setLiveSeam(std::uint64_t epoch, std::uint32_t fadeFrames,
                     std::uint64_t armEpoch = 0,
                     std::uint64_t retakeFrom = 0, std::uint64_t retakeTo = 0)
    {
        liveSeamEpoch_ = epoch; liveSeamFade_ = fadeFrames;
        liveArmSeamEpoch_ = armEpoch; liveArmSeamStarted_ = false;
        liveRetakeFrom_ = retakeFrom; liveRetakeTo_ = retakeTo;
    }
    std::uint64_t liveRetakeSeamFades() const
    { return liveRetakeSeamFades_.load( std::memory_order_relaxed ); }
    std::uint64_t liveSeamFades() const
    { return liveSeamFades_.load( std::memory_order_relaxed ); }
    // QBX-444: whether the LAST pull began an arm seam's crossfade (it begins
    // at that pull's first frame: a page adopted at the root position of the
    // page in hand is the first batch's). Pull thread only, like setLiveSeam.
    bool liveArmSeamStarted() const { return liveArmSeamStarted_; }
    std::uint64_t liveArmSeamFades() const
    { return liveArmSeamFades_.load( std::memory_order_relaxed ); }

    // QBX-522 (playback inv. 21 as amended): THE PAGE IN HAND WHEN THE ROOT CHANGED. A
    // re-root drops the held page (property 6 of the re-root section); the
    // pull keeps it here instead of letting it go, with the read-ahead it was
    // read at, so the caller can fade OUT what the device was hearing - the
    // root ABOVE the master, the arriving track still in it - while the ring
    // brings the master in at a Closure's opening. Pull thread only, like
    // setLiveSeam(); passthrough only (0 frames when resampling).
    bool hasRerootFadeSource() const { return rerootOldPage_ != nullptr; }
    // Copies the kept page(s) at TIMELINE [pos, pos + frames) into `dst`
    // (zeroed first) and returns how many frames from the first one it
    // covered contiguously.
    std::size_t readRerootFadeSource( float *const *dst, std::size_t nChannels,
                                      std::size_t frames, std::uint64_t pos ) const;
    void releaseRerootFadeSource()
    { rerootOldPage_ = nullptr; rerootOldNext_ = nullptr; }

    /**
     * THE START DIAGNOSTIC (QBX-397). What the RT's page lookup did last time,
     * and why the last pull came up short -- published by the pull thread as
     * plain codes (a relaxed store, nothing more), so the device callback can
     * copy them for the FIRST block of a transport start and the speaker can
     * log that one block off the RT. The rate-limited FOUND/UNDERRUN logs in
     * updateFrozenPage() cannot answer "what did the first block find": they
     * share one counter.
     */
    enum class PageLookup : std::uint8_t {
        None = 0,       // no lookup yet
        Held,           // the held page still covered the position
        Handed,         // taken from a re-root handoff (QBX-325)
        Found,          // looked up: current, valid, right width and start
        StaleHeld,      // proposal-16 fallback: the held, stale page
        StaleFallback,  // proposal-16 fallback: a stale page from the cache
        MissBusy,       // the cache's try-lock was held by another thread
        MissAbsent,     // the cache had no page at that position
        MissNotCurrent, // a page was there but not valid/current/usable
    };
    enum class PullExit : std::uint8_t {
        None = 0,       // no pull yet
        Full,           // the pull served every frame it was asked for
        NoPage,         // short: updateFrozenPage() left no usable page
        Frontier,       // short: readahead frontier not past the position
                        // (no longer produced since QBX-483, playback inv. 30)
        Other,          // short for another reason (root gone, batch 0)
    };
    PageLookup lastPageLookup() const
    { return (PageLookup) lastPageLookup_.load( std::memory_order_relaxed ); }
    PullExit lastPullExit() const
    { return (PullExit) lastPullExit_.load( std::memory_order_relaxed ); }
    static const char *pageLookupName( PageLookup l );
    static const char *pullExitName( PullExit e );

    /// What the page at the playhead looks like to a BLOCKING reader
    /// (getPagesInRange, not the RT's try-lock) -- the state the device start
    /// was gated on. Off the RT only.
    struct StartPageProbe {
        bool          haveRoot      = false;
        bool          present       = false;
        bool          valid         = false;   // validAspects != 0
        bool          epochCurrent  = false;
        bool          startMatches  = false;
        std::uint64_t pos           = 0;
        std::uint64_t pageStart     = 0;
        std::uint64_t frontier      = 0;
        bool usable() const { return present && valid && epochCurrent && startMatches; }
    };
    StartPageProbe probeStartPage() const;

    /**
     * RE-ROOT THE FROZEN LANE BELOW THE MASTER CHAIN (proposal 45 M3, AC3.1's
     * engine half; design D4b option 1).
     *
     * The readahead and the RT's frozen-page read normally address
     * `synthOutput_`, which is the mixer's REWIRE -- everything, master chain
     * included. Under a CLOSURE plan that is the two-thread hazard D4b names:
     * freezing a root page runs the master lane's twPluginSlotProcessors on a
     * revalidation worker while the PUMP renders those same instances to
     * produce the master's audio at all. One plugin instance, two threads.
     *
     * Handed the mixer's twMixer (the bus sum, BELOW the master chain), the
     * frozen lane demands and reads pages that stop short of the master, and
     * the pump is the only renderer of the master's processors. `nullptr`
     * restores `synthOutput_`.
     *
     * WHAT THIS DELIBERATELY DOES NOT CHANGE: `graphChannels()` still reports
     * `synthOutput_`'s declared width. That number is the PROJECT's width and
     * feeds twSpeaker's device rule; a re-rooting is about which component's
     * pages are demanded, never about how wide the project is.
     *
     * Main thread only, and it is NOT hot -- it moves exactly when a live plan
     * flips between Linear and Closure. The held page and the readahead
     * frontier belong to the OLD root, so a change drops both through the same
     * seek-pending seam a locator jump uses; without that the RT would go on
     * serving rewire pages while the readahead filled the mixer's.
     *
     * It is called on a RUNNING engine, so the root is PUBLISHED, not assigned
     * (QBX-287; see frozenDemandRoot_ below): the call may wait -- bounded --
     * for the RT pull to finish the one block that may still be reading the old
     * root, so that the old root is never released under it.
     */
    void setFrozenDemandRoot( const std::shared_ptr<twComponent> &root,
                              std::shared_ptr<twOutputPage> warmPage = nullptr,
                              std::shared_ptr<twOutputPage> warmNextPage = nullptr );
    /// QBX-325: `warmPage` and `warmNextPage`, when given, are the new root's
    /// page under the playhead and the one after it, already CURRENT
    /// (twSpeaker's re-root warm-up made and probed them). They are HANDED to
    /// the pull with the re-root, so the blocks after it reach them without
    /// the RT's lookup, which is a try-lock on the root's cache
    /// (twComponent::getPageIfExists) and misses whenever a demand worker
    /// freezing that root holds the lock. See the playback CONTRACT, "The
    /// frozen lane RE-ROOTS", property 8.
    ///
    /// Process-wide count of pages the pull took from a re-root handoff
    /// instead of the cache. Cumulative; a gate's witness that the handoff,
    /// not a lucky lookup, served the blocks after a re-root.
    static std::uint64_t rerootHandoffsAdopted()
    { return rerootHandoffsAdopted_.load(std::memory_order_relaxed); }

    /// QBX-464: process-wide count of page CROSSINGS whose own lookup found
    /// the cache's try-lock busy and that were served from the page the pull
    /// had looked up ahead of the crossing (nextFrozenPage_) instead of
    /// coming up short. Cumulative; the witness that the look-ahead, not a
    /// lucky lookup, carried a crossing. See the playback CONTRACT inv. 23.
    static std::uint64_t busyCrossingsServed()
    { return busyCrossingsServed_.load(std::memory_order_relaxed); }

    /// QBX-336: process-wide count of readahead demands REFUSED because the
    /// root the pass had copied was no longer the published one by the time
    /// the scheduler would have planned it (CONTRACT "The frozen lane
    /// RE-ROOTS", property 10). Cumulative; a gate's witness that the refusal,
    /// not a lucky schedule, kept a superseded root's nodes out of the graph.
    static std::uint64_t supersededRootDemands()
    { return supersededRootDemands_.load(std::memory_order_relaxed); }

    /// TEST SEAM (QBX-336): PARK the readahead's next pass right after it
    /// took its one owning copy of the root (property 6), and keep it parked
    /// until released - the state a readahead descheduled between that copy
    /// and its demand leaves behind, made certain instead of rare. A re-root
    /// published meanwhile is NOT seen by the parked pass: released, it goes
    /// on with the OLD root. `holdReadaheadPassForTest` arms the hold and
    /// returns once the readahead is parked (false if it did not park within
    /// `timeoutMs`); `releaseReadaheadPassForTest` lets it go (false if nothing
    /// was parked). A parked pass gives up by itself after 10 s.
    bool holdReadaheadPassForTest( int timeoutMs );
    bool releaseReadaheadPassForTest();
    /// TEST SEAM (QBX-483): the same park, at another point - right after a
    /// pass that saw a PLAYHEAD JUMP (a seek) has stored its restarted
    /// frontier, before its window loop walks a single page. The state a
    /// readahead descheduled there leaves the pull in, made certain:
    /// `armReadaheadJumpHoldForTest` arms it and returns at once (the jump is
    /// yet to happen), `waitReadaheadParkedForTest` returns once a pass is
    /// parked (false after `timeoutMs`), and `releaseReadaheadPassForTest`
    /// lets it go.
    void armReadaheadJumpHoldForTest();
    bool waitReadaheadParkedForTest( int timeoutMs );

    /// Whether the readahead thread is running, i.e. whether a re-root lands
    /// on a lane that is already serving pages (QBX-320: only then is there a
    /// held page and a frontier for the new root to be cold against).
    bool readaheadActive() const
    { return readaheadRunning_.load(std::memory_order_relaxed); }

    /// The component the FROZEN lane demands and reads, as an owning handle:
    /// `synthOutput_` unless setFrozenDemandRoot installed another. NOT for the
    /// RT thread -- it goes through std::atomic_load, which libstdc++ answers
    /// with a pooled mutex. The pull reads `rtFrozenRoot_` instead (QBX-287).
    std::shared_ptr<twComponent> frozenRoot() const;

    /// Test seam (QBX-287): how many roots setFrozenDemandRoot() could not yet
    /// prove the pull thread had stopped reading, and so still keeps alive.
    /// Main thread only.
    std::size_t retiredRootCountForTest() const { return retiredRoots_.size(); }

    /// QBX-297: how many engines, process-wide, were destroyed on a thread
    /// twRtThreadGuard marks as the RT callback. Must stay 0: ~AudioEngine
    /// joins the readahead thread. twSpeaker's callback never owns an engine
    /// (playback CONTRACT invariant 12), so only a regression can count here.
    static int destroyedOnRtThreadCount()
    { return destroyedOnRtThread_.load(std::memory_order_relaxed); }
    /// QBX-297 test seam: engines destroyed so far, on any thread.
    static int destroyedCount()
    { return destroyed_.load(std::memory_order_relaxed); }

private:
    static std::atomic<int> destroyedOnRtThread_;
    static std::atomic<int> destroyed_;
    std::shared_ptr<twComponent> synthOutput_;
    // HOW THE FROZEN ROOT IS PUBLISHED (QBX-287; playback CONTRACT, "The frozen
    // lane RE-ROOTS"). setFrozenDemandRoot() runs on the main thread while the
    // RT pull and the readahead are running, so the root is read by three
    // threads and written by one:
    //
    //  * frozenDemandRoot_ is the OWNING handle. Null means "synthOutput_",
    //    which is what every path did unconditionally before proposal 45 M3.
    //    Written with std::atomic_store, read with std::atomic_load -- by the
    //    main thread and by the readahead, which takes ONE owning copy per pass.
    //    Neither is the RT, so the lock libstdc++ hides in those calls is fine.
    //  * rtFrozenRoot_ is what the RT pull reads, ONCE per block: a raw pointer
    //    with the synthOutput_ fallback already resolved, so it is non-null
    //    whenever synthOutput_ is. A raw pointer cannot be the last reference,
    //    so the RT never destroys a root and never touches a refcount.
    //  * pullSeq_ is odd while pullBlock() is inside a block. The setter
    //    publishes the new raw pointer and then waits (bounded) for the pull to
    //    leave any block that may have read the old one, BEFORE the old owning
    //    handle is dropped. If the bound runs out the old root is parked in
    //    retiredRoots_ (main thread only) and released at the next setter call
    //    that does observe a quiescent pull, or with the engine.
    std::shared_ptr<twComponent> frozenDemandRoot_;
    // QBX-336 test seam: 0 idle, 1 armed, 2 parked, 3 released.
    std::mutex              passHoldMutex_;
    std::condition_variable passHoldCv_;
    int                     passHoldState_ = 0;
    std::atomic<bool>       passHoldArmed_{false};
    // QBX-483: where the armed hold parks - 0 at the pass's root copy
    // (QBX-336), 1 right after a playhead jump's frontier store.
    std::atomic<int>        passHoldAt_{0};
    void parkPassForTest_();
    // THE RE-ROOT HANDOFF (QBX-325; CONTRACT "The frozen lane RE-ROOTS",
    // property 8). handoffPages_ are written by the MAIN thread only while
    // handoffReady_ is false AND the pull has been seen quiescent after that
    // store, so no block can be reading them; the pull reads them only inside
    // a block that loaded handoffReady_ true, and copies one (a refcount
    // increment: lock-free, no allocation). They are references themselves,
    // so a handed page cannot die on the RT while the handoff is armed; they
    // are released at the next root change.
    std::shared_ptr<twOutputPage> handoffPages_[2];
    std::atomic<twComponent *>    handoffRoot_{nullptr};
    std::atomic<bool>             handoffReady_{false};
    static std::atomic<std::uint64_t> rerootHandoffsAdopted_;
    static std::atomic<std::uint64_t> busyCrossingsServed_;   // QBX-464
    static std::atomic<std::uint64_t> supersededRootDemands_;
    // Pull thread only: set by a root change and by a seek, cleared once the
    // playhead reaches a page the handoff does not hold.
    bool rtHandoffActive_ = false;
    // Pull thread: the handed page for `pageStartPos`, if it is one the fast
    // path would accept; nullptr otherwise.
    const std::shared_ptr<twOutputPage> *rerootHandoffFor( twComponent *root,
                                                           offset_t pageStartPos,
                                                           uint64_t epochNow,
                                                           idx_t widthNow );
    std::atomic<twComponent *> rtFrozenRoot_{nullptr};
    twRtQuiescence pullSeq_;   // the handshake (twrtquiescence.h)
    std::vector<std::shared_ptr<twComponent>> retiredRoots_;
    // Pull thread only: the root currentFrozenPage_ was read from. A block that
    // reads a different root drops the held page itself, so no block can serve
    // one root's page under another root's epoch, whatever order it observes
    // the root and the seek seam in.
    twComponent *rtHeldRoot_ = nullptr;
    uint32_t engineSampleRate_;  // The engine's native sample rate

    // Frozen page rendering state (Tier 1 enhancement)
    // Maintains sequential frozen pages for state continuity during playback
    std::shared_ptr<twOutputPage> currentFrozenPage_;
    std::shared_ptr<twOutputPage> prevFrozenPage_;  // For state resumption
    // QBX-464 (playback inv. 23): THE NEXT PAGE, looked up by the pull thread
    // ahead of the crossing into it (the last quarter of the held page), with
    // the root it came from and its generation then. Pull thread only. Used
    // ONLY when the crossing's own lookup finds the cache's try-lock busy, and
    // then fed to the same adoption ladder a lookup result goes through.
    std::shared_ptr<twOutputPage> nextFrozenPage_;
    const twComponent *nextFrozenRoot_ = nullptr;
    uint64_t nextFrozenGen_ = 0;
    uint64_t currentPageStartPos_;
    size_t pageFrameOffset_;  // Current offset within page's sample buffer
    uint64_t currentPageGeneration_{0};  // Track page generation to detect invalidation
    uint32_t cachedPageValidFrames_{0};  // Phase 2 perf: Cache validFrames to avoid repeated loads

    // Resampling. ONE twResampler PER CHANNEL: the class documents itself as
    // "a single mono channel" and carries per-channel interpolation state, so a
    // shared one would smear the channels together the moment the device rate
    // differs from the project rate (proposal 36 B5). The vector is sized in
    // configureResampling() from the graph's declared width and never resized
    // on the RT path.
    std::vector<twResampler> resamplers_;
    bool passthrough_ = true;         // cached: resamplers_ are all identity
    double rateRatio_;  // output / input sample rate
    // Pre-allocated per-channel resampling buffers (Phase 1 perf optimization),
    // allocated in configureResampling() and reused per block. Flat storage plus
    // a stride, so growing them is one allocation rather than N.
    std::vector<float> resampleBuf_;
    std::size_t resampleStride_ = 0;
    std::size_t resampleChannels_ = 0;
    void ensureResampleBuffers(std::size_t channels, std::size_t frames);
    void resetResamplers();

    // Playback state management (Phase 6b: minimum buffering before playback)
    std::atomic<PlaybackState> playbackState_{PlaybackState::STOPPED};
    static constexpr uint64_t minBufferFrames_ = 144000;       // ~3 seconds at 48kHz; readahead sizes its page window to cover this
    static constexpr uint64_t underrunThresholdFrames_ = 48000; // 1 second at 48kHz (Phase 6b confirmed)

    // Loop state (atomic for lockfree access)
    std::atomic<bool> cycleEnabled_{false};
    std::atomic<uint64_t> loopStart_{0};
    std::atomic<uint64_t> loopEnd_{0};
    // Proposal 60 M6: the read-ahead in force, the one the next seek adopts,
    // and the loop bounds in TIMELINE (loopStart_/loopEnd_ are root-read).
    // M10: SIGNED (path(root) - D), see setReadAhead().
    std::atomic<int64_t> readAhead_{0};
    std::atomic<int64_t> pendingReadAhead_{0};
    std::atomic<uint64_t> loopStartTl_{0};
    std::atomic<uint64_t> loopEndTl_{0};
    void adoptReadAhead_();   // readAhead_ = pending; loop bounds re-derived
    // M10: the root-read position is currentPos_ - leadIn_. leadIn_ > 0 only
    // while currentPos_ == 0: the silence a negative root-read position owes.
    // Written by whoever applies a seek or a flip (the RT, or seekTo() before
    // the device runs), read by currentPosition() anywhere.
    std::atomic<uint64_t> leadIn_{0};
    // The lead-in a cycle wrap re-arms (a cycle start whose root-read
    // position is below 0); loopStart_ is then 0.
    std::atomic<uint64_t> loopStartLeadIn_{0};
    // ...and the lead-in at which a cycle END below root position 0 is reached.
    std::atomic<uint64_t> loopEndLeadIn_{0};
    // RT (and advanceWithoutAudio): how many of the next `want` frames are
    // lead-in silence, consumed; wraps a cycle that ends inside the lead-in.
    length_t takeLeadIn_(length_t want);
    void setRootReadPos_(int64_t rr);        // currentPos_/leadIn_ from a signed position
    void applyLoopBounds_(int64_t ra);       // loopStart_/loopEnd_/loopStartLeadIn_ from timeline
    // Proposal 60 M8: the flip (see setReadAhead()). pendingFlipEpoch_ is
    // written BEFORE pendingReadAhead_ (release), so an RT that sees a new
    // target sees its epoch. The rest is RT-private.
    std::atomic<uint64_t> pendingFlipEpoch_{kAdoptAtSeek};
    std::atomic<uint32_t> flipFadeFrames_{120};   // 2.5 ms at 48 kHz until set
    std::atomic<uint64_t> readAheadFlips_{0};
    std::atomic<uint32_t> lastFlipFade_{0};
    uint64_t flipHoldEpoch_ = 0;     // RT: pages >= this are the NEW alignment
    uint64_t liveHoldEpoch_ = 0;     // RT: QBX-438, see setLiveHoldEpoch()
    std::atomic<uint64_t> liveHoldMisses_{0};
    uint64_t liveSeamEpoch_ = 0;     // RT: QBX-439, see setLiveSeam()
    uint32_t liveSeamFade_  = 0;
    std::atomic<uint64_t> liveSeamFades_{0};
    uint64_t liveArmSeamEpoch_ = 0;  // RT: QBX-444, see setLiveSeam()
    bool liveArmSeamStarted_ = false;
    std::atomic<uint64_t> liveArmSeamFades_{0};
    uint64_t liveRetakeFrom_ = 0;    // RT: QBX-485, see setLiveSeam()
    uint64_t liveRetakeTo_   = 0;
    std::atomic<uint64_t> liveRetakeSeamFades_{0};
    std::shared_ptr<twOutputPage> fadeOldPage_;   // RT: the old stream's page
    // RT: QBX-522, see readRerootFadeSource().
    std::shared_ptr<twOutputPage> rerootOldPage_;
    std::shared_ptr<twOutputPage> rerootOldNext_;
    int64_t rerootOldReadAhead_ = 0;
    uint64_t rerootOldGen_ = 0, rerootOldNextGen_ = 0;   // repurposed => not read
    std::size_t fadeOldOffset_ = 0;  // RT: frame in fadeOldPage_ of fade frame 0
    uint32_t fadeLen_ = 0;           // RT: N of the running crossfade
    uint32_t fadeDone_ = 0;          // RT: frames of it already applied
    // RT, at the top of every batch: arm the hold, or make the flip.
    // `want`: the engine frames this pull will read (every page they touch
    // at the new position must already be of the new alignment).
    void maybeFlipReadAhead_(twComponent *root, uint64_t want);
    // RT: blend the next `n` frames of channel `c` (already holding the NEW
    // stream at `dst`) with the old one; the caller advances fadeDone_ once.
    void blendFlipFade_(float *dst, std::size_t c, std::size_t n) const;
    void cancelFlipFade_() { fadeLen_ = fadeDone_ = 0; fadeOldPage_.reset(); }
    std::atomic<uint64_t> currentPos_{0};

    // Live-seek request (requestSeek): posted by the UI thread, adopted by the
    // RT pull thread at the top of pullBlock(). seekPending_ is the handshake;
    // seekTarget_ carries the absolute position.
    std::atomic<bool> seekPending_{false};
    std::atomic<uint64_t> seekTarget_{0};
    // QBX-538: the pending seek's ticket (posted with the target), and the
    // adopted one (RT pull thread only; see takeAdoptedSeek()).
    std::atomic<uint64_t> seekTicket_{0};
    std::atomic<uint64_t> seekSeq_{0};   // even: the pair is stable
    uint64_t adoptedSeekTicket_ = 0;
    bool     seekAdoptedInPull_ = false;

    // Helper: manage frozen page transitions and state continuity (read-only on
    // audio thread). Both the page choice AND the read cursor (pageFrameOffset_,
    // currentPageStartPos_, cachedPageValidFrames_) are settled here, derived
    // from desiredPos — no caller may carry the cursor across a position jump.

    // `root` is the block's one read of rtFrozenRoot_ (QBX-287).
    void updateFrozenPage(uint64_t desiredPos, twComponent *root);
    // The content epoch of the page updateFrozenPage() ended up holding, or 0.
    std::atomic<uint64_t> servedEpoch_{0};
    ServedSpan servedSpans_[kMaxServedSpans];   // RT: QBX-481, see servedSpans()
    int        servedSpanCount_ = 0;
    void noteServedSpan_( std::uint64_t frames, std::uint64_t epoch )
    {
        if( frames == 0 ) return;
        if( servedSpanCount_ > 0 &&
            ( servedSpans_[servedSpanCount_ - 1].epoch == epoch ||
              servedSpanCount_ == kMaxServedSpans ) ) {
            // Merged; a fifth epoch in one pull (never seen) joins the last.
            servedSpans_[servedSpanCount_ - 1].frames += (std::uint32_t) frames;
            if( servedSpans_[servedSpanCount_ - 1].epoch != epoch )
                servedSpans_[servedSpanCount_ - 1].epoch = epoch;
            return;
        }
        servedSpans_[servedSpanCount_].frames = (std::uint32_t) frames;
        servedSpans_[servedSpanCount_].epoch  = epoch;
        ++servedSpanCount_;
    }
    // QBX-397: lastPageLookup()/lastPullExit(), as their enum values.
    std::atomic<std::uint8_t> lastPageLookup_{0};
    std::atomic<std::uint8_t> lastPullExit_{0};
    void notePageLookup(PageLookup l)
    { lastPageLookup_.store((std::uint8_t) l, std::memory_order_relaxed); }
    // Read-ahead thread: pre-computes pages to keep ahead of playhead
    std::thread readaheadThread_;
    std::atomic<bool> readaheadRunning_{false};
    std::mutex readaheadMutex_;
    std::condition_variable readaheadCv_;
    std::condition_variable playbackReadyCv_;  // Signals twSpeaker when buffer ready for playback
    std::shared_ptr<twOutputPage> readaheadPrevPage_;   // State chain for read-ahead
    // THE READAHEAD FRONTIER: everything below it is confirmed frozen. ONE
    // writer, the readahead thread (plus the resets in seekTo() and
    // startReadahead(), which run before that thread starts); READ by pullBlock
    // on the RT (its gap diagnostics) and by startPlayback() on the main thread
    // (the priming gate). Atomic since QBX-298 -- it was a plain uint64_t and
    // TSan named it on all three threads. Stores are release and come only
    // after the page is confirmed frozen; the two foreign readers load acquire;
    // the readahead's own reads are relaxed (it is the writer).
    std::atomic<uint64_t> readaheadComputedUpTo_{0};

    // Stage 5: scheduler consumer state (readahead thread only). The pending
    // demand handle stops the 20ms tick from re-issuing an identical demand
    // while its nodes are still in flight; re-issue happens when it completes
    // (or the wanted window/epoch moved on).
    CaptureRevalidator *scheduler_ = nullptr;           // borrowed, optional
    std::shared_ptr<CaptureRevalidator::GraphDemand> pendingDemand_;
    uint64_t pendingDemandStart_{0};
    uint64_t pendingDemandEnd_{0};
    // The content epoch the pending demand was issued AGAINST. Without it the
    // coverage test above is purely positional, so an edit made while a demand
    // is in flight issues no new demand and the pre-edit mix keeps playing until
    // the stale demand happens to finish — up to the whole readahead window
    // (~4 s at 48 kHz). That is why edits and solo/mute clicks read as "ignored"
    // rather than merely late. 0 = no demand issued yet.
    uint64_t pendingDemandEpoch_{0};

    // fix/loop-behaviour, issue h: a SECOND window, demanded/frozen AHEAD OF
    // THE WRAP, so the loop-start pages are already current by the time
    // pullBlock() actually crosses loopEnd_ — before this the whole readahead
    // window was spent on pages PAST loopEnd_ that could never be played, and
    // no page at loopStart_ was ever demanded until the playhead got there.
    // Same shape as the range-A members above, mirrored rather than reused:
    // range A tracks "the rest of THIS pass" and range B tracks "the START of
    // the NEXT pass", and the two chains (state continuity via
    // readaheadPostWrapPrevPage_) must stay independent because the pages are
    // not contiguous with each other.
    std::shared_ptr<twOutputPage> readaheadPostWrapPrevPage_;
    // How far into the loop-start pages (an ABSOLUTE project-frame position,
    // the SAME coordinate space as readaheadComputedUpTo_ — it names a real
    // timeline position, loopStart_ onward, not an offset) THIS pass has
    // pre-fetched ahead of the wrap it is going to hit. 0 = nothing pre-fetched
    // for the upcoming pass yet. Consumed (reset to 0) the instant a wrap is
    // detected and its value is adopted as the new readaheadComputedUpTo_ —
    // see readaheadLoop()'s jump detector — so it always describes "ahead of
    // the wrap that has not happened YET", never a stale prior pass's.
    //
    // Same publication as readaheadComputedUpTo_ (QBX-298): written by the
    // readahead thread only, read acquire by startPlayback() on the main thread.
    std::atomic<uint64_t> readaheadPostWrapComputedUpTo_{0};
    std::shared_ptr<CaptureRevalidator::GraphDemand> pendingDemand2_;
    uint64_t pendingDemandStart2_{0};
    uint64_t pendingDemandEnd2_{0};
    uint64_t pendingDemandEpoch2_{0};

    void readaheadLoop();  // Entry point for read-ahead thread
};

}  // namespace audio

#endif  // AUDIO_ENGINE_H
