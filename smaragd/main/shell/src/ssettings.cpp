#include <QRect>
#include "app/shell/ssettings.h"
#include "app/servicesui/soptions.h"

#include "app/shell/spluginsearchpathmerge.h"
#include "app/shell/sprefgroups.h"
#include "app/shell/sroamingprefs.h"
#include "app/shell/svault.h"

#include "tw/core/twlog.h"

#include <QFileInfo>
#include <QJsonValue>

namespace {
// Not a member: process-wide, and set before any SSettings exists.
bool g_testMode = false;
}

SSettings &SSettings::instance()
{
    static SSettings s;
    return s;
}

SSettings::SSettings()
    : settings_( QSettings::IniFormat, QSettings::UserScope,
                 "Smaragd", "smaragd" )  // check_product_name: allow -- frozen identity key, plan 51 §2
    , roaming_( std::make_unique<SRoamingPrefs>() )
{
}

SSettings::~SSettings() = default;

QString SSettings::configDir() const
{
    return QFileInfo( settings_.fileName() ).absolutePath();
}

QVariant SSettings::lookup_( const QString &key, const QVariant &def,
                            Source *src ) const
{
    const sprefgroups::Group g = sprefgroups::groupOf( key );
    if( g == sprefgroups::Group::Unclassified && !unclassifiedLogged_.contains( key ) ) {
        // Treated as a machine fact -- it stays where it always was -- and
        // said once. tools/check_pref_groups.py is what keeps product keys
        // out of here; a test's own key or a hand-edited INI may still land.
        unclassifiedLogged_.insert( key );
        TW_LOGW( "settings", "settings key '%s' is in no preference group "
                 "(sprefgroups.cpp); it is kept in the INI as a machine fact",
                 key.toUtf8().constData() );
    }
    // 1. The vault's group file (plan 59 §3.10).
    if( sprefgroups::isRoaming( g ) ) {
        QVariant v;
        if( roaming_->read( g, key, &v ) ) {
            if( src ) *src = Source::Vault;
            return v;
        }
    }
    // 2. This machine's INI.
    if( settings_.contains( key ) ) {
        if( src ) *src = Source::Ini;
        return settings_.value( key );
    }
    // 3. The built-in default.
    if( src ) *src = Source::Default;
    return def;
}

QVariant SSettings::value( const QString &key, const QVariant &def ) const
{
    return lookup_( key, def, nullptr );
}

QString SSettings::sourceOf( const QString &key ) const
{
    Source src = Source::Default;
    (void) lookup_( key, QVariant(), &src );
    switch( src ) {
    case Source::Vault:   return QStringLiteral( "vault" );
    case Source::Ini:     return QStringLiteral( "ini" );
    case Source::Default: return QStringLiteral( "default" );
    }
    return QStringLiteral( "default" );
}

QString SSettings::describeRoaming() const
{
    return roaming_->describe();
}

void SSettings::setValue( const QString &key, const QVariant &val )
{
    const sprefgroups::Group g = sprefgroups::groupOf( key );
    if( sprefgroups::isRoaming( g ) && roaming_->isBound() ) {
        // The group file, whole and atomic, and the INI beside it: the INI
        // then holds the latest value for a run with no vault. Only a real
        // change writes either (a sync tool must see no write qbx did not
        // need), and only a real change is announced.
        const bool vaultWrote =
            roaming_->write( g, key, val ) == SRoamingPrefs::WriteResult::Written;
        const bool iniChanged = settings_.value( key ) != val;
        if( iniChanged ) {
            settings_.setValue( key, val );
            settings_.sync();
        }
        if( vaultWrote || iniChanged ) emit changed( key );
        return;
    }
    if( settings_.value( key ) == val ) return;   // no-op: don't churn/emit
    settings_.setValue( key, val );
    settings_.sync();  // Ensure changes are written to disk immediately
    emit changed( key );
}

bool SSettings::contains( const QString &key ) const
{
    Source src = Source::Default;
    (void) lookup_( key, QVariant(), &src );
    return src != Source::Default;
}

