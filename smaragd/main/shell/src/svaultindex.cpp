#include "app/shell/svaultindex.h"
#include "app/shell/svault.h"

#include "tw/core/twlog.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>

namespace {

const QString kSidecarSuffix = QStringLiteral( ".qbxv" );
constexpr int kIndexFormat   = 1;
constexpr int kSidecarFormat = 1;
// A burst of watcher events (a sync tool bringing in a folder) is one rescan.
constexpr int kDebounceMs = 300;
// Hashes applied in a burst are saved once.
constexpr int kSaveDelayMs = 500;

qint64 mtimeOf( const QFileInfo &fi )
{
    return fi.fileTime( QFileDevice::FileModificationTime ).toMSecsSinceEpoch();
}

bool writeWhole( const QString &path, const QByteArray &bytes )
{
    QSaveFile f( path );
    if( !f.open( QIODevice::WriteOnly ) ) return false;
    if( f.write( bytes ) != bytes.size() ) {
        f.cancelWriting();
        return false;
    }
    return f.commit();
}

bool isInside( const QString &path, const QString &root )
{
    const QString p = QDir::cleanPath( path );
    const QString r = QDir::cleanPath( root );
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    return p.compare( r, cs ) == 0 || p.startsWith( r + QLatin1Char( '/' ), cs );
}

}  // namespace

SVaultIndex &SVaultIndex::instance()
{
    static SVaultIndex idx;
    return idx;
}

SVaultIndex::SVaultIndex()
{
    pool_ = new QThreadPool( this );
    // ONE worker: hashing is disk-bound, and a second reader on the same disk
    // only makes both slower while the user is working.
    pool_->setMaxThreadCount( 1 );
    pool_->setObjectName( QStringLiteral( "vault-hash" ) );

    debounce_ = new QTimer( this );
    debounce_->setSingleShot( true );
    debounce_->setInterval( kDebounceMs );
    connect( debounce_, &QTimer::timeout, this, [this] { rescan(); } );

    saveTimer_ = new QTimer( this );
    saveTimer_->setSingleShot( true );
    saveTimer_->setInterval( kSaveDelayMs );
    connect( saveTimer_, &QTimer::timeout, this, [this] { saveIndex_(); } );
}

SVaultIndex::~SVaultIndex()
{
    shutdown();
}

void SVaultIndex::shutdown()
{
    ++gen_;
    if( pool_ ) {
        pool_->clear();
        pool_->waitForDone();
    }
    inFlight_.clear();
}

void SVaultIndex::bind()
{
    if( !bound_ ) {
        bound_ = true;
        connect( &SVault::instance(), &SVault::changed, this,
                 [this] { rebind_(); } );
        if( QCoreApplication::instance() )
            connect( QCoreApplication::instance(),
                     &QCoreApplication::aboutToQuit, this,
                     [this] {
                         if( saveTimer_->isActive() ) {
                             saveTimer_->stop();
                             saveIndex_();
                         }
                         shutdown();
                     } );
    }
    rebind_();
}

