#include "app/shell/sprefgroups.h"
#include "app/servicesui/soptions.h"

#include <algorithm>

namespace sprefgroups {

namespace {

// THE TABLE (plan 59 §8.5). One row per key or family. The shell CONTRACT's
// inv. 81 carries the same table, and tools/check_pref_groups.py fails the
// gate when the two disagree or when a key in the sources matches no row --
// so a new key is classified HERE, in the same commit that adds it, and the
// CONTRACT row beside it. Keep one row per line in the `{ key, match, group }`
// shape: the checker reads this file.
const Row kRows[] = {
    // --- recording and new-project defaults ---------------------------------
    { SOpt::MidiRecordMode,          Exact,  Group::Recording },
    { SOpt::MidiRecordQuantize,      Exact,  Group::Recording },
    { SOpt::MidiRecordCatchRangeMs,  Exact,  Group::Recording },
    { SOpt::LocatorAfterRecord,      Exact,  Group::Recording },
    { SOpt::TakesExpandOnLanding,    Exact,  Group::Recording },
    { SOpt::TakesExtendReveals,      Exact,  Group::Recording },
    { SOpt::AutoFadeMs,              Exact,  Group::Recording },
    { SOpt::MetronomeLevel,          Exact,  Group::Recording },
    { SOpt::ClickWhileRecording,     Exact,  Group::Recording },
    { SOpt::ConstrainDelayCompensation, Exact, Group::Recording },
    { SOpt::CountInBars,             Exact,  Group::Recording },
    { SOpt::PreRollBars,             Exact,  Group::Recording },
    { SOpt::MidiChaseNoteOns,        Exact,  Group::Recording },
    { SOpt::DefaultMonitorMode,      Exact,  Group::Recording },

    // --- mixer and sampler --------------------------------------------------
    { SOpt::MixerSections,           Exact,  Group::MixerSampler },
    { SOpt::SoloScope,               Exact,  Group::MixerSampler },
    { SOpt::MonitorArming,           Exact,  Group::MixerSampler },
    { SOpt::MixerMasterSide,         Exact,  Group::MixerSampler },
    { SOpt::SamplerDefaultView,      Exact,  Group::MixerSampler },

    // --- look and feel: theme, mouse, editor preferences, log settings ------
    { SOpt::WheelPlain,              Exact,  Group::LookAndFeel },
    { SOpt::WheelShift,              Exact,  Group::LookAndFeel },
    { SOpt::WheelCtrl,               Exact,  Group::LookAndFeel },
    { SOpt::WheelCtrlShift,          Exact,  Group::LookAndFeel },
    { SOpt::ZoomToCursor,            Exact,  Group::LookAndFeel },
    { SOpt::InvertZoom,              Exact,  Group::LookAndFeel },
    { SOpt::WheelSensitivityPct,     Exact,  Group::LookAndFeel },
    { SOpt::EventWheelPlain,         Exact,  Group::LookAndFeel },
    { SOpt::EventWheelShift,         Exact,  Group::LookAndFeel },
    { SOpt::EventWheelCtrl,          Exact,  Group::LookAndFeel },
    { SOpt::EventWheelCtrlShift,     Exact,  Group::LookAndFeel },
    { SOpt::EventZoomToCursor,       Exact,  Group::LookAndFeel },
    { SOpt::EventInvertZoom,         Exact,  Group::LookAndFeel },
    { SOpt::EventWheelSensitivityPct, Exact, Group::LookAndFeel },
    { SOpt::FollowPlayhead,          Exact,  Group::LookAndFeel },
    { SOpt::ShortcutClipProperties,  Exact,  Group::LookAndFeel },
    { SOpt::UiTheme,                 Exact,  Group::LookAndFeel },
    { SOpt::LogConsole,              Exact,  Group::LookAndFeel },
    { SOpt::LogLevel,                Exact,  Group::LookAndFeel },
    { SOpt::LogCapacity,             Exact,  Group::LookAndFeel },
    { SOpt::LogToFile,               Exact,  Group::LookAndFeel },
    { SOpt::PluginBrowserFormat,     Exact,  Group::LookAndFeel },
    { SOpt::PluginStateMarkDebounceMs, Exact, Group::LookAndFeel },

    // --- the media browser's options ----------------------------------------
    { SOpt::MediaCategoryMask,       Exact,  Group::MediaBrowser },
    { SOpt::MediaSearchRecursive,    Exact,  Group::MediaBrowser },

    // --- machine facts: audio device, MIDI ports, paths, the plugin scan,
    //     window and dock layout, accounts and secrets ------------------------
    { SOpt::AudioDeviceId,           Exact,  Group::Machine },
    { "audio/inputDeviceId",         Exact,  Group::Machine },
    { "audio/outputLatency",         Prefix, Group::Machine },
    { "audio/inputLatency",          Prefix, Group::Machine },
    { "audio/inputDeviceChannels",   Prefix, Group::Machine },
    { "audio/recordingOffsetMs",     Prefix, Group::Machine },
    { "audio/loopbackInputChannel",  Prefix, Group::Machine },
    { "midi/inputOffsetMs",          Prefix, Group::Machine },
    { "midi/portId",                 Prefix, Group::Machine },
    { "midi/inputPortId",            Prefix, Group::Machine },
    { SOpt::MidiInputPortIds,        Exact,  Group::Machine },
    { SOpt::MidiOutOffsetMs,         Exact,  Group::Machine },
    { SOpt::PluginSearchPaths,       Exact,  Group::Machine },
    { SOpt::PluginScanOnStartup,     Exact,  Group::Machine },
    { "pluginui/editorGeometry",     Prefix, Group::Machine },
    { "paths",                       Prefix, Group::Machine },
    { "recent/projects",             Exact,  Group::Machine },
    { "ui/windowGeometry",           Exact,  Group::Machine },
    { "ui/windowState",              Exact,  Group::Machine },
    { SOpt::OptionsLastPage,         Exact,  Group::Machine },
    { "MixerView/TrackControlWidth", Exact,  Group::Machine },
    { "media/nextcloud",             Prefix, Group::Machine },
    { SOpt::MediaLastSourceId,       Exact,  Group::Machine },
    { SOpt::MediaLastPath,           Prefix, Group::Machine },
    { SOpt::MediaCacheCapMB,         Exact,  Group::Machine },
    { SOpt::VaultPath,               Exact,  Group::Machine },
    { SOpt::VaultPrefsMigrated,      Exact,  Group::Machine },
};

bool matches( const Row &r, const QString &key )
{
    const QLatin1String p( r.pattern );
    if( r.match == Exact ) return key == p;
    return key == p
        || ( key.size() > p.size() && key.startsWith( p )
             && key.at( p.size() ) == QLatin1Char( '/' ) );
}

}  // namespace

const Row *rows( int *count )
{
    if( count ) *count = int( sizeof( kRows ) / sizeof( kRows[0] ) );
    return kRows;
}

Group groupOf( const QString &key )
{
    for( const Row &r : kRows )
        if( r.match == Exact && matches( r, key ) ) return r.group;
    const Row *best = nullptr;
    int bestLen = -1;
    for( const Row &r : kRows ) {
        if( r.match != Prefix || !matches( r, key ) ) continue;
        const int len = int( qstrlen( r.pattern ) );
        if( len > bestLen ) { best = &r; bestLen = len; }
    }
    return best ? best->group : Group::Unclassified;
}

bool isRoaming( Group g )
{
    return g == Group::Recording || g == Group::MixerSampler
        || g == Group::LookAndFeel || g == Group::MediaBrowser;
}

QString stem( Group g )
{
    switch( g ) {
    case Group::Recording:    return QStringLiteral( "recording" );
    case Group::MixerSampler: return QStringLiteral( "mixer-sampler" );
    case Group::LookAndFeel:  return QStringLiteral( "look-and-feel" );
    case Group::MediaBrowser: return QStringLiteral( "media-browser" );
    case Group::Machine:      return QStringLiteral( "machine" );
    case Group::Unclassified: return QStringLiteral( "unclassified" );
    }
    return QStringLiteral( "unclassified" );
}

const QList<Group> &roamingGroups()
{
    static const QList<Group> g = { Group::Recording, Group::MixerSampler,
                                    Group::LookAndFeel, Group::MediaBrowser };
    return g;
}

QStringList keysOf( Group g )
{
    QStringList keys;
    if( !isRoaming( g ) ) return keys;
    for( const Row &r : kRows )
        if( r.group == g && r.match == Exact )
            keys << QString::fromLatin1( r.pattern );
    std::sort( keys.begin(), keys.end() );
    return keys;
}

}  // namespace sprefgroups
