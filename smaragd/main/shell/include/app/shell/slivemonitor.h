#ifndef _SLIVEMONITOR_H_
#define _SLIVEMONITOR_H_

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include <QObject>
#include <QString>
#include <QStringList>

#include "app/shell/sliveplanbuilder.h"
#include "tw/core/twtypes.h"
// The fan-out's Sink is a NESTED type, so it cannot be forward-declared; and
// the live event source is held by shared_ptr and destroyed here. Both are
// tw/devices, which app/shell already depends on.
#include "tw/devices/midi_in_fanout.h"
#include "tw/devices/twliveeventsource.h"
// The metronome CONFIG is held by value (the comparison is what decides whether
// a republish needs a new source), so it cannot be forward-declared.
#include "tw/playback/twmetronome.h"

class QTimer;
class SApplication;
class SStdMixer;
class STrack;
class LiveGraphPump;
class twLiveTail;

namespace audio {
class AudioInput;
class CaptureBridge;
class twPluginSlotProcessor;
}

class SLiveAudioInputSource;
class twLiveEventClock;

namespace audio {
class MidiOutScheduler;
}

/**
 * SLiveMonitor - the APP half of the live lane (proposal 21 L1b, design
 * D3/D4/D5/D9). One per SApplication, a sibling of SMidiOutPump and
 * SAutomationRecorder, and like them it is constructed with the app and
 * destroyed FIRST, on the main thread, while the log sink is alive: it owns a
 * std::thread (the pump) whose join must not happen during static teardown.
 *
 * IT OWNS THE ORDERING, and the ordering is the whole of design D3. A verb
 * never does this work; it calls SAppContext::liveLanesChanged() and the
 * sequence happens here, once, with the pump and the speaker in reach.
 *
 * ARM (main thread, in exactly this order):
 *   1. wire the exclusion (isLiveOwnedLane + applyAudibility) and bump the
 *      render-chain epoch - no plan made from here on contains the chain
 *   2. retireComponentNodes(closure)  - no in-flight freeze holds the chain
 *   3. setLiveOwned(true) on every processor in the closure
 *   4. flipEpoch = the ROOT REWIRE's contentEpochNow(), read after (1)-(3)
 *   QBX-451: (1) BEFORE (2) and (3), the mirror of the disarm's "ownership
 *   is released while the exclusion is still applied" (shell inv. 13, 104).
 *   The drain RELEASES a dropped node's dependents to run with that input
 *   unbound, and their legacy pull renders it: wired after the ownership, a
 *   root page in flight at the arm reached the slot the arm had just taken
 *   (`liveOwnedRefusals`). And the drain completes the readahead's demand, so
 *   a re-demand inside the window planned the chain afresh. Excluded first,
 *   neither reaches it: a released node reads a nulled plug and planPage()
 *   skips one. The master lane's re-root has always been in this order.
 *   5. build and publish the plan, the arriving top-level members as its FLUX
 *      (QBX-438: the gate refuses only them while the page still has them)
 *   6. openLive() if this is the first lane, then requestPlanReposition():
 *      the queued run is kept (QBX-436/438), and a top-level arrival's PAGE
 *      HOLD - published before (3) - keeps the root page the queued blocks
 *      were made for under them
 *
 * DISARM is the mirror (design D2's "the plan's last block carries flipEpoch'"):
 *   1. retireComponentNodes(closure), release ownership
 *   2. T = the root rewire's contentEpochNow() + 1, and the ring's DISARM CUT
 *      (T, the next plan generation): every entry already queued holds the
 *      departing track too, so it is gated like a tail entry (QBX-437) -
 *      and the PAGE HOLD on the same terms (QBX-438), which keeps those
 *      entries on the page they were made for, so the cut is the fallback
 *   3. un-wire, bump  -> the frozen sum wants the track back (epoch >= T)
 *   4. publish the TAIL plan - the departing members are still rendered - with
 *      flipEpochPrime = T, so the RT keeps summing the ring while the page it
 *      serves still LACKS the track, and fades it out the moment the
 *      re-summed one is served
 *   5. when the RT has served a page that new (polled; capped at
 *      kDisarmTailMaxMs): publish the plan without them (or stop the pump),
 *      then closeLive() if nothing is live
 * Steps 2-5 apply only when a TOP-LEVEL member leaves: a child of a folder
 * that stays live never was in the root page, so there is nothing to wait
 * for, and the arm's gate likewise applies only to a top-level member that
 * joins (QBX-436).
 *
 * Step 5's window was the one place where a freeze worker and the pump could
 * both reach a processor: the tail rendered released processors between the
 * freeze path's pages. QBX-454 (design S; shell inv. 97 item 3 (k), playback
 * inv. 22) closes it for a top-level hand-back while playing: steps 1-4 wait
 * until the pump's TAIL WORKER has rendered the departing members ahead into
 * a buffer while they were still owned (stage PreRender), the tail plan then
 * plays that buffer and renders none of them (stage Handback), and members
 * that stay keep the tail plan too. Any other disarm still hands back at once,
 * where up to one pump block may meet a released processor (plugins inv. 71
 * counts it).
 *
 * THREADING. Everything here is the main thread. The pump is the only thread
 * that touches the ring, and nothing in this class does - design section 4.
 */
class SLiveMonitor : public QObject
{
    Q_OBJECT
public:
    /// How long the disarm tail keeps rendering the departing closure, in ms.
    /// Long enough for a re-summed root page to land, short enough that the
    /// ownership overlap above is measured in blocks rather than seconds.
    static constexpr int kDisarmTailMs = 250;
    /// QBX-437: a disarm tail over a LINEAR master does not end after
    /// kDisarmTailMs but when the RT has SERVED the re-summed root page (the
    /// ring's servedRootEpoch() reaches the disarm epoch), asked every
    /// kDisarmPollMs - and at the latest after kDisarmTailMaxMs, when it ends
    /// anyway and says so (`tailTimeouts`).
    static constexpr int kDisarmPollMs    = 10;
    static constexpr int kDisarmTailMaxMs = 4000;
    /// The re-rooted horizon demand tick (design D3). A sibling of the
    /// readahead's own 20 ms tick, and for the same reason: the pump never
    /// demands, so somebody on the main thread has to.
    static constexpr int kDemandTickMs = 40;
    /// How far ahead the re-rooted demands reach, in pages.
    static constexpr int kDemandPages = 2;

    explicit SLiveMonitor( SApplication *app );
    ~SLiveMonitor() override;

    /// THE one plan-rebuild trigger (design section 3). Idempotent and cheap
    /// when nothing changed: the closure is recomputed and compared, and only
    /// a difference costs a rewire.
    void refresh();