void SSettings::remove( const QString &key )
{
    const sprefgroups::Group g = sprefgroups::groupOf( key );
    bool removed = false;
    if( sprefgroups::isRoaming( g ) && roaming_->isBound() )
        removed = roaming_->remove( g, key ) == SRoamingPrefs::WriteResult::Written;
    if( settings_.contains( key ) ) {
        settings_.remove( key );
        settings_.sync();
        removed = true;
    }
    if( removed ) emit changed( key );   // nothing removed: don't churn/emit
}

void SSettings::attachVault()
{
    if( !vaultAttached_ ) {
        vaultAttached_ = true;
        connect( &SVault::instance(), &SVault::changed,
                 this, [this] { rebindVault_(); } );
    }
    rebindVault_();
}

void SSettings::rebindVault_()
{
    const SVault &vault = SVault::instance();
    // A --test-case run binds only a vault the environment names: run by hand
    // without SMARAGD_CONFIG_DIR, a case's set-option must not land in the
    // developer's own synced vault (the reason setTestMode() exists for the
    // device ids).
    const bool want = vault.isPresent()
        && ( !g_testMode || vault.source() == SVault::Source::Env );
    const QString root = want ? vault.root() : QString();
    const QString id   = want ? vault.id()   : QString();
    if( root == roaming_->root() && id == roaming_->vaultId() ) return;

    // Every roaming key whose ANSWER moves is announced, so live listeners
    // (the solo scope, the monitor policy) follow a vault chosen or forgotten
    // mid-session as they follow an Options write.
    QHash<QString, QJsonValue> before;
    for( sprefgroups::Group g : sprefgroups::roamingGroups() )
        for( const QString &k : sprefgroups::keysOf( g ) )
            before.insert( k, QJsonValue::fromVariant( value( k ) ) );

    roaming_->bind( root, id, settings_ );

    for( auto it = before.cbegin(); it != before.cend(); ++it )
        if( QJsonValue::fromVariant( value( it.key() ) ) != it.value() )
            emit changed( it.key() );
}

void SSettings::setTestMode( bool on ) { g_testMode = on; }
bool SSettings::testMode() { return g_testMode; }

QString SSettings::audioDeviceId() const
{
    // See the header: a test run uses the DEFAULT device, never whatever the
    // developer last picked. Read-only -- the stored value is left alone.
    if( g_testMode ) return QStringLiteral( "default" );
    return value( "audio/deviceId" ).toString();
}

void SSettings::setAudioDeviceId( const QString &id )
{
    setValue( "audio/deviceId", id );
}

QString SSettings::audioInputDeviceId() const
{
    // The same rule, and this is the reader that bit: the recorder's settings
    // fallback, and with it `audio/recordingOffsetMs/<device>`, key on it.
    if( g_testMode ) return QStringLiteral( "default" );
    return value( "audio/inputDeviceId" ).toString();
}

void SSettings::setAudioInputDeviceId( const QString &id )
{
    setValue( "audio/inputDeviceId", id );
}

double SSettings::recordingOffsetMs( const QString &deviceName ) const
{
    if( deviceName.isEmpty() ) return 0.0;
    return value( "audio/recordingOffsetMs/" + deviceName, 0.0 ).toDouble();
}

void SSettings::setRecordingOffsetMs( const QString &deviceName, double ms )
{
    if( deviceName.isEmpty() ) return;
    setValue( "audio/recordingOffsetMs/" + deviceName, ms );
}

int SSettings::loopbackInputChannel( const QString &deviceId ) const
{
    if( deviceId.isEmpty() ) return -1;
    bool ok = false;
    const int ch = value( "audio/loopbackInputChannel/" + deviceId, -1 ).toInt( &ok );
    return ok ? ch : -1;
}

void SSettings::setLoopbackInputChannel( const QString &deviceId, int channel )
{
    if( deviceId.isEmpty() ) return;
    setValue( "audio/loopbackInputChannel/" + deviceId, channel );
}

double SSettings::midiInputOffsetMs( const QString &port ) const
{
    if( port.isEmpty() ) return 0.0;
    return value( "midi/inputOffsetMs/" + port, 0.0 ).toDouble();
}

void SSettings::setMidiInputOffsetMs( const QString &port, double ms )
{
    if( port.isEmpty() ) return;
    setValue( "midi/inputOffsetMs/" + port, ms );
}

