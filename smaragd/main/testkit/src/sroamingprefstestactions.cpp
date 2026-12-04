#include "app/testkit/sroamingprefstestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/servicesui/soptions.h"
#include "app/shell/sapplication.h"
#include "app/shell/ssettings.h"
#include "app/shell/svault.h"

#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

namespace {

// A relative spelling is under the case's own output directory (the xproc
// driver's passes share one, and so name the same files).
QString resolveOutPath( const QString &path )
{
    if( path.isEmpty() || QFileInfo( path ).isAbsolute() )
        return path.isEmpty() ? path : QDir::cleanPath( path );
    const QString out = SApplication::app().testOutputDir();
    const QString base = out.isEmpty() ? QDir::currentPath() : out;
    return QDir::cleanPath( QFileInfo( QDir( base ).filePath( path ) )
                                .absoluteFilePath() );
}

// One FIELD of an `a=1|b=2` dump; a null QString when the field is absent,
// which is itself a failure.
QString fieldOf( const QString &desc, const QString &key )
{
    for( const QString &part : desc.split( QLatin1Char( '|' ) ) ) {
        if( part.startsWith( key + QLatin1Char( '=' ) ) )
            return part.mid( key.size() + 1 );
    }
    return QString();
}

const char *const kExactFields[] = {
    "bound", "migrated", "migrationWrites", "groupWrites", "conflictReports",
    "conflicts", "files", "unreadable", "refused",
};

}  // namespace

// --- assert-option ---------------------------------------------------------

SApplyResult SAssertOptionAction::apply( SProject * )
{
    SSettings &st = SSettings::instance();
    const QVariant v = st.value( key_, SOpt::def( key_ ) );
    const QString got = v.metaType().id() == QMetaType::QStringList
                            ? v.toStringList().join( QLatin1Char( ',' ) )
                            : v.toString();
    const QString src = st.sourceOf( key_ );
    QStringList problems;
    if( hasValue_ && got != value_ )
        problems << QString( "expected value '%1', got '%2'" ).arg( value_, got );
    if( !source_.isEmpty() && src != source_ )
        problems << QString( "expected source %1, got %2" ).arg( source_, src );
    if( !problems.isEmpty() ) {
        qWarning().noquote() << "assert-option: FAILED -" << key_ << ":"
                             << problems.join( "; " ) << "|"
                             << st.describeRoaming();
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-option: OK" << key_ << "=" << got
                       << "from" << src;
    return { true, nullptr };
}

void SAssertOptionAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "key", key_ );
    if( hasValue_ ) elem.setAttribute( "value", value_ );
    if( !source_.isEmpty() ) elem.setAttribute( "source", source_ );
}

bool SAssertOptionAction::readXml( const QDomElement &elem, int )
{
    key_      = elem.attribute( "key", QString() );
    hasValue_ = elem.hasAttribute( "value" );
    value_    = elem.attribute( "value", QString() );
    source_   = elem.attribute( "source", QString() );
    const bool sourceOk = source_.isEmpty() || source_ == QLatin1String( "vault" )
                          || source_ == QLatin1String( "ini" )
                          || source_ == QLatin1String( "default" );
    return !key_.isEmpty() && ( hasValue_ || !source_.isEmpty() ) && sourceOk;
}

static const bool s_reg_assert_option = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-option" ),
        []{ return new SAssertOptionAction; } ), true );

// --- assert-roaming-prefs --------------------------------------------------

QStringList SAssertRoamingPrefsAction::knownAttributes() const
{
    QStringList a;
    for( const char *f : kExactFields ) a << QLatin1String( f );
    a << QStringLiteral( "root" ) << QStringLiteral( "contains" )
      << QStringLiteral( "absent" );
    return a;
}

SApplyResult SAssertRoamingPrefsAction::apply( SProject * )
{
    const QString desc = SSettings::instance().describeRoaming();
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
            const QString got = fieldOf( desc, key );
            const QString expected = resolveOutPath( want );
            if( got != expected )
                problems << QString( "expected root=%1, got %2" ).arg( expected, got );
        } else {
            const QString got = fieldOf( desc, key );
            if( got.isNull() || got != want )
                problems << QString( "expected %1=%2, got %3" )
                                .arg( key, want, got.isNull() ? "(no field)" : got );
        }
    }
    if( !problems.isEmpty() ) {
        qWarning().noquote() << "assert-roaming-prefs: FAILED -"
                             << problems.join( "; " ) << "in" << desc;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-roaming-prefs: OK" << desc;
    return { true, nullptr };
}

void SAssertRoamingPrefsAction::writeXml( QDomElement &elem ) const
{
    for( auto it = want_.constBegin(); it != want_.constEnd(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertRoamingPrefsAction::readXml( const QDomElement &elem, int )
{
    want_.clear();
    for( const QString &a : knownAttributes() )
        if( elem.hasAttribute( a ) ) want_.insert( a, elem.attribute( a ) );
    return !want_.isEmpty();
}

static const bool s_reg_assert_roaming_prefs = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-roaming-prefs" ),
        []{ return new SAssertRoamingPrefsAction; } ), true );

// --- vault-sync-deliver ----------------------------------------------------

SApplyResult SVaultSyncDeliverAction::apply( SProject * )
{
    SVault &vault = SVault::instance();
    if( !vault.isPresent() ) {
        qWarning().noquote() << "vault-sync-deliver: no open vault -"
                             << vault.describe();
        return { false, nullptr };
    }
    const QString root = QDir::cleanPath( vault.root() );
    const QString dest = QDir::cleanPath( QDir( root ).filePath( to_ ) );
    if( QFileInfo( to_ ).isAbsolute()
        || !dest.startsWith( root + QLatin1Char( '/' ) ) ) {
        qWarning().noquote() << "vault-sync-deliver: refused -" << to_
                             << "is not inside the vault" << root;
        return { false, nullptr };
    }
    const QString src = resolveOutPath( from_ );
    QFile in( src );
    if( !in.open( QIODevice::ReadOnly ) ) {
        qWarning().noquote() << "vault-sync-deliver: cannot read" << src;
        return { false, nullptr };
    }
    const QByteArray bytes = in.readAll();
    QDir().mkpath( QFileInfo( dest ).absolutePath() );
    QSaveFile out( dest );
    if( !out.open( QIODevice::WriteOnly ) || out.write( bytes ) != bytes.size()
        || !out.commit() ) {
        qWarning().noquote() << "vault-sync-deliver: cannot write" << dest;
        return { false, nullptr };
    }
    qDebug().noquote() << "vault-sync-deliver:" << src << "->" << dest
                       << bytes.size() << "bytes";
    return { true, nullptr };
}

void SVaultSyncDeliverAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "from", from_ );
    elem.setAttribute( "to", to_ );
}

bool SVaultSyncDeliverAction::readXml( const QDomElement &elem, int )
{
    from_ = elem.attribute( "from", QString() );
    to_   = elem.attribute( "to", QString() );
    return !from_.isEmpty() && !to_.isEmpty();
}

static const bool s_reg_vault_sync_deliver = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "vault-sync-deliver" ),
        []{ return new SVaultSyncDeliverAction; } ), true );