void SVaultIndex::rebind_()
{
    // Whatever was in flight belongs to the previous binding.
    ++gen_;
    pool_->clear();
    inFlight_.clear();
    if( saveTimer_->isActive() ) {
        saveTimer_->stop();
        saveIndex_();
    }
    debounce_->stop();
    delete watcher_;
    watcher_ = nullptr;
    entries_.clear();
    byHash_.clear();
    sidecars_.clear();
    conflicts_.clear();
    active_ = false;
    indexPath_.clear();
    indexOutsideVault_ = true;

    const SVault &v = SVault::instance();
    root_    = v.isPresent() ? v.root() : QString();
    vaultId_ = v.isPresent() ? v.id() : QString();
    if( root_.isEmpty() || vaultId_.isEmpty() ) {
        // Plan 59 inv. 9: no vault, nothing indexed, no file touched.
        emit indexChanged();
        return;
    }

    const QString env =
        QString::fromLocal8Bit( qgetenv( "SMARAGD_VAULT_INDEX_DIR" ) ).trimmed();
    QString base = env.isEmpty()
        ? QStandardPaths::writableLocation( QStandardPaths::CacheLocation )
              + QStringLiteral( "/vault" )
        : env;
    base = QDir::cleanPath( QFileInfo( base ).absoluteFilePath() );
    const QString dir = QDir( base ).filePath( vaultId_ );
    indexPath_ = QDir( dir ).filePath( QStringLiteral( "index" ) );
    // Inv. 3: the synced folder never holds an index. A base that would put
    // it there is refused, and the index lives in memory only.
    indexOutsideVault_ = !isInside( indexPath_, root_ );
    if( !indexOutsideVault_ ) {
        TW_LOGW( "vault", "vault index: %s is inside the vault %s; the index "
                 "is kept in memory only", indexPath_.toUtf8().constData(),
                 root_.toUtf8().constData() );
    }

    active_ = true;
    watcher_ = new QFileSystemWatcher( this );
    connect( watcher_, &QFileSystemWatcher::directoryChanged, this,
             [this]( const QString & ) { debounce_->start(); } );

    loadIndex_();
    // The startup rescan (and a new vault's first), off the constructor's
    // stack: a large vault's stat walk must not delay the window.
    scanScheduled_ = true;
    QTimer::singleShot( 0, this, [this, g = gen_] {
        if( g != gen_ ) return;
        rescan();
    } );
    emit indexChanged();
}

QString SVaultIndex::absOf_( const QString &rel ) const
{
    return QDir( root_ ).filePath( rel );
}

QString SVaultIndex::relOf_( const QString &abs ) const
{
    return QDir( root_ ).relativeFilePath( abs );
}

void SVaultIndex::loadIndex_()
{
    QFile f( indexPath_ );
    if( !indexOutsideVault_ || !f.open( QIODevice::ReadOnly ) ) return;
    const QJsonDocument doc = QJsonDocument::fromJson( f.readAll() );
    const QJsonObject o = doc.object();
    // Anything unexpected is DERIVED data that a scan rebuilds: ignore it.
    if( o.value( QStringLiteral( "format" ) ).toInt() != kIndexFormat
        || o.value( QStringLiteral( "vault" ) ).toString() != vaultId_ ) {
        TW_LOGI( "vault", "vault index: %s is not this build's index of this "
                 "vault; rebuilding", indexPath_.toUtf8().constData() );
        return;
    }
    const QJsonArray files = o.value( QStringLiteral( "files" ) ).toArray();
    for( const QJsonValue &v : files ) {
        const QJsonObject e = v.toObject();
        const QString rel  = e.value( QStringLiteral( "path" ) ).toString();
        const QString hash = e.value( QStringLiteral( "hash" ) ).toString();
        if( rel.isEmpty() || !hash.startsWith( QLatin1String( "sha256:" ) ) )
            continue;
        Entry en;
        en.size  = (qint64)e.value( QStringLiteral( "size" ) ).toDouble( -1 );
        en.mtime = (qint64)e.value( QStringLiteral( "mtime" ) ).toDouble( 0 );
        en.hash  = hash;
        entries_.insert( rel, en );
    }
    rebuildByHash_();
    TW_LOGI( "vault", "vault index: loaded %d entries from %s",
             (int)entries_.size(), indexPath_.toUtf8().constData() );
}

void SVaultIndex::scheduleSave_()
{
    saveTimer_->start();
}