    /// Transport start / stop / seek / loop wrap: one explicit reposition
    /// (design D2). Also rebuilds, because the transport decides the feed
    /// policy and the automation hold.
    void transportChanged();
    /**
     * The transport is ABOUT to become `playing`, before twSpeaker::startOutput
     * / stopOutput runs.
     *
     * The order is load-bearing, not cosmetic. `setPlaybackRunning` starts the
     * readahead FIRST and flips `isPlaying_` after, so a rebuild driven by the
     * flag alone would leave a track that monitor Auto is about to release
     * still live-owned while the readahead was already freezing its chain -
     * measured as six `liveOwnedRefusals` and six silent freezes. Releasing it
     * BEFORE the frozen lane starts is what makes the Auto hand-over clean.
     */
    void transportAboutToChange( bool playing );
    // QBX-538 (playback inv. 34 (5), plan 61 §3.7): `target` and `ticket`
    // are the seek's (twSpeaker::requestSeek()'s ticket; 0 = none, stopped):
    // while playing the pump is asked to seek THERE (requestSeekTo()), so it
    // pre-renders the seek run the RT adopts when it jumps.
    void seeked( offset_t target = -1, std::uint64_t ticket = 0 );
    /// QBX-485 (playback inv. 34, shell inv. 97 item 3 (k) as amended): a
    /// locate while playing is ABOUT to be requested - called before the
    /// engine is told, so the RT cannot jump first. A disarm tail still
    /// pre-rendered is HELD (the monitor's claim waits until the pump has
    /// made its restart); one already claimed is TAKEN BACK (the departing
    /// members re-owned and wired out again) so the pump can restart it at
    /// the new position from the first block there.
    void aboutToSeek();
    /**
     * The OUTPUT DEVICE was changed (Options -> Audio, `set-output-device`),
     * AFTER `twSpeaker::setOutputDevice()` stored the new id (QBX-387, shell
     * inv. 96).
     *
     * The speaker only stores the id; a device the live lane holds open would
     * keep running on the OLD one until every track disarmed. So a live lane
     * that is up is RE-OPENED on the new device here, the way a fresh arm
     * opens it: pump stopped, closeLive(), openLive(), the plan republished,
     * one reposition. While the frozen lane holds the device (playing,
     * recording, a count-in) the change is left for the transport stop, which
     * reconciles it (transportChanged() and the demand tick). With no lane up
     * this is a refresh(): an armed track that is not live - its last open was
     * refused - gets its chance on the new device without a re-arm.
     */
    void outputDeviceChanged();

    /// A render suspends every live lane for its duration and comes back as a
    /// FRESH arm, never a resume (design D4). Export ignores the split.
    void suspendForRender();
    void resumeAfterRender();

    /**
     * The current project is ABOUT to be replaced or closed, and its tracks
     * are still alive. Every live lane is torn down HERE, in the disarm order,
     * while there is still something to hand back.
     *
     * projectChanged() cannot do it: it runs after the switch, when
     * rootMixer() already answers for the NEXT project (or for none), and the
     * closure it would have to undo names tracks that may already be freed.
     * Leaving it to refresh() was the File -> Close SIGSEGV: refresh() saw no
     * mixer and returned, the pump and the 40 ms demand tick survived, and
     * pumpEdits() -> planSignature() read the dead tracks.
     */
    void projectAboutToChange();
    /// A project became current: rebuild the live set from what it holds. A
    /// track that arrived ARMED is an ordinary arm (QBX-382, replacing design
    /// D9's inert loaded arm): an instrument track is live at once, and an
    /// audio-input track never gets here armed, because the load disarmed it.
    void projectChanged();
    /// Why an ARMED track is not live right now, "" when it is live or not
    /// armed (QBX-292). The arm button's tooltip reads it.
    QString skipReason( const STrack *track ) const;

signals:
    /// The set of armed-but-not-live tracks, or a reason, changed.
    void skipsChanged();
    /// The set of tracks whose input is MONITORED (isInputMonitored) changed
    /// (QBX-143). Raised once, at the end of the public step that moved it --
    /// an arm or mode verb's refresh, a transport edge, a project switch, a
    /// render's suspension, the disarm tail -- and only when it moved. The
    /// track heads' monitor speakers listen; they read isInputMonitored().
    void monitoredInputsChanged();

public:

    // --- the metronome and the count-in (proposal 21 L5) -------------------

    /**
     * Begin a COUNT-IN of `frames` project frames, ending at the LOCATOR.
     *
     * The reading taken (see `main/shell/CONTRACT.md`): the count-in is BEFORE
     * the record position, Cubase / Logic / REAPER style. THE PLAYHEAD DOES NOT
     * MOVE - the click plays for N bars on the stopped lane while the transport
     * sits at the locator, and recording then begins AT THE LOCATOR, so the
     * placed clip lands exactly where it would have without a count-in and the
     * capture holds N bars of clicks before it.
     *
     * The click grid is anchored AT the record position and counts forward,
     * which is why no position here is ever negative; running the virtual
     * counter backwards from `locator - frames` was the first design and made a
     * count-in at bar 1 silent (sliveplanbuilder.cpp says why).
     *
     * It is measured in FRAMES THE RT HAS ACTUALLY BEEN HANDED
     * (`twLiveMixRing::framesDelivered`), not in wall clock: while stopped
     * there is no engine clock at all, and a QTimer would measure the Windows
     * scheduler (15.6 ms of granularity) against a beat grid the same case
     * asserts to the frame.
     */
    void beginCountIn( offset_t frames );
    /**
     * The count-in has counted. THE CLICK STOPS HERE; THE LANE DOES NOT.
     *
     * Both halves are load-bearing and both were paid for by a failing gate.
     *
     * The click has to stop BEFORE the transport starts, because the count-in
     * grid lives in the ARRANGEMENT's position domain: the transport start
     * repositions the pump back to the locator, and the pump would then render
     * the very first beat of the count-in a SECOND time. Measured as a fifth,
     * accented click after a one-bar count-in.
     *
     * The lane has to survive, because dropping the last live lane calls
     * `twSpeaker::closeLive()`, which CLOSES the device while the frozen lane
     * is still stopped - and the transport start would then re-open it, which
     * clears the capture backend's recording and takes the whole count-in with
     * it. Keeping the lane up means the transport start ATTACHES the frozen
     * lane to a device that is already running (design D5), and nothing
     * restarts.
     *
     * So the range is closed to zero length and the source keeps its seat.
     */
    void muteCountIn();
    /// End it (the click leaves the plan unless the metronome is on and the
    /// transport is rolling). Idempotent.
    void endCountIn();
    bool     countInActive() const { return countInActive_; }
    /// Frames still to go; 0 once the count-in is over or was never begun.
    offset_t countInRemainingFrames() const;
    /// Frames per bar at the project's current tempo and time signature, from
    /// THE tempo authority. 0 when there is no project.
    offset_t barFrames() const;

