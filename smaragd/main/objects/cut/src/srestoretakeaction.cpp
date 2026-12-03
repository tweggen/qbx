#include "app/objects/cut/srestoretakeaction.h"

#include <QDebug>
#include <QDomElement>

#include "app/model/sclipwindow.h"
#include "app/model/slink.h"
#include "app/model/sobjectpath.h"
#include "app/model/splacements.h"
#include "app/model/sproject.h"
#include "app/objects/cut/stakehelpers.h"
#include "app/objects/cut/stakestack.h"

SRestoreTakeAction::SRestoreTakeAction( SClipWindow *held,
                                        const QList<int> &clipPath,
                                        int takeIndex, bool wasActive,
                                        offset_t extentStart,
                                        length_t extentLen, int activeBefore,
                                        bool hasRestoreMap,
                                        const twCompMap &restoreMap )
    : held_( held ), clipPath_( clipPath ), takeIndex_( takeIndex ),
      wasActive_( wasActive ), extentStart_( extentStart ),
      extentLen_( extentLen ), activeBefore_( activeBefore ),
      hasRestoreMap_( hasRestoreMap ), restoreMap_( restoreMap )
{
    // THE PIN IS TAKEN HERE, by the action that needs it (QBX-345). The
    // forward constructs this before `removeTake` deletes the take's link, so
    // the count never reaches zero and removeRef()'s queued delete never
    // enters the picture.
    if( held_ ) {
        held_->asObject().addRef();
        holdsRef_ = true;
    }
}

SRestoreTakeAction::~SRestoreTakeAction()
{
    // Released here whenever apply() did not hand the window to a new link: an
    // undo command discarded with its undo pending, or a column that refused
    // the take. Main-thread only, which addRef/removeRef assert -- true here,
    // because actions are deleted on the GUI thread.
    releaseHeld();
}

void SRestoreTakeAction::releaseHeld()
{
    if( holdsRef_ && held_ ) {
        held_->asObject().removeRef();
    }
    held_     = nullptr;
    holdsRef_ = false;
}

SApplyResult SRestoreTakeAction::apply( SProject *project )
{
    if( !project || clipPath_.isEmpty() ) return { false, nullptr };
    SClipWindow *held = held_;
    if( !held ) {
        // Nothing pinned: this inverse already re-inserted its take on an
        // earlier apply and handed the reference to that link. Refusing is
        // right: re-inserting nothing would report success over a column that
        // did not get its take back.
        qWarning() << "restore-take: nothing pinned for" << clipPath_;
        return { false, nullptr };
    }

    SObject *mixer = splacements::rootNamed( project, pathRoot_ );
    if( !mixer ) return { false, nullptr };
    QList<int> lanePath = clipPath_;
    const int idx = lanePath.takeLast();
    SObject *lane = splacements::laneAt( mixer, lanePath );
    SLink *link = lane ? lane->childAt( idx ) : nullptr;
    if( !link ) return { false, nullptr };

    // THE COLUMN MAY HAVE COLLAPSED under the removal (invariant 3′: a single
    // remaining full-extent take becomes a plain cut again), so the placement
    // this inverse addresses can be a plain clip rather than a stack. Wrapping
    // it back is `add-take`'s own first step, and for the same reason.
    STakeStack *stack = stakes::columnOfLink( link );
    if( !stack ) {
        link = stakes::wrapCutLinkIntoStack( project, lane, link );
        stack = stakes::columnOfLink( link );
        if( !stack ) {
            qWarning() << "restore-take: not a column and not wrappable at"
                       << clipPath_;
            return { false, nullptr };
        }
    }

    // THE SAME OBJECT, back at its index with its extent. insertTake creates a
    // new SLink over it, which takes the reference the pin was standing in for.
    SLink *newLink = stack->insertTake( *held, takeIndex_, extentStart_,
                                        extentLen_ );
    if( !newLink ) {
        qWarning() << "restore-take: the column refused the take at"
                   << clipPath_;
        return { false, nullptr };
    }
    // ORDER MATTERS, and it is the removal's order read backwards: the map
    // decides what SOUNDS, so it goes on after the activation, whose own
    // bookkeeping would otherwise overwrite it (SRemoveTakeAction's own note).
    if( wasActive_ || activeBefore_ >= 0 )
        stack->setActiveTake( wasActive_ ? takeIndex_ : activeBefore_ );
    if( hasRestoreMap_ )
        stack->setCompMap( restoreMap_ );

    stakes::publishColumnChange( newLink, stack );

    // The pin has done its job: the new link owns a reference now, and holding
    // a second one would keep the window alive past a later real deletion.
    releaseHeld();

    // No inverse. A redo re-runs the FORWARD remove-take, which pins afresh
    // into the NEW inverse it returns, and the undo command adopts that one
    // (actions CONTRACT inv. 7) -- so this action never re-pins.
    return { true, nullptr };
}

void SRestoreTakeAction::writeXml( QDomElement & ) const
{
    // Live-only (see the header): manufactured as an inverse, never scripted,
    // and a pin could not be written down anyway.
}

bool SRestoreTakeAction::readXml( const QDomElement &, int )
{
    return false;
}
