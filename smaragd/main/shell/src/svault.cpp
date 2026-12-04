#include "app/shell/svault.h"
#include "app/shell/ssettings.h"
#include "app/servicesui/soptions.h"

#include "tw/core/twlog.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUuid>

namespace {

// Absolute and cleaned, so "the same folder" compares equal however it was
// spelled (a trailing slash, a relative env value, a `..`).
QString normalised( const QString &path )
{
    return QDir::cleanPath( QFileInfo( path ).absoluteFilePath() );
}

// The whole file at once, through QSaveFile (plan 59 §3.11): a sync tool never
// sees a partial file, and there is no lock file beside it.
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

QString readTrimmed( const QString &path, bool *ok )
{
    QFile f( path );
    *ok = f.open( QIODevice::ReadOnly );
    if( !*ok ) return QString();
    return QString::fromUtf8( f.readAll() ).trimmed();
}

const char *kIdFile     = ".vault/id";
const char *kFormatFile = ".vault/format";
// The layout version this build writes into a vault that has none (§3.2).
constexpr int kFormat = 1;

}  // namespace

SVault &SVault::instance()
{
    static SVault v;
    return v;
}

QString SVault::stateName( State s )
{
    switch( s ) {
    case State::Absent:      return QStringLiteral( "absent" );
    case State::Disabled:    return QStringLiteral( "disabled" );
    case State::Unavailable: return QStringLiteral( "unavailable" );
    case State::Present:     return QStringLiteral( "present" );
    }
    return QStringLiteral( "?" );
}

QString SVault::sourceName( Source s )
{
    switch( s ) {
    case Source::None:     return QStringLiteral( "none" );
    case Source::Env:      return QStringLiteral( "env" );
    case Source::Settings: return QStringLiteral( "settings" );
    }
    return QStringLiteral( "?" );
}

void SVault::init()
{
    // The environment first, and it WINS (see the header). Read on every
    // init() rather than cached, so a re-init is exactly a fresh start.
    const QString env =
        QString::fromLocal8Bit( qgetenv( "SMARAGD_VAULT_DIR" ) ).trimmed();
    if( env == QLatin1String( "off" ) ) {
        TW_LOGI( "vault", "vault: DISABLED by SMARAGD_VAULT_DIR=off" );
        set_( State::Disabled, Source::Env, QString(), QString(), 0, QString() );
        return;
    }
    if( !env.isEmpty() ) {
        const QString root = normalised( env );
        QString id;
        int format = 0;
        // Created if missing: a test knob names a folder of its own, as
        // SMARAGD_PLUGIN_CACHE_DIR does (sapplication.cpp mkpaths it).
        const QString why = open_( root, /*mayCreate*/ true, &id, &format );
        if( why.isEmpty() ) {
            TW_LOGI( "vault", "vault: from SMARAGD_VAULT_DIR: %s (id %s)",
                     root.toUtf8().constData(), id.toUtf8().constData() );
            set_( State::Present, Source::Env, root, id, format, QString() );
        } else {
            TW_LOGW( "vault", "vault: SMARAGD_VAULT_DIR=%s unavailable: %s",
                     root.toUtf8().constData(), why.toUtf8().constData() );
            set_( State::Unavailable, Source::Env, root, QString(), 0, why );
        }
        return;
    }

    const QString configured = SSettings::instance()
        .value( SOpt::VaultPath, SOpt::def( SOpt::VaultPath ) ).toString().trimmed();
    if( configured.isEmpty() ) {
        // Invariant 9: nothing configured, nothing touched. No folder is
        // looked at, let alone created, until something needs the vault.
        set_( State::Absent, Source::None, QString(), QString(), 0, QString() );
        return;
    }
    const QString root = normalised( configured );
    QString id;
    int format = 0;
    // OPENED, never created (see the header): the user confirmed this folder
    // once, and a folder missing now is a drive or a sync that is not there
    // yet -- not an invitation to mint a second vault id at its path.
    const QString why = open_( root, /*mayCreate*/ false, &id, &format );
    if( why.isEmpty() ) {
        TW_LOGI( "vault", "vault: %s (id %s)", root.toUtf8().constData(),
                 id.toUtf8().constData() );
        set_( State::Present, Source::Settings, root, id, format, QString() );
    } else {
        TW_LOGW( "vault", "vault: %s unavailable: %s",
                 root.toUtf8().constData(), why.toUtf8().constData() );
        set_( State::Unavailable, Source::Settings, root, QString(), 0, why );
    }
}

