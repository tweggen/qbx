#ifndef SRESTORETAKEACTION_H
#define SRESTORETAKEACTION_H

#include "app/actions/saction.h"
#include "tw/core/twtypes.h"
#include "tw/events/twcompmap.h"

#include <QList>

class SClipWindow;

/**
 * Inverse of `SRemoveTakeAction` for a take WITH NO FILE BEHIND IT (plan 53
 * P6, QBX-184). It re-inserts the window its owner is holding alive, at the
 * index and with the extent it had, restoring object IDENTITY rather than
 * rebuilding from a recipe.
 *
 * WHY IT HAS TO EXIST. `remove-take`'s ordinary inverse is an `add-take` with
 * the removed take's file path, and for a take whose content is not a file
 * there is no path to give it -- so the inverse used to be `nullptr`, i.e. the
 * removal simply could not be undone. That is the hole plan 52 §6 names, and
 * it stopped being theoretical when `cleanup-takes` arrived: an EVENT take has
 * no file, so a clean-up that removed one could not give it back, and the one
 * thing a destructive sweep must be is undoable. An event take's notes are its
 * own children; nothing could reconstruct them from a path.
 *
 * THIS ACTION OWNS THE PIN (QBX-345, QBX-173's shape). Its constructor
 * `addRef()`s the window, and `SRemoveTakeAction::apply` constructs it BEFORE
 * `STakeStack::removeTake` drops the column's reference, so the count never
 * reaches zero. It releases that reference after a successful re-insert (the
 * new link holds the window from then on) or in its destructor -- an undo
 * command discarded with its undo pending, or a column that refused the take.
 * The forward keeps nothing from an apply, so it may die the moment apply()
 * returns, which is what lets `cleanup-takes` build its macro on the stack.
 *
 * Until QBX-345 the FORWARD held the pin and this action BORROWED it through
 * `SRemoveTakeAction *owner_`, reading `heldTake()`, `heldCompMap()` and
 * `heldActiveTake()` back through it -- the `remove-track` / `restore-track`
 * shape. That was safe only while something kept the forward alive as long as
 * this inverse, which is why `cleanup-takes` HELD its macro: a stack-built one
 * would have left every `restore-take` reading a destroyed action.
 *
 * It also hands back the ACTIVE TAKE and the COMP MAP as they were, as COPIES
 * taken by the forward before the removal: `removeTake` renumbers the map and
 * drops the removed take's segments, and neither step is reversible from the
 * result.
 *
 * LIVE-ONLY, like `SRestoreContainerClipAction`: it is manufactured as an
 * inverse and never appears in a script, so it is neither serialized nor
 * registered. A pin exists only in this process, which is also why a
 * file-backed take keeps the `add-take` inverse -- that one survives a save.
 */
class SRestoreTakeAction : public SAction {
public:
    /**
     * `addRef()`s `held` -- see the header. `held` must not be null.
     * `activeBefore` is the column's active take before the removal (-1 for
     * none); `restoreMap` the comp map to put back, when `hasRestoreMap`.
     */
    SRestoreTakeAction( SClipWindow *held, const QList<int> &clipPath,
                        int takeIndex, bool wasActive, offset_t extentStart,
                        length_t extentLen, int activeBefore,
                        bool hasRestoreMap, const twCompMap &restoreMap );
    ~SRestoreTakeAction() override;

    // Holding a refcount pin makes this action non-copyable: a copy would
    // release the same reference twice.
    SRestoreTakeAction( const SRestoreTakeAction & ) = delete;
    SRestoreTakeAction &operator=( const SRestoreTakeAction & ) = delete;

    /** Where the column sits once the removal is done -- known only after
     *  the collapse, which may re-link it; the pin has to be taken before. */
    void setClipPath( const QList<int> &clipPath ) { clipPath_ = clipPath; }

    QString name() const override
    { return QStringLiteral( "restore-take" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    void releaseHeld();

    SClipWindow *held_ = nullptr;   // the removed window, kept alive...
    bool       holdsRef_    = false; // ...by this action's own reference
    QList<int> clipPath_;
    int        takeIndex_   = 0;
    bool       wasActive_   = false;
    offset_t   extentStart_ = 0;
    length_t   extentLen_   = -1;
    int        activeBefore_ = -1;  // the column's activeTake_ before removal
    bool       hasRestoreMap_ = false;
    twCompMap  restoreMap_;         // the comp map before removal
};

#endif // SRESTORETAKEACTION_H
