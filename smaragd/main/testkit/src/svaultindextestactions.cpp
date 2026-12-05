#include "app/testkit/svaultindextestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/shell/svaultindex.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QDomElement>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <algorithm>

namespace {

QString fieldOf( const QString &desc, const QString &key )
{
    for( const QString &part : desc.split( QLatin1Char( '|' ) ) )
        if( part.startsWith( key + QLatin1Char( '=' ) ) )
            return part.mid( key.size() + 1 );
    return QString();
}

const char *const kFields[] = {
    "active", "files", "hashed", "pending", "items", "duplicates", "conflicts",
    "sidecars", "orphanSidecars", "repaired", "rehashes", "sidecarWrites",
    "indexOutsideVault",
    // Plan 59 V2 (QBX-359): hashes made on demand by a resolution, references
    // resolved, and refused size matches with other bytes.
    "onDemand", "resolves", "mismatches",
    // QBX-367: stray sidecars merged and removed; the sidecars the index
    // read, ';'-separated and sorted (exact, like every field here).
    "strayMerges", "sidecarPaths",
};

QStringList sortedList( const QString &s, QChar sep )
{
    QStringList l = s.split( sep, Qt::SkipEmptyParts );
    for( QString &x : l ) x = x.trimmed();
    l.removeAll( QString() );
    std::sort( l.begin(), l.end() );
    return l;
}

// Below the case's output dir only: a test never stages files elsewhere.
QString casePath( const QString &rel, QString *why )
{
    if( rel.isEmpty() || QFileInfo( rel ).isAbsolute()
        || rel.split( QLatin1Char( '/' ) ).contains( QStringLiteral( ".." ) ) ) {
        *why = QStringLiteral( "'%1' must be relative, below the test output dir" ).arg( rel );
        return QString();
    }
    const QString out = SApplication::app().testOutputDir();
    if( out.isEmpty() ) {
        *why = QStringLiteral( "no test output dir" );
        return QString();
    }
    return QDir( out ).filePath( rel );
}

}  // namespace

// --- rescan-vault ----------------------------------------------------------

SApplyResult SRescanVaultAction::apply( SProject * )
{
    SVaultIndex &idx = SVaultIndex::instance();
    if( !idx.isActive() ) {
        qWarning().noquote() << "rescan-vault: no vault index is active";
        return { false, nullptr };
    }
    if( !holdHashing_.isEmpty() )
        idx.setHashingHeld( holdHashing_ == QLatin1String( "1" ) );
    idx.rescan();
    if( wait_ && !idx.waitIdle( timeoutMs_ ) ) {
        qWarning().noquote() << "rescan-vault: FAILED - not idle after"
                             << timeoutMs_ << "ms:" << idx.describe();
        return { false, nullptr };
    }
    qDebug().noquote() << "rescan-vault:" << idx.describe();
    return { true, nullptr };
}

void SRescanVaultAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "wait", wait_ ? "1" : "0" );
    elem.setAttribute( "timeoutMs", timeoutMs_ );
    if( !holdHashing_.isEmpty() ) elem.setAttribute( "holdHashing", holdHashing_ );
}

bool SRescanVaultAction::readXml( const QDomElement &elem, int )
{
    wait_ = elem.attribute( "wait", "1" ) != QLatin1String( "0" );
    timeoutMs_ = elem.attribute( "timeoutMs", "60000" ).toInt();
    holdHashing_ = elem.attribute( "holdHashing" );
    if( !holdHashing_.isEmpty() && holdHashing_ != QLatin1String( "0" )
        && holdHashing_ != QLatin1String( "1" ) )
        return false;
    // Held, the queue never empties: waiting for it would only time out.
    if( holdHashing_ == QLatin1String( "1" ) && wait_ ) return false;
    return timeoutMs_ > 0;
}

static const bool s_reg_rescan_vault = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "rescan-vault" ),
        []{ return new SRescanVaultAction; } ), true );

// --- assert-vault-index ----------------------------------------------------

QStringList SAssertVaultIndexAction::knownAttributes() const
{
    QStringList a;
    for( const char *f : kFields ) a << QLatin1String( f );
    a << QStringLiteral( "path" ) << QStringLiteral( "hash" )
      << QStringLiteral( "indexed" ) << QStringLiteral( "sameAs" )
      << QStringLiteral( "tags" ) << QStringLiteral( "note" )
      << QStringLiteral( "paths" )
      << QStringLiteral( "contains" ) << QStringLiteral( "absent" )
      << QStringLiteral( "idle" ) << QStringLiteral( "timeoutMs" );
    return a;
}

