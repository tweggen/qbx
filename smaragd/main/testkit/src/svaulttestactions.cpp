#include "app/testkit/svaulttestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/servicesui/soptionsdialog.h"
#include "app/servicesui/svaultdialog.h"
#include "app/shell/sapplication.h"
#include "app/shell/svault.h"

#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QFileInfo>

namespace {

// A relative spelling names a folder inside the case's own output directory,
// so a case never writes beside the sources (and the xproc driver's passes,
// which share one output directory, name the same folders).
QString resolveCasePath( const QString &path )
{
    if( path.isEmpty() || QFileInfo( path ).isAbsolute() )
        return path.isEmpty() ? path : QDir::cleanPath( path );
    const QString out = SApplication::app().testOutputDir();
    const QString base = out.isEmpty() ? QDir::currentPath() : out;
    return QDir::cleanPath( QFileInfo( QDir( base ).filePath( path ) )
                                .absoluteFilePath() );
}

// One FIELD of an `a=1|b=2` dump; a null QString when the field is absent,
// which is itself a failure: a field that stopped being dumped must not read
// as one that agrees.
QString vaultFieldOf( const QString &desc, const QString &key )
{
    for( const QString &part : desc.split( QLatin1Char( '|' ) ) ) {
        if( part.startsWith( key + QLatin1Char( '=' ) ) )
            return part.mid( key.size() + 1 );
    }
    return QString();
}

// The exact-field attributes, in the order describe() writes them.
const char *const kExactFields[] = {
    "state", "source", "id", "idValid", "format", "configured", "created",
    "idWrites", "formatWrites", "asks", "declined",
};

}  // namespace

// --- assert-vault ----------------------------------------------------------

QStringList SAssertVaultAction::knownAttributes() const
{
    QStringList a;
    for( const char *f : kExactFields ) a << QLatin1String( f );
    a << QStringLiteral( "root" ) << QStringLiteral( "proposalName" )
      << QStringLiteral( "contains" ) << QStringLiteral( "absent" );
    return a;
}

SApplyResult SAssertVaultAction::apply( SProject * )
{
    const QString desc = SVault::instance().describe();
    QStringList problems;

    for( auto it = want_.constBegin(); it != want_.constEnd(); ++it ) {
        const QString &key = it.key();
        const QString &want = it.value();
        if( key == QLatin1String( "contains" ) ) {
            if( !desc.contains( want ) )
                problems << QString( "expected to contain '%1'" ).arg( want );
        } else if( key == QLatin1String( "absent" ) ) {
            if( desc.contains( want ) )
                problems << QString( "expected NOT to contain '%1'" ).arg( want );
        } else if( key == QLatin1String( "root" ) ) {
            const QString got = vaultFieldOf( desc, key );
            const QString expected = resolveCasePath( want );
            if( got != expected )
                problems << QString( "expected root=%1, got %2" ).arg( expected, got );
        } else if( key == QLatin1String( "proposalName" ) ) {
            const QString got =
                QFileInfo( vaultFieldOf( desc, QStringLiteral( "proposal" ) ) ).fileName();
            if( got != want )
                problems << QString( "expected the proposal's folder name '%1', "
                                     "got '%2'" ).arg( want, got );
        } else {
            const QString got = vaultFieldOf( desc, key );
            if( got.isNull() || got != want )
                problems << QString( "expected %1=%2, got %3" )
                                .arg( key, want, got.isNull() ? "(no field)" : got );
        }
    }

    if( !problems.isEmpty() ) {
        qWarning().noquote() << "assert-vault: FAILED -" << problems.join( "; " )
                             << "in" << desc;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-vault: OK" << desc;
    return { true, nullptr };
}

void SAssertVaultAction::writeXml( QDomElement &elem ) const
{
    for( auto it = want_.constBegin(); it != want_.constEnd(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertVaultAction::readXml( const QDomElement &elem, int )
{
    want_.clear();
    for( const QString &a : knownAttributes() )
        if( elem.hasAttribute( a ) ) want_.insert( a, elem.attribute( a ) );
    // One at least, or the verb asserts nothing (the assert-recorded-clip
    // minClips lesson: an attribute nobody reads is a check that is not there).
    return !want_.isEmpty();
}

static const bool s_reg_assert_vault = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-vault" ),
        []{ return new SAssertVaultAction; } ), true );

// --- request-vault ---------------------------------------------------------

SApplyResult SRequestVaultAction::apply( SProject * )
{
    const bool open = SVaultDialog::request( nullptr );
    qDebug().noquote() << "request-vault:" << ( open ? "open" : "no vault" )
                       << SVault::instance().describe();
    if( !expect_.isEmpty() && expect_ != QLatin1String( open ? "1" : "0" ) ) {
        qWarning().noquote() << "request-vault: FAILED - expected" << expect_
                             << "got" << ( open ? "1" : "0" );
        return { false, nullptr };
    }
    return { true, nullptr };
}

void SRequestVaultAction::writeXml( QDomElement &elem ) const
{
    if( !expect_.isEmpty() ) elem.setAttribute( "expect", expect_ );
}

bool SRequestVaultAction::readXml( const QDomElement &elem, int )
{
    expect_ = elem.attribute( "expect", QString() );
    return expect_.isEmpty() || expect_ == QLatin1String( "0" )
           || expect_ == QLatin1String( "1" );
}

static const bool s_reg_request_vault = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "request-vault" ),
        []{ return new SRequestVaultAction; } ), true );

