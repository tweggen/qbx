#include "app/objects/track/ssettrackpanaction.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "app/objects/track/strack.h"
#include "app/model/sappcontext.h"
#include "app/model/sautomationlane.h"
#include "app/objects/track/sautomationactions.h"
#include <memory>
#include "tw/core/twlog.h"
#include <QDomElement>

using namespace strackpath;

SSetTrackPanAction::SSetTrackPanAction( const QList<int> &trackPath, double newPan )
    : trackPath_( trackPath ), newPan_( newPan )
{
}

SApplyResult SSetTrackPanAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    SObject *lane = splacements::laneAt( mixer, trackPath_ );
    STrack *track = dynamic_cast<STrack *>( lane );
    if( !track ) return { false, nullptr };

    // THE CONDUCTOR LANE CARRIES NO AUDIO (proposal 45, proposal 49 D2). A pan
    // there would be stored, shown and never heard.
    if( track->systemRole() == SSystemRole::Conductor ) {
        TW_LOGW( "track", "set-track-pan: refusing the conductor lane; it "
                          "carries no audio" );
        return { false, nullptr };
    }

    // PAN IS DEFINED AT WIDTH 2 ONLY (D1). 0 is always accepted. The value is
    // spelled with QString::number, not %f: this box's LC_NUMERIC is de_DE.
    if( newPan_ != 0.0 && project->channels() != 2 ) {
        TW_LOGW( "track", "set-track-pan: refusing pan %s on a %d-channel "
                          "project; pan is defined for 2 channels only",
                 qPrintable( QString::number( newPan_ ) ), project->channels() );
        return { false, nullptr };
    }

    // A STATIC EDIT ON A READ LANE BECOMES A POINT (proposal 37 D5 / §3.4,
    // proposal 49 D3), exactly as set-track-volume does: otherwise the knob
    // moves, the render does not, and the undo stack carries a step nobody can
    // hear. Trim and Off are deliberately NOT redirected — there the static
    // value is still the thing being edited.
    if( sautomation::readLaneFor( track, QStringLiteral( "self:Pan" ) ) ) {
        const offset_t at = SAppContext::get().playheadEditPos();   // QBX-427
        std::unique_ptr<SAction> pt(
            sautomation::pointAtLocatorAction( trackPath_,
                                               QStringLiteral( "self:Pan" ),
                                               at, newPan_ ) );
        SApplyResult viaLane = pt->apply( project );
        if( viaLane.applied ) return viaLane;
    }

    const double oldPan = track->getPan();
    track->setPan( newPan_ );   // clamps to [-1, 1] itself (SObject::setPan)

    return { true, new SSetTrackPanAction( trackPath_, oldPan ) };
}

QString SSetTrackPanAction::mergeKey() const
{
    // Plus the GESTURE token, for the reason set-track-volume's key gives
    // (QBX-206): one knob drag is one undo step, two drags are two.
    return QStringLiteral( "set-track-pan:%1" )
               .arg( qualifiedToString( pathRoot_, trackPath_ ) )
           + gestureKeySuffix();
}

bool SSetTrackPanAction::mergeWith( const SAction *later )
{
    const SSetTrackPanAction *o = dynamic_cast<const SSetTrackPanAction *>( later );
    if( !o || o->trackPath_ != trackPath_ || o->pathRoot_ != pathRoot_
        || !sameGesture( o ) ) return false;
    newPan_ = o->newPan_;
    return true;
}

void SSetTrackPanAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "trackPath", qualifiedToString( pathRoot_, trackPath_ ) );
    elem.setAttribute( "pan", QString::number( newPan_ ) );
}

bool SSetTrackPanAction::readXml( const QDomElement &elem, int /*version*/ )
{
    trackPath_ = parseInto( pathRoot_, elem.attribute( "trackPath" ) );
    // QString::toDouble is C-locale (trap T9); never strtod/atof here.
    newPan_ = elem.attribute( "pan", "0" ).toDouble();
    return true;
}

QStringList SSetTrackPanAction::knownAttributes() const
{
    return { QStringLiteral( "trackPath" ), QStringLiteral( "pan" ) };
}

static const bool s_reg_settrackpan = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-track-pan" ),
        []{ return new SSetTrackPanAction; }
    ), true
);
