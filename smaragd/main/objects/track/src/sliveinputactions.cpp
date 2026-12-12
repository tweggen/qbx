#include "app/objects/track/sliveinputactions.h"

#include <QDebug>
#include <QDomElement>

#include "app/actions/sactionregistry.h"
#include "app/model/sappcontext.h"
#include "app/model/sarmcensus.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/track/strack.h"
#include "app/persistence/sprojectloader.h"
#include "tw/core/twlog.h"

using namespace strackpath;

namespace {

STrack *resolveTrack( SProject *project, const QString &pathRoot_,
                      const QList<int> &path, const char *verb,
                      const char *doing, QString *why )
{
    if( !project ) return nullptr;
    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    STrack  *track = dynamic_cast<STrack *>( splacements::laneAt( mixer, path ) );
    if( !track ) {
        qWarning() << verb << ": no track at" << pathToString( path );
        return nullptr;
    }
    // AC5.2: NONE OF THESE THREE REACH A SYSTEM LANE. The refusal is here, in
    // the resolver the three share, rather than three times in three apply()
    // bodies, because D6's reason is that refusing only ONE of them leaves a
    // second door to the same contradiction: under
    // `mixer/monitorArming=any` the live set is
    // `{armed && monitorEffective} U {monitor == on}`, so a master left on
    // monitor "on" is live-owned whether it was ever armed or not, and a
    // live-owned master is precisely the shape D4a refuses to render.
    //
    // QBX-260 made `armed-only` the DEFAULT, which shuts that door for a
    // master nobody armed -- and is exactly why the refusal stays rather than
    // being relaxed to arm-track alone: the door is still there for anyone who
    // chooses `any`, and a refusal that holds only on the default setting is
    // not a refusal.
    //
    // set-monitor-mode is refused for EVERY mode, not just "on". D6 names
    // "set-monitor-mode on" because that is the mode that does the damage, but
    // there is nothing to express by setting Auto or Off on a lane that can
    // never monitor, and accepting two of three modes would put a value in the
    // model that no reader may act on -- the SStdMixer::volume_ defect again.
    if( splacements::refuseSystemLane( track, verb ) ) {
        // What the user reads (QBX-176); the log line above names the verb.
        if( why ) *why = splacements::systemLaneRefusal( track, doing );
        return nullptr;
    }
    return track;
}

}  // namespace

// --- arm-track --------------------------------------------------------------

SArmTrackAction::SArmTrackAction( const QList<int> &trackPath, bool armed )
    : trackPath_( trackPath ), armed_( armed )
{
}

SApplyResult SArmTrackAction::apply( SProject *project )
{
    QString why;
    STrack *track = resolveTrack( project, pathRoot_, trackPath_, "arm-track",
                                  "arm", &why );
    if( !track ) return SApplyResult::refused( why );

    SAction *inverse = new SArmTrackAction( trackPath_, track->isArmedForRecording() );
    track->setArmedForRecording( armed_ );
    // The live set is {armed && monitorEffective}, plus {monitor == on} under
    // `mixer/monitorArming=any` (design D9, narrowed by QBX-260), so arming is
    // a plan-rebuild trigger even when nothing else moved -- and under the
    // default policy it is the ONLY thing that puts a lane in the set.
    SAppContext::get().liveLanesChanged();
    return { true, inverse };
}

void SArmTrackAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    elem.setAttribute( "armed", armed_ ? "1" : "0" );
}

bool SArmTrackAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    const QString a = elem.attribute( "armed", "0" );
    armed_ = ( a == "1" || a.compare( "true", Qt::CaseInsensitive ) == 0 );
    return true;
}

// --- set-track-input --------------------------------------------------------

SSetTrackInputAction::SSetTrackInputAction( const QList<int> &trackPath,
                                            const QString &input )
    : trackPath_( trackPath ), input_( input )
{
}