QString SSettings::midiPortId( const QString &portName ) const
{
    if( portName.isEmpty() ) return QString();
    return value( "midi/portId/" + portName ).toString();
}

void SSettings::setMidiPortId( const QString &portName, const QString &deviceId )
{
    if( portName.isEmpty() ) return;
    setValue( "midi/portId/" + portName, deviceId );
}

QRect SSettings::pluginEditorGeometry( const QString &pluginKey ) const
{
    if( pluginKey.isEmpty() ) return QRect();
    const QVariant v = value( "pluginui/editorGeometry/" + pluginKey );
    if( !v.isValid() ) return QRect();
    const QRect r = v.toRect();
    // A stored rect with no extent is not a geometry, it is a corrupt key. Do
    // not hand it on as one: the caller cannot tell it from "never stored" and
    // would resize a window to nothing.
    return ( r.width() > 0 && r.height() > 0 ) ? r : QRect();
}

void SSettings::setPluginEditorGeometry( const QString &pluginKey, const QRect &r )
{
    if( pluginKey.isEmpty() ) return;
    if( r.width() <= 0 || r.height() <= 0 ) return;
    setValue( "pluginui/editorGeometry/" + pluginKey, r );
}

QString SSettings::midiInputPortId( const QString &portName ) const
{
    if( portName.isEmpty() ) return QString();
    return value( "midi/inputPortId/" + portName ).toString();
}

void SSettings::setMidiInputPortId( const QString &portName, const QString &deviceId )
{
    if( portName.isEmpty() ) return;
    setValue( "midi/inputPortId/" + portName, deviceId );
}

QStringList SSettings::midiInputPortIds() const
{
    return value( "midi/inputPortIds" ).toStringList();
}

void SSettings::setMidiInputPortIds( const QStringList &ids )
{
    setValue( "midi/inputPortIds", ids );
}

QStringList SSettings::mediaNextcloudAccountIds() const
{
    return value( "media/nextcloud/accounts" ).toStringList();
}

void SSettings::setMediaNextcloudAccountIds( const QStringList &ids )
{
    setValue( "media/nextcloud/accounts", ids );
}

QString SSettings::mediaNextcloudUrl( const QString &accountId ) const
{
    if( accountId.isEmpty() ) return QString();
    return value( "media/nextcloud/" + accountId + "/url" ).toString();
}

void SSettings::setMediaNextcloudUrl( const QString &accountId, const QString &url )
{
    if( accountId.isEmpty() ) return;
    setValue( "media/nextcloud/" + accountId + "/url", url );
}

QString SSettings::mediaNextcloudUser( const QString &accountId ) const
{
    if( accountId.isEmpty() ) return QString();
    return value( "media/nextcloud/" + accountId + "/user" ).toString();
}

void SSettings::setMediaNextcloudUser( const QString &accountId, const QString &user )
{
    if( accountId.isEmpty() ) return;
    setValue( "media/nextcloud/" + accountId + "/user", user );
}

void SSettings::removeMediaNextcloudAccountFields( const QString &accountId )
{
    if( accountId.isEmpty() ) return;
    remove( "media/nextcloud/" + accountId + "/url" );
    remove( "media/nextcloud/" + accountId + "/user" );
}

uint32_t SSettings::audioOutputLatencyFrames( const QString &deviceId ) const
{
    return value( "audio/outputLatency/" + deviceId, 0u ).toUInt();
}

void SSettings::setAudioOutputLatencyFrames( const QString &deviceId, uint32_t frames )
{
    setValue( "audio/outputLatency/" + deviceId, frames );
}

uint32_t SSettings::audioInputLatencyFrames( const QString &deviceId ) const
{
    return value( "audio/inputLatency/" + deviceId, 0u ).toUInt();
}

void SSettings::setAudioInputLatencyFrames( const QString &deviceId, uint32_t frames )
{
    setValue( "audio/inputLatency/" + deviceId, frames );
}

uint32_t SSettings::audioInputChannelCount( const QString &deviceId ) const
{
    return value( "audio/inputDeviceChannels/" + deviceId, 0u ).toUInt();
}

