#include "tw/playback/twspeaker.h"
#include "tw/playback/twliveplan.h"

#include "tw/devices/audio_backend.h"
#include "tw/playback/playback_context.h"
#include "tw/pages/io_vector.h"
#include "tw/graph/twnegotiator.h"
#include "tw/core/twsyslog.h"
#include "tw/core/twlog.h"
#include "tw/devices/midi_out_scheduler.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>

// PROPOSAL 60 M6 (D11): publish the path latency of the root the engine is
// about to play -- the graph's own walk, main thread -- and have the engine
// read it that far ahead from its next seek on. Every start, locate and
// re-root calls this before it seeks, so the read-ahead always belongs to the
// root being read. 0 for a graph with no latent plugin: the pre-M6 engine.
//
// PROPOSAL 60 M10 (D3): LESS THE LIVE LANE'S BACKING DELAY D. With an armed
// latent chain the backing is read D later, so the root is read at
// P + path(root) - D, which may be behind the timeline (a lead-in of silence,
// AudioEngine::setReadAhead()). D is 0 with no live lane or with constrain on,
// and then this is M6's read-ahead byte for byte.
static std::int64_t syncReadAhead(audio::AudioEngine &engine,
                                  const std::shared_ptr<twComponent> &root,
                                  std::int64_t backingDelay)
{
    const std::int64_t path = root ? (std::int64_t) twComponent::publishPathLatency(root) : 0;
    const std::int64_t ra = path - backingDelay;
    engine.setReadAhead(ra);
    return ra;
}

// The ROOT-READ position the engine's next seek will land on: the timeline
// playhead plus the read-ahead that seek adopts. What a warm-up or a probe of
// the root's pages must name (M6); never a transport position.
static offset_t nextRootReadPosition(const audio::AudioEngine &engine)
{
    // M10: a position below 0 is the lead-in; its first page is page 0.
    const std::int64_t p = (std::int64_t) engine.currentPosition() + engine.pendingReadAhead();
    return (offset_t) (p > 0 ? p : 0);
}


