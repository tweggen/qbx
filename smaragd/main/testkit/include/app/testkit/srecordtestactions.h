#ifndef _SRECORDTESTACTIONS_H_
#define _SRECORDTESTACTIONS_H_

#include <QList>
#include <QString>

#include "app/actions/saction.h"

/**
 * The AUDIO RECORDING verbs (proposal 21 L3b).
 *
 * `record-start` / `record-stop` are TRANSPORT-level and ABSOLUTE — start
 * begins a take on every armed track, stop ends it and commits the placement
 * as one undo step. They are test-only in the sense every transport verb is:
 * not undoable, and they drive the same `SApplication` entry points the record
 * button does, so a script exercises the production path rather than a copy of
 * it.
 *
 *   <record-start/>
 *   <record-stop/>
 *
 * `assert-recorded-clip` is the placement gate.
 *
 *   <assert-recorded-clip trackPath="0"
 *                         clips="1" takes="-1" minTakes="-1" minPasses="-1"
 *                         startFrame="-1" startTolerance="1024"
 *                         durationFrames="-1" durationTolerance="4096"
 *                         inputLatencyFrames="-1" outputLatencyFrames="-1"
 *                         backingDelayFrames="-1"
 *                         userOffsetFrames="-999999"
 *                         compensationFrames="-999999"
 *                         trimmedFrames="-1" passes="-1"
 *                         growing="false" previewNonEmpty="false"
 *                         sourceAtStartFrame="-1" sourceTolerance="4096"
 *                         sourceMatchesMapping="false"
 *                         minDurationFrames="-1" maxDurationFrames="-1"
 *                         inputDevice=""/>
 *
 * Every numeric expectation is opt-in (the sentinel means "unchecked"), so one
 * verb serves the mid-take assertions and the post-take ones.
 *
 * `minTakes` / `minPasses` exist because HOW MANY loop passes a take produces
 * is a WALL-CLOCK quantity: it is the captured material divided by the loop
 * length, and captured material shrinks when the box is loaded enough to cost
 * ring overruns. An exact count is therefore a load-sensitive assertion, and a
 * gate that fails under `-j4` contention is not a gate. What is NOT
 * load-sensitive, and is asserted unconditionally whenever more than one pass
 * was committed, is that the number of TAKES equals the number of PASSES on a
 * single column: that is the whole claim of loop recording ("one take per
 * pass"), and it holds however many passes there happened to be.
 *
 * WHAT IS AND IS NOT A CLOSED FORM HERE, because it decides what the gates can
 * claim. `P0` — the project frame capture frame 0 maps to — depends on when the
 * capture thread and the render callback actually ran, so it is NOT
 * predictable and no case asserts it. What IS exact, in integers, is the
 * COMPENSATION: `startFrame - P0 - trimmed`, which the conversion defines as
 * `-inputLatency - outputLatency - backingDelay + userOffset` (the backing
 * delay D is proposal 60 M11's term: the live lane's, read with the anchor,
 * 0 under constrain or with no live lane; `backingDelayFrames` asserts it). A case that sets the reported
 * input latency (`SMARAGD_AUDIO_INPUT_LATENCY_FRAMES`) and knows the capture
 * backend's output latency can predict that number to the frame, and the verb
 * ALSO checks the identity internally — so a recorder whose stored terms and
 * actual placement disagree fails even when the expected value is not given.
 *
 * `inputDevice` is the one term that is NOT arithmetic, and it exists because
 * a wrong answer here is invisible. `userOffsetFrames` comes from
 * `SSettings::recordingOffsetMs(<the recorder's resolved input device>)`, and
 * a lookup that misses returns 0.0 -- the same value an uncalibrated device
 * legitimately has. So a case that writes `audio/recordingOffsetMs/<dev>` and
 * then asserts a NON-zero offset is really asserting two things at once, and
 * only one of them used to be checked: that the term is applied, and that it
 * was read under the key the case wrote. Name the device and both are gated.
 *
 * `sourceAtStartFrame` is the physical claim, and it is about FAITHFULNESS
 * rather than about latency: it decodes the position-encoded fixture at the
 * placed clip's first content frame and compares it to the number of capture
 * frames the mapping says were trimmed. They agree only if every frame the
 * file produced reached the pages in order, with none lost or duplicated
 * between the device ring, the bridge, the growing source and the placement.
 *
 * `sourceMatchesMapping="true"` is the same claim made RELATIVE (QBX-523): the
 * source at the clip start, measured to a few frames at a code edge, equals
 * the capture frame the recorder's own mapping places there (clip start -
 * placementFrame(0)). Use it where the absolute value depends on how long
 * after the capture the transport started (a take that starts the transport).
 * One anchored pass on a master lane only.
 */
