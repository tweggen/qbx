#include "app/testkit/srecordtestactions.h"

#include <vector>

#include <QDebug>
#include <QDomElement>
#include <QFileInfo>

#include "app/actions/sactionregistry.h"
#include "app/model/sclipwindow.h"
#include "app/model/slink.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/splayheadmap.h"
#include "app/model/sproject.h"
#include "app/objects/cut/stakehelpers.h"
#include "app/objects/cut/stakestack.h"
#include "app/shell/sapplication.h"
#include "app/shell/saudiorecorder.h"
#include "app/shell/srecordrange.h"

#include "tw/analysis/audio_analysis.h"
#include "tw/core/twtypes.h"

using namespace strackpath;

// --- record-start -----------------------------------------------------------

SApplyResult SRecordStartAction::apply( SProject * )
{
    if( !SApplication::app().startRecording() ) {
        SAudioRecorder *r = SApplication::app().audioRecorder();
        qWarning() << "record-start: refused —"
                   << ( r ? r->errorMessage() : QStringLiteral( "no recorder" ) );
        return { false, nullptr };
    }
    return { true, nullptr };   // transport, not undoable
}

void SRecordStartAction::writeXml( QDomElement & ) const {}
bool SRecordStartAction::readXml( const QDomElement &, int ) { return true; }

// --- record-stop ------------------------------------------------------------

SApplyResult SRecordStopAction::apply( SProject * )
{
    // A PREAMBLE IN FLIGHT COUNTS AS RECORDING FOR THIS VERB (QBX-213).
    // `SApplication::stopRecording()` has honoured a stop during a count-in
    // or a pre-roll since proposal 21 L5 - it CANCELS the preamble, because
    // nothing has been recorded yet - but this guard asks
    // `isRecordingActive()`, which is deliberately false while the click
    // runs. So the cancel path was unreachable from a script and had never
    // been gated by anything, which is how it came to be noticed: QBX-213
    // gives the preamble a buffer to collect MIDI into, and the branch that
    // DROPS that buffer on a cancel needed a case.
    if( !SApplication::app().isRecordingActive()
        && !SApplication::app().recordPreambleActive() ) {
        qWarning() << "record-stop: not recording";
        return { false, nullptr };
    }
    SApplication::app().stopRecording();
    return { true, nullptr };
}

void SRecordStopAction::writeXml( QDomElement & ) const {}
bool SRecordStopAction::readXml( const QDomElement &, int ) { return true; }

// --- assert-recorded-clip ---------------------------------------------------

namespace {

// How far the position-coded source at WAV frame `srcOff` is from `srcOff`
// itself: shift = wavFrame - sourceFrame, to a few frames.
//
// A decode window of kBlock frames reports the source block holding the
// MAJORITY of it, so one decode resolves only whole blocks and a window that
// straddles an edge is a coin flip on wall-clock timing (QBX-523: a fixed
// expectation decoded at srcOffset read 4096 "late" whenever the transport
// started 30.7 ms after the capture). Instead, find a block EDGE: the window
// at the first block-aligned WAV frame w >= srcOff decodes to some block B,
// and the window at w - kBlock to the block before it; the smallest start x
// in between whose window decodes to B is where B holds exactly half the
// window, x = B + shift - kBlock/2. Monotone in x, so a bisection finds it.
//
// Comparing w's decode to w alone would also be blind: it equals w for any
// |shift| < kBlock/2, so a lost or doubled 1024-frame capture block would pass
// a "+-512" that only meant +-2048.
struct SourceShift {
    bool    ok = false;
    qint64  shift = 0;
    qint64  blockStart = -1;
    qint64  edgeAt = -1;
    QString error;
};

SourceShift measureSourceShift( const QString &file, qint64 srcOff )
{
    constexpr qint64 kBlock = 4096;   // tw::poscode's block (audio_analysis.h)
    SourceShift r;
    const std::string path = file.toStdString();
    auto blockAt = [&]( qint64 x, bool *silent ) -> qint64 {
        std::string err;
        const audio::PositionDecode d =
            audio::decodePositionAt( path, (std::uint64_t) x, kBlock, 0, err );
        *silent = d.silent || d.sourceFrame < 0 || !err.empty();
        return (qint64) d.sourceFrame;
    };
    const qint64 w = ( ( srcOff + kBlock - 1 ) / kBlock ) * kBlock;
    qint64 lo = w - kBlock, hi = w;
    if( lo < 0 ) {
        r.error = QStringLiteral( "the clip starts too close to the file start "
                                  "to find a block edge before it" );
        return r;
    }
    bool silent = false;
    const qint64 B = blockAt( hi, &silent );
    if( silent ) { r.error = QStringLiteral( "no position code at the aligned frame" ); return r; }
    if( blockAt( lo, &silent ) == B || silent ) {
        r.error = QStringLiteral( "no block edge within one block before the "
                                  "aligned frame" );
        return r;
    }
    while( hi - lo > 1 ) {              // invariant: lo decodes != B, hi == B
        const qint64 mid = lo + ( hi - lo ) / 2;
        if( blockAt( mid, &silent ) == B && !silent ) hi = mid; else lo = mid;
    }
    r.ok         = true;
    r.blockStart = B;
    r.edgeAt     = hi;
    r.shift      = hi + kBlock / 2 - B;
    return r;
}

}  // namespace