// All diagnostic output in this file goes through the log sink under the
// "playback" category, tagged with the function so each line is self-locating
// and greppable. TwLog flushes the console tee immediately, so the last message
// before a crash/hang is still never lost in a buffer.
#define TWSPK_LOG( fmt, ... ) \
    TW_LOGD( "playback", "twSpeaker::%s: " fmt, __func__, ##__VA_ARGS__ )

twSpeaker::twSpeaker(tw303aEnvironment &env0)
    : twComponent(env0),
      backend_(audio::createAudioBackend()),
      isPlaying_(false)
{
    TWSPK_LOG( "using audio backend '%s'", backend_->name() );
}

twSpeaker::~twSpeaker()
{
    TWSPK_LOG( "destroying (isPlaying=%d, live=%d)", (int) isPlaying_.load(),
               (int) liveActive() );
    liveLane_.store(LiveLaneState::OFF, std::memory_order_release);
    if (deviceRunning_.load(std::memory_order_relaxed) || isPlaying_)
        backend_->stopOutput();
    backend_->closeDevice();
    deviceRunning_.store(false, std::memory_order_relaxed);
    deviceState_.store(DeviceState::CLOSED, std::memory_order_release);
    if (rerootCacheHold_.joinable()) rerootCacheHold_.join();   // QBX-325 seam
}

std::shared_ptr<audio::AudioEngine> twSpeaker::engineSnapshot() const
{
    std::lock_guard<std::mutex> lock(engineMutex_);
    return audioEngine_;
}

void twSpeaker::publishEngine(std::shared_ptr<audio::AudioEngine> next)
{
    // HOW THE ENGINE IS PUBLISHED (QBX-297; playback CONTRACT invariant 12).
    // The callback reads `rtEngine_`, a raw pointer, inside a callbackSeq_
    // block; it never owns an engine. So the engine this call replaces may be
    // released only once no callback block can still be using it -- and its
    // destructor joins the readahead thread, so it runs here, with no lock
    // held, and never on the RT.
    std::vector<std::shared_ptr<audio::AudioEngine>> dying;
    {
        // Writers are serialised (startOutput's publish, and releaseEngine
        // from stopOutput and from the monitor thread's teardown), so that the
        // quiescence one of them observes covers everything it releases. The
        // callback never takes either lock; engineSnapshot() takes only the
        // leaf, which is never held across the wait.
        std::lock_guard<std::mutex> publish(enginePublishMutex_);
        std::shared_ptr<audio::AudioEngine> old;
        {
            std::lock_guard<std::mutex> lock(engineMutex_);
            old = std::move(audioEngine_);
            audioEngine_ = next;
        }
        rtEngine_.store(next.get(), std::memory_order_seq_cst);
        if (!old && retiredEngines_.empty()) return;   // nothing to release

        if (callbackSeq_.awaitQuiescent()) {
            // Everything parked earlier was replaced before this store, and the
            // callback is now past a block boundary after it.
            dying = std::move(retiredEngines_);
            retiredEngines_.clear();
            if (old) dying.push_back(std::move(old));
        } else {
            TWSPK_LOG( "the callback did not leave its block within the bound; "
                       "the replaced engine is kept alive until a later publish "
                       "or the speaker's end (QBX-297)" );
            if (old) retiredEngines_.push_back(std::move(old));
        }
        retiredEngineCount_.store(retiredEngines_.size(), std::memory_order_release);
    }
    // ~AudioEngine joins the readahead thread; run it with no lock held.
    dying.clear();
}

void twSpeaker::releaseEngine()
{
    publishEngine(nullptr);
    // The frozen lane is gone; what the clock last published describes a
    // playhead that no longer exists (design D2). The pump falls back to its
    // virtual counter on the next block.
    engineClock_.invalidate();
}

bool twSpeaker::startOutput()
{
    // Phase 1: Check and transition state atomically
    {
        std::lock_guard<std::mutex> lock(mutex());
        if (isPlaying_) return true;

        OutputState curState = outputState_.load(std::memory_order_relaxed);
        if (curState != OutputState::STOPPED) {
            TWSPK_LOG( "already starting or playing (state=%d)", (int)curState );
            return true;
        }

        TWSPK_LOG( "ENTER - backend=%p, outputDeviceId=%s",
                   backend_.get(), outputDeviceId_.c_str() );

        outputState_.store(OutputState::OPENING, std::memory_order_relaxed);
    } // Release stateMutex_ before expensive I/O

    // Phase 2: Expensive I/O (no lock held)
    std::uint32_t graphRate = (std::uint32_t) env.getSRate();
    if (!pInputPlugs_.empty() && pInputPlugs_[0] != nullptr) {
        graphRate = pInputPlugs_[0]->getFormat().sampleRate;
    }

    // THE ATTACH (proposal 21 L1a, design D5). When the live lane already has
    // the device open, Play must NOT re-open it: the callback is running, a
    // performer is hearing their input through it, and closing/reopening would
    // be an audible hole for no reason. ensureDeviceOpen() is a no-op then.
    const bool deviceWasOpen =
        ( deviceState_.load(std::memory_order_acquire) == DeviceState::OPEN );
    if (ensureDeviceOpen(graphRate) != 0) {
        std::lock_guard<std::mutex> lock(mutex());
        outputState_.store(OutputState::STOPPED, std::memory_order_relaxed);
        return false;
    }
    if (deviceWasOpen)
        TWSPK_LOG( "device already OPEN (live lane) — attaching the frozen lane "
                   "without re-opening" );

    // Negotiate rates (no lock needed)
    {
        twNegotiator negotiator(env);
        negotiator.negotiate(shared_from_this(), backend_->supportedRates());
    }

    const audio::AudioConfig cfg = backend_->getConfig();

    // Get synth output component from the app context (no lock needed)
    std::shared_ptr<twComponent> synthOutput = context_->rootComponent();

    if (!synthOutput) {
        TWSPK_LOG( "ERROR: Could not get synth output component" );
        backend_->closeDevice();
        {
            std::lock_guard<std::mutex> lock(mutex());
            outputState_.store(OutputState::STOPPED, std::memory_order_relaxed);
        }
        return false;
    }

    // Phase 3: Create engine. Destroy the old one first, outside engineMutex_ —
    // ~AudioEngine joins the readahead thread and must not run under a lock.
    releaseEngine();

    auto engine = std::make_shared<audio::AudioEngine>(synthOutput, graphRate);

    // Phase 4: Configure the engine before publishing the handle. Nothing else can
    // observe it yet (outputState_ is OPENING, so no concurrent start/stop gets past
    // Phase 1), so this needs no lock.
    engine->configureResampling(graphRate, cfg.sampleRate);
    // Stage 5: hand the project's page scheduler to the engine — the readahead
    // becomes a demand consumer (set BEFORE startReadahead below).
    engine->setScheduler(pageScheduler_);

    rateRatio_ = (graphRate > 0) ? ((double) cfg.sampleRate / (double) graphRate) : 1.0;
    // THE PUBLISH-LAG CORRECTION, in PROJECT frames (design D2, and the same
    // conversion SMidiOutPump makes). cfg.bufferFrames is DEVICE frames at the
    // DEVICE rate; the position the callback publishes is a project frame.
    bufferFramesProject_.store(
        (std::uint64_t) ( (rateRatio_ > 0.0)
                              ? ( (double) cfg.bufferFrames / rateRatio_ )
                              : (double) cfg.bufferFrames ),
        std::memory_order_relaxed );

    engine->setLoopBoundaries(
        cycleEnabled_.load(std::memory_order_relaxed),
        loopStart_.load(std::memory_order_relaxed),
        loopEnd_.load(std::memory_order_relaxed)
    );

    // Seek to the current playhead BEFORE starting the readahead: seekTo resets
    // the readahead frontier/state-chain, so starting the thread first would let
    // it freeze pages from position 0 and race the reset (unsynchronized frontier
    // writes from two threads).
    // AC3.1: A NEWLY MINTED ENGINE INHERITS THE FROZEN LANE'S RE-ROOTING, and
    // it must have it BEFORE its readahead starts (QBX-275). A transport start
    // from stopped mints one, and the readahead's FIRST pass runs the moment
    // its thread starts: handed the root after startReadahead(), the new
    // engine demanded page 0 of the REWIRE -- through the master chain -- and
    // a worker froze it while the pump owned the master lane's processors.
    // The re-root then came 2 ms too late to stop it, and liveOwnedRefusals
    // read 2 on CI. retireMasterLaneNodes() cannot help: it ran at arm time,
    // before this demand existed.
    engine->setFrozenDemandRoot(liveFrozenRootUnderMaster_);

    // PROPOSAL 60 M6: the locator is TIMELINE; the engine reads the root it
    // plays path(root) ahead of it, so playback starts on time (D11).
    syncReadAhead(*engine, liveFrozenRootUnderMaster_ ? liveFrozenRootUnderMaster_
                                                       : synthOutput,
                  liveBackingDelay_.load(std::memory_order_acquire));
    // PROPOSAL 60 M8: a read-ahead change while playing flips under the live
    // lane's crossfade length, in ENGINE (project) frames.
    engine->setFlipCrossfadeFrames((std::uint32_t) (
        liveCrossfadeMs_.load(std::memory_order_relaxed) * 0.001 * (double) env.getSRate()));
    engine->seekTo((offset_t) context_->locatorPosition());
    engine->startReadahead();

    if (const int holdMs = attachHoldMsForTest_.load(std::memory_order_relaxed))
        std::this_thread::sleep_for(std::chrono::milliseconds(holdMs));

    // Publish the handle (leaf-lock write).

    // THE HANDLE SWAP UNDER A RUNNING CALLBACK (design D5). The callback may
    // be running (the live lane opened the device), so the engine is PUBLISHED
    // to it (QBX-297, see publishEngine): it reads a raw pointer and either
    // sees no engine or this one. Before L1a this was a plain assignment,
    // which was safe only because the device could not be running yet.
    publishEngine(engine);

    // Rate diagnostics
    {
        std::uint32_t wireRate = (!pInputPlugs_.empty() && pInputPlugs_[0] != nullptr)
                                     ? pInputPlugs_[0]->getFormat().sampleRate
                                     : 0;
        bool isPassthrough = (graphRate == cfg.sampleRate);
        TWSPK_LOG( "rate diag — project(env)=%d Hz, wire=%u Hz, "
                   "device=%u Hz, resampler=%s",
                   env.getSRate(), (unsigned) wireRate, (unsigned) cfg.sampleRate,
                   isPassthrough ? "passthrough" : "active" );
    }

    if (graphRate != cfg.sampleRate) {
        TWSPK_LOG( "resampling %u Hz -> %u Hz",
                   (unsigned) graphRate, (unsigned) cfg.sampleRate );
    }

    // Phase 5: the callback is registered ONCE, by ensureDeviceOpen(), and
    // serves BOTH lanes for the life of the device session (design D5). It used
    // to be installed here, per start, which is exactly what made "attach
    // without re-opening" impossible.

    // DIAGNOSTIC: arm the effective-output-rate measurement. The
    // wall clock starts HERE rather than at the first callback, so the priming
    // wait is included and shows up as a rate BELOW the device rate; a device
    // whose clock genuinely runs slow shows the same shortfall proportional to
    // the whole run, so read the two apart by run length.
    outFramesDelivered_.store( 0, std::memory_order_relaxed );
    outputStartWall_ = std::chrono::steady_clock::now();

    // Phase 6: Transition to BUFFERING and spawn monitor task
    {
        std::lock_guard<std::mutex> lock(mutex());
        outputState_.store(OutputState::BUFFERING, std::memory_order_relaxed);
        isPlaying_ = true;
    }

    // Spawn background task (brief taskMutex_ hold)
    {
        std::lock_guard<std::mutex> lock(taskMutex_);
        bufferingTaskRunning_.store(true, std::memory_order_relaxed);
        if (bufferingTask_.joinable()) bufferingTask_.join();
        // QBX-397: no buffering task runs here, so the probe is ours to reset.
        startProbeTaken_ = false;
        startDiagArmed_.store(false, std::memory_order_relaxed);
        bufferingTask_ = std::thread([this] { monitorReadaheadBuffer(); });
    }

    TWSPK_LOG( "transitioned to BUFFERING; background task monitoring readahead" );
    return true;
}

void twSpeaker::stopOutput()
{
    // Phase 1: Check state and mark as stopping (brief lock)
    OutputState curState;
    {
        std::lock_guard<std::mutex> lock(mutex());
        curState = outputState_.load(std::memory_order_relaxed);
        if (curState == OutputState::STOPPED) {
            TWSPK_LOG( "already stopped" );
            return;
        }

        TWSPK_LOG( "ENTER - stopping (state=%d)", (int)curState );
        isPlaying_ = false;
        outputState_.store(OutputState::STOPPING, std::memory_order_relaxed);
    } // Release stateMutex_

    // DIAGNOSTIC — the OUTPUT twin of RecordingSession's
    // capture-rate check. A ratio well below 1 on a run of several seconds
    // means the device drained fewer frames than the rate we opened it at, so
    // the arrangement came out slow and flat; ~1.0 exonerates the device and
    // points the finger back at the graph.
    {
        const auto now = std::chrono::steady_clock::now();
        auto secsSince = [&now]( std::chrono::steady_clock::time_point t ) {
            return std::chrono::duration_cast<std::chrono::duration<double>>( now - t ).count();
        };
        const double wall = secsSince( outputStartWall_ );
        const std::uint64_t frames = outFramesDelivered_.load( std::memory_order_relaxed );
        const unsigned assumed = backend_ ? backend_->getConfig().sampleRate : 0u;
        const double eff = wall > 0.0 ? (double) frames / wall : 0.0;

        // The DEVICE window excludes the priming wait, so its ratio is the
        // device CLOCK alone. Split explicitly: ~1.0 here with a low overall
        // ratio means the audio was merely LATE by `priming`; a low ratio HERE
        // means the device really is draining slower than the rate we opened it
        // at, and 48 k content comes out flat.
        const bool started = outputDeviceStartWall_.time_since_epoch().count() != 0;
        const double devWall = started ? secsSince( outputDeviceStartWall_ ) : 0.0;
        const double devEff = devWall > 0.0 ? (double) frames / devWall : 0.0;
        const double priming = started
            ? std::chrono::duration_cast<std::chrono::duration<double>>(
                  outputDeviceStartWall_ - outputStartWall_ ).count()
            : wall;

        TWSPK_LOG( "output-rate check — assumed device=%u Hz, %llu frames. "
                   "SINCE START: %.1f Hz over %.3fs (ratio %.4f). "
                   "PRIMING: %.3fs. "
                   "SINCE DEVICE START: %.1f Hz over %.3fs (ratio %.4f)%s",
                   assumed, (unsigned long long) frames,
                   eff, wall, assumed > 0 ? eff / assumed : 0.0,
                   priming,
                   devEff, devWall, assumed > 0 ? devEff / assumed : 0.0,
                   started ? "" : "  [device never started]" );
    }

    // Phase 2: Stop buffering task (brief lock, may join)
    {
        std::lock_guard<std::mutex> lock(taskMutex_);
        bufferingTaskRunning_.store(false, std::memory_order_relaxed);
        if (bufferingTask_.joinable()) {
            // Releasing taskMutex_ before the join would be ideal, but std::thread
            // doesn't support detach+rejoin safely. Keep this brief since monitorReadaheadBuffer()
            // doesn't hold taskMutex_ except during its own thread creation.
            bufferingTask_.join();
        }
    } // Release taskMutex_

    // QBX-397: the start diagnostic, one line per transport start that got as
    // far as letting the frozen lane go. The buffering task is joined, so its
    // probe is ours to read.
    if (startProbeTaken_) {
        using audio::AudioEngine;
        const auto &p = startProbe_;
        const long long fr = startDiagFrames_.load(std::memory_order_relaxed);
        const int zeroBlocks = startDiagZeroBlocks_.load(std::memory_order_relaxed);
        const bool slipped = zeroBlocks > 0 ||
            (fr >= 0 && fr < startDiagBlock_.load(std::memory_order_relaxed));
        // INFO on a clean start (one line per transport start, so a case can
        // assert-log it at the default level), WARN when the start slipped.
        const ::tw::LogLevel lvl = slipped ? ::tw::LogLevel::Warn : ::tw::LogLevel::Info;
        ::tw::TwLog::instance().logf( lvl, "playback", __FILE__, __LINE__,
                   "twSpeaker::stopOutput: [START] frozen lane let go at pos=%llu: start page %llu %s "
                   "(present=%d valid=%d epochCurrent=%d), frontier=%llu; "
                   "%d block(s) zero-filled before it played (first saw state=%d "
                   "engine=%d); first pull %lld/%lld frames, lookup=%s, exit=%s",
                   (unsigned long long) p.pos, (unsigned long long) p.pageStart,
                   p.usable() ? "READY" : "NOT-READY",
                   (int) p.present, (int) p.valid, (int) p.epochCurrent,
                   (unsigned long long) p.frontier,
                   zeroBlocks,
                   startDiagFirstState_.load(std::memory_order_relaxed),
                   startDiagFirstEngine_.load(std::memory_order_relaxed),
                   fr, startDiagBlock_.load(std::memory_order_relaxed),
                   AudioEngine::pageLookupName(
                       (AudioEngine::PageLookup) startDiagLookup_.load(std::memory_order_relaxed)),
                   AudioEngine::pullExitName(
                       (AudioEngine::PullExit) startDiagExit_.load(std::memory_order_relaxed)) );
        startProbeTaken_ = false;
        startDiagArmed_.store(false, std::memory_order_relaxed);
    }

    // Phase 3/4: the device (no lock - potentially blocking I/O).
    //
    // WHILE THE LIVE LANE IS ON, THIS STOPS THE LANE AND NOT THE DEVICE (design
    // D5). The callback keeps running and keeps summing the ring; all that
    // changes is that its frozen half goes back to zero-filling. Stopping the
    // transport must not take a monitored input off the air.
    if (liveActive()) {
        TWSPK_LOG( "live lane is ON — stopping the FROZEN lane only; the device "
                   "stays open" );
    } else {
        if (curState == OutputState::PLAYING) {
            TWSPK_LOG( "stopping backend output" );
            backend_->stopOutput();  // Blocks until callback thread exits
        } else if (curState == OutputState::BUFFERING || curState == OutputState::OPENING) {
            TWSPK_LOG( "stopped before playback started (state=%d)", (int)curState );
        }
        closeDeviceNoLock();
    }

    // Phase 5: Destroy engine (handle cleared under engineMutex_, destructor runs unlocked)
    releaseEngine();

    // Phase 6: Final state transition (brief lock)
    {
        std::lock_guard<std::mutex> lock(mutex());
        outputState_.store(OutputState::STOPPED, std::memory_order_relaxed);
    }

    TWSPK_LOG( "stopped" );
}

bool twSpeaker::isPlaying()
{
    return isPlaying_;
}

// The new root's page at `ps` if it is CURRENT, read with the BLOCKING reader
// (QBX-325). Main thread: getPageIfExists() is the RT's try-lock and answers
// "no page" whenever a demand worker holds the cache lock, which under load
// counted warm re-roots cold and kept the warm-up re-demanding pages it had.
static std::shared_ptr<twOutputPage> currentRootPageAt(twComponent &root, offset_t ps)
{
    const uint64_t epochNow = root.contentEpochNow();
    for (const auto &pg : root.getPagesInRange(ps, ps + 1))
        if (pg && pg->startPosition == ps && pg->validAspects != 0 &&
            pg->contentEpoch.load() >= epochNow)
            return pg;
    return nullptr;
}

void twSpeaker::setLiveMasterClosure(
    bool closure, const std::shared_ptr<twComponent> &frozenRootUnderMaster)
{
    // ORDER IS LOAD-BEARING AND IT IS NOT SYMMETRIC, for the same reason
    // proposal 21 L1a's disarm order is not: the guard fires on whoever is NOT
    // the pump, so the window to avoid is one in which the master's processors
    // are owned while the frozen lane is still rooted ABOVE them.
    //
    //   ENTERING a closure: re-root FIRST, then let the caller take ownership.
    //   LEAVING one:        the caller releases ownership first, then we
    //                       re-root back.
    //
    // Both directions therefore push the ROOT before the flag when entering and
    // after it when leaving, which is what the two branches below spell out.
    const bool entering = closure && !liveMasterClosure_.load(std::memory_order_acquire);
    if (entering) {
        liveFrozenRootUnderMaster_ = frozenRootUnderMaster;
        if (auto e = engineSnapshot()) {
            // QBX-320 remedy 2: WARM BEFORE PUBLISHING. A re-root drops the
            // RT's held page and restarts the readahead at the new root, so if
            // the new root's page under the playhead is not current the very
            // next callback has nothing to serve: QBX-318 measured exactly
            // that, a whole block short at the master-insert flip. Entering
            // only: the root below the master never reaches the master lane's
            // processors, so freezing it here races nothing the pump renders.
            // (Leaving is NOT warmed: the old closure plan is still the pump's
            // until SLiveMonitor publishes the linear one, and the root above
            // the master runs exactly those processors.)
            const std::shared_ptr<twComponent> &nr = liveFrozenRootUnderMaster_;
            // Proposal 60 M6: the root below the master has its OWN path (it
            // lacks the master lane's inserts); the re-root's seek adopts it,
            // and the warm-up and the probe below name the page that seek
            // will read.
            if (nr) syncReadAhead(*e, nr, liveBackingDelay_.load(std::memory_order_acquire));
            std::shared_ptr<twOutputPage> rerootPage, rerootNext;
            if (nr && e->readaheadActive()) {
                if (staleRerootForTest_.exchange(false, std::memory_order_relaxed))
                    nr->bumpContentEpoch();
                warmRerootTarget(*e, nr);
                startRerootCacheHold(nr, true);   // QBX-325 seam, `atProbe`
                // Probed apart from the warm-up, so a gate sees a cold re-root
                // whether or not the warm-up ran.
                const offset_t cap = (offset_t) twOutputPage::FRAME_CAPACITY;
                const offset_t ps  = twFloorAlign(nextRootReadPosition(*e), cap);
                auto pg = currentRootPageAt(*nr, ps);
                const bool current = pg != nullptr;
                (current ? warmReroots_ : coldReroots_).fetch_add(1, std::memory_order_relaxed);
                if (current) {
                    rerootPage = std::move(pg);
                    // The warm-up made the next page current too; hand it on
                    // if it still is.
                    rerootNext = currentRootPageAt(*nr, ps + cap);
                }
                if (!current)
                    TWSPK_LOG( "re-root below the master published COLD: the new root's "
                               "page at %lld is not current (QBX-320)", (long long) ps );
                // QBX-333 TEST SEAM: an edit in the gap between the probe and
                // the pull's first block, made certain instead of rare.
                if (rerootGapEditForTest_) {
                    std::function<void()> edit = std::move(rerootGapEditForTest_);
                    rerootGapEditForTest_ = nullptr;
                    edit();
                }
            }
            // QBX-325 TEST SEAM: hold the new root's cache lock across the
            // publication, taken BEFORE the root is published so the pull's
            // first block cannot get in first.
            startRerootCacheHold(liveFrozenRootUnderMaster_, false);
            // QBX-325: hand the warmed pages to the pull with the re-root, so
            // the blocks after it reach them without the cache's try-lock
            // (CONTRACT "The frozen lane RE-ROOTS", property 8). Only CURRENT
            // pages: a cold re-root has nothing worth handing over.
            e->setFrozenDemandRoot(liveFrozenRootUnderMaster_, std::move(rerootPage),
                                  std::move(rerootNext));
        }
        liveMasterClosure_.store(closure, std::memory_order_release);
        return;
    }
    liveMasterClosure_.store(closure, std::memory_order_release);
    const std::shared_ptr<twComponent> nextRoot = closure ? frozenRootUnderMaster
                                                          : std::shared_ptr<twComponent>();
    // Proposal 60 M10: ONLY A ROOT THAT MOVES re-syncs the read-ahead. This
    // runs on EVERY plan publication, and a re-sync is a seek-adopted target
    // (kAdoptAtSeek): before M10 it silently replaced a pending running flip
    // -- M8's, or the backing delay's set just before it -- with one that
    // waits for a seek, so a republish while a flip was pending cancelled it.
    // A root that does not move has no new read-ahead to adopt by a seek.
    const bool rootMoves = nextRoot != liveFrozenRootUnderMaster_;
    liveFrozenRootUnderMaster_ = nextRoot;
    if (auto e = engineSnapshot()) {
        // Proposal 60 M6: the read-ahead of the root the re-root lands on (the
        // engine's own root when it leaves the closure), adopted by its seek.
        if (rootMoves)
            syncReadAhead(*e, liveFrozenRootUnderMaster_ ? liveFrozenRootUnderMaster_
                              : ( context_ ? context_->rootComponent()
                                           : std::shared_ptr<twComponent>() ),
                          liveBackingDelay_.load(std::memory_order_acquire));
        e->setFrozenDemandRoot(liveFrozenRootUnderMaster_);
    }
}

void twSpeaker::startRerootCacheHold(const std::shared_ptr<twComponent> &root,
                                     bool atProbe)
{
    // TEST SEAM (QBX-325), main thread. A helper thread holds the root's
    // cache lock for the armed time; we return once it HOLDS it.
    if (!root || rerootCacheHoldMs_.load(std::memory_order_relaxed) <= 0 ||
        rerootCacheHoldAtProbe_.load(std::memory_order_relaxed) != atProbe)
        return;
    const int holdMs = rerootCacheHoldMs_.exchange(0, std::memory_order_relaxed);
    if (holdMs <= 0) return;
    if (rerootCacheHold_.joinable()) rerootCacheHold_.join();
    std::atomic<bool> held{false};
    rerootCacheHold_ = std::thread([root, holdMs, &held] {
        twComponent::CacheLockForTests lock(*root);
        held.store(true, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(holdMs));
    });
    while (!held.load(std::memory_order_acquire)) std::this_thread::yield();
    TWSPK_LOG( "re-root cache hold: TEST FAULT - the new root's page cache is locked "
               "for %d ms from %s (QBX-325)", holdMs,
               atProbe ? "before the warm/cold probe" : "before the publication" );
}

void twSpeaker::warmRerootTarget(audio::AudioEngine &engine,
                                 const std::shared_ptr<twComponent> &root)
{
    // MAIN THREAD. Bounded: past the bound the re-root is published anyway and
    // counted cold -- remedies 1 and 3 then bound what a miss can cost. The
    // wait is a demand's own condition variable, never a sleep.
    if (!pageScheduler_ || !root) return;
    constexpr int kBoundMs = 250;
    const offset_t cap = (offset_t) twOutputPage::FRAME_CAPACITY;
    const auto t0 = std::chrono::steady_clock::now();
    const auto deadline = t0 + std::chrono::milliseconds(kBoundMs);
    auto isCurrent = [&](offset_t ps) { return currentRootPageAt(*root, ps) != nullptr; };
    int demands = 0;
    bool warm = false;
    // Re-read the playhead on every pass: it keeps moving while we wait, and
    // the page that matters is the one under it at PUBLICATION. A completed
    // demand does not promise a current page (verify-at-publish may re-stale
    // it), so completion is followed by a re-check and, if needed, a re-demand.
    while (std::chrono::steady_clock::now() < deadline) {
        const offset_t ps = twFloorAlign(nextRootReadPosition(engine), cap);
        if (isCurrent(ps) && isCurrent(ps + cap)) { warm = true; break; }
        // Two pages: the playhead's, and the next, so a playhead close to a
        // page boundary does not cross into a cold page before the readahead,
        // restarted at the new root, has caught up.
        auto d = pageScheduler_->requestGraphPages(root, ps, 2, 9);
        ++demands;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0 || !d->waitFor(left)) break;
    }
    const double ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    TWSPK_LOG( "re-root warm-up: %s after %d demand(s), %.1f ms (QBX-320)",
               warm ? "current" : "NOT current", demands, ms );
}

