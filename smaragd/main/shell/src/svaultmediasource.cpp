#include "app/shell/svaultmediasource.h"

#include "app/media/slocalmediasource.h"
#include "app/media/smediaregistry.h"
#include "app/media/smediatypes.h"
#include "app/shell/svault.h"
#include "app/shell/svaultindex.h"
#include "app/shell/svaulttrash.h"
#include "tw/core/twlog.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMap>
#include <QPair>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>

namespace {

QString parentOf( const QString &rel )
{
    const int slash = rel.lastIndexOf( QLatin1Char( '/' ) );
    return slash < 0 ? QString() : rel.left( slash );
}

}  // namespace

QString SVaultMediaSource::sourceIdString()
{
    return QStringLiteral( "vault" );
}

QString SVaultMediaSource::payloadPrefix()
{
    return QStringLiteral( "vaultitem:" );
}

QString SVaultMediaSource::trashPath()
{
    return QStringLiteral( ".trash" );
}

bool SVaultMediaSource::isTrashPath( const QString &path, QString *sub )
{
    if( sub ) sub->clear();
    QString p = QDir::fromNativeSeparators( path ).trimmed();
    while( p.startsWith( QLatin1Char( '/' ) ) ) p.remove( 0, 1 );
    while( p.endsWith( QLatin1Char( '/' ) ) ) p.chop( 1 );
    const QString t = trashPath();
    if( p == t ) return true;
    if( !p.startsWith( t + QLatin1Char( '/' ) ) ) return false;
    if( sub ) *sub = p.mid( t.size() + 1 );
    return true;
}

SVaultMediaSource::SVaultMediaSource( QObject *parent )
    : SMediaSource( parent )
{
    // A changed index (a scan, a hash, a sidecar written) invalidates the
    // snapshot; it is rebuilt by the next request, not here, so a burst of
    // hashes during a large vault's first scan costs one rebuild.
    connect( &SVaultIndex::instance(), &SVaultIndex::indexChanged, this,
             [this] { dirty_ = true; } );
}

SVaultMediaSource::~SVaultMediaSource()
{
    if( registered_ )
        SMediaRegistry::instance().unregisterSource( sourceIdString() );
}

QString SVaultMediaSource::id() const { return sourceIdString(); }

QString SVaultMediaSource::displayName() const { return tr( "Vault" ); }

int SVaultMediaSource::caps() const
{
    // NO NeedsFetch: the vault is a local folder (plan 59 §3.14).
    return CanBrowse | CanSearch | CanTag;
}

void SVaultMediaSource::followVault()
{
    if( !following_ ) {
        following_ = true;
        // SVaultIndex connected to the same signal first (bind() runs before
        // this), so by the time this runs the index has re-bound.
        connect( &SVault::instance(), &SVault::changed, this,
                 [this] { followVault(); } );
    }
    const bool want = SVaultIndex::instance().isActive();
    dirty_ = true;
    if( want == registered_ ) return;
    registered_ = want;
    if( want ) {
        SMediaRegistry::instance().registerSource( this );
        TW_LOGI( "vault", "media browser: the Vault source is available (%s)",
                 SVaultIndex::instance().root().toUtf8().constData() );
    } else {
        SMediaRegistry::instance().unregisterSource( sourceIdString() );
        TW_LOGI( "vault", "media browser: no vault, the Vault source is gone" );
    }
}

QString SVaultMediaSource::normalise( const QString &path, bool *ok )
{
    *ok = false;
    QString p = QDir::fromNativeSeparators( path ).trimmed();
    while( p.startsWith( QLatin1Char( '/' ) ) ) p.remove( 0, 1 );
    while( p.endsWith( QLatin1Char( '/' ) ) ) p.chop( 1 );
    if( p == QLatin1String( "." ) ) p.clear();
    if( p.isEmpty() ) { *ok = true; return p; }
    // A drive letter or anything else that is not plainly relative.
    if( p.contains( QLatin1Char( ':' ) ) ) return QString();
    const QStringList segs = p.split( QLatin1Char( '/' ), Qt::SkipEmptyParts );
    for( const QString &s : segs ) {
        // '..' climbs out, '.'-names are qbx's and the sync tools' own
        // folders (`.vault/`, `.prefs/`, `.trash/`): never browsable.
        if( s.startsWith( QLatin1Char( '.' ) ) ) return QString();
    }
    *ok = true;
    return segs.join( QLatin1Char( '/' ) );
}