    bool active() const;
    /// Is this track being rendered by the pump right now?
    bool isLive( const STrack *track ) const;
    /**
     * IS THIS TRACK'S INPUT AUDIBLE RIGHT NOW (QBX-143)? The pump is running
     * and the published closure monitors the track's input
     * (SLiveClosure::monitorsInput): its audio input is attached, or it is the
     * armed end of a MIDI feed. Unlike isLive(), a folder that is a member
     * only because a source sits below it answers false, and a MIDI child
     * whose notes bubble into a folder instrument answers true.
     *
     * THE ONE ANSWER the track head's monitor speaker is lit by. Listen to
     * monitoredInputsChanged() for when to ask again.
     */
    bool isInputMonitored( const STrack *track ) const;
    /**
     * The per-user DEFAULT MONITORING (QBX-141, `SOpt::DefaultMonitorMode`)
     * as a mode -- Auto, On or Off, never Default. THE ONE READER of the
     * option: the closure resolves Default tracks with it, and the track
     * head's speaker, its Monitor menu and the testkit ask it too. A change of
     * the key raises SApplication::liveLanesChanged() (shell inv. 99).
     */
    static STrack::MonitorMode defaultMonitorMode();
    /// The tracks whose processors the live lane OWNS (the closure). QBX-274:
    /// a NassauDigital asset bounce over any of them waits for the disarm.
    /// NOT the ones a running render's suspension holds: their ownership is
    /// really released for the render, so the render's settle bounces fresh
    /// (the author, 2026-11-04). Nor a departing tail's members: their
    /// ownership was released when the disarm was asked for.
    std::vector<STrack *> liveOwnedTracks() const;
    /// Peak of what the input delivered, 0..1, WITHOUT clearing it - the
    /// assertion's view, which must not depend on who read it last.
    double inputPeak( const STrack *track ) const;
    /// The same peak, CLEARED - the meter's view. The pre-FX input meter
    /// (design D9) needs a since-the-last-tick reading or the bar latches at
    /// the loudest thing that ever happened.
    double takeInputPeak( const STrack *track );
    /// The same reading WITHOUT clearing it — for a SECOND mount of a meter.
    ///
    /// `takeInputPeak()` clears the source's peak (`twLiveInputSource::takePeak`
    /// against its own `peekPeak()` twin), which was harmless while the
    /// arranger track head was the only caller. With the mixer pane ticking on
    /// the same 33 ms broadcast, whichever of the two ran second would read 0
    /// and its meter would sit dead — so exactly one mount may TAKE and every
    /// other must PEEK. The head takes (and so keeps clearing); the pane peeks.
    double peekInputPeak( const STrack *track ) const;
    /// Freeze-path renders that arrived at a LIVE-OWNED processor and were
    /// answered with silence (design D4). Process-wide. Surfaced here rather
    /// than read straight off `twPluginSlotProcessor` because `app/testkit`
    /// may not include `tw/plugins`, and one accessor beats widening a
    /// module boundary for a counter.
    static std::uint64_t liveOwnedRefusals();
    /// QBX-454 (plugins inv. 71): twPluginSlotProcessor::liveReleasedRenders()
    /// - renders by a live thread of a processor it does not own.
    static std::uint64_t liveReleasedRenders();
    /// QBX-454: process-wide totals over every pre-rendered hand-back tail
    /// (twLiveTail): frames the pumps played out of them, and run-outs.
    static std::uint64_t tailFramesPlayedTotal();
    static std::uint64_t tailRunOutsTotal();
    /// TEST SEAM (QBX-454): twLiveTail::setCapForTest().
    static void setTailCapForTest( qint64 frames );
    /// TEST SEAM (QBX-481): twLiveTail::setPaceForTest().
    static void setTailPaceForTest( double speed );
    /// QBX-485 test seam: the disarm tail's stage - 0 none, 1 pre-rendered
    /// (the members the tail's), 2 handed back (claimed, released).
    int tailStageForTest() const
    { return tailStage_ == TailStage::None ? 0 : tailStage_ == TailStage::PreRender ? 1 : 2; }
    /// How many openLive() calls the speaker refused for a rate mismatch.
    std::uint64_t rateRefusals() const;
    /// Human-readable state for the head tooltip and the testkit.
    QString describe() const;
    /// QBX-320: live-input frames the pump dropped to resync after transport
    /// clock stalls (LiveGraphPump::resyncFrames()); 0 without a pump.
    std::uint64_t pumpResyncFrames() const;
    /// QBX-323: live-input frames the pump dropped to resync after its own
    /// catch-ups (LiveGraphPump::catchUpResyncFrames()), and how many
    /// catch-ups it made; 0 without a pump.
    std::uint64_t pumpCatchUpResyncFrames() const;
    std::uint64_t pumpCatchUps() const;
    /// QBX-323: LiveGraphPump::forcedLateCatchUpFrames() - the seam's witness.
    std::uint64_t pumpForcedLateCatchUpFrames() const;
    /// QBX-401: frames the open bridge's live ring LOST to resync discards
    /// (CaptureBridgeStats::liveDiscarded), whoever asked; 0 with no bridge.
    /// Equals pumpResyncFrames() + pumpCatchUpResyncFrames() exactly while
    /// the resync reaches the device once, not once per armed track.
    std::uint64_t inputDiscardedFrames() const;
    /// TEST SEAM (QBX-323): LiveGraphPump::forceLateForTest(). False without
    /// a pump.
    bool forcePumpLateForTest( qint64 frames );
    /// TEST SEAM (QBX-545): LiveGraphPump::deferNextSeekForTest(). False
    /// without a pump.
    bool deferPumpSeekForTest( int ms );
    /// QBX-443 (shell inv. 102): the pump's early chases and what is left of
    /// the problem they address - kept reposition chases whose first block
    /// still reached the ring after the RT had played past it, and the frames
    /// the RT played without the pump's entry because of them
    /// (LiveGraphPump::earlyChases(), chaseMisses(), chaseMissFrames()); 0
    /// without a pump. Cumulative over the pump's life.
    std::uint64_t pumpEarlyChases() const;
    std::uint64_t pumpChaseMisses() const;
    std::uint64_t pumpChaseMissFrames() const;
    /// QBX-442 (playback inv. 24): the tracks the pump PRE-ROLLED because they
    /// started over (an arrival, or every track after a seek) - which an
    /// arriving track's chase now is (LiveGraphPump::preRollTracks()); 0
    /// without a pump. Cumulative over the pump's life.
    std::uint64_t pumpPreRollTracks() const;
    /// QBX-453: the pump's EXCUSED catch-ups - falls-behind past
    /// kLiveCatchUpMaxFrames that its own chase or catch-up had made, caught
    /// up instead of repositioned (LiveGraphPump::excusedCatchUps()) - and
    /// its repositions (LiveGraphPump::repositions()); 0 without a pump.
    /// Cumulative over the pump's life.
    std::uint64_t pumpExcusedCatchUps() const;
    std::uint64_t pumpRepositions() const;
    /// QBX-460 (playback inv. 29): kept arrivals the pump handed to its JOIN
    /// WORKER (their chase off its critical path), the joins it took back on
    /// time and late, and the joins cancelled (LiveGraphPump::joins(),
    /// joinHandBacks(), joinLate(), joinCancels()); 0 without a pump.
    /// Cumulative over the pump's life.
    std::uint64_t pumpJoins() const;
    std::uint64_t pumpJoinHandBacks() const;
    std::uint64_t pumpJoinLate() const;
    std::uint64_t pumpJoinCancels() const;
    /// QBX-482 (playback inv. 33): staying generators whose re-chase the pump
    /// handed to its join worker, those faded out at the republish, those
    /// faded back in, and the frames from the republish to their first sound
    /// (LiveGraphPump::rechases(), rechaseFadeOuts(), rechaseFadeIns(),
    /// rechaseGapFrames()); 0 without a pump. Cumulative over the pump's life.
    std::uint64_t pumpRechases() const;
    std::uint64_t pumpRechaseFadeOuts() const;
    std::uint64_t pumpRechaseFadeIns() const;
    std::uint64_t pumpRechaseGapFrames() const;
    /// QBX-486 (playback inv. 35): wakes at which the pump deferred a tail's
    /// hand-off because its join worker still held a departing track's
    /// re-chased generator (LiveGraphPump::tailDeferrals()); 0 without a
    /// pump. Cumulative over the pump's life.
    std::uint64_t pumpTailDeferrals() const;
    /// QBX-490 (playback inv. 36 (b) as amended): plans that GREW a held
    /// re-chase's lag while the join worker ran (LiveGraphPump::joinGrows()),
    /// jobs reopened for a moved lag (joinReopens()) and parts dropped from a
    /// running job (joinDrops()); 0 without a pump. Cumulative.
    std::uint64_t pumpJoinGrows() const;
    std::uint64_t pumpJoinReopens() const;
    std::uint64_t pumpJoinDrops() const;
    /// QBX-492 (playback inv. 29 as amended): plans that moved an ARRIVING
    /// generator's lag while the join worker ran
    /// (LiveGraphPump::joinArrivalMoves()) and jobs whose plan added a live
    /// child under one of their tracks (joinNewChildren()); 0 without a
    /// pump. Cumulative.
    std::uint64_t pumpJoinArrivalMoves() const;
    std::uint64_t pumpJoinNewChildren() const;
    /// QBX-501 (plan 61 M3, playback inv. 29 as amended): arrivals handed in
    /// to the running job as members (LiveGraphPump::joinHandIns()), those
    /// combined with a member still waiting in the slot (joinCombines()),
    /// cancelled members' tracks taken over by a new member
    /// (joinTakeOvers()), and the most worker steps a member waited in the
    /// slot before its claim (joinMaxClaimLagSteps(), a maximum); 0
    /// without a pump. Cumulative.
    std::uint64_t pumpJoinHandIns() const;
    std::uint64_t pumpJoinCombines() const;
    std::uint64_t pumpJoinTakeOvers() const;
    std::uint64_t pumpJoinMaxClaimLagSteps() const;
    /// QBX-493 (shell inv. 98 item 4 as amended): alignment lines of a track
    /// live before whose delay grew at a plan adoption
    /// (LiveGraphPump::alignGrows()), and of those the ones whose new tap
    /// reached past the history the line held (alignHoles()); 0 without a
    /// pump. Cumulative.
    std::uint64_t pumpAlignGrows() const;
    std::uint64_t pumpAlignHoles() const;
    /// The pump's block length, for turning those frames into blocks; 0
    /// without a pump or a plan.
    qint64 pumpBlockFrames() const;
    /// TEST SEAM (QBX-443): the next `count` live chases of a live-owned
    /// instrument on the pump thread each sleep `ms` first
    /// (twPluginSlotProcessor::delayLiveChasesForTest) - a chase that slow.
    static void delayLiveChasesForTest( int ms, int count );
    /// TEST SEAM (QBX-527): every page the freeze path starts rendering in
    /// the next `ms` lands only at the window's end
    /// (CaptureRevalidator::delayPagesForTest).
    static void delayFrozenPagesForTest( int ms );
    /**
     * TEST SEAM (QBX-451): force the window in which a freeze worker reaches
     * a processor the NEXT arm takes. The project's revalidator is paused now,
     * `track`'s render path is staled over the page at `pagePos` (so no cache
     * hit stops the render short of it) and the ROOT page there is demanded -
     * now (`replan` false: the arm's drain finds its nodes queued and releases
     * the root's node, the QBX-451 sighting), or right AFTER the arm's drain
     * (`replan` true: a readahead pass re-demanding inside the arm). Either
     * way the revalidator resumes right after the arm has taken its
     * processors, and the arm waits for that demand (bounded, 2 s) before it
     * goes on. One-shot. False without a revalidator, a root or `track`, or
     * while one is already armed.
     *
     * QBX-477 adds `ArmInterleaveRetry`: the revalidator is NOT paused. The
     * root page is demanded now and the node that has `track`'s chain as a
     * dep is HELD right after its first render, before verify-at-publish
     * (CaptureRevalidator::setVerifyHoldForTest); this call waits (2 s) until
     * it is held and is false if none is. The arm's exclusion then stales the
     * dep and its drain retires it; the hold is released right after the arm
     * took its processors, so the node's retry meets a retired dep (schedule
     * inv. 17), and the arm waits for the demand.
     */
    enum ArmInterleaveMode { ArmInterleaveDependent = 0, ArmInterleaveReplan = 1,
                             ArmInterleaveRetry = 2 };
    bool setArmInterleaveForTest( STrack *track, qint64 pagePos, int mode );
    /// ...and its witness: "fired=<n> completed=<0|1> notProduced=<n>
    /// refusals=<n>" for the interleaves fired since the last call (`fired`
    /// receives n), `refusals` being the liveOwnedRefusals counted while the
    /// last one's demand ran. Also the seam's SAFETY: one still armed is
    /// disarmed and the revalidator resumed.
    QString armInterleaveReportForTest( int *fired );
    /**
     * THE PUBLISHED PLAN, read back off the pump (QBX-307).
     *
     * Not a recomputation: it reads LiveGraphPump::plan(), the very object the
     * pump renders, so a plan that went stale after it was built reads stale
     * here too -- which is the only thing a gate about a missing REBUILD can
     * be asked. One `[name live=a,b frozen=c,d]` group per plan track, in plan
     * order, then `out=<name>`; a frozen input is named after the lane whose
     * root component it is (`?` when no lane in any root owns it any more).
     * `plan=none` when no pump or no plan.
     */
    QString describePlan() const;
    // Since proposal 60 M8 describePlan() ends with " latencyRepublishes=<n>":
    // the plans published in answer to a plugin's REAL latency change
    // (pluginLatencyChanged() below).

