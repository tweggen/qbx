#include "app/testkit/svaulttrashtestactions.h"

#include "app/actions/sactionregistry.h"
#include "app/servicesui/svaulttrashdialog.h"
#include "app/shell/sapplication.h"
#include "app/shell/ssettings.h"
#include "app/shell/svaulttrash.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QHash>

namespace {

QString fieldOf( const QString &desc, const QString &key )
{
    for( const QString &part : desc.split( QLatin1Char( '|' ) ) )
        if( part.startsWith( key + QLatin1Char( '=' ) ) )
            return part.mid( key.size() + 1 );
    return QString();
}

// Below the case's output dir only, as test-file-op's paths.
QString caseDir( const QString &rel, QString *why )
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

// rel -> sha256 hex of the bytes, or "" for a folder (spelled with its '/').
using Tree = QMap<QString, QString>;

QHash<QString, Tree> &captures()
{
    static QHash<QString, Tree> c;
    return c;
}

Tree readTree( const QString &dir )
{
    Tree t;
    const QDir base( dir );
    QDirIterator it( dir, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden
                              | QDir::System,
                     QDirIterator::Subdirectories );
    while( it.hasNext() ) {
        const QString abs = it.next();
        const QFileInfo fi( abs );
        const QString rel = base.relativeFilePath( abs );
        if( fi.isDir() ) {
            t.insert( rel + QLatin1Char( '/' ), QString() );
            continue;
        }
        QFile f( abs );
        QCryptographicHash h( QCryptographicHash::Sha256 );
        if( f.open( QIODevice::ReadOnly ) ) h.addData( &f );
        t.insert( rel, QString::fromLatin1( h.result().toHex() ) );
    }
    return t;
}

}  // namespace

// --- vault-trash-gesture ---------------------------------------------------------

SApplyResult SVaultTrashGestureAction::apply( SProject * )
{
    bool answer = false;
    const bool *scripted = nullptr;
    if( !answer_.isEmpty() ) {
        answer = answer_ == QLatin1String( "yes" );
        scripted = &answer;
    }
    QString why;
    const SVaultTrashDialog::Outcome o =
        op_ == QLatin1String( "empty" )
            ? SVaultTrashDialog::emptyTrash( nullptr, scripted, &why )
            : SVaultTrashDialog::deleteItem( nullptr, path_, scripted, &why );
    const QString got = o == SVaultTrashDialog::Outcome::Declined ? QStringLiteral( "declined" )
                        : o == SVaultTrashDialog::Outcome::Done   ? QStringLiteral( "done" )
                                                                  : QStringLiteral( "refused" );
    const bool ok = expect_.isEmpty() ? got != QLatin1String( "refused" ) : got == expect_;
    if( !ok ) {
        qWarning().noquote() << "vault-trash-gesture: FAILED -" << op_ << path_ << "was" << got
                             << ( expect_.isEmpty() ? QString() : QStringLiteral( ", expected " ) + expect_ )
                             << why << "--" << svaulttrash::describe();
        return { false, nullptr };
    }
    qDebug().noquote() << "vault-trash-gesture:" << op_ << path_ << got;
    return { true, nullptr };
}

void SVaultTrashGestureAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "op", op_ );
    if( !path_.isEmpty() ) elem.setAttribute( "path", path_ );
    if( !answer_.isEmpty() ) elem.setAttribute( "answer", answer_ );
    if( !expect_.isEmpty() ) elem.setAttribute( "expect", expect_ );
}

bool SVaultTrashGestureAction::readXml( const QDomElement &elem, int )
{
    op_     = elem.attribute( "op", "delete" );
    path_   = elem.attribute( "path" );
    answer_ = elem.attribute( "answer" );
    expect_ = elem.attribute( "expect" );
    if( op_ != QLatin1String( "delete" ) && op_ != QLatin1String( "empty" ) ) return false;
    if( op_ == QLatin1String( "delete" ) && path_.isEmpty() ) return false;
    if( !answer_.isEmpty() && answer_ != QLatin1String( "yes" ) && answer_ != QLatin1String( "no" ) )
        return false;
    return expect_.isEmpty() || expect_ == QLatin1String( "declined" )
           || expect_ == QLatin1String( "done" ) || expect_ == QLatin1String( "refused" );
}

// --- assert-vault-trash ------------------------------------------------------------