void SVaultMediaSource::ensureSnapshot_()
{
    if( !dirty_ ) return;
    QElapsedTimer t;
    t.start();
    rows_.clear();
    const QVector<SVaultIndex::Item> items = SVaultIndex::instance().items();
    const double itemsMs = t.nsecsElapsed() / 1.0e6;
    rows_.reserve( items.size() );
    for( const SVaultIndex::Item &it : items ) {
        Row r;
        r.rel    = it.rel;
        r.folder = parentOf( it.rel );
        r.name   = r.folder.isEmpty() ? it.rel : it.rel.mid( r.folder.size() + 1 );
        r.size   = it.size;
        r.mtime  = it.mtime;
        QString hay = r.name + QLatin1Char( '\n' ) + r.folder;
        for( const QString &tag : it.tags ) hay += QLatin1Char( '\n' ) + tag;
        r.hay = hay.toCaseFolded();
        rows_.append( r );
    }
    // Sorted by path, case-insensitively: on a folded key computed once per
    // row, not a case-insensitive compare per comparison (measured on 100k
    // items: the whole rebuild 467 -> 279 ms, 72 ms of it reading the index).
    QVector<QPair<QString, int>> order;
    order.reserve( rows_.size() );
    for( int i = 0; i < rows_.size(); ++i )
        order.append( { rows_[ i ].rel.toCaseFolded(), i } );
    std::sort( order.begin(), order.end(),
               [this]( const QPair<QString, int> &a, const QPair<QString, int> &b ) {
                   if( a.first != b.first ) return a.first < b.first;
                   return rows_[ a.second ].rel < rows_[ b.second ].rel;
               } );
    QVector<Row> sorted;
    sorted.reserve( rows_.size() );
    for( const auto &o : order ) sorted.append( std::move( rows_[ o.second ] ) );
    rows_ = std::move( sorted );
    dirty_ = false;
    lastRebuildMs_ = t.nsecsElapsed() / 1.0e6;
    TW_LOGI( "vault", "media browser: vault snapshot rebuilt, %d items in %.2f ms "
             "(%.2f ms reading the index)", (int)rows_.size(), lastRebuildMs_, itemsMs );
}

int SVaultMediaSource::issue_( std::function<void( int )> answer )
{
    const int id = nextRequestId();
    live_.insert( id );
    // Answered from the event loop, never inside the call (app/media inv. 1):
    // the caller has its id before any batch can arrive. `this` is the
    // context, so a source destroyed first never runs it.
    QTimer::singleShot( 0, this, [this, id, answer] {
        if( !live_.contains( id ) ) return;   // cancelled or superseded
        answer( id );
    } );
    return id;
}

void SVaultMediaSource::deliver_( int requestId, const QVector<SMediaEntry> &entries,
                                  int truncated )
{
    // Batches of kBatchEntries, `final` exactly once (inv. 3). The whole
    // answer is in memory already, so the batches go out back to back; a
    // listener that cancels between them stops the rest.
    const int n = entries.size();
    int at = 0;
    do {
        if( !live_.contains( requestId ) ) return;
        const int take = qMin( smedia::kBatchEntries, n - at );
        const bool final = at + take >= n;
        if( final ) live_.remove( requestId );
        emit entriesReady( requestId, entries.mid( at, take ), final,
                           final ? truncated : 0 );
        at += take;
    } while( at < n );
}

