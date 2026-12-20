#include "app/servicesui/soptions.h"

#include "tw/plugins/twpluginsearchpaths.h"

#include <QStringList>

QVariant SOpt::def( const QString &key )
{
    // Pan (no Cmd) vs. Zoom (with Cmd); Vertical (no Shift) vs. Horiz (with Shift)
    if( key == WheelPlain )     return (int) ScrollVertical;
    if( key == WheelShift )     return (int) ScrollHorizontal;
    if( key == WheelCtrl )      return (int) ZoomVertical;
    if( key == WheelCtrlShift ) return (int) ZoomHorizontal;
    if( key == ZoomToCursor )   return true;
    if( key == InvertZoom )     return false;
    // 100 % is not merely "the middle of the range": it is the value at which
    // every wheel gesture reduces to exactly the arithmetic it had before this
    // option existed, so a user who never opens the dialog sees no change.
    if( key == WheelSensitivityPct ) return 100;
    if( key == FollowPlayhead ) return true;
    if( key == AudioDeviceId )  return QString();

    // Event editor mouse wheel: same defaults as the arranger's own keys
    // above, in the piano roll's own namespace (see the keys' comment).
    if( key == EventWheelPlain )     return (int) ScrollVertical;
    if( key == EventWheelShift )     return (int) ScrollHorizontal;
    if( key == EventWheelCtrl )      return (int) ZoomVertical;
    if( key == EventWheelCtrlShift ) return (int) ZoomHorizontal;
    if( key == EventZoomToCursor )   return true;
    if( key == EventInvertZoom )     return false;
    if( key == EventWheelSensitivityPct ) return 100;

    // The console default is the build's, so a Debug build keeps its console
    // without the user configuring anything and a Release build stays quiet.
    if( key == LogConsole )     return SMARAGD_LOG_CONSOLE_DEFAULT ? true : false;
    if( key == LogLevel )       return QStringLiteral( "debug" );
    if( key == LogCapacity )    return 200000;
    if( key == LogToFile )      return true;

    if( key == ShortcutClipProperties ) return QStringLiteral( "F2" );

    // Empty means "no page remembered yet" -- SOptionsDialog's ctor reads
    // that as "fall back to page 0", the same fallback an unrecognised name
    // gets (see soptions.h).
    if( key == OptionsLastPage ) return QString();

    // Empty on purpose -- STheme::resolve() owns the default (see soptions.h).
    if( key == UiTheme )        return QString();

    // The only platform-dependent default in this table, and deliberately not
    // spelled out here: the per-OS plugin locations belong to the engine's
    // twPluginSearchPaths, so the scanner and the options page can never
    // disagree about where plugins live.
    // Every hosted format contributes its own standard locations; the list is one
    // flat set of directories because the scanner keys on the FILE EXTENSION, not
    // on which default produced the directory. Order matters only for display.
    if( key == PluginSearchPaths ) {
        QStringList dirs;
        for( const char *fmt : { "clap", "vst3" } )
            for( const std::string &d : audio::twPluginSearchPaths::defaults( fmt ) )
                dirs << QString::fromStdString( d );
        dirs.removeDuplicates();
        return dirs;
    }
    if( key == PluginScanOnStartup ) return true;
    // Empty = All. A format cannot be the default: which formats exist is a
    // property of the machine, and "au" would mean an empty browser on Linux.
    if( key == PluginBrowserFormat ) return QString();
    // QBX-435: a quarter second coalesces a click's burst of marks (and a mark
    // undone inside it) and is still heard as "at once" after the click.
    if( key == PluginStateMarkDebounceMs ) return 250;

    // MIDI (proposal 37 P7b). Note-on chase is OFF by default for MIDI OUT -
    // see the key's comment; controller chase is not optional.
    if( key == MidiOutOffsetMs )  return 0;
    if( key == MidiChaseNoteOns ) return false;
    if( key == MidiInputPortIds ) return QStringList();
    // MIDI recording (proposal 21 L4). New-take because it is the only mode
    // that cannot destroy what was already played; quantise OFF because a
    // performance the user did not ask to have quantised must arrive as played.
    if( key == MidiRecordMode )     return QStringLiteral( "new-take" );
    if( key == MidiRecordQuantize ) return QStringLiteral( "off" );
    // 100 ms is Cubase's own catch range, and it is comfortably under a beat
    // (500 ms at 120 BPM) - so it catches an anticipated downbeat and never a
    // note the performer meant to play earlier. QBX-213.
    if( key == MidiRecordCatchRangeMs ) return 100;
    // Take recording (plan 53 Q11/Q12). `return` because a take almost always
    // wants another attempt from the same place; `landing` because seeing what
    // you just recorded is the point of recording it, while expanding lanes
    // nobody looked at would rearrange the arranger behind the user's back.
    if( key == LocatorAfterRecord )   return QStringLiteral( "return" );
    if( key == TakesExpandOnLanding ) return QStringLiteral( "landing" );
    // QBX-472: prior material is the default the author decided for QBX-466;
    // silence is the alternative a user chooses.
    if( key == TakesExtendReveals )   return QStringLiteral( "material" );
    // The auto-fade SEED (plan 53 P5, D3a (a)): 3 ms, long enough to kill the
    // click of a hard clip edge and short enough to be inaudible as a fade.
    // This is the one place the number lives; `SProjectProps` keeps only the
    // READ default, which is 0 (see soptions.h for why the two differ).
    if( key == AutoFadeMs )           return 3.0;
    // Transport polish (proposal 21 L5). Both bar counts are 0 because a
    // count-in or a pre-roll nobody asked for delays every take; the click
    // level is a comfortable -6 dBFS accent, with the ordinary beat at 0.7 of
    // it (twmetronome.h's "2 kHz square / 1 kHz square, 1.0 / 0.7"). Click
    // while recording defaults ON so the metronome behaves exactly as before
    // this option existed.
    if( key == MetronomeLevel )      return 0.5;
    if( key == CountInBars )         return 0;
    if( key == PreRollBars )         return 0;
    if( key == ClickWhileRecording ) return true;
    // Proposal 60 D3: the backing IS delayed by default; constrain is the
    // escape a performer picks.
    if( key == ConstrainDelayCompensation ) return false;
    // QBX-141: Auto, so a Default track behaves as every track did before the
    // option existed until the user chooses otherwise.
    if( key == DefaultMonitorMode )  return QStringLiteral( "auto" );
    // Every mixer section ON: 1 inserts | 2 sends | 4 meter | 8 fader. A
    // first-run pane shows everything it has, and hiding is the choice.
    if( key == MixerSections )       return 15;
    // Solo is PROJECT-WIDE by default (QBX-256, the author's decision of
    // 2026-10-28): you hit solo on a lane inside a drum loop in order to
    // fine-tune that one sound, which is what the button means everywhere
    // else. `arrangement` is for the user who reads a sub-arrangement as a
    // closed mix, and it is exactly the behaviour qbx had before the option.
    if( key == SoloScope )           return QStringLiteral( "global" );
    // MONITORING NEEDS THE ARM (QBX-260, the author's decision of
    // 2026-11-01): a monitor mode says what the lane does when it is armed,
    // and touching it must not by itself open an input or take a plugin live.
    // `any` restores the pre-option rule for whoever wants a lane that
    // monitors on its own.
    if( key == MonitorArming )       return QStringLiteral( "armed-only" );
    // QBX-136: the master strip stays where it always was until a user moves
    // it (the author's decision of 2026-12-12).
    if( key == MixerMasterSide )     return QStringLiteral( "right" );
    // DESIGN §7 (decided): Key by default.
    if( key == SamplerDefaultView )  return QStringLiteral( "key" );
    // Media browser (proposal 38 gate 2). "local" is the only source the MVP
    // registers, so remembering it is the honest default rather than an empty
    // string the combo would have to interpret. The mask is Audio (1) --
    // smedia::Category::Audio, spelled as the literal because app/servicesui
    // may not include app/media and a second include for one bit would be a
    // layering edge bought for nothing.
    if( key == MediaLastSourceId )    return QStringLiteral( "local" );
    if( key == MediaLastPath )        return QString();
    if( key == MediaCategoryMask )    return 1;
    if( key == MediaSearchRecursive ) return false;
    // Gate 3's cache cap (§B.6). 2 GB is a sample library's worth of downloads
    // and small enough that a cache nobody prunes cannot fill a disk.
    if( key == MediaCacheCapMB )      return 2048;
    // No vault until the user confirms one (plan 59 §8.1): an empty default,
    // never a proposed path, or every install would read as configured.
    if( key == VaultPath )            return QString();
    // No vault has been migrated into until one is (plan 59 V6).
    if( key == VaultPrefsMigrated )   return QStringList();
    return QVariant();
}

QString SOpt::wheelActionLabel( WheelAction a )
{
    switch( a ) {
    case None:             return "Do nothing";
    case ScrollVertical:   return "Scroll tracks (vertical)";
    case ScrollHorizontal: return "Scroll timeline (horizontal)";
    case ZoomHorizontal:   return "Zoom horizontal";
    case ZoomVertical:     return "Zoom vertical";
    }
    return "Do nothing";
}