SApplyResult SSetTrackInputAction::apply( SProject *project )
{
    QString why;
    STrack *track = resolveTrack( project, pathRoot_, trackPath_,
                                  "set-track-input", "set the input of", &why );
    if( !track ) return SApplyResult::refused( why );

    // The spelling is validated but never NORMALISED: an unknown scheme is
    // refused here rather than stored and silently ignored later, because a
    // typo in `trackInput` is otherwise indistinguishable from an input that
    // does not happen to be plugged in.
    const QString v = input_.trimmed();
    if( !( v.isEmpty() || v == QStringLiteral( "none" )
           || v == QStringLiteral( "keyboard" )
           || v.startsWith( QStringLiteral( "audio:" ) )
           || v.startsWith( QStringLiteral( "midi:" ) ) ) ) {
        qWarning() << "set-track-input: unknown input spec" << input_
                   << "- expected none | audio:<device>:<mask> |"
                   << "midi:<port>:<ch|any> | keyboard";
        return { false, nullptr };
    }

    SAction *inverse = new SSetTrackInputAction( trackPath_, track->getTrackInput() );
    track->setTrackInput( v );
    SAppContext::get().liveLanesChanged();
    return { true, inverse };
}

void SSetTrackInputAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    elem.setAttribute( "input", input_ );
}

bool SSetTrackInputAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    input_     = elem.attribute( "input", "" );
    return true;
}

// --- set-monitor-mode -------------------------------------------------------

SSetMonitorModeAction::SSetMonitorModeAction( const QList<int> &trackPath,
                                              STrack::MonitorMode mode )
    : trackPath_( trackPath ), mode_( mode )
{
}

SApplyResult SSetMonitorModeAction::apply( SProject *project )
{
    QString why;
    STrack *track = resolveTrack( project, pathRoot_, trackPath_,
                                  "set-monitor-mode", "change the monitoring of",
                                  &why );
    if( !track ) return SApplyResult::refused( why );

    SAction *inverse = new SSetMonitorModeAction( trackPath_, track->getMonitorMode() );
    track->setMonitorMode( mode_ );
    SAppContext::get().liveLanesChanged();
    return { true, inverse };
}

void SSetMonitorModeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    elem.setAttribute( "mode", STrack::monitorModeToString( mode_ ) );
}

bool SSetMonitorModeAction::readXml( const QDomElement &elem, int )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    bool ok = false;
    const STrack::MonitorMode m =
        STrack::monitorModeFromString( elem.attribute( "mode", "auto" ), &ok );
    if( !ok ) {
        qWarning() << "set-monitor-mode: unknown mode"
                   << elem.attribute( "mode" )
                   << "- expected default | auto | on | off";
        return false;
    }
    mode_ = m;
    return true;
}

static const bool s_reg_live_input_actions = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "arm-track" ), []{ return new SArmTrackAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-track-input" ), []{ return new SSetTrackInputAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-monitor-mode" ), []{ return new SSetMonitorModeAction; } ),
    true );

// --- a project saved ARMED (QBX-382, shell CONTRACT 11b) --------------------
//
// The author's decision of 2026-12-06, replacing design D9's "every loaded arm
// is inert": a track that comes out of a project file armed is LIVE at once
// when its input is MIDI (an instrument track -- nothing here touches it, the
// live monitor's next refresh simply finds it armed), and DISARMED when its
// input is AUDIO, because a live microphone into the speakers can feed back.
// Cleared rather than kept inert so the R button shows what is true: a lit
// button on a silent track is what the user called a bug.
//
// A POST-LOAD PASS, so File -> Open, the testkit's `open-project` and
// `load-project` all run it: every one of them goes through
// SLoadProjectAction, and only that runs these passes. A direct model write,
// NOT `arm-track`: a load is not undoable and starts with a clean stack, so
// the clear is no undo step and does not mark the project modified -- the
// next save simply writes the track disarmed. Every root, as the census walks
// them: an arm loaded inside an arrangement is disarmed the same way.
static const bool s_reg_loaded_arm_postload = (
    SProjectLoader::registerPostLoadPass( []( SProject &p ) {
        for( SObject *lane : sarm::armedLanesInProject( &p ) ) {
            STrack *t = dynamic_cast<STrack *>( lane );
            if( !t || !t->hasAudioTrackInput() ) continue;
            t->setArmedForRecording( false );
            TW_LOGI( "model", "[LOAD] '%s' was saved armed with an audio input; "
                              "loaded disarmed (QBX-382)",
                     t->getSName().toStdString().c_str() );
        }
    } ),
    true );