    /**
     * A plugin's latency REALLY changed (proposal 60 M8, D7): the plan is
     * rebuilt and republished, as for any other plan input (refresh()). Since
     * M10 (QBX-414) the plan carries live path latencies, delay lines and the
     * backing delay D, and this keeps them current. A re-report of the
     * same value never reaches here (SPluginSlot compares first). Counted in
     * describePlan() when a plan was in fact published.
     */
    void pluginLatencyChanged();

    // --- THE KEYBOARD AUDITION (QBX-434, shell inv. 101) -------------------
    //
    // SKeyAudition's half in the live lane. A HOLD keeps a track that is not
    // live in the live lane for an audition gesture, through the ordinary
    // arm protocol (refresh() via SApplication::liveLanesChanged) and nothing
    // else: no arm flag, no record state, no undo step, no input device. Its
    // consumer gets a live event source whose only sink is a PRIVATE one from
    // `auditionPool_`, and a consumer that is live already gets the same
    // private sink beside its port's (twLiveEventSource::setSideSink), so an
    // auditioned note never passes a port's fan-out and never lands in a take.

    /// Hold `edited` (or let go): re-derives the live set when it changed.
    void setAuditionHold( STrack *edited, bool hold );
    /// Forget a hold WITHOUT a rebuild: a track that is gone, a document
    /// boundary, a teardown. The next refresh() hands the lane back.
    void dropAuditionHold( const STrack *edited );
    /// The held tracks' names, in hold order (the seam).
    QStringList auditionHoldNames() const;
    /// The master or arrangement mixer `t` is a lane of; null for none.
    SStdMixer *mixerHolding( const STrack *t ) const;
    /// Does `consumer` have a live event source (it is live, its notes reach
    /// a running instrument)?
    bool hasLiveEvents( const STrack *consumer ) const;
    /// Push one MIDI message into `consumer`'s live source through its
    /// private audition sink (acquired on first use). False when `consumer`
    /// has no live source, or no sink is free.
    bool auditionSend( STrack *consumer, const std::uint8_t *bytes, std::size_t n );
    /// The reason the last openLive() was refused, "" when it was not.
    QString lastRefusal() const { return lastRefusal_; }

private slots:
    void finishDisarm();
    void pumpDemands();
    void pumpEdits();
    // QBX-286: an arrangement that stops being registered takes its live
    // members with it. Emitted before the root's removeRef(), so they are
    // still alive for the disarm.
    void onArrangementUnregistered( const QString &name );
    /**
     * THE MODEL MOVED (QBX-384, shell inv. 94). Connected to the current
     * project's `arrangementChanged()`, which the action chokepoint raises
     * after EVERY applied action - each verb, its undo and its redo - and a
     * load raises once its post-load passes ran. The live path is re-derived
     * from the model: the derivation (closure, feeds, thru routes, slot-0
     * processors and the owned set) is computed and compared with the one
     * the last refresh() acted on, and only a difference costs a
     * `liveLanesChanged()`; a skip reason that alone moved is re-reported
     * without a plan rebuild. No verb has to know about the live lane, and
     * no edit leaves an armed track needing a re-arm.
     */
    void onModelChanged();

private:
    // QBX-143: the tracks whose input was monitored at the last check, and
    // the check. Every public step that can move the set opens a HeardScope;
    // its destructor compares and emits monitoredInputsChanged(). Nested
    // scopes are harmless: the comparison makes the second one a no-op.
    std::vector<const STrack *> heard_;
    std::vector<const STrack *> heardNow_() const;
    void noteHeard_();
    class HeardScope {
    public:
        explicit HeardScope( SLiveMonitor *m ) : m_( m ) {}
        ~HeardScope() { m_->noteHeard_(); }
        HeardScope( const HeardScope & ) = delete;
        HeardScope &operator=( const HeardScope & ) = delete;
    private:
        SLiveMonitor *m_;
    };

