#ifndef SPROJECTSETTINGSACTIONS_H
#define SPROJECTSETTINGSACTIONS_H

#include <QList>
#include <QPair>
#include <QString>

#include "app/actions/saction.h"

// The verbs of File -> Project Settings... (QBX-326). The house pattern of
// SOptionsDialog's verbs: the REAL SProjectSettingsDialog is built off screen
// on the current project and NEVER shown (a modal exec() headless is a hang),
// and a substring check runs against its describe().

// assert-project-settings - contains / absent (at least one), initialPage.
// A FRESH dialog each time, so what it shows is what its load path read from
// the project NOW.
class SAssertProjectSettingsAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-project-settings" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "contains" ), QStringLiteral( "absent" ),
                 QStringLiteral( "initialPage" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
    int     initialPage_ = -1;   // -1 = not given
};

// set-project-settings - set controls of the dialog the way the user would,
// then press one of its buttons (`button` = apply | ok | cancel, default
// apply) through the real QDialogButtonBox.
//
// Fields, each optional, in the property's own spelling: autoFadeMs (0..100),
// deviceAtProjectRate / snapToGrid / gridVisible (true | false), recordMode
// (takes | takes-split | overdub | replace), rulerMode (bars | time). A value
// a control does not offer is REFUSED and no button is pressed. With no field
// at all the button is still pressed: "open and press OK" is a gesture too,
// and it must write nothing.
//
// Not undoable ITSELF: what Apply submits goes on the undo stack as one
// composite, exactly as the user's Apply does, and `undo` takes it off.
class SSetProjectSettingsAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "set-project-settings" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QList<QPair<QString, QString>> fields_;
    QString button_ = QStringLiteral( "apply" );
};

// assert-project-surfaces - contains / absent against
// SMainWindow::describeProjectSurfaces(): the palette's snap and grid, the
// File menu's device-rate toggle and the Project Settings... item, and the
// File menu's items. `noProject="1"` describes the window synced with NO
// project (what fileClose leaves); see the seam's header for the binding rule.
class SAssertProjectSurfacesAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "assert-project-surfaces" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "contains" ), QStringLiteral( "absent" ),
                 QStringLiteral( "noProject" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
    bool    noProject_ = false;
};

// project-surface-trigger - `item` = snap | grid | deviceRate |
// projectSettings: trigger the real QAction (the toolbar button, the File
// menu item). REJECTED when the action is disabled, as a click would be.
class SProjectSurfaceTriggerAction : public SAction
{
public:
    QString name() const override { return QStringLiteral( "project-surface-trigger" ); }
    QStringList knownAttributes() const override { return { QStringLiteral( "item" ) }; }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString item_;
};

#endif // SPROJECTSETTINGSACTIONS_H