// --- set-vault-path --------------------------------------------------------

SApplyResult SSetVaultPathAction::apply( SProject * )
{
    SVault &vault = SVault::instance();
    const QString why = path_.isEmpty() ? vault.forget()
                                        : vault.choose( resolveCasePath( path_ ) );
    if( !why.isEmpty() ) {
        qWarning().noquote() << "set-vault-path: refused -" << why;
        return { false, nullptr };
    }
    qDebug().noquote() << "set-vault-path:" << vault.describe();
    return { true, nullptr };
}

void SSetVaultPathAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
}

bool SSetVaultPathAction::readXml( const QDomElement &elem, int )
{
    path_ = elem.attribute( "path", QString() );
    return true;
}

static const bool s_reg_set_vault_path = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-vault-path" ),
        []{ return new SSetVaultPathAction; } ), true );

// --- assert-vault-options --------------------------------------------------

SApplyResult SAssertVaultOptionsAction::apply( SProject * )
{
    // Never shown: a qxa run on Windows uses the real platform plugin.
    SOptionsDialog dialog( nullptr );
    const QString desc = dialog.describeVaultPage();
    QStringList problems;
    if( !contains_.isEmpty() && !desc.contains( contains_ ) )
        problems << QString( "expected to contain '%1'" ).arg( contains_ );
    if( !absent_.isEmpty() && desc.contains( absent_ ) )
        problems << QString( "expected NOT to contain '%1'" ).arg( absent_ );
    if( !problems.isEmpty() ) {
        qWarning().noquote() << "assert-vault-options: FAILED -"
                             << problems.join( "; " ) << "in" << desc;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-vault-options: OK" << desc;
    return { true, nullptr };
}

void SAssertVaultOptionsAction::writeXml( QDomElement &elem ) const
{
    if( !contains_.isEmpty() ) elem.setAttribute( "contains", contains_ );
    if( !absent_.isEmpty() )   elem.setAttribute( "absent", absent_ );
}

bool SAssertVaultOptionsAction::readXml( const QDomElement &elem, int )
{
    contains_ = elem.attribute( "contains", QString() );
    absent_   = elem.attribute( "absent", QString() );
    return !contains_.isEmpty() || !absent_.isEmpty();
}

static const bool s_reg_assert_vault_options = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-vault-options" ),
        []{ return new SAssertVaultOptionsAction; } ), true );

// --- vault-options-press ---------------------------------------------------

SApplyResult SVaultOptionsPressAction::apply( SProject * )
{
    SOptionsDialog dialog( nullptr );
    const QString why = dialog.pressVaultButton( button_ );
    if( !why.isEmpty() ) {
        qWarning().noquote() << "vault-options-press: refused -" << why;
        return { false, nullptr };
    }
    qDebug().noquote() << "vault-options-press:" << button_ << "->"
                       << dialog.describeVaultPage();
    return { true, nullptr };
}

void SVaultOptionsPressAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "button", button_ );
}

bool SVaultOptionsPressAction::readXml( const QDomElement &elem, int )
{
    button_ = elem.attribute( "button", QString() );
    return button_ == QLatin1String( "choose" )
           || button_ == QLatin1String( "forget" );
}

static const bool s_reg_vault_options_press = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "vault-options-press" ),
        []{ return new SVaultOptionsPressAction; } ), true );
