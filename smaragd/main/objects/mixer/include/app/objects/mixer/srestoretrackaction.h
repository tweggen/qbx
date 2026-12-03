#ifndef SRESTORETRACKACTION_H
#define SRESTORETRACKACTION_H

#include "app/actions/saction.h"
#include <QList>

class STrack;

// Inverse of SRemoveTrackAction: re-insert the track this action holds alive
// back under `parentPath` at `index`, restoring the whole subtree with its
// original identity. Created live as a remove's inverse — never
// serialized/registered.
//
// THIS ACTION OWNS THE PIN (QBX-345). Its constructor addRef()s the track, and
// SRemoveTrackAction::apply constructs it BEFORE the detach, so the count never
// reaches zero. It releases that reference after a successful re-attach (the
// new link holds the track from then on) or in its destructor: an undo command
// discarded with its undo pending, a parent that is gone, and the case where
// remove-track is itself an inverse (add-track's, add-return-track's): an undo
// of those applies it, and SActionHistory::submit(…, true) deletes the
// restore-track it returns -- so the removed track is collected then, rather
// than kept alive by the remove-track until the next redo. Until QBX-345 the
// forward held the pin and this action borrowed it through
// `SRemoveTrackAction *owner_`.
//
// parentPath is an index-path from the root mixer: {} is the mixer itself (a
// top-level track), {0} is the first top-level track acting as a folder, and so
// on. Restoring has to re-attach the SAME way the removal detached, which is why
// the parent is carried rather than assumed to be the mixer.
class SRestoreTrackAction : public SAction {
public:
    /** addRef()s `track` -- see above. `track` must not be null. */
    SRestoreTrackAction(STrack *track,
                        const QList<int> &parentPath, int index);
    ~SRestoreTrackAction() override;

    // Holding a refcount pin makes this action non-copyable: a copy would
    // release the same reference twice.
    SRestoreTrackAction(const SRestoreTrackAction &) = delete;
    SRestoreTrackAction &operator=(const SRestoreTrackAction &) = delete;

    QString name() const override { return QStringLiteral("restore-track"); }
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    void releaseHeld();

    STrack *track_ = nullptr;     // the removed track, kept alive...
    bool    holdsRef_ = false;    // ...by this action's own reference
    QList<int> parentPath_;
    int index_;
};

#endif // SRESTORETRACKACTION_H
