#ifndef _SLIVETESTACTIONS_H_
#define _SLIVETESTACTIONS_H_

#include <QList>
#include <QString>

#include "app/actions/saction.h"

/**
 * The live-lane assertions (proposal 21 L1b, design D9 / section 7).
 *
 * THE MEASUREMENT IS INDEPENDENT OF THE THING MEASURED, which is the same
 * discipline the MIDI-out assertions follow and the only reason any of these
 * are worth anything: the INPUT is a WAV the test wrote (replayed by
 * `FileAudioInput` through a real capture thread and ring), the OUTPUT is the
 * audio capture backend's own recording of what the device was handed, and
 * nothing in between is asked what it thinks it did.
 */

/**
 * `assert-monitor-latency` - how far behind the input the monitored output is.
 *
 * By CROSS-CORRELATION, deliberately, not by the position decoder: the decoder
 * resolves 4096-frame blocks (design F11) and the whole budget here is smaller
 * than that. The correlation is over a window of the capture against the input
 * file, normalised so the peak is a similarity rather than an energy, and the
 * lag it reports is in FRAMES.
 *
 *   filename     the capture dump (dump-playback-capture wrote it)
 *   inputFile    the WAV that was played into the input
 *   channel      which channel of the capture (default 0)
 *   startFrame   where in the capture to take the window (default 24000)
 *   frameCount   how long a window (default 24000 = 0.5 s at 48 kHz)
 *   maxFrames    the bound the measured lag must not exceed
 *   searchFrames how far to search (default 24000)
 *   minCorrelation  the peak must beat this, or the two are not the same
 *                   signal at all and a "lag" would be noise (default 0.5)
 */
class SAssertMonitorLatencyAction : public SAction
{
public:
    SAssertMonitorLatencyAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-monitor-latency" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString filename_;
    QString inputFile_;
    int     channel_      = 0;
    qint64  startFrame_   = 24000;
    qint64  frameCount_   = 24000;
    qint64  maxFrames_    = 8192;
    qint64  searchFrames_ = 24000;
    double  minCorrelation_ = 0.5;
    // QBX-320: a SECOND window in the same capture, and a bound on how far
    // the lag at `startFrame` may differ from the lag there. A drift is a
    // property of the run, not of the box: the absolute lag carries the
    // device-start offset (a wall-clock quantity), the difference does not.
    qint64  refStartFrame_  = -1;    // < 0 == no reference window
    qint64  maxDriftFrames_ = -1;    // < 0 == not checked
};

/**
 * `assert-frozen-lane` - what the frozen lane's CLOCK went through (QBX-320).
 *
 * Reads the speaker's and the pump's cumulative counters: frames the
 * transport clock lost to short frozen pulls (`stallFrames`), frames a
 * Closure-suppressed short pull advanced instead (`discardedMissFrames`),
 * re-roots below the master published with the playhead's page current or not
 * (`warmReroots` / `coldReroots`), and live-input frames the pump dropped to
 * resync after a stall (`resyncFrames`), and - QBX-323 - the pump's own
 * catch-ups (`catchUps`) and the input frames it dropped to repay the positions
 * they skipped (`catchUpResyncFrames`), and the frames skipped by catch-ups
 * that ended an `inject-pump-late` (`forcedLateCatchUpFrames`, the seam's own
 * witness), and - QBX-325 - the re-root handoffs the pull adopted
 * (`rerootHandoffs`, AudioEngine::rerootHandoffsAdopted: the first block after
 * a warm re-root held the warmed page instead of looking it up). Every bound
 * is unchecked unless given;
 * min* and max* are separate claims, and the values are printed either way.
 */