void twSpeaker::warmFrozenLane(offset_t pos)
{
    // MAIN THREAD ONLY, and never from the RT callback or the live pump: this
    // issues a DEMAND, which is exactly what those two may not do.
    if (!pageScheduler_ || !context_) return;
    // AC3.1: THE COUNT-IN'S PRIMING RE-ROOTS TOO. This is reachable in the
    // hazardous state, and a first draft of the M3b write-up wrongly called it
    // unreachable: monitor AUTO is "input while stopped OR recording", so a
    // track monitored through a master carrying an insert has a CLOSURE plan
    // live while the transport is stopped -- and a record start with a count-in
    // then demands priming pages from exactly here. Rooted above the master
    // those freezes would run the master lane's processors on a worker while
    // the pump owns them, which is the whole hazard, arriving through the one
    // demand site the readahead's re-rooting does not cover.
    std::shared_ptr<twComponent> root = liveFrozenRootUnderMaster_
                                            ? liveFrozenRootUnderMaster_
                                            : context_->rootComponent();
    if (!root) return;

    const offset_t page  = (offset_t) twOutputPage::FRAME_CAPACITY;
    if (pos < 0) pos = 0;
    // Proposal 60 M6: `pos` is TIMELINE; the root is read path(root) ahead of
    // it, so that is where the priming pages are.
    pos += (offset_t) twComponent::publishPathLatency(root);
    const offset_t start = twFloorAlign(pos, page);
    // Cover the SAME window startPlayback() will wait for, measured from the
    // playhead rather than from the page it sits in - one authority for the
    // number (AudioEngine::primingFrames), so a change there cannot leave the
    // warm-up covering less than the wait requires.
    const offset_t need  = (pos - start)
                         + (offset_t) audio::AudioEngine::primingFrames();
    int nPages = (int) ((need + page - 1) / page);
    if (nPages < 1) nPages = 1;

    // Priority 9, the readahead's own: this IS the readahead's work, done
    // early. A lower priority would let background aspect jobs go first and
    // spend the count-in on something nobody is waiting for.
    warmDemand_ = pageScheduler_->requestGraphPages(root, start, nPages, 9);
    TWSPK_LOG( "warmFrozenLane: demanded %d page(s) from %lld for a start at "
               "%lld (%.1f s of priming)",
               nPages, (long long) start, (long long) pos,
               (double) audio::AudioEngine::primingFrames() / 48000.0 );
}

