#ifndef SREMOVEARRANGEMENTACTION_H
#define SREMOVEARRANGEMENTACTION_H

#include "app/actions/saction.h"
#include <QString>

class SObject;

// Action: unregister a named arrangement root, dropping the registry's pin.
//
// REFUSED while any registered asset still windows that root. The refusal is
// the interesting part: unregistering would drop the only reference a detached
// root has, and an asset windowing a dead container is not a recoverable state
// — its undo could not rebuild the arrangement's contents. An asset must be
// removed first (or the whole thing dissolved), which is exactly what
// dissolve-arrangement will do as one macro.
//
// Inverse: SRestoreArrangementAction, which re-registers THE SAME root. The
// root is PINNED so it survives the removal, and THE INVERSE HOLDS THE PIN
// (QBX-345): apply() constructs it before unregistering, and it releases the
// reference itself, so this action keeps nothing from an apply. Until QBX-345
// the pin lived here and the inverse borrowed it through a back-pointer.
//
// IT USED TO BE SCreateArrangementAction, WHICH BUILDS A FRESH EMPTY ROOT, and
// the argument for that was: "correct only because the refusal above means a
// removable arrangement is one nothing references". THAT ARGUMENT HAD A HOLE
// THE MOMENT PROPOSAL 45 M1 LANDED. The `childCount() > 0` refusal in apply()
// exists precisely so undo cannot lose lanes — but a MASTER LANE is not a
// child link (D2), so childCount() never saw it, and a master with inserts, a
// fader and automation lanes came back from undo blank. Measured: plugins=0,
// volume=0. Latent while the master lane was in no signal path; audible state
// since M2.
//
// Widening the refusal to "and the master lane must be untouched" was
// considered and rejected: it makes a perfectly ordinary undo impossible
// instead of correct, and it would need widening again for every future
// system lane. Pinning restores what was there, which is what undo means.
class SRemoveArrangementAction : public SAction {
public:
    SRemoveArrangementAction() = default;
    explicit SRemoveArrangementAction( const QString &name );

    QString name() const override { return QStringLiteral("remove-arrangement"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override { return { QStringLiteral("name") }; }

private:
    QString  name_;
};

// The inverse half. Not a scriptable verb -- it exists only on the undo stack,
// and it addresses its root by POINTER rather than by name, which is the whole
// point: a name would rebuild an empty mixer and lose the master lane's state
// again.
//
// IT OWNS THE PIN (QBX-345). The constructor addRef()s the root; the removal
// builds it before unregisterArrangement() drops the registry's reference, so
// the count never reaches zero. Released once the registry holds its own
// reference again (holding both would make the arrangement undestroyable), or
// in the destructor: an undo command discarded with its undo pending, a name
// that came back meanwhile, or the restore-arrangement a remove-arrangement
// returns as create-arrangement's inverse, which SActionHistory::submit(…,
// true) deletes at once.
class SRestoreArrangementAction : public SAction {
public:
    /** addRef()s `root`; `root` must not be null. */
    SRestoreArrangementAction( SObject *root, const QString &name );
    ~SRestoreArrangementAction() override;

    // Holding a refcount pin makes this action non-copyable: a copy would
    // release the same reference twice.
    SRestoreArrangementAction( const SRestoreArrangementAction & ) = delete;
    SRestoreArrangementAction &operator=( const SRestoreArrangementAction & ) = delete;

    QString name() const override { return QStringLiteral("restore-arrangement"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    void releaseHeld();

    SObject *root_ = nullptr;   // the unregistered root, kept alive...
    bool     holdsRef_ = false; // ...by this action's own reference
    QString  name_;
};

#endif // SREMOVEARRANGEMENTACTION_H