void SVaultIndex::saveIndex_()
{
    if( !active_ || !indexOutsideVault_ ) return;
    QJsonArray files;
    QStringList rels = entries_.keys();
    std::sort( rels.begin(), rels.end() );
    for( const QString &rel : rels ) {
        const Entry &e = entries_[ rel ];
        if( e.hash.isEmpty() ) continue;   // nothing worth caching yet
        QJsonObject j;
        j.insert( QStringLiteral( "path" ), rel );
        j.insert( QStringLiteral( "size" ), (double)e.size );
        j.insert( QStringLiteral( "mtime" ), (double)e.mtime );
        j.insert( QStringLiteral( "hash" ), e.hash );
        files.append( j );
    }
    // Names and tags, for the search V5 builds on.
    QJsonObject items;
    QStringList hashes = byHash_.keys();
    std::sort( hashes.begin(), hashes.end() );
    for( const QString &h : hashes ) {
        QJsonObject it;
        QJsonArray names;
        for( const QString &p : byHash_[ h ] )
            names.append( QFileInfo( p ).fileName() );
        it.insert( QStringLiteral( "names" ), names );
        if( const Sidecar *sc = sidecarFor_( h ) ) {
            it.insert( QStringLiteral( "tags" ), QJsonArray::fromStringList( sc->tags ) );
            if( !sc->note.isEmpty() )
                it.insert( QStringLiteral( "note" ), sc->note );
        }
        items.insert( h, it );
    }
    QJsonObject o;
    o.insert( QStringLiteral( "format" ), kIndexFormat );
    o.insert( QStringLiteral( "vault" ), vaultId_ );
    o.insert( QStringLiteral( "root" ), root_ );
    o.insert( QStringLiteral( "files" ), files );
    o.insert( QStringLiteral( "items" ), items );

    if( !QDir().mkpath( QFileInfo( indexPath_ ).absolutePath() )
        || !writeWhole( indexPath_, QJsonDocument( o ).toJson( QJsonDocument::Indented ) ) ) {
        TW_LOGW( "vault", "vault index: cannot write %s",
                 indexPath_.toUtf8().constData() );
        return;
    }
    ++indexWrites_;
}

bool SVaultIndex::isConflictCopy( const QString &fileName, QString *original,
                                  QString *tool )
{
    // Syncthing: `<base>.sync-conflict-<yyyymmdd>-<hhmmss>[-<device>]<.ext>`.
    static const QRegularExpression syncthing(
        QStringLiteral( "^(.*)\\.sync-conflict-\\d{8}-\\d{6}(?:-[A-Za-z0-9]{7})?((?:\\.[^.]*)?)$" ) );
    // Nextcloud: `<base> (conflicted copy <date> <time>)<.ext>`; Dropbox:
    // `<base> (<who>'s conflicted copy <date>[ (n)])<.ext>`. One shape, told
    // apart by whether anything precedes "conflicted copy".
    static const QRegularExpression copy(
        QStringLiteral( "^(.*?) \\(([^()]*?)\\s*conflicted copy[^()]*(?:\\(\\d+\\)[^()]*)?\\)((?:\\.[^.()]*)*)$" ),
        QRegularExpression::CaseInsensitiveOption );

    QRegularExpressionMatch m = syncthing.match( fileName );
    if( m.hasMatch() ) {
        if( original ) *original = m.captured( 1 ) + m.captured( 2 );
        if( tool ) *tool = QStringLiteral( "syncthing" );
        return true;
    }
    m = copy.match( fileName );
    if( m.hasMatch() ) {
        if( original ) *original = m.captured( 1 ) + m.captured( 3 );
        if( tool )
            *tool = m.captured( 2 ).trimmed().isEmpty()
                ? QStringLiteral( "nextcloud" ) : QStringLiteral( "dropbox" );
        return true;
    }
    return false;
}

QString SVaultIndex::hashFile( const QString &absPath, QString *err )
{
    QFile f( absPath );
    if( !f.open( QIODevice::ReadOnly ) ) {
        if( err ) *err = f.errorString();
        return QString();
    }
    QCryptographicHash h( QCryptographicHash::Sha256 );
    if( !h.addData( &f ) ) {
        if( err ) *err = QStringLiteral( "read failed: " ) + f.errorString();
        return QString();
    }
    return QStringLiteral( "sha256:" ) + QString::fromLatin1( h.result().toHex() );
}

