#ifndef SAUDIOOPTIONSTESTACTIONS_H
#define SAUDIOOPTIONSTESTACTIONS_H

#include <QString>
#include <QStringList>

#include "app/actions/saction.h"

/// `set-audio-options` -- the Options -> Audio page's loopback measurement,
/// driven through the REAL, off-screen `SOptionsDialog` (QBX-457, shell
/// inv. 106). In order: pick `outputDevice` / `inputDevice` (device ids a
/// combo offers) and `loopbackInput` (1-based, an input the picker offers)
/// through `SOptionsDialog::setAudioControl()`, which refuses what the mouse
/// could not pick; with `measure="1"` press "Measure with a loopback cable..."
/// (`pressMeasureLoopback()`: the confirmation answered OK, the offer that
/// follows a find answered No), refused with the button's own reason; match
/// `contains` / `absent` against `describeAudioPage()`; then close the dialog
/// with `press` (`cancel`, the default, writes nothing; `ok` writes only the
/// controls that changed, servicesui inv. 15). Not undoable.
class SSetAudioOptionsAction : public SAction
{
public:
    SSetAudioOptionsAction() = default;

    QString name() const override
    { return QStringLiteral( "set-audio-options" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString outputDevice_;
    QString inputDevice_;
    QString loopbackInput_;
    bool    measure_ = false;
    QString contains_;
    QString absent_;
    QString press_ = QStringLiteral( "cancel" );
};

#endif // SAUDIOOPTIONSTESTACTIONS_H