QStringList SAssertRecordedClipAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ),        QStringLiteral( "clips" ),
             QStringLiteral( "takes" ),            QStringLiteral( "minTakes" ),
             QStringLiteral( "minPasses" ),        QStringLiteral( "startFrame" ),
             QStringLiteral( "startTolerance" ),   QStringLiteral( "durationFrames" ),
             QStringLiteral( "durationTolerance" ),QStringLiteral( "minDurationFrames" ),
             QStringLiteral( "maxDurationFrames" ),
             QStringLiteral( "inputLatencyFrames" ),
             QStringLiteral( "outputLatencyFrames" ),
             QStringLiteral( "backingDelayFrames" ),
             QStringLiteral( "userOffsetFrames" ), QStringLiteral( "compensationFrames" ),
             QStringLiteral( "trimmedFrames" ),    QStringLiteral( "passes" ),
             QStringLiteral( "extraTakes" ),
             QStringLiteral( "growing" ),          QStringLiteral( "previewNonEmpty" ),
             QStringLiteral( "sourceAtStartFrame" ),
             QStringLiteral( "sourceTolerance" ),
             QStringLiteral( "sourceMatchesMapping" ),
             QStringLiteral( "take" ),
             QStringLiteral( "inputDevice" ),
             QStringLiteral( "contains" ) };
}

