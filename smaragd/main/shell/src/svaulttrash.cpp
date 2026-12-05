#include "app/shell/svaulttrash.h"

#include "app/actions/sactionregistry.h"
#include "app/model/sproject.h"
#include "app/shell/ssettings.h"
#include "app/shell/svault.h"
#include "app/shell/svaultindex.h"
#include "tw/core/twlog.h"

#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

#include <algorithm>

namespace svaulttrash {

namespace {

const QString kTrash   = QStringLiteral( ".trash" );
const QString kSidecar = QStringLiteral( ".qbxv" );
// A document bigger than this is not read for the warning (a preset or a
// project is far smaller; a sample someone keeps under Presets/ is not a user).
constexpr qint64 kMaxScanBytes = 64LL * 1024 * 1024;

struct Stats {
    int moves     = 0;
    int restores  = 0;
    int emptied   = 0;
    int refusals  = 0;
    QString gesture;
    QString users;
    QString warning;
};

Stats &stats()
{
    static Stats s;
    return s;
}

QString root()
{
    return SVault::instance().isPresent() ? SVault::instance().root() : QString();
}

QString trashDir()
{
    const QString r = root();
    return r.isEmpty() ? QString() : QDir( r ).filePath( kTrash );
}

// A vault-relative path qbx may act on: relative, clean, no `..`, no
// dot-named component (qbx's own folders, the trash itself), not a sidecar.
bool isPlainRel( const QString &rel )
{
    if( rel.isEmpty() || QFileInfo( rel ).isAbsolute() || rel.contains( QLatin1Char( '\\' ) ) )
        return false;
    if( QDir::cleanPath( rel ) != rel ) return false;
    for( const QString &part : rel.split( QLatin1Char( '/' ) ) )
        if( part.isEmpty() || part.startsWith( QLatin1Char( '.' ) ) ) return false;
    return !rel.endsWith( kSidecar );
}

// Whether the file's bytes contain `needle`. Read in chunks, overlapping by
// the needle's length, so a large project is never read whole.
bool fileNames( const QString &path, const QByteArray &needle, bool *readable )
{
    *readable = false;
    QFile f( path );
    if( f.size() > kMaxScanBytes || !f.open( QIODevice::ReadOnly ) ) return false;
    *readable = true;
    QByteArray carry;
    while( !f.atEnd() ) {
        const QByteArray chunk = carry + f.read( 1 << 20 );
        if( chunk.contains( needle ) ) return true;
        carry = chunk.right( needle.size() - 1 );
    }
    return false;
}

void rescanIndex()
{
    SVaultIndex &idx = SVaultIndex::instance();
    if( idx.isActive() ) idx.rescan();
}

// Removes `dir` and its parents while they are empty, up to (not including)
// `stop`. Only ever called inside `.trash/`.
void pruneEmpty( QString dir, const QString &stop )
{
    while( dir != stop && dir.startsWith( stop + QLatin1Char( '/' ) ) ) {
        QDir d( dir );
        if( !d.isEmpty( QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System ) )
            return;
        const QString up = QFileInfo( dir ).absolutePath();
        if( !QDir( up ).rmdir( QFileInfo( dir ).fileName() ) ) return;
        dir = up;
    }
}

QString refuse( const QString &what, const QString &why )
{
    ++stats().refusals;
    TW_LOGW( "vault", "vault trash: %s refused: %s", what.toUtf8().constData(),
             why.toUtf8().constData() );
    return why;
}

// Folder order: by date, then by the numeric suffix (`2026-12-05` < `-2` <
// `-10`).
bool folderLess( const QString &a, const QString &b )
{
    const QString da = a.left( 10 ), db = b.left( 10 );
    if( da != db ) return da < db;
    const int na = a.size() > 11 ? a.mid( 11 ).toInt() : 1;
    const int nb = b.size() > 11 ? b.mid( 11 ).toInt() : 1;
    if( na != nb ) return na < nb;
    return a < b;
}

}  // namespace

// --- the known users ---------------------------------------------------------

QString KnownUsers::describe() const
{
    return QStringLiteral( "hash=%1|open=%2:%3|recent=%4|recentUnread=%5|recentChecked=%6|"
                           "vault=%7|copies=%8" )
        .arg( hash )
        .arg( openUses ? 1 : 0 )
        .arg( openLabel, recent.join( QLatin1Char( ';' ) ),
              recentUnread.join( QLatin1Char( ';' ) ) )
        .arg( recentChecked )
        .arg( vaultFiles.join( QLatin1Char( ';' ) ), otherCopies.join( QLatin1Char( ';' ) ) );
}

KnownUsers knownUsers( const QString &rel, SProject *open, QString *why )
{
    KnownUsers u;
    u.rel = rel;
    QString dummy;
    QString &w = why ? *why : dummy;
    SVaultIndex &idx = SVaultIndex::instance();
    if( root().isEmpty() || !idx.isActive() ) {
        w = QStringLiteral( "no vault is open" );
        return u;
    }
    if( !isPlainRel( rel ) || !idx.contains( rel ) ) {
        w = QStringLiteral( "'%1' is not an item of the vault" ).arg( rel );
        return u;
    }
    u.hash = idx.ensureHashed( rel );
    if( u.hash.isEmpty() ) {
        w = QStringLiteral( "'%1' cannot be read" ).arg( rel );
        return u;
    }
    const QByteArray needle = u.hash.toLatin1();

    // THE OPEN PROJECT, as it is now (unsaved edits included): serialized in
    // memory, as a save would write it.
    QString openFile;
    if( open ) {
        openFile = open->projectFilePath();
        u.openLabel = openFile.isEmpty() ? QStringLiteral( "(untitled)" ) : openFile;
        QString text;
        {
            QTextStream ts( &text );
            open->serialize( ts );
        }
        u.openUses = text.contains( u.hash );
    }

    // THE RECENT PROJECTS, from their files. The open one is the open
    // project's business (its file may be older than what is open).
    for( const QString &p : SSettings::instance().recentProjects() ) {
        const QString abs = QFileInfo( p ).absoluteFilePath();
        if( !openFile.isEmpty()
            && QString::compare( abs, QFileInfo( openFile ).absoluteFilePath(),
                                 Qt::CaseInsensitive ) == 0 )
            continue;
        ++u.recentChecked;
        bool readable = false;
        if( fileNames( abs, needle, &readable ) ) u.recent << abs;
        else if( !readable ) u.recentUnread << abs;
    }

    // THE VAULT'S OWN PRESETS AND TEMPLATES (D12): qbx's two folders.
    const QDir vroot( root() );
    for( const QString &own : { QStringLiteral( "Presets" ), QStringLiteral( "Templates" ) } ) {
        const QString base = vroot.filePath( own );
        if( !QFileInfo( base ).isDir() ) continue;
        QDirIterator it( base, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories );
        QStringList found;
        while( it.hasNext() ) {
            const QString abs = it.next();
            const QString r = vroot.relativeFilePath( abs );
            if( !isPlainRel( r ) || r == rel ) continue;
            bool readable = false;
            if( fileNames( abs, needle, &readable ) ) found << r;
        }
        std::sort( found.begin(), found.end() );
        u.vaultFiles << found;
    }

    for( const QString &p : idx.pathsOf( u.hash ) )
        if( p != rel ) u.otherCopies << p;
    return u;
}

QString warningText( const KnownUsers &u )
{
    QStringList lines;
    lines << QStringLiteral( "Move \"%1\" to the vault's trash?" ).arg( u.rel );
    QStringList users;
    if( u.openUses ) users << QStringLiteral( "  the open project: %1" ).arg( u.openLabel );
    for( const QString &p : u.recent ) users << QStringLiteral( "  a recent project: %1" ).arg( p );
    for( const QString &p : u.vaultFiles ) users << QStringLiteral( "  in the vault: %1" ).arg( p );
    if( users.isEmpty() ) {
        lines << QStringLiteral( "No project or preset this computer knows of uses it." );
    } else {
        lines << QStringLiteral( "It is used by:" );
        lines << users;
    }
    if( !u.recentUnread.isEmpty() )
        lines << QStringLiteral( "These recent projects could not be read: %1" )
                     .arg( u.recentUnread.join( QStringLiteral( ", " ) ) );
    if( !u.otherCopies.isEmpty() )
        lines << QStringLiteral( "The same file is also at %1, so these references keep "
                                 "finding it there." )
                     .arg( u.otherCopies.join( QStringLiteral( ", " ) ) );
    lines << QStringLiteral( "Projects this computer has never opened cannot be checked. "
                             "Restoring the item from the trash makes every reference "
                             "find it again." );
    return lines.join( QLatin1Char( '\n' ) );
}

// --- the move, the restore, the empty -------------------------------------------

QString moveToTrash( const QString &rel, QString *entry )
{
    if( entry ) entry->clear();
    const QString what = QStringLiteral( "moving '%1' to the trash" ).arg( rel );
    const QString r = root();
    SVaultIndex &idx = SVaultIndex::instance();
    if( r.isEmpty() || !idx.isActive() )
        return refuse( what, QStringLiteral( "no vault is open" ) );
    if( !isPlainRel( rel ) || !idx.contains( rel ) )
        return refuse( what, QStringLiteral( "it is not an item of the vault" ) );
    const QDir vroot( r );
    const QString src = vroot.filePath( rel );
    if( !QFileInfo( src ).isFile() )
        return refuse( what, QStringLiteral( "the file is gone" ) );
    const QString srcSidecar = src + kSidecar;
    const bool hasSidecar = QFileInfo::exists( srcSidecar );

    // The date's folder, or the next one that has no file at this path: an
    // entry is never overwritten.
    const QString date = QDate::currentDate().toString( QStringLiteral( "yyyy-MM-dd" ) );
    QString folder = date;
    const QDir trash( vroot.filePath( kTrash ) );
    for( int n = 2; QFileInfo::exists( trash.filePath( folder + QLatin1Char( '/' ) + rel ) )
                    || QFileInfo::exists( trash.filePath( folder + QLatin1Char( '/' ) + rel + kSidecar ) );
         ++n )
        folder = date + QLatin1Char( '-' ) + QString::number( n );
    const QString e = folder + QLatin1Char( '/' ) + rel;
    const QString dst = trash.filePath( e );
    if( !QDir().mkpath( QFileInfo( dst ).absolutePath() ) )
        return refuse( what, QStringLiteral( "the trash folder cannot be created" ) );

    // A MOVE inside the vault's own file system (QFile::rename falls back to
    // copy-then-remove only across file systems), so the bytes are never at
    // risk and never deleted.
    if( !QFile::rename( src, dst ) ) {
        pruneEmpty( QFileInfo( dst ).absolutePath(), trash.absolutePath() );
        return refuse( what, QStringLiteral( "the file cannot be moved" ) );
    }
    if( hasSidecar && !QFile::rename( srcSidecar, dst + kSidecar ) ) {
        // Put the item back: an item in the trash without its sidecar would
        // come back without its tags.
        QFile::rename( dst, src );
        pruneEmpty( QFileInfo( dst ).absolutePath(), trash.absolutePath() );
        return refuse( what, QStringLiteral( "its sidecar cannot be moved" ) );
    }
    ++stats().moves;
    TW_LOGI( "vault", "vault trash: '%s'%s moved to %s/%s", rel.toUtf8().constData(),
             hasSidecar ? " and its sidecar" : "", kTrash.toUtf8().constData(),
             e.toUtf8().constData() );
    rescanIndex();
    if( entry ) *entry = e;
    return QString();
}

QString restore( const QString &entry, QString *relOut )
{
    if( relOut ) relOut->clear();
    const QString what = QStringLiteral( "restoring '%1'" ).arg( entry );
    const QString r = root();
    if( r.isEmpty() ) return refuse( what, QStringLiteral( "no vault is open" ) );
    const int slash = entry.indexOf( QLatin1Char( '/' ) );
    const QString folder = slash > 0 ? entry.left( slash ) : QString();
    const QString rel = slash > 0 ? entry.mid( slash + 1 ) : QString();
    if( folder.isEmpty() || folder.startsWith( QLatin1Char( '.' ) ) || !isPlainRel( rel ) )
        return refuse( what, QStringLiteral( "it is not a trash entry" ) );
    const QDir vroot( r );
    const QDir trash( vroot.filePath( kTrash ) );
    const QString src = trash.filePath( entry );
    if( !QFileInfo( src ).isFile() )
        return refuse( what, QStringLiteral( "the trash holds no such entry" ) );
    const bool hasSidecar = QFileInfo::exists( src + kSidecar );
    const QString dst = vroot.filePath( rel );
    // NEVER OVERWRITE: whatever is at the original path now is the user's.
    if( QFileInfo::exists( dst ) )
        return refuse( what, QStringLiteral( "a file is already at '%1'" ).arg( rel ) );
    if( hasSidecar && QFileInfo::exists( dst + kSidecar ) )
        return refuse( what, QStringLiteral( "a sidecar is already at '%1%2'" ).arg( rel, kSidecar ) );
    if( !QDir().mkpath( QFileInfo( dst ).absolutePath() ) )
        return refuse( what, QStringLiteral( "the folder '%1' cannot be created" )
                                 .arg( QFileInfo( rel ).path() ) );
    if( !QFile::rename( src, dst ) )
        return refuse( what, QStringLiteral( "the file cannot be moved" ) );
    if( hasSidecar && !QFile::rename( src + kSidecar, dst + kSidecar ) ) {
        QFile::rename( dst, src );
        return refuse( what, QStringLiteral( "its sidecar cannot be moved" ) );
    }
    pruneEmpty( QFileInfo( src ).absolutePath(), trash.absolutePath() );
    ++stats().restores;
    TW_LOGI( "vault", "vault trash: %s/%s restored to '%s'%s", kTrash.toUtf8().constData(),
             entry.toUtf8().constData(), rel.toUtf8().constData(),
             hasSidecar ? " with its sidecar" : "" );
    rescanIndex();
    if( relOut ) *relOut = rel;
    return QString();
}

QString newestEntryFor( const QString &rel )
{
    QString best, bestFolder;
    for( const Entry &e : entries() ) {
        if( e.rel != rel ) continue;
        if( best.isEmpty() || folderLess( bestFolder, e.folder ) ) {
            best = e.entry;
            bestFolder = e.folder;
        }
    }
    return best;
}

QString empty( int *removed )
{
    if( removed ) *removed = 0;
    const QString t = trashDir();
    if( t.isEmpty() ) return refuse( QStringLiteral( "emptying the trash" ),
                                     QStringLiteral( "no vault is open" ) );
    const int n = entries().size();
    if( QFileInfo::exists( t ) && !QDir( t ).removeRecursively() )
        return refuse( QStringLiteral( "emptying the trash" ),
                       QStringLiteral( "not everything in it could be removed" ) );
    ++stats().emptied;
    TW_LOGI( "vault", "vault trash: emptied, %d item(s) removed for good", n );
    if( removed ) *removed = n;
    return QString();
}

QVector<Entry> entries()
{
    QVector<Entry> out;
    const QString t = trashDir();
    if( t.isEmpty() || !QFileInfo( t ).isDir() ) return out;
    const QDir trash( t );
    for( const QFileInfo &fi : trash.entryInfoList( QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
                                                    QDir::Name ) ) {
        if( fi.fileName().startsWith( QLatin1Char( '.' ) ) || fi.isSymLink() ) continue;
        const QDir folder( fi.absoluteFilePath() );
        QDirIterator it( fi.absoluteFilePath(), QDir::Files | QDir::Hidden,
                         QDirIterator::Subdirectories );
        while( it.hasNext() ) {
            const QString abs = it.next();
            if( abs.endsWith( kSidecar ) ) continue;
            Entry e;
            e.folder  = fi.fileName();
            e.rel     = folder.relativeFilePath( abs );
            e.entry   = e.folder + QLatin1Char( '/' ) + e.rel;
            e.sidecar = QFileInfo::exists( abs + kSidecar );
            out << e;
        }
    }
    std::sort( out.begin(), out.end(),
               []( const Entry &a, const Entry &b ) { return a.entry < b.entry; } );
    return out;
}

void noteGesture( const QString &outcome, const KnownUsers &u, const QString &text )
{
    Stats &s = stats();
    s.gesture = outcome;
    s.users   = u.describe();
    s.warning = text;
}

QString describe()
{
    const Stats &s = stats();
    QStringList list;
    const QVector<Entry> es = entries();
    for( const Entry &e : es )
        list << e.entry + ( e.sidecar ? QStringLiteral( "+sidecar" ) : QString() );
    QString warning = s.warning;
    warning.replace( QLatin1Char( '\n' ), QStringLiteral( " / " ) );
    // `users=` holds `|`-separated fields of its own; it and the warning come
    // last so a substring match on the fields before them stays unambiguous.
    return QStringLiteral( "entries=%1|list=%2|moves=%3|restores=%4|emptied=%5|refusals=%6|"
                           "gesture=%7|users=%8|warning=%9" )
        .arg( es.size() )
        .arg( list.join( QLatin1Char( ';' ) ) )
        .arg( s.moves )
        .arg( s.restores )
        .arg( s.emptied )
        .arg( s.refusals )
        .arg( s.gesture, s.users, warning );
}

}  // namespace svaulttrash