    // One live event source per CONSUMING track (proposal 21 L2). Keyed by the
    // consumer rather than by the armed track because that is what the
    // processor hangs off: two armed children bubbling into one folder
    // instrument share ONE source and therefore one ring, which is also the
    // only shape an SPSC ring allows.
    //
    // THE ENTRY IS KEYED BY WHAT IT IS ATTACHED TO, not by the track alone
    // (QBX-385, shell inv. 94): the consumer, the processor the source is
    // installed on, the port and channel its sink listens to, and the thru
    // route. attachLiveEvents() compares each with what the model asks for
    // now: a different port or channel is a new sink (the old one is
    // released and its voices reset), a different processor gets the SAME
    // source moved onto it with a chase (the held keys survive), a different
    // thru route is re-routed. Nothing moved keeps everything.
    struct MidiLive {
        SLiveMidiFeed                              feed;
        audio::MidiInFanout                       *fanout = nullptr;
        audio::MidiInFanout::Sink                 *sink   = nullptr;
        std::shared_ptr<audio::twLiveEventSource>  source;
        audio::MidiOutScheduler                   *thru   = nullptr;
        // The processor the source is installed on. Weak: the slot owns it,
        // and a processor that died has nothing to detach from.
        std::weak_ptr<audio::twPluginSlotProcessor> proc;
        // The thru route the model asked for at the last attach ("" = none),
        // compared rather than the scheduler, so a port with no scheduler
        // is not re-asked on every refresh.
        QString                                    thruPort;
        int                                        thruChannel = -1;
        // QBX-434: the private audition sink (auditionPool_), the source's
        // side sink - or its ONLY sink for an entry that exists for an
        // audition hold alone (`auditionOnly`: no port, no fan-out, no thru).
        audio::MidiInFanout::Sink                 *audition = nullptr;
        bool                                       auditionOnly = false;
    };