SApplyResult SAssertRecordedClipAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    SObject *lane  = splacements::laneAt( mixer, trackPath_ );
    if( !lane ) {
        qWarning() << "assert-recorded-clip: no lane at" << qualifiedToString( pathRoot_, trackPath_ );
        return { false, nullptr };
    }

    // THE RECORDER'S OWN REPORT, CHECKED FIRST (plan 53 B6, QBX-164) -- and
    // first on purpose: `clips="0"` returns successfully a few lines below, so
    // a check placed after it would be skipped by exactly the cases that need
    // it. A lane that REFUSED the pass has no clip, and the only thing left to
    // assert about it is what the recorder reported.
    //
    // Same spelling and the same meaning as `assert-midi-recorded contains=`,
    // which has had it since proposal 21 L4. The audio verb not having one is
    // why `skipped=` / `unused=` would otherwise be unassertable.
    if( !contains_.isEmpty() ) {
        SAudioRecorder *r = SApplication::app().audioRecorder();
        const QString got = r ? r->describe() : QString();
        if( !got.contains( contains_ ) ) {
            qWarning() << "assert-recorded-clip: describe()" << got
                       << "does not contain" << contains_;
            return { false, nullptr };
        }
    }

    // Every non-container child with a duration is a clip on this lane.
    std::vector<SLink *> clips;
    for( int i = 0; i < lane->childCount(); ++i ) {
        SLink *lk = lane->childAt( i );
        if( !lk || lk->getSObject().isLane() ) continue;
        if( !lk->getSObject().hasDuration() ) continue;
        clips.push_back( lk );
    }

    if( clips_ != kUnset && (qint64) clips.size() != clips_ ) {
        qWarning() << "assert-recorded-clip: lane holds" << (int) clips.size()
                   << "clip(s), expected" << clips_;
        return { false, nullptr };
    }
    if( clips.empty() ) {
        if( clips_ == 0 ) return { true, nullptr };
        qWarning() << "assert-recorded-clip: no clip on the lane";
        return { false, nullptr };
    }

    SLink   *link = clips.front();
    SObject &obj  = link->getSObject();

    {
        STakeStack *stack = dynamic_cast<STakeStack *>( &obj );
        const qint64 n = stack ? stack->nTakes() : 1;
        if( takes_ != kUnset && n != takes_ ) {
            qWarning() << "assert-recorded-clip: column holds" << n
                       << "take(s), expected" << takes_;
            return { false, nullptr };
        }
        if( minTakes_ != kUnset && n < minTakes_ ) {
            qWarning() << "assert-recorded-clip: column holds" << n
                       << "take(s), expected at least" << minTakes_;
            return { false, nullptr };
        }
        // ONE TAKE PER PASS -- the whole claim of loop recording, and the half
        // of it that is NOT wall-clock-dependent. Asserted whenever more than
        // one pass was committed, without being asked.
        //
        // `extraTakes` IS WHAT MAKES THE CHECK SURVIVE MODE A (QBX-180). The
        // equality assumes every take on the column came from a pass, which
        // is true only on a lane that was EMPTY -- and under mode A a pass
        // over existing material folds that material in as a take too. The
        // alternative, relaxing the check to `n >= passes`, would give up the
        // very bug it was written for ("one time from the beginning plus the
        // tail" produced MORE takes than passes), so the case says how many
        // takes did not come from a pass instead and the equality stands.
        SAudioRecorder *r = SApplication::app().audioRecorder();
        if( r && !r->isActive() && r->lastPassCount() > 1
            && n != (qint64) r->lastPassCount() + extraTakes_ ) {
            qWarning() << "assert-recorded-clip: " << r->lastPassCount()
                       << "pass(es) committed and" << extraTakes_
                       << "take(s) declared not to come from one, but the"
                       << "column holds" << n
                       << "take(s) -- loop recording must be one take per pass";
            return { false, nullptr };
        }
    }

    if( growing_ && !obj.isLiveRecording() ) {
        qWarning() << "assert-recorded-clip: the clip is not a live recording";
        return { false, nullptr };
    }

    const qint64 at  = (qint64) link->getStartTime();
    const qint64 dur = (qint64) obj.getDurationBlocking();

    if( startFrame_ != kUnset && qAbs( at - startFrame_ ) > startTolerance_ ) {
        qWarning() << "assert-recorded-clip: clip starts at" << at
                   << "expected" << startFrame_ << "+-" << startTolerance_;
        return { false, nullptr };
    }
    if( durationFrames_ != kUnset
        && qAbs( dur - durationFrames_ ) > durationTolerance_ ) {
        qWarning() << "assert-recorded-clip: clip duration" << dur
                   << "expected" << durationFrames_ << "+-" << durationTolerance_;
        return { false, nullptr };
    }
    if( minDurationFrames_ != kUnset && dur < minDurationFrames_ ) {
        qWarning() << "assert-recorded-clip: clip duration" << dur
                   << "below the minimum" << minDurationFrames_;
        return { false, nullptr };
    }
    // fix/loop-behaviour (issue g): the UPPER bound, checked with NO
    // tolerance — the growing clip's window must never overshoot a hard
    // limit (a cycle region's own length), unlike durationFrames_ above,
    // which is a "roughly this long" claim about a wall-clock-paced take.
    if( maxDurationFrames_ != kUnset && dur > maxDurationFrames_ ) {
        qWarning() << "assert-recorded-clip: clip duration" << dur
                   << "above the maximum" << maxDurationFrames_;
        return { false, nullptr };
    }

    if( previewNonEmpty_ ) {
        // A WAVEFORM WHILE RECORDING. The probe array is what the arranger
        // draws, so a flat one means the growing clip is an empty box.
        const offset_t nProbes = 64;
        std::vector<preview_t> probes( (std::size_t) nProbes );
        for( auto &p : probes ) { p.min = 0; p.max = 0; }
        const int rc = obj.getPreview( probes.data(), 0,
                                       dur > 0 ? (length_t) dur : 1, nProbes );
        bool any = false;
        for( const preview_t &p : probes )
            if( p.min != 0 || p.max != 0 ) { any = true; break; }
        if( rc != 0 || !any ) {
            qWarning() << "assert-recorded-clip: preview is empty (rc" << rc
                       << ") over" << dur << "frames";
            return { false, nullptr };
        }
    }

    // ---- the placement conversion's own terms ------------------------------
    SAudioRecorder *rec = SApplication::app().audioRecorder();
    if( !rec
        && ( !inputDevice_.isEmpty()
             || inputLatency_ != kUnset || outputLatency_ != kUnset
             || backingDelay_ != kUnset
             || userOffset_ != kUnsetS || compensation_ != kUnsetS
             || trimmed_ != kUnset || passes_ != kUnset
             || sourceAtStart_ != kUnset || sourceMatchesMapping_ ) ) {
        qWarning() << "assert-recorded-clip: no recorder to read the placement from";
        return { false, nullptr };
    }
    if( rec ) {
        const SRecordPlacement &pl = rec->placement();

        // WHICH DEVICE THE OFFSET WAS READ FOR. Checked FIRST, because it is
        // the explanation for the offset assertion below rather than an
        // independent claim: `recordingOffsetMs()` answers 0.0 for a device it
        // has never heard of, so a case whose expected offset is 0 passes
        // whatever key the recorder resolved, and a case whose expected offset
        // is not 0 fails with "user offset 0 expected -960" and no hint that
        // the key, not the arithmetic, was wrong.
        if( !inputDevice_.isEmpty() && rec->inputDeviceName() != inputDevice_ ) {
            qWarning() << "assert-recorded-clip: the take resolved input device"
                       << rec->inputDeviceName() << "expected" << inputDevice_
                       << "— audio/recordingOffsetMs/<device> was read under the"
                       << "first name, so any offset expectation below is about"
                       << "a different device";
            return { false, nullptr };
        }

        if( inputLatency_ != kUnset && pl.inputLatencyProj != inputLatency_ ) {
            qWarning() << "assert-recorded-clip: input latency"
                       << (qint64) pl.inputLatencyProj << "expected" << inputLatency_;
            return { false, nullptr };
        }
        if( outputLatency_ != kUnset && pl.outputLatencyProj != outputLatency_ ) {
            qWarning() << "assert-recorded-clip: output latency"
                       << (qint64) pl.outputLatencyProj << "expected" << outputLatency_;
            return { false, nullptr };
        }
        if( backingDelay_ != kUnset && pl.backingDelayProj != backingDelay_ ) {
            qWarning() << "assert-recorded-clip: backing delay"
                       << (qint64) pl.backingDelayProj << "expected" << backingDelay_;
            return { false, nullptr };
        }
        if( userOffset_ != kUnsetS && pl.userOffsetProj != userOffset_ ) {
            qWarning() << "assert-recorded-clip: user offset"
                       << (qint64) pl.userOffsetProj << "expected" << userOffset_;
            return { false, nullptr };
        }
        if( compensation_ != kUnsetS
            && pl.compensationFrames() != compensation_ ) {
            qWarning() << "assert-recorded-clip: compensation"
                       << (qint64) pl.compensationFrames()
                       << "expected" << compensation_;
            return { false, nullptr };
        }
        if( trimmed_ != kUnset && rec->trimmedFrames() != trimmed_ ) {
            qWarning() << "assert-recorded-clip: trimmed"
                       << (qint64) rec->trimmedFrames() << "expected" << trimmed_;
            return { false, nullptr };
        }
        if( minPasses_ != kUnset && rec->lastPassCount() < (int) minPasses_ ) {
            qWarning() << "assert-recorded-clip: committed" << rec->lastPassCount()
                       << "pass(es), expected at least" << minPasses_;
            return { false, nullptr };
        }
        if( passes_ != kUnset && rec->lastPassCount() != (int) passes_ ) {
            qWarning() << "assert-recorded-clip: committed" << rec->lastPassCount()
                       << "pass(es), expected" << passes_;
            return { false, nullptr };
        }

        // THE IDENTITY, always checked once the placement is anchored and the
        // take is over: what the recorder SAYS it did and where the clip
        // actually landed must be the same arithmetic. This is what makes the
        // decomposition above worth asserting -- a term could otherwise be
        // reported correctly and never applied.
        if( pl.anchored && !rec->isActive() && !clips.empty() && passes_ != 0 ) {
            // + the PASS-WIDE SNAP (plan 53 §3.5, QBX-171): a plain pass is
            // deliberately rounded to an edge the armed lanes agree on, so the
            // conversion's own frame is no longer where the clip lands. The
            // snap is part of what this identity asserts rather than an
            // exemption from it -- without the term, every snapped take would
            // fail here, and a case whose landing happens to come within N of
            // a neighbour's edge would fail INTERMITTENTLY.
            const qint64 expect =
                (qint64) pl.placementFrame( rec->trimmedFrames() )
                + (qint64) rec->snapDeltaA();
            const qint64 first  = (qint64) clips.front()->getStartTime();
            // Cycling and punching place at the region, not at the mapping's
            // own frame, so the identity is only claimed for a plain take.
            // And only for a MASTER lane: an arrangement lane's take lands in
            // the arrangement's frames, through its placement (proposal 58),
            // which the master's conversion knows nothing about.
            if( rec->lastPassCount() == 1 && startFrame_ == kUnset
                && pathRoot_.isEmpty()
                && expect >= 0 && first != expect ) {
                qWarning() << "assert-recorded-clip: placement identity broken —"
                           << "clip at" << first << "but the conversion says"
                           << expect << "(" << rec->describe() << ")";
                return { false, nullptr };
            }
        }

        // ---- FAITHFULNESS: the position-encoded source at the clip start ---
        if( sourceAtStart_ != kUnset && sourceMatchesMapping_ ) {
            qWarning() << "assert-recorded-clip: sourceAtStartFrame and "
                          "sourceMatchesMapping are two forms of one claim; "
                          "give one";
            return { false, nullptr };
        }
        if( sourceAtStart_ != kUnset || sourceMatchesMapping_ ) {
            if( rec->lastFiles().isEmpty() ) {
                qWarning() << "assert-recorded-clip: the take wrote no file";
                return { false, nullptr };
            }
            const QString file = rec->lastFiles().first();
            if( !QFileInfo( file ).exists() ) {
                qWarning() << "assert-recorded-clip: recorded file missing:" << file;
                return { false, nullptr };
            }
            // `take=` reads THAT take's window (proposal 58: a column's own
            // offset is the column's, not its passes'); without it, the
            // placement's own window, as always.
            SClipWindow *win = take_ >= 0 ? obj.windowTakeAt( take_ )
                                          : SClipWindow::of( obj );
            if( take_ >= 0 && !win ) {
                qWarning() << "assert-recorded-clip: no take" << take_;
                return { false, nullptr };
            }
            const qint64 srcOff = win ? (qint64) win->startOffset() : 0;
            if( sourceMatchesMapping_ ) {
                // THE RELATIVE FORM (QBX-523). The file input starts the
                // fixture at source frame 0 together with the capture, so
                // capture frame k carries source frame k, and the recorder's
                // mapping lands capture frame k at placementFrame(k) =
                // placementFrame(0) + k. The source heard at the clip start is
                // therefore M - placementFrame(0), where M is the MASTER frame
                // at which the clip start was heard, whatever the wall-clock
                // gap between capture and transport start was.
                // Measured to a few frames at a code edge, so the tolerance
                // means what it says; a lost or doubled capture block moves
                // the measurement, a mis-set srcOffset moves it too.
                //
                // On a master lane M is the clip start itself. On an
                // ARRANGEMENT lane (QBX-525) the take is in the arrangement's
                // frames, and M comes from the ARRANGEMENT'S MAPPING: the walk
                // the arrangement tab's cursor takes (splayhead::visits) over
                // the master span the capture covers, [placementFrame(trimmed),
                // + the kept frames). Take k of the column is the k-th visit
                // (one take per pass, in time order, on a lane that was
                // empty), and the take start, column start + its extent
                // start, is heard at visit.a + (takeStart - visit.pos).
                // The recorder cuts its passes through the same walk
                // (srecroots::passes), but srcOffset, the capture's frames
                // and where they land are all its own, and any of them going
                // wrong moves the measurement away from this.
                const bool onArr = !pathRoot_.isEmpty();
                const srecrange::Answer range = srecrange::resolve( project );
                const bool masterOk = !onArr && take_ < 0
                                      && rec->lastPassCount() == 1;
                const bool arrOk = onArr && take_ >= 0 && extraTakes_ == 0
                                   && range.reading == srecrange::Reading::None
                                   && take_ < rec->lastPassCount();
                if( clips.empty() || !pl.anchored || !( masterOk || arrOk ) ) {
                    qWarning() << "assert-recorded-clip: sourceMatchesMapping is "
                                  "claimed for ONE anchored pass on a master lane "
                                  "(no take=), or for take= of a column on an "
                                  "arrangement lane recorded with no cycle or "
                                  "punch and no extraTakes; use "
                                  "sourceAtStartFrame elsewhere";
                    return { false, nullptr };
                }
                const qint64 clipStart = (qint64) clips.front()->getStartTime();
                qint64 heardAt = clipStart;     // M, the master frame
                if( onArr ) {
                    STakeStack *column = stakes::columnOfLink( clips.front() );
                    if( !column || take_ >= column->nTakes() ) {
                        qWarning() << "assert-recorded-clip: sourceMatchesMapping:"
                                   << "no column holding take" << take_;
                        return { false, nullptr };
                    }
                    audio::AudioFileInfo info{};
                    std::string ierr;
                    if( !audio::readAudioFileInfo( file.toStdString(), info, ierr ) ) {
                        qWarning() << "assert-recorded-clip: sourceMatchesMapping:"
                                   << QString::fromStdString( ierr );
                        return { false, nullptr };
                    }
                    const qint64 u0 = (qint64) pl.placementFrame( rec->trimmedFrames() );
                    const qint64 u1 = u0 + (qint64) info.frameCount - rec->trimmedFrames();
                    const QList<splayhead::Visit> vs =
                        splayhead::visits( project, pathRoot_, (offset_t) u0, (offset_t) u1 );
                    if( take_ >= vs.size() || !vs[ (int) take_ ].unitRate ) {
                        qWarning() << "assert-recorded-clip: sourceMatchesMapping:"
                                   << "the arrangement walk over master [" << u0
                                   << "," << u1 << ") has" << vs.size()
                                   << "visit(s); take" << take_
                                   << "has no unit-rate visit";
                        return { false, nullptr };
                    }
                    const splayhead::Visit &v = vs[ (int) take_ ];
                    const qint64 takeStart =
                        clipStart + (qint64) column->takeExtentStart( (int) take_ );
                    heardAt = (qint64) v.a + ( takeStart - (qint64) v.pos );
                    qDebug() << "assert-recorded-clip: take" << take_ << "at"
                             << takeStart << "in" << pathRoot_ << "heard at master"
                             << heardAt << "(visit [" << (qint64) v.a << ","
                             << (qint64) v.b << ") pos" << (qint64) v.pos << ")";
                }
                const qint64 expect    = heardAt - (qint64) pl.placementFrame( 0 );
                const SourceShift sh = measureSourceShift( file, srcOff );
                if( !sh.ok ) {
                    qWarning() << "assert-recorded-clip: sourceMatchesMapping:"
                               << sh.error << "(clip srcOffset" << srcOff << ")";
                    return { false, nullptr };
                }
                const qint64 measured = srcOff - sh.shift;
                if( qAbs( measured - expect ) > sourceTolerance_ ) {
                    qWarning() << "assert-recorded-clip: source position at the "
                                  "clip start is" << measured
                               << "but the mapping places source" << expect
                               << "there +-" << sourceTolerance_
                               << "(clip srcOffset" << srcOff << "shift" << sh.shift
                               << "; block" << sh.blockStart << "edge at WAV frame"
                               << sh.edgeAt << "; clip at" << clipStart
                               << "heard at master" << heardAt
                               << "placementFrame(0)" << (qint64) pl.placementFrame( 0 ) << ")";
                    return { false, nullptr };
                }
                qDebug() << "assert-recorded-clip: source at start" << measured
                         << "srcOffset" << srcOff << "shift" << sh.shift
                         << "mapping" << expect;
            } else {
            std::string err;
            const audio::PositionDecode d = audio::decodePositionAt(
                file.toStdString(), (std::uint64_t) srcOff, 4096, 0, err );
            if( d.silent || d.sourceFrame < 0 ) {
                qWarning() << "assert-recorded-clip: could not decode a source "
                              "position at clip offset" << srcOff
                           << QString::fromStdString( err );
                return { false, nullptr };
            }
            if( qAbs( (qint64) d.sourceFrame - sourceAtStart_ ) > sourceTolerance_ ) {
                qWarning() << "assert-recorded-clip: source position at the clip "
                              "start decoded as" << (qint64) d.sourceFrame
                           << "expected" << sourceAtStart_
                           << "+-" << sourceTolerance_
                           << "(clip srcOffset" << srcOff << ")";
                return { false, nullptr };
            }
            qDebug() << "assert-recorded-clip: source at start"
                     << (qint64) d.sourceFrame << "srcOffset" << srcOff
                     << "confidence" << d.confidence;
            }
        }

        qDebug() << "assert-recorded-clip: OK —" << rec->describe()
                 << "clip at" << at << "dur" << dur
                 << "clips" << (int) clips.size();
    }

    return { true, nullptr };
}

void SAssertRecordedClipAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    if( clips_ != kUnset )   elem.setAttribute( "clips", QString::number( clips_ ) );
    if( takes_ != kUnset )   elem.setAttribute( "takes", QString::number( takes_ ) );
    if( minTakes_ != kUnset )
        elem.setAttribute( "minTakes", QString::number( minTakes_ ) );
    if( minPasses_ != kUnset )
        elem.setAttribute( "minPasses", QString::number( minPasses_ ) );
    if( startFrame_ != kUnset )
        elem.setAttribute( "startFrame", QString::number( startFrame_ ) );
    if( startTolerance_ != 1024 )
        elem.setAttribute( "startTolerance", QString::number( startTolerance_ ) );
    if( durationFrames_ != kUnset )
        elem.setAttribute( "durationFrames", QString::number( durationFrames_ ) );
    if( durationTolerance_ != 4096 )
        elem.setAttribute( "durationTolerance", QString::number( durationTolerance_ ) );
    if( minDurationFrames_ != kUnset )
        elem.setAttribute( "minDurationFrames", QString::number( minDurationFrames_ ) );
    if( maxDurationFrames_ != kUnset )
        elem.setAttribute( "maxDurationFrames", QString::number( maxDurationFrames_ ) );
    if( inputLatency_ != kUnset )
        elem.setAttribute( "inputLatencyFrames", QString::number( inputLatency_ ) );
    if( outputLatency_ != kUnset )
        elem.setAttribute( "outputLatencyFrames", QString::number( outputLatency_ ) );
    if( backingDelay_ != kUnset )
        elem.setAttribute( "backingDelayFrames", QString::number( backingDelay_ ) );
    if( userOffset_ != kUnsetS )
        elem.setAttribute( "userOffsetFrames", QString::number( userOffset_ ) );
    if( compensation_ != kUnsetS )
        elem.setAttribute( "compensationFrames", QString::number( compensation_ ) );
    if( trimmed_ != kUnset )
        elem.setAttribute( "trimmedFrames", QString::number( trimmed_ ) );
    if( passes_ != kUnset )
        elem.setAttribute( "passes", QString::number( passes_ ) );
    if( extraTakes_ != 0 )
        elem.setAttribute( "extraTakes", QString::number( extraTakes_ ) );
    if( growing_ )         elem.setAttribute( "growing", "true" );
    if( previewNonEmpty_ ) elem.setAttribute( "previewNonEmpty", "true" );
    if( sourceAtStart_ != kUnset )
        elem.setAttribute( "sourceAtStartFrame", QString::number( sourceAtStart_ ) );
    if( sourceTolerance_ != 4096 )
        elem.setAttribute( "sourceTolerance", QString::number( sourceTolerance_ ) );
    if( sourceMatchesMapping_ ) elem.setAttribute( "sourceMatchesMapping", "true" );
    if( take_ >= 0 )
        elem.setAttribute( "take", QString::number( take_ ) );
    if( !inputDevice_.isEmpty() )
        elem.setAttribute( "inputDevice", inputDevice_ );
    // Non-default only, like every other attribute here: the round-trip audit
    // requires that an attribute a fixture did not declare must not appear.
    if( !contains_.isEmpty() )
        elem.setAttribute( "contains", contains_ );
}

