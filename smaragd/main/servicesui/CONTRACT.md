# app/servicesui — CONTRACT

Purpose: dialogs over the engine services — render dialog (range/format/
quality → RenderParams), render progress, recording progress, options
dialog (audio devices, latency info, log settings) — plus the log dock's
model and view (proposal 24).

Public headers: app/servicesui/*.h

Depends on (engine): tw/core, tw/render, tw/record, tw/devices, tw/playback.
App edges: model, shell.

Invariants:
1. Progress dialogs POLL session query methods from the GUI thread — they
   must not register Qt-touching callbacks on session threads
   (THREADING.md rule 1).
1a. **The recording dialog follows the RECORDING, not a recorder** (QBX-290):
   it polls `SApplication::recordingInProgress()` (either recorder, or the
   count-in / pre-roll), `recordedSeconds()` and `recordingError()` (the error
   of a recorder that TOOK PART in the take), and its Stop goes through
   `SApplication::stopRecording()`. Watching `SAudioRecorder` alone reported
   every MIDI-only take as "Recording failed: no armed tracks", since the audio
   half refuses such a take by design. It is ONE window for every take:
   `beginTake()` resets it on each press. The duration is updated only while
   the take runs, so the window keeps the length the take reached. Gated by
   `record_dialog_follows_take.qxa` through `describe()`; a take ending in an
   error is NOT gated (no headless backend fails a running take).
2. The render dialog emits absolute start/end seconds; a marked range is
   passed through as-is (the session handles non-zero starts).
2a. The render dialog DISPLAYS the channel count and does not override it
   (proposal 36 B8 decision 3). RenderParams::channels comes from
   SProject::channels(), or 0 = "ask the graph" when there is no project,
   exactly as B5 built it. An override was considered and rejected: reducing
   6 channels to 2 needs channel roles and a fold law, which proposal 36 §8
   names as a non-goal, and the obvious candidate — the device rule's "first
   two channels, the rest dropped" — is a listening compromise that must not
   be applied silently to a delivered file. One authority for the width, and
   a control that cannot lie about what the render will contain.
3. Device ids chosen in options persist via SSettings and apply on next
   startOutput.
4. SLogModel POLLS the TwLog ring on a timer and holds a cursor. It must not
   be signalled by the sink: producers are engine and worker threads that may
   never touch Qt (rule 1 again, and the reason TwLog is not a QObject).
5. A drain tick is bounded by TIME (`kDrainBudgetMs`), never by a record
   count. The backlog is displayed rather than absorbed in one go — a fixed
   count blocked the GUI thread for 105 ms on a burst.
6. The log view never uses QSortFilterProxyModel and never gives the table a
   variable row height. Both reintroduce per-row cost that scales with the
   ring (see the header comments; `log_dock_scale.qxa` fails if either goes).
7. The MIDI page (proposal 37 P7b) mirrors the Audio page — same
   build/load/apply triple, same rule that the port list comes from the ACTIVE
   backend rather than a hard-coded table (an Options page showing the
   machine's real MIDI ports while the capture backend is running would be a
   lie). It asks `SApplication::midiOutPump()` for the lists and never mints a
   `MidiOutput` of its own: `CaptureMidiOutput` registers the most recently
   constructed live instance as the one the testkit reads, so a throwaway port
   would unregister the real one when it died.
8. "Create virtual port" is gated on the CAPABILITY the backend reports, never
   on the platform, and never by calling createVirtualPort() to find out —
   that would create one. WinMM has no such concept (tw/devices CONTRACT
   inv. 18); a loopMIDI-style driver shows up as an ordinary device instead.
   Same shape as the MP3 render option's gating.
9. Input ports are LISTED and PERSISTED here (`midi/inputPortIds`), and since
   proposal 21 L2 the page is ACTIVE: applying it OPENS every selected port
   through `SMidiInputHub`. The list is the HUB's, not the out-pump's probe,
   so the COMPUTER KEYBOARD appears in it - it is a real in-process MidiInput
   port (design D9) and it is listed FIRST, because it is the one that exists
   whatever `SMARAGD_MIDI_BACKEND` chose. Deselecting does NOT close a port: a
   track may be armed on it right now, and the Options dialog is not where a
   monitoring session gets torn down.

10. **The Media page (proposal 38 GATE 5b) is a LIVE page, not a
    build/load/apply one — closer to the Plugins page's "Rescan now" than to
    the MIDI page.** Add/Save/Remove/Test connection commit IMMEDIATELY
    through `SApplication::mediaAccounts()` (`SMediaAccountManager`), because
    the state that matters — the account list, the registered
    `SWebDavMediaSource` — lives on that long-lived manager, not on this
    dialog; `apply()`/`accept()` therefore touch nothing extra for this page.
    `describeMediaPage()` follows `describeMidiPage()`'s shape (one line per
    fact, `key=value`, a `  acct[i]=...` row per account) and NEVER prints a
    password value, length or prefix (AC 15) — only
    `set|unset|undecryptable`.

11. **The dialog reopens on the page it was last CLOSED on** (AC-b1,
    2026-08-21), stored by NAME (`SOpt::OptionsLastPage`, `ui/optionsLastPage`)
    rather than by the top-level INDEX invariant 0 above already warns about —
    an index surviving in the INI across a version that inserted or removed a
    page would silently open a DIFFERENT page than the one the user actually
    left it on. `-1` is the ctor's sentinel for "the caller named no page",
    resolved against the remembered name (falling back to page 0 when it is
    empty or matches no current page); a non-negative `initialPage` always
    wins over it, which is what keeps `SMainWindow`'s "audio device
    unavailable" path landing on Audio regardless of what the user last had
    open. The single write hook is `done(int)`, overridden because
    `QDialog::accept()` and the default `reject()` both call it — the one
    place OK, Cancel, the window close box and Escape all funnel through, so
    "closing is closing" needed no separate hook for each. Found in the same
    pass: `SMainWindow`'s "Open Audio Options..." button had been calling
    `openOptionsDialogAt(1)` since before the Event Editor page existed at
    index 1, so it had silently been opening Event Editor instead of Audio;
    fixed to `2` alongside this change.

12. **The Recording page (QBX-192) is the home of plan 53's four per-user
    settings, and it is APPENDED at index 8.** Two are SEEDS a NEW project is
    created with — `audio/autoFadeMs` (`SOpt::AutoFadeMs`, ms, 0..100, default
    3) and `midi/recordMode` — and their labels say "for new projects",
    because a project's own value is per-song and changing the seed must not
    look as if it changed the open project (D3a (a)). The open project's own
    auto-fade is NOT on any Options page: per-song values get a control only
    on a Project settings surface, which is QBX-326. The other two are the P6
    preferences a stopped take reads (`transport/locatorAfterRecord`,
    `takes/expandOnLanding`). Not on the Audio page, which is hardware and
    calibration. The combos SHOW plan 53's words and STORE the INI's —
    "Takes" stores `new-take`, the spelling `SMidiRecorder` reads and
    `srecordmodeseed.cpp` maps — and a value no combo offers (a hand-edited
    INI) is KEPT as an extra item labelled "(from smaragd.ini)" rather than
    replaced, so opening the dialog and pressing Apply cannot rewrite a
    preference nobody touched. `describeRecordingPage()` reports the four
    values, the label shown for the record mode, and the page's `treeIndex` /
    `stackIndex`; `setRecordingControl()` and the public `applyRecordingPage()`
    are the seam `set-recording-options` drives. That verb applies the page
    ALONE, never the whole `apply()`, because the whole one also writes the
    Audio page's device keys and resizes the log ring in the developer's real
    INI; that `apply()` calls `applyRecordingPage()` is checked by hand. Each
    of the four keys already had an owning case, so each owner gates the
    page's round trip for its own key and `options_recording_page.qxa` gates
    only the structure and writes nothing (testkit/CONTRACT.md has the table).

    **A fifth control, the DEFAULT TRACK MONITORING (QBX-141)**:
    `recording/defaultMonitorMode` (`SOpt::DefaultMonitorMode`, `auto` | `on`
    | `off`, default `auto`), what a track whose monitor mode is Default does.
    It is the page's one LIVE control, but not through the page: the dialog
    only writes the key (when its control changed, inv. 15), and SApplication,
    which hears every key change, re-derives the live lanes (shell inv. 99).
    `describeRecordingPage()` appends `|defaultMonitorMode=`;
    `setRecordingControl( "defaultMonitorMode", … )` drives it. Its owning case
    is `monitor_default_option.qxa`.

13. **File -> Project Settings... (`SProjectSettingsDialog`, QBX-326) is the
    per-SONG twin of the Options dialog, and the only home a per-song value
    gets a control on** (the author's rule of 2026-11-28/29: never an Options
    page, never a clip panel). A MODAL dialog built like `SOptionsDialog` — a
    category tree mapped to a stack by index (0 Playback, 1 Recording,
    2 Timeline), OK / Cancel / Apply — over six `SProjectProps` keys of the
    open project: `autoFadeMs`, `deviceAtProjectRate`, `recordMode`,
    `snapToGrid`, `gridVisible`, `rulerMode`. Four rules:
    - **Writes are undoable, one step per Apply.** Apply submits ONE
      `SCompositeAction` of `set-property undoable="1"` children; a single
      Ctrl+Z takes the whole Apply back, and an absent key comes back ABSENT
      (an `unset` inverse), never as its default written into the file.
    - **Only what the user changed is written.** The baseline is what the
      CONTROLS showed after the load (a 2.75 ms project shows 2.8 and an
      untouched spin box must not write 2.8), refreshed after each Apply. An
      untouched dialog writes nothing and adds no undo step, so OK cannot
      overwrite a value the toolbar set, nor seed `recordMode` /
      `autoFadeMs` / `deviceAtProjectRate` (deliberately not in
      `defaults()`) into a project that never had them.
    - **It loads the CURRENT value, every time it is built**, each key read
      the way its consumer reads it (`sautofade::msOf`, the `*Default()`
      helpers). It caches nothing across openings.
    - **The controls that already existed stay**: the palette's S and G, File
      -> Set Audio Device to Project Rate, the ruler menu's Time display:
      Bars and the transport readout. They and the dialog read the one stored
      property; neither holds a copy.
    The auto-fade re-renders the open project through
    `SApplication::onProjectPropertyChangedForLive` -> `sautofade::
    reapplyAll` (bump each lane's chain, THEN invalidate), which predates the
    dialog; `project_settings_dialog.qxa` gates it with a render. A combo
    value the dialog does not offer (a hand-edited file) is kept as an extra
    item, as on the Recording page. `describe()`, `setControl()` and
    `clickButton()` are the seams `assert-project-settings` and
    `set-project-settings` drive.

14. **The Vault page (QBX-356, plan 59 V0) is APPENDED at index 9, and it is
    a LIVE page** like the Media page: the state lives on `SVault` (shell
    inv. 79), so OK / Cancel / Apply touch nothing for it. It shows the
    folder (or "No vault yet", "switched off", "cannot be used: <why>"), the
    vault id, and two buttons. **Choose folder...** opens `SVaultDialog`, the
    SAME dialog the first use opens, through `SVault::askAndChoose()`; nothing
    is created unless the user confirms there, and a confirmed folder the
    vault refuses is reported in a message box. **Forget** removes
    `vault/path` and touches no file. Both are greyed while
    `SMARAGD_VAULT_DIR` owns the location (a choice would be stored and then
    overruled), and Forget also with nothing configured. `SVaultDialog::ask()`
    answers NO in a `--test-case` run before it builds a widget (the
    `SCleanupTakesDialog::ask` rule), and `SVaultDialog::request()` is the
    entry point a later milestone calls when it needs the vault.
    `describeVaultPage()` and `pressVaultButton()` are the seams
    `assert-vault-options` and `vault-options-press` drive; a greyed button is
    refused, not clicked. Gate: `vault_absent_headless.qxa`, and passes 1, 4,
    7 and 9 of `qxa.vault_xproc`. **Not gated:** the dialog on screen, its
    Browse button, and the refusal message box (headless can neither show
    nor confirm it).

15. **OK (and Apply) writes only the controls the user CHANGED** (QBX-365,
    the author's decision of 2026-12-05). Each `load*Page()` ends by
    remembering what its setting controls show (`rememberShown()`), and each
    `apply*Page()` writes a key only when `edited()` finds its control
    showing something else, then remembers the new value, so a second Apply
    writes nothing. An untouched control never rewrites its stored value:
    a combo that cannot show a stored value (a solo scope from a newer
    build, roaming in the vault, shell inv. 81) shows its fallback, and OK
    used to write that fallback back, downgrading the other device's
    setting. The live side effects follow their control too: an untouched
    Log page leaves a run's `--log-console`/`--log-level` alone, an
    untouched output-device combo does not write the device the speaker
    fell back to over the stored one, and an untouched buffer-size combo
    resizes nothing. Changing a control and changing it back is no change.
    A control no load remembered counts as edited and logs a warning,
    because losing a user's change in silence is the worse failure. Gate:
    `qxa.vault_prefs_xproc` pass 12 (OK untouched: zero group writes, four
    files byte-identical, the unknown solo scope kept; one Recording control
    changed and OK through `set-recording-options press="ok"`: one group
    write, only `recording.json` differs). **Not gated:** the pages other
    than Mixing, Recording and the Audio page's loopback picker one by one
    (the picker: `loopback_input_channel`, a stored input the device cannot
    show surviving an untouched OK, shell inv. 106; pass 12's untouched OK runs every
    page's apply, but only roaming keys reach the vault files it compares;
    the machine keys' INI writes are not compared), the Audio page's device
    and buffer side effects (headless has no real device), and the dialog on
    screen.

16. **`SVaultTrashDialog` is the confirmation in front of the vault's trash
    (QBX-363, plan 59 V7; shell inv. 84), and it answers NO headless.**
    `deleteItem()` gathers the known users (`svaulttrash::knownUsers()`),
    shows `warningText()` in a message box whose DEFAULT and escape button
    is Cancel, and moves the item only on a yes; `emptyTrash()` asks the
    same way before the one permanent delete. Under `--test-case`, `ask()`
    logs the warning it would have shown and returns false without building
    a widget. A case supplies the answer through `vault-trash-gesture
    answer=`, which replaces the question and nothing else. *(Since
    QBX-370 the media browser's Vault view calls it -- shell inv. 88: "Move
    to vault trash…" runs `deleteItem()`, "Empty trash…" `emptyTrash()`, and
    "Restore" the new `restoreEntry()`, which asks nothing and SHOWS a
    refusal with its reason through `tell()` -- a warning box, or headless a
    logged warning and nothing opened -- noting `gesture=restored` /
    `restore-refused` with the text told. `media-browser-menu answer=`
    supplies the answer the same way.)* Gates: `vault_trash.qxa`,
    `vault_trash_browser.qxa`. **Not gated:** the message boxes on screen
    and their buttons.

How to test: `ctest -R qxa.log_dock_scale` covers the log dock's scale
requirement numerically (300k records, asserts the worst drain tick). The
other dialogs are manual; the headless render action bypasses them by design.
The render dialog's own logic has unit tests instead: `render_dialog_test`
(output path, QBX-144) and `render_dialog_mp3_test` (when MP3 is offered and
the reason tooltip when not, QBX-153; it finds the format radios by their
object names `formatWav` / `formatOgg` / `formatMp3`), and since QBX-154 the
MP3 bitrate: a non-editable combo named `mp3Bitrate` offering exactly the
MPEG-1 Layer III rates 128/160/192/224/256/320 kbps (the old spin box stepped
by 16 and offered seven rates Layer III does not have, which LAME snapped to a
neighbour in silence), opening on 192, every item reaching
`RenderParams::quality`, and a real `RenderSession` render of the dialog's own
params at 128/160/192/320 kbps whose sizes match #236's measured 195 bytes per
kbps for 1.5 s at 48 kHz stereo. The writer's quality mapping is unchanged.
The dialog does not remember a bitrate between runs. The MP3 check runs
ONCE, at construction: the project is fixed and the dialog modal, so there is
no "MP3 chosen, then the project changes" path. `validateInputs()`, which
would re-check it, is never called.

Known debt: the MIDI page cannot EDIT the `midi/portId/<name>` mapping — it lists the machine's ports, but a project referring to a port name that matches none of them has to be re-pointed by editing smaragd.ini.

Known debt: render extent enum duplicated between dialog and params. The log
page's "write a rotating log file" setting only takes effect on restart —
starting/stopping the writer mid-session was not worth the complexity.

`SOpt` gained `midi/recordMode` (new-take | overdub | replace) and
`midi/recordQuantize` (off | 1/4 | 1/8 | 1/16 | 1/8t | ...) for proposal 21
L4. Both are GLOBAL and per-user, not per track: "how does a recorded pass
combine with what is already there" and "quantise the input" are properties
of how this person works, and every reference DAW puts them in one place
beside the transport. `SMidiRecorder` reads both ONCE at each record start,
so a change made during a take cannot make the commit disagree with the
capture. The defaults are the two that cannot destroy anything: new-take
(the previous performance is still take 0) and off (a performance nobody
asked to have quantised arrives as played). **Known debt: neither has a UI
control yet** - the Options MIDI page does not show them, and a headless
case reaches them through `set-option`. *(Correction, QBX-192, 2026-11-28:
`midi/recordMode` now has one, on the Recording page — invariant 12 — as the
seed of a new project's record mode. `midi/recordQuantize` still has none.)*

## Transport polish (proposal 21 L5)

Three per-USER keys and two verbs live here, and they live here for one reason:
this is the module that owns the option table (`SOpt`) and the only one that may
include both it and `SSettings`.

- `SOpt::MetronomeLevel` (linear amplitude of the ACCENTED click, 0..1, default
  0.5), `SOpt::CountInBars` and `SOpt::PreRollBars` (0..8, both default 0). An
  ordinary beat is HALF the accented level, so the accent ratio is exactly 2 and
  a gate can assert the ladder in closed form.
- `set-count-in` / `set-pre-roll` (`STransportBarsAction`) write those last two.
  **NOT undoable**, exactly as `set-option` is not: how many bars this person
  likes before a take is a preference, and putting a preference on the
  arrangement's undo stack would make Ctrl-Z mean two different things. They are
  named verbs rather than two spellings of `set-option` because a named verb can
  refuse a range (8 bars at 60 BPM is half a minute of waiting; past that it is
  a typo) and because `set-option` lives in the TESTKIT while these are
  production behaviour.
- **Whether the metronome is ON is a PROJECT property** (`SProjectProps::
  Metronome`, on the transport bar) and deliberately stays one: it travels with
  the arrangement. Only how loud it is is per-user.

The Options dialog's AUDIO page carries all three, beside the recording offset —
that is where the transport's other timing numbers already are. Changing the
level takes effect through the live plan's SIGNATURE (the 40 ms demand tick
compares it), which is the same arrangement a fader move uses; there is no
signal to wire.

**This module now has an edge to `app/actions`** (`tools/check_layering.py`), for
the two verbs above and nothing else.