    SStdMixer *rootMixer() const;
    // The live set over EVERY root: the master's closure, then each
    // arrangement's, in name order (QBX-286). The one spelling refresh() and
    // projectChanged() both use.
    SLiveClosure computeLiveClosure( bool playing, bool recording ) const;
    // Every registered arrangement root that is a mixer, in name order.
    std::vector<std::pair<QString, SStdMixer *> > arrangementMixers() const;
    void applyExclusion( const SLiveClosure &affected );  // flags -> wiring
    // QBX-438: `flux` = the top-level members this publication's flip moves
    // (twLivePlan::fluxTracks); empty for any other publication.
    // QBX-443: `keptReposition` hands the pump the plan TOGETHER with its
    // kept plan reposition (LiveGraphPump::setPlan(plan, true)), so the pump
    // that adopts it chases early in that same call.
    // QBX-454: `tail` - None for an ordinary plan; NewTail builds a hand-back
    // plan whose `flux` members (the departing ones) the pump's tail worker
    // renders, and makes tail_ for it; KeepTail republishes one with tail_.
    enum class TailMode { None, NewTail, KeepTail };
    void publishPlan( const SLiveClosure &closure, std::uint64_t flipEpoch,
                      std::uint64_t flipEpochPrime,
                      const std::vector<const STrack *> &flux = {},
                      bool keptReposition = false,
                      TailMode tail = TailMode::None );
    std::uint64_t rootEpoch() const;
    // QBX-521: the top-level members of current_ whose arm page (armEpochOf_)
    // the RT has not served yet - the flux a republish inside that window
    // carries, so its gate refuses them alone. Counts armWindowCarries_.
    std::vector<const STrack *> armWindowFlux_();
    void retireClosureNodes( const SLiveClosure &closure );
    /**
     * OWNERSHIP IS A SET OF PROCESSORS, DERIVED AND DIFFED (QBX-385, shell
     * inv. 94). `owned_` is every processor this monitor made live-owned. The
     * set the model asks for is "every processor in every member's chain,
     * plus each live arrangement's master lane" (wantOwned_). An ARM takes the
     * ones it lacks (`owned` true: the closure's members); a RELEASE gives
     * back every owned processor the members that STAY do not hold - so a
     * plugin moved or removed out of a member is released with its old
     * holder, not left owned under a track the pump never renders.
     * syncOwned_() is both halves against `current_`, for an edit that moved
     * no member (an insert added to or removed from a live chain).
     */
    void setClosureOwned( const SLiveClosure &closure, bool owned );
    struct OwnedProc {
        std::weak_ptr<audio::twPluginSlotProcessor> proc;
        const audio::twPluginSlotProcessor         *key = nullptr;
    };
    struct WantedProc {
        std::shared_ptr<audio::twPluginSlotProcessor> proc;
        STrack    *holder = nullptr;      // the member whose chain holds it
        SStdMixer *lane   = nullptr;      // ...or the arrangement whose lane
    };
    std::vector<WantedProc> wantOwned_( const std::vector<STrack *> &members,
                                        const std::vector<SLiveClosure::Arrangement> &arrs ) const;
    bool isOwned_( const audio::twPluginSlotProcessor *p ) const;
    /// Release every owned processor not in `keep`. True when any was.
    bool releaseOwnedExcept_( const std::vector<WantedProc> &keep );
    /// Retire, then take, every processor of `want` not owned yet.
    void acquireOwned_( const std::vector<WantedProc> &want );
    void syncOwned_( const SLiveClosure &closure );
    /// What the model asks of the live path, as a comparable value: the
    /// closure, the feeds with their slot-0 processor and thru route, and the
    /// owned set (QBX-384) - not the skip reasons, which are diagnostics.
    /// onModelChanged() compares it with the one refresh() last acted on.
    std::vector<std::uintptr_t> derivationOf_( const SLiveClosure &closure ) const;
    std::vector<std::uintptr_t> derivationNow_() const;
    /// Do two closures render the same plan SHAPE: members, sources, feeds,
    /// top level, roots (the metronome aside)? refresh()'s `sameSet` and
    /// onModelChanged()'s light path both ask it (QBX-384).
    static bool sameLiveShape( const SLiveClosure &a, const SLiveClosure &b );
    /// computeLiveClosure() for the transport state the last refresh() acted
    /// on, so onModelChanged() compares the MODEL alone.
    SLiveClosure closureNow_() const;
    /// The thru route `feed` asks for: the armed track's MIDI out, else its
    /// consumer's (design D8). "" when neither has one.
    static void thruRouteFor_( const SLiveMidiFeed &feed, QString &port, int &channel );
    /// Every live-owned processor in the project, in every root and on every
    /// master lane - describe()'s `owned=` (QBX-385). Counted off the
    /// processors themselves, so a stale owner shows.
    int liveOwnedProcessorCount() const;
    bool ensureInput( STrack *track );
    void closeInputIfUnused();
    /// QBX-387: re-open the live lane on the speaker's CURRENT output device
    /// when the open session is on another one and nothing else holds it.
    /// `fromApply` only decides whether a deferral is logged (once, at the
    /// change, never every tick).
    void reconcileOutputDevice_( bool fromApply );
    bool          inputChannelsPending_ = false;   // QBX-465: the bridge said deferred
    std::uint64_t inputRetriedMask_     = 0;       // ...and the set one re-open tried
    std::uint64_t inputReopens_         = 0;       // re-opens made for it (describe)
    // QBX-465 (inv. 107): an input channel set the device DEFERRED (ASIO, its
    // driver held running by the live output) lands: the live lane and the
    // input are closed and re-opened, at once while the transport is stopped,
    // at the stop otherwise. Asked at the end of refresh(), at the transport
    // stop and on the demand tick.
    void reconcileInputChannels_();
    /// Refresh's step 6, shared with the re-open: openLive() at the project
    /// rate, or - refused - the closure handed back to the frozen lane and
    /// emptied, with the reason in lastRefusal_. True when the lane is open.
    bool openLiveOrRefuse_();
    /**
     * THE MASTER-SHAPE PRECONDITION (design D3 / D4a), asked on EVERY route to
     * publishPlan() and not just the one that re-wires.
     *
     * It is a method rather than an inline block because `refresh()` reaches
     * publishPlan() TWICE: through the full arm/disarm path, and through the
     * `sameSet` fast path taken whenever the closure MEMBERSHIP did not move.
     * The check used to live only on the first, and a track whose monitor mode
     * is ON is in the live set BEFORE it is armed - so arming it never changed
     * the membership, the fast path was taken, and the master shape was never
     * consulted at all. Under proposal 45 M2, where every non-linear master was
     * refused, that meant a limiter dropped on the master while a track was
     * monitoring kept the LINEAR split silently: the RT went on adding a frozen
     * root page the master had processed to a ring that had bypassed it, which
     * is precisely the doubling D4a exists to prevent, with no log line because
     * nothing had looked.
     *
     * Returns true when monitoring must stand down; logs the reason ONCE.
     */
    bool masterShapeRefusesMonitoring();
    /**
     * Stand the live lane down because the master shape now refuses it.
     * Extracted so refresh()'s fast path and the pumpEdits() tick cannot
     * drift: they are the two routes a master change reaches, and a teardown
     * spelled twice is a teardown that will one day be spelled differently.
     */
    void tearDownLiveForRefusal();
    /// AC3.1 / D4b: the master lane's own processors are live-owned while a
    /// Closure plan is live, so the pump is their only legal renderer and the
    /// existing ownership guard counts anybody else.
    void setMasterLaneOwned( SStdMixer *mixer, bool owned );
    /// Every route OUT of a Closure: release the master lane's processors,
    /// clear the speaker's flag and put the frozen lane's root back above the
    /// master chain. See the definition for why the root, unlike the flag,
    /// cannot be left stale.
    void endMasterClosure();
    /// Retire the scheduler nodes that would freeze a page THROUGH the master
    /// chain, called between the re-rooting and taking ownership. See the
    /// definition: a demand issued before the re-root still executes after it.
    void retireMasterLaneNodes( SStdMixer *mixer );
    /// The click, rebuilt only when its snapshot actually changed (a plan is
    /// republished every time a fader moves; the source holds click waveforms).
    std::shared_ptr<twLiveInputSource> ensureMetronome( bool want );
    /// Is the project's metronome switch on?
    bool metronomeEnabled() const;
    std::uint64_t ringFramesDelivered() const;

public:
    /**
     * THE APP'S ONE INPUT PUMP (proposal 21 L3b, design D7).
     *
     * `SLiveMonitor` OWNS the `CaptureBridge` because it already owned the
     * input device: monitoring and recording must read ONE device, and the
     * bridge is the object that drains its ring. Monitoring pops the bridge's
     * live ring (ONE `SLiveInputFanout` per plan -> `pullLive`, read by every
     * armed track's `SLiveAudioInputSource`, QBX-401); recording opens a
     * capture SEGMENT on the same bridge (`beginCapture`), which is why a
     * record start while monitoring does not gap the monitored signal.
     *
     * `SAudioRecorder` BORROWS it: it never constructs or destroys one. The
     * hold below is what stops `closeInputIfUnused()` from pulling the device
     * out from under a take when the last lane disarms mid-recording.
     */
    audio::CaptureBridge *acquireBridge( const QString &deviceId );
    void releaseBridge();
    audio::CaptureBridge *bridge() const { return bridge_.get(); }
    // PROPOSAL 60 M10 test seam (assert-audio-onset afterInputFrame): the open
    // input device's own frame-0 host time (the FILE backend's pacing anchor;
    // 0 for hardware or no bridge) and its rate (0 with no bridge).
    std::int64_t  inputStreamStartHostNs() const;
    std::uint32_t inputStreamRate() const;
    /// The device the bridge is open on ("" when closed).
    QString inputDeviceId() const { return inputDeviceId_; }

private:
    // `channelMask` is the ARMING TRACK's recording channels (bit n == input
    // n). It is passed down rather than computed from a project walk
    // because the device's channel set is GROW-ONLY: each arm adds its own
    // channels, and the union falls out without anyone maintaining it.
    bool ensureBridge( const QString &want, std::uint64_t channelMask = 0 );
    void closeBridge();
    // --- live INSTRUMENTS (proposal 21 L2, design D2/D4/D8) ----------------
    //
    // THE ORDER IS THE PROTOCOL, and it is the mirror image of the audio one:
    //
    //   arm     retire -> setLiveOwned(true) -> attachLiveEvents(...)
    //           -> wire the exclusion -> read the epoch -> publish
    //   disarm  detachLiveEvents(...)  [all-notes-off + setLiveEventSource(0)]
    //           -> setLiveOwned(false) (which forgets continuity)
    //           -> un-wire -> read the epoch' -> publish the tail
    //
    // `setLiveEventSource` is deliberately NOT a `setEventSource` swap and NOT
    // a member of `STrack::eventFeed()` (design D2): the feed is re-applied by
    // `STrack::syncInstrumentSlot()` from adopt / insert / remove and would
    // silently overwrite a live source, and it is ALSO read by SMidiOutPump and
    // `assert-midi-events`, while a ring-draining collect has exactly one legal
    // reader.
    void attachLiveEvents( const SLiveClosure &closure );
    void detachLiveEvents( const SLiveClosure &leaving );
    void releaseLiveEntry( MidiLive &m );
    /// Ask every live source to re-attack what the performer is holding. Runs
    /// wherever the pump is asked to reposition - a reposition resets the
    /// instrument's voices, and a held key must survive it (design D4).
    void requestLiveChase();
    void ensurePump();
    void stopPump();
    /**
     * What the plan would contain if it were rebuilt right now, as a cheap
     * comparable value.
     *
     * Design section 3 lists "fader / insert / bypass / reorder edits on a
     * closure member" among the plan-rebuild triggers, and a plan is a
     * SNAPSHOT: a fader moved while monitoring is inaudible until a new one is
     * built. Wiring a signal from every one of those edit paths into here
     * would be four couplings for one question, and the question is cheap to
     * ask: the processors in slot order and the gain envelope, per member. The
     * demand tick asks it and republishes only on a difference, so a monitoring
     * session that nobody is editing costs one vector compare every 40 ms.
     */
    std::vector<std::uintptr_t> planSignature() const;

