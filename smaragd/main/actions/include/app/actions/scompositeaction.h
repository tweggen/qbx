#ifndef SCOMPOSITEACTION_H
#define SCOMPOSITEACTION_H

#include "app/actions/saction.h"
#include <QList>

// An ordered list of actions applied as ONE action (proposal 17). apply()
// runs the children in order; if child i fails, the already-applied
// children are rolled back (their inverses, in reverse) and the whole
// composite reports failure. On success the inverse is the reversed list
// of the children's inverses — so a composite undoes atomically.
//
// Used by planner verbs (place-recording) and the group broadcast
// (phase 4). Children are owned by the composite. Non-undoable children
// (null inverse) make the whole composite non-undoable — rollback of later
// failures then covers only the invertible prefix (best effort, logged by
// the caller if it cares).
//
// Live-only: not registered as a verb; scripts compose primitives instead.
// (The testkit's `apply-composite` is a test seam over this class, not a
// product verb.)
//
// THE "NOT UNDOABLE" WARNING SPEAKS ONLY FOR A FORWARD APPLICATION (QBX-187).
// A null child inverse poisons the step only where the composite's own
// inverse would go onto the undo stack. The composite apply() RETURNS is an
// inverse, and it only ever runs as an UNDO (SActionHistory discards what it
// returns) or as a ROLLBACK (this class discards it): SActionUndoCommand::
// redo() re-applies the FORWARD action, never the inverse's inverse. So the
// live-only inverses (`unmerge-columns`, `restore-pinned-clip`) returning no
// inverse of their own is correct, and an inverse composite holding one says
// nothing. A forward composite names EVERY child that returned none, and
// for a child that is itself a composite, the child inside it that did --
// the inner composite then stays silent, so one fault is one line.
//
// A ROLLBACK DELETES WHAT IT GETS BACK (QBX-344). Each inverse the rollback
// applies returns a redo of its own, and the composite owns and deletes it
// (after the rollback, before the inverses), as an undo deletes the redo
// its inverse returns. See actions CONTRACT inv. 9.
class SCompositeAction : public SAction {
public:
    SCompositeAction() = default;
    explicit SCompositeAction( const QList<SAction *> &children );
    ~SCompositeAction() override;

    void append( SAction *child ) { children_.append( child ); }
    int count() const { return children_.size(); }

    QString name() const override { return QStringLiteral("composite"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    // True for the composite apply() returns as its inverse (QBX-187).
    bool isInverse() const { return isInverse_; }
    // After apply(): the children that returned no inverse, as the warning
    // spells them ("'verb' (child i)", nested composites expanded); empty
    // when every child returned one.
    const QString &missingInverses() const { return missing_; }

private:
    QList<SAction *> children_;
    bool isInverse_ = false;
    // Applied as a CHILD of another composite, which reports for it.
    bool nested_ = false;
    QString missing_;
};

#endif // SCOMPOSITEACTION_H
