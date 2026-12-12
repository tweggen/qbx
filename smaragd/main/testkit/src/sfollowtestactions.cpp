#include "app/testkit/sfollowtestactions.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"
#include <QApplication>
#include <QDebug>
#include <QDomElement>

// Through the SHELL: testkit may not include app/timeline (testkit CONTRACT
// inv. 5), the same route wheel-scroll and assert-view-playhead take.
static SMainWindow *mainWindow_()
{
    for( QWidget *w : QApplication::topLevelWidgets() ) {
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    }
    return nullptr;
}

// --- advance-locator ---------------------------------------------------------

SApplyResult SAdvanceLocatorAction::apply( SProject * /*project*/ )
{
    SApplication &app = SApplication::app();
    if( app.isPlaying() || app.isRecordingActive() ) {
        qWarning() << "advance-locator: REJECTED, the transport is running and"
                      " the audio thread owns the locator";
        return { false, nullptr };
    }
    // The arranger must exist for its followLocator slot to be connected.
    SMainWindow *win = mainWindow_();
    if( win ) win->ensureViewShell();
    offset_t to = position_;
    if( viewFraction_ >= 0.0 ) {
        if( !win || !win->arrangerViewFrameAt( viewFraction_, to ) ) {
            qWarning() << "advance-locator: viewFraction needs an arranger";
            return { false, nullptr };
        }
        if( to <= app.getGlobalLocatorPos() ) {
            qWarning() << "advance-locator: REJECTED, viewFraction" << viewFraction_
                       << "is frame" << (qlonglong) to << ", not ahead of the locator at"
                       << (qlonglong) app.getGlobalLocatorPos();
            return { false, nullptr };
        }
        qDebug() << "advance-locator: viewFraction" << viewFraction_ << "-> frame"
                 << (qlonglong) to;
    }
    app.tkPumpLocatorTo( to );
    return { true, nullptr };
}

void SAdvanceLocatorAction::writeXml( QDomElement &elem ) const
{
    if( viewFraction_ >= 0.0 )
        elem.setAttribute( "viewFraction", QString::number( viewFraction_ ) );
    else
        elem.setAttribute( "position", QString::number( (qlonglong) position_ ) );
}

bool SAdvanceLocatorAction::readXml( const QDomElement &elem, int /*version*/ )
{
    if( elem.hasAttribute( "viewFraction" ) ) {
        bool ok = false;
        const double f = elem.attribute( "viewFraction" ).toDouble( &ok );
        if( !ok || f < 0.0 || f > 1.0 ) {
            qWarning() << "advance-locator: viewFraction must be 0..1, got"
                       << elem.attribute( "viewFraction" );
            return false;
        }
        viewFraction_ = f;
        return true;
    }
    bool ok = false;
    const qlonglong p = elem.attribute( "position", "0" ).toLongLong( &ok );
    if( !ok || p < 0 ) {
        qWarning() << "advance-locator: position must be a frame >= 0, got"
                   << elem.attribute( "position" );
        return false;
    }
    position_ = (offset_t) p;
    return true;
}

// --- advance-follow-clock ----------------------------------------------------

SApplyResult SAdvanceFollowClockAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "advance-follow-clock: no main window";
        return { false, nullptr };
    }
    if( !win->advanceArrangerFollowClock( ms_ ) ) {
        qWarning() << "advance-follow-clock: no arranger";
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAdvanceFollowClockAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "ms", QString::number( ms_ ) );
}

bool SAdvanceFollowClockAction::readXml( const QDomElement &elem, int /*version*/ )
{
    bool ok = false;
    const qlonglong v = elem.attribute( "ms", "0" ).toLongLong( &ok );
    if( !ok || v < 0 ) {
        qWarning() << "advance-follow-clock: ms must be >= 0, got"
                   << elem.attribute( "ms" );
        return false;
    }
    ms_ = (qint64) v;
    return true;
}

// --- assert-follow -------------------------------------------------------------

SApplyResult SAssertFollowAction::apply( SProject * /*project*/ )
{
    SMainWindow *win = mainWindow_();
    if( !win ) {
        qWarning() << "assert-follow: no main window";
        return { false, nullptr };
    }
    const QString got = win->describeArrangerFollow();
    if( got.isEmpty() ) {
        qWarning() << "assert-follow: no arranger";
        return { false, nullptr };
    }
    if( !contains_.isEmpty() && !got.contains( contains_ ) ) {
        qWarning().noquote() << "assert-follow FAILED: follow reports"
                             << ( "\"" + got + "\"" ) << "which lacks"
                             << ( "\"" + contains_ + "\"" );
        return { false, nullptr };
    }
    if( !absent_.isEmpty() && got.contains( absent_ ) ) {
        qWarning().noquote() << "assert-follow FAILED: follow reports"
                             << ( "\"" + got + "\"" ) << "which contains"
                             << ( "\"" + absent_ + "\"" );
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-follow: OK -" << ( "\"" + got + "\"" );
    return { true, nullptr };
}

void SAssertFollowAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertFollowAction::readXml( const QDomElement &elem, int /*version*/ )
{
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    if( contains_.isEmpty() && absent_.isEmpty() ) {
        qWarning() << "assert-follow: needs contains= or absent=";
        return false;
    }
    return true;
}

static const bool s_reg_followtest = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "advance-locator" ),
        [] { return new SAdvanceLocatorAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "advance-follow-clock" ),
        [] { return new SAdvanceFollowClockAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-follow" ),
        [] { return new SAssertFollowAction; } ),
    true );