void SVaultIndex::walk_( const QString &absDir, QSet<QString> *seenFiles,
                         QStringList *dirs )
{
    dirs->append( absDir );
    const QFileInfoList list = QDir( absDir ).entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden
            | QDir::System,
        QDir::Name );
    for( const QFileInfo &fi : list ) {
        const QString name = fi.fileName();
        // qbx's own folders, the sync tools' bookkeeping and temp files.
        if( name.startsWith( QLatin1Char( '.' ) ) ) continue;
        if( fi.isDir() ) {
            if( fi.isSymLink() ) continue;
            walk_( fi.absoluteFilePath(), seenFiles, dirs );
            continue;
        }
        if( !fi.isFile() ) continue;
        const QString rel = relOf_( fi.absoluteFilePath() );

        QString original, tool;
        if( isConflictCopy( name, &original, &tool ) ) {
            const QString relOrig = QFileInfo( rel ).path() == QLatin1String( "." )
                ? original
                : QFileInfo( rel ).path() + QLatin1Char( '/' ) + original;
            conflicts_.append( { rel, relOrig, tool } );
            // Once per process and vault: a rescan must not repeat it.
            const QString key = vaultId_ + QLatin1Char( '/' ) + rel;
            if( !reportedConflicts_.contains( key ) ) {
                reportedConflicts_.insert( key );
                TW_LOGW( "vault", "vault: '%s' is a %s conflict copy of '%s'; "
                         "it is not indexed. Keep one of the two files.",
                         rel.toUtf8().constData(), tool.toUtf8().constData(),
                         relOrig.toUtf8().constData() );
            }
            continue;
        }

        if( name.endsWith( kSidecarSuffix ) ) {
            Sidecar sc;
            QFile f( fi.absoluteFilePath() );
            if( f.open( QIODevice::ReadOnly ) ) {
                const QJsonObject o = QJsonDocument::fromJson( f.readAll() ).object();
                sc.hash  = o.value( QStringLiteral( "hash" ) ).toString();
                sc.size  = (qint64)o.value( QStringLiteral( "size" ) ).toDouble( -1 );
                sc.note  = o.value( QStringLiteral( "note" ) ).toString();
                sc.added = o.value( QStringLiteral( "added" ) ).toString();
                for( const QJsonValue &t : o.value( QStringLiteral( "tags" ) ).toArray() )
                    if( !t.toString().isEmpty() ) sc.tags << t.toString();
                std::sort( sc.tags.begin(), sc.tags.end() );
                sc.valid = sc.hash.startsWith( QLatin1String( "sha256:" ) );
            }
            if( !sc.valid )
                TW_LOGW( "vault", "vault: sidecar '%s' cannot be read; ignored",
                         rel.toUtf8().constData() );
            sidecars_.insert( rel, sc );
            continue;
        }

        seenFiles->insert( rel );
        const qint64 size  = fi.size();
        const qint64 mtime = mtimeOf( fi );
        auto it = entries_.find( rel );
        // THE LAZY RULE (§3.5): same size and mtime, same hash; nothing read.
        if( it != entries_.end() && it->size == size && it->mtime == mtime
            && !it->hash.isEmpty() )
            continue;
        Entry e;
        e.size  = size;
        e.mtime = mtime;
        entries_.insert( rel, e );
        queueHash_( rel, e );
    }
}

void SVaultIndex::rescan()
{
    scanScheduled_ = false;
    debounce_->stop();
    if( !active_ ) return;
    ++scans_;

    if( !QFileInfo( root_ ).isDir() ) {
        // The folder went away under a running qbx (an unmounted drive). The
        // index is kept: it is the machine's memory of the vault, and the
        // folder may come back.
        TW_LOGW( "vault", "vault index: %s is gone; nothing rescanned",
                 root_.toUtf8().constData() );
        return;
    }

    sidecars_.clear();
    conflicts_.clear();
    QSet<QString> seen;
    QStringList dirs;
    walk_( root_, &seen, &dirs );

    // Gone from disk: gone from the index (a rename is a new path; the hash
    // finds it again once the new path is hashed).
    for( auto it = entries_.begin(); it != entries_.end(); ) {
        if( !seen.contains( it.key() ) ) {
            inFlight_.remove( it.key() );
            it = entries_.erase( it );
        } else {
            ++it;
        }
    }
    rebuildByHash_();
    noteDuplicates_();

    // Watch exactly the folders walked.
    const QStringList watched = watcher_->directories();
    const QSet<QString> want( dirs.begin(), dirs.end() );
    QStringList drop;
    for( const QString &d : watched )
        if( !want.contains( d ) ) drop << d;
    if( !drop.isEmpty() ) watcher_->removePaths( drop );
    QStringList add;
    const QSet<QString> have( watched.begin(), watched.end() );
    for( const QString &d : dirs )
        if( !have.contains( d ) ) add << d;
    if( !add.isEmpty() ) watcher_->addPaths( add );

    TW_LOGD( "vault", "vault index: scan %d -- %d files, %d queued, %d "
             "sidecars, %d conflict copies", scans_, (int)entries_.size(),
             (int)inFlight_.size(), (int)sidecars_.size(), (int)conflicts_.size() );
    scheduleSave_();
    emit indexChanged();
}