class SAssertFrozenLaneAction : public SAction
{
public:
    SAssertFrozenLaneAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-frozen-lane" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    qint64 minStall_ = -1, maxStall_ = -1;
    qint64 minDiscarded_ = -1, maxDiscarded_ = -1;
    qint64 minWarm_ = -1, maxCold_ = -1;
    qint64 minResync_ = -1, maxResync_ = -1;
    qint64 minCatchUps_ = -1;
    qint64 minCatchUpResync_ = -1, maxCatchUpResync_ = -1;
    qint64 minForcedLate_ = -1;
    qint64 minHandoffs_ = -1;   // QBX-325
    qint64 minSuperseded_ = -1; // QBX-336
    qint64 maxInputDiscardExcess_ = -1; // QBX-401
    // QBX-443 (shell inv. 102): the pump's early chases and chase misses.
    qint64 minEarlyChases_ = -1;
    qint64 minChaseMisses_ = -1, maxChaseMisses_ = -1;
    qint64 maxChaseMissFrames_ = -1;
    // QBX-453: excused catch-ups, and the pump's repositions bounded.
    qint64 minExcusedCatchUps_ = -1;
    qint64 minJoins_ = -1, maxJoinLate_ = -1;   // QBX-460
    qint64 minRechases_ = -1, maxRechaseGapFrames_ = -1;   // QBX-482
    qint64 minTailDeferrals_ = -1;   // QBX-486
    qint64 maxJoinCancels_ = -1, minJoinGrows_ = -1;   // QBX-490
    qint64 minJoinArrivalMoves_ = -1, minJoinNewChildren_ = -1;   // QBX-492
    qint64 minAlignGrows_ = -1, maxAlignHoles_ = -1;               // QBX-493
    qint64 minJoinHandIns_ = -1, minJoinTakeOvers_ = -1, maxJoinClaimLagSteps_ = -1;   // QBX-501
    qint64 maxPumpRepositions_ = -1;
    qint64 minPreRollTracks_   = -1;   // QBX-442
};

/**
 * `set-live-tail-cap` - TEST SEAM (QBX-454): every hand-back tail built from
 * now on caps its pre-rendered buffer at `frames` (twLiveTail::setCapForTest)
 * instead of the 4 s tail cap; `frames="0"` restores it. A buffer shorter than
 * the re-summed page's latency forces the end-of-buffer fade (the departing
 * track goes out under a fade, then is silent until its page) - the run-out
 * the fallback exists for. Process-wide; restored at exit when
 * `restoreAtExit="1"`.
 */