// --- the verbs ---------------------------------------------------------------

SApplyResult STrashVaultItemAction::apply( SProject * )
{
    QString entry;
    const QString why = svaulttrash::moveToTrash( path_, &entry );
    return { why.isEmpty(), nullptr };
}

void STrashVaultItemAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "path", path_ );
}

bool STrashVaultItemAction::readXml( const QDomElement &elem, int )
{
    path_ = elem.attribute( "path" );
    return !path_.isEmpty();
}

SApplyResult SRestoreVaultItemAction::apply( SProject * )
{
    QString entry = entry_;
    if( entry.isEmpty() ) {
        entry = svaulttrash::newestEntryFor( path_ );
        if( entry.isEmpty() ) {
            TW_LOGW( "vault", "vault trash: restoring '%s' refused: the trash holds no "
                     "entry for it", path_.toUtf8().constData() );
            return { false, nullptr };
        }
    }
    return { svaulttrash::restore( entry ).isEmpty(), nullptr };
}

void SRestoreVaultItemAction::writeXml( QDomElement &elem ) const
{
    if( !entry_.isEmpty() ) elem.setAttribute( "entry", entry_ );
    if( !path_.isEmpty() ) elem.setAttribute( "path", path_ );
}

bool SRestoreVaultItemAction::readXml( const QDomElement &elem, int )
{
    entry_ = elem.attribute( "entry" );
    path_  = elem.attribute( "path" );
    // Exactly one of the two.
    return entry_.isEmpty() != path_.isEmpty();
}

SApplyResult SEmptyVaultTrashAction::apply( SProject * )
{
    return { svaulttrash::empty().isEmpty(), nullptr };
}

void SEmptyVaultTrashAction::writeXml( QDomElement & ) const {}

bool SEmptyVaultTrashAction::readXml( const QDomElement &, int ) { return true; }

static const bool s_reg_vaulttrash = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "trash-vault-item" ), [] { return new STrashVaultItemAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "restore-vault-item" ), [] { return new SRestoreVaultItemAction; } ),
    SActionRegistry::instance().registerType(
        QStringLiteral( "empty-vault-trash" ), [] { return new SEmptyVaultTrashAction; } ),
    true );