void SVaultIndex::queueHash_( const QString &rel, const Entry &e )
{
    const auto fl = inFlight_.constFind( rel );
    if( fl != inFlight_.constEnd() && fl->first == e.size && fl->second == e.mtime )
        return;   // already queued for exactly this state
    inFlight_.insert( rel, qMakePair( e.size, e.mtime ) );

    const QString abs = absOf_( rel );
    const quint64 gen = gen_;
    const qint64 size = e.size, mtime = e.mtime;
    pool_->start( [this, abs, rel, gen, size, mtime] {
        QElapsedTimer t;
        t.start();
        const QString hash = hashFile( abs );
        const QFileInfo after( abs );
        // STABLE: the bytes read are the bytes the scan saw. A file a sync
        // tool is still writing is hashed again by the next scan instead.
        const bool stable = !hash.isEmpty() && after.exists()
                            && after.size() == size && mtimeOf( after ) == mtime;
        const qint64 ms = t.elapsed();
        QMetaObject::invokeMethod( this, [this, gen, rel, size, mtime, hash,
                                          stable, ms] {
            if( stable ) {
                hashedBytes_ += size;
                hashMs_ += ms;
            }
            applyHash_( gen, rel, size, mtime, hash, stable );
        }, Qt::QueuedConnection );
    } );
}

void SVaultIndex::applyHash_( quint64 gen, const QString &rel, qint64 size,
                              qint64 mtime, const QString &hash, bool stable )
{
    if( gen != gen_ ) return;   // a previous binding's
    const auto fl = inFlight_.constFind( rel );
    if( fl != inFlight_.constEnd() && fl->first == size && fl->second == mtime )
        inFlight_.erase( fl );
    auto it = entries_.find( rel );
    if( it == entries_.end() || it->size != size || it->mtime != mtime )
        return;   // the scan has moved on; its own job is queued
    if( !stable ) {
        TW_LOGI( "vault", "vault index: '%s' changed while it was read; the "
                 "next scan hashes it", rel.toUtf8().constData() );
        // Forget the stat, so the next scan queues it again.
        it->size = -1;
        if( inFlight_.isEmpty() ) debounce_->start();
        return;
    }
    it->hash = hash;
    ++rehashes_;
    byHash_[ hash ].append( rel );
    std::sort( byHash_[ hash ].begin(), byHash_[ hash ].end() );
    noteDuplicates_( hash );
    if( inFlight_.isEmpty() && hashMs_ > 0 ) {
        TW_LOGI( "vault", "vault index: hashed %.1f MB in %lld ms (%.0f MB/s), "
                 "%d hashes so far", hashedBytes_ / 1.0e6, (long long)hashMs_,
                 hashedBytes_ / 1.0e3 / (double)hashMs_, rehashes_ );
    }
    scheduleSave_();
    emit indexChanged();
}

void SVaultIndex::rebuildByHash_()
{
    byHash_.clear();
    for( auto it = entries_.cbegin(); it != entries_.cend(); ++it )
        if( !it->hash.isEmpty() ) byHash_[ it->hash ].append( it.key() );
    for( auto it = byHash_.begin(); it != byHash_.end(); ++it )
        std::sort( it->begin(), it->end() );
}

