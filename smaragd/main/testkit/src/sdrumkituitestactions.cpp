#include "app/testkit/sdrumkituitestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/shell/sdrumkitreportdialog.h"
#include "app/shell/sdrumkitui.h"

#include <QDebug>
#include <QDomElement>

// The test verbs of "Build drum kit from folder…" (QBX-351 stage 3). See the
// header.

namespace {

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
    return { QStringLiteral( "folder" ), QStringLiteral( "answer" ), QStringLiteral( "reset" ),
             QStringLiteral( "destination" ), QStringLiteral( "vaultFolder" ) };
}

SApplyResult SDrumKitQueueAction::apply( SProject * )
{
    if( reset_ ) sdrumkitui::resetSeams();
    if( hasFolder_ ) sdrumkitui::queueFolder( folder_ );
    if( answer_ == QLatin1String( "yes" ) ) sdrumkitui::queueReplaceAnswer( true );
    else if( answer_ == QLatin1String( "no" ) ) sdrumkitui::queueReplaceAnswer( false );
    if( hasDestination_ ) sdrumkitui::queueDestination( destination_ );
    if( hasVaultFolder_ ) sdrumkitui::queueVaultFolder( vaultFolder_ );
    return { true, nullptr };
}

void SDrumKitQueueAction::writeXml( QDomElement &elem ) const
{
    if( hasFolder_ ) elem.setAttribute( "folder", folder_ );
    if( !answer_.isEmpty() ) elem.setAttribute( "answer", answer_ );
    if( reset_ ) elem.setAttribute( "reset", QString::number( reset_ ) );
    if( hasDestination_ ) elem.setAttribute( "destination", destination_ );
    if( hasVaultFolder_ ) elem.setAttribute( "vaultFolder", vaultFolder_ );
}

bool SDrumKitQueueAction::readXml( const QDomElement &elem, int )
{
    hasFolder_ = elem.hasAttribute( "folder" );
    folder_    = elem.attribute( "folder" );
    answer_    = elem.attribute( "answer" );
    reset_     = elem.attribute( "reset", "0" ).toInt();
    hasDestination_ = elem.hasAttribute( "destination" );
    destination_    = elem.attribute( "destination" );
    hasVaultFolder_ = elem.hasAttribute( "vaultFolder" );
    vaultFolder_    = elem.attribute( "vaultFolder" );
    if( hasDestination_ && !destination_.isEmpty() && destination_ != QLatin1String( "project" ) &&
        destination_ != QLatin1String( "vault" ) ) {
        qWarning().noquote() << "drum-kit-queue: destination must be project, vault or \"\", not"
                             << destination_;
        return false;
    }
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
             QStringLiteral( "asked" ),    QStringLiteral( "question" ), QStringLiteral( "message" ),
             QStringLiteral( "destinationAsked" ), QStringLiteral( "chooser" ),
             QStringLiteral( "chooserAbsent" ) };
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
    if( hasDestinationAsked_ && sdrumkitui::lastDestinationAsked() != destinationAsked_ ) {
        qWarning().noquote() << "assert-drum-kit-report FAILED: the destination question was put about"
                             << sdrumkitui::lastDestinationAsked() << "expected" << destinationAsked_;
        return { false, nullptr };
    }
    if( !chooser_.isEmpty() || !chooserAbsent_.isEmpty() ) {
        if( !checkSubstrings( QStringLiteral( "assert-drum-kit-report chooser" ),
                              sdrumkitui::describeChooser(), chooser_, chooserAbsent_ ) )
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
    if( hasDestinationAsked_ ) elem.setAttribute( "destinationAsked", destinationAsked_ );
    if( !chooser_.isEmpty() ) elem.setAttribute( "chooser", chooser_ );
    if( !chooserAbsent_.isEmpty() ) elem.setAttribute( "chooserAbsent", chooserAbsent_ );
}

bool SAssertDrumKitReportAction::readXml( const QDomElement &elem, int )
{
    open_     = elem.attribute( "open", "-1" ).toInt();
    asked_    = elem.attribute( "asked", "-1" ).toInt();
    contains_ = elem.attribute( "contains" );
    absent_   = elem.attribute( "absent" );
    question_ = elem.attribute( "question" );
    message_  = elem.attribute( "message" );
    hasDestinationAsked_ = elem.hasAttribute( "destinationAsked" );
    destinationAsked_    = elem.attribute( "destinationAsked" );
    chooser_             = elem.attribute( "chooser" );
    chooserAbsent_       = elem.attribute( "chooserAbsent" );
    if( open_ < 0 && asked_ < 0 && contains_.isEmpty() && absent_.isEmpty() && question_.isEmpty() &&
        message_.isEmpty() && !hasDestinationAsked_ && chooser_.isEmpty() && chooserAbsent_.isEmpty() ) {
        qWarning() << "assert-drum-kit-report: checks nothing";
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
    return true;
}();
}  // namespace
