#include "app/testkit/sprojectsettingsactions.h"

#include "app/actions/sactionregistry.h"
#include "app/model/sproject.h"
#include "app/servicesui/sprojectsettingsdialog.h"
#include "app/shell/smainwindow.h"

#include <QApplication>
#include <QDebug>
#include <QDomElement>
#include <QStringList>

namespace {

SMainWindow *mainWindow()
{
    for( QWidget *w : QApplication::topLevelWidgets() )
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    return nullptr;
}

// The one substring check every assert verb here shares.
SApplyResult check( const char *verb, const QString &desc,
                    const QString &contains, const QString &absent )
{
    QStringList problems;
    if( !contains.isEmpty() && !desc.contains( contains ) )
        problems << QString( "expected to contain '%1'" ).arg( contains );
    if( !absent.isEmpty() && desc.contains( absent ) )
        problems << QString( "expected NOT to contain '%1'" ).arg( absent );
    if( !problems.isEmpty() ) {
        qWarning().noquote() << verb << ": FAILED -" << problems.join( "; " )
                             << "in" << desc;
        return { false, nullptr };
    }
    qDebug().noquote() << verb << ": OK" << desc;
    return { true, nullptr };
}

const char *const kFields[] = {
    "autoFadeMs", "deviceAtProjectRate", "recordMode",
    "snapToGrid", "gridVisible", "rulerMode" };

} // namespace

// ---------------------------------------------------- assert-project-settings

SApplyResult SAssertProjectSettingsAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    SProjectSettingsDialog dialog( project, nullptr,
                                   initialPage_ < 0 ? 0 : initialPage_ );
    return check( "assert-project-settings", dialog.describe(), contains_, absent_ );
}

void SAssertProjectSettingsAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
    if( initialPage_ >= 0 )    elem.setAttribute( "initialPage", initialPage_ );
}

bool SAssertProjectSettingsAction::readXml( const QDomElement &elem, int )
{
    contains_    = elem.attribute( "contains" );
    absent_      = elem.attribute( "absent" );
    initialPage_ = elem.attribute( "initialPage", "-1" ).toInt();
    // Neither, and the verb asserts nothing (the minClips lesson).
    return !contains_.isEmpty() || !absent_.isEmpty();
}

// ------------------------------------------------------- set-project-settings

QStringList SSetProjectSettingsAction::knownAttributes() const
{
    QStringList out;
    for( const char *f : kFields ) out << QString::fromLatin1( f );
    out << QStringLiteral( "button" );
    return out;
}

SApplyResult SSetProjectSettingsAction::apply( SProject *project )
{
    if( !project ) return { false, nullptr };
    SProjectSettingsDialog dialog( project, nullptr );
    for( const auto &f : fields_ ) {
        const QString why = dialog.setControl( f.first, f.second );
        if( !why.isEmpty() ) {
            // Nothing is pressed when any control refuses: a half-set dialog
            // is not a state that reaches the project.
            qWarning().noquote() << "set-project-settings: refused -" << why;
            return { false, nullptr };
        }
    }
    const QString before = dialog.describe();
    if( !dialog.clickButton( button_ ) ) {
        qWarning().noquote() << "set-project-settings: no button" << button_;
        return { false, nullptr };
    }
    qDebug().noquote() << "set-project-settings: pressed" << button_
                       << "on" << before;
    return { true, nullptr };
}

void SSetProjectSettingsAction::writeXml( QDomElement &elem ) const
{
    for( const auto &f : fields_ ) elem.setAttribute( f.first, f.second );
    if( button_ != QLatin1String( "apply" ) ) elem.setAttribute( "button", button_ );
}

bool SSetProjectSettingsAction::readXml( const QDomElement &elem, int )
{
    fields_.clear();
    for( const char *f : kFields ) {
        const QString key = QString::fromLatin1( f );
        if( elem.hasAttribute( key ) ) fields_.append( { key, elem.attribute( key ) } );
    }
    button_ = elem.attribute( "button", "apply" );
    return button_ == QLatin1String( "apply" ) || button_ == QLatin1String( "ok" )
        || button_ == QLatin1String( "cancel" );
}

// ---------------------------------------------------- assert-project-surfaces

SApplyResult SAssertProjectSurfacesAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "assert-project-surfaces: no main window";
        return { false, nullptr };
    }
    return check( "assert-project-surfaces", win->describeProjectSurfaces( noProject_ ),
                  contains_, absent_ );
}

void SAssertProjectSurfacesAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
    if( noProject_ )           elem.setAttribute( "noProject", "1" );
}

bool SAssertProjectSurfacesAction::readXml( const QDomElement &elem, int )
{
    contains_  = elem.attribute( "contains" );
    absent_    = elem.attribute( "absent" );
    noProject_ = elem.attribute( "noProject", "0" ) == QLatin1String( "1" );
    return !contains_.isEmpty() || !absent_.isEmpty();
}

// ---------------------------------------------------- project-surface-trigger

SApplyResult SProjectSurfaceTriggerAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "project-surface-trigger: no main window";
        return { false, nullptr };
    }
    if( !win->triggerProjectSurface( item_ ) ) {
        qWarning().noquote() << "project-surface-trigger: refused -" << item_
                             << "is unknown or disabled";
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SProjectSurfaceTriggerAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "item", item_ );
}

bool SProjectSurfaceTriggerAction::readXml( const QDomElement &elem, int )
{
    item_ = elem.attribute( "item" );
    return !item_.isEmpty();
}

static const bool s_reg_project_settings_verbs = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-project-settings" ),
        []{ return new SAssertProjectSettingsAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-project-settings" ),
        []{ return new SSetProjectSettingsAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-project-surfaces" ),
        []{ return new SAssertProjectSurfacesAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "project-surface-trigger" ),
        []{ return new SProjectSurfaceTriggerAction; } ),
    true );