QString SVault::open_( const QString &root, bool mayCreate, QString *id,
                       int *format )
{
    QDir dir( root );
    if( !dir.exists() ) {
        if( QFileInfo::exists( root ) )
            return QStringLiteral( "it is a file, not a folder" );
        if( !mayCreate )
            return QStringLiteral( "the folder does not exist" );
        if( !QDir().mkpath( root ) )
            return QStringLiteral( "the folder cannot be created" );
        ++dirsCreated_;
    }

    // ADOPT an existing id as is (a second device of a synced vault, or this
    // device on its next start). It is NEVER rewritten -- not even with the
    // same bytes, which a sync tool would still see as a change.
    const QString idPath = dir.filePath( QLatin1String( kIdFile ) );
    if( QFileInfo( idPath ).isFile() ) {
        bool ok = false;
        const QString existing = readTrimmed( idPath, &ok );
        if( !ok ) return QStringLiteral( ".vault/id cannot be read" );
        // An empty id is most likely a sync caught half-way. Rewriting it
        // would fork the vault's identity, so it is reported and left alone.
        if( existing.isEmpty() )
            return QStringLiteral( ".vault/id is empty (it is never rewritten)" );
        *id = existing;
    } else {
        if( !dir.mkpath( QStringLiteral( ".vault" ) ) )
            return QStringLiteral( ".vault cannot be created" );
        const QString fresh = QUuid::createUuid().toString( QUuid::WithoutBraces );
        if( !writeWhole( idPath, fresh.toUtf8() + '\n' ) )
            return QStringLiteral( ".vault/id cannot be written" );
        ++idWrites_;
        TW_LOGI( "vault", "vault: new vault id %s written in %s",
                 fresh.toUtf8().constData(), root.toUtf8().constData() );
        *id = fresh;
    }

    // `.vault/format` is written only when it is MISSING. A present one is
    // read and left alone -- including a number this build does not know,
    // which a newer build on another device may have written; rewriting it
    // would downgrade that vault under the other device's feet.
    const QString formatPath = dir.filePath( QLatin1String( kFormatFile ) );
    if( QFileInfo( formatPath ).isFile() ) {
        bool ok = false;
        const int n = readTrimmed( formatPath, &ok ).toInt( &ok );
        *format = ok ? n : 0;
        if( *format != kFormat )
            TW_LOGW( "vault", "vault: %s has layout format '%d'; this build "
                     "writes %d and leaves the file alone",
                     root.toUtf8().constData(), *format, kFormat );
    } else {
        if( !writeWhole( formatPath, QByteArray::number( kFormat ) + '\n' ) )
            return QStringLiteral( ".vault/format cannot be written" );
        ++formatWrites_;
        *format = kFormat;
    }
    return QString();
}

void SVault::set_( State s, Source src, const QString &root, const QString &id,
                   int format, const QString &reason )
{
    reason_ = reason;
    if( s == state_ && src == source_ && root == root_ && id == id_
        && format == format_ )
        return;
    state_  = s;
    source_ = src;
    root_   = root;
    id_     = id;
    format_ = format;
    emit changed();
}

QString SVault::proposedRoot() const
{
    // The folder the user already chose, when it is the one that went missing:
    // proposing a fresh one beside it would be a second vault.
    if( state_ == State::Unavailable && source_ == Source::Settings
        && !root_.isEmpty() )
        return root_;

    QString docs = QStandardPaths::writableLocation( QStandardPaths::DocumentsLocation );
    if( docs.isEmpty() ) docs = QDir::homePath();
    // The product name is READ, never spelled (plan 51, check_product_name).
    QString product = QGuiApplication::applicationDisplayName();
    if( product.isEmpty() ) product = QCoreApplication::applicationName();
    return QDir::cleanPath( QDir( docs ).filePath(
        product + QStringLiteral( " Vault" ) ) );
}

