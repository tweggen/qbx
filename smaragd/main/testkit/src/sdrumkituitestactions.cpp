#include "app/testkit/sdrumkituitestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/mediabrowser/smediabrowserpanel.h"
#include "app/shell/sdrumkitreportdialog.h"
#include "app/shell/sdrumkitui.h"
#include "app/shell/smainwindow.h"

#include <QApplication>
#include <QDebug>
#include <QDomElement>
#include <QElapsedTimer>
#include <QThread>

// The test verbs of "Build drum kit from folder…" (QBX-351 stage 3). See the
// header.

namespace {

// The dock's panel, under the main window (the media-browser verbs' route,
// without a new SMainWindow entry point: the panel is the oracle here).
SMediaBrowserPanel *panel()
{
    for( QWidget *w : QApplication::topLevelWidgets() )
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) )
            return win->findChild<SMediaBrowserPanel *>();
    return nullptr;
}

// Wait for the panel to go idle (its listing arrives on a pool thread): the
// row must be THERE before its menu is opened. Never a fixed sleep.
bool waitIdle( SMediaBrowserPanel *p, int timeoutMs = 5000 )
{
    QElapsedTimer t;
    t.start();
    for( ;; ) {
        QCoreApplication::processEvents();
        if( !p->isBusy() ) return true;
        if( t.elapsed() > timeoutMs ) {
            qWarning() << "media browser: still busy after" << timeoutMs << "ms";
            return false;
        }
        QThread::msleep( 2 );
    }
}

bool checkSubstrings( const QString &verb, const QString &text, const QString &contains,
                      const QString &absent )
{
    if( !contains.isEmpty() && !text.contains( contains ) ) {
        qWarning().noquote() << verb << "FAILED: missing" << contains << "in:\n" << text;
        return false;
    }
    if( !absent.isEmpty() && text.contains( absent ) ) {
        qWarning().noquote() << verb << "FAILED: found" << absent << "in:\n" << text;
        return false;
    }
    return true;
}

}  // namespace

// ============================================================ drum-kit-queue ==

QStringList SDrumKitQueueAction::knownAttributes() const
{
    return { QStringLiteral( "folder" ), QStringLiteral( "answer" ), QStringLiteral( "reset" ) };
}

SApplyResult SDrumKitQueueAction::apply( SProject * )
{
    if( reset_ ) sdrumkitui::resetSeams();
    if( hasFolder_ ) sdrumkitui::queueFolder( folder_ );
    if( answer_ == QLatin1String( "yes" ) ) sdrumkitui::queueReplaceAnswer( true );
    else if( answer_ == QLatin1String( "no" ) ) sdrumkitui::queueReplaceAnswer( false );
    return { true, nullptr };
}

void SDrumKitQueueAction::writeXml( QDomElement &elem ) const
{
    if( hasFolder_ ) elem.setAttribute( "folder", folder_ );
    if( !answer_.isEmpty() ) elem.setAttribute( "answer", answer_ );
    if( reset_ ) elem.setAttribute( "reset", QString::number( reset_ ) );
}

bool SDrumKitQueueAction::readXml( const QDomElement &elem, int )
{
    hasFolder_ = elem.hasAttribute( "folder" );
    folder_    = elem.attribute( "folder" );
    answer_    = elem.attribute( "answer" );
    reset_     = elem.attribute( "reset", "0" ).toInt();
    if( !answer_.isEmpty() && answer_ != QLatin1String( "yes" ) && answer_ != QLatin1String( "no" ) ) {
        qWarning().noquote() << "drum-kit-queue: answer must be yes or no, not" << answer_;
        return false;
    }
    return true;
}

// ==================================================== assert-drum-kit-report ==

QStringList SAssertDrumKitReportAction::knownAttributes() const
{
    return { QStringLiteral( "open" ),     QStringLiteral( "contains" ), QStringLiteral( "absent" ),
             QStringLiteral( "asked" ),    QStringLiteral( "question" ), QStringLiteral( "message" ) };
}