SApplyResult SAssertVaultTrashAction::apply( SProject * )
{
    const QString d = svaulttrash::describe();
    QStringList fails;
    for( const QString &key : { QStringLiteral( "entries" ), QStringLiteral( "moves" ),
                               QStringLiteral( "restores" ), QStringLiteral( "emptied" ),
                               QStringLiteral( "refusals" ), QStringLiteral( "gesture" ) } ) {
        if( !want_.contains( key ) ) continue;
        const QString got = fieldOf( d, key );
        if( got != want_.value( key ) )
            fails << QStringLiteral( "%1=%2, expected %3" ).arg( key, got, want_.value( key ) );
    }
    for( const QString &s : want_.value( "contains" ).split( QLatin1Char( ';' ), Qt::SkipEmptyParts ) )
        if( !d.contains( s ) ) fails << QStringLiteral( "does not contain '%1'" ).arg( s );
    for( const QString &s : want_.value( "absent" ).split( QLatin1Char( ';' ), Qt::SkipEmptyParts ) )
        if( d.contains( s ) ) fails << QStringLiteral( "contains '%1'" ).arg( s );
    if( !fails.isEmpty() ) {
        qWarning().noquote() << "assert-vault-trash: FAILED -" << fails.join( QStringLiteral( "; " ) )
                             << "-- got:" << d;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-vault-trash: PASS -" << d;
    return { true, nullptr };
}

void SAssertVaultTrashAction::writeXml( QDomElement &elem ) const
{
    for( auto it = want_.cbegin(); it != want_.cend(); ++it )
        elem.setAttribute( it.key(), it.value() );
}

bool SAssertVaultTrashAction::readXml( const QDomElement &elem, int )
{
    want_.clear();
    for( const QString &k : knownAttributes() )
        if( elem.hasAttribute( k ) ) want_.insert( k, elem.attribute( k ) );
    return !want_.isEmpty();
}

// --- set-recent-projects -----------------------------------------------------------

SApplyResult SSetRecentProjectsAction::apply( SProject * )
{
    SSettings &s = SSettings::instance();
    for( const QString &p : s.recentProjects() ) s.removeRecentProject( p );
    QStringList list = paths_.split( QLatin1Char( ';' ), Qt::SkipEmptyParts );
    // addRecentProject() puts each at the FRONT: add the oldest first.
    for( auto it = list.crbegin(); it != list.crend(); ++it )
        s.addRecentProject( it->trimmed() );
    qDebug().noquote() << "set-recent-projects:" << s.recentProjects().join( QStringLiteral( ";" ) );
    return { true, nullptr };
}

void SSetRecentProjectsAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "paths", paths_ );
}

bool SSetRecentProjectsAction::readXml( const QDomElement &elem, int )
{
    paths_ = elem.attribute( "paths" );
    return true;
}

// --- capture-file-tree / assert-file-tree --------------------------------------------

SApplyResult SCaptureFileTreeAction::apply( SProject * )
{
    QString why;
    const QString dir = caseDir( dir_, &why );
    if( dir.isEmpty() || !QFileInfo( dir ).isDir() ) {
        qWarning().noquote() << "capture-file-tree: FAILED -"
                             << ( why.isEmpty() ? dir + QStringLiteral( " is not a folder" ) : why );
        return { false, nullptr };
    }
    const Tree t = readTree( dir );
    captures().insert( name_, t );
    qDebug().noquote() << "capture-file-tree:" << name_ << t.size() << "entries below" << dir_;
    return { true, nullptr };
}

void SCaptureFileTreeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "dir", dir_ );
    elem.setAttribute( "name", name_ );
}

bool SCaptureFileTreeAction::readXml( const QDomElement &elem, int )
{
    dir_  = elem.attribute( "dir" );
    name_ = elem.attribute( "name" );
    return !dir_.isEmpty() && !name_.isEmpty();
}

SApplyResult SAssertFileTreeAction::apply( SProject * )
{
    QString why;
    const QString dir = caseDir( dir_, &why );
    if( dir.isEmpty() || !captures().contains( captured_ ) ) {
        qWarning().noquote() << "assert-file-tree: FAILED -"
                             << ( why.isEmpty() ? QStringLiteral( "nothing captured as " ) + captured_ : why );
        return { false, nullptr };
    }
    const QStringList except = except_.split( QLatin1Char( ';' ), Qt::SkipEmptyParts );
    const auto excepted = [&except]( const QString &rel ) {
        for( const QString &e : except )
            if( rel == e || rel.startsWith( e ) ) return true;
        return false;
    };
    const Tree want = captures().value( captured_ );
    const Tree got  = readTree( dir );
    QStringList added, removed, changed;
    for( auto it = want.cbegin(); it != want.cend(); ++it ) {
        if( excepted( it.key() ) ) continue;
        if( !got.contains( it.key() ) ) removed << it.key();
        else if( got.value( it.key() ) != it.value() ) changed << it.key();
    }
    for( auto it = got.cbegin(); it != got.cend(); ++it )
        if( !excepted( it.key() ) && !want.contains( it.key() ) ) added << it.key();
    if( !added.isEmpty() || !removed.isEmpty() || !changed.isEmpty() ) {
        qWarning().noquote() << "assert-file-tree: FAILED -" << dir_ << "vs" << captured_
                             << "added:" << added.join( QLatin1Char( ';' ) )
                             << "removed:" << removed.join( QLatin1Char( ';' ) )
                             << "changed:" << changed.join( QLatin1Char( ';' ) );
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-file-tree: PASS -" << dir_ << "equals" << captured_
                       << "except" << except_;
    return { true, nullptr };
}

void SAssertFileTreeAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "dir", dir_ );
    elem.setAttribute( "equalsCaptured", captured_ );
    if( !except_.isEmpty() ) elem.setAttribute( "except", except_ );
}

bool SAssertFileTreeAction::readXml( const QDomElement &elem, int )
{
    dir_      = elem.attribute( "dir" );
    captured_ = elem.attribute( "equalsCaptured" );
    except_   = elem.attribute( "except" );
    return !dir_.isEmpty() && !captured_.isEmpty();
}

static const bool s_reg_vaulttrash_test = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "vault-trash-gesture" ), [] { return new SVaultTrashGestureAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-vault-trash" ), [] { return new SAssertVaultTrashAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-recent-projects" ), [] { return new SSetRecentProjectsAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "capture-file-tree" ), [] { return new SCaptureFileTreeAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-file-tree" ), [] { return new SAssertFileTreeAction; } ),
    true );
