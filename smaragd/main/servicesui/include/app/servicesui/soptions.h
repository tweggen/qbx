#ifndef SOPTIONS_H
#define SOPTIONS_H

#include <QString>
#include <QVariant>

// Central registry of per-user option keys, the mouse-wheel action enum, and
// their default values — shared by the options dialog and the arranger so they
// can never disagree. Values live in SSettings (QSettings INI); read them as
//   SSettings::instance().value( SOpt::WheelPlain, SOpt::def( SOpt::WheelPlain ) )
namespace SOpt {

// What a mouse-wheel gesture does in the arranger.
enum WheelAction {
    None = 0,
    ScrollVertical,     // scroll tracks
    ScrollHorizontal,   // scroll the timeline
    ZoomHorizontal,     // zoom time (px/second)
    ZoomVertical        // zoom track height
};

// Option keys (QSettings paths).
inline constexpr const char *WheelPlain     = "mouse/wheelPlain";
inline constexpr const char *WheelShift     = "mouse/wheelShift";
inline constexpr const char *WheelCtrl      = "mouse/wheelCtrl";
inline constexpr const char *WheelCtrlShift = "mouse/wheelCtrlShift";
inline constexpr const char *ZoomToCursor   = "mouse/zoomToCursor";
inline constexpr const char *InvertZoom     = "mouse/invertZoom";
// How far ONE wheel notch travels, as a PERCENTAGE (100 = the shipped feel),
// scaling all four wheel gestures together. One number rather than four because
// the thing being compensated is the DEVICE — a jumpy trackpad or a stiff wheel
// is wrong in every gesture at once, and tuning them independently is a fiddle
// nobody wants. Stored in percent so the INI is readable and the spin box needs
// no conversion; the arranger divides by 100 and clamps.
inline constexpr const char *WheelSensitivityPct = "mouse/wheelSensitivityPercent";
// Keep the playhead on screen: re-page the timeline when the cursor advances
// (under playback/recording) toward the edge of the view. Default on.
inline constexpr const char *FollowPlayhead = "view/followPlayhead";
inline constexpr const char *AudioDeviceId  = "audio/deviceId";

// EVENT EDITOR (piano roll) mouse wheel. Its own namespace, independent of the
// arranger's WheelPlain/WheelShift/WheelCtrl/WheelCtrlShift/ZoomToCursor/
// InvertZoom/WheelSensitivityPct above, so a user who wants a different feel
// in the two views can set one -- but DEFAULTING to the same four-gesture
// mapping and the same sensitivity/zoom-to-cursor/invert-zoom values, so
// nobody's existing install changes feel before they open Options (same
// reasoning as WheelSensitivityPct's 100 %). `WheelAction` above is reused
// verbatim: "scroll vertical" means the note-grid's key rows, "scroll
// horizontal" and "zoom horizontal" mean the shared SEventTimeAxis, and "zoom
// vertical" means the piano roll's own key-row height (SPianoRollView::
// keyHeight_). See main/eventui/CONTRACT.md and SPianoRollView::wheelEvent().
inline constexpr const char *EventWheelPlain     = "eventEditor/mouse/wheelPlain";
inline constexpr const char *EventWheelShift     = "eventEditor/mouse/wheelShift";
inline constexpr const char *EventWheelCtrl      = "eventEditor/mouse/wheelCtrl";
inline constexpr const char *EventWheelCtrlShift = "eventEditor/mouse/wheelCtrlShift";
inline constexpr const char *EventZoomToCursor   = "eventEditor/mouse/zoomToCursor";
inline constexpr const char *EventInvertZoom     = "eventEditor/mouse/invertZoom";
inline constexpr const char *EventWheelSensitivityPct =
    "eventEditor/mouse/wheelSensitivityPercent";

// Logging (proposal 24). LogConsole's default is the BUILD's default —
// SMARAGD_LOG_CONSOLE_DEFAULT, on for Debug and off for Release — so a release
// user opts in and a debug build keeps its console for free. The command line
// (--log-console / --no-log-console / --log-level) and the SMARAGD_LOG_CONSOLE
// / SMARAGD_LOG_LEVEL environment variables override these, in that order.
inline constexpr const char *LogConsole     = "log/console";
inline constexpr const char *LogLevel       = "log/level";      // "error".."trace"
inline constexpr const char *LogCapacity    = "log/capacity";   // ring records
inline constexpr const char *LogToFile      = "log/toFile";

// Keyboard shortcuts (proposal 31). There is no keybinding UI: the sequence is
// read once at startup through SSettings, so the default below is a DEFAULT
// rather than a constant, rebindable by editing smaragd.ini. Parsed with
// QKeySequence::fromString, so an unparseable value simply leaves the action
// unbound rather than crashing.
inline constexpr const char *ShortcutClipProperties = "ui/shortcuts/clipProperties";

// Widget style / theme. The NAMES STHeme::available() understands ("brownpro",
// "system"); an unknown value falls back rather than leaving the app unstyled.
// There is no options-page control yet -- like the shortcut above, this is a
// DEFAULT that is rebindable by editing smaragd.ini, and the environment
// variable SMARAGD_UI_THEME overrides it for one run.
//
// The default is EMPTY, not "brownpro", and that is deliberate: STheme::resolve()
// owns the default because it is the only place that knows whether this is a
// --test-case run (where the default is "system", so no committed pixel gate
// moves). A default spelled here as well would be a second authority that could
// disagree with it.
inline constexpr const char *UiTheme = "ui/theme";

// The Options dialog's last-shown page (AC-b1, 2026-08-21). Stored by NAME
// (the tree item's own label, e.g. "Audio"), never by top-level INDEX: the
// dialog ctor's own comment already warns that the tree and the stack are
// mapped by index and nothing else, so an index surviving in the INI across
// a version that inserted or removed a page would silently open a DIFFERENT
// page than the one the user actually left it on. A name that no longer
// matches any page (removed, or a stale/corrupt value) falls back to page 0
// exactly as an out-of-range explicit `initialPage` always has.
inline constexpr const char *OptionsLastPage = "ui/optionsLastPage";

// Plugin hosting (proposal 08 M2). PluginSearchPaths is a QStringList of
// directories, scanned recursively; its default is the FIRST platform-dependent
// default in this table and comes from the engine
// (audio::twPluginSearchPaths::defaults), so the standard per-OS locations are
// stated once. PluginScanOnStartup makes the app scan changed modules in the
// background at launch; the cache makes that cheap after the first run.
inline constexpr const char *PluginSearchPaths   = "plugins/searchPaths";
inline constexpr const char *PluginScanOnStartup = "plugins/scanOnStartup";
// The plugin browser's Format filter (QBX-78), as the RAW format string the
// descriptors carry ("clap", "vst3", "au", "tw"); the default is EMPTY, which
// is "All". A PREFERENCE and not a view state, which is why it is here rather
// than beside the window geometry: a user who has decided which format they
// work in has decided it for every insert, not for one dialog. The browser
// restores it only when this machine has a plugin in that format (or the scan
// has not finished yet) and otherwise shows All WITHOUT rewriting the key, so
// moving a config between machines does not quietly lose the choice.
//
// There is no options-page control: the combo in the browser IS the control,
// and a second one would be a second authority over the same key.
inline constexpr const char *PluginBrowserFormat = "plugins/browserFormat";
// QBX-435 (convention plugin-state-mark-debounced-and-compared): how long a
// plugin's "state changed, not a parameter" mark (CLAP mark_dirty, VST3
// setDirty) waits before the host compares the plugin's state with the one its
// frozen pages were made from. Each mark opens or EXTENDS the slot's window;
// when it closes, the state is fetched and hashed once, and the insert is
// re-frozen only if the hash moved. 0 = no window: compare as soon as the mark
// is drained. Milliseconds, an int, default 250. A ROAMING work-style
// preference (it decides when a change is heard, not what this machine has).
// The project-modified mark (QBX-313) never waits for it.
inline constexpr const char *PluginStateMarkDebounceMs = "plugins/stateMarkDebounceMs";

// MIDI (proposal 37 D6 / P7b). All three are per-user and machine-local, which
// is exactly why they are here and not in the project: a port NAME travels with
// the project, the id it resolves to does not (SSettings::midiPortId).
//
//   MidiOutOffsetMs   the GLOBAL send offset added to every track's own one,
//                     signed, POSITIVE = send EARLIER. Compensates a whole rig
//                     (an interface's MIDI jitter, a converter) rather than one
//                     device.
//   MidiChaseNoteOns  whether a chase at start/locate re-attacks the notes that
//                     were already sounding. Default OFF for MIDI out: pushing
//                     a note-on at a hardware synth on every locate is usually
//                     a surprise. Controllers/program/bend are chased ALWAYS
//                     and are not configurable - without them the receiving
//                     device is simply in the wrong state.
//   MidiInputPortIds  the input ports a future session will listen on. Listed
//                     and persisted here from P7b; nothing reads them until P8
//                     opens the input side.
inline constexpr const char *MidiOutOffsetMs   = "midi/outOffsetMs";
inline constexpr const char *MidiChaseNoteOns  = "midi/chaseNoteOns";
inline constexpr const char *MidiInputPortIds  = "midi/inputPortIds";

// MIDI RECORDING (proposal 21 L4 = 37 P8b, design D8). Both are GLOBAL and
// per-user, not per track: "how does a recorded pass combine with what is
// already there" and "quantise the input" are properties of how this person
// works, and every reference DAW puts them in one place beside the transport.
// They are read ONCE at each record start (SMidiRecorder), so a change made
// during a take cannot make the commit disagree with the capture.
//
//   MidiRecordMode      new-take | overdub | replace.
//                       new-take is the default and is what "record over that
//                       part again" means everywhere: the pass becomes a new
//                       TAKE on the column, and the previous one is still
//                       there to go back to. Overdub merges into the active
//                       take; replace drops the notes inside the recorded
//                       window first.
//   MidiRecordQuantize  off | 1/4 | 1/8 | 1/16 | 1/8t | 1/16t | ... - the
//                       `quantize-notes` grid spelling, so the input quantise
//                       and the edit verb can never disagree about what "1/8t"
//                       means. OFF by default: quantising a performance the
//                       user did not ask to have quantised is destructive, and
//                       the verb is one keystroke away afterwards.
//   MidiRecordCatchRangeMs
//                       how far BEFORE the take's start a note may have been
//                       played and still be caught by it, in milliseconds,
//                       0..1000. Cubase calls this the "MIDI Record Catch
//                       Range" and 100 ms is its number; 0 turns it off.
//                       It exists because of the COUNT-IN (QBX-213): the
//                       performer plays to the click and anticipates the
//                       downbeat by a few tens of milliseconds, and without a
//                       catch range that first note is not in the take at all.
//                       A caught note is CLAMPED to the take's start and keeps
//                       its end - shortened, never moved. The range is what
//                       separates "anticipated the downbeat" from "was
//                       noodling during the click": a pickup bar played early
//                       in the count-in is further away than any range and is
//                       still dropped, rather than being mashed onto beat 1.
inline constexpr const char *MidiRecordMode     = "midi/recordMode";
inline constexpr const char *MidiRecordQuantize = "midi/recordQuantize";
inline constexpr const char *MidiRecordCatchRangeMs = "midi/recordCatchRangeMs";

// TAKE RECORDING (plan 53, QBX-156 M0). Per-user for the same reason the pair
// above is: both are about how this person likes to work, not about the song.
// The record MODE itself is the opposite -- it travels with the arrangement, as
// SProjectProps::RecordMode -- and `midi/recordMode` above stays in the INI
// purely as the SEED for a NEW project.
//
//   LocatorAfterRecord   return | stay (Q12, default `return`). Where the
//                        locator goes when a take stops: back to where the
//                        pass started, or wherever it ended.
//   TakesExpandOnLanding never | landing | armed (Q11, default `landing`).
//                        Whether the take lanes open themselves when a
//                        recording lands, so the user can see what they just
//                        got. `landing` expands only the lanes a pass actually
//                        landed on, and only up to two tracks (plan 53 P6);
//                        beyond that a badge and a status line say so instead
//                        of rearranging the whole arranger.
inline constexpr const char *LocatorAfterRecord   = "transport/locatorAfterRecord";
inline constexpr const char *TakesExpandOnLanding = "takes/expandOnLanding";

// QBX-472 (shell inv. 110, cut inv. 10). What extending a take group's edge
// shows in the region it reveals: `material` (default) = each lane's own
// source from before (or after) its old extent, convention
// extended-take-lane-shows-prior-material; `silence` = no lane grows past
// what it was recorded over. Per-user and roaming, not per project and not a
// drag modifier (convention take-lane-reveal-silence-is-per-user): it is how
// this person likes to edit. READ AT THE EDIT, so it changes no take that is
// already edited.
inline constexpr const char *TakesExtendReveals   = "takes/extendReveals";

// THE PLAYBACK AUTO-FADE A NEW PROJECT IS SEEDED WITH (plan 53 P5, decision
// D3a (a); QBX-192), in MILLISECONDS, 0..100, 0 = a new project has none.
//
// It is the value a NEW project is CREATED with -- the seed -- and NOT the
// value any existing project reads. A project's own auto-fade is the per-song
// property `SProjectProps::AutoFadeMs`, written into it once at creation by
// `sautofadeseed::seedInto` (shell, beside the record-mode seed and for the
// same reason) and from then on travelling with the file. Changing this key
// therefore changes nothing that is already open or saved: an open project
// keeps the length it was created with, and an old file keeps whatever it
// states. That is the whole of D3a (a), and why the Options control is
// labelled "for new projects".
//
// Under `audio/` because it is about what you HEAR; the page that edits it is
// Options -> Recording, beside the other plan-53 seeds and preferences.
inline constexpr const char *AutoFadeMs           = "audio/autoFadeMs";

// TRANSPORT POLISH (proposal 21 L5). All three are GLOBAL and per-user rather
// than per project, for the reason the MIDI-recording pair are: "how loud do I
// want the click" and "how many bars do I want before a take" are properties of
// how this person works, not of the song. Whether the metronome is ON is a
// PROJECT property (`SProjectProps::Metronome`) and stays one - it travels with
// the arrangement and is on the transport bar.
//
//   MetronomeLevel      linear amplitude of the ACCENTED click, 0..1. An
//                       ordinary beat is 0.7 of it (the "1 kHz square, relative
//                       amplitude 0.7" beside the downbeat's "2 kHz square,
//                       relative amplitude 1.0" - twmetronome.h), so a case can
//                       assert the ladder in closed form.
//   CountInBars         bars of click BEFORE the record position, 0..8.
//                       Default 0: a count-in nobody asked for delays every
//                       take. The transport toolbar's metronome context menu's
//                       "Count in while recording" checkbox is a convenience
//                       on/off toggle over THIS SAME key (0 = unchecked), not
//                       a second flag - the spinbox already treats 0 as "off"
//                       everywhere else it is read.
//   PreRollBars         bars the transport ROLLS before the record position,
//                       0..8, with recording beginning at the locator.
//                       Default 0.
//   ClickWhileRecording whether the beat click sounds WHILE RECORDING
//                       specifically, independent of the metronome switch and
//                       of plain playback. Default ON (unchanged behaviour):
//                       unchecking it via the metronome context menu silences
//                       the click for the take without touching
//                       `SProjectProps::Metronome` (`sliveplanbuilder.h`'s
//                       `metronomeWanted`). A count-in is NOT affected - it is
//                       not "recording" yet (the playhead has not moved) and
//                       overrides both knobs by design.
inline constexpr const char *MetronomeLevel       = "metronome/level";
inline constexpr const char *CountInBars          = "transport/countInBars";
inline constexpr const char *PreRollBars          = "transport/preRollBars";
inline constexpr const char *ClickWhileRecording  = "metronome/clickWhileRecording";

// CONSTRAIN DELAY COMPENSATION (proposal 60 D3/D14/D15, M10 = QBX-414), a bool,
// default OFF. With an armed track monitored through a latent chain, the live
// lane delays the BACKING by its latest live path D, so the input is heard
// together with the backing it is played against. ON: the backing is NOT
// delayed (D = 0) and the monitored input is heard late by its chain, as it
// was before plugin delay compensation; NO plugin is bypassed, and the live
// paths stay aligned with each other (two armed tracks with different chains
// still sound together). A per-user work-style preference that roams in the
// RECORDING group (sprefgroups.cpp, shell inv. 81). The transport bar's toggle
// and the Options page's checkbox read and write this one key; the live
// monitor asks it on every plan build (SLiveMonitor::planSignature), so a
// write from anywhere reaches a running lane.
inline constexpr const char *ConstrainDelayCompensation = "transport/constrainDelayCompensation";

// THE DEFAULT MONITORING (QBX-141): "auto" | "on" | "off". What a track whose
// monitor mode is DEFAULT -- every track until the user sets one by hand --
// does: Auto (the tape machine), On or Off. Per-USER, in the Recording
// roaming group, and edited on the Options -> Recording page. Default `auto`,
// which is what every track did before the option existed, so nothing
// audible changes until the user sets it.
//
// It is LIVE: changing it re-derives every Default track's live lane at once,
// armed or not, with no re-arm (SApplication's SSettings::changed handler
// raises liveLanesChanged(), shell inv. 99). Read in ONE place,
// SLiveMonitor::defaultMonitorMode() (shell), which turns it into an
// STrack::MonitorMode; an unrecognised value reads as `auto`.
inline constexpr const char *DefaultMonitorMode   = "recording/defaultMonitorMode";

// THE MIXER PANE's section toggles (proposal 48 M2 / D9) -- a BITMASK of which
// of the four sections every strip shows: 1 inserts, 2 sends, 4 meter, 8 fader.
//
// Per-USER and never per-project, and that is the whole reason it is here
// rather than on the arrangement: which sections somebody wants on screen is a
// property of how they work, not of the song. It is deliberately NOT undoable
// -- a preference is not an edit to the arrangement, the same call
// `set-count-in` and `set-pre-roll` make.
//
// **It is a SOpt key rather than a raw SSettings write** because this module
// owns key NAMES (proposal 48 D4), and a second spelling of a key is how a
// setting silently stops round-tripping.
//
// Note the PER-STRIP narrow flag is NOT here: it lives on `STrack` beside the
// four other pieces of per-track view state (proposal 46 M3), because it is
// per TRACK rather than per user. See `STrack::mixerStripNarrow()` for why
// that deviates from D9, whose stated reason is stale.
inline constexpr const char *MixerSections        = "mixer/sections";
// WHAT SOLO IS APPLIED ACROSS (QBX-256): "global" | "arrangement".
//
// `global` (the default) means a solo anywhere in the project is in force
// everywhere, so soloing a lane inside a sub-arrangement leaves that lane as
// the only thing the project plays; `arrangement` keeps the rule inside the
// root that holds the soloed lane. The shell pushes the value into
// SProject::setSoloScope() -- `app/model`, where the audibility rule lives,
// may not read SSettings. An unrecognised value reads as `global`.
inline constexpr const char *SoloScope            = "mixer/soloScope";
// WHETHER A MONITOR MODE NEEDS THE RECORD ARM (QBX-260): "armed-only" | "any".
//
// `armed-only` (the default) reads the per-track monitor mode as a
// CONFIGURATION of the lane -- what it will do once it is armed -- so the live
// set is `{armed && monitorEffective}` and nothing opens an input, holds a
// plugin live-owned or publishes a live plan until the user arms. `any` adds
// the `{monitorMode == on}` term back, which is exactly the rule qbx had
// before the option. An unrecognised value reads as `armed-only`.
//
// It is converted to `sliveplan::MonitorArming` in ONE place
// (`sMonitorArming()` in slivemonitor.cpp), the discipline SoloScope follows:
// a second spelling of the comparison is a second chance for two readers to
// disagree about what the INI says.
inline constexpr const char *MonitorArming        = "mixer/monitorArming";
// WHICH SIDE OF THE MIXER PANE THE PINNED MASTER STRIP SITS ON (QBX-136, the
// author's convention `master-strip-side-option`): "right" | "left".
//
// `right` (the default) is where the pane put it before the option, so nothing
// moves until a user sets it. It is read in ONE place,
// `SMixerPane::masterOnLeftOption()` (mixerui), and an unrecognised value
// reads as `right`. It applies to the mixer PANE only: the arranger's track
// list and the timeline's mixer view do not read it. Per-user and roaming
// (mixer-sampler group, beside MixerSections), and not undoable.
inline constexpr const char *MixerMasterSide      = "mixer/masterSide";

// THE VIEW A NEW NASSAUDIGITAL INSTANCE STARTS IN (proposal 56 Q7.1, QBX-279;
// nassau-digital DESIGN §7: "a new instance starts in the view a per-user
// setting names (Key by default)"): "key" | "pad" | "map" | "zone". Read in ONE
// place, ssamplerwiring::newInstanceView() (shell), when an instance's program
// object is created and when an editor opens on an instance that has none
// yet. An instance's own view is saved with it, so changing this never moves
// an existing instance. An unrecognised value reads as "key".
inline constexpr const char *SamplerDefaultView   = "sampler/defaultView";

// MEDIA BROWSER (proposal 38 gate 2, design §B.4). Per-user and machine-local
// for the reason every path in this table is: where this person keeps their
// samples is a property of this machine, not of the song, and a project file
// that carried a browse path would point at nothing on the next box.
//
//   MediaLastSourceId    which source the dock had selected. Restored WITHOUT
//                        contacting it -- a source is opened when it is
//                        SELECTED (§B.4), so a dock remembering a dead server
//                        costs a banner at the next click, never a hang at
//                        launch.
//   MediaLastPath        a PREFIX, not a key: the panel reads and writes
//                        "media/lastPath/<sourceId>", because two sources have
//                        two unrelated path spaces and one shared key would
//                        hand a WebDAV path to the local file system.
//   MediaCategoryMask    the media-type checkbox menu, as smedia::Category
//                        bits. Default Audio: the MVP registers no other
//                        category, and an empty mask means "no filter", which
//                        is not what an empty checkbox list should mean.
//   MediaSearchRecursive the recurse checkbox beside the search box.
//   MediaCacheCapMB      (gate 3) the LRU cap, in MB, on the content-addressed
//                        fetch cache under <configDir>/mediacache. 2048 by
//                        default. It is a CACHE policy and the open project is
//                        NOT a cache: SProject::externFiles() is subtracted
//                        before anything is evicted, and a cache that cannot
//                        reach its cap because the project pins too much logs
//                        that and stops (§B.6, trap T17). <= 0 means "no cap".
inline constexpr const char *MediaLastSourceId    = "media/lastSourceId";
inline constexpr const char *MediaLastPath        = "media/lastPath";
inline constexpr const char *MediaCategoryMask    = "media/categoryMask";
inline constexpr const char *MediaSearchRecursive = "media/searchRecursive";
inline constexpr const char *MediaCacheCapMB      = "media/cacheCapMB";

// THE USER VAULT'S FOLDER (plan 59 §3.1, V0, QBX-356) -- a MACHINE fact, never
// a roaming preference: the same vault sits at different paths on different
// devices, which is why it lives in this INI and not in the vault itself.
// Written ONLY by SVault::choose() after the user confirmed a folder (the
// first-use dialog, Options -> Vault -> Choose) and removed only by
// SVault::forget(); empty = no vault configured. SMARAGD_VAULT_DIR overrides
// it for one run (`off` disables the vault). A new key under a new group:
// nothing frozen moved (plan 51, check_product_name job 2).
inline constexpr const char *VaultPath            = "vault/path";

// WHICH VAULTS THIS MACHINE HAS ALREADY COPIED ITS INI PREFERENCES INTO (plan
// 59 §3.10 "first use", V6, QBX-358): the vault ids, as a string list. A
// MACHINE fact -- every device that binds a vault has its own first use, so
// the vault cannot hold the answer. Written only by SRoamingPrefs' first-use
// migration, after every group it copied landed; never read by anything else.
inline constexpr const char *VaultPrefsMigrated   = "vault/prefsMigrated";

// Default value for a key (invalid QVariant if unknown). Scroll-first defaults.
QVariant def( const QString &key );

// Human-readable label for a wheel action (for combo boxes).
QString wheelActionLabel( WheelAction a );

}  // namespace SOpt

#endif // SOPTIONS_H