QString SVault::choose( const QString &path )
{
    if( envOwnsLocation() ) {
        reason_ = QStringLiteral( "SMARAGD_VAULT_DIR sets the vault for this run" );
        return reason_;
    }
    const QString trimmed = path.trimmed();
    if( trimmed.isEmpty() ) {
        reason_ = QStringLiteral( "no folder was named" );
        return reason_;
    }
    const QString root = normalised( trimmed );
    QString id;
    int format = 0;
    // Created if missing -- the user has just confirmed exactly this.
    const QString why = open_( root, /*mayCreate*/ true, &id, &format );
    if( !why.isEmpty() ) {
        // Nothing stored, and an open vault stays open: a refused change
        // must not lose the one that works.
        TW_LOGW( "vault", "vault: %s refused: %s", root.toUtf8().constData(),
                 why.toUtf8().constData() );
        reason_ = why;
        return why;
    }
    SSettings::instance().setValue( SOpt::VaultPath, root );
    TW_LOGI( "vault", "vault: chosen %s (id %s)", root.toUtf8().constData(),
             id.toUtf8().constData() );
    set_( State::Present, Source::Settings, root, id, format, QString() );
    return QString();
}

QString SVault::forget()
{
    if( envOwnsLocation() ) {
        reason_ = QStringLiteral( "SMARAGD_VAULT_DIR sets the vault for this run" );
        return reason_;
    }
    // The KEY only. The folder and everything in it stay where they are, so
    // choosing it again later adopts the same vault, id and all.
    SSettings::instance().remove( SOpt::VaultPath );
    TW_LOGI( "vault", "vault: forgotten (%s left as it is)",
             root_.isEmpty() ? "no folder" : root_.toUtf8().constData() );
    set_( State::Absent, Source::None, QString(), QString(), 0, QString() );
    return QString();
}

bool SVault::request( const AskFn &ask )
{
    if( state_ == State::Present ) return true;
    if( state_ == State::Disabled ) {
        TW_LOGI( "vault", "vault: requested, but disabled (SMARAGD_VAULT_DIR=off)" );
        return false;
    }
    if( envOwnsLocation() ) {
        // The environment named a folder that could not be opened; asking the
        // user for another would be overruled by the same variable.
        TW_LOGW( "vault", "vault: requested, but SMARAGD_VAULT_DIR=%s is "
                 "unavailable: %s", root_.toUtf8().constData(),
                 reason_.toUtf8().constData() );
        return false;
    }

    return askAndChoose( ask, proposedRoot() );
}

bool SVault::askAndChoose( const AskFn &ask, const QString &proposal,
                           bool *confirmed )
{
    if( confirmed ) *confirmed = false;
    ++asks_;
    QString chosen;
    if( !ask || !ask( proposal, &chosen ) || chosen.trimmed().isEmpty() ) {
        ++declines_;
        TW_LOGI( "vault", "vault: location declined; nothing created" );
        return false;
    }
    if( confirmed ) *confirmed = true;
    return choose( chosen ).isEmpty();
}

QString SVault::describe() const
{
    const bool idValid = !id_.isEmpty() && !QUuid::fromString( id_ ).isNull();
    QStringList f;
    f << QStringLiteral( "state=" ) + stateName( state_ )
      << QStringLiteral( "source=" ) + sourceName( source_ )
      << QStringLiteral( "root=" ) + root_
      << QStringLiteral( "id=" ) + id_
      << QStringLiteral( "idValid=" ) + QString::number( idValid ? 1 : 0 )
      << QStringLiteral( "format=" ) + QString::number( format_ )
      << QStringLiteral( "configured=" )
         + QString::number( SSettings::instance().contains( SOpt::VaultPath ) ? 1 : 0 )
      << QStringLiteral( "created=" ) + QString::number( dirsCreated_ )
      << QStringLiteral( "idWrites=" ) + QString::number( idWrites_ )
      << QStringLiteral( "formatWrites=" ) + QString::number( formatWrites_ )
      << QStringLiteral( "asks=" ) + QString::number( asks_ )
      << QStringLiteral( "declined=" ) + QString::number( declines_ )
      << QStringLiteral( "reason=" ) + reason_
      << QStringLiteral( "proposal=" ) + proposedRoot();
    return f.join( QLatin1Char( '|' ) );
}
