#include "app/objects/cut/srestorepinnedclipaction.h"

#include "app/actions/sactionregistry.h"
#include "app/model/slink.h"
#include "app/model/sobject.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "tw/core/twlog.h"

#include <QDomElement>

SRestorePinnedClipAction::SRestorePinnedClipAction(
        SObject *held, const LinkFields &linkFields,
        const QList<int> &lanePath, offset_t timePos, int restoreAtIndex )
    : held_( held ), linkFields_( linkFields ), lanePath_( lanePath ),
      timePos_( timePos ), restoreAtIndex_( restoreAtIndex )
{
    // THE PIN IS TAKEN HERE, by the action that needs it (QBX-173). The
    // forward constructs this before deleting the clip's link, so the count
    // never reaches zero and removeRef()'s queued delete never enters the
    // picture.
    if( held_ ) {
        held_->addRef();
        holdsRef_ = true;
    }
}

SRestorePinnedClipAction::~SRestorePinnedClipAction()
{
    // Released here whenever apply() did not hand the object to a link: an
    // undo command discarded with its undo pending, a lane that was gone, or
    // an undo's redo (this action is what `remove-sample` returns when it is
    // add-sample's inverse, and SActionHistory::submit(…, true) deletes it).
    // Main-thread only, which addRef/removeRef assert -- true here, because
    // actions are deleted on the GUI thread.
    releaseHeld();
}

void SRestorePinnedClipAction::releaseHeld()
{
    if( holdsRef_ && held_ ) {
        held_->removeRef();
    }
    held_     = nullptr;
    holdsRef_ = false;
}

SApplyResult SRestorePinnedClipAction::apply( SProject *project )
{
    if( !project ) {
        return {false, nullptr};
    }

    SObject *held = held_;
    if( !held ) {
        // Nothing pinned: this inverse already re-linked its clip on an
        // earlier apply and handed the reference to that link. An undo command
        // reaches that only after a redo that returned no fresh inverse
        // (actions CONTRACT inv. 7). Refusing is right: re-linking nothing
        // would report success for a clip that is not back.
        TW_LOGW( "cut", "restore-pinned-clip: nothing pinned to restore" );
        return {false, nullptr};
    }

    SObject *root = splacements::rootNamed( project, pathRoot_ );
    SObject *lane = root ? splacements::placementLaneAt( root, lanePath_,
                                                         "restore-pinned-clip" )
                         : nullptr;
    if( !lane ) {
        // The lane is genuinely gone -- the one refusal that is correct here.
        // KEEP THE PIN: the content is not lost, and this action's destructor
        // releases it. Note QUndoCommand::undo() returns void, so the stack
        // index moves regardless of this result; refusing for any other reason
        // would leave the next redo deleting whatever now sits at the stored
        // index, which is the QBX-149 failure class.
        TW_LOGW( "cut", "restore-pinned-clip: no lane at the stored path" );
        return {false, nullptr};
    }

    // SLink ctor rule (slink.h): build with NO parent, then setParent, so
    // childEvent fires on a fully-constructed link.
    SLink *link = new SLink( *held, nullptr );
    link->setStartTime( timePos_ );

    // THE LINK'S OWN FIELDS, which the pin does not carry (QBX-202). The
    // content returns by identity, but this link is new: without these it is
    // born on SLink::defaultTimebaseFor()'s timebase and as-authored, so a
    // MIDI clip switched to the TIME timebase came back on beats and a
    // placement channel remap came back as none. Same three fields, same
    // order and the same reason as merge-columns' carryLaneLinkAttrs().
    //
    // BEFORE setParent: STrack::trackChildWasAdded resolves the new child's
    // event feed through the link it is handed, so an override applied after
    // the attach would be read as -1 exactly once -- at the moment that
    // decides what the lane plays.
    link->setTimebase( linkFields_.timebase );
    link->setStartTicks( linkFields_.startTicks );
    link->setEventChannelOverride( linkFields_.eventChannelOverride );

    link->setParent( lane );

    const int landed = lane->indexOfChild( link );
    if( landed < 0 ) {
        delete link;
        TW_LOGW( "cut", "restore-pinned-clip: the re-linked clip did not land "
                        "in the lane" );
        return {false, nullptr};
    }

    // An inverse owes CHILD ORDER back, not merely the clip (QBX-149).
    // moveChildToIndex is a plain move of the explicit childOrder_ list and it
    // clamps, so a stale index lands at the nearest end rather than anywhere
    // illegal.
    if( restoreAtIndex_ >= 0 ) {
        lane->moveChildToIndex( landed, restoreAtIndex_ );
    }

    // The clip is attached, so the pin has done its job and the lane's link is
    // now the reference that keeps the content alive. Released AFTER the
    // re-link, never before: in between, nothing else holds it.
    releaseHeld();

    project->notifyArrangementChanged();

    // A redo re-applies the forward, which pins afresh into the NEW inverse it
    // returns, and the undo command adopts that one (actions CONTRACT
    // inv. 7) -- which is what makes undo -> redo -> undo work without this
    // action ever re-pinning.
    return {true, nullptr};
}

void SRestorePinnedClipAction::writeXml( QDomElement & /*elem*/ ) const
{
    // Live-only action -- never serialized. It carries a live SObject.
    // Intentionally empty.
}

bool SRestorePinnedClipAction::readXml( const QDomElement & /*elem*/,
                                        int /*version*/ )
{
    // Live-only action -- never deserialized.
    return false;
}