SMediaEntry SVaultMediaSource::entryFor_( const Row &r ) const
{
    SMediaEntry e;
    e.name      = r.name;
    e.ref       = SMediaRef( sourceIdString(), r.rel );
    e.isDir     = false;
    e.sizeBytes = r.size;
    e.modified  = QDateTime::fromMSecsSinceEpoch( r.mtime, Qt::UTC );
    return e;
}

SMediaEntry SVaultMediaSource::dirEntry_( const QString &rel, const QString &name ) const
{
    SMediaEntry e;
    e.name  = name;
    e.ref   = SMediaRef( sourceIdString(), rel );
    e.isDir = true;   // size stays -1: "unknown", as every source's folders
    return e;
}

int SVaultMediaSource::listDirectory( const QString &dirPath )
{
    return issue_( [this, dirPath]( int id ) { answerList_( id, dirPath ); } );
}

void SVaultMediaSource::answerList_( int requestId, const QString &dirPath )
{
    SVaultIndex &idx = SVaultIndex::instance();
    if( !idx.isActive() ) {
        live_.remove( requestId );
        emit requestFailed( requestId, tr( "No vault is open." ) );
        return;
    }
    // The Trash folder is read from DISK, never from the index (QBX-370).
    QString trashSub;
    if( isTrashPath( dirPath, &trashSub ) ) {
        answerTrash_( requestId, trashSub );
        return;
    }
    bool ok = false;
    const QString dir = normalise( dirPath, &ok );
    if( !ok ) {
        live_.remove( requestId );
        emit requestFailed( requestId,
                            tr( "\"%1\" is not a folder of the vault." ).arg( dirPath ) );
        return;
    }
    ensureSnapshot_();

    // The folder's own files, and the first segment of every item further
    // down: those are its sub-folders (a folder is shown when an item lies
    // below it -- the index's own idea of what is in the vault).
    QMap<QString, QString> subdirs;   // case-folded name -> name, sorted
    QVector<const Row *> files;
    const QString prefix = dir.isEmpty() ? QString() : dir + QLatin1Char( '/' );
    for( const Row &r : rows_ ) {
        if( r.folder == dir ) {
            files.append( &r );
            continue;
        }
        if( !prefix.isEmpty() && !r.rel.startsWith( prefix ) ) continue;
        const QString rest = r.rel.mid( prefix.size() );
        const int slash = rest.indexOf( QLatin1Char( '/' ) );
        if( slash <= 0 ) continue;
        const QString name = rest.left( slash );
        subdirs.insert( name.toCaseFolded() + QLatin1Char( '\n' ) + name, name );
    }
    if( !dir.isEmpty() && files.isEmpty() && subdirs.isEmpty()
        && !QFileInfo( QDir( idx.root() ).filePath( dir ) ).isDir() ) {
        live_.remove( requestId );
        emit requestFailed( requestId,
                            tr( "The vault has no folder \"%1\"." ).arg( dir ) );
        return;
    }

    // Folders first, always listed (a filter must not stop navigation); then
    // the files the suffix filter accepts. One bound, announced.
    QVector<SMediaEntry> out;
    int truncated = 0;
    for( auto it = subdirs.cbegin(); it != subdirs.cend(); ++it ) {
        if( out.size() >= smedia::kMaxSearchEntries ) { ++truncated; continue; }
        out.append( dirEntry_( prefix + it.value(), it.value() ) );
    }
    const QStringList suffixes = suffixFilter();
    for( const Row *r : files ) {
        if( !smedia::suffixAccepted( r->name, suffixes ) ) continue;
        if( out.size() >= smedia::kMaxSearchEntries ) { ++truncated; continue; }
        out.append( entryFor_( *r ) );
    }
    if( truncated > 0 )
        TW_LOGW( "vault", "media browser: vault folder '%s' listing bounded, %d "
                 "entries not shown", dir.toUtf8().constData(), truncated );
    // The Trash folder closes the root's listing, always -- empty or not, so
    // a user knows where a deleted item went (plan 59 §3.12, QBX-370). It is
    // not counted against the bound: it is part of the view, not an item.
    if( dir.isEmpty() ) out.append( dirEntry_( trashPath(), tr( "Trash" ) ) );
    deliver_( requestId, out, truncated );
}

