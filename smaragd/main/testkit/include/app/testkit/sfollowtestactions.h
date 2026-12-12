#ifndef SFOLLOWTESTACTIONS_H
#define SFOLLOWTESTACTIONS_H

#include "app/actions/saction.h"
#include "tw/core/twtypes.h"
#include <QString>

// QBX-237: the two knobs a follow-the-playhead case needs that no other verb
// gives it. Neither is undoable: a playback tick and a clock are not edits.

// advance-locator -- ONE tick of the playback poll (SApplication::
// tkPumpLocatorTo): the position the audio thread would have stored, then
// pumpLocator(), so globalLocatorMoved AND locatorAdvanced fire exactly as
// they do under playback. `set-locator` is a SEEK and emits only the first,
// which is why it can never make the view follow. Deterministic: no device,
// no wall clock.
//
//   position = "0"        project FRAMES (>= 0)
//   viewFraction = ""     QBX-142: INSTEAD of position, the frame this
//                         fraction (0..1) of the way across the ACTIVE
//                         arranger's visible span - so a case can stand the
//                         cursor at 90 % of a view whose width the headless
//                         layout chose. The tick still has to be forward.
//
// REJECTED while the transport is playing or recording, where the audio
// thread owns the locator and a scripted tick would race it.
class SAdvanceLocatorAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "advance-locator" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "position" ), QStringLiteral( "viewFraction" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    offset_t position_ = 0;
    double viewFraction_ = -1.0;   // < 0: use position_
};

// advance-follow-clock -- move the ACTIVE arranger's follow-hold clock forward
// (SMVActualView::tkAdvanceFollowClock), so a case can stand 4900 ms or
// 5100 ms after a manual scroll without waiting. Only the hold reads it.
//
//   ms = "0"   milliseconds (>= 0; negative REJECTED on read)
//
// REJECTED with no arranger.
class SAdvanceFollowClockAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "advance-follow-clock" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "ms" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    qint64 ms_ = 0;
};

// assert-follow -- QBX-142: what follow-the-playhead last did in the ACTIVE
// arranger and what it owes, as SMVActualView::describeFollow() reports it:
//
//   gesture=<0|1>|began=<n>|ended=<n>|dnd=<0|1>|deferred=<0|1>|flips=<n>|last=<why>
//
// `gesture` is SGestureWatch's (a left press in the arranger or the event
// editor, not yet released), `deferred` a flip a gesture held back, `flips`
// how many times following has moved the view in this run, `last` the reason
// sfollow gave last (sfollow::whyName: off, resting, interacting, held,
// no-span, visible, paged-forward, paged-into-view, caught-up).
//
//   contains = ""   substring that must be present
//   absent   = ""   substring that must NOT be present
//
// REJECTED with no arranger. Not undoable.
class SAssertFollowAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-follow" ); }
    QStringList knownAttributes() const override
    { return { QStringLiteral( "contains" ), QStringLiteral( "absent" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
};

#endif  // SFOLLOWTESTACTIONS_H
