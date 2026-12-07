#ifndef SSTATUSBARTESTACTIONS_H
#define SSTATUSBARTESTACTIONS_H

#include "app/actions/saction.h"

// THE STATUS BAR'S PERMANENT WIDGETS (QBX-257).
//
//   <assert-status-bar contains="soloRoots=Drums" absent="soloShown=0"/>
//       Reads SMainWindow::describeStatusBar() and matches SUBSTRINGS of it,
//       the same shape as assert-transport-readout. The line is
//
//         mode=<…>|soloShown=<0|1>|soloText=<…>|soloLanes=<n>
//                 |soloRoots=<a;b>|soloOnScreen=<0|1>
//                 |soloScope=<global|arrangement>|soloList=<spec …>
//                 |clearSolosEnabled=<0|1>
//                 |armShown=<0|1>|armText=<…>|armLanes=<n>|armRoots=<a;b>
//                 |armOnScreen=<0|1>|armList=<spec …>
//                 |disarmAllEnabled=<0|1>
//                 |message=<the transient status message, or empty>
//
//       `soloRoots` is THE DISCRIMINATOR for the defect this gates: it names
//       the root that holds the solo, so an implementation that read the
//       MASTER root (the mistake QBX-231/233/243 keep finding) cannot answer
//       "Drums" for a solo the master cannot see.
//
//       The `arm*` fields are the RECORD-ARM badge's, the solo badge's
//       sibling, and mean the same things one flag over: `armRoots` is the
//       same discriminator (the root HOLDING the armed lane, not the master),
//       and `armLanes` counts an arm that came back INERT from a saved
//       project too -- which is what the track's own Arm button shows.
//
//       The FIRST read attaches BOTH indicators -- a scripted run never
//       reaches the attach sites -- so it has to come before the gestures it
//       must follow, exactly as assert-track-detail-dock does.
//
//   <click-solo-indicator/>
//       A REAL click on the badge, through the same QAction the Edit menu
//       item triggers, which clears every solo in the project as one undo
//       step. It REJECTS when that action is disabled, so
//
//         <click-solo-indicator expectReject="true"/>
//
//       is how a case states "with no solo engaged the badge does nothing".
//       The refusal is the SEAM's own: QAction::trigger() emits whatever the
//       enabled state, so a seam that merely triggered would pass over a
//       build that greys nothing.
//
//   <click-arm-indicator/>
//       The same thing for the record-arm badge: a real click, through the
//       same QAction the Edit menu's "Disarm all tracks" triggers, which
//       disarms every armed lane in the project as one undo step. It refuses
//       the same way when nothing is armed.
//
// None of them is undoable itself; the clear's and the disarm's undo is the
// macro's, on the real undo stack (so `undo` / `verify-undo` reach it).
//
// THE LAST REFUSED EDIT (QBX-176).
//
//   <assert-last-refusal verb="arm-track" reason="Can't arm the master lane."
//                        shown="1" announced="1"/>
//   <assert-last-refusal none="1"/>
//
//       Reads SActionHistory::lastRefusal() -- the refused action's name()
//       and the reason it gave -- and the main window's REAL status bar:
//
//         verb=       the refused verb, exactly.
//         reason=     the reason the action gave, exactly; `reason=""`
//                     asserts it gave NONE (the user then reads the generic
//                     message).
//         announced=  1: the window's own refusal slot put THIS refusal on
//                     the status bar (SMainWindow::refusalShownSerial(),
//                     written where showMessage() is called); 0: it did not
//                     -- a submitter with its own report held the history's
//                     CallerReports scope.
//         shown=      1: QStatusBar::currentMessage() is, right now, the
//                     message the user reads for it (the reason, or the
//                     generic text); 0: it is not (replaced, timed out, or
//                     never shown).
//         none="1"    no refusal since the last assert-last-refusal.
//
//       ALWAYS, and with no attribute to switch it off: no modal widget is
//       active. A refusal must never block, least of all a --test-case run.
//
//       A passing assertion CONSUMES the record, so the next one needs a NEW
//       refusal and a stale one can never satisfy it. Not undoable.

class SAssertStatusBarAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-status-bar"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    QString contains_;
    QString absent_;
};

class SAssertLastRefusalAction : public SAction {
public:
    QString name() const override { return QStringLiteral("assert-last-refusal"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;

private:
    bool    none_ = false;
    bool    hasVerb_ = false;
    QString verb_;
    bool    hasReason_ = false;
    QString reason_;
    int     shown_ = -1;       // -1: not asserted
    int     announced_ = -1;   // -1: not asserted
};

class SClickSoloIndicatorAction : public SAction {
public:
    QString name() const override { return QStringLiteral("click-solo-indicator"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;
};

class SClickArmIndicatorAction : public SAction {
public:
    QString name() const override { return QStringLiteral("click-arm-indicator"); }
    QStringList knownAttributes() const override;
    SApplyResult apply(SProject *project) override;
    void writeXml(QDomElement &elem) const override;
    bool readXml(const QDomElement &elem, int version) override;
};

#endif  // SSTATUSBARTESTACTIONS_H
