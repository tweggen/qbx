#include "app/shell/sroamingprefs.h"
#include "app/servicesui/soptions.h"

#include "tw/core/twlog.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>

#include <algorithm>
#include <cmath>
#include <limits>

using sprefgroups::Group;

namespace {

// The layout version of a group file this build writes. A file that states
// another one is read for the keys it holds and written back with its own
// number untouched (a newer build elsewhere wrote it).
constexpr int kGroupFormat = 1;

const QLatin1String kValues( "values" );

// JSON -> the QVariant SSettings' callers already expect from the INI: a
// string, a bool, a number, a string list. An integral number reads as an
// int, so `toString()` spells it as the INI would ("2", not "2.0").
QVariant fromJson( const QJsonValue &v )
{
    if( v.isString() ) return v.toString();
    if( v.isBool() )   return v.toBool();
    if( v.isDouble() ) {
        const double d = v.toDouble();
        if( std::isfinite( d ) && d == std::floor( d )
            && d >= double( std::numeric_limits<int>::min() )
            && d <= double( std::numeric_limits<int>::max() ) )
            return int( d );
        return d;
    }
    if( v.isArray() ) {
        const QJsonArray a = v.toArray();
        QStringList strings;
        for( const QJsonValue &e : a ) {
            if( !e.isString() ) return a.toVariantList();
            strings << e.toString();
        }
        return strings;
    }
    // An object is not something this build writes; it is handed on as it
    // is, never "corrected" (a restore never writes).
    return v.toVariant();
}

}  // namespace

QString SRoamingPrefs::conflictOriginal( const QString &fileName )
{
    // Nextcloud and ownCloud desktop: `name (conflicted copy 2026-12-04 101010).json`;
    // Dropbox: `name (Laptop's conflicted copy 2026-12-04).json`.
    static const QRegularExpression paren(
        QStringLiteral( "^(.+?) \\([^()]*conflicted copy[^()]*\\)\\.json$" ) );
    // Syncthing: `name.sync-conflict-20261204-101010-ABCDEFG.json`.
    static const QRegularExpression syncthing(
        QStringLiteral( "^(.+?)\\.sync-conflict-[0-9]{8}-[0-9]{6}(?:-[A-Z0-9]+)?\\.json$" ) );
    // ownCloud's older spelling: `name_conflict-20261204-101010.json`.
    static const QRegularExpression owncloud(
        QStringLiteral( "^(.+?)_conflict-[0-9]{8}-[0-9]{6}\\.json$" ) );
    for( const QRegularExpression *re : { &paren, &syncthing, &owncloud } ) {
        const QRegularExpressionMatch m = re->match( fileName );
        if( m.hasMatch() ) return m.captured( 1 ) + QStringLiteral( ".json" );
    }
    return QString();
}

QString SRoamingPrefs::dir_() const
{
    return QDir( root_ ).filePath( QStringLiteral( ".prefs" ) );
}

QString SRoamingPrefs::path_( Group g ) const
{
    return QDir( dir_() ).filePath( sprefgroups::stem( g ) + QStringLiteral( ".json" ) );
}

