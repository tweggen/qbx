#ifndef SDISSOLVEARRANGEMENTACTION_H
#define SDISSOLVEARRANGEMENTACTION_H

#include "app/actions/saction.h"
#include "app/model/slink.h"
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QVariant>

class SObject;
class STrack;

// Action: bring an arrangement's tracks back into the master, removing its
// asset, its snippets and its placements, and unregistering the now-empty root.
// The exact inverse of extract-arrangement, and a first-class user verb in its
// own right ("put these back in the song") rather than a private undo helper.
//
//   <dissolve-arrangement name="Drums"/>
//
// restorePlan is how an UNDO of extract-arrangement puts the tracks back
// exactly where they came from: one "parentPath@index" per track, in the
// arrangement's own track order, semicolon-separated ("@" rather than ":" so
// it cannot be read as a root qualifier). It is written by extract-arrangement
// when it builds this as its inverse. Invoked by a user with no plan, the
// tracks are APPENDED to the master instead — which is the honest answer when
// nothing recorded where they used to be.
//
// REFUSED above one placement of the asset. extract-arrangement creates exactly
// one, so as an inverse this can never fire; but a user who placed the asset a
// second time and then dissolved would otherwise get one placement silently
// restored and the rest deleted. Removing the extra placements first is an
// explicit act.
//
// THE INVERSE RESTORES THE ORIGINALS (QBX-284, the author's decision of
// 2026-11-05; mixer CONTRACT inv. 15). The arrangement root, every asset over
// it, and the master lane its placement sat on when the dissolve removes that
// lane are PINNED, and SRestoreDissolvedArrangementAction
// re-registers THOSE objects and moves the tracks back into THAT root. It used
// to rebuild through extract-arrangement, which made a fresh root (its master
// lane's inserts, fader and automation lost), re-made only the asset named
// after the arrangement (any other asset lost), always placed it (an unplaced
// asset came back placed), refused an arrangement with no tracks, and left a
// restore-plan property a created arrangement never had.
//
// THE PINS ARE HELD ONLY WHILE THEY ARE IN USE, AND BY THE INVERSE (QBX-345).
// apply() constructs the restore-dissolved-arrangement BEFORE it tears
// anything down; its constructor pins the root and every asset, and the lane
// is pinned through it at the moment the dissolve removes it. The inverse
// drops the pins once the registries and the master hold their own references
// again, or in its destructor when the command is discarded in the dissolved
// state. This action keeps nothing from an apply, so it may die the moment
// apply() returns; a redo pins afresh into the new inverse it returns. Until
// QBX-345 the pins lived HERE and the inverse borrowed them through a
// back-pointer, which was safe only while the undo command owned both halves.
// Nothing in the model can reach an action, so a pin cannot close a refcount
// cycle. The moved TRACKS are held weakly (QPointer): the master owns them
// while the arrangement is dissolved, and the inverse refuses if one has gone.
class SDissolveArrangementAction : public SAction {
public:
    SDissolveArrangementAction() = default;
    explicit SDissolveArrangementAction( const QString &name,
                                         const QString &restorePlan = QString() );

    QString name() const override { return QStringLiteral("dissolve-arrangement"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral("name"), QStringLiteral("restorePlan") }; }

    /** extract-arrangement builds its inverse with this false: that command's
     *  redo re-extracts, so nothing the dissolve takes apart is ever restored
     *  and a pin would only keep a dead root alive (pin only while in use).
     *  With it false apply() builds no inverse at all, so nothing is pinned
     *  (QBX-284). */
    void setPinsForUndo( bool on ) { pinsForUndo_ = on; }

private:
    QString arrName_;
    QString restorePlan_;
    bool    pinsForUndo_ = true;
};

// The inverse half. Not a scriptable verb: it exists only on the undo stack and
// addresses what it restores by POINTER, which is the whole point -- a name
// would rebuild, and rebuilding is what lost the master lane's state and every
// asset not named after the arrangement.
//
// IT OWNS THE PINS (QBX-345): see SDissolveArrangementAction's header. The
// constructor addRef()s the root and every asset (assets released first, since
// each windows the root), pinRemovedLane() the master lane the dissolve
// removes; all are released after a successful restore or in the destructor.
class SRestoreDissolvedArrangementAction : public SAction {
public:
    /** addRef()s `root` and every asset body; none may be null. */
    SRestoreDissolvedArrangementAction(
            SObject *root, const QList<QPair<QString, SObject *> > &assets,
            const QString &name, const QString &restorePlan );
    ~SRestoreDissolvedArrangementAction() override;

    // Holding refcount pins makes this action non-copyable: a copy would
    // release the same references twice.
    SRestoreDissolvedArrangementAction( const SRestoreDissolvedArrangementAction & ) = delete;
    SRestoreDissolvedArrangementAction &operator=( const SRestoreDissolvedArrangementAction & ) = delete;

    // What the dissolve took apart BESIDE the pins, recorded by its apply()
    // for this restore. Nothing in here holds a reference.
    struct Recorded {
        QList<QPointer<STrack> > tracks;            // weak, in the root's order
        bool     placed = false;                    // was there a placement?
        SObject *placedBody = nullptr;              // one of the pinned assets
        QPointer<SObject> placementLane;            // weak unless the lane is pinned
        int      placementIndex = -1;               // the link's index in the lane
        offset_t startTime = 0;                     // the link's own fields
        Fraction startTicks;
        SLink::Timebase timebase = SLink::Timebase::Time;
        int      eventChannelOverride = -1;
        QVariant plan;                              // restorePlan property before
    };
    Recorded &recorded() { return rec_; }

    /** The dissolve removed the placement's master lane (it had emptied):
     *  addRef() it, so the undo puts back THIS lane, at master index `index`.
     *  Called before the removal that drops the master's reference. */
    void pinRemovedLane( STrack *lane, int index );

    QString name() const override { return QStringLiteral("restore-dissolved-arrangement"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    void releaseHeld();

    // THE PINS, each one this action's own reference.
    SObject *root_ = nullptr;
    QList<QPair<QString, SObject *> > assets_;   // registry order
    STrack  *lane_ = nullptr;                    // set by pinRemovedLane()
    int      laneIndex_ = -1;                    // its master index
    bool     holds_ = false;

    Recorded rec_;
    QString  name_;
    QString  restorePlan_;
};

#endif // SDISSOLVEARRANGEMENTACTION_H