class SSetLiveTailCapAction : public SAction
{
public:
    SSetLiveTailCapAction() = default;
    QString name() const override
    { return QStringLiteral( "set-live-tail-cap" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    qint64 frames_ = 0;
};

/**
 * `set-live-tail-pace` - TEST SEAM (QBX-481): the pump's tail worker renders a
 * hand-back tail no faster than `speed` x realtime (twLiveTail::
 * setPaceForTest; `speed="0"` = off, the worker's own speed), as it would for
 * a heavy departing instrument - so the pre-render stage lasts long enough
 * for a seek or a loop wrap to land inside it. Process-wide.
 */
class SSetLiveTailPaceAction : public SAction
{
public:
    SSetLiveTailPaceAction() = default;
    QString name() const override
    { return QStringLiteral( "set-live-tail-pace" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    double speed_ = 0.0;
};

/**
 * `wait-live-handback` - TEST SEAM (QBX-485): waits (pumping events, so the
 * monitor's poll runs) until the disarm tail in flight has been CLAIMED - its
 * departing members handed back to the freeze path - or, `stage="prerender"`,
 * is back in its pre-render (taken back), or `stage="none"`, is over. Fails
 * after `timeoutMs` (default 5000). For a seek that must land AFTER the claim,
 * deterministically: a cheap tail is claimed ~10 ms after the disarm.
 */
class SWaitLiveHandbackAction : public SAction
{
public:
    SWaitLiveHandbackAction() = default;
    QString name() const override
    { return QStringLiteral( "wait-live-handback" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int stage_     = 2;
    int timeoutMs_ = 5000;
};

/**
 * `inject-late-pages` - TEST SEAM (QBX-527): every graph page the freeze path
 * starts rendering in the next `ms` milliseconds lands only at that window's
 * end (CaptureRevalidator::delayPagesForTest; no lock held while it waits).
 * `ms="0"` clears it.
 */
class SInjectLatePagesAction : public SAction
{
public:
    SInjectLatePagesAction() = default;
    QString name() const override
    { return QStringLiteral( "inject-late-pages" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int ms_ = 0;
};

/**
 * `inject-slow-chase` - TEST SEAM (QBX-443): the next `count` live chases of
 * a live-owned instrument on the pump thread each sleep `ms` first
 * (twPluginSlotProcessor::delayLiveChasesForTest): a chase that slow on the
 * box, wall-clock. `ms="0"` (or count 0) clears it.
 */
class SInjectSlowChaseAction : public SAction
{
public:
    SInjectSlowChaseAction() = default;
    QString name() const override
    { return QStringLiteral( "inject-slow-chase" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int ms_    = 0;
    int count_ = 1;
};

/**
 * `inject-pump-late` - TEST SEAM (QBX-323): the live pump renders nothing
 * until the clock has passed its own position by `frames`, then carries on -
 * the state a descheduled pump wakes up in, forced without load
 * (LiveGraphPump::forceLateForTest).
 */
class SInjectPumpLateAction : public SAction
{
public:
    SInjectPumpLateAction() = default;
    QString name() const override
    { return QStringLiteral( "inject-pump-late" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    qint64 frames_ = 1024;
};

/**
 * `inject-seek-late` - TEST SEAM (QBX-545): the live pump is descheduled for
 * `ms` from the first wake that sees the next seek's ticket, so the RT makes
 * the jump first and the seek is plan 61 §3.7's case 1 (late, no seek run;
 * LiveGraphPump::deferNextSeekForTest).
 */
class SInjectSeekLateAction : public SAction
{
public:
    SInjectSeekLateAction() = default;
    QString name() const override
    { return QStringLiteral( "inject-seek-late" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int ms_ = 60;
};

/**
 * `inject-frozen-miss` - TEST SEAM (QBX-320): the next `blocks` callbacks in
 * which the frozen lane plays skip the pull, as a real miss leaves it. A stall
 * forced by something that is not a re-root.
 */
class SInjectFrozenMissAction : public SAction
{
public:
    SInjectFrozenMissAction() = default;
    QString name() const override
    { return QStringLiteral( "inject-frozen-miss" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int blocks_ = 1;
};

/**
 * `set-reroot-cache-hold` - TEST SEAM (QBX-325): at the next re-root below the
 * master a helper thread holds the new root's page-cache lock for `ms`
 * milliseconds from right before the publication, so every RT try-lock lookup
 * on that root misses for that long (twSpeaker::setRerootCacheHoldForTest).
 * `at` = "publish" (default) or "probe": from right after the warm-up, so the
 * warm/cold probe has to read through the lock too.
 */
class SSetRerootCacheHoldAction : public SAction
{
public:
    SSetRerootCacheHoldAction() = default;
    QString name() const override
    { return QStringLiteral( "set-reroot-cache-hold" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    int ms_ = 100;
    bool atProbe_ = false;
};

/**
 * `set-reroot-master-edit` - TEST SEAM (QBX-333): at the next re-root below
 * the master, the master lane is EDITED in the gap between the warm/cold probe
 * and the publication (twSpeaker::setRerootGapEditForTest). The edit is the
 * route a master insert's parameter, its bypass and the master fader all take,
 * STrack::invalidateRenderPath() on the master lane, so what the re-root's
 * handed pages go through is the product's own invalidation and not a bump
 * the seam picks. Naturally the edit lands there only when the plan-flip tick
 * falls between an insert on the master and the next edit on it, and the
 * first audio block after the re-root comes late.
 *
 * `expect` = "fired" arms nothing and instead FAILS unless an armed edit has
 * run: the witness that the seam reached the gap, so a re-root that never
 * happened (or a seam that no longer fires) cannot pass a case vacuously.
 */
class SSetRerootMasterEditAction : public SAction
{
public:
    SSetRerootMasterEditAction() = default;
    QString name() const override
    { return QStringLiteral( "set-reroot-master-edit" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    bool expectFired_ = false;
};

/**
 * `set-arm-interleave` - TEST SEAM (QBX-451): the window in which a freeze
 * worker reaches a processor the NEXT arm takes, forced on every run
 * (SLiveMonitor::setArmInterleaveForTest). The revalidator is paused, the
 * track at `trackPath` is staled over the page at `position` and the ROOT
 * page there is demanded - before the arm (`mode="dependent"`: its drain
 * releases the root's node) or right after the arm's drain (`mode="replan"`);
 * the revalidator resumes right after the arm took its processors, and the
 * arm waits for the demand. `expect="fired"` arms nothing and FAILS unless an
 * armed interleave has fired and its demand completed since the last expect
 * - the witness that the window was really reached - and disarms one left
 * armed (resuming the revalidator).
 * QBX-477 `mode="retry"`: no pause; the root page is demanded at once and
 * the node consuming the track is held after its first render, before
 * verify-at-publish, until the arm owns its processors (the action fails if
 * no such node is held within 2 s).
 */
class SSetArmInterleaveAction : public SAction
{
public:
    SSetArmInterleaveAction() = default;
    QString name() const override
    { return QStringLiteral( "set-arm-interleave" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QList<int> trackPath_;
    qint64 position_ = 393216;
    int mode_ = 0;   // SLiveMonitor::ArmInterleaveMode
    bool expectFired_ = false;
};

/**
 * `set-reroot-stale` - TEST SEAM (QBX-320): the next re-root below the master
 * finds the new root's pages stale (one content-epoch bump before the
 * warm-up), so the warm-up is exercised on every run.
 */
class SSetRerootStaleAction : public SAction
{
public:
    SSetRerootStaleAction() = default;
    QString name() const override
    { return QStringLiteral( "set-reroot-stale" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    bool stale_ = true;
};

/**
 * `set-readahead-hold` - TEST SEAM (QBX-336). `hold="1"` parks the running
 * engine's readahead right after its next pass took its copy of the frozen
 * root, and returns once it is parked (refused if it does not park within
 * 2 s). `hold="0"` releases it: the pass goes on with the root it copied, even
 * if a re-root was published meanwhile (refused if nothing was parked). This
 * is the window in which a readahead descheduled between its root copy and its
 * demand demands the OLD root after the Closure flip (playback CONTRACT, "The
 * frozen lane RE-ROOTS", property 10).
 */
class SSetReadaheadHoldAction : public SAction
{
public:
    SSetReadaheadHoldAction() = default;
    QString name() const override
    { return QStringLiteral( "set-readahead-hold" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    bool hold_ = true;
};

/**
 * `assert-audio-continuity` - the signal never stops and never jumps.
 *
 * Two independent measurements over one pass, because a handover can fail in
 * two different ways and neither subsumes the other:
 *
 *   maxGapFrames  the longest RUN of frames below `silenceLevel`. A live lane
 *                 handing back to the frozen sum drops out for exactly this
 *                 many frames when the epoch gate is wrong.
 *   maxStep       the largest |x[n] - x[n-1]|. A discontinuity that is not a
 *                 silence - two sources summed for a block, or a block served
 *                 twice - shows up here and nowhere else.
 *   maxResidual   (with `frequency`, Hz; QBX-439) the largest SINE-PREDICTOR
 *                 residual |x[n] - 2cos(w)x[n-1] + x[n-2]|, w = 2 pi f / rate.
 *                 A steady sine of that frequency predicts itself exactly (the
 *                 float floor is ~6e-5 at 0.16), so a PHASE step, a level step
 *                 or a doubled block shows up at the frame it happens, however
 *                 small - which an 8000-frame energy window and maxStep (one
 *                 sample of a sine already moves by A*w) cannot see. A linear
 *                 crossfade of N frames between two sines of that frequency
 *                 stays near 2*|a - b|/N: the bound tells a ramp from a step.
 *   chaseMissGaps (QBX-443, shell inv. 102) "1": a silent run longer than
 *                 maxGapFrames is tolerated only as a COUNTED chase miss of
 *                 the live pump - there may be at most chaseMisses() such
 *                 runs, together at most chaseMissFrames() long plus
 *                 maxGapFrames each. A hole the pump did not count fails as
 *                 before; one it did is the accepted bound, and the case
 *                 bounds the counter itself (assert-frozen-lane).
 */
class SAssertAudioContinuityAction : public SAction
{
public:
    SAssertAudioContinuityAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-audio-continuity" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString filename_;
    int     channel_       = 0;
    qint64  startFrame_    = 0;
    qint64  frameCount_    = -1;
    qint64  maxGapFrames_  = -1;     // < 0 == not checked
    double  maxStep_       = -1.0;   // < 0 == not checked
    double  silenceLevel_  = 0.001;
    double  frequency_     = 0.0;    // Hz; > 0 with maxResidual (QBX-439)
    double  maxResidual_   = -1.0;   // < 0 == not checked
    bool    chaseMissGaps_ = false;  // QBX-443
    // QBX-522: THE ENVELOPE FIT (with `frequency`): the sine's amplitude,
    // least-squares, over consecutive windows of this many frames.
    qint64  envelopeWindow_ = 0;     // 0 == not checked
    double  minEnvelope_    = -1.0;  // < 0 == not checked
    double  maxEnvelope_    = -1.0;  // < 0 == not checked
};

/**
 * `assert-render-policy` - nobody rendered where they were not allowed to.
 *
 * `liveThreadRefusals` counts freezes reached from the PUMP thread (which is
 * `RenderPolicy::Never`); `liveOwnedRefusals` counts freeze-path renders that
 * arrived at a live-owned processor. Both are MAXIMA and both default to 0.
 *
 * A non-zero bound is legal and is sometimes the honest answer - the disarm
 * hand-back deliberately overlaps ownership for a bounded window so the ring
 * can cover the gap (design D2's epoch gate) - but it must be spelled out in
 * the case that wants it, never defaulted.
 */
class SAssertRenderPolicyAction : public SAction
{
public:
    SAssertRenderPolicyAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-render-policy" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    qint64 maxLiveThreadRefusals_ = 0;
    qint64 maxLiveOwnedRefusals_  = 0;
    // A MINIMUM, for the one case that asserts the guard FIRED (proposal 21 L2
    // AC4). "At most 0" and "at least 1" are different claims and a case that
    // wants the second must say so; defaulting to 0 keeps every existing case
    // meaning exactly what it meant.
    qint64 minLiveOwnedRefusals_  = 0;
    // The dataflow scheduler's verify-at-publish counters, project-cumulative
    // (CaptureRevalidator::graphStats()). -1 = not checked, so every existing
    // case means what it meant. fix/stateful-insert-retry: a retry re-renders a
    // page, which resets a stateful plugin; a miss is a planner bug.
    qint64 maxNodeRetries_ = -1;
    qint64 maxMissPages_   = -1;
    // Proposal 55 M4 (T7, AC4.6): expandNode_'s depth guard. maxDepthDrops is
    // a MAXIMUM on the dependencies the guard refused (a dep it refuses is a
    // page nothing planned); minPlanDepth a MINIMUM on the deepest expansion
    // reached, the witness that the case is as deep as it claims. -1 = not
    // checked.
    qint64 maxDepthDrops_  = -1;
    qint64 minPlanDepth_   = -1;
    // QBX-454: the hand-back's reader (-1 = not asked).
    qint64 maxLiveReleasedRenders_ = -1;
    qint64 minTailPlayedFrames_    = -1;
    qint64 maxTailRunOuts_         = -1;
    qint64 minTailRunOuts_         = -1;
};

/**
 * `assert-input-meter` - the PRE-FX input meter of an armed track.
 *
 * It reads the peak the live source itself recorded of what it pulled out of
 * the device ring, which is the pre-FX tap design D9 names. Deliberately not a
 * `twLevelProbe` read: there is no frozen page for a live input, and the whole
 * point of the input meter is to show signal BEFORE the chain does anything
 * to it.
 */
class SAssertInputMeterAction : public SAction
{
public:
    SAssertInputMeterAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-input-meter" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QList<int> trackPath_;
    double     minPeak_ = -1.0;
    double     maxPeak_ = -1.0;
    QString    contains_;
};

/**
 * `assert-live-plan` - the PUBLISHED live plan's membership (QBX-307).
 *
 * Reads SLiveMonitor::describePlan(), i.e. the plan the pump is rendering,
 * not one recomputed for the question: a plan that was not rebuilt after an
 * edit reads stale here, which a `<render>` (it recomputes) cannot see.
 *
 *   contains   substring the description must hold (default: not checked)
 *   absent     substring it must NOT hold (default: not checked)
 *
 * The whole description is printed either way.
 */
class SAssertLivePlanAction : public SAction
{
public:
    SAssertLivePlanAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-live-plan" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
};

/**
 * `assert-audio-onset` - WHERE a sound starts, in frames, and how long after
 * the note that asked for it (proposal 21 L2).
 *
 * It scans a capture dump forward for the first frame whose short-window RMS
 * crosses `threshold` and REPORTS that frame - the number is printed whether
 * the bounds pass or fail, because "the live instrument sounded 6 143 frames
 * after the key" is the measurement the acceptance criterion asks to be
 * recorded, not a boolean.
 *
 *   filename     the capture dump (dump-playback-capture wrote it)
 *   channel      default 0
 *   startFrame   where to start looking (default 0)
 *   threshold    the RMS a window must beat to count as sound (default 0.02,
 *                which is ~34 dB above one 16-bit lsb: well clear of dither and
 *                far below anything a case deliberately plays)
 *   window       the RMS window, in frames (default 64 - about 1.3 ms, short
 *                enough to place an onset inside one device block)
 *   minFrame / maxFrame   bounds on the onset, both optional (< 0 = unbounded)
 *
 *   afterMidiIn="1"  measure the onset RELATIVE to the last `midi-in-event` /
 *                    `midi-in-replay` injection: the injection's host time is
 *                    mapped to a capture frame through
 *                    `CaptureBackend::frameAtHostTime` - the AUDIO backend's
 *                    own block log, which shares no code with the live lane -
 *                    and `minFrame`/`maxFrame` then bound the DIFFERENCE. This
 *                    is the same independent-measurement arrangement
 *                    `assert-midi-out` uses and requires the capture audio
 *                    backend and `SMARAGD_CAPTURE_SPEED=1`.
 *   afterInputFrame  (proposal 60 M10) the same for a MONITORED AUDIO input:
 *                    input frame F (counted from the input device's start) was
 *                    recorded at the device's frame-0 host time + F / rate
 *                    (the FILE backend's pacing anchor, AudioInput::
 *                    streamStartHostNs()); that host time is mapped to a
 *                    capture frame through the same block log, the scan
 *                    starts there (or at `startFrame`, the later), and the
 *                    bounds apply to the difference: how late the input is
 *                    HEARD. Needs the file input backend. Exclusive with
 *                    afterMidiIn and refChannel.
 */
class SAssertAudioOnsetAction : public SAction
{
public:
    SAssertAudioOnsetAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-audio-onset" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString filename_;
    int     channel_    = 0;
    qint64  startFrame_ = 0;
    double  threshold_  = 0.02;
    qint64  window_     = 64;
    qint64  minFrame_   = -1;
    qint64  maxFrame_   = -1;
    bool    afterMidiIn_ = false;
    // QBX-386: scan from the last injection's capture frame instead of
    // `startFrame` (the later of the two), so a capture that already holds an
    // earlier note measures the note just played. Needs afterMidiIn.
    bool    fromMidiIn_  = false;
    int     refChannel_  = -1;   // >= 0: bound onset(channel) - onset(refChannel)
    qint64  afterInputFrame_ = -1;   // proposal 60 M10, see above
};

/**
 * `assert-metronome-clicks` - WHERE EVERY click is, not just the first
 * (proposal 21 L5).
 *
 * `assert-audio-onset` answers "when did sound start", which is the right
 * question for one note. A metronome is a GRID, and the claim worth gating is
 * "N clicks, on the beat, with silence between them, the first one louder" -
 * four properties of a sequence that no single-onset verb can express.
 *
 * The grid is anchored on the FIRST detected onset, deliberately. Capture frame
 * 0 is the DEVICE start, and how many blocks of silence the ring took to fill
 * before the first entry was summed is a wall-clock quantity of the box; the
 * SPACING is not, and it is what the tempo map determines. `firstFrame` /
 * `firstTolerance` bound the anchor as well when a case can predict it.
 *
 *   filename        the capture dump (dump-playback-capture wrote it)
 *   channel         default 0
 *   startFrame      where to start looking (default 0)
 *   threshold       the RMS a window must beat to count as a click (0.05)
 *   window          the RMS window in frames (64, ~1.3 ms)
 *   minGapFrames    dead time after an onset, so ONE click is ONE event
 *                   (default 4800 = 100 ms; a beat is 24000 at 120 BPM)
 *   count           how many clicks there must be, EXACTLY. 0 is a legal and
 *                   useful value: "the metronome is off"
 *   minCount / maxCount   bounds instead of an exact count. A run bounded by a
 *                   WALL-CLOCK `wait-ms` produces a click count that depends on
 *                   the box, so only a COUNT-IN (whose click range is closed by
 *                   position) can claim an exact one
 *   intervalFrames  the expected spacing; 0 = do not check it
 *   toleranceFrames the band around the ideal grid (default 1024, one device
 *                   block - the house bound for a live lane)
 *   accentEvery     bar length in beats (4 = 4/4). With `accentRatio`, the
 *                   quietest accented click must be at least `accentRatio`
 *                   times the loudest ordinary one. THE PHASE IS SEARCHED, not
 *                   assumed: capture frame 0 is the DEVICE start, so which beat
 *                   of the bar the first summed entry carries is a property of
 *                   the box. The verb reports the phase it found.
 *                   THE FIRST ONSET IS EXCLUDED from the level comparison: the
 *                   RT applies a 2-3 ms crossfade when the live lane comes up
 *                   (proposal 21 L1a / design D2), and a click whose attack is
 *                   inside that ramp is attenuated BY CONSTRUCTION - measured
 *                   at 0.2109 against a full 0.4720. Its POSITION is still the
 *                   grid anchor; only its level is not a claim
 *   accentRatio     the ratio above. 0 = do not check
 *   silenceMaxRms   the RMS of the middle of each gap must be BELOW this.
 *                   0 = do not check
 *   firstFrame / firstTolerance  bound the first onset absolutely (-1 = no)
 *   seamIntervals   QBX-428: a comma list of the intervals a change of the
 *                   live backing delay D must leave, IN ORDER. With it the
 *                   grid is checked interval by interval instead of anchored:
 *                   every interval from onset 1 on is `intervalFrames` or the
 *                   next seam (both +- toleranceFrames), and every seam must
 *                   be met. A doubled click (an interval of |dD|) or a dropped
 *                   one (a beat too long) is neither.
 */
class SAssertMetronomeClicksAction : public SAction
{
public:
    SAssertMetronomeClicksAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-metronome-clicks" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString filename_;
    int     channel_        = 0;
    qint64  startFrame_     = 0;
    double  threshold_      = 0.05;
    qint64  window_         = 64;
    qint64  minGapFrames_   = 4800;
    int     count_          = -1;
    int     minCount_       = -1;
    int     maxCount_       = -1;
    int     accentEvery_    = 0;
    qint64  intervalFrames_ = 0;
    qint64  tolerance_      = 1024;
    double  accentRatio_    = 0.0;
    double  silenceMaxRms_  = 0.0;
    qint64  firstFrame_     = -1;
    qint64  firstTolerance_ = -1;
    QList<qint64> seams_;
};

/**
 * `set-input-late-block` - TEST SEAM (QBX-529): in the NEXT file-input session
 * to start (an arm, or a re-arm that re-opens the input), deliver block
 * `block` (0 = the first) `ms` milliseconds late; the blocks after it keep
 * their schedule. One shot. Just under one block period (20 ms of 21.3 ms at
 * 1024 frames / 48 kHz) the late block overlaps a pull of the live pump at
 * 94 % of phases, where a live pull without a standing margin renders exactly
 * one block of silence. Past one period it holds back the next block too. `assert-input-meter contains=" inLate=1"` proves the
 * seam fired.
 */
class SSetInputLateBlockAction : public SAction
{
public:
    SSetInputLateBlockAction() = default;
    QString name() const override
    { return QStringLiteral( "set-input-late-block" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    qint64 block_ = 8;
    double ms_    = 30.0;
};

/**
 * `assert-audio-holes` (QBX-529): count the HOLES in a capture - silent runs
 * (every sample of `channel` below `threshold` in magnitude) at least
 * `minFrames` and at most `maxFrames` long, strictly inside the sounding span
 * (from the first sample above the threshold to the last). Leading and
 * trailing silence are not holes, and a run longer than `maxFrames` is a
 * deliberate silence (a track removed), not a dropped block. Passes when the
 * count is within [minHoles, maxHoles]; every hole is logged with its frame
 * and length. An energy band cannot tell "one block lost" from a level change
 * and sees a hole only when it lands inside its window; this sees it anywhere.
 *
 *   filename    the WAV (resolved like assert-audio-energy's)
 *   channel     default 0
 *   startFrame  default 0;  frameCount default -1 (to the end)
 *   threshold   default 0.0001
 *   minFrames   default 256;  maxFrames default 4096
 *   minHoles    default 0;    maxHoles default 0
 */
class SAssertAudioHolesAction : public SAction
{
public:
    SAssertAudioHolesAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-audio-holes" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString filename_;
    int     channel_    = 0;
    qint64  startFrame_ = 0;
    qint64  frameCount_ = -1;
    double  threshold_  = 1e-4;
    qint64  minFrames_  = 256;
    qint64  maxFrames_  = 4096;
    int     minHoles_   = 0;
    int     maxHoles_   = 0;
};

#endif // _SLIVETESTACTIONS_H_