void SVaultIndex::noteDuplicates_( const QString &only )
{
    for( auto it = byHash_.cbegin(); it != byHash_.cend(); ++it ) {
        if( it->size() < 2 ) continue;
        if( !only.isEmpty() && it.key() != only ) continue;
        const QString key = vaultId_ + QLatin1Char( '|' ) + it.key()
                            + QLatin1Char( '|' ) + it->join( QLatin1Char( '|' ) );
        if( reportedDuplicates_.contains( key ) ) continue;
        reportedDuplicates_.insert( key );
        // Noted, never touched: two locations of one item.
        TW_LOGI( "vault", "vault: one item in %d places (%s): %s",
                 (int)it->size(), it.key().toUtf8().constData(),
                 it->join( QStringLiteral( ", " ) ).toUtf8().constData() );
    }
}

bool SVaultIndex::isIdle() const
{
    return !scanScheduled_ && !debounce_->isActive() && inFlight_.isEmpty();
}

bool SVaultIndex::waitIdle( int timeoutMs )
{
    QElapsedTimer t;
    t.start();
    while( !isIdle() ) {
        if( t.elapsed() > timeoutMs ) return false;
        QCoreApplication::processEvents( QEventLoop::AllEvents, 20 );
        QThread::msleep( 2 );
    }
    QCoreApplication::processEvents();
    // Idle includes "on disk": whoever waited may be about to exit.
    if( isIdle() && saveTimer_->isActive() ) {
        saveTimer_->stop();
        saveIndex_();
    }
    return isIdle();
}

bool SVaultIndex::contains( const QString &relPath ) const
{
    return entries_.contains( relPath );
}

QString SVaultIndex::hashOf( const QString &relPath ) const
{
    return entries_.value( relPath ).hash;
}

QStringList SVaultIndex::pathsOf( const QString &hash ) const
{
    return byHash_.value( hash );
}

const SVaultIndex::Sidecar *SVaultIndex::sidecarFor_( const QString &hash ) const
{
    // Beside one of the item's files first: that is where the user put it.
    for( const QString &p : byHash_.value( hash ) ) {
        const auto it = sidecars_.constFind( p + kSidecarSuffix );
        if( it != sidecars_.constEnd() && it->valid ) return &*it;
    }
    // Else a sidecar whose own file is gone, naming this hash: RE-PAIRED.
    QStringList keys = sidecars_.keys();
    std::sort( keys.begin(), keys.end() );
    for( const QString &k : keys ) {
        // constFind, not operator[]: a const QHash's [] returns a COPY.
        const auto sc = sidecars_.constFind( k );
        if( !sc->valid || sc->hash != hash ) continue;
        const QString file = k.left( k.size() - kSidecarSuffix.size() );
        if( entries_.contains( file ) ) continue;   // it belongs to that file
        return &*sc;
    }
    return nullptr;
}

QStringList SVaultIndex::tagsOf( const QString &hash ) const
{
    const Sidecar *sc = sidecarFor_( hash );
    return sc ? sc->tags : QStringList();
}

QString SVaultIndex::noteOf( const QString &hash ) const
{
    const Sidecar *sc = sidecarFor_( hash );
    return sc ? sc->note : QString();
}