void SSettings::setAudioInputChannelCount( const QString &deviceId, uint32_t channels )
{
    setValue( "audio/inputDeviceChannels/" + deviceId, channels );
}

QString SSettings::lastDir( const QString &context, const QString &fallback ) const
{
    return value( "paths/" + context, fallback ).toString();
}

void SSettings::setLastDir( const QString &context, const QString &dir )
{
    setValue( "paths/" + context, dir );
}

static const char *kRecentKey = "recent/projects";
static const int   kRecentMax = 5;

QStringList SSettings::recentProjects() const
{
    return value( kRecentKey ).toStringList();
}

void SSettings::addRecentProject( const QString &path )
{
    if( path.isEmpty() ) return;
    const QString abs = QFileInfo( path ).absoluteFilePath();

    QStringList list = recentProjects();
    // Drop any existing entry for the same file (case-insensitive: Windows paths).
    for( int i = list.size() - 1; i >= 0; --i ) {
        if( QString::compare( QFileInfo( list.at( i ) ).absoluteFilePath(),
                              abs, Qt::CaseInsensitive ) == 0 ) {
            list.removeAt( i );
        }
    }
    list.prepend( abs );
    while( list.size() > kRecentMax ) list.removeLast();

    setValue( kRecentKey, list );
}

void SSettings::removeRecentProject( const QString &path )
{
    const QString abs = QFileInfo( path ).absoluteFilePath();
    QStringList list = recentProjects();
    bool changed = false;
    for( int i = list.size() - 1; i >= 0; --i ) {
        if( QString::compare( QFileInfo( list.at( i ) ).absoluteFilePath(),
                              abs, Qt::CaseInsensitive ) == 0 ) {
            list.removeAt( i );
            changed = true;
        }
    }
    if( changed ) setValue( kRecentKey, list );
}


QStringList SSettings::pluginSearchPaths() const
{
    // A user who removes every entry means "search nowhere"; that is stored as
    // an empty (but present) list, which QSettings round-trips distinctly from
    // "never configured".
    if( !settings_.contains( SOpt::PluginSearchPaths ) )
        return SOpt::def( SOpt::PluginSearchPaths ).toStringList();

    // Merge in the defaults of any format the stored list does not mention at
    // all. The rule, and why it is per-format rather than per-directory, is in
    // app/shell/spluginsearchpathmerge.h — where it lives as a pure function so
    // that plugin_search_paths_test can gate it with no QSettings and no
    // platform.
    return spluginpaths::mergeMissingFormatDefaults(
        value( SOpt::PluginSearchPaths ).toStringList(),
        SOpt::def( SOpt::PluginSearchPaths ).toStringList() );
}

void SSettings::setPluginSearchPaths( const QStringList &dirs )
{
    setValue( SOpt::PluginSearchPaths, dirs );
}

int SSettings::pluginStateMarkDebounceMs() const
{
    const int ms = value( SOpt::PluginStateMarkDebounceMs,
                          SOpt::def( SOpt::PluginStateMarkDebounceMs ) ).toInt();
    return ms < 0 ? 0 : ms;
}

bool SSettings::pluginScanOnStartup() const
{
    return value( SOpt::PluginScanOnStartup,
                  SOpt::def( SOpt::PluginScanOnStartup ) ).toBool();
}

void SSettings::setPluginScanOnStartup( bool on )
{
    setValue( SOpt::PluginScanOnStartup, on );
}

QString SSettings::pluginBrowserFormat() const
{
    return value( SOpt::PluginBrowserFormat,
                  SOpt::def( SOpt::PluginBrowserFormat ) ).toString();
}

void SSettings::setPluginBrowserFormat( const QString &format )
{
    setValue( SOpt::PluginBrowserFormat, format );
}

QByteArray SSettings::windowGeometry() const
{
    return value( "ui/windowGeometry" ).toByteArray();
}

void SSettings::setWindowGeometry( const QByteArray &geometry )
{
    setValue( "ui/windowGeometry", geometry );
}

QByteArray SSettings::windowState() const
{
    return value( "ui/windowState" ).toByteArray();
}

void SSettings::setWindowState( const QByteArray &state )
{
    setValue( "ui/windowState", state );
}