void SVaultMediaSource::answerTrash_( int requestId, const QString &sub )
{
    // What is in the trash, read from `.trash/` itself (svaulttrash::entries()
    // walks the date folders); the index skips the trash and must go on
    // skipping it, so a trashed item never resolves and is never searched.
    const QVector<svaulttrash::Entry> entries = svaulttrash::entries();
    QVector<SMediaEntry> out;
    if( sub.isEmpty() ) {
        // The Trash folder: one row per date folder, in the trash's own order.
        QStringList folders;
        for( const svaulttrash::Entry &e : entries )
            if( !folders.contains( e.folder ) ) folders << e.folder;
        for( const QString &f : folders )
            out.append( dirEntry_( trashPath() + QLatin1Char( '/' ) + f, f ) );
        deliver_( requestId, out, 0 );
        return;
    }
    if( sub.contains( QLatin1Char( '/' ) ) ) {
        live_.remove( requestId );
        emit requestFailed( requestId,
                            tr( "\"%1\" is not a folder of the vault's trash." )
                                .arg( trashPath() + QLatin1Char( '/' ) + sub ) );
        return;
    }
    // A date folder: its items FLAT, each named by its original path, so the
    // row says where Restore puts it back.
    const QDir trash( QDir( SVaultIndex::instance().root() ).filePath( trashPath() ) );
    bool any = false;
    const QStringList suffixes = suffixFilter();
    for( const svaulttrash::Entry &e : entries ) {
        if( e.folder != sub ) continue;
        any = true;
        if( !smedia::suffixAccepted( e.rel, suffixes ) ) continue;
        const QFileInfo fi( trash.filePath( e.entry ) );
        SMediaEntry m;
        m.name      = e.rel;
        m.ref       = SMediaRef( sourceIdString(),
                                 trashPath() + QLatin1Char( '/' ) + e.entry );
        m.isDir     = false;
        m.sizeBytes = fi.size();
        m.modified  = fi.lastModified().toUTC();
        out.append( m );
    }
    if( !any && !QFileInfo( trash.filePath( sub ) ).isDir() ) {
        live_.remove( requestId );
        emit requestFailed( requestId,
                            tr( "The vault's trash has no folder \"%1\"." ).arg( sub ) );
        return;
    }
    deliver_( requestId, out, 0 );
}

int SVaultMediaSource::search( const QString &rootPath, const QString &needle,
                               bool recursive, const QStringList &suffixes )
{
    return issue_( [this, rootPath, needle, recursive, suffixes]( int id ) {
        answerSearch_( id, rootPath, needle, recursive, suffixes );
    } );
}

