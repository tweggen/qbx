#include "app/objects/track/ssettrackvolumeaction.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/actions/sactionregistry.h"
#include "app/objects/track/strack.h"
#include "app/model/slink.h"
#include "app/model/sappcontext.h"
#include "app/model/sautomationlane.h"
#include "app/objects/track/sautomationactions.h"
#include "tw/core/twlog.h"
#include <QDomElement>
#include <memory>

using namespace strackpath;

SSetTrackVolumeAction::SSetTrackVolumeAction(const QList<int> &trackPath, double newVolume)
    : trackPath_(trackPath), newVolume_(newVolume)
{
}


// A STATIC EDIT ON A READ LANE BECOMES A POINT (design §3.4 / D5). Without this
// the history and the lane disagree: the fader would move, the render would not,
// and the undo stack would carry a step nobody can hear. Trim and Off are
// deliberately NOT redirected — there the static value is still the thing being
// edited (§11 decision 3).
static SApplyResult redirectToReadLane( SProject *project, const QList<int> &path,
                                        SObject *track, const QString &target,
                                        double value )
{
    if( !sautomation::readLaneFor( track, target ) ) return { false, nullptr };
    const offset_t at = SAppContext::get().playheadEditPos();   // QBX-427
    std::unique_ptr<SAction> pt(
        sautomation::pointAtLocatorAction( path, target, at, value ) );
    return pt->apply( project );
}

SApplyResult SSetTrackVolumeAction::apply(SProject *project)
{
    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    // Path-addressed, so a track nested inside a folder resolves as readily as
    // a top-level one.
    SObject *lane = splacements::laneAt( mixer, trackPath_ );
    if (!lane) {
        return {false, nullptr};
    }

    // Volume is an STrack property (the root mixer is a lane but has no fader).
    STrack *track = dynamic_cast<STrack*>(lane);
    if (!track) {
        return {false, nullptr};
    }

    // THE CONDUCTOR LANE CARRIES NO AUDIO (proposal 45, proposal 49 D2), so a
    // fader there would be stored, serialized, undoable and never heard -- the
    // inert-control defect proposal 49 exists to remove. set-track-pan has
    // refused it since D2; volume did not, which is QBX-114.
    //
    // Refused BEFORE redirectToReadLane on purpose: a self:Volume automation
    // point on the conductor is the same inaudible edit with an extra lane
    // behind it, so the redirect must not be the way around this.
    if( track->systemRole() == SSystemRole::Conductor ) {
        TW_LOGW( "track", "set-track-volume: refusing the conductor lane; it "
                          "carries no audio" );
        return { false, nullptr };
    }

    SApplyResult viaLane = redirectToReadLane(
        project, trackPath_, track, QStringLiteral( "self:Volume" ), newVolume_ );
    if( viaLane.applied ) return viaLane;

    // Capture pre-mutation state for the inverse, then mutate.
    // setVolume() emits volumeChanged(), which propagates to the audio mixer
    // (SStdMixer::trackVolumeChanged -> setInputLevel) and the UI spinbox.
    double oldVolume = track->getVolume();
    track->setVolume(newVolume_);

    SSetTrackVolumeAction *inverse = new SSetTrackVolumeAction(trackPath_, oldVolume);
    return {true, inverse};
}

QString SSetTrackVolumeAction::mergeKey() const
{
    // Same lane -> same key, so consecutive drags coalesce. Keyed on the PATH:
    // a bare index would collide across folders (top-level track 0 and the
    // first child of a folder both being "0"), merging two different faders'
    // drags into one undo step.
    // ...AND the GESTURE (QBX-206): the path says which fader, the token says
    // which drag of it. Without it two separate drags were one undo step.
    return QStringLiteral("set-track-volume:%1").arg(qualifiedToString( pathRoot_, trackPath_ ))
           + gestureKeySuffix();
}

bool SSetTrackVolumeAction::mergeWith(const SAction *later)
{
    const SSetTrackVolumeAction *o = dynamic_cast<const SSetTrackVolumeAction*>(later);
    if (!o || o->trackPath_ != trackPath_ || !sameGesture( o )) {
        return false;
    }
    // Absorb the newer target volume; keep our own (older) value as the
    // baseline the inverse was captured against.
    newVolume_ = o->newVolume_;
    return true;
}

// NOTE: `gesture` is read (see readXml) but deliberately NOT written. It is a
// RUN-LOCAL token, not data: writing it would put a counter value into every
// serialized form, and two actions reloaded from a log would inherit a merge
// relationship they were never meant to have.
void SSetTrackVolumeAction::writeXml(QDomElement &elem) const
{
    elem.setAttribute("trackPath", qualifiedToString( pathRoot_, trackPath_ ));
    elem.setAttribute("volume", QString::number(newVolume_));
}

bool SSetTrackVolumeAction::readXml(const QDomElement &elem, int /*version*/)
{
    // Sniff the spelling rather than key off formatVersion(): pre-existing .qxa
    // scripts carry no version attribute, and `trackIndex` is exactly a
    // one-element path.
    trackPath_ = elem.hasAttribute("trackPath")
        ? parseInto( pathRoot_, elem.attribute("trackPath") )
        : QList<int>{ elem.attribute("trackIndex", "0").toInt() };
    newVolume_ = elem.attribute("volume", "0").toDouble();
    // `gesture` (QBX-206) lets a SCRIPT say that two edits belong to ONE
    // gesture, which no .qxa could otherwise express: a script has no press
    // and no release, so every verb would be its own gesture and the
    // cross-root rule (proposal 09 D21) would be satisfied for the wrong
    // reason -- by the tokens differing rather than by the roots differing.
    // merge_across_roots therefore gives both its edits the SAME token.
    //
    // Numbers in a script are a NAMESPACE OF THEIR OWN, deliberately kept away
    // from the live counter: `gesture="1"` must mean "the same gesture as the
    // other element that says 1", and must never collide with a token
    // SAction::newGesture() handed a real drag. Offsetting into a high range
    // is what keeps those two apart.
    if( elem.hasAttribute( "gesture" ) ) {
        const qulonglong g = elem.attribute( "gesture" ).toULongLong();
        if( g ) setGesture( SCRIPT_GESTURE_BASE + g );
    }
    return true;
}

static const bool s_reg_settrackvolume = (
    SActionRegistry::instance().registerType(
        QStringLiteral("set-track-volume"),
        []{ return new SSetTrackVolumeAction; }
    ), true
);