bool SAssertRecordedClipAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    clips_             = elem.attribute( "clips", "-1" ).toLongLong();
    takes_             = elem.attribute( "takes", "-1" ).toLongLong();
    minTakes_          = elem.attribute( "minTakes", "-1" ).toLongLong();
    minPasses_         = elem.attribute( "minPasses", "-1" ).toLongLong();
    startFrame_        = elem.attribute( "startFrame", "-1" ).toLongLong();
    startTolerance_    = elem.attribute( "startTolerance", "1024" ).toLongLong();
    durationFrames_    = elem.attribute( "durationFrames", "-1" ).toLongLong();
    durationTolerance_ = elem.attribute( "durationTolerance", "4096" ).toLongLong();
    minDurationFrames_ = elem.attribute( "minDurationFrames", "-1" ).toLongLong();
    maxDurationFrames_ = elem.attribute( "maxDurationFrames", "-1" ).toLongLong();
    inputLatency_      = elem.attribute( "inputLatencyFrames", "-1" ).toLongLong();
    outputLatency_     = elem.attribute( "outputLatencyFrames", "-1" ).toLongLong();
    backingDelay_      = elem.attribute( "backingDelayFrames", "-1" ).toLongLong();
    userOffset_        = elem.attribute( "userOffsetFrames", "-999999" ).toLongLong();
    compensation_      = elem.attribute( "compensationFrames", "-999999" ).toLongLong();
    trimmed_           = elem.attribute( "trimmedFrames", "-1" ).toLongLong();
    passes_            = elem.attribute( "passes", "-1" ).toLongLong();
    extraTakes_        = elem.attribute( "extraTakes", "0" ).toLongLong();
    growing_           = elem.attribute( "growing", "false" ) == "true";
    previewNonEmpty_   = elem.attribute( "previewNonEmpty", "false" ) == "true";
    sourceAtStart_     = elem.attribute( "sourceAtStartFrame", "-1" ).toLongLong();
    sourceTolerance_   = elem.attribute( "sourceTolerance", "4096" ).toLongLong();
    sourceMatchesMapping_ = elem.attribute( "sourceMatchesMapping", "false" ) == "true";
    take_              = elem.attribute( "take", "-1" ).toInt();
    inputDevice_       = elem.attribute( "inputDevice", "" );
    contains_          = elem.attribute( "contains", "" );
    return true;
}

static const bool s_reg_record_verbs = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "record-start" ), []{ return new SRecordStartAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "record-stop" ), []{ return new SRecordStopAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-recorded-clip" ),
        []{ return new SAssertRecordedClipAction; } ),
    true );