QStringList SAssertVaultIndexAction::check_() const
{
    const SVaultIndex &idx = SVaultIndex::instance();
    const QString desc = idx.describe();
    QStringList problems;
    const bool hasPath = want_.contains( QStringLiteral( "path" ) );
    const QString path = want_.value( QStringLiteral( "path" ) );

    for( auto it = want_.constBegin(); it != want_.constEnd(); ++it ) {
        const QString &key = it.key();
        const QString &want = it.value();
        if( key == QLatin1String( "path" ) || key == QLatin1String( "idle" )
            || key == QLatin1String( "timeoutMs" ) )
            continue;
        if( key == QLatin1String( "contains" ) ) {
            if( !desc.contains( want ) )
                problems << QString( "expected to contain '%1'" ).arg( want );
        } else if( key == QLatin1String( "absent" ) ) {
            if( desc.contains( want ) )
                problems << QString( "expected NOT to contain '%1'" ).arg( want );
        } else if( key == QLatin1String( "hash" ) && hasPath ) {
            const QString got = idx.hashOf( path );
            if( got != want )
                problems << QString( "expected %1 hash=%2, got '%3'" ).arg( path, want, got );
        } else if( key == QLatin1String( "indexed" ) ) {
            const bool got = idx.contains( path );
            if( got != ( want == QLatin1String( "1" ) ) )
                problems << QString( "expected %1 indexed=%2, got %3" )
                                .arg( path, want ).arg( got ? 1 : 0 );
        } else if( key == QLatin1String( "sameAs" ) ) {
            const QString a = idx.hashOf( path ), b = idx.hashOf( want );
            if( a.isEmpty() || a != b )
                problems << QString( "expected %1 and %2 to share a hash, got '%3' "
                                     "and '%4'" ).arg( path, want, a, b );
        } else if( key == QLatin1String( "tags" ) ) {
            const QString h = hasPath ? idx.hashOf( path )
                                      : want_.value( QStringLiteral( "hash" ) );
            const QString got = idx.tagsOf( h ).join( QLatin1Char( ',' ) );
            const QString exp = sortedList( want, QLatin1Char( ',' ) ).join( QLatin1Char( ',' ) );
            if( h.isEmpty() || got != exp )
                problems << QString( "expected tags '%1' on %2, got '%3'" )
                                .arg( exp, hasPath ? path : h, got );
        } else if( key == QLatin1String( "note" ) ) {
            // QBX-367. Exact; `\n` in the attribute stands for a newline.
            const QString h = hasPath ? idx.hashOf( path )
                                      : want_.value( QStringLiteral( "hash" ) );
            const QString got = idx.noteOf( h );
            QString exp = want;
            exp.replace( QStringLiteral( "\\n" ), QStringLiteral( "\n" ) );
            if( h.isEmpty() || got != exp )
                problems << QString( "expected note '%1' on %2, got '%3'" )
                                .arg( exp, hasPath ? path : h, got );
        } else if( key == QLatin1String( "paths" ) ) {
            const QString got = idx.pathsOf( want_.value( QStringLiteral( "hash" ) ) )
                                    .join( QLatin1Char( ';' ) );
            const QString exp = sortedList( want, QLatin1Char( ';' ) ).join( QLatin1Char( ';' ) );
            if( got != exp )
                problems << QString( "expected paths '%1', got '%2'" ).arg( exp, got );
        } else if( key == QLatin1String( "hash" ) ) {
            // A hash without a path only selects for paths/tags.
            if( !want_.contains( QStringLiteral( "paths" ) )
                && !want_.contains( QStringLiteral( "tags" ) )
                && !want_.contains( QStringLiteral( "note" ) ) )
                problems << QStringLiteral( "hash= without path= needs paths=, tags= or note=" );
        } else {
            const QString got = fieldOf( desc, key );
            if( got.isNull() || got != want )
                problems << QString( "expected %1=%2, got %3" )
                                .arg( key, want, got.isNull() ? "(no field)" : got );
        }
    }
    return problems;
}

SApplyResult SAssertVaultIndexAction::apply( SProject * )
{
    SVaultIndex &idx = SVaultIndex::instance();
    const int timeoutMs = want_.value( QStringLiteral( "timeoutMs" ), "0" ).toInt();
    if( want_.value( QStringLiteral( "idle" ) ) == QLatin1String( "1" ) )
        idx.waitIdle( std::max( timeoutMs, 60000 ) );

    QElapsedTimer t;
    t.start();
    QStringList problems = check_();
    while( !problems.isEmpty() && t.elapsed() < timeoutMs ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 20 );
        QThread::msleep( 5 );
        problems = check_();
    }
    if( !problems.isEmpty() ) {
        qWarning().noquote() << "assert-vault-index: FAILED -" << problems.join( "; " )
                             << "in" << idx.describe();
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-vault-index: OK after" << t.elapsed() << "ms"
                       << idx.describe();
    return { true, nullptr };
}