    /**
     * Drop every piece of live state WITHOUT dereferencing a single STrack:
     * the pump, both timers, the closures, the sources, the demands, the
     * input and the output lane. The second half of projectAboutToChange(),
     * and on its own the belt to its braces - refresh() calls it when there
     * is no mixer, by which time the tracks the state names may be gone.
     */
    void forgetLiveState();

    SApplication *app_ = nullptr;

    // The live set as it stands, and the members whose exclusion wiring is
    // currently applied. They differ only during the disarm tail.
    SLiveClosure current_;
    SLiveClosure departing_;

    std::unique_ptr<audio::CaptureBridge> bridge_;
    QString                              inputDeviceId_;
    // The union of every channel bit any arm has asked for on the currently
    // open bridge. `AsioDevice::requestInputChannels()` defers a grow to "the
    // next start" while the driver is running, and nothing forces that start
    // within one continuous monitoring/recording session — so `ensureBridge`
    // tracks this to notice when a NEW bit is asked for and reopens the
    // bridge itself rather than silently waiting for a start that may never
    // come. 0 while no bridge is open.
    std::uint64_t                        openChannelMask_ = 0;
    int                                  bridgeHolds_ = 0;   // recording holds
    std::vector<std::shared_ptr<SLiveAudioInputSource> > sources_;
    std::unique_ptr<LiveGraphPump>       pump_;

    // THE CLICK (proposal 21 L5). Owned here for the same reason the audio
    // input sources are: the plan holds it while the pump renders, and the
    // monitor is the one object that knows when the plan is republished.
    std::shared_ptr<twMetronomeSource>   metronome_;
    twMetronomeConfig                    metronomeCfg_;
    bool                                 countInActive_ = false;
    offset_t                             countInTotal_  = 0;
    offset_t                             countInAnchor_ = 0;
    mutable std::uint64_t                countInBase_   = 0;

    std::vector<MidiLive>                midiLive_;
    // QBX-434: the held EDITED tracks (identity only: computeClosure compares
    // them against each root's own walk) and the never-freed pool the
    // audition sinks come from. Its fan-out half is never fed: the main
    // thread pushes straight into one sink's ring, the pump pops it.
    std::vector<const STrack *>          auditionHolds_;
    audio::MidiInFanout                  auditionPool_;
    void attachAuditionSink_( MidiLive &m );
    // The host-time -> project-frame mapping the live sources share. One per
    // monitor: it reads the ENGINE clock, which there is exactly one of.
    std::shared_ptr<twLiveEventClock>    eventClock_;

    QTimer *disarmTimer_ = nullptr;
    QTimer *demandTimer_ = nullptr;
    // QBX-437: the disarm tail. `disarmEpoch_` is the epoch the re-summed
    // root page carries (0: a tail that waits only kDisarmTailMs, as under a
    // Closure); the tail ends on evidence (checkDisarmTail_).
    std::uint64_t disarmEpoch_ = 0;
    // The pump's plan is the disarm's TAIL plan (the departing members still
    // in it); false once a rebuild published the plan without them.
    bool          tailPlanLive_ = false;
    qint64        disarmStartedMs_ = 0;
    quint64       tailTimeouts_ = 0;
    // QBX-528: Closure plans published, and those carrying a flipEpochPrime.
    quint64       closurePlans_  = 0;
    quint64       closurePrimes_ = 0;
    // QBX-527: the hand-back in flight is under a Closure (pre-rendered, and
    // ended on its departing roots' pages rather than a served root epoch);
    // such hand-backs, and those that ended on kDisarmTailMaxMs instead.
    bool          tailClosure_ = false;
    quint64       closureHandbacks_    = 0;
    quint64       closurePageTimeouts_ = 0;
    static constexpr offset_t kClosureReadyFrames = 16384;
    offset_t closureReadAt_( const twLivePlan &plan, const twComponent &root ) const;
    bool     closureHandbackPagesReady_() const;
    std::vector<std::shared_ptr<twComponent> > closureDepartingRoots_() const;
    void checkDisarmTail_();