bool twSpeaker::frozenLaneWarm() const
{
    return warmDemand_ && warmDemand_->done();
}

void twSpeaker::monitorReadaheadBuffer()
{
    // Phase 6b: Background task that polls readahead progress and starts backend output
    // when buffer is ready. Runs in background thread spawned from startOutput().
    //
    // Lock discipline (see twspeaker.h): engineMutex_ is a leaf lock, only ever held to
    // read the audioEngine_ handle. Everything below works on a local shared_ptr copy, so
    // mutex() is never acquired with engineMutex_ held, and neither lock is held across
    // backend I/O or engine destruction.

    if (!engineSnapshot()) {
        TWSPK_LOG( "monitorReadaheadBuffer: audioEngine is null, exiting" );
        return;
    }

    TWSPK_LOG( "monitorReadaheadBuffer: waiting for playback buffer to be ready (3+ sec)..." );

    // Poll readahead progress with 10-second timeout
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    bool timed_out = false;
    // HOW LONG THE FROZEN LANE WAS HELD SILENT while the transport ran. Zero
    // is the goal and is reachable: with the pages already frozen (see
    // warmFrozenLane) and the readahead's first pass immediate, the very
    // first call below can answer PLAYING.
    primingPolls_.store(0, std::memory_order_relaxed);

    while (bufferingTaskRunning_.load(std::memory_order_relaxed)) {
        std::shared_ptr<audio::AudioEngine> engine = engineSnapshot();
        if (!engine) {
            TWSPK_LOG( "monitorReadaheadBuffer: audioEngine went away, exiting" );
            return;
        }

        // Critical: Call startPlayback() to update state, don't just read cached value
        if (engine->startPlayback() == audio::PlaybackState::PLAYING) {
            TWSPK_LOG( "monitorReadaheadBuffer: buffer ready, starting backend output" );

            bool startFailed = false;
            {
                std::lock_guard<std::mutex> stateLock(mutex());
                if (outputState_.load(std::memory_order_relaxed) != OutputState::BUFFERING) {
                    // stopOutput() has taken over; it owns the teardown.
                    return;
                }

                // THE PRIMING GATES THE FROZEN LANE, NEVER THE RING (design
                // D5). If the live lane already started the device, there is
                // nothing to start: the callback has been running and zero-
                // filling the frozen half, and all that changes here is that it
                // begins pulling.
                const bool alreadyRunning =
                    deviceRunning_.load(std::memory_order_acquire);

                // QBX-397: what the frozen lane is let go ON, read by a
                // blocking reader, and the callback's record of the first
                // block(s) after it, armed from here.
                startProbe_ = engine->probeStartPage();
                startProbeTaken_ = true;
                startDiagZeroBlocks_.store(0, std::memory_order_relaxed);
                startDiagFirstState_.store(-1, std::memory_order_relaxed);
                startDiagFirstEngine_.store(-1, std::memory_order_relaxed);
                startDiagLookup_.store(0, std::memory_order_relaxed);
                startDiagExit_.store(0, std::memory_order_relaxed);
                startDiagFrames_.store(-1, std::memory_order_relaxed);
                startDiagArmed_.store(true, std::memory_order_release);
                // THE FROZEN LANE IS PUBLISHED BEFORE THE DEVICE STARTS
                // (QBX-397, CONTRACT inv. 3). The callback pulls the frozen
                // lane only once it reads PLAYING here, and a device calls back
                // the moment it is started -- CaptureBackend's pump on its
                // first iteration, a real driver on its first period. This
                // store used to come AFTER backend_->startOutput(), so a
                // buffering task descheduled between the two let the first
                // callback(s) zero-fill a block without moving the playhead:
                // the music started one block late on a start page that was
                // frozen, valid and found (measured, the [START] line: "1
                // block(s) zero-filled before it played (first saw state=2
                // engine=2)", start page READY, first pull found/full). Under
                // mutex(), so no start/stop sees PLAYING without the device
                // outcome below; only the lock-free callback reads it early,
                // and that is the point.
                outputState_.store(OutputState::PLAYING, std::memory_order_seq_cst);
                if (alreadyRunning) {
                    TWSPK_LOG( "monitorReadaheadBuffer: device already running "
                               "(live lane) — frozen lane -> PLAYING" );
                } else if (backend_->startOutput() == 0) {
                    TWSPK_LOG( "monitorReadaheadBuffer: backend->startOutput() succeeded" );
                    deviceRunning_.store(true, std::memory_order_release);
                    // DIAGNOSTIC: the instant the DEVICE actually
                    // began draining, so stopOutput can separate the one-off
                    // priming gap from a sustained clock error. Without this
                    // split the two are indistinguishable in one ratio.
                    outputDeviceStartWall_ = std::chrono::steady_clock::now();
                    // QBX-397 seam: THE BUFFERING TASK DESCHEDULED right after
                    // the device started, made certain instead of rare. The
                    // device runs on meanwhile; nothing it plays may depend
                    // on what this task does next.
                    if (const int holdMs = deviceStartHoldMsForTest_.load(std::memory_order_relaxed)) {
                        TW_LOGI( "playback", "twSpeaker::monitorReadaheadBuffer: TEST SEAM "
                                 "holding the buffering task %d ms after the device "
                                 "start (QBX-397)", holdMs );
                        std::this_thread::sleep_for(std::chrono::milliseconds(holdMs));
                    }
                } else {
                    TWSPK_LOG( "monitorReadaheadBuffer: backend->startOutput() FAILED" );
                    // Hold BUFFERING until the device is released below: a startOutput()
                    // that saw STOPPED could otherwise openDevice() while we close it.
                    outputState_.store(OutputState::STOPPING, std::memory_order_relaxed);
                    isPlaying_ = false;
                    startFailed = true;
                }
            }

            if (startFailed) {
                // Teardown with no lock held: closeDevice() waits for the render thread
                // and ~AudioEngine joins the readahead thread. The DEVICE is closed
                // only when the live lane does not own it.
                engine.reset();
                if (!liveActive()) closeDeviceNoLock();
                releaseEngine();
                std::lock_guard<std::mutex> stateLock(mutex());
                outputState_.store(OutputState::STOPPED, std::memory_order_relaxed);
            }
            return;
        }

        // Check timeout
        if (std::chrono::steady_clock::now() >= deadline) {
            TWSPK_LOG( "monitorReadaheadBuffer: TIMEOUT waiting for buffer (>10 sec), stopping playback" );
            timed_out = true;
            break;
        }

        // Sleep for 50ms before checking again
        // 10 ms, not 50. This is the granularity of "how late the music is"
        // once the pages are warm, and it is pure sleeping - one atomic
        // compare per tick, bounded by the 10 s deadline above.
        primingPolls_.fetch_add(1, std::memory_order_relaxed);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    if (timed_out || !bufferingTaskRunning_.load(std::memory_order_relaxed)) {
        // Timeout or stop signal. Claim the teardown by moving BUFFERING -> STOPPING
        // under mutex(); if we don't win the race, stopOutput() is already doing it.
        bool ownsTeardown = false;
        {
            std::lock_guard<std::mutex> stateLock(mutex());
            if (outputState_.load(std::memory_order_relaxed) == OutputState::BUFFERING) {
                TWSPK_LOG( "monitorReadaheadBuffer: cleaning up after timeout/stop" );
                outputState_.store(OutputState::STOPPING, std::memory_order_relaxed);
                isPlaying_ = false;
                ownsTeardown = true;
            }
        }

        if (ownsTeardown) {
            if (!liveActive()) closeDeviceNoLock();
            releaseEngine();
            std::lock_guard<std::mutex> stateLock(mutex());
            outputState_.store(OutputState::STOPPED, std::memory_order_relaxed);
        }
    }
}

void twSpeaker::setCycle(bool enabled, offset_t startFrame, offset_t endFrame)
{
    // An empty or inverted range can't loop; treat it as cycle-off.
    if (endFrame <= startFrame) enabled = false;

    // Store loop parameters in atomics (lock-free on audio thread)
    loopStart_.store(startFrame, std::memory_order_relaxed);
    loopEnd_.store(endFrame, std::memory_order_relaxed);
    cycleEnabled_.store(enabled, std::memory_order_relaxed);
    // QBX-487: the live pump's view of where the RT will wrap (playback
    // inv. 34): a hand-back tail is taken back before the wrap, not after it.
    engineClock_.setCycle((std::int64_t) startFrame, enabled ? (std::int64_t) endFrame : -1);

    // Snapshot the engine under engineMutex_ and call it with the lock released. The
    // shared_ptr copy keeps the engine alive even if stopOutput() clears the handle
    // concurrently, so no lock needs to be held across the call.
    if (auto engine = engineSnapshot()) {
        engine->setLoopBoundaries(enabled, startFrame, endFrame);
    }
}

// QBX-538 (plan 61 §3.7): the callback in which the engine adopted a
// ticketed seek hands the live ring that ticket, with the clock publication
// from which the clock describes the new timeline: this callback's own stamp
// when it made one, otherwise the next.
void twSpeaker::adoptLiveSeek_(audio::AudioEngine *engine, bool liveOn, bool stamped)
{
    if (!engine) return;
    std::uint64_t ticket = 0;
    if (!engine->takeAdoptedSeek(ticket) || ticket == 0 || !liveOn) return;
    const twEnginePosition p = engineClock_.read();
    liveRing_.adoptSeek(ticket, stamped ? p.seq : p.seq + 1);
}

std::uint64_t twSpeaker::requestSeek(offset_t frame)
{
    if (frame < 0) frame = 0;
    // Snapshot the engine under engineMutex_ (same rationale as setCycle) and
    // post the seek; the engine adopts it on the RT thread. No engine == not
    // playing, so nothing to do (startOutput seeks from the locator itself).
    if (auto engine = engineSnapshot()) {
        // Proposal 60 M6: a locate re-reads the root's path, so the seek lands
        // on the root-read position of the graph as it is NOW.
        syncReadAhead(*engine, engine->frozenRoot(),
                      liveBackingDelay_.load(std::memory_order_acquire));
        // QBX-538 (plan 61 §3.7): numbered, so the live lane's seek run is
        // adopted by the callback that makes THIS jump.
        const std::uint64_t ticket =
            seekTickets_.fetch_add(1, std::memory_order_relaxed) + 1;
        engine->requestSeek((uint64_t) frame, ticket);
        return ticket;
    }
    return 0;
}

// PROPOSAL 60 M8 (QBX-413, D12): A LATENCY PUBLICATION REACHES A RUNNING
// TRANSPORT AT ONCE. Re-publish the root the engine plays (the root below the
// master in a closure, as syncReadAhead() does) and hand the engine the new
// target together with the epoch its alignment belongs to -- the root's
// content epoch NOW, right after the publication bumped what moved. The RT
// flips when a page of that epoch covers the new position (AudioEngine::
// setReadAhead()). Not a seek: the playhead does not move. A no-op when not
// playing (no engine): the next start's syncReadAhead() reads the path then.
std::uint64_t twSpeaker::followPathLatency()
{
    auto engine = engineSnapshot();
    if (!engine) return 0;
    const std::shared_ptr<twComponent> root = engine->frozenRoot();
    if (!root) return 0;
    const std::uint64_t path = (std::uint64_t) twComponent::publishPathLatency(root);
    retargetReadAhead_(*engine, root, path, root->contentEpochNow(), "path latency moved");
    return path;
}

// PROPOSAL 60 M10 (QBX-414, D3/D12): THE LIVE LANE'S BACKING DELAY. The plan
// that was just built says how much later the backing must be read (D, 0 under
// constrain or with no lane). It is stored for every later start, locate and
// re-root (syncReadAhead), and a RUNNING engine retargets at once, under M8's
// flip: the root's path is re-published first (an arm re-wires the master, so
// path(root) may have moved too), the target is path - D, and the epoch is the
// root's content epoch after that publication -- so the RT flips onto pages of
// the new wiring at the new offset in one step, the same step the live plan's
// ring gate waits for (trap T4). Returns the root's epoch after that
// publication (0 when not playing).
//
// WHICH PAGES ARE THE NEW ONES. A change of D alone moves no page: every page
// is aligned for the graph as it is, and the flip may take the next one at the
// new offset (epoch 0: no hold). Pages become OLD only when something moved
// what they hold -- the walk re-aligned the root (its epoch moved during the
// publication here), or the wiring changed (an arm or disarm re-wired the
// master: `alignEpoch`, the plan's ring gate, newer than the page the RT is
// serving). Holding the CURRENT pages for a D-only change would refuse the
// very page the old offset is playing.
std::uint64_t twSpeaker::setLiveBackingDelay(std::uint32_t frames, std::uint64_t alignEpoch)
{
    liveBackingDelay_.store((std::int64_t) frames, std::memory_order_release);
    auto engine = engineSnapshot();
    if (!engine) return 0;
    const std::shared_ptr<twComponent> root = engine->frozenRoot();
    if (!root) return 0;
    const std::uint64_t before = root->contentEpochNow();
    const std::uint64_t path = (std::uint64_t) twComponent::publishPathLatency(root);
    const std::uint64_t after = root->contentEpochNow();
    const std::uint64_t fe = twlive::backingFlipEpoch(before, after, alignEpoch,
                                                      engine->servedContentEpoch());
    retargetReadAhead_(*engine, root, path, fe, "live backing delay moved");
    return after;
}

void twSpeaker::retargetReadAhead_(audio::AudioEngine &engine,
                                   const std::shared_ptr<twComponent> &root,
                                   std::uint64_t path, std::uint64_t flipEpoch,
                                   const char *why)
{
    (void) root;
    const std::int64_t ra  = (std::int64_t) path - liveBackingDelay_.load(std::memory_order_acquire);
    const std::int64_t now = engine.readAhead();
    if (ra != now || engine.pendingReadAhead() != ra) {
        engine.setReadAhead(ra, flipEpoch);
        TWSPK_LOG( "%s while playing: read-ahead %lld -> %lld (path %llu, backing "
                   "delay %lld), flipping when a page of epoch %llu is in "
                   "(proposal 60 D12)", why,
                   (long long) now, (long long) ra, (unsigned long long) path,
                   (long long) liveBackingDelay_.load(std::memory_order_relaxed),
                   (unsigned long long) flipEpoch );
    }
}

std::string twSpeaker::describeReadAhead() const
{
    auto engine = engineSnapshot();
    if (!engine) return "engine=none";
    char buf[256];
    // M10: readAhead/pending are SIGNED (path - D); backingDelay and leadIn
    // are APPENDED.
    std::snprintf(buf, sizeof buf,
                  "readAhead=%lld|pending=%lld|flips=%llu|fade=%u|timeline=%llu|"
                  "backingDelay=%lld|leadIn=%llu|",
                  (long long) engine->readAhead(),
                  (long long) engine->pendingReadAhead(),
                  (unsigned long long) engine->readAheadFlips(),
                  (unsigned) engine->lastFlipFadeFrames(),
                  (unsigned long long) engine->currentPosition(),
                  (long long) liveBackingDelay_.load(std::memory_order_relaxed),
                  (unsigned long long) engine->leadInFrames());
    return buf;
}

void twSpeaker::setOutputDevice(const std::string &id)
{
    outputDeviceId_ = id.empty() ? "default" : id;
    TWSPK_LOG( "output device set to '%s' (takes effect on the next device "
               "open; open now: '%s')",
               outputDeviceId_.c_str(), openOutputDevice().c_str() );
}

std::string twSpeaker::openOutputDevice() const
{
    std::lock_guard<std::mutex> lock(openDeviceIdMutex_);
    return openDeviceId_;
}

std::vector<audio::AudioDeviceInfo> twSpeaker::outputDevices() const
{
    return backend_->enumerateDevices();
}

// ============================================================================
// THE LIVE LANE (proposal 21 L1a, design D5)
// ============================================================================

bool twSpeaker::probeOutputDevice()
{
    // Already proven: the live lane or a previous Play already has the device
    // open. No I/O, and — deliberately — no interaction with outputState_: a
    // probe must never look like a Play attempt to anything watching that
    // state machine.
    if (deviceState_.load(std::memory_order_acquire) == DeviceState::OPEN)
        return true;

    // NO RATE (QBX-296). The probe only asks "does this device open?", and a
    // rate here is an instruction: CoreAudio and ASIO SET the device to it,
    // system-wide. Asking for the project rate made every start of qbx put
    // the Mac's output at 48 kHz, whatever the user had chosen.
    TWSPK_LOG( "probeOutputDevice: calling openDevice with no rate, "
               "outputDeviceId=%s", outputDeviceId_.c_str() );
    if (backend_->openDevice(outputDeviceId_, 0) != 0) {
        TWSPK_LOG( "probeOutputDevice: openDevice FAILED for '%s'",
                   outputDeviceId_.c_str() );
        return false;
    }
    backend_->closeDevice();
    TWSPK_LOG( "probeOutputDevice: openDevice/closeDevice succeeded for '%s'",
               outputDeviceId_.c_str() );
    return true;
}

int twSpeaker::ensureDeviceOpen(std::uint32_t rate)
{
    if (deviceState_.load(std::memory_order_acquire) == DeviceState::OPEN) return 0;

    // The project decides whether the device is asked for its rate at all
    // (QBX-296). Asking for none leaves the device's rate alone; the frozen
    // lane resamples and openLive() below refuses on the mismatch.
    const std::uint32_t openRate = env.deviceAtProjectRate() ? rate : 0u;
    TWSPK_LOG( "calling openDevice with rate=%u (project rate %u)", openRate, rate );
    if (backend_->openDevice(outputDeviceId_, openRate) != 0) {
        TWSPK_LOG( "openDevice FAILED" );
        return -1;
    }
    TWSPK_LOG( "openDevice succeeded" );
    {
        std::lock_guard<std::mutex> lock(openDeviceIdMutex_);
        openDeviceId_ = outputDeviceId_;
    }

    const audio::AudioConfig cfg = backend_->getConfig();

    // The callback's planar scratch, sized ONCE per device session. It used to
    // be two std::vectors constructed per callback (recorded debt in the
    // CONTRACT); the live sum needs the planar buffers anyway, because it adds
    // into them BEFORE the interleave.
    const std::size_t maxFrames = std::max<std::size_t>( cfg.bufferFrames, 4096 );
    cbBuf_.assign( maxFrames * 2u, 0.0f );      // at most two pulled channels
    cbFrozenHold_.assign( maxFrames * 2u, 0.0f );   // QBX-522
    cbChans_.assign( 2u, nullptr );
    cbSpanChans_.assign( 2u, nullptr );
    loggedCbGrow_.store( false, std::memory_order_relaxed );

    // The crossfade, at the DEVICE rate. 2.5 ms is the middle of design D2's
    // 2-3 ms band; setLiveCrossfadeMs() overrides it.
    if (liveCrossfadeFrames_.load(std::memory_order_relaxed) == 0)
        setLiveCrossfadeMs( 2.5 );

    backend_->setRenderCallback(
        [this](float *out, std::size_t frames, std::uint32_t channels) -> std::size_t {
            return renderCallbackBody( out, frames, channels );
        });

    deviceState_.store(DeviceState::OPEN, std::memory_order_release);
    return 0;
}

// Caller must hold NO lock: closeDevice() waits for the render thread.
void twSpeaker::closeDeviceNoLock()
{
    backend_->closeDevice();
    deviceRunning_.store(false, std::memory_order_release);
    deviceState_.store(DeviceState::CLOSED, std::memory_order_release);
    std::lock_guard<std::mutex> lock(openDeviceIdMutex_);
    openDeviceId_.clear();
}

void twSpeaker::setLiveCrossfadeMs(double ms)
{
    if (ms < 0.0) ms = 0.0;
    liveCrossfadeMs_.store(ms, std::memory_order_relaxed);
    std::uint32_t rate = 48000;
    if (deviceState_.load(std::memory_order_acquire) == DeviceState::OPEN)
        rate = backend_->getConfig().sampleRate;
    liveCrossfadeFrames_.store( (std::uint32_t) ( ms * 0.001 * (double) rate ),
                                std::memory_order_relaxed );
}

int twSpeaker::openLive(std::uint32_t rate, idx_t channels)
{
    std::lock_guard<std::mutex> lock(mutex());
    if (liveActive()) return 0;

    if (channels < 1) channels = 1;

    const bool deviceWasOpen =
        (deviceState_.load(std::memory_order_acquire) == DeviceState::OPEN);

    if (ensureDeviceOpen(rate) != 0) return -1;

    const audio::AudioConfig cfg = backend_->getConfig();

    // THE RATE SCOPE (review fix 3). The live lane's entries are stamped in
    // PROJECT frames and summed straight into the device buffer; the frozen
    // lane has a resampler at this seam and the live lane has nowhere to put
    // one (a resampler makes a ring entry's frame count fractional, and an
    // entry has to carry a position). So the two rates must be equal, and when
    // they are not this REFUSES rather than monitoring off-pitch.
    if (cfg.sampleRate != rate) {
        liveRateRefusals_.fetch_add(1, std::memory_order_relaxed);
        TWSPK_LOG( "REFUSING the live lane: the device is at %u Hz and the project "
                   "at %u Hz. The live path carries PROJECT frames with no "
                   "resampler, so monitoring would be off-pitch. Open the device "
                   "at the project rate (playback/CONTRACT.md, known debt).",
                   (unsigned) cfg.sampleRate, (unsigned) rate );
        // Undo the open only if WE did it. A device the frozen lane is using
        // must survive a refused arm completely untouched.
        if (!deviceWasOpen &&
            outputState_.load(std::memory_order_relaxed) == OutputState::STOPPED) {
            if (deviceRunning_.load(std::memory_order_acquire)) backend_->stopOutput();
            closeDeviceNoLock();
        }
        return -1;
    }
    // The ring carries the PROJECT's channels, not the device's: the device
    // rule (playback inv. 9) is applied at the interleave, once, for both
    // lanes. Its entries are one device block each, 4 deep.
    liveRing_.reset( (std::uint32_t) channels,
                     (std::uint32_t) std::max<std::uint32_t>( cfg.bufferFrames, 1 ),
                     twLiveMixRing::kDefaultDepth );
    liveReader_.rewind();
    liveFade_ = twLiveMixState{};
    liveFade_.fadeFrames = liveCrossfadeFrames_.load(std::memory_order_relaxed);
    closureOpenPending_ = true;   // QBX-522: the ring's first fade-in is still owed

    // NO PRIMING (design D5). There is no readahead behind a live lane and
    // nothing to buffer: the performer must hear the input the moment they arm.
    if (!deviceRunning_.load(std::memory_order_acquire)) {
        if (backend_->startOutput() != 0) {
            TWSPK_LOG( "openLive: backend->startOutput() FAILED" );
            closeDeviceNoLock();
            return -1;
        }
        deviceRunning_.store(true, std::memory_order_release);
    }

    liveLane_.store(LiveLaneState::ON, std::memory_order_release);
    TWSPK_LOG( "live lane ON (rate=%u, %d ch, %u-frame ring x %u)",
               (unsigned) cfg.sampleRate, (int) channels,
               (unsigned) liveRing_.framesPerEntry(), (unsigned) liveRing_.depth() );
    return 0;
}

void twSpeaker::closeLive()
{
    bool closeDevice = false;
    {
        std::lock_guard<std::mutex> lock(mutex());
        if (!liveActive()) return;
        liveLane_.store(LiveLaneState::OFF, std::memory_order_release);
        // The device goes only if the frozen lane is not using it. Read the
        // state, act outside the lock: closeDevice() waits for the render
        // thread and must never run under mutex().
        closeDevice = ( outputState_.load(std::memory_order_relaxed) == OutputState::STOPPED );
        TWSPK_LOG( "live lane OFF (device %s)",
                   closeDevice ? "closing" : "kept by the frozen lane" );
    }
    if (closeDevice) {
        if (deviceRunning_.load(std::memory_order_acquire)) backend_->stopOutput();
        closeDeviceNoLock();
    }
}

// ---------------------------------------------------------- the RT callback

std::size_t twSpeaker::renderCallbackBody(float *out, std::size_t frames,
                                          std::uint32_t channels)
{
    // Stage 6: mark the RT thread so twComponent::freezePage can ENFORCE
    // "the RT path never renders" (thread-local flag; a repeated store of
    // `true` is free).
    twRtThreadGuard::markRtThread();
    // DIAGNOSTIC (main, PR #56): count what the DEVICE actually drains, so
    // stopOutput can report an effective output rate. Every path below fills
    // `frames`, so it is counted here, once.
    outFramesDelivered_.fetch_add( (std::uint64_t) frames, std::memory_order_relaxed );

    // THE ENGINE, ONCE PER CALLBACK, AND NEVER OWNED (QBX-297). Since proposal
    // 21 L1a a NEW engine can be minted -- and the old one released -- while
    // this callback is running (Play/Stop under a device the live lane keeps
    // open). It used to be an owning std::atomic_load of the shared_ptr: a
    // pooled mutex in libstdc++, and a copy that could be the LAST reference,
    // destroying a whole AudioEngine (and joining its readahead) right here.
    // Now a raw pointer, read inside a callbackSeq_ block that lasts the whole
    // callback; publishEngine() releases a replaced engine only after the
    // block that may have read it is over. No lock, no refcount, no free.
    twRtQuiescence::Block engineBlock(callbackSeq_);
    audio::AudioEngine *const engine = rtEngine_.load(std::memory_order_seq_cst);
    const bool liveOn = liveActive();

    // PROPOSAL 45 M3 / D4b: under a CLOSURE plan the pump renders the master
    // itself, so the frozen root page is not a second half to add -- it is the
    // SAME arrangement, unprocessed. Adding it would play everything twice.
    // Suppressed here rather than in the engine because this is the one place
    // that decides what reaches the device. (AC3.1's ENGINE half -- standing
    // the readahead and warmFrozenLane down from demanding root pages, so the
    // master lane's processors are not run on a worker while the pump renders
    // the same instances -- is a separate, unstarted piece of work.)
    const bool closureLive = liveOn && liveMasterClosure();

    // AND IT SUPPRESSES THE SUM, NOT THE PULL. `frozenPlaying` below gates
    // THREE things -- the pullBlock, the position publication + clock stamp at
    // the bottom of this function, and the live gate's position authority
    // (`gate.haveRoot` / `gate.wantPos = blockStart`) -- and only the AUDIO may
    // stand down. The first attempt folded `closureLive` into this flag and
    // suppressed all three; the transport position is published from
    // engine->currentPosition() AFTER the pull, so THE PLAYHEAD STOPPED.
    // Measured: the demand position stayed at 0 for a whole 5.2 s run,
    // SLiveMonitor::pumpDemands() re-demanded page 0 for ever, the pump's
    // frozen-input misses climbed to 62 against 4, and the unarmed track went
    // silent -- raising it 12 dB moved the captured output by 0.46 %.
    // D4b framed this as processor ownership; the CLOCK is a second thing the
    // frozen lane owns. See plan/proposed/45_SYSTEM_LANES.md, M3.
    const bool frozenPlaying =
        engine && engine->getPlaybackState() == audio::PlaybackState::PLAYING &&
        outputState_.load(std::memory_order_relaxed) == OutputState::PLAYING;

    // QBX-397: while armed, a block that does not pull the frozen lane is a
    // block the start slipped by.
    const bool startDiag = startDiagArmed_.load(std::memory_order_acquire);
    if (startDiag && !frozenPlaying) {
        if (startDiagZeroBlocks_.fetch_add(1, std::memory_order_relaxed) == 0) {
            startDiagFirstState_.store(
                (int) outputState_.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            startDiagFirstEngine_.store(
                engine ? (int) engine->getPlaybackState() : -1,
                std::memory_order_relaxed);
        }
    }

    if (!frozenPlaying && !liveOn) {
        // The pre-L1a behaviour, byte for byte: nothing to play, zero-fill.
        std::fill_n(out, frames * channels, 0.0f);
        return frames;
    }

    // THE DEVICE MONITORING RULE — stated in full at the top of twspeaker.h and
    // in playback/CONTRACT.md inv. 9:
    //     L = ch0;  R = (projectWidth >= 2) ? ch1 : ch0
    // and that pair meets the device's channel count as it always has. A
    // project wider than two is monitored on its FIRST TWO channels; the rest
    // are computed and dropped HERE, at the device, and never in a file.
    std::size_t projectWidth = 1;
    if (engine) projectWidth = std::max<std::size_t>(1, engine->graphChannels());
    else if (liveOn && liveRing_.channels() > 0)
        projectWidth = liveRing_.channels();
    const std::size_t pullCh = twmonitor::pullChannels(projectWidth);

    // ONE log line per width, not per callback.
    if ((int) projectWidth != monitorWidthLogged_.exchange((int) projectWidth,
                                                           std::memory_order_relaxed)) {
        if (projectWidth > 2)
            TWSPK_LOG("monitoring a %u-channel project on the device's FIRST TWO "
                      "channels (L=ch0, R=ch1); channels 2..%u are rendered and "
                      "dropped at the device. A render still gets all %u.",
                      (unsigned) projectWidth, (unsigned) (projectWidth - 1),
                      (unsigned) projectWidth);
        else
            TWSPK_LOG("monitoring a %u-channel project (L=ch0, R=%s)",
                      (unsigned) projectWidth,
                      projectWidth >= 2 ? "ch1" : "ch0");
    }

    if (cbBuf_.size() < pullCh * frames) {
        // A device block larger than the one the session opened with. Growing
        // here allocates on the RT path exactly once per surprise, which is
        // strictly better than the per-callback allocation this replaced.
        cbBuf_.assign(pullCh * frames, 0.0f);
        cbFrozenHold_.assign(pullCh * frames, 0.0f);   // QBX-522
        if (!loggedCbGrow_.exchange(true, std::memory_order_relaxed))
            TWSPK_LOG("callback block grew to %u frames x %u ch; scratch resized once",
                      (unsigned) frames, (unsigned) pullCh);
    }
    if (cbChans_.size() < pullCh) cbChans_.assign(pullCh, nullptr);
    if (cbSpanChans_.size() < pullCh) cbSpanChans_.assign(pullCh, nullptr);
    for (std::size_t c = 0; c < pullCh; ++c) cbChans_[c] = cbBuf_.data() + c * frames;
    float *const *chans = cbChans_.data();
    // QBX-481 (inv. 32): the served pages' epochs, span by span (none: one
    // verdict from servedContentEpoch(), as before).
    audio::AudioEngine::ServedSpan servedSpans[audio::AudioEngine::kMaxServedSpans];
    int servedSpanCount = 0;
    // QBX-522 (inv. 21 as amended): frames of this block's frozen copy held back from the
    // Closure suppression for the opening seam (0: none).
    std::size_t heldFrozen = 0;

    // --- the FROZEN lane ----------------------------------------------------
    std::size_t   outFrames = 0;
    bool          haveRoot  = false;
    std::uint64_t rootEpoch = 0;
    std::int64_t  blockStart = -1;

    if (frozenPlaying) {
        blockStart = (std::int64_t) engine->currentPosition();
        // QBX-320 test seam: a forced miss is what a real one leaves behind --
        // nothing produced, every buffer defined, the position unmoved.
        int forced = forcedMisses_.load(std::memory_order_relaxed);
        while (forced > 0 &&
               !forcedMisses_.compare_exchange_weak(forced, forced - 1,
                                                    std::memory_order_relaxed)) {}
        if (forced > 0) {
            std::fill(cbBuf_.begin(),
                      cbBuf_.begin() + (std::ptrdiff_t)(pullCh * frames), 0.0f);
            outFrames = 0;
        } else {
            // QBX-438: THE PAGE HOLD. While the ring still plays entries
            // queued before a flip (an arm's lack the arriving track, a
            // disarm's hold the departing one whole), the frozen lane keeps
            // the root page they were queued for; the flip's own entries are
            // right over either page (their flux layer takes the gate).
            engine->setLiveHoldEpoch(
                (liveOn && !closureLive)
                    ? twlive::pageHoldFor(liveRing_, liveReader_, blockStart,
                                          blockStart + (std::int64_t) frames)
                    : 0);
            // QBX-439: THE HAND-BACK SEAM. The re-summed page a disarm waits
            // for (epoch >= the ring's disarm cut) is crossfaded in from the
            // page it replaces, over the frames the ring fades its copy out.
            // QBX-444: and the ARM seam, the mirror: the page that drops the
            // arriving track (epoch >= the arm epoch of the entries this pull
            // plays) is crossfaded in from the page in hand while the ring
            // fades the track in - forced below, over the same frames.
            // QBX-485: and the RETAKE seam, from the newest take-back window.
            std::uint64_t rtFrom = 0, rtTo = 0;
            if (liveOn && !closureLive) liveRing_.newestRetake(rtFrom, rtTo);
            engine->setLiveSeam(
                (liveOn && !closureLive) ? liveRing_.disarmCutEpoch() : 0,
                liveCrossfadeFrames_.load(std::memory_order_relaxed),
                (liveOn && !closureLive)
                    ? twlive::armSeamFor(liveRing_, blockStart,
                                         blockStart + (std::int64_t) frames)
                    : 0,
                rtFrom, rtTo);
            outFrames = (std::size_t) engine->pullBlock(chans, pullCh, frames);
            // QBX-481 (inv. 32): the epoch of each page this pull served.
            const audio::AudioEngine::ServedSpan *sp = nullptr;
            servedSpanCount = engine->servedSpans(sp);
            for (int i = 0; i < servedSpanCount; ++i) servedSpans[i] = sp[i];
            // The engine began the arm seam's crossfade at this pull's first
            // frame: the ring fades the arriving track IN from there, whatever
            // it did before (a lane that opened at the flip starts from a
            // fresh fade anyway; entries summed at full under a page hold -
            // the members already live - would otherwise bring it in hard on
            // top of the fading page: doubled).
            if (engine->liveArmSeamStarted()) {
                // QBX-455: restarting also drops the flux scope, so a whole
                // entry fades in here as the seam needs, not at unity.
                liveFade_.restartFadeIn();
            }
        }
        if (startDiag) {
            startDiagLookup_.store((std::uint8_t) engine->lastPageLookup(),
                                   std::memory_order_relaxed);
            startDiagExit_.store((std::uint8_t) engine->lastPullExit(),
                                 std::memory_order_relaxed);
            startDiagFrames_.store((long long) outFrames, std::memory_order_relaxed);
            startDiagBlock_.store((long long) frames, std::memory_order_relaxed);
            startDiagArmed_.store(false, std::memory_order_relaxed);
        }
        if (outFrames > 0) {
            haveRoot  = true;
            rootEpoch = engine->servedContentEpoch();
        }
        // A SHORT PULL STOPS THE CLOCK for the frames it did not produce: the
        // position is published from engine->currentPosition() below, and the
        // pull advanced it only by what it served (QBX-318 mechanism B).
        if (outFrames < frames) {
            const std::size_t lost = frames - outFrames;
            if (closureLive) {
                // Remedy 3: under a Closure plan this pull's audio is
                // discarded a few lines down anyway -- the frozen lane is only
                // the clock here -- so a miss must not stop it. Advance the
                // playhead as if the block had been served.
                engine->advanceWithoutAudio((length_t) lost);
                discardedMissFrames_.fetch_add(lost, std::memory_order_relaxed);
            } else {
                // Remedy 1's input: the clock DID stall. The pump, which paces
                // on it, idled for these frames while the device input kept
                // arriving; it drops exactly this much backlog on its next
                // block (twlivepump.cc).
                engineClock_.noteStall((std::uint64_t) lost);
            }
        }
        // pullBlock() writes every buffer for the full nFrames on every path,
        // including the misses — so the planar scratch is defined either way.

        // THE CLOSURE SUPPRESSION, and this is the whole of it: drop the
        // AUDIO the pull produced and keep everything else it produced --
        // `blockStart`, `haveRoot`, `rootEpoch`, and (below) the position
        // publication and the clock stamp. The engine has advanced, so the
        // demands follow the playhead and the pages stay warm; the device
        // simply does not hear this copy of the arrangement.
        //
        // QBX-522 (inv. 21 as amended): EXCEPT AT THE LANE'S OPENING. Until the ring's
        // first fade-in is done, this copy is what the device was hearing a
        // block ago, and the ring - the whole master under a Closure - comes
        // in from 0 over the fade: dropping the copy here dipped the whole
        // mix to 0 at every arm that opened the lane under a master insert.
        // It is held back and faded OUT below as the ring fades in.
        if (closureLive) {
            // The copy is the page the device was hearing when the frozen
            // lane re-rooted below the master (the engine keeps it for this):
            // the root ABOVE the master, the arriving track still in it. The
            // re-root's own page is the bus sum - neither the master's chain
            // nor the arriving track - and fades out only where that page
            // does not reach.
            if (closureOpenPending_ && haveRoot && outFrames > 0 &&
                cbFrozenHold_.size() >= pullCh * frames && pullCh <= 2) {
                float *hold[2] = { cbFrozenHold_.data(), cbFrozenHold_.data() + frames };
                heldFrozen = engine->hasRerootFadeSource()
                                 ? engine->readRerootFadeSource(hold, pullCh, frames,
                                                                (std::uint64_t) blockStart)
                                 : 0;
                if (heldFrozen == 0) {
                    std::copy(cbBuf_.begin(), cbBuf_.begin() + (std::ptrdiff_t)(pullCh * frames),
                              cbFrozenHold_.begin());
                    heldFrozen = outFrames;
                }
            }
            std::fill(cbBuf_.begin(),
                      cbBuf_.begin() + (std::ptrdiff_t)(pullCh * frames), 0.0f);
        }
    } else {
        std::fill(cbBuf_.begin(), cbBuf_.begin() + (std::ptrdiff_t)(pullCh * frames), 0.0f);
    }

    // --- the LIVE lane ------------------------------------------------------
    //
    // THE RING IS A STREAM, NOT A BLOCK QUEUE (review fix 1). This callback's
    // `frames` is whatever the device asked for -- VARIABLE on WASAPI, which
    // hands us `bufferFrames - padding` -- while the pump produces fixed
    // blocks, so the two grids never line up and an equality test would leave
    // the live lane permanently silent on real hardware. mixStream() consumes
    // by FRAME RANGE, with a cursor that lives across callbacks.
    if (liveOn) {
        twLiveRingEntry head;
        const bool haveHead = liveRing_.peek(head);

        twLiveMixGate gate;
        // WHILE STOPPED THERE IS NO ROOT PAGE: out = ring (design D2), and the
        // stream is consumed sequentially from wherever its head sits -- the
        // ring is then the only position authority there is. With the frozen
        // lane playing, the engine's position is the authority.
        //
        // A FULL FROZEN MISS UNDER A CLOSURE KEEPS THE ENGINE AS THE AUTHORITY
        // (QBX-448, CONTRACT inv. 27; author, 2026-12-19). The miss advanced
        // the clock there (remedy 3 above), so `blockStart` is the right block
        // and the ring - the whole master under a Closure - plays it, dropping
        // a dead entry at its head instead of playing it in the right block's
        // place. No root page was served, so the epoch gate stays off. Outside
        // a Closure the clock STALLED for the miss, and the in-order read
        // (play the head during the stall, realign at the next root block) is
        // kept: by position it would play [blockStart, +frames) now and leave
        // a gap after it.
        const bool enginePos = haveRoot || (frozenPlaying && closureLive);
        gate.wantPos   = enginePos
                             ? blockStart
                             : (haveHead ? head.startPos + (std::int64_t) liveReader_.cursor
                                         : 0);
        gate.rootEpoch = rootEpoch;
        gate.haveRoot  = haveRoot;
        gate.enginePos = enginePos;

        // The crossfade's direction is decided per entry by mixStream(), from
        // the gate's VERDICT (QBX-437): fading out because the head entry
        // merely CARRIED a disarm epoch silenced the departing track before
        // the re-summed page had brought it back.
        liveFade_.fadeFrames = liveCrossfadeFrames_.load(std::memory_order_relaxed);

        if (frozenPlaying && outFrames < frames) {
            // The ring covers the whole block even where the frozen lane ran
            // short, so the tail must be defined before the sum.
            for (std::size_t c = 0; c < pullCh; ++c)
                std::fill(chans[c] + outFrames, chans[c] + frames, 0.0f);
            outFrames = frames;
        }

        // QBX-522: the ring's fade as this block finds it - still the lane's
        // first fade-in, unfinished, or not.
        const std::uint32_t openFadeAt = liveFade_.fadeDone;
        const bool openFadeFresh = !liveFade_.fadingOut && !liveFade_.fluxScope &&
                                   liveFade_.fadeFrames > 0 &&
                                   openFadeAt < liveFade_.fadeFrames;

        twLiveStreamStats st;
        if (haveRoot && servedSpanCount > 1) {
            // QBX-481 (inv. 32): A PULL THAT CROSSED INTO A PAGE OF ANOTHER
            // EPOCH IS GATED SPAN BY SPAN (twlive::mixStreamSpans()): one
            // verdict from the last page summed the ring over both, and the
            // departing track doubled up to the boundary.
            twlive::twLiveServedSpan spans[audio::AudioEngine::kMaxServedSpans];
            for (int i = 0; i < servedSpanCount; ++i) {
                spans[i].frames = servedSpans[i].frames;
                spans[i].epoch  = servedSpans[i].epoch;
            }
            const std::uint32_t hard = twlive::mixStreamSpans(
                chans, cbSpanChans_.data(), pullCh, frames, gate.wantPos, gate,
                spans, servedSpanCount, liveRing_, liveReader_, liveFade_, st);
            liveSpanSplits_.fetch_add(1, std::memory_order_relaxed);
            if (hard) liveSpanHardEdges_.fetch_add(hard, std::memory_order_relaxed);
        } else {
            twlive::mixStream(chans, pullCh, frames, gate.wantPos, gate,
                              liveRing_, liveReader_, liveFade_, st);
        }
        if (st.framesSummed > 0 && !haveRoot) outFrames = frames;

        // QBX-522 (inv. 21 as amended): THE CLOSURE'S OPENING SEAM. The frozen copy held
        // above fades out as the ring's first fade-in brings the master in:
        // gain 1 - d/N against the ring's d/N, frame for frame from the first
        // frame the ring summed, so the two copies of one signal sum to it
        // exactly. Before the ring brings anything the copy plays as it is.
        // Owed once per opening; any ring sum that is not this case (no
        // Closure, no frozen copy, a fade already under way) settles it.
        if (closureOpenPending_) {
            const std::uint32_t N = liveFade_.fadeFrames;
            if (heldFrozen > 0 && openFadeFresh) {
                const std::uint32_t f0 = st.firstSummedAt;
                const std::size_t   n  = std::min<std::size_t>(heldFrozen, frames);
                for (std::size_t c = 0; c < pullCh; ++c) {
                    const float *h = cbFrozenHold_.data() + c * frames;
                    float       *d = chans[c];
                    for (std::size_t i = 0; i < n; ++i) {
                        std::uint64_t at = openFadeAt;
                        if (f0 != twLiveStreamStats::kNone && i >= f0)
                            at += (std::uint64_t)(i - f0);
                        if (at >= N) continue;
                        d[i] += h[i] * (1.0f - (float) at / (float) N);
                    }
                }
                if (f0 != twLiveStreamStats::kNone && openFadeAt == 0)
                    closureOpenFades_.fetch_add(1, std::memory_order_relaxed);
                if (liveFade_.fadeDone >= N || liveFade_.fadingOut || liveFade_.fluxScope)
                    closureOpenPending_ = false;
            } else if (st.framesSummed > 0) {
                closureOpenPending_ = false;
            }
        }
    }
    // QBX-522: the kept page is owed to an opening seam only.
    if (engine && engine->hasRerootFadeSource() && (!liveOn || !closureOpenPending_))
        engine->releaseRerootFadeSource();

    if (outFrames == 0) {
        std::fill_n(out, frames * channels, 0.0f);
        if (frozenPlaying && context_)
            context_->publishPosition(engine->currentPosition());
        adoptLiveSeek_(engine, liveOn, false);   // QBX-538: no stamp made here
        return frames;
    }

    twmonitor::interleave(out, outFrames, channels,
                          const_cast<const float *const *>(chans), pullCh);

    if (outFrames < frames) {
        std::fill_n(out + outFrames * channels,
                    (frames - outFrames) * channels, 0.0f);
    }

    if (frozenPlaying) {
        const std::uint64_t pos = engine->currentPosition();
        // THE PLAYHEAD AUTHORITY, in every mode (proposal 21 L3b, design D7).
        // `locatorHeldElsewhere()` is retired: a recording is an ordinary
        // transport run now, and the record worker no longer drives the
        // locator, so there is nobody else to hold it.
        if (context_)
            context_->publishPosition(pos);
        // THE LIVE CLOCK, stamped beside the publication and derived from it by
        // the one publish-lag correction (design D2 / twliveclock.h).
        const std::uint64_t lag = bufferFramesProject_.load(std::memory_order_relaxed);
        // deliveredFrame is what is being HEARD (publish lag removed), which is
        // what MIDI-out and metering want; nextFrame is what the RT will PULL
        // next, which is the published position itself, and is what the PUMP
        // paces on (review fix 2). One stamp, two readings, no conflation.
        engineClock_.stamp( (std::int64_t) pos - (std::int64_t) lag,
                            (std::int64_t) pos,
                            audio::MidiOutScheduler::hostNowNs() );
    }
    // QBX-538 (plan 61 §3.7): THE SEEK RUN IS ADOPTED AFTER THE CALLBACK THAT
    // JUMPED - after its live mix (which played the old run at the old
    // position, blockStart being read before the pull) and after the clock
    // stamp, so the pump that sees the adoption reads the new timeline's
    // clock. From the next callback the old run is abandoned.
    adoptLiveSeek_(engine, liveOn, frozenPlaying);
    return outFrames;
}

// Phase 3: IOVector-based interface (type-safe, page-backed rendering)
// twSpeaker is an output sink, not a source — calcOutputTo is a stub
length_t twSpeaker::calcOutputTo(IOVector& dest, idx_t)
{
    // Output sink: fill destination with silence
    return dest.fillSilence(0, dest.length());
}

void twSpeaker::createOutputLatches()
{
#ifdef DEBUG_COMPONENT
    TWSPK_LOG( "entered." );
#endif
}


void twSpeaker::reset()
{
	// Speaker sink: output device, no component state to reset
	// AudioEngine resampling state is managed separately
}
