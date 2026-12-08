#include "app/objects/track/ssettracksoloaction.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "tw/core/twlog.h"
#include <QDomElement>

using namespace strackpath;

SSetTrackSoloAction::SSetTrackSoloAction( const QList<int> &trackPath, bool solo )
    : trackPath_( trackPath ), solo_( solo )
{
}

SApplyResult SSetTrackSoloAction::apply( SProject *project )
{
    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    SObject *lane = splacements::laneAt( mixer, trackPath_ );
    if( !lane ) {
        return {false, nullptr};
    }
    // SOLO IS REFUSED WHERE IT HAS NO MEANING, and only there (QBX-398,
    // narrowing proposal 45 AC5.2 / D6): the MASTER is the sum every solo is
    // heard through, and the CONDUCTOR carries no audio. A SEND is accepted --
    // soloing an FX return is a normal mixing move, and ssolorules.h gives it
    // its meaning (`solo-send-is-wet-only`: the send is heard, fed by its
    // sources, whose own outputs go dark). splacements::refusesSolo() is the
    // one test; the arranger head and the mixer strip draw S exactly where it
    // is false. MUTE stays accepted everywhere (AC5.4): it is twGainStage's
    // audio mute, downstream of everything, and it is heard.
    if( splacements::refusesSolo( lane ) ) {
        TW_LOGW( "model",
                 "set-track-solo: refused on the %s lane '%s' (solo has no "
                 "meaning there: QBX-398)",
                 systemRoleToString( lane->systemRole() ),
                 lane->getSName().toUtf8().constData() );
        return SApplyResult::refused(
            splacements::systemLaneRefusal( lane, "solo" ) );
    }
    const bool old = lane->isSolo();
    // Everything audible is downstream of this one write: setSolo() emits
    // soloChanged(), which a folder relays up as subtreeSoloChanged() until it
    // reaches the root mixer, which re-applies the audibility rule to the whole
    // lane tree and stales the affected pages.
    lane->setSolo( solo_ );
    SAction *inverse = new SSetTrackSoloAction( trackPath_, old );
    return {true, inverse};
}

void SSetTrackSoloAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    elem.setAttribute( "solo", solo_ ? "1" : "0" );
}

bool SSetTrackSoloAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    // "1"/"0" is set-track-mute's spelling; "true" is accepted so a
    // hand-written element in either house style works.
    const QString v = elem.attribute( "solo", "0" );
    solo_ = ( v == "1" || v == "true" );
    return true;
}

static const bool s_reg_settracksolo = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-track-solo"),
        []{ return new SSetTrackSoloAction; }
    ), true
);