QString SVaultIndex::writeSidecar( const QString &relPath,
                                   const QStringList &tags, const QString &note )
{
    if( !active_ ) return QStringLiteral( "no vault is open" );
    auto it = entries_.find( relPath );
    if( it == entries_.end() )
        return QStringLiteral( "'%1' is not a vault item" ).arg( relPath );
    const QString abs = absOf_( relPath );
    if( it->hash.isEmpty() ) {
        // §3.3: nothing is recorded about an item before it has an identity.
        QString err;
        const QString h = hashFile( abs, &err );
        if( h.isEmpty() ) return QStringLiteral( "cannot hash: " ) + err;
        const QFileInfo fi( abs );
        it->size  = fi.size();
        it->mtime = mtimeOf( fi );
        it->hash  = h;
        inFlight_.remove( relPath );
        ++rehashes_;
        rebuildByHash_();
    }

    const QString scRel = relPath + kSidecarSuffix;
    const Sidecar old = sidecars_.value( scRel );
    QStringList sorted = tags;
    sorted.removeAll( QString() );
    sorted.removeDuplicates();
    std::sort( sorted.begin(), sorted.end() );

    Sidecar sc;
    sc.hash  = it->hash;
    sc.size  = it->size;
    sc.tags  = sorted;
    sc.note  = note;
    sc.added = old.valid && !old.added.isEmpty()
        ? old.added
        : QDateTime::currentDateTimeUtc().toString( Qt::ISODate );
    sc.valid = true;

    QJsonObject o;
    o.insert( QStringLiteral( "format" ), kSidecarFormat );
    o.insert( QStringLiteral( "hash" ), sc.hash );
    o.insert( QStringLiteral( "size" ), (double)sc.size );
    o.insert( QStringLiteral( "tags" ), QJsonArray::fromStringList( sc.tags ) );
    o.insert( QStringLiteral( "note" ), sc.note );
    o.insert( QStringLiteral( "added" ), sc.added );
    const QByteArray bytes = QJsonDocument( o ).toJson( QJsonDocument::Indented );

    // §3.11: a write a sync tool would see must be a write that was needed.
    QFile cur( absOf_( scRel ) );
    if( cur.open( QIODevice::ReadOnly ) && cur.readAll() == bytes ) {
        sidecars_.insert( scRel, sc );
        return QString();
    }
    cur.close();
    if( !writeWhole( absOf_( scRel ), bytes ) )
        return QStringLiteral( "cannot write " ) + scRel;
    ++sidecarWrites_;
    sidecars_.insert( scRel, sc );
    TW_LOGI( "vault", "vault: sidecar %s written (%d tags)",
             scRel.toUtf8().constData(), (int)sc.tags.size() );
    scheduleSave_();
    emit indexChanged();
    return QString();
}

QString SVaultIndex::describe() const
{
    int hashed = 0;
    for( const Entry &e : entries_ ) if( !e.hash.isEmpty() ) ++hashed;
    int dups = 0;
    for( const QStringList &ps : byHash_ ) if( ps.size() > 1 ) ++dups;
    int orphans = 0, repaired = 0;
    for( auto it = sidecars_.cbegin(); it != sidecars_.cend(); ++it ) {
        const QString file = it.key().left( it.key().size() - kSidecarSuffix.size() );
        if( entries_.contains( file ) ) continue;
        ++orphans;
        if( !it->valid || !byHash_.contains( it->hash ) ) continue;
        // Re-paired only when the item has no sidecar beside one of its files.
        if( sidecarFor_( it->hash ) == &*it ) ++repaired;
    }
    QStringList cl;
    for( const Conflict &c : conflicts_ ) cl << c.path + QLatin1Char( '>' ) + c.original;
    std::sort( cl.begin(), cl.end() );

    QStringList f;
    f << QStringLiteral( "active=" ) + QString::number( active_ ? 1 : 0 )
      << QStringLiteral( "root=" ) + root_
      << QStringLiteral( "index=" ) + indexPath_
      << QStringLiteral( "indexOutsideVault=" )
         + QString::number( indexOutsideVault_ ? 1 : 0 )
      << QStringLiteral( "files=" ) + QString::number( entries_.size() )
      << QStringLiteral( "hashed=" ) + QString::number( hashed )
      << QStringLiteral( "pending=" ) + QString::number( inFlight_.size() )
      << QStringLiteral( "items=" ) + QString::number( byHash_.size() )
      << QStringLiteral( "duplicates=" ) + QString::number( dups )
      << QStringLiteral( "conflicts=" ) + QString::number( conflicts_.size() )
      << QStringLiteral( "sidecars=" ) + QString::number( sidecars_.size() )
      << QStringLiteral( "orphanSidecars=" ) + QString::number( orphans )
      << QStringLiteral( "repaired=" ) + QString::number( repaired )
      << QStringLiteral( "rehashes=" ) + QString::number( rehashes_ )
      << QStringLiteral( "scans=" ) + QString::number( scans_ )
      << QStringLiteral( "sidecarWrites=" ) + QString::number( sidecarWrites_ )
      << QStringLiteral( "indexWrites=" ) + QString::number( indexWrites_ )
      << QStringLiteral( "watched=" )
         + QString::number( watcher_ ? watcher_->directories().size() : 0 )
      << QStringLiteral( "conflictList=" ) + cl.join( QLatin1Char( ';' ) );
    return f.join( QLatin1Char( '|' ) );
}