SApplyResult SAssertDrumKitReportAction::apply( SProject * )
{
    SDrumKitReportDialog *d = SDrumKitReportDialog::current();
    if( open_ >= 0 && ( d != nullptr ) != ( open_ != 0 ) ) {
        qWarning().noquote() << "assert-drum-kit-report FAILED: open is" << ( d ? 1 : 0 ) << "expected"
                             << open_;
        return { false, nullptr };
    }
    if( !contains_.isEmpty() || !absent_.isEmpty() ) {
        if( !d ) {
            qWarning() << "assert-drum-kit-report FAILED: no report dialog is open";
            return { false, nullptr };
        }
        if( !checkSubstrings( name(), d->describe(), contains_, absent_ ) ) return { false, nullptr };
    }
    const QString q = sdrumkitui::lastQuestion();
    if( asked_ >= 0 && q.isEmpty() == ( asked_ != 0 ) ) {
        qWarning().noquote() << "assert-drum-kit-report FAILED: asked is" << ( q.isEmpty() ? 0 : 1 )
                             << "expected" << asked_ << "| question:" << q;
        return { false, nullptr };
    }
    if( !question_.isEmpty() && !q.contains( question_ ) ) {
        qWarning().noquote() << "assert-drum-kit-report FAILED: the question" << q << "lacks" << question_;
        return { false, nullptr };
    }
    const QString m = sdrumkitui::lastMessage();
    if( !message_.isEmpty() && !m.contains( message_ ) ) {
        qWarning().noquote() << "assert-drum-kit-report FAILED: the message" << m << "lacks" << message_;
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SAssertDrumKitReportAction::writeXml( QDomElement &elem ) const
{
    if( open_ >= 0 ) elem.setAttribute( "open", QString::number( open_ ) );
    if( asked_ >= 0 ) elem.setAttribute( "asked", QString::number( asked_ ) );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() ) elem.setAttribute( "absent", absent_ );
    if( !question_.isEmpty() ) elem.setAttribute( "question", question_ );
    if( !message_.isEmpty() ) elem.setAttribute( "message", message_ );
}

bool SAssertDrumKitReportAction::readXml( const QDomElement &elem, int )
{
    open_     = elem.attribute( "open", "-1" ).toInt();
    asked_    = elem.attribute( "asked", "-1" ).toInt();
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    question_ = elem.attribute( "question" );
    message_  = elem.attribute( "message" );
    if( open_ < 0 && asked_ < 0 && contains_.isEmpty() && absent_.isEmpty() && question_.isEmpty() &&
        message_.isEmpty() ) {
        qWarning() << "assert-drum-kit-report: checks nothing";
        return false;
    }
    return true;
}

// ====================================================== media-browser-menu ==

QStringList SMediaBrowserMenuAction::knownAttributes() const
{
    return { QStringLiteral( "name" ), QStringLiteral( "item" ), QStringLiteral( "expect" ) };
}

SApplyResult SMediaBrowserMenuAction::apply( SProject * )
{
    SMediaBrowserPanel *p = panel();
    if( !p ) {
        qWarning() << "media-browser-menu: no media browser panel";
        return { false, nullptr };
    }
    if( !waitIdle( p ) ) return { false, nullptr };
    bool ok = p->openRowMenuNamed( row_ );
    if( ok && !item_.isEmpty() ) ok = p->triggerRowMenuItem( item_ );
    if( ok != ( expect_ != 0 ) ) {
        qWarning().noquote() << "media-browser-menu FAILED:" << row_ << item_ << "returned" << ok
                             << "expected" << ( expect_ != 0 ) << "| menu:\n"
                             << p->describeRowMenu();
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SMediaBrowserMenuAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "name", row_ );
    if( !item_.isEmpty() ) elem.setAttribute( "item", item_ );
    elem.setAttribute( "expect", QString::number( expect_ ) );
}

bool SMediaBrowserMenuAction::readXml( const QDomElement &elem, int )
{
    row_    = elem.attribute( "name" );
    item_   = elem.attribute( "item" );
    expect_ = elem.attribute( "expect", "1" ).toInt();
    if( row_.isEmpty() ) {
        qWarning() << "media-browser-menu: needs name=";
        return false;
    }
    return true;
}

// ================================================ assert-media-browser-menu ==

QStringList SAssertMediaBrowserMenuAction::knownAttributes() const
{
    return { QStringLiteral( "name" ), QStringLiteral( "contains" ), QStringLiteral( "absent" ) };
}

SApplyResult SAssertMediaBrowserMenuAction::apply( SProject * )
{
    SMediaBrowserPanel *p = panel();
    if( !p ) {
        qWarning() << "assert-media-browser-menu: no media browser panel";
        return { false, nullptr };
    }
    if( !row_.isEmpty() ) {
        if( !waitIdle( p ) ) return { false, nullptr };
        if( !p->openRowMenuNamed( row_ ) ) {
            qWarning().noquote() << "assert-media-browser-menu FAILED: no row named" << row_;
            return { false, nullptr };
        }
    }
    return { checkSubstrings( name(), p->describeRowMenu(), contains_, absent_ ), nullptr };
}

void SAssertMediaBrowserMenuAction::writeXml( QDomElement &elem ) const
{
    if( !row_.isEmpty() ) elem.setAttribute( "name", row_ );
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() ) elem.setAttribute( "absent", absent_ );
}

bool SAssertMediaBrowserMenuAction::readXml( const QDomElement &elem, int )
{
    row_      = elem.attribute( "name" );
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    if( contains_.isEmpty() && absent_.isEmpty() ) {
        qWarning() << "assert-media-browser-menu: needs contains= or absent=";
        return false;
    }
    return true;
}

// ================================================================ registry ==

namespace {
const bool s_registered = [] {
    SActionRegistry &r = SActionRegistry::instance();
    r.registerType( QStringLiteral( "drum-kit-queue" ), [] { return new SDrumKitQueueAction; } );
    r.registerType( QStringLiteral( "assert-drum-kit-report" ),
                    [] { return new SAssertDrumKitReportAction; } );
    r.registerType( QStringLiteral( "media-browser-menu" ), [] { return new SMediaBrowserMenuAction; } );
    r.registerType( QStringLiteral( "assert-media-browser-menu" ),
                    [] { return new SAssertMediaBrowserMenuAction; } );
    return true;
}();
}  // namespace
