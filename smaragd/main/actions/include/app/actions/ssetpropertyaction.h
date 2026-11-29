#ifndef SSETPROPERTYACTION_H
#define SSETPROPERTYACTION_H

#include "app/actions/saction.h"
#include <QVariant>

// Generic action: set an arbitrary key/value on the project's property dict.
// The named toggle actions (snap-to-grid, grid, ...) are the convenience
// wrappers; this is the general-purpose verb the scripting layer would use.
//
// NON-UNDOABLE BY DEFAULT, which is what every caller written before QBX-326
// means (the toolbar's device-rate toggle, every .qxa that sets up a project
// property). `undoable` opts in: the action then returns, as its inverse, an
// undoable set-property that puts the key back exactly as it was -- the old
// VALUE, or, when the key was not there at all, `unset`, which REMOVES it
// again (SProject::removeProp). Writing the read-default instead would leave a
// key in the file that was never there, which for an audible key such as
// autoFadeMs is the defaults() hazard by another route (sprojectprops.h).
//
// `unset` makes the action remove the key rather than set it; `value` is then
// ignored. File -> Project Settings... submits undoable ones, one composite
// per Apply (QBX-326).
class SSetPropertyAction : public SAction {
public:
    SSetPropertyAction() = default;
    SSetPropertyAction( const QString &key, const QVariant &value,
                        bool undoable = false );

    /// The undoable removal of `key` (what an inverse uses for "was absent").
    static SSetPropertyAction *makeUnset( const QString &key, bool undoable );

    QString name() const override { return QStringLiteral("set-property"); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

    const QString &key() const { return key_; }
    const QVariant &value() const { return value_; }
    bool isUndoable() const { return undoable_; }
    bool isUnset() const { return unset_; }

private:
    QString  key_;
    QVariant value_;
    bool     undoable_ = false;
    bool     unset_    = false;
};

#endif // SSETPROPERTYACTION_H