SRoamingPrefs::Cached SRoamingPrefs::load_( Group g ) const
{
    Cached c;
    const QFileInfo fi( path_( g ) );
    if( !fi.isFile() ) return c;
    c.exists = true;
    c.size   = fi.size();
    c.mtime  = fi.lastModified().toMSecsSinceEpoch();
    c.ctime  = fi.metadataChangeTime().toMSecsSinceEpoch();
    QFile f( fi.filePath() );
    if( !f.open( QIODevice::ReadOnly ) ) {
        TW_LOGW( "vault", "roaming prefs: %s cannot be read",
                 fi.filePath().toUtf8().constData() );
        return c;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson( f.readAll(), &err );
    if( err.error != QJsonParseError::NoError || !doc.isObject()
        || !doc.object().value( kValues ).isObject() ) {
        TW_LOGW( "vault", "roaming prefs: %s is not a group file (%s); it is "
                 "not read and not rewritten",
                 fi.filePath().toUtf8().constData(),
                 err.error != QJsonParseError::NoError
                     ? err.errorString().toUtf8().constData()
                     : "no \"values\" object" );
        return c;
    }
    c.valid = true;
    c.whole = doc.object();
    return c;
}

const SRoamingPrefs::Cached &SRoamingPrefs::cached_( Group g ) const
{
    // Re-read when the file changed under us -- a sync tool replacing it while
    // qbx runs is exactly the newest write winning.
    const QFileInfo fi( path_( g ) );
    auto it = cache_.find( int( g ) );
    if( it != cache_.end() ) {
        const bool exists = fi.isFile();
        if( exists == it->exists
            && ( !exists
                 || ( fi.size() == it->size
                      && fi.lastModified().toMSecsSinceEpoch() == it->mtime
                      && fi.metadataChangeTime().toMSecsSinceEpoch() == it->ctime ) ) )
            return *it;
    }
    it = cache_.insert( int( g ), load_( g ) );
    return *it;
}

bool SRoamingPrefs::writeWhole_( Group g, const QJsonObject &whole )
{
    if( !QDir().mkpath( dir_() ) ) {
        TW_LOGW( "vault", "roaming prefs: %s cannot be created",
                 dir_().toUtf8().constData() );
        return false;
    }
    // Whole and atomic (plan 59 §3.11): a sync tool never sees half a file,
    // and there is no lock file beside it. Qt sorts an object's keys, so the
    // same values always give the same bytes.
    const QByteArray bytes = QJsonDocument( whole ).toJson( QJsonDocument::Indented );
    QSaveFile f( path_( g ) );
    if( !f.open( QIODevice::WriteOnly ) || f.write( bytes ) != bytes.size() ) {
        f.cancelWriting();
        TW_LOGW( "vault", "roaming prefs: %s cannot be written",
                 path_( g ).toUtf8().constData() );
        return false;
    }
    if( !f.commit() ) {
        TW_LOGW( "vault", "roaming prefs: %s cannot be written",
                 path_( g ).toUtf8().constData() );
        return false;
    }
    cache_.insert( int( g ), load_( g ) );
    return true;
}

void SRoamingPrefs::bind( const QString &vaultRoot, const QString &vaultId,
                          QSettings &ini )
{
    unbind();
    if( vaultRoot.isEmpty() ) return;
    root_ = vaultRoot;
    id_   = vaultId;
    migrate_( ini );
    scanConflicts_();
    TW_LOGI( "vault", "roaming prefs: %s (vault %s)%s",
             dir_().toUtf8().constData(), id_.toUtf8().constData(),
             migrated_ ? "" : "; first use not completed" );
}

void SRoamingPrefs::unbind()
{
    root_.clear();
    id_.clear();
    cache_.clear();
    migrated_ = false;
    conflicts_.clear();
}

void SRoamingPrefs::migrate_( QSettings &ini )
{
    // ONCE per vault per machine (plan 59 §3.10). The marker is a machine
    // fact in this machine's INI: the vault cannot hold it, because every
    // device that binds the vault has its own first use.
    const QString markerKey = QString::fromLatin1( SOpt::VaultPrefsMigrated );
    QStringList done = ini.value( markerKey ).toStringList();
    if( done.contains( id_ ) ) {
        migrated_ = true;
        return;
    }

    bool ok = true;
    int copied = 0;
    for( Group g : sprefgroups::roamingGroups() ) {
        // A group file that exists is the vault's answer and wins: another
        // device wrote it, or an earlier start did. Never overwritten.
        if( QFileInfo::exists( path_( g ) ) ) continue;
        QJsonObject values;
        for( const QString &key : sprefgroups::keysOf( g ) )
            if( ini.contains( key ) )
                values.insert( key, QJsonValue::fromVariant( ini.value( key ) ) );
        // Nothing to copy, nothing written: an untouched INI leaves the
        // vault untouched too.
        if( values.isEmpty() ) continue;
        QJsonObject whole;
        whole.insert( QStringLiteral( "format" ), kGroupFormat );
        whole.insert( QStringLiteral( "group" ), sprefgroups::stem( g ) );
        whole.insert( kValues, values );
        if( writeWhole_( g, whole ) ) {
            ++migrationWrites_;
            ++copied;
            TW_LOGI( "vault", "roaming prefs: first use copied %d value(s) "
                     "from the INI into %s", int( values.size() ),
                     path_( g ).toUtf8().constData() );
        } else {
            ok = false;
        }
    }
    // Marked only when every copy landed, so a read-only vault is tried again
    // at the next start rather than silently skipped for good -- and only
    // when something WAS copied: a first use with nothing to copy writes
    // nothing at all, the INI included (the vault's own files are then the
    // only answer, and a later first use can still copy only into groups
    // that have no file, so no vault value is ever overwritten).
    if( !ok || copied == 0 ) return;
    done << id_;
    ini.setValue( markerKey, done );
    ini.sync();
    migrated_ = true;
}

void SRoamingPrefs::scanConflicts_()
{
    conflicts_.clear();
    const QDir dir( dir_() );
    if( !dir.exists() ) return;
    // Sorted by code point here, not by QDir's (locale-aware) order, so the
    // list reads the same on every machine.
    QStringList names = dir.entryList( QDir::Files | QDir::Hidden );
    std::sort( names.begin(), names.end() );
    for( const QString &name : names ) {
        const QString original = conflictOriginal( name );
        if( original.isEmpty() ) continue;
        conflicts_ << name;
        const QString abs = dir.filePath( name );
        if( reported_.contains( abs ) ) continue;
        reported_.insert( abs );
        ++conflictReports_;
        // Told once (plan 59 §3.11), naming both files. Neither is touched:
        // which one the user meant is theirs to say.
        TW_LOGW( "vault", "roaming prefs: '%s' is a sync tool's conflict copy "
                 "of '%s' in %s; only '%s' is read. Keep the one you want and "
                 "delete the other.",
                 name.toUtf8().constData(), original.toUtf8().constData(),
                 dir_().toUtf8().constData(), original.toUtf8().constData() );
    }
}

bool SRoamingPrefs::read( Group g, const QString &key, QVariant *out ) const
{
    if( !isBound() || !sprefgroups::isRoaming( g ) ) return false;
    const Cached &c = cached_( g );
    if( !c.valid ) return false;
    const QJsonValue v = c.whole.value( kValues ).toObject().value( key );
    if( v.isUndefined() || v.isNull() ) return false;
    if( out ) *out = fromJson( v );
    return true;
}

SRoamingPrefs::WriteResult SRoamingPrefs::write( Group g, const QString &key,
                                                 const QVariant &val )
{
    if( !isBound() || !sprefgroups::isRoaming( g ) ) return WriteResult::Unbound;
    // The file AS IT IS ON DISK NOW, never the cache: whatever another device
    // put in it since it was read stays.
    const Cached fresh = load_( g );
    if( fresh.exists && !fresh.valid ) {
        ++refused_;
        TW_LOGW( "vault", "roaming prefs: %s cannot be parsed, so '%s' is not "
                 "written there (the INI keeps it)",
                 path_( g ).toUtf8().constData(), key.toUtf8().constData() );
        return WriteResult::Refused;
    }
    QJsonObject whole = fresh.whole;
    if( !fresh.exists ) {
        whole.insert( QStringLiteral( "format" ), kGroupFormat );
        whole.insert( QStringLiteral( "group" ), sprefgroups::stem( g ) );
    }
    QJsonObject values = whole.value( kValues ).toObject();
    const QJsonValue nv = QJsonValue::fromVariant( val );
    if( fresh.exists && values.contains( key ) && values.value( key ) == nv ) {
        cache_.insert( int( g ), fresh );
        return WriteResult::Unchanged;
    }
    values.insert( key, nv );
    whole.insert( kValues, values );
    if( !writeWhole_( g, whole ) ) {
        ++refused_;
        return WriteResult::Refused;
    }
    ++groupWrites_;
    scanConflicts_();
    return WriteResult::Written;
}

SRoamingPrefs::WriteResult SRoamingPrefs::remove( Group g, const QString &key )
{
    if( !isBound() || !sprefgroups::isRoaming( g ) ) return WriteResult::Unbound;
    const Cached fresh = load_( g );
    if( !fresh.exists ) return WriteResult::Unchanged;
    if( !fresh.valid ) {
        ++refused_;
        TW_LOGW( "vault", "roaming prefs: %s cannot be parsed, so '%s' is not "
                 "removed from it", path_( g ).toUtf8().constData(),
                 key.toUtf8().constData() );
        return WriteResult::Refused;
    }
    QJsonObject whole = fresh.whole;
    QJsonObject values = whole.value( kValues ).toObject();
    if( !values.contains( key ) ) {
        cache_.insert( int( g ), fresh );
        return WriteResult::Unchanged;
    }
    values.remove( key );
    whole.insert( kValues, values );
    if( !writeWhole_( g, whole ) ) {
        ++refused_;
        return WriteResult::Refused;
    }
    ++groupWrites_;
    scanConflicts_();
    return WriteResult::Written;
}

QString SRoamingPrefs::describe() const
{
    QStringList files, unreadable;
    if( isBound() ) {
        for( Group g : sprefgroups::roamingGroups() ) {
            const Cached &c = cached_( g );
            if( c.exists ) files << sprefgroups::stem( g );
            if( c.exists && !c.valid ) unreadable << sprefgroups::stem( g );
        }
    }
    QStringList f;
    f << QStringLiteral( "bound=" ) + QString::number( isBound() ? 1 : 0 )
      << QStringLiteral( "root=" ) + root_
      << QStringLiteral( "migrated=" ) + QString::number( migrated_ ? 1 : 0 )
      << QStringLiteral( "migrationWrites=" ) + QString::number( migrationWrites_ )
      << QStringLiteral( "groupWrites=" ) + QString::number( groupWrites_ )
      << QStringLiteral( "conflictReports=" ) + QString::number( conflictReports_ )
      << QStringLiteral( "conflicts=" ) + conflicts_.join( QLatin1Char( ';' ) )
      << QStringLiteral( "files=" ) + files.join( QLatin1Char( ',' ) )
      << QStringLiteral( "unreadable=" ) + unreadable.join( QLatin1Char( ',' ) )
      << QStringLiteral( "refused=" ) + QString::number( refused_ );
    return f.join( QLatin1Char( '|' ) );
}