void SVaultMediaSource::answerSearch_( int requestId, const QString &rootPath,
                                       const QString &needle, bool recursive,
                                       const QStringList &suffixes )
{
    if( !SVaultIndex::instance().isActive() ) {
        live_.remove( requestId );
        emit requestFailed( requestId, tr( "No vault is open." ) );
        return;
    }
    // The trash is browse-only (QBX-370): a search started inside it is
    // refused with the reason, not answered empty -- an empty answer would
    // read as "nothing in the trash matches".
    if( isTrashPath( rootPath ) ) {
        live_.remove( requestId );
        emit requestFailed( requestId,
                            tr( "The vault's trash is not searched; browse it instead." ) );
        return;
    }
    bool ok = false;
    const QString root = normalise( rootPath, &ok );
    if( !ok ) {
        live_.remove( requestId );
        emit requestFailed( requestId,
                            tr( "\"%1\" is not a folder of the vault." ).arg( rootPath ) );
        return;
    }
    ensureSnapshot_();

    QElapsedTimer t;
    t.start();
    // Every term must occur in the name, the folder or a tag (D14).
    const QStringList terms =
        needle.toCaseFolded().split( QRegularExpression( QStringLiteral( "\\s+" ) ),
                                     Qt::SkipEmptyParts );
    const QString prefix = root.isEmpty() ? QString() : root + QLatin1Char( '/' );
    QVector<SMediaEntry> out;
    int truncated = 0, scanned = 0, matched = 0;
    for( const Row &r : rows_ ) {
        if( recursive ) {
            if( !prefix.isEmpty() && !r.rel.startsWith( prefix ) ) continue;
        } else if( r.folder != root ) {
            continue;
        }
        ++scanned;
        if( !smedia::suffixAccepted( r.name, suffixes ) ) continue;
        bool all = true;
        for( const QString &term : terms ) {
            if( !r.hay.contains( term ) ) { all = false; break; }
        }
        if( !all ) continue;
        ++matched;
        if( out.size() >= smedia::kMaxSearchEntries ) { ++truncated; continue; }
        out.append( entryFor_( r ) );
    }
    lastScanned_  = scanned;
    lastMatched_  = matched;
    lastSearchMs_ = t.nsecsElapsed() / 1.0e6;
    TW_LOGI( "vault", "media browser: vault search '%s' under '%s'%s: %d of %d "
             "items in %.3f ms (snapshot %.3f ms)",
             needle.toUtf8().constData(), root.toUtf8().constData(),
             recursive ? " (recursive)" : "", matched, (int)rows_.size(),
             lastSearchMs_, lastRebuildMs_ );
    if( truncated > 0 )
        TW_LOGW( "vault", "media browser: vault search bounded, %d hits not "
                 "shown (cap %d)", truncated, smedia::kMaxSearchEntries );
    deliver_( requestId, out, truncated );
}

int SVaultMediaSource::fetch( const QString &filePath, const QString & /*destPath*/ )
{
    return issue_( [this, filePath]( int id ) {
        live_.remove( id );
        SVaultIndex &idx = SVaultIndex::instance();
        bool ok = false;
        const QString rel = normalise( filePath, &ok );
        if( !idx.isActive() || !ok || !idx.contains( rel ) ) {
            emit requestFailed( id, tr( "\"%1\" is not a vault item." ).arg( filePath ) );
            return;
        }
        emit fetchFinished( id, QDir( idx.root() ).filePath( rel ) );
    } );
}

void SVaultMediaSource::cancel( int requestId )
{
    live_.remove( requestId );
}

QString SVaultMediaSource::dragPayload( const QString &path ) const
{
    bool ok = false;
    const QString rel = normalise( path, &ok );
    if( !ok || rel.isEmpty() ) return QString();
    return payloadPrefix() + rel;
}

bool SVaultMediaSource::canDrag( const QString &path ) const
{
    // A trash item no longer resolves: placing it would write a reference
    // that is missing at once (QBX-370). Browse-only.
    return !isTrashPath( path );
}

QStringList SVaultMediaSource::tagsOf( const QString &path ) const
{
    bool ok = false;
    const QString rel = normalise( path, &ok );
    if( !ok ) return {};
    return SVaultIndex::instance().tagsAt( rel );
}

QString SVaultMediaSource::setTags( const QString &path, const QStringList &tags )
{
    SVaultIndex &idx = SVaultIndex::instance();
    bool ok = false;
    const QString rel = normalise( path, &ok );
    if( !idx.isActive() ) return tr( "No vault is open." );
    if( !ok || !idx.contains( rel ) )
        return tr( "\"%1\" is not a vault item." ).arg( path );
    QStringList clean;
    for( const QString &t : tags ) {
        const QString s = t.trimmed();
        if( !s.isEmpty() ) clean << s;
    }
    // The tags change; the note the sidecar holds is kept. writeSidecar() is
    // the one sidecar writer (inv. 80): atomic, beside the item, and nothing
    // when the bytes would not change.
    return idx.writeSidecar( rel, clean, idx.noteAt( rel ) );
}