void SAssertVaultIndexAction::writeXml( QDomElement &elem ) const
{
    for( auto it = want_.constBegin(); it != want_.constEnd(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertVaultIndexAction::readXml( const QDomElement &elem, int )
{
    want_.clear();
    for( const QString &a : knownAttributes() )
        if( elem.hasAttribute( a ) ) want_.insert( a, elem.attribute( a ) );
    // Something to check beyond the selectors and the timing knobs.
    QMap<QString, QString> checks = want_;
    checks.remove( QStringLiteral( "path" ) );
    checks.remove( QStringLiteral( "idle" ) );
    checks.remove( QStringLiteral( "timeoutMs" ) );
    if( checks.isEmpty() ) return false;
    // Per-path checks need the path.
    for( const char *k : { "indexed", "sameAs" } )
        if( want_.contains( QLatin1String( k ) ) && !want_.contains( QStringLiteral( "path" ) ) )
            return false;
    return true;
}

static const bool s_reg_assert_vault_index = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-vault-index" ),
        []{ return new SAssertVaultIndexAction; } ), true );

// --- tag-vault-item --------------------------------------------------------

SApplyResult STagVaultItemAction::apply( SProject * )
{
    const QString why = SVaultIndex::instance().writeSidecar(
        path_, tags_.split( QLatin1Char( ',' ), Qt::SkipEmptyParts ), note_ );
    if( !why.isEmpty() ) {
        qWarning().noquote() << "tag-vault-item: refused -" << why;
        return { false, nullptr };
    }
    qDebug().noquote() << "tag-vault-item:" << path_ << tags_;
    return { true, nullptr };
}

void STagVaultItemAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
    elem.setAttribute( "tags", tags_ );
    if( !note_.isEmpty() ) elem.setAttribute( "note", note_ );
}

bool STagVaultItemAction::readXml( const QDomElement &elem, int )
{
    path_ = elem.attribute( "path" );
    tags_ = elem.attribute( "tags" );
    note_ = elem.attribute( "note" );
    return !path_.isEmpty();
}

static const bool s_reg_tag_vault_item = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "tag-vault-item" ),
        []{ return new STagVaultItemAction; } ), true );

// --- test-file-op ----------------------------------------------------------

SApplyResult STestFileOpAction::apply( SProject * )
{
    QString why;
    const QString from = casePath( path_, &why );
    QString to;
    if( why.isEmpty() && ( op_ == QLatin1String( "rename" ) || op_ == QLatin1String( "copy" ) ) )
        to = casePath( to_, &why );
    bool ok = why.isEmpty();
    if( ok ) {
        if( !to.isEmpty() ) QDir().mkpath( QFileInfo( to ).absolutePath() );
        if( op_ == QLatin1String( "rename" ) ) {
            ok = QFile::rename( from, to );
        } else if( op_ == QLatin1String( "copy" ) ) {
            ok = QFile::copy( from, to );
        } else if( op_ == QLatin1String( "remove" ) ) {
            ok = QFile::remove( from );
        } else if( op_ == QLatin1String( "append" ) ) {
            QFile f( from );
            ok = f.open( QIODevice::Append ) && f.write( text_.toUtf8() ) == text_.toUtf8().size();
        }
        if( !ok ) why = QStringLiteral( "the file operation failed" );
    }
    if( !ok ) {
        qWarning().noquote() << "test-file-op:" << op_ << path_ << to_ << "refused -" << why;
        return { false, nullptr };
    }
    qDebug().noquote() << "test-file-op:" << op_ << path_ << to_;
    return { true, nullptr };
}

void STestFileOpAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "op", op_ );
    elem.setAttribute( "path", path_ );
    if( !to_.isEmpty() )   elem.setAttribute( "to", to_ );
    if( !text_.isEmpty() ) elem.setAttribute( "text", text_ );
}

bool STestFileOpAction::readXml( const QDomElement &elem, int )
{
    op_   = elem.attribute( "op" );
    path_ = elem.attribute( "path" );
    to_   = elem.attribute( "to" );
    text_ = elem.attribute( "text" );
    if( path_.isEmpty() ) return false;
    if( op_ == QLatin1String( "rename" ) || op_ == QLatin1String( "copy" ) )
        return !to_.isEmpty();
    if( op_ == QLatin1String( "append" ) ) return !text_.isEmpty();
    return op_ == QLatin1String( "remove" );
}

static const bool s_reg_test_file_op = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "test-file-op" ),
        []{ return new STestFileOpAction; } ), true );