    // QBX-454 (design S, playback inv. 22, shell inv. 97 item 3 (k)): THE
    // PRE-RENDERED TAIL of a hand-back while playing. PreRender: the departing
    // members are still live-owned and wired out, the pump's tail worker
    // renders them ahead into tail_, the pump plays it; nothing is released
    // yet. Handback: the worker is done (or cancelled), the members were
    // released, cut, held and un-wired as a disarm always did, and the tail
    // plays on until the re-summed page is served (or its buffer ends).
    enum class TailStage { None, PreRender, Handback };
    TailStage                   tailStage_ = TailStage::None;
    std::shared_ptr<twLiveTail> tail_;
    SLiveClosure                tailLeaving_;     // what the deferred release hands back
    std::vector<const STrack *> tailLeavingTop_;  // the departing top-level members
    qint64                      tailStartedMs_ = 0;
    // Cumulative over the monitor's life (describe()'s APPENDED tail fields).
    quint64 tailPreRenders_ = 0, tailCompletes_ = 0, tailCancels_ = 0, tailRunOuts_ = 0;
    quint64 tailFramesRendered_ = 0, tailFramesPlayed_ = 0, tailWaits_ = 0;
    quint64 tailRestarts_ = 0, tailSeekRestarts_ = 0;   // QBX-481
    // QBX-485: take-backs (a seek or a wrap after the claim), the claim holds
    // a seek set and the ones that ran out before the pump made the restart,
    // and the restarts the pump made on its own thread with the frames it
    // rendered so - over every tail, the one in flight included.
    quint64 tailTakeBacks_ = 0, tailSeekHolds_ = 0, tailHoldExpiries_ = 0;
    // QBX-485: the wiring bump each top-level member armed at (root pages
    // older than it still HOLD the member). A tail's members are gated on it
    // as a window [1, A) (twLiveMixRing::setRetake): the tail plan carries
    // no arm gate, and a page frozen before the arm, served after a wrap or a
    // seek onto it (a readahead slow to re-freeze), doubled the member.
    std::unordered_map<const STrack *, std::uint64_t> armEpochOf_;
    quint64 armWindowCarries_ = 0;   // QBX-521, see armWindowFlux_()
    quint64 tailPumpRestarts_ = 0, tailPumpFrames_ = 0;
    // QBX-487 (playback inv. 34 as amended): over every tail, the wrap holds
    // the pump set (a claim waiting for a wrap seen coming), the take-backs
    // it asked ahead of a wrap, the wraps that did not come after all, and
    // the take-backs still made late (the wrap before the monitor's answer).
    quint64 tailWrapHolds_ = 0, tailWrapAsks_ = 0, tailWrapNoShows_ = 0, tailLateTakeBacks_ = 0;
    // QBX-488 (playback inv. 36): the join's hand-overs of a departing part
    // to the tail, and those made late (summed over this monitor's tails).
    quint64 tailJoinHandOvers_ = 0, tailJoinLate_ = 0;
    qint64  seekHoldMs_ = 0;
    /// How long a seek's claim hold lasts at most when the pump never makes
    /// a restart for it (a locate onto the timeline being played).
    static constexpr int kSeekHoldMaxMs = 1000;
    // QBX-485: TAKE THE DEPARTING MEMBERS BACK (the hand-back's reverse, in
    // the arm order: lane, retake window, exclusion, drain, ownership), back
    // to the pre-render with the tail moved on to Restart. False when the
    // tail is not a claimed one while playing.
    bool takeBackTail_();
    // plugins inv. 71's counter (liveReleasedRenders) over the hand-backs
    // only: its value when the tail in flight began, and the renders of
    // released processors by a live thread summed over every hand-back from
    // its pre-render to its end - the reader's gate, which a disarm that
    // hands back at once (stopped, a folder's child) cannot pollute.
    std::uint64_t tailReleasedAtStart_ = 0;
    quint64       tailReleasedRenders_ = 0;
    // The worker is done (or never started): release, cut, hold, un-wire -
    // the disarm's own hand-back, deferred until no thread renders the
    // departing members - and, `republish`, the tail plan again carrying the
    // disarm epoch (the pump keeps playing the buffer).
    void completePreRender_( bool republish );
    // The tail-aware publication for a republish while a tail is in flight
    // (a fader move, a transport edge): the tail plan again, never one that
    // drops the departing members mid-tail.
    void publishWithTail_();
    // Fold the finished tail's counters into the cumulative ones.
    void foldTailStats_();
    // QBX-437: every plan handed to the pump gets the next generation, which
    // the ring entries carry (twLivePlan::generation).
    std::uint64_t planGen_ = 0;
    std::vector<std::shared_ptr<void> >  demands_;   // one handle per frozen root

    // QBX-292: why each ARMED track is not live. planSkips_ is the plan's
    // half (sliveplan::computeClosure), attachSkips_ the half only
    // attachLiveEvents can know (no processor, no port, no sink); refresh()
    // merges them with the armed lanes outside the master root into skips_
    // and logs one [LIVE] line per track whose reason is new or changed.
    std::vector<SLiveSkip> planSkips_;
    std::vector<SLiveSkip> attachSkips_;
    std::map<const STrack *, QString> skips_;
    bool refreshPlan_();
    void reportSkips_();

    // >= 0 while a transport edge is in flight: the state the closure must
    // be computed for, which is not yet the app's own flag.
    int  pendingPlaying_ = -1;
    bool suspendedForRender_ = false;
    SLiveClosure suspended_;
    bool liveOpened_ = false;
    QString lastRefusal_;
    std::vector<std::uintptr_t> publishedSignature_;
    // Proposal 60 M8: plans handed to the pump, and those handed in answer
    // to a real latency change (see pluginLatencyChanged()).
    quint64 plansPublished_     = 0;
    quint64 latencyRepublishes_ = 0;
    // QBX-384/385: the processors this monitor made live-owned, and the
    // derivation the last refresh() acted on.
    std::vector<OwnedProc>      owned_;
    std::vector<std::uintptr_t> appliedDerivation_;
    bool                        appliedPlaying_   = false;
    bool                        appliedRecording_ = false;
    // QBX-451's test seam (setArmInterleaveForTest). The "after the drain"
    // hook ends retireClosureNodes() (its FIRST call of an arm, wherever the
    // arm sequence puts it), the "after the ownership" one follows the
    // hand-over in acquireOwned_(), so both move with the step they follow.
    struct ArmInterleaveSeam;
    std::unique_ptr<ArmInterleaveSeam> armInterleave_;
    void armInterleaveDemand_();
    void armInterleaveAfterDrain_();
    void armInterleaveAfterOwn_();
};

#endif // _SLIVEMONITOR_H_