class SRecordStartAction : public SAction {
public:
    SRecordStartAction() = default;
    QString name() const override { return QStringLiteral( "record-start" ); }
    QStringList knownAttributes() const override { return {}; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
};

class SRecordStopAction : public SAction {
public:
    SRecordStopAction() = default;
    QString name() const override { return QStringLiteral( "record-stop" ); }
    QStringList knownAttributes() const override { return {}; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
};

class SAssertRecordedClipAction : public SAction {
public:
    SAssertRecordedClipAction() = default;
    QString name() const override
    { return QStringLiteral( "assert-recorded-clip" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    static constexpr qint64 kUnset  = -1;
    static constexpr qint64 kUnsetS = -999999;   // for signed expectations

    QList<int> trackPath_;
    qint64 clips_             = kUnset;
    qint64 takes_             = kUnset;
    qint64 minTakes_          = kUnset;
    qint64 minPasses_         = kUnset;
    qint64 startFrame_        = kUnset;
    qint64 startTolerance_    = 1024;
    qint64 durationFrames_    = kUnset;
    qint64 durationTolerance_ = 4096;
    qint64 minDurationFrames_ = kUnset;
    // fix/loop-behaviour (issue g): the UPPER bound, checked with tolerance 0
    // (never a "roughly" claim) — this is what makes "the growing clip never
    // overshoots the cycle region" assertable mid-take, which minDurationFrames_
    // alone cannot: a floor says "it grew enough", not "it stayed inside".
    qint64 maxDurationFrames_ = kUnset;
    qint64 inputLatency_      = kUnset;
    qint64 outputLatency_     = kUnset;
    qint64 backingDelay_      = kUnset;   // proposal 60 M11
    qint64 userOffset_        = kUnsetS;
    qint64 compensation_      = kUnsetS;
    qint64 trimmed_           = kUnset;
    qint64 passes_            = kUnset;
    // HOW MANY OF THE COLUMN'S TAKES DID NOT COME FROM A PASS (QBX-180). The
    // unasked "one take per pass" equality assumes they all did, which holds
    // only on a lane that was empty; under plan 53's mode A a pass over
    // existing material folds that material in as a take as well. Default 0,
    // so every case written before mode A means what it always meant.
    qint64 extraTakes_        = 0;
    bool   growing_           = false;
    bool   previewNonEmpty_   = false;
    qint64 sourceAtStart_     = kUnset;
    qint64 sourceTolerance_   = 4096;
    // QBX-523: the RELATIVE form of the faithfulness claim: the source at the
    // clip start equals clipStart - placementFrame(0), measured to a few
    // frames. See the class comment above SRecordStartAction.
    bool   sourceMatchesMapping_ = false;
    // Proposal 58: WHICH TAKE of a column `sourceAtStartFrame` decodes at
    // (-1 = the placement's own window, as before).
    int    take_              = -1;
    QString inputDevice_;
    // Substring of SAudioRecorder::describe() (plan 53 B6, QBX-164). The MIDI
    // sibling has had this since proposal 21 L4; the audio one did not, which
    // is why nothing could assert the recorder's own report of a pass.
    QString  contains_;                        // empty == unchecked
};

#endif // _SRECORDTESTACTIONS_H_
