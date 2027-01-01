# app/shell — CONTRACT

Purpose: the composition root — SApplication (singleton: project lifecycle,
speaker + PlaybackContext implementation, locator authority, selection
list, action submission, sessions), SMainWindow (menus, transport, window
layout), SSettings (per-user INI), main().

Public headers: app/shell/*.h

Depends on: everything (the ONLY module allowed to). Since Phase 6 the
CORE modules (model, actions, persistence, selection, objects/*) are
shell-free: they reach the app exclusively through SAppContext
(app/model/sappcontext.h), which SApplication implements (setInstance in
the ctor, before any project exists). Keep that interface MINIMAL — every
method added is coupling handed to everything below the shell. Remaining
shell edges (timeline/pluginui/servicesui/testkit) are the UI layer and
legitimate.

Invariants:
1. setGlobalLocatorPosRealtime is an ATOMIC STORE ONLY — no signal, no
   QObject machinery (audio/worker threads call it; THREADING.md rule 1).
   The UI playhead is driven by the pumpLocator QTimer.
2. PlaybackContext implementation: rootComponent()/locatorPosition() UI
   thread; publishPosition() audio thread, atomics. `locatorHeldElsewhere()`
   is RETIRED (proposal 21 L3b): a recording is an ordinary transport run
   and the OUTPUT publication is the playhead authority in every mode.
   (Main's interim `recordMonitorPrimingFrames` / "held while nothing is
   audible yet" mechanism from PR #53 is superseded by the same rule: the
   take is anchored on the engine clock and pre-roll is trimmed — see
   `SRecordPlacement`.)
3. Session wiring (render/record onPosition, startLocatorFrames, speaker
   context) happens HERE — engine modules never see the app.
4. Window layout restore order: openMostRecent() → restoreWindowLayout() →
   show() (see STATE.md 2026-07-11 — reordering re-breaks startup).
5. Startup: settings-selected device is applied to the speaker before any
   playback.
6. Metering pump (proposal 34) and THE HEARD POSITION (proposal 60 M11, D6;
   QBX-415): `meterTimer_` (33 ms) emits `meterTick(pos, nowMs, live)` to
   every meter, and `pumpLocator()` emits the playhead. BOTH positions are
   `heardPositionOf( published locator )`: the locator less
   `heardLatencyFrames()` while the transport runs, never below the HOLD
   FLOOR (below) and never below 0; the locator itself while it is stopped. `heardLatencyFrames()` is the gated form of THE
   HEARD CONVERSION, `SApplication::heardLatency()` = the device's output
   latency (`outputLatencyFramesProject()`, scaled from DEVICE frames at the
   device rate into PROJECT frames - skipping that mis-compensates by the rate
   ratio) PLUS D, the live lane's backing delay (inv. 97: while a latent chain
   is monitored the backing is read D late; 0 under constrain, inv. 98, and
   with no live lane). So the meters and the DRAWN PLAYHEAD AGREE, by
   construction, and both show what is HEARD; each meter's probe then reads
   its tap at pos + path(tap) (proposal 60 M6), which is what is heard at pos.
   Every view that draws the playhead reads `drawnPlayheadPos()` (the same
   function on the current locator), never the raw locator: the arranger's
   cursor and its arrangement-tab derivation (`SMVActualView::localPlayhead()`,
   which `followLocator` follows too), the transport readout and the recording
   overlay. **Every EDIT made at the playhead acts at the heard position
   too** (QBX-427, the author's rule at-the-playhead-means-heard-position):
   it asks ONE function, `playheadEditPos()` (`SAppContext`, overridden by
   `SApplication` as `heardPositionOf( locator )`, the number the cursor is
   drawn at), never the raw locator - a control's automation write tick in
   touch/latch/write (the mixer strip's fader and pan, the track head's fader
   and pan through `SMVActualView::localLocatorPos()`, the plugin parameter
   editor, the native editor, `automation-write-tick` without `time`), "split
   at the playhead" (`localLocatorPos()`, derived into an arrangement tab's
   root), a Read lane's point (`set-track-volume` / `-pan` / `-mute`'s
   redirect, proposal 37 P5), and the END of a write pass at Stop (asked in
   `setPlaying(false)` before the transport flag drops, after the settle's
   poll, so it is the position the locator settles on). While playing an
   edit therefore lands where the user heard it, not out + D early; while
   stopped `playheadEditPos()` is the locator, so an edit made while stopped
   is unchanged. QBX-415 had kept edits on the raw locator so that the strip,
   the verbs and the head agree; they still agree, all on the heard position.
   The raw locator stays the transport's: the engine, the scheduler and the
   live pump, the recorders' run bounds (record placement has its own
   conversion, `SRecordPlacement`), a seek, the MIDI pumps' wrap counting and
   queue, a write pass's START (the raw locator Play took, which the hold
   makes the heard position there), and the feel-flow compliance label (a
   readout of the analysis, by design since M11). The virtual keyboard's
   step write (`virtual-key`, an `add-note` at the playhead) asks
   `playheadEditPos()` too (the author's rule
   virtual-keyboard-step-write-at-heard-position): a key pressed while
   playing lands on the tick of the heard position, and one pressed while
   stopped on the locator's, as before (design D9's step input). Seam:
   `assert-playhead-edit` (`describePlayheadEdit()`: `editFrom= editPos=
   editLag= playing=`, the recorder's `tick= tickLag= passEnd= passEndLag=`,
   each frame against the raw locator the function had converted when it
   arrived, plus what the model holds against it: `lastPointLag=`,
   `clipLag=`, and for a step note, stored in ticks, `noteAtEdit=`
   `noteRawTickLag=`). Gate: `playhead_edit_heard` (every lag 11264 with D
   10240, out 1024; 0 for a Read-lane point and a step note made while
   stopped).
   The meter pump is a SEPARATE timer from `locatorTimer_`, not a fold into
   `pumpLocator`: meters need a tick at an unchanged position (to decay) plus a
   tail after stop, or the bars freeze mid-level. It does NOT run during an
   offline render (which publishes positions faster than realtime) but DOES
   run while recording (monitoring playback is live).
   **HOLD AT PLAY, SETTLE AT STOP** (the author's rule
   heard-playhead-hold-and-settle, QBX-424; under M11 alone the cursor
   stepped BACK by out + D at Play and FORWARD by out + D at Stop):
   - **HOLD.** The heard position never goes below the hold floor: the
     position the run started from (`setPlaying(true)` takes the locator).
     The cursor - and the meters, the readout and the overlay, which read the
     same function - waits there until the sound arrives, then moves on. The
     same at a LOCATE while playing (`setGlobalLocatorPos()` makes the new
     position the floor, so it is drawn at once and waits there) and at a
     CYCLE WRAP (the playhead poll sees the locator jump back into the cycle
     region with a small span across the jump and makes the cycle's start the
     floor; the end of the cycle is in fact still being heard for out + D, but
     the rule is that the cursor does not step back). The Play edge polls the
     playhead at once, so the run's first drawn position is the start.
   - **SETTLE.** At Stop (`setPlaying(false)`; every caller stops the speaker
     first, so the published locator is final) one last poll WHILE STILL
     PLAYING draws the heard position, and the locator settles there: the
     cursor does not move, and the next Play (and Shift+Space) resumes where
     the user heard it stop. The automation pass ends at that same heard
     position (QBX-427; QBX-424 had left it at the raw stop position). What
     it does not move: NOT while a take is still running
     (the transport stopped before record-stop - a recorder reads the locator
     for its own stop frame), so a take's end and its content never move;
     record-stop ends the takes FIRST and `locatorAfterRecord=return` and a
     MIDI-only take's return to the record start set the locator AFTER the
     settle, so they still win (`stay` now leaves the heard position); the
     MIDI-out pump's all-notes-off is sent at the same edge as before, and its
     next run starts from the settled locator; a count-in runs with the
     transport stopped (nothing to settle), a stop during a pre-roll settles
     like any stop and cancels the preamble as before.
   Seam: `assert-heard-position` (`describeHeardPosition()` plus the
   arranger's cursor and the readout, each as a lag against the raw locator
   it came from; then `describeHeardHold()`: `holdFloor= drawn=
   playStartStep= stopStep= settled= wrapHolds=`). Gate for the rule:
   `heard_playhead_hold_settle` (playStartStep=0 and stopStep=0 with out + D
   = 11264 and with constrain on, 1024; a locate drawn at its position at
   once; a wrap's floor at the cycle start). On main (M11 alone) the cursor
   read 36736 right after Play from 48000, and the locator after Stop was
   11264 past the last drawn position. Gate: `heard_position_backing_delay` (D 10240 on the
   capture backend's 1024: every lag 11264 while playing, 1024 with constrain
   on, 0 stopped; and MIDI out 10240 later, inv. 25). Before M11 the playhead
   was the raw locator and the meters trailed it by the device latency alone:
   with main's code restored by the sabotage arms, meterLag=1024 and
   drawnLag=0 with D 10240 (main itself has no seam to read).
7. MIDI-out pump (proposal 37 P7b): `SMidiOutPump`, a 20 ms main-thread
   QTimer started by `setPlaying(true)` and stopped by `setPlaying(false)`.
   It reads the playhead, slices every MIDI-out track's `STrack::eventFeed()`
   over a 250 ms lookahead, and enqueues into a per-port `MidiOutScheduler`.
   Load-bearing details, each of which is a bug if changed carelessly:
   - It is NOT a fold into the metering pump. The meters keep ticking after a
     stop so the bars can decay; MIDI-out must go silent — and send its
     all-notes-off — at the instant the transport does.
   - A RENDER never starts it (`startRender` does not set `isPlaying_`) and
     `tick()` returns immediately while one is active. This is the proposal-34
     lesson verbatim: a freeze-time MIDI-out would spray a whole arrangement at
     the user's hardware with the transport stopped.
   - The clock ANCHOR is re-taken on every position PUBLICATION
     (`locatorPublishSeq`), not on every position CHANGE. twSpeaker defers the
     device start until the readahead is primed, so before the first callback
     the playhead sits still at the locator and a due time hung on it fires
     before a single frame has been delivered — measured, and it put the first
     note 59 ms early.
   - Two corrections that are properties of the DEVICE, not of the pump: the
     PUBLISH LAG (twSpeaker publishes `currentPosition()` AFTER the pull, so the
     frame just delivered is `published - bufferFrames`) and the HEARD LATENCY
     (`heardLatencyFrames()`, reused verbatim because it already converts device
     frames at the device rate into project frames; since proposal 60 M11 it
     also carries the live lane's backing delay D, inv. 6, so a MIDI message
     reaches the outboard synth with the backing as it is heard - D late while
     a latent chain is monitored - and follows a change of D at once, D12).
   - De-dup is a monotone per-track FRONTIER plus its loop ITERATION, which
     subsumes the `(clip key, event ordinal, loop iteration)` key of the design
     and additionally survives an edit that renumbers ordinals mid-flight.
   - The enumeration probe ports are constructed WITH the pump, before any
     scheduler's port, and never destroyed: `CaptureMidiOutput` registers the
     most recently constructed instance as the one the testkit reads.
   - The scheduler threads are joined in `~SApplication`, on the main thread,
     while the log sink is alive — not during static destruction.
8. `SSettings` owns the machine-local half of a MIDI port: a project stores a
   portable port NAME (`STrack::midiOutPort`), `midi/portId/<name>` maps it to
   the backend id `open()` wants. Unmapped falls back to matching the backend's
   own id/name list, then to the name verbatim.
9. **In a `--test-case` run the two device-id READERS answer `"default"`**
   (`SSettings::setTestMode`, set in `main.cpp` beside the forced test
   backends; QBX-329, first fixed in acf7cbde). `audioDeviceId()` and
   `audioInputDeviceId()` ignore the file, and nothing is written, so the
   developer's selection survives. A device id is a settings KEY as well as
   what a backend opens (`audio/recordingOffsetMs/<device>`, the latency
   caches), so forcing the backends alone left the suite measuring the
   developer's CHOICE. The setters and `value()` on the raw keys still reach
   the file. Gate: `record_input_device_test_mode.qxa`.
10. **`SMARAGD_CONFIG_DIR=<dir>` moves the per-user config** (QBX-194):
   `main.cpp` calls `QSettings::setPath(IniFormat, UserScope, dir)` before
   anything constructs `SSettings`, so `smaragd.ini` and everything
   `configDir()` roots (the media cache; the plugin scan cache unless the next
   knob moves it) live under `<dir>/<organisation>/`. On every platform:
   `XDG_CONFIG_HOME` does the same on Linux and macOS, but not on Windows.
   `SMARAGD_PLUGIN_CACHE_DIR=<dir>` moves the plugin scan cache alone
   (`SApplication::initPluginRegistry`). The suite sets both for every qxa
   case: a private config dir per case, one shared scan cache
   (smaragd/CMakeLists.txt says why). Gate: `plugin_editor_persistence.qxa`'s
   last assertion, that the file it read is the case's private one.


7. **Docks are created in the CONSTRUCTOR, with a stable objectName**, or
   `restoreWindowLayout()` cannot restore them (inv. 4). There are now SEVEN:
   `dock_extern_file_list`, `dock_track_detail`, `dock_log`,
   `dock_clip_properties`, and — since proposal 37 P4 —
   `dock_event_editor` (bottom, tabified with the Log) and
   `dock_virtual_keyboard` (bottom, tabified with the editor), and — since
   proposal 38 gate 2, moved to RIGHT and tabified with Clip Properties by
   AC-b1's sibling AC-e1 (2026-08-21) — `dock_media_browser`. The View menu
   carries every dock's toggle (Ctrl+Shift+E for the editor; the media browser
   has no shortcut). Constructing the media browser CONTACTS NOTHING — a media
   source is registered, which does no I/O, and opened only when it is
   SELECTED — so a dock restored with `media/lastSourceId` naming a dead
   server costs a banner at the next click rather than a hang at launch.

   **Every dock but the media browser starts hidden.** The media browser
   starts VISIBLE by default (AC-e1) — but that is a PRE-RESTORE default only,
   never an override of `restoreState()`: on any run where `ui/windowState`
   is non-empty, `restoreWindowLayout()` (called after every dock exists, per
   this same invariant) restores whatever the user last left it as, exactly
   as it already does for the other six. The default is suppressed under
   `SApplication::isTestCaseMode()`, for the same reason `restoreOpenEditors()`
   (proposal 33 D2) is: a headless qxa run must not start showing a window it
   did not show before. **Dock LAYOUT stays PER-USER, never per-project** — a
   `ui/windowState` key in the shared `smaragd.ini`, not a `.qxp` property —
   and that is unchanged by AC-e1; only the constructor's pre-restore default
   moved.
8. **The event editor's time axis is linked to the arranger HERE**
   (`linkEventEditorAxis()`), because the shell is the only module that sees
   both app/timeline and app/eventui — the editor deliberately has no
   dependency on the 4000-line arranger. The two connections are kept in
   members so a re-link (a new project, a testkit call) REPLACES them instead
   of stacking a second lambda on the same signal.
9. The P4 test seams (`describeTrackHead`, `describeEventEditor`,
   `grabEventEditor`, `dragNote`, `virtualKey`) live here for the same reason
   `dragClipEdge` and `describeTrackMeter` do: testkit may include neither
   app/timeline nor app/eventui (testkit CONTRACT inv. 5). `grabEventEditor`
   temporarily DETACHES the dock's widget before sizing it — the dock's layout
   owns the geometry, so a `resize()` while parented is undone before `grab()`
   renders, and the first version of that grab produced whatever strip the
   hidden main window happened to allot.

10. **`beginRun(pos)` is issued at EVERY run start and nowhere else**
   (proposal 37 P3c, design D4 / 4.4; `docs/contracts/FREEZE_PROTOCOL.md` has
   the full rule). A run is an offline render or a play start. The shell owns
   the barrier because it is the only module that sees both the track tree and
   every transport entry point. Three play-start paths call it immediately
   before `twSpeaker::startOutput()` — `SMainWindow::startPlaying()` (the GUI
   Play button and the `toggle-playback` verb reach the speaker through
   different ones of these, so a barrier on only one would make determinism
   depend on which was used), `SApplication::setPlaybackRunning()` and the
   monitoring playback in `startRecording()` — and `startRender()` calls it
   before the render session's thread exists. Adding a FOURTH way to start the
   transport means adding a fourth call.
   It is NOT called from `setGlobalLocatorPos()`: a locate while stopped
   demands nothing (`requestSeek` is a no-op unless playing), and a locate
   while PLAYING deliberately keeps today's page-boundary splice rather than
   re-staling pages the RT thread is mid-way through serving.

11. **The automation recorder is ONE per app and lives here** (proposal 37 P6,
   design D5). Touch/Latch/Write are UI recorders, not engine modes, and BOTH
   the arranger's track fader (app/timeline) and the plugin parameter editor's
   slider (app/pluginui) feed the same pass — those two modules cannot see each
   other, so the shell is the only place the recorder can live. It is bounded
   by the TRANSPORT: `setPlaying(true)` opens the run (Write's overwrite window
   starts where the run did) and `setPlaying(false)` COMMITS whatever pass is
   open, as ONE `set-automation-points`, on the main thread. Everything in it
   runs on the main thread and nothing in it blocks; an action per tick — the
   obvious implementation — would put thirty entries a second on the undo
   stack.


How to test: full qxa suite (headless boots the shell); startup-layout
repro harness in STATE.md 2026-07-11. The barrier specifically:
`qxa.instrument_render_determinism`, `qxa.instrument_render_determinism_xproc`
(a CMake driver running two processes through one output directory — the only
way to make the fresh-process byte compare the render gate rests on) and
`qxa.instrument_locate_continuity`.

Known debt: there is no UI for the per-track MIDI port — the verb and the serialized attributes exist, the arranger does not offer them yet (P4's track inspector work). Nor is there a UI for the `midi/portId/<name>` mapping: the Options page LISTS the machine's ports but a name that does not match one has to be mapped by editing `smaragd.ini`.

Known debt: SApplication is the app-wide service locator — the SCC hub;
Phase 6 splits it into narrow context interfaces.

## The live lane (proposal 21 L1b, design D3/D4/D5/D9, narrowed by QBX-260)

11a. **A MONITOR MODE IS A CONFIGURATION OF THE LANE, NOT A SWITCH THAT OPENS
    AN INPUT** (QBX-260). D9's live set was
    `{armed && monitorEffective} u {monitorMode == on}`; the second term alone
    took a lane's chain live-owned, published a plan and dropped the lane from
    the frozen sum, so setting a preference stopped the lane's own clips. The
    per-user `SOpt::MonitorArming` (`mixer/monitorArming`) now governs that
    term: `armed-only`, the default, drops it entirely and leaves
    `{armed && monitorEffective}`; `any` restores it. `monitorEffective`
    already answers true for mode On, so NOTHING about an armed lane differs
    between the two policies — the policy decides only the UNARMED case.

    The string is converted to `sliveplan::MonitorArming` in one place
    (`monitorArmingOption()` in slivemonitor.cpp) and reaches
    `sliveplan::computeClosure` as a parameter, the discipline `metronomeWanted`
    follows for `ClickWhileRecording`. `SApplication` watches
    `SSettings::changed` for the key and raises `liveLanesChanged()`: the
    policy changes the live SET rather than a property of a member, so
    `planSignature()` cannot see it and the `pumpEdits()` tick would never
    republish. Gate: `monitor_needs_arm`.

11b. **A LOADED ARM: AN INSTRUMENT TRACK IS LIVE AT ONCE, AN AUDIO-INPUT TRACK
    LOADS DISARMED** (QBX-382, the author's decision of 2026-12-06, which
    replaces design D9's inert loaded arm). Until QBX-382 `projectChanged()`
    put every track that arrived armed on an inert list (`inertlyArmed_`): the
    R button was lit and nothing was heard until the user armed again, which
    QBX-291 cured only by a re-arm (`arm-track` -> `armedInSession()`). The
    author hit it with a sampler and a nassau-analogue track and called it a
    bug. Now:
    - an armed track whose input is MIDI (`midi:` / `keyboard`, an instrument
      track whatever its slot 0 holds) is an ordinary arm. Nothing marks it:
      `projectChanged()` only refreshes, and the plan takes it live with no
      re-arm, its device notes heard.
    - an armed track whose input is AUDIO (`STrack::hasAudioTrackInput()`,
      the one spelling `sliveplan::isAudioInput` also reads) has its flag
      CLEARED by the load, because a live microphone into the speakers can
      feed back. The R button follows the flag, so it shows off: the button
      is never lit over a track that is silent for a reason a re-arm would
      cure. The clear is a POST-LOAD PASS registered from
      `objects/track/sliveinputactions.cpp`, so every route through
      `SLoadProjectAction` runs it -- File -> Open, the testkit's
      `open-project` and `load-project` -- over every root
      (`sarm::armedLanesInProject`), one
      `[LOAD] '<name>' was saved armed with an audio input; loaded disarmed (QBX-382)`
      line per track. It runs before `endLoad()`, so no refresh ever sees the
      flag set.
    - THE CLEAR IS NOT AN EDIT. It is a direct model write, not `arm-track`:
      it is NO UNDO STEP (a load is not undoable and adds nothing to the
      stack) and it does NOT MARK THE PROJECT MODIFIED (`hasUnsavedChanges()`
      reads the undo stack's clean marker; see inv. 48-50), so opening a project
      never asks to save because an arm was dropped; the next save simply
      writes the track disarmed.
    - NOT cleared, and still not live: an armed track with NO input, and an
      armed MIDI track left out for a real reason (monitor Off, no
      instrument). Their `[LIVE]` reasons (11c) are true, and a re-arm cures
      none of them.
    - `load-project` loads INTO the current project and runs no project
      switch, so `projectChanged()` never sees it. `SApplication` therefore
      hears `SProject::loaded()` of the current project
      (`onProjectLoadedForLive`) and rebuilds the live set QUEUED: one
      event-loop turn later, after File -> Open's second
      `setCurrentProject()` has pushed the loaded rate (there it finds the
      set `projectChanged()` built), and before the next script action after
      a `load-project`. The same rebuild RELEASES the live state of the
      document a `load-project` replaced (its refresh finds those tracks
      leaving and disarms them). Without any rebuild that state dangled: the
      next `open-project`'s teardown SIGSEGVed in `releaseLiveEntry` on the
      freed track, a hazard that predates QBX-382 for any `load-project` over
      a live lane. A synchronous `projectAboutToChange()` at `loaded()` was
      tried and dropped because it gated nothing: the replaced root was
      still alive at the queued rebuild in every run, with and without an
      arranger holding it, under glibc's perturb (the `poisoned_heap`
      variants of both cases).
    - GONE with D9: `inertlyArmed_`, `SLiveMonitor::armedInSession()`,
      `SAppContext::trackArmedInSession()`, the skip reason "it was armed by
      loading the project", and `describe()`'s trailing ` inert=<n>` (it was
      the last field, so nothing else moved). `open-project` stays: it is the
      seam through the real project switch.
    Gates: `live_arm_loaded_instrument` (QBX-291's `live_arm_inert_after_open`,
    rewritten to this rule: open AND load-project, live at once, the note
    heard), `live_arm_loaded_audio` (open AND load-project, the flag off, not
    live, not modified, no undo step, an arrangement's arm too), each holding
    the R button's `armLit=` (`describeHead()`) against the monitor's
    `live=`; and `live_skip_reasons` F. Both new cases also run as
    `poisoned_heap` variants (Linux), since each `load-project`s over a live
    lane. SABOTAGES, six, all biting: no queued rebuild after a load (MIDI arm
    left not live after `load-project`): both cases SIGSEGV at the next
    `open-project`, the replaced document's live state dangling; no rebuild
    on load NOR on the switch (the MIDI arm left inert on both routes): also
    `live_skip_reasons` F fails on `live=on` and the button; the pass clears
    nothing (audio arm left live): `live_arm_loaded_audio` fails on the
    `[LOAD]` count, `sources=1` and `armLit=0`, on both routes; the pass sets
    monitor Off instead of disarming (audio arm left LIT but silent): the live
    set is right, and it fails on `armLit=0` and on the tooltip's
    `NOT MONITORED` (then downstream on the resave still carrying the arm); the pass walks the master root only: fails on the count and on
    `Arr:0`'s `armLit=0`; the load marks the project modified (the rejected
    design): both cases fail on `assert-unsaved-changes`.

11c. **AN ARMED TRACK THE LIVE PATH LEAVES OUT SAYS WHY** (QBX-292). Every
    skip used to be silent, so an armed instrument that played nothing live
    gave the log no line. Now `sliveplan::computeClosure` records each armed
    track it leaves out in `SLiveClosure::skipped` (no input; monitor Off; monitor Auto while the transport plays; no instrument in
    slot 0 and no folder taking its events), `attachLiveEvents` records the
    three only it can know (no processor on the slot; its MIDI input does not
    open; no free consumer slot). A third source, "it is in an arrangement",
    went with QBX-286: the plan walks every arrangement root (inv. 71), so an
    arrangement's armed track gets the plan's own reason like any other.
    `reportSkips_()` merges the two, logs ONE
    `[LIVE] '<track>' is armed but not live: <reason>` line per track whose
    reason is NEW OR CHANGED (never one per refresh), and raises
    `skipsChanged()`; `skipReason(track)` answers the arm button's tooltip
    (`NOT MONITORED: <reason>`), which every head refreshes on that signal.
    The "inert, D9" reason went with QBX-382 (11b): no armed track is left out
    for having been loaded any more. `skipped` is diagnostics only and takes part in no set comparison, so a
    reason changing never republishes a plan. Gate: `live_skip_reasons`
    (eight sabotages). Not gated: the three attach-time reasons (no headless
    MIDI backend refuses a port: capture and null both always open) and the
    head's refresh on `skipsChanged()` (the seam builds a fresh head).

12. **`SLiveMonitor` is a sibling of `SMidiOutPump` and `SAutomationRecorder`,
    and it OWNS THE ARM/DISARM ORDERING.** Constructed with the app, destroyed
    FIRST in `~SApplication` (it joins a `std::thread` — the pump — and closes
    the input device, and both must happen on the main thread while the log
    sink is alive and before the speaker goes). A verb never does this work: it
    raises `SAppContext::liveLanesChanged()` and the sequence happens here,
    once, with the pump and the speaker in reach. Every OTHER edit is followed
    without a call of its own: the action chokepoint's `arrangementChanged()`
    makes the monitor re-derive and compare (inv. 94).

    ARM: `retireComponentNodes(closure)` → `setLiveOwned(true)` → wire the
    exclusion + invalidate PER MEMBER → read the ROOT REWIRE's
    `contentEpochNow()` as `flipEpoch` → open the INPUT → `openLive()` →
    publish the plan → `requestPlanReposition()`.
    AMENDED BY QBX-436 (2026-12-15): `flipEpoch` is taken only when a
    TOP-LEVEL member joins the master's closure (`topLevel` grows); an arm
    that leaves it unchanged - a child of a folder that is already live - did
    not change the root page, and its gate would have silenced the whole live
    lane until the root re-froze. Unless a top-level member joins, the
    reposition is the PLAN variant: while
    playing it keeps the run the pump has queued and goes on from its end
    (playback CONTRACT, "LiveGraphPump"), where `requestReposition()` dropped
    every queued block and left the RT nothing until the new plan's first
    block came back from its chase and pre-roll - measured as one or two
    1024-frame blocks of the WHOLE live lane at exactly 0, `ring=` showing
    `dropped`/`starved`, never `gated`.
    AMENDED BY QBX-451 (2026-12-18): the ARM is now ask the asset captures →
    wire the exclusion + invalidate PER MEMBER → `retireComponentNodes` →
    `setLiveOwned(true)` → `flipEpoch` → ... as above - the exclusion BEFORE
    the drain and the ownership, inv. 104 (design 21 section 5's own order, and
    the order the master lane's re-root always had). Drained and owned first, a
    root page in flight at the arm reached the slot the arm had just taken.

13. **DISARM RELEASES OWNERSHIP BEFORE THE RE-WIRE, and the other order is a
    bug that looks like the right one.** `setLiveOwned(false)` runs while the
    exclusion is STILL applied — so no freeze can reach the chain between the
    two (`planPage` skips a nulled plug) — and only then are the flags cleared,
    the wiring re-applied and `flipEpochPrime` read. Releasing ownership
    afterwards lets the freeze path regain a still-live-owned chain, the next
    root page is frozen as SILENCE for those tracks, and the epoch gate flips
    the RT onto it: measured as a folder that went quiet for the whole 256 ms
    tail and eight `liveOwnedRefusals`. The departing members keep being
    rendered by the pump for `kDisarmTailMs` after that, carrying
    `flipEpochPrime`, which is what covers the hole while the root re-freezes.
    AMENDED BY QBX-437 (2026-12-15), shell inv. 97 item 3 has the protocol:
    the disarm epoch T is read BEFORE the re-wire (root epoch + 1), the ring's
    DISARM CUT gates the entries already queued like tail entries, and the
    tail ends when the RT has SERVED a root page of epoch T or newer, not
    after a fixed `kDisarmTailMs` (which now times only a Closure's tail).
    AMENDED BY QBX-528 (2026-12-29): **UNDER A CLOSURE THE TAIL PLAN CARRIES
    NO `flipEpochPrime`.** The RT plays the ring alone there, so there is no
    root page for the departing member to be doubled on, and each ring entry
    is the WHOLE master: an entry the gate refuses as EpochResummed (the
    served bus-sum epoch reached the prime) silenced every channel for the
    rest of its block. Measured on main d62d25cd: ~900 frames on both
    channels at a disarm in `live_arm_closure_seam`, ring `gated:1`, 1 run in
    30 (the pump adopted the short-lived tail plan before the plan without the
    member replaced it). The cut and `disarmEpoch_` were linear-only already;
    the prime is now too. `describe()` APPENDS `closurePrimes=P/N`: of the N
    Closure plans published, the P that carried a prime - 0 by this rule.
    Gate: `live_arm_closure_seam` asserts `closurePrimes=0/`, deterministic
    (with the prime, every Closure disarm counts one, whether or not the pump
    adopts the plan).

14. **The tail only runs while the frozen lane is PLAYING.** With no root page
    being served there is nothing for the ring to cover, and holding a
    processor the freeze path is about to want would count refusals for no
    benefit. `refresh()` therefore finishes the disarm synchronously when the
    transport is stopped — and it must do so AFTER `current_` has been updated,
    because `finishDisarm()` computes what is really gone as "departing minus
    current" and closes the device when `current_` is empty.

15. **A transport edge rebuilds BEFORE `twSpeaker::startOutput()`, not after.**
    `setPlaybackRunning()` starts the readahead first and flips `isPlaying_`
    last, so a rebuild driven by the flag alone leaves a track that monitor
    Auto is about to release still live-owned while the readahead is already
    freezing its chain. `SLiveMonitor::transportAboutToChange(playing)` is
    called at the top of `setPlaybackRunning`; `transportChanged()` follows
    from `setPlaying` and adds the one explicit reposition.

16. **`SObject::invalidateRenderPath()` ON THE MIXER STALES THE MIXER AND THE
    ROOT REWIRE AND NOTHING BELOW THEM.** It walks from the project root and
    stales every chain CONTAINING the object it was called on. The exclusion
    therefore invalidates PER CLOSURE MEMBER; one call on the mixer leaves the
    members' own pages being served and is how a track stays silent after a
    hand-back.

17. **A render suspends every live lane and comes back as a FRESH ARM.**
    `startRender()` calls `suspendForRender()` BEFORE `beginRun()`, so the run
    barrier never meets a live-owned track; the session's `onComplete` posts a
    QUEUED `resumeLiveAfterRender()` because that callback runs on the render
    thread. "Fresh" is the point: the closure is recomputed from the model as
    it then stands, never restored from a snapshot.

17b. **A project change tears every live lane down BEFORE the pointer moves.**
    `SApplication::setCurrentProject()` calls
    `SLiveMonitor::projectAboutToChange()` ahead of `currentProject_ = cp`
    (on a real change only): the same order as `suspendForRender()`, pump
    first, while the closure's tracks and the project's mixer are still
    reachable. After the switch `refresh()` sees no mixer and only FORGETS
    what is left (`forgetLiveState()`, which dereferences no track), because
    by then the tracks may be freed. A bare early return there let the pump
    and the 40 ms demand tick outlive the project - the File -> Close SIGSEGV.
    Gate: `live_monitor_project_close` (verb `close-project`).

18a. **A LANE-caused Closure is RENDERED; a MIXER-caused one is still
    REFUSED** (proposal 45 M3). `twlive::checkMasterShape` is asked BEFORE
    anything is re-wired. A master lane doing something — an insert, a fader, a
    mute, an automation lane — sets `twMasterShape::fromMasterLane` and the
    pump renders the arrangement through that lane; the MIXER's own sum (a
    non-unity input level, a non-identity channel map, a width disagreement)
    turns monitoring OFF with one log line and a tooltip, because the pump has
    no per-input level anywhere and a plan built for that shape would silently
    drop it.

18b. **The shape is asked on EVERY route to `publishPlan()`, which is why it is
    `masterShapeRefusesMonitoring()` and not an inline block.** `refresh()`
    reaches `publishPlan()` twice: through the full arm/disarm path, and
    through the `sameSet` fast path taken whenever the closure MEMBERSHIP did
    not move. The check lived only on the first, and a track whose monitor mode
    is **on** was in the live set BEFORE it was armed — so arming it never
    changed the membership, the fast path was taken, and the master shape was
    never consulted at all. (QBX-260 narrowed the live set, so under the
    default `mixer/monitorArming=armed-only` arming such a track now DOES move
    the membership. The check still belongs on both routes: `any` restores the
    old rule, and the fast path is reached by every fader, insert and transport
    edge regardless of the policy.) Under the refuse-everything rule this replaced,
    that meant a limiter dropped on the master while a track was monitoring
    silently kept the LINEAR split: the RT went on adding a frozen root page
    the master had processed to a ring that had bypassed it — the doubling
    D4a exists to prevent, with no log line because nothing had looked.

18c. **The Closure suppression drops the SUM, never the PULL.**
    `twSpeaker::renderCallbackBody`'s `frozenPlaying` gates three things: the
    `pullBlock`, the position publication plus the engine-clock stamp, and the
    live gate's position authority. Only the audio may stand down, so
    `liveMasterClosure()` zeroes the planar scratch AFTER the pull rather than
    folding into that flag. Suppressing the pull stops the playhead — measured,
    the demand position stayed at 0 for a whole 5.2 s run and the unarmed
    tracks went silent, because the transport position is published from
    `engine->currentPosition()` after the pull. D4b framed the problem as
    processor ownership; the clock is a second thing the frozen lane owns.

18. **The app never touches the ring and never renders on the pump.** Plans are
    built on the main thread and published with one `setPlan()`; the pump is
    the only thread that reads them. The re-rooted horizon demands (one handle
    per frozen input root, superseded by replacing the handle) are issued from
    a main-thread 40 ms timer here, because the pump may not demand.


## Audio recording (proposal 21 L3b, design D6/D7/D9)

`saudiorecorder.{h,cpp}` + `srecordplacement.h`. `SAudioRecorder` is a sibling
of `SMidiOutPump`, `SAutomationRecorder` and `SLiveMonitor`: one per
`SApplication`, main thread only, owning a 100 ms `QTimer`. It is what a record
start and a record stop MEAN in the app.

19. **THE PLACEMENT CONVERSION IS ONE NAMED FUNCTION**, `srecordplacement.h`,
    and it is coded exactly once:

        placementFrame(k) = P0 + k - inputLatencyProj - outputLatencyProj
                                   - backingDelayProj + userOffsetProj

    `P0` is the project frame that capture frame 0's HOST TIME maps to through
    the ENGINE-owned clock anchor (`twEngineClock::read()`'s
    `{deliveredFrame, hostNs}`) — never `SApplication`'s locator, which is a
    UI-thread value and would re-derive a publish-lag correction the clock
    already carries. The sign is design D6's derivation and is not re-argued:
    the performer plays to what they HEAR (`outputLatency` earlier) and the
    microphone's sample reaches the ADC `inputLatency` before delivery.
    `backingDelayProj` is proposal 60 M11's line of the same derivation (D4):
    while a latent chain is monitored the live lane reads the backing D late
    (inv. 97), so what is heard is `outputLatency + D` earlier and the take is
    placed D earlier too; D is 0 with constrain on (inv. 98) or no live lane.
    The output and backing terms are ONE function's, `SApplication::
    heardLatency()` (inv. 6, 22).

20. **`recordingOffsetMs` is POSITIVE = EARLIER**, the app-wide convention (37
    P7's `midi/offsetMs`). The design writes the term with a PLUS, so the
    negation lives in ONE setter — `SRecordPlacement::setUserOffsetMs` — with
    the reasoning beside it, rather than being spread over call sites.

20a. **THE OFFSET IS READ UNDER THE DEVICE `start()` RESOLVED, AND THAT
    RESOLUTION IS NOT THE SETTINGS DEFAULT.** `deviceName_` is the armed
    track's own `trackInput` device first, then whatever the monitor already
    has open, then `audio/inputDeviceId`, then `"default"` — the monitor's own
    order, so a record start never fights it for the device (commit 3c5fd6f).
    `audio/recordingOffsetMs/<deviceName_>` is then the key, and it is the key
    `SOptionsDialog::applyAudioPage()` writes under, so the production round
    trip agrees. Two consequences that have both been paid for:
    **a miss is silent** — `SSettings::recordingOffsetMs()` answers 0.0 for a
    device it has never heard of, which is exactly what an uncalibrated device
    answers, so nothing downstream can tell the two apart and the resolved name
    is LOGGED at every start for that reason; and **a headless case must NAME
    its device** (`set-track-input`), because the third rung is a per-user
    preference the suite does not set (since QBX-329 a test run reads that
    rung as `"default"`, inv. 9, which is still a real user preference's key) — `record_offset_zero` relied on it and
    silently stopped gating anything the day the machine's owner picked an
    input device in Options. Do NOT "fix" a miss by falling back to
    `"default"`: the number is a physical correction for ONE device's latency
    error, so lending it to another device is worse than the zero it replaces.

21. **THE ANCHOR IS TAKEN ONCE, RETROSPECTIVELY, AND ONLY FROM THIS RUN.**
    Capture frame 0's host time precedes the first publication when a take
    starts from a STOPPED transport (the readahead primes before the RT
    publishes), so the bridge stamps `captureStartHostNs()` and the mapping is
    applied BACKWARD as soon as an anchor appears. The publication counter is
    process-global and monotone, so the anchor must have `seq >` the one
    sampled at start — the same trap `SMidiOutPump::resetRun` records.

22. **THE OUTPUT LATENCY IS READ WITH THE ANCHOR, NOT AT START.** A take begun
    from a stopped transport OPENS the device as part of starting, so at
    `start()` there is no backend to ask and the term would silently be 0.
    By the time the clock has published, the device is open by construction.
    The term IS `SApplication::outputLatencyFramesProject()`, the device term
    of the heard conversion `heardLatency()` whose gated form
    `heardLatencyFrames()` (0 unless `isPlaying_`) the meters, the drawn
    playhead and the MIDI clock read, so all of them share ONE output-latency
    conversion. Until proposal 60 M9 (QBX-408) the recorder restated the
    scaling; the two copies were measured equal in every rate pairing (project
    48 k / 44.1 k x device 48 k / 44.1 k x input 48 k / 44.1 k, with a user
    offset) before the merge. Do not restate it again: plugin delay
    compensation adds the backing delay beside it in the one heard function
    (M11, below), and a second copy would place every take that far off
    (proposal 60 T5). Gate:
    `record_rate_44k_on_48k_device` (1024 device frames at 48 k -> 941).
    **THE BACKING DELAY D IS READ WITH THE SAME ANCHOR** (proposal 60 M11,
    QBX-415), through the same function: the recorder reads
    `SApplication::heardLatency()` once, `{output, backingDelay}`, into
    `outputLatencyProj` and `backingDelayProj`. By the run's first
    publication the transport edge (inv. 24) has published the plan the take
    runs under, so D is the one the performer hears; it is constant for the
    take, and a D change during it (constrain toggled, a latent track armed)
    moves the backing once (D12) but not the placement. The MIDI recorder
    follows the same rule (inv. 25). Gate: `record_heard_backing_delay` (an
    audio and a MIDI take while a 10240-frame instrument chain is monitored:
    placed 10240 earlier, `backingDelayFrames="10240"`, compensation -16064;
    with constrain on, as without the chain, -5824; constrain toggled during a
    take moves neither take).
    The INPUT term is read at `start()` (the take opens the input device
    itself) and is likewise not the recorder's own arithmetic: it IS
    `SApplication::inputLatencyFramesProject()`, the readout's conversion
    (inv. 36, QBX-417), measured equal to the recorder's former copy in every
    rate pairing before the merge.

23. **THE TRIM FLOOR IS THE TRANSPORT START, NOT THE RECORD START.** Design D6
    trims "frames captured before the transport start". That is the record
    start only when the take STARTED the transport; recording into a run that
    was already playing legitimately places audio EARLIER than the button
    press — that is what latency compensation IS — and trimming to the button
    press would throw the compensation away again. A Cubase-style catch range
    is NOT implemented.

24. **THE TRANSPORT EDGE IS LAST IN `start()`, AND AFTER `active_`.** Monitor
    Auto is "input while stopped OR RECORDING" for an AUDIO input (design D9;
    a MIDI input on Auto is live in every state since QBX-431, inv. 100), so
    the plan has to
    be built with `isRecordingActive()` already true or plain Play would take
    the input away from the take. And it goes through `setPlaybackRunning()`
    like any other transport start — the old path set `isPlaying_` directly and
    told neither the MIDI-out pump, nor the automation recorder, nor the live
    monitor.

25. **THE APP HAS ONE INPUT PUMP AND `SLiveMonitor` OWNS IT.** The bridge is
    the object that drains the input device's ring (design D7); monitoring pops
    its live ring through `SLiveAudioInputSource::pull` -> `pullLive`, and
    recording opens a capture SEGMENT on the same bridge with `beginCapture()`.
    `SAudioRecorder` BORROWS it — `acquireBridge`/`releaseBridge` is a hold
    count, and it is what stops `closeInputIfUnused()` pulling the device out
    from under a take when the last monitored lane disarms mid-recording. A
    record start while monitoring therefore does NOT gap the monitored signal.

    **EVERY ARMED TRACK OF A DEVICE SEES EVERY BLOCK: ONE PULL PER DEVICE PER
    BLOCK, FANNED OUT** (QBX-401). `pullLive()` is a POP, so it has one caller
    per block or the stream is SPLIT: until QBX-401 each armed track's
    `SLiveAudioInputSource` popped it, and two tracks armed on one device each
    heard part of the input (measured on main 43c8365d, test_autosaw.wav, RMS
    0.23096: same channels L 0.21556 / R 0.08290, different channels
    0.22608 / 0.04720, the second track silent in 17 and 21 of 23 blocks; the
    same while recording). `publishPlan()` now builds ONE `SLiveInputFanout`
    per bridge with the plan, and every source of that device reads it: the
    first source the pump renders in a block pops the block into the fan-out's
    planar scratch, the others read the same frames, each through its own
    channel mask. "First in a block" is a per-source SERIAL, not render order
    and not the block's position, so it survives a reordered plan and a
    repeated position. The resync's `discard()` (QBX-320/323) goes through
    the same gate: the pump asks every stream source to drop `owed`, and the
    device's one backlog is dropped once. All of it is pump-thread state built
    on the main thread with the plan, so the pump still allocates nothing and
    takes no lock (THREADING.md); the bridge and its contract are unchanged,
    and recording never went through `pullLive()` (the takes read the pages
    through each file's channel mask, and measured whole on main). Rejected:
    one read cursor per consumer inside the bridge, which would make the
    bridge thread track a consumer set that changes with every plan. Gates:
    `monitor_shared_input` (same and different channels, monitored stopped
    and while recording, and both takes; fails on main on the four monitored
    windows) and `monitor_shared_input_resync` (a forced catch-up with two
    tracks: the drift on both channels, and `assert-frozen-lane
    maxInputDiscardExcessFrames="0"` - what the bridge's ring lost to
    discards, `CaptureBridgeStats::liveDiscarded`, minus what the pump paid).
    The drift alone does not see a double drop: a stream ring emptied too far
    refills at the device rate, so the lag comes back and only an extra
    block of silence per resync remains. SABOTAGES, both biting: one fan-out
    per source (one pop per consumer, the old shape) fails both cases; the
    fan-out shared for `pull()` but `discard()` forwarded to the bridge per
    source fails only the resync case, on the excess (2048 = two catch-ups,
    each dropped twice).

26. **THE GROWING CLIPS ARE NOT ACTIONS; THE PLACEMENT IS ONE.** The clip that
    appears at record start is a direct model mutation, like auto-disarm: it is
    transient UI state that the one undoable step at stop replaces. At stop the
    growing clips are removed BEFORE THE PLAN AND THE SNAP (not merely "first"):
    `place-recording` would otherwise see them as covering columns and stack a
    take on them, and — since QBX-171 — the pass-wide snap of inv. 32 would see
    a growing clip's end, which trails the capture by up to one 100 ms tick, as
    an agreeing candidate on EVERY armed lane and snap to it, silently and
    non-deterministically. Then one macro of `place-recording` calls — one per
    armed track, one per LOOP PASS — is submitted, so a whole take is ONE undo.

27. **LOOP PASSES ARE ARITHMETIC, NOT WRAP DETECTION -- AND THE CYCLE REGION
    IS THE TAKE REGION.** The conversion is linear in capture frame, so the
    pass a frame belongs to is `floor((placement - loopIn) / loopLen)`; the
    recorder splits at those boundaries and emits one `place-recording` per
    pass, **all at the loop start and each one loop long**.
    `place-recording`'s own proposal-17 planner then turns pass 2 onto pass 1's
    column as a TAKE. A poll-based wrap detector could not see a wrap that
    happened between two 100 ms ticks.

    **THE `length` HALF OF THAT SENTENCE WAS MISSING FROM THE CODE UNTIL
    2026-08-23, AND THIS INVARIANT ALREADY SAID IT.** The recorder emitted a
    segment per WRAP PIECE at `cycleIn + inLoop`, so a performance recorded
    from partway into the cycle came back as consecutive FRAGMENTS stacked as
    "takes" in the tail of the region, plus an uncompable plain clip for the
    middle. Recording from the loop START -- the only shape the suite had --
    hid it completely, because there every pass is a whole one and its wrapped
    position IS the loop start. Reported from a real session; gated by
    `record_loop_late_start`.

    A pass that STARTS MID-CYCLE therefore carries a **NEGATIVE source
    offset**, which is leading silence (proposal 23), and one that ENDS early
    runs past the end of the capture, which is silence too: both halves of a
    partial pass are the same mechanism. `SPlaceRecordingAction` clamped that
    offset to 0, and that one line is what made a late pass inexpressible --
    see `objects/cut`'s own note.

28. **PUNCH IS A CLAMP, NOT A RACE.** The take ends once the placement passes
    the out point, and the placed span is then clipped to `[in, out)` however
    far past it the tick actually got — so the placed clip is exact to the
    frame. The project has ONE range, and since QBX-174 TWO flags decide what
    it means to a take, through `srecrange::resolve()` (`srecordrange.h`),
    which both recorders and the transport readout call: Cycle on + a valid
    range = the LOOP, whatever Punch says (cycle wins, and the readout shows
    `Range: loop (punch overridden by cycle)`); Cycle off + `Punch` on + a
    valid range = the PUNCH region; anything else records normally. A VALID
    range is `rangeValid` AND `rangeEnd > rangeStart`, from the PROPERTIES,
    and since QBX-350 that is also the range the arranger draws (inv. 68): a
    NEW project's bars 5-9 are STORED when it is created
    (`srangeseed::seedInto`), and the view shows nothing the properties lack.
    *(Correction, 2026-12-02, QBX-174: until then a valid range with Cycle off
    punched by itself -- "one range, two readings, no second UI" -- so a range
    set for a render turned the next take into a punch nobody asked for and
    nothing showed why. Punch is now an explicit opt-in, the project property
    `punch` (read default off, so every older project loads with it off),
    toggled by the palette's P button beside Cycle through an UNDOABLE
    `set-property`, unlike Cycle's own non-undoable toggle.)*

29. **THE RECORDING DIALOG IS NON-MODAL AND POLLS.** It used to `exec()` inside
    the record-button handler, blocking the whole app for the length of a take.
    It now shows, polls `SAudioRecorder` at 10 Hz, follows a stop that happened
    anywhere else (a punch-out, the record button again), and stops the take
    when closed.

30. **THE GROWING CLIP NEVER OVERSHOOTS THE CYCLE REGION, AND `reseatClips_()`
    IS THE RECORD-START ANCHOR ONLY** (fix/loop-behaviour, issue g,
    2026-08-23). `cycleIn_`/`cycleOut_` were read once at `start()` and never
    consulted again while growing — `poll()` set `a.cut->setDuration(shown)`
    from the UNWRAPPED total, so a loop take's preview grew past the cycle's
    own end for as long as the take ran, visually "shooting over" the loop
    onto the track beyond it (a real user report). `poll()` now applies, LIVE,
    the SAME pass arithmetic `commitPlacement_()` already applies once at
    `stop()` — `loopLen = cycleOut_ - cycleIn_`, `rel = (firstPlace + shown) -
    cycleIn_` clamped to ≥ 0, `inLoop = rel mod loopLen` — so at every instant
    the growing clip shows exactly what the CURRENT pass would commit if the
    take stopped right now: anchored at `cycleIn_`
    (`a.link->setStartTime(cycleIn_)`), its duration `inLoop` (never exceeds
    `loopLen` by construction of a modulo), and its content window
    (`a.cut->setStartOffset(...)`) reading the tail of the capture — a
    possibly-NEGATIVE offset for a pass that started mid-cycle, i.e. leading
    silence, exactly the mechanism invariant 27 above already established for
    the COMMITTED path. Reachable only once `placement_.anchored` (there is no
    `firstPlace` before that); before the anchor a cycling take grows plainly,
    same as the non-cycle path.

    `reseatClips_()` — the record-start anchor — now REFUSES while `cycle_` is
    set: it used to unconditionally reseat every growing clip to
    `placementFrame(trimmed_)` on the anchor tick, which for a LATE-STARTING
    pass (recording begun partway into the cycle, invariant 27's shape) put
    the clip at the record-start position and left it there for the WHOLE
    take — `poll()`'s cycle branch is what reseats to `cycleIn_` instead, on
    the very first post-anchor tick, before any wrap has even happened.

    `cycleIn_`/`cycleOut_` are read ONCE and never refreshed while a take is
    in flight, matching this class's existing policy for `punchIn_`/
    `punchOut_` (see their own header comment): a cycle-marker edit mid-take
    must not move the goalposts under a take already running.

    **The committed take is untouched by any of this** — `commitPlacement_()`
    reads only `placement_`, `trimmed_`, `content_->availableFrames()` and the
    cached `cycleIn_`/`cycleOut_`, none of which this touches; the growing
    clip is always REMOVED before the real segments are placed
    (`removeGrowingClips_()`, invariant 25). Gates:
    `record_loop_overshoot.qxa`, `record_loop_overshoot_late_start.qxa` —
    both watched failing pre-fix, on `maxDurationFrames` (a new, tolerance-0
    upper-bound attribute on `assert-recorded-clip`, testkit/CONTRACT.md) and
    `startFrame` respectively — plus `record_loop_takes.qxa`,
    `record_loop_late_start.qxa` and the rest of the L3b suite staying green
    with their exact pre-existing measured numbers (proof the COMMITTED
    shape did not move).

31. **`setPlaybackRunning(true)` RE-SYNCS THE SPEAKER'S CYCLE STATE FROM THE
    PROJECT BEFORE STARTING OUTPUT** (fix/loop-behaviour, issue h,
    2026-08-23). `SMainWindow::syncCyclePlayback()` pushes
    `Cycle`/`RangeStart`/`RangeEnd`/`RangeValid` to `twSpeaker::setCycle()` on
    every property change AND again immediately before its own Play-button
    handler calls `startOutput()` — but this function, the ONE entry point
    every PROGRAMMATIC transport start goes through (`toggle-playback`,
    `record-start`, the count-in/pre-roll preamble), only ever relied on the
    property-change push. That push silently no-ops whenever
    `SApplication::getSpeaker()` answers null at the moment the property is
    set, which a headless `--test-case` run hits on the FIRST `cycle-enable`
    of the process — so `cycle-enable` followed by `toggle-playback` left
    `twSpeaker`'s cycle atomics at their construction-time `false`/0/0 no
    matter what order the properties were set in, and the engine
    `startOutput()` was about to create never saw the loop region at all. A
    real Play BUTTON click was never affected (`SMainWindow`'s own re-sync
    covers it); every testkit-driven and every recorder-driven transport
    start was. Found only because `qxa.playback_loop_wrap_continuity`
    (tw303a/playback/CONTRACT.md) could not get `AudioEngine::cycleEnabled_`
    to read true through `toggle-playback` by ANY property-setting order —
    confirmed by instrumenting `twSpeaker::setCycle()` directly and observing
    it was never called at all. Fixed by reading the same four properties
    `syncCyclePlayback()` reads and calling `t3Speaker_->setCycle()`
    immediately before `beginRun()`/`startOutput()`, so every programmatic
    start now gets the same guarantee the GUI path already had.

32. **THE PASS IS SNAPPED TO AN EDGE THE ARMED LANES AGREE ON, OR NOT AT ALL**
    (plan 53 §3.5, QBX-171). `snapPassWide_()`, called from
    `commitPlacement_()` after `removeGrowingClips_()` and before the segment
    plan, rounds a PLAIN pass's `a` and `b` — separately — to a child edge
    within `N = max( one device buffer, 10 ms )` in project frames, and only
    when EVERY candidate within `N` is the same frame. `N` is a constant in
    `SAudioRecorder` and never a setting: a user who could widen it could make
    the snap swallow real material.

    Three things this is, and is not:

    - **UNANIMITY, NOT NEAREST.** A candidate set that disagrees means the
      armed lanes hold different material there, and snapping to one lane's
      edge would move the recording relative to the others — a multi-track
      pass was played together and must stay sample-aligned with itself.
      Better a 144-frame sliver on every lane than a 144-frame SKEW between
      them. Both answers are logged, and they are different answers:
      `[REC] snap a by -144 to 388800 (2 candidate(s) agree)` versus
      `[REC] no snap for a: candidates 388800, 389088`.
    - **IT MOVES THE WINDOW, NEVER THE FILE.** `a` later by Δ is
      `srcOffset += Δ`, `a` earlier is `srcOffset -= Δ` — into the pre-roll
      handle the trim left, or, when the handle is shorter than Δ, into at
      most `N` frames of leading silence, which is a negative source offset
      and legal since proposal 23. The material the window no longer shows is
      still in the file and Alt-slip reveals it.
    - **PUNCH AND CYCLE ARE NOT SNAPPED.** Those spans ARE the markers, which
      are exact already, so `snapDeltaA()` reports 0 for them.
    - **A SNAP MAY NEVER EMPTY THE PASS.** `a` and `b` are decided
      independently, so on a pass shorter than `N` an agreeing edge near `b`
      can sit at or below the snapped `a` — the segment would be dropped for
      having no length and the recorded audio would be gone. The `b` snap is
      refused in that case and logged; a sliver is the lesser answer, losing a
      take is not an answer at all.

    **It breaks an identity the suite relied on, which is why `snapDeltaA()`
    exists.** `assert-recorded-clip` checks, on every plain single-pass take,
    that the clip's link start equals `placementFrame( trimmedFrames() )` —
    the one assertion that catches a placement term reported correctly and
    never applied. A snapped pass lands deliberately elsewhere, so the check
    now expects `placementFrame( trimmed ) + snapDeltaA()`. Without that term
    every snapped take would fail there, and a case whose landing happens to
    come within `N` of a neighbouring clip's edge would fail INTERMITTENTLY.

    Gated by `record_snap_pass_wide` (snap earlier to a shared clip END, snap
    later to a shared clip START) and `record_snap_disagree` (288 frames apart,
    no snap, announced). Both begin from a STOPPED transport, which is what
    pins the landing to the locator exactly: from a running one the landing
    jitter is thousands of frames, far more than `N`, so no running-transport
    case can tell a snap from the jitter.

### Known limitation: a record stop STOPS the transport

`stop()` ends the transport and returns the playhead to the record start,
whatever the take was recorded into. That is right when the take STARTED the
transport, and it is what the previous (modal) implementation did; it is not
what a punch drop-out should do to a run that was already playing, where a
reference DAW keeps rolling and leaves the playhead alone. Changing it is a
transport-behaviour decision beyond L3b's brief and it interacts with
`toggle-playback`'s handling of a redundant Play, so it is recorded here rather
than guessed at. The trim floor already distinguishes the two cases
(`wasPlaying_`), so the information a fix needs is present.

## Live instruments (proposal 21 L2, design D2/D4/D8/D9)

19. **A MIDI-armed track contributes its CONSUMER to the closure, not itself.**
    `sliveplan::midiConsumerFor` walks the routing UP the way
    `STrack::eventFeed()` walks it down: a track that holds an instrument
    consumes the events, otherwise they go to the parent iff the track bubbles
    them up. So an armed CHILD of a folder drum machine is a MIDI SOURCE while
    the FOLDER is the live instrument and the thing that leaves the frozen sum —
    the child stays in it, because its own clips must keep playing (design
    section 3 case (iii)). A MIDI track whose notes would reach NO instrument
    is deliberately not a source at all: excluding it would trade the
    arrangement for silence.

20. **`setLiveEventSource` is the SECOND source, never a `setEventSource`
    swap, and never a member of `eventFeed()`** (design D2). The feed is
    re-applied by `STrack::syncInstrumentSlot()` from adopt / insert / remove
    and would silently overwrite a live source; `setEventSource` also clears
    continuity and bumps the param epoch, which an arm must not do per call;
    and the feed is ALSO read by `SMidiOutPump` and `assert-midi-events`, while
    a ring-draining `collect` has exactly ONE legal reader. The arrangement's
    feed is untouched by an arm.

    ARM order: `retireComponentNodes` → `setLiveOwned(true)` →
    `attachLiveEvents` → wire the exclusion → `flipEpoch` → publish →
    `requestReposition()` + `requestLiveChase()`. Installing the source BEFORE
    ownership would let a freeze worker collect the ring.
    AMENDED BY QBX-451 (2026-12-18): wire the exclusion → `retireComponentNodes`
    → `setLiveOwned(true)` → `attachLiveEvents` → `flipEpoch` → ... (inv. 12's
    amendment, inv. 104). The source still goes on only after the ownership.

    DISARM order (the mirror, and inv. 13's rule holds unchanged):
    `detachLiveEvents` (all-notes-off flush → `setLiveEventSource(nullptr)` →
    thru off + `panic()`) → `setLiveOwned(false)` (which forgets continuity) →
    un-wire → `flipEpochPrime` → the tail plan. The flush is best-effort within
    the blocks the pump still renders; what GUARANTEES no hanging voice is the
    hand-back itself, because the freeze path's first render resets every
    instance.

21. **A live source is keyed by its CONSUMER and is never rebuilt on a
    republish.** Two armed children bubbling into one folder instrument share
    ONE source and therefore one ring, which is also the only shape an SPSC
    ring allows. It holds the ring cursor and the HELD-NOTE TABLE, so
    rebuilding it under a finger would drop the note being played;
    `attachLiveEvents` therefore prunes and adds, and touches nothing that is
    already correct.

22. **`SMidiInputHub` owns every open input port and never closes one until
    teardown.** Opening a MIDI device is not free and a disarm/arm cycle must
    not drop it — but the load-bearing reason is that
    `CaptureMidiInput::inject()` is a NO-OP on a closed port, so closing one on
    disarm would silently swallow a script's events between two phases of a
    case. Its enumeration probe is constructed FIRST, before any listening
    port, so a listening port is always the newer `CaptureMidiInput::active()`
    and a headless injection reaches the port the live lane drains. The
    computer keyboard is opened EAGERLY at construction: it is in-process, and
    the piano-roll dock has to be able to play it before any track is armed.
    `recorderSink()` is L4's hook and is spelled out now so the shape is fixed
    before there is a second consumer to argue with.
    *Corrected by QBX-386 (inv. 95):* no CONSUMER closes a port, but the hub
    itself closes one whose DEVICE went away and re-opens it, under the same
    entry and fan-out, when the device is back; a port that fails to open is
    kept and re-tried instead of being refused for the process.

23. **MIDI-thru shares the sequenced feed's scheduler, and disarm PANICS it.**
    Two schedulers on one port would be two threads racing one device, and
    thru and playback have to interleave on the wire in the order the events
    happened; they do not collide because they use different RINGS (inv. 21 of
    tw/devices). The thru port is the ARMED track's `midiOutPort`, falling back
    to the consumer's — the folder-drum-machine shape, where the child has no
    port of its own. A key held when the user disarms is otherwise a stuck note
    on their hardware synth, which is the one failure mode a performer never
    forgives.

24. **A LIVE LANE DROPS BLOCKS UNDER LOAD, AND 1024 FRAMES IS THE BOUND.** The
    RT sums a ring entry only when its stamp matches the frame it is delivering
    (design D2); a miss is SILENCE plus `twLiveMixRing::misses`, and that
    silence is ONE DEVICE BLOCK wide by construction. Measured at
    `SMARAGD_REVAL_WORKERS=8` - eight revalidation workers plus the readahead
    against a pump that must wake every ~21 ms - the live lane misses a block
    in roughly 2 runs in 25. A case that asserts a sub-block gap on a
    PUMP-rendered window is therefore asserting something the design does not
    offer: `live_instrument_disarm_playback` was 46/50 until its 512-frame
    bound moved to the FROZEN window, where it is deterministic and reads
    exactly 0.040405 with a gap of 1 frame on every run. 1024 is the same bound
    L1b's own live cases already carry.

## MIDI recording (proposal 21 L4 = 37 P8b, design D6/D8/D9)

25. **`SPlayheadClock` is THE host-time <-> project-frame conversion, and there
    is exactly one of it.** `SMidiOutPump` asks it forward ("what host time is
    frame F heard at?") to schedule a message; `SMidiRecorder` asks it backward
    ("what frame was being heard when this byte arrived?") to place a recorded
    note. It is the pump's own anchor discipline moved out unchanged:
    re-anchored on every position PUBLICATION rather than every position CHANGE
    (the two differ exactly once, at the start, and that is the time that
    matters - measured: anchoring on a change put the first note of a run 59 ms
    early), the publish-lag correction (`twSpeaker` publishes AFTER the pull, so
    the frame just delivered is `P - bufferFrames`), the HEARD-latency term
    through `heardLatencyFrames()` (the device latency plus, since proposal 60
    M11, the live lane's backing delay D: inv. 6), and the GUARD on the first anchor of a run
    (a locate is published by the UI thread before the engine's seek lands, and
    anchoring on that publication would put a whole window in the past). A
    second implementation of any of that would be a second set of corrections to
    keep in step.
    **Which heard latency each consumer passes** (proposal 60 M11): the MIDI-out
    pump passes `heardLatencyFrames()` fresh on every publication, so MIDI out
    moves with the backing when D changes; the MIDI RECORDER passes the value it
    read with the take's FIRST anchor and keeps it for the take
    (`SMidiRecorder::takeHeard_`, `describe()`'s appended `heard= backingDelay=`),
    inv. 22's rule for the audio placement. Its messages are mapped at the stop
    through the LAST anchor, so a clock that followed D would map the whole take,
    the notes played before a change included, at the new D, and an audio and a
    MIDI take of one press would disagree. Gates: `record_heard_backing_delay`
    (the MIDI half; and constrain toggled after the notes: still placed with
    D), `heard_position_backing_delay` (MIDI out 10240 later while the chain is
    monitored, on time with constrain on).

26. **`SMidiRecorder` maps NOTHING on its tick.** The 20 ms poll pops each
    port's recorder ring into a buffer of `{hostTimeNs, bytes}` and offers the
    playhead to the clock; the model is touched only at the stop, inside one
    undo macro. That is what makes the mapping RETROSPECTIVE by construction
    rather than by a special case: a take begun from a stopped transport
    captures its first messages before the RT has published anything, and
    backward extrapolation on a clock linear in host time is exact. The
    conversion, in one line:

        projectFrame(msg) = clock.frameAtHostNs(msg.hostTimeNs) - inputOffsetProj

    `frameAtHostNs` already answers "the frame being HEARD", so there is no
    separate output-latency term here - design D6's derivation, that the
    performer plays to what they hear. `inputOffsetProj` is the port's
    `midi/inputOffsetMs` and its sign is the app-wide one: POSITIVE = EARLIER.

27. **The split between the two recorders is by TRACK INPUT, never by two
    record buttons.** `SApplication::startRecording()` runs both: an armed track
    whose `trackInput` is `midi:`/`keyboard` belongs to `SMidiRecorder`, every
    other armed track to `SAudioRecorder` (`collectArmed` in each filters on
    `hasMidiTrackInput()`, in opposite directions). Without that filter a
    MIDI-armed track would be given an audio WAV sink and a growing audio clip
    out of an input device it never asked for.

    ORDER, and it is load-bearing: the MIDI recorder starts FIRST and does not
    touch the transport; the audio recorder starts second and owns the transport
    edge whenever it has a take of its own; only a MIDI-ONLY run starts the
    transport from `startRecording` itself. Monitor AUTO is "input while stopped
    OR RECORDING" for an audio input (design D9; a MIDI input on Auto is live
    in every state, inv. 100), so `isRecordingActive()` has to be true before
    the live plan is rebuilt by that edge - which is why the MIDI half sets its
    `active_` before anything transport-shaped happens.

    At the stop the MIDI recorder commits FIRST, while the transport is still
    running: its anchor is only valid while the RT thread is publishing.

    **THE MODE COMES FROM THE PROJECT, resolved per armed lane** (plan 53 P3,
    QBX-181): `srecmode::resolveMode` — the lane's own attribute, else its
    nearest ancestor folder's, else the project's — which is the same resolver
    `SAudioRecorder` asks, and the recorder submits `place-midi-recording` with
    the answer because `objects/midi` may not reach `objects/track`. It used to
    read `SOpt::MidiRecordMode` directly, in proposal 21 L4's own three-value
    vocabulary (`new-take | overdub | replace`), so the MIDI half of a press
    could disagree with the audio half about the mode of the same gesture and
    `takes-split` was unreachable for MIDI. The INI key keeps its old job,
    seeding a BRAND-NEW project (`srecmodeseed.cpp`); `SMidiRecorder::mode()`
    reports the PROJECT-level answer, which is what `describe()` and
    `assert-midi-recorded mode=` are about.

    **AND THE MIDI RECORDER PUNCHES OUT ON ITS OWN TICK** (plan 53 P3), as the
    audio one does, reading the project's one range with Cycle OFF (and, since
    QBX-174, Punch ON) through its own `punchRegion_` — the same readings of
    one marker pair, and necessarily the same, because one press drives both:
    both recorders ask `srecrange::resolve()`. It had no punch at all
    before, and the cost was not a missing feature but a LOST TAKE: the audio
    half's punch-out stops the TRANSPORT while this recorder kept running to the
    `record-stop`, so its final poll re-anchored `SPlayheadClock` from a dead
    clock, every captured host time mapped to a NEGATIVE frame and `stopFrame_`
    read 0 — `passEnd` was then 0, every note was outside its own pass, and the
    whole take was dropped (measured: `msgs=8 placements=0 passes=0 notes=0
    clamped=4`, on every run). Under a punch the pass window is the MARKERS
    exactly, not `stopFrame_`, which is what punch means and what makes the two
    halves of one press agree on the bars. `stopping_` guards the out point
    against re-entering `stop()`, which runs `pollFinal_()`, which calls
    `poll()`, which is where the test lives.

    A PUNCHED mixed press used to cost TWO undo steps for that reason: each
    recorder ends on its own clock — the MIDI one when the PLAYHEAD passes the
    out point, the audio one when its recorded MATERIAL does, one input latency
    later — and each committed on its own tick, in two re-entrant scopes that
    never overlapped. **Since QBX-190 a punch-out ends the CAPTURE only**
    (`endCapture_()`, phase 1 of either recorder's stop) and leaves its take
    PENDING; it then calls `SApplication::recorderPunchedOut()`, which waits
    while any recorder is still capturing and, once none is, runs
    `stopRecording()` — so every half commits in one scope, as for a
    `record-stop`. Neither clock moved: only when the commits run. The
    transport and the locator are the PRESS's too, so a MIDI-only punch now
    gives the transport back (it used to commit and leave it rolling).
    `record_mixed_band_punch` asserts one step from the master and
    `record_punch_one_undo` from an arrangement tab and for the MIDI-only
    punch.

28. **The recorder's ring is a SECOND consumer of the fan-out, and the live
    lane's is untouched.** `SMidiInputHub::recorderSink(port)` mints one sink
    per PORT and keeps it for the process (design D8: the device thread writes
    one ring per consumer, so SPSC stays SPSC). Two armed tracks on one port
    SHARE that sink, because a ring has exactly one consumer; the per-track
    channel filter is applied when the buffer is read, not when it is filled.
    At a record start the ring is DRAINED, never `clear()`ed - `clear()` is only
    safe while the producer is known to be idle, and a performer's finger is not.

    **THE DRAIN HAPPENS WHERE THE BUTTON IS, WHICH IS NOT ALWAYS WHERE THE TAKE
    IS** (QBX-213). With a count-in or a pre-roll in front of it, the record
    GESTURE is at `startRecording()` and the take is at the far end of the
    preamble, so `SMidiRecorder::beginPreCapture()` acquires the sinks and
    drains them THERE - whatever is in the ring at the instant the button goes
    down really is from before it - and what arrives during the click is KEPT,
    with `start()` harvesting it instead of draining. That buffer is what this
    invariant's "mints one sink per port and keeps it for the process" was
    always for; the two halves of design D8 had contradicted each other in
    writing, the hub's header calling the ring "exactly the retrospective-
    capture buffer L4 wants to keep" while `start()` threw it away saying the
    retrospective path "is not implemented".

    THE COST OF NOT DOING THIS was a note the performer played and the take did
    not have, and it was lost TWO different ways, which is why the symptom
    looked intermittent: on the FIRST take of a session no recorder sink
    existed while the click ran (it is minted on first ask, and the first ask
    was `start()`), so the fan-out had nowhere to put the message and NOTHING
    logged the loss; on every later take the sink existed, filled, and the
    drain discarded it at TW_LOGD. Measured both ways before the fix.

    `beginPreCapture()` does NOT make the recorder active: `isActive()` stays
    false, so `isRecordingActive()`, the monitor state (design D9) and the
    transport edge are untouched until `startRecordingNow_()`. It is a buffer
    filling, not a take running. A CANCELLED preamble drops the buffer
    (`cancelPreCapture()`), or it would leak into the next take.

28a. **A CAUGHT NOTE IS SHORTENED, NEVER MOVED, AND IT IS CAUGHT ON TWO
    CONDITIONS** (QBX-213). `midi/recordCatchRangeMs` (0..1000, default 100 -
    Cubase's own number for the same preference, and comfortably under a beat)
    says how far before the take's start a note may have begun and still
    belong to it. A caught note is clamped to the start and KEEPS ITS END.
    Both conditions have to hold, and a gate exists for each in isolation
    (`midi_count_in_catch` sections 1 and 2):

    - it began no earlier than the range. Beyond that it was a note played
      during the click rather than at the top of the take, and mashing it onto
      beat 1 is worse than dropping it;
    - it is still SOUNDING when the take begins (`endF > ps`). A note that
      began AND ended during the click was never an anticipation of the
      downbeat - both its ends would clamp to the same frame and store a note
      of ZERO LENGTH the performer never played.

    THE RANGE APPLIES ONLY TO WHAT THE PREAMBLE CAPTURED. A note captured
    inside a running take keeps the older, unbounded clamp, because that one is
    latency compensation rather than anticipation - a punch-in's lead-in has
    always clamped to the in point, and QBX-213 did not widen that.

    **A CONTROLLER IS NOT BOUNDED BY THE RANGE AT ALL**, and that asymmetry is
    deliberate. A CC, a bend or a program change is the instrument's STATE, not
    an event: a sustain pedal pressed during the count-in and still down at the
    downbeat belongs to the take, and dropping it would record the take with
    the pedal up while the performer's foot is on it. Notes are events, and an
    event mashed onto beat 1 is audibly wrong.

    `describe()` reports `pre=<n> uncaught=<n> catch=<frames>` beside
    `clamped=<n>`, so a case can assert the MECHANISM and not just its result -
    which is what separates "the range refused it" (`uncaught=1`) from the
    defect this invariant records (`uncaught=0 pre=0`, nothing captured it).

    A retrospective `place-retro-midi` (design D8) - keeping what was drained
    at the button itself, with no preamble in front of it - is still not
    implemented.

29. **Loop passes are ARITHMETIC on wrap-counted frames**, exactly as they are
    for audio: `floor((f - loopIn) / loopLen)`, never wrap detection, because a
    20 ms poll cannot see a wrap between two ticks. The tick folds
    `iteration * cycleLength` into the clock's anchor so every frame the
    recorder computes is unwrapped and monotone. **Every pass is PLACED AT THE
    LOOP START** - `passStart(pass)` is unbounded (pass 2 of a 2 s cycle starts
    at 192000) and placing there would put pass 2 three loops to the right
    instead of stacking a take on pass 1's column.

30. **A note still held at the stop is CLOSED at the stop frame, and a note
    whose mapping lands before its pass is CLAMPED into it, never dropped.** A
    recording with an unterminated note is not a recording; and being early is
    the NORMAL case for the first messages of a take begun from a stopped
    transport, exactly as being late is the normal case for a live event
    (`twLiveEventSource`). Both are counted (`clampedNotes()`), not silent.

31. **ALL-NOTES-OFF ON STOP IS NOT SENT FROM THE RECORDER.** Closing the held
    notes in the RECORDING is its half. The sounding half already has two
    owners: `SMidiOutPump::stop()` panics every MIDI-out port its run used, and
    L2's `detachLiveEvents` flushes the live source's held-note table at disarm.
    A third flush would be a duplicate all-notes-off on the user's hardware, and
    the recorder is not the thing holding those notes.

32. **THE METRONOME IS A LIVE LANE, AND A LANE EXISTS IFF `armed u monitor u
    METRONOME`** (proposal 21 L5, design D1/D9). The click joins the plan as a
    SYNTHETIC track at the output — no `STrack`, no processors, unity gain,
    identity map — carried on `SLiveClosure::metronome`, a FLAG rather than a
    member. That is what leaves the entire arm/disarm protocol untouched:
    nothing is retired, nothing is live-owned, no plug is nulled, so a
    metronome-only lane cannot change one byte of what the frozen graph
    produces.

    Three consequences that are easy to get wrong and were:

    - **A metronome-only lane leaves through NO DISARM PATH.** `leaving` is
      empty because it owned no track, so `finishDisarm()` never runs and the
      pump would keep clicking off the old plan forever. `refresh()` stops the
      pump, drops the source and closes the lane in the `want.empty()` branch.
      Before L5 an empty live set could only be reached by a track LEAVING, so
      the path did not exist.
    - **No exclusion means no epoch gate.** `flipEpoch` exists so the RT does
      not sum a ring entry onto a root page that still CONTAINS the armed track.
      A lane with no track members bumped nothing, so `publishPlan` passes 0 —
      otherwise the click would be gated off until an unrelated re-freeze
      happened to land.
    - **It must not open the microphone.** `SLiveClosure::needsInput()` (the
      SOURCES, not `empty()`) is what `closeInputIfUnused` and `acquireBridge`
      ask, or a click-only lane would hold the input device and push into a live
      ring nobody pops.

33. **COUNT-IN AND PRE-ROLL ARE TRANSPORT BEHAVIOURS AROUND THE RECORDERS**, and
    they live in `SApplication` because neither recorder owns the transport on
    its own (proposal 21 L5). THE READING TAKEN, stated once here:

    - **Count-in**: the click plays for N bars BEFORE the record position while
      the transport is STOPPED. THE PLAYHEAD DOES NOT MOVE. Recording then
      begins AT THE LOCATOR, so the placed clip lands exactly where it would
      have without a count-in and the capture holds N bars of clicks before it.
      That is Cubase / Logic / REAPER. The rejected reading — roll the count-in
      bars ON the timeline, so the take lands N bars later — makes a preference
      silently move the user's recording.
    - **Pre-roll**: the transport STARTS N bars before the locator and rolls
      through them, so the arrangement is heard running up to the entry, and
      recording begins when the playhead reaches the locator. The take is
      recorded into a run that was already playing, so `SAudioRecorder` sees
      `wasPlaying_` and nothing is trimmed — which is what latency compensation
      IS, and is why a pre-rolled take lands a few thousand frames BEFORE the
      locator while a counted-in one lands exactly ON it.
    - They compose: the count-in counts, then the pre-roll rolls.
    - **MIDI IS CAPTURED THROUGHOUT BOTH** (QBX-213, invariants 28 and 28a):
      the performer is playing to the click, and the record gesture was the
      button, not the recorder's own `start()` at the far end of the preamble.

    Neither is offered while the transport is ALREADY running: punching in while
    the tape rolls has no count-in in any DAW, and a pre-roll would mean seeking
    backwards under a running take.

34. **THE COUNT-IN ENDS ON DELIVERED FRAMES, NOT ON A TIMER**, and the click
    grid is anchored AT the record position (proposal 21 L5). Two things the
    obvious implementations get wrong:

    - `twLiveMixRing::framesDelivered()` is the clock. While stopped there is no
      engine clock at all, and a `QTimer` of the count-in's DURATION would
      measure the Windows scheduler against a grid the gate asserts to 38
      frames. A wall-clock WATCHDOG still exists, at twice the preamble plus two
      seconds, because a device that never opens delivers no frames and a
      transport that never starts is a hang.
    - The grid counts FORWARD from the locator. Running the pump's virtual
      counter BACKWARDS from `locator - N bars` was the first design and is
      wrong: at a locator inside the first N bars it produces NEGATIVE
      positions, and `twlive::gateEpoch` discards a ring entry stamped below
      zero as an unwritten slot — so a count-in at bar 1, the commonest case
      there is, would have been silent.

35. **THE CLICK STOPS BEFORE THE TRANSPORT STARTS; THE LANE STOPS AFTER**
    (`SLiveMonitor::muteCountIn`, proposal 21 L5). Both orders are load-bearing
    and both were paid for by a failing gate:

    - the click has to stop FIRST because the count-in grid is in the
      ARRANGEMENT's position domain, and the transport start repositions the
      pump back to the locator — which re-renders the count-in's first beat.
      Measured as a fifth, accented click after a one-bar count-in;
    - the lane has to survive because dropping the last live lane calls
      `twSpeaker::closeLive()`, which CLOSES the device while the frozen lane is
      still stopped; the transport start would then re-open it, and the capture
      backend clears its recording at device start — taking the whole count-in
      with it.

    So `muteCountIn()` closes the click's range to zero length and keeps the
    source in the plan; `endCountIn()` drops the lane once the take is running,
    by which time the frozen lane is holding the device.

36. **THE LATENCY READOUT DESCRIBES THE DEVICES, NOT THE PLAYHEAD** (proposal 21
    L5, design D5). `SApplication::outputLatencyFramesProject()` is the device
    term of the heard conversion WITHOUT its "only while playing" gate
    (`heardLatencyFrames()`, which was `meterLatencyFrames()` until proposal 60
    M11 added the backing delay D beside it, inv. 6). The gate belongs to the
    COMPENSATION — shifting a position nobody is playing is meaningless — and
    not to the READOUT, which has to show a number the moment a device opens,
    including when arming opens it with the transport stopped. `latencyReport()`
    reads the input side off the open `CaptureBridge` through
    `SApplication::inputLatencyFramesProject()`. The bridge DELIVERS at the
    target (project) rate, but the latency it REPORTS is the input device's
    own, in DEVICE frames at `inputRate()`, so the input term is rate-scaled
    (`projectRate / inputRate`) exactly as the output term is. That function is
    the ONE input-latency conversion: the audio recorder's placement reads it
    too, so the readout and the input term a take is placed with cannot
    disagree. Until QBX-417 this sentence said the reported latency was already
    in project frames; it was not, and with a 44.1 k input in a 48 k project
    the readout showed 4800 while the take was placed with 5224. Gate:
    `record_rate_input_readout` (1001 device frames at 48 k -> 920 at 44.1 k,
    on the readout and on the placement).

    **THE PLUGINS' LATENCY IS COMPENSATED, AND THIS READOUT DOES NOT SHOW IT**
    (proposal 60; this said "plugin delay compensation is out of scope" until
    M10). The frozen graph aligns every path and is read ahead by
    path(root) (M4-M8), and since M10 (QBX-414) the live lane delays the
    BACKING by its latest live path D, so a track monitored through a latent
    chain is heard with what it is played against -- unless "Constrain delay
    compensation" is on, when the backing is not delayed and the monitored
    input is heard late by its chain (inv. 97, 98). Neither changes the
    devices' round trip this readout reports; its tooltip says which way the
    plugins' latency is being paid now. What IS heard - out + D - is what
    the meters, the drawn playhead, the MIDI clock and the take's placement
    follow (proposal 60 M11, inv. 6, 19, 22, 25); the readout keeps the
    devices' number.

37. **"CLICK WHILE RECORDING" (`SOpt::ClickWhileRecording`) IS A SECOND GATE ON
    THE CLICK, NOT A REPLACEMENT FOR THE METRONOME SWITCH** (proposal 21 L5
    follow-up, the metronome button's right-click menu). `sliveplan::
    metronomeWanted` reads it fresh on every `SLiveMonitor::refresh()`:

    ```
    if( countIn )      return true;
    if( !metronomeOn ) return false;
    if( recording )    return clickWhileRecording;
    return playing;
    ```

    `recording` is checked, not `playing || recording` as before this option
    existed — recording implies the transport is running, so an `||` would
    make the checkbox unable to silence a take. Plain playback (not recording)
    is unaffected by the flag either way, and a count-in still overrides
    everything (invariant 33 above): it is not "recording" yet — the playhead
    has not moved.

    Being a per-USER `SSettings` key, not a project property, it raises no
    `propertyChanged` the way `SProjectProps::Metronome` does (`SApplication`'s
    ctor wiring) — so the menu's checkbox calls `SApplication::
    liveLanesChanged()` itself after writing it, the same call the metronome
    switch's own signal handler makes, or a live lane already up would not see
    the change until its next unrelated rebuild.

    "Count in while recording", the menu's other item, is deliberately NOT a
    second SOpt key: it is a convenience on/off toggle over the SAME
    `SOpt::CountInBars` the Options dialog's spinbox edits, because 0 already
    means "off" everywhere that key is read (this invariant's `countIn` term
    included). `SMainWindow` remembers the last non-zero bar count in-memory
    (`metronomeLastCountInBars_`) so unchecking then rechecking restores it;
    falling back to 2 bars if nothing was stashed this session is the "or
    default" the feature was specified with, not an oversight — it is NOT
    persisted across a restart.

    Gate: `metronome_click_while_recording.qxa` (a take with the flag at its
    default reads clicks; a second take with it off reads none, while the
    project's own metronome switch stays ON throughout — the whole point is
    that the second take is silent because of THIS option). **NOT gated:** the
    context menu itself — there is no testkit verb for a context menu anywhere
    in this repo.

## NassauDigital is registered by the composition root (proposal 56 Q0)

`SApplication::initPluginRegistry()` calls
`audio::registerNassauDigital( audio::pluginRegistry() )` FIRST, before the
cache path, the search paths and the first scan. The registry cannot name
tw/sampler (tw/sampler depends on tw/plugins), so the instrument is handed in
by this explicit call and by nothing else — never by a static initializer
(proposal 56 invariant 2; tw/plugins CONTRACT inv. 1). Every `--test-case` run
comes through here, which is what lets a `.qxa` say
`insert-plugin format="tw" uid="tw.native.nassaudigital"` with no ceremony
(`qxa.sampler_q0_engine_seam`). The edge is shell -> tw/sampler in
`check_layering.py`'s APP_ENG.

**Its model is joined to the slot here too (Q1, QBX-253).**
`objects/sampler` keeps the rank of `objects/midi` and may not name
`objects/track`, and the slot may not name the sampler (proposal 56 Q-6,
answered 2026-10-27: "the shell installs the slot's instance initializer as a
hook"). Right after `registerNassauDigital()`, `ssamplerwiring::install()`
installs the hooks that join them, and nothing else:

- `ssampler::setResolver` — a sampler verb's `trackPath` (+ the action's
  `pathRoot`) and `slotIndex` become the slot's `SSamplerProgram`, through
  `splacements::laneBySpec`, the track's chain and the slot; refused unless the
  slot hosts `tw.native.nassaudigital`; created with `adoptChild()` on the first
  edit that asks for it.
- `SPluginSlot::setChildAdoptedHook` — every `SSamplerProgram` that arrives
  under a NassauDigital slot (adopted, or read back from a file) is BOUND: its
  installer sets the slot's instance initializer to the program's snapshot and
  then applies it to the live instances (`applyToInstances`, skipped while the
  slot has no processor yet, as on the load path). Gated by
  `assert-sampler-program installed="1"` in `qxa.sampler_q1_verbs` (after
  every kind of edit and across a 2 -> 1 channel rebuild) and
  `qxa.sampler_q1_persist` (after a reload). Since Q2 the installer takes TWO
  initializers: `future` (program + every current generation) becomes the
  slot's instance initializer, `now` (only what changed) is applied to the
  live instances.
- `ssampler::setLaneProgramsHook` (Q3, QBX-266) — the asset-link cycle walk
  asks which NassauDigital programs sit on a lane it passes (the chain's
  slots), so it can follow THEIR asset links: a cycle through a second
  sampler is refused (`qxa.sampler_q3_link_cycle`).
- `sarrangements::setReachWalk` (QBX-267) — model's whole-graph cycle guard
  asks `ssampler::assetReachesTrack`, so every containment and placement verb
  (`place-asset`, `reparent-track`, `move-clip`, `duplicate-clip`,
  `link-clip`, `dissolve-arrangement`) refuses an edit that would close a
  sampler asset-link cycle by the check a link is made under
  (`qxa.sampler_late_cycle_*`). Without it those verbs see only child links.

**Recording INTO a NassauDigital instance (Q6, QBX-272; proposal 56 §4.10,
the Q-1 answer).** An armed track whose chain holds a NassauDigital program
with a RECORD INPUT (`ssamplerwiring::recordTargetOf`) is collected by
`SAudioRecorder` even when the track's own input is MIDI (the MIDI recorder
still takes its MIDI half). Its capture uses the instance's record-input mask,
and the device the instance names when it is the first armed track. It grows
NO clip on the lane, takes no part in the pass-wide snap or the edit-group
plan, and at stop the recorder submits `place-sampler-recording` (the whole
kept capture, `[trimmed, +placeable)`) inside the press's commit scope, so the
press stays one undo step (proposal 56 Q6.q1). A refusal is reported as a
skipped lane, and the capture file stays on disk. A press whose every armed
track records into a sampler grew no cut, so the recorder releases the
growing content itself. **The last key played** comes from
`SSamplerKeyTaps` (`ssamplerkeytaps.{h,cpp}`, owned by `SApplication`, after
the MIDI input hub and destroyed before it). It gives every NassauDigital
program on a track whose input is MIDI its own sink of that port
(`SMidiInputHub::fanoutFor`), recomputes the set after every action and on
`liveLanesMayHaveChanged`, follows `setCurrentProject`, and a 10 ms poll
hands each note-on with velocity > 0 to `SSamplerProgram::setLastKey`. This
is the device tap, never the engine's event feed. Gates: `qxa.sampler_q6_*`.

**An offline render settles the sampler first (Q2, QBX-263; proposal 56 B8,
invariant 7).** `startRender()` calls `ssamplerwiring::settleBeforeRender()`
after the live lanes are suspended and BEFORE `beginRun()`: for every
NassauDigital instrument the barrier's own walk finds
(`collectInstrumentTracks` under the master — the walk-not-registry rule of
`objects/track` inv. 14), it waits SYNCHRONOUSLY on the main thread for each
outstanding generation job and installs the results, then logs, per track
that had any,

    run barrier: waited <ms> ms for <n> sampler generation(s) on track <spec>

(`qxa.sampler_q2_barrier` asserts it, and asserts it ABSENT from renders that
had nothing to wait for). The wait cannot use the event loop: the `render`
verb sleeps on the main thread (`srenderaction.cpp`), so anything needing a
queued call would deadlock every scripted render. One bound covers the whole
render — `SMARAGD_SAMPLER_SETTLE_MS`, default 30000, or the test override
`set-sampler-render-gate settleBoundMs=` — and a job that does not finish
inside it REFUSES the render with the reason (`startRender`'s `error`, logged
`run barrier: REFUSED: …`, QBX-145's discipline): never a render of the older
generation pretending to be current. Before `beginRun()`, so the barrier's
invalidation covers what the settle installed. Since Q3 (QBX-266) it first calls each program's `flushDueBounces()`,
so an asset bounce the debounce still holds back is started and waited for
like any outstanding generation: the render after an asset edit hears it
(`qxa.sampler_q3_asset_link`). PLAYBACK does not settle: a
playback run plays whatever generation is installed, and a later install
stales the track as any edit does (DESIGN §6.1 asks byte identity of renders,
not of playback).

**An offline render publishes every root's path latency first (proposal 60
M7, QBX-412, D8).** `startRender()` calls `SProject::publishLatency()` after
the live lanes are suspended and BEFORE the sampler settle. The render
session publishes only its OWN root, while an asset capture and a sampler
bounce read an ARRANGEMENT's root ahead by its published path; a latency
change with no edit since (M3: the slot's cache follows a plugin's report and
invalidates nothing) would otherwise leave a capture, or the settle's bounce
key, at the old read-ahead. The publication's `latencyPublished()` recaptures
what moved (`SCut::onLatencyPublished`, objects/cut CONTRACT), and the settle
then keys each bounce with the path just published. Gates:
`latency_asset_capture` (C), `latency_sampler_bounce` (B).

**A bounce over an ARMED track waits for the disarm (QBX-274; objects/sampler
inv. 32).** The SApplication constructor calls
`ssamplerwiring::installLiveOwnership()` once the live monitor exists. It
installs `ssampler::setLiveOwnerHook` — an asset body → the spec of a track in
`SLiveMonitor::liveOwnedTracks()` (the closure; NOT a disarm tail's members,
whose ownership was released when the disarm was asked for, and NOT what a
render's suspension released) that the body reaches by the PLAIN child and
content walk — and connects `liveLanesMayHaveChanged` to
`ssampler::liveOwnersMayHaveChanged()`. **A render bounces fresh** (the author,
2026-11-04, on #346): `startRender()` suspends the live lane BEFORE the settle
above, so a waiting layer is bounced there like any due one, the barrier's
line counts it, and the render is the same bytes as in a fresh process.

**An asset's CAPTURE over an armed track keeps the previous one (QBX-283;
objects/cut CONTRACT).** `installLiveOwnership()` also installs
`SCut::setLiveOwnerHook` — a cut → the spec of a master track whose chain
processors are live-owned (`twPluginSlotProcessor::liveOwned()`, not the
monitor's closure bookkeeping, which lags the flip), or which the caller is
about to own, that the cut's content hears (`ssampler::assetHears`). And
`SLiveMonitor::setClosureOwned()` asks every cut again
(`SCut::recheckLiveHoldEverywhere`): an ARM before the processors flip, with
the arriving closure as "about to be owned", so a held cut drains a running
build while nothing is owned yet; a RELEASE (a disarm, a render's
suspension, monitor Auto on Play) after the flip, so a freed cut recaptures
what is there now.

## The media layer's two hooks (proposal 38 gate 3)

Three injections, split across two classes because the status bar belongs to
one of them and the composition root to the other.
`SApplication::initMediaLayer()`, called from the ctor beside
`initPluginRegistry()`, does the first two — and in both cases the reason is
that `app/media` is **app_core**:

1. **The cache's ROOT and CAP.** `<configDir>/mediacache` and
   `SOpt::MediaCacheCapMB` both live behind `SSettings`, which app_core cannot
   see. Exactly the shape `initPluginRegistry()` already uses for the plugin
   scan cache's path. `SMARAGD_MEDIA_CACHE_DIR` beats the injection, because the
   knob exists so `ctest -j4` can isolate four processes.
2. **THE PLACEMENT ITSELF.** `SAddSampleAction` is app_objects, one LAYER above
   app/media, so nothing there can construct one; no edit to
   `tools/check_layering.py` would change that. `smediadrop::setPlacementHook`
   takes a lambda that re-resolves the target track's index-path FROM THE
   TRACK'S OWN IDENTITY at completion — never from a path captured at drop time
   (trap T18) — and submits the same `add-sample` the `file:` branch does. An
   empty spelling means the track is no longer in ANY tree, and the only safe
   answer to that is to place nothing.

   **IT ASKS `splacements::specOf()`, NOT `pathOf( rootContainer() )`**
   (QBX-245, QBX-231's idiom). The master answers only for its own tracks, so
   a deferred drop onto an ARRANGEMENT's lane came back with an empty path and
   was silently discarded. The spelling carries the root; the action is then
   STAMPED with it (`setPathRoot`), because a bare path with no `pathRoot`
   would resolve against the master — the same index in a different tree, so
   an edit that SUCCEEDS on the wrong lane rather than failing. **NOT GATED:**
   the deferred branch needs `SMARAGD_MEDIA_TEST_SOURCE` and a drop gesture
   onto an arrangement tab's arranger, which no case drives today; the
   sabotage that empties the spelling changes nothing any case measures.

**THE DESIGN'S OWN SKETCH OF THIS CALL COULD NEVER HAVE COMPILED**, and it is
worth knowing why rather than rediscovering it. Proposal 38 §B.5 printed the
arranger's new branch as `smediadrop::placeWhenLocal( ref, trackId, timePos,
this )` — a `QWidget*` handed into a module whose contract forbids widgets, to
a function that would then construct an `SAddSampleAction`: a class declared in
app_objects, one LAYER ABOVE the app_core module the function lives in, so the
include does not even resolve. Neither half is a `check_layering.py` entry
anybody could have added. The hooks are what the shape actually is; the
proposal has been corrected.

`SMainWindow`'s ctor installs the third piece, `setStatusHook`, because that is
where the status bar is: `app/media` owns no widget by contract, so "fetching
…", "could not fetch …", "the target track is gone" and the unsaved-project
warning reach the user through a hook rather than through a `QWidget*`.

**A pending placement is cancelled from `setCurrentProject`**, not from a close
handler: proposal 38 §B.5 says closed OR SWITCHED, and a close is one case of a
change rather than the only one.

## Nextcloud accounts (proposal 38 GATE 5b)

37. **`SMediaAccountManager` is the accounts model, and it owns three things a
    dialog is not allowed to own separately.** Persistence of url/user
    (`SSettings`), the password (`SSecretStore`, §B.8), and the LIVE
    `SWebDavMediaSource` instances registered with `SMediaRegistry` all go
    through this ONE object (owned by `SApplication`, never null after
    construction), so an account added through Options -> Media is
    immediately live for the media browser's source combo without the dialog
    and the dock having to agree on anything. It also implements
    `smedia::CredentialProvider` (`app/media/smediacredentials.h`) and
    installs itself as the process-wide provider at construction, clearing it
    at destruction — the seam `main/media` declares and `main/shell` is the
    only implementation of, exactly as `SAppContext` is.

38. **The Options dialog and every testkit verb call the SAME manager
    method.** `SOptionsDialog::onMediaSaveAccount()` and the testkit's
    `set-media-account` both call `SMediaAccountManager::setAccount()`
    directly — there is no second, UI-only validation path — so "an
    unparseable URL is refused at the dialog" (AC 13) is the SAME refusal a
    script can drive without synthesizing a button click, the same
    `set-option` bypasses a spin box to reach `SSettings` directly.

39. **A password is never re-read into the UI.** `loadMediaAccountIntoForm()`
    clears the password field and reports only `SMediaAccountManager::
    account()`'s `passwordStatus` (`Unset`/`Set`/`Undecryptable`) — the
    plaintext is fetched from the store only inside `setAccount()`'s own call
    to build the `Authorization` header for the source it registers, and
    nowhere else holds onto it past that call.

39a. **"Test connection" with an EMPTY password field tests the SAVED
    credential** — `SOptionsDialog::onMediaTestConnection()` calls
    `testAccountConnection()`, never the bare `testConnection()`. Inv. 39 is
    what makes this necessary rather than convenient: the field is empty
    immediately after a Save and again whenever an account is picked out of the
    list, so the bare call sends `Basic base64("user:")` and reports a **401
    for an account that browses perfectly well** — a status the user reads as
    the server's answer, which is exactly the wrong diagnosis. The fallback
    fires only while `url`/`user` still match the saved account (an edited URL
    has no saved password to test), uses the SAME header
    `authorizationHeaderFor()` gives the browser (so a green Test and a working
    browse cannot disagree), and announces itself as `(saved password)`. Every
    no-credential outcome is a SENTENCE naming what to do, never a manufactured
    HTTP status. A typed password always wins — it is the one thing on screen.
    Gated by `media_webdav_browse` item (7), with the wrong-credential negative
    control that stops it passing on a server that ignores the header.

40. **Remember OFF SCRUBS, it does not merely skip.** `setAccount()` calls
    `SSecretStore::remove()` whenever `remember` is false OR the resolved
    backend cannot persist — never only when there was nothing to remove —
    because a checkbox that only ever ADDS a secret and never takes one away
    is not really an "off" state (AC 9, §B.8 rule 4).

41. **`SMediaAccountManager`'s own `QSettings` is a SEPARATE instance from
    `SSettings::instance()`'s, pointed at the SAME on-disk file** (identical
    `IniFormat`/`UserScope`/`"Smaragd"`/`"smaragd"` quadruple — Qt shares one
    `QConfFile` per path within a process, so the two coexist safely and a
    write through either is visible through both). This is deliberate, not
    an oversight: `SSecretStore`'s header explains why it never reaches for
    `SSettings` itself (its OWN unit test must never touch the real INI), so
    the composition root that owns a REAL, persistent `SSecretStore` has to
    hand it a `QSettings` explicitly, and that `QSettings` cannot be
    `SSettings`'s private member (there is no accessor for it, on purpose).

    **The quadruple is FROZEN, whatever the product is called** (QBX-137, plan
    51 §3). It is not a name; it is the address of the user's settings and
    window layout. `Smaragd` is an internal code name and the product is
    called something else, so this will read wrong — on purpose. Changing it
    is a data migration with a consent dialog, and a *silent* one if done by
    accident: the app starts cleanly against an empty INI and merely looks
    forgetful. The same holds for `SApplication`'s `setOrganizationName()` /
    `setApplicationName()`, for a different reason worth knowing — **not** the
    INI, which passes its own quadruple, but `QStandardPaths`, from which Qt
    derives the sidecar store root and `SMediaCache`'s standalone root.
    `tools/check_product_name.py` pins all four.

## The secret store (proposal 38 GATE 5a)

`SSecretStore` (`app/shell/ssecretstore.h`) is where a password lives. It sits
beside `SSettings` rather than inside it for one reason that governs everything
below: **`SSettings` is the INI, and a secret must never be in the INI in a
form anyone can read.**

42. **A SECRET NEVER GOES INTO `smaragd.ini` IN PLAIN TEXT, AND THERE IS NO
    WEAK TIER.** Five backends, chosen at build time by platform and
    overridable at run time: `dpapi` (Windows, `CryptProtectData` with
    `CRYPTPROTECT_UI_FORBIDDEN`, user-scoped, ciphertext base64 in the INI),
    `keychain` (macOS login keychain, `kSecClassGenericPassword`, service
    `com.smaragd.media` — not in the INI at all), `libsecret` (Linux Secret
    Service, `TW_HAVE_LIBSECRET`, optional), `none` (nowhere: "Remember" is
    DISABLED and the password is session-only), and `memory` (a
    process-lifetime map, the test backend). There is deliberately no
    encrypt-it-ourselves fallback — this tree links no cipher, and a scheme
    that would have to document itself as protecting nothing is a checkbox
    rather than a control (§B.8). A real backend that fails at RUNTIME (a
    locked keychain, a Secret Service that is not running) degrades to `none`'s
    behaviour with a reason, never silently to something weaker.

43. **THE SCHEME TAG IS LOAD-BEARING: a blob is decrypted only through the
    backend NAMED AT THE KEY, never the instance's currently-selected one.** A
    DPAPI blob is user- and machine-bound by design, so an INI copied to
    another machine, another account, or a roamed `%APPDATA%` **cannot**
    decrypt — and must fail READABLY. It reports `Result::Undecryptable`, the
    accounts page says "re-enter the password for this account", and **nothing
    is sent to the server**. Without the tag the same situation is a garbage
    credential in an `Authorization` header and a 401 nobody can explain.

44. **A SECRET NEVER APPEARS IN A LOG, A `describe()`, AN EXCEPTION OR A URL.**
    Every diagnostic names the KEY and the SCHEME, never the value;
    `describeMediaPage()` reports `password=set|unset|undecryptable` and never
    a length or a prefix. The gate asserts the absence of the password **AND
    its base64 spelling** — a Basic header leaks `base64(user:password)`, not
    the password, so a case grepping only for the literal would pass with the
    credential sitting in the log in plain sight. It must NOT assert `"Basic "`
    absent: that forbids the correctly redacted line
    (`Authorization: Basic <redacted>`) and every sentence containing the word,
    which would force redaction to erase the scheme name to satisfy its own
    gate. `media_secret_redaction` is the case.

45. **A SECRET NEVER ENTERS A `.qxp`.** An account is machine-local
    configuration, like a device id. Nothing in proposal 38 touches the project
    file, and this class only ever reaches the `QSettings` it was handed and
    the platform store.

46. **`SMARAGD_SECRET_BACKEND=dpapi|keychain|libsecret|none|memory` overrides
    ahead of the platform choice, and `memory` is the `--test-case` default.**
    It mirrors `SMARAGD_AUDIO_BACKEND` / `SMARAGD_MIDI_BACKEND` exactly, and it
    is read ONCE per process — which is why `media_options_no_store` needs its
    own CTest entry to see the `none` behaviour rather than switching mid
    script. Two reasons for the default, and the second is the sharper one: a
    headless suite must not write into the developer's real keychain or Secret
    Service, and on macOS a keychain access from a background test can BLOCK ON
    A UI PROMPT NOBODY CAN SEE — the `qoffscreen` failure mode again, a case
    burning its whole timeout at ~0 % CPU. `memory` is a REAL store with
    process lifetime, because the options-page cases need one that round-trips.

47. **INSTANTIATION NEVER REACHES FOR `SSettings::instance()`** — the caller
    passes its own `QSettings*`. That is what lets `secret_store_test` point
    the class at a private temp-file INI and run un-`RUN_SERIAL` beside the qxa
    suite without ever touching a real credential, and it is why inv. 41's
    second `QSettings` instance exists.

**What this does NOT buy, stated plainly because a credential store that
oversells itself is worse than one that does not.** Nothing here changes what
goes over the WIRE: HTTP Basic sends the password to the server on every
request, TLS is what protects that, and the app password is what limits the
blast radius — encryption at rest and encryption in transit are different
problems and only the first is solved. The plaintext is a `QString` in RAM
while an account is open, and Qt strings are implicitly shared, so there is no
honest way to zero them; the window is bounded by fetching at open and
releasing when the last source for the account closes, and no more than that is
claimed. And whether DPAPI, Keychain and libsecret actually resist an attacker
is **their** business — this proposal gates the plumbing and the failure modes,
not the cryptography.

## inv. 48-50 — missing samples and the self-contained banner (2026-08-22)

**inv. 48. `reportMissingSamples_()` is ONE dialog per LOAD, naming every file,
and it is the LAST thing `openProjectFile` does.** Last for the same reason
`SPluginNativeEditor::restoreOpenEditors` is: a modal box is stacked over a
finished window, never over a half-built one — and the self-contained banner is
already refreshed by `createDocksToolbars()` earlier in the same function, so
what the user reads BEHIND the dialog is correct.

It **returns immediately when `SAppContext::testOutputDir()` is set.** A modal
`exec()` in a headless run blocks until CTest kills the process at its timeout,
and the failure then reads as a HANG rather than as a dialog nobody can see —
the `qoffscreen` failure mode this repo has already paid ten minutes of gate
time for once. The same guard `SPlainWave::setWave` uses. The paths reach the
log either way (`SPlainWave` warns per file, and this logs the count).

The text states what was NOT done, deliberately: the previous behaviour was the
opposite (clips were dropped), and a user who met it once will assume it still
holds unless told otherwise.

**inv. 49. The resources dock holds a CONTAINER — banner on top, list below.**
The banner cannot live inside `SExternFileList`: that is a `QTreeWidget` in
`app_model`, a layer that may include no other app module
(`tools/check_layering.py`, `APP_DEPS['model'] == set()`), so it can reach
neither the copy helper the button needs nor the project's own
`externalMediaPaths()` semantics beyond the model call itself. Its visibility is
recomputed by `refreshSelfContainedBanner_()`, which is re-run on
`createDocksToolbars()`, on `SProject::externFileAdded`/`externFileRemoved`
(dropping a library sample makes a self-contained project stop being one at that
moment, not at the next open), and after every SAVE — a Save As moves the ANCHOR
every reference is measured against, so self-containment can change with no file
changing at all.

**inv. 50. `collectExternalMedia_()` confirms, delegates, and reports — it does
not copy.** *(Since plan 59 V3, QBX-360, the button is "Make self-contained"
and the handler `makeSelfContained_()`: it SUBMITS `make-self-contained`
through the action history, so it is one undo step rather than a
`resetClean()`; see inv. 83. The rest of this entry is the history it
replaced.)* The pass itself is `smediadrop::collectExternalMedia` in `app/media`,
beside `materialiseIntoProject` whose rules it inherits, so the button and the
`collect-external-media` test verb run the SAME code.

Three things it must keep doing:

* **Refuse on an untitled project**, with the reason. The destination is the
  project file's own folder and there is not one yet.
* **NOT save.** The references move in memory; writing the .qxp stays the user's
  decision. Since there is no dirty FLAG (`hasUnsavedChanges()` reads the undo
  stack's clean marker) and a collect is deliberately not an action — it copies
  files, and no undo step can put a file system back the way it found it —
  `QUndoStack::resetClean()` is how a non-action change says there is now
  something worth saving.
* **Name the placeholders it skipped.** A file this machine cannot see has no
  bytes to copy, and a collect that counted it as done would be a lie the user
  discovers only on the next machine.

**NOT gated (hand-verified only):** every widget in the banner — that it appears
and disappears, its wording, the button's connection, the confirmation and the
report dialogs, and the untitled-project refusal. There is no testkit verb that
builds the resources dock off screen, the same gap `assert-midi-options` fills
for the MIDI options page and nothing fills for the Audio one. What IS gated is
the NUMBER the banner is computed from (`assert-extern-files external=`) and the
pass the button runs (`collect-external-media`). Verified by hand on Linux
against a real project carried from Windows: `resources: project is NOT
self-contained — 3 file(s) outside the project folder` and `load: 3 sample
file(s) could not be found`, both from the production `openProjectFile` path.

37. **A COUNT-IN IS SPENT PRIMING THE FROZEN LANE.** `startRecording()` calls
    `twSpeaker::warmFrozenLane()` at the moment it begins the count-in, for
    the position the TRANSPORT will start from — the pre-roll's own start when
    a pre-roll follows the count-in, and the record position otherwise. NOT
    `preambleTarget_` unconditionally; that is the take's position, not the
    transport's.

    Without it the entire readahead is built AFTER the click, and the music
    arrives late by however long the graph takes to freeze
    `AudioEngine::primingFrames()` — ~2.3 s on a real project. A count-in is a
    PROMISE about tempo, which is what makes this intolerable there rather
    than merely annoying, and it is also the one transport start with dead
    time of known length in front of a start position that is already known.

    Gate: `record_count_in_primed.qxa`, which asserts the poll count rather
    than a wall clock — what changed is WHEN the freezing happens, not how
    fast this box freezes.

## inv. 51-52 — a save marks the undo stack clean, and "Save" in the prompt can no longer lose work (2026-08-23)

**inv. 51. `SMainWindow::saveToPath()` calls `QUndoStack::setClean()` on a
successful write — the ONE call in this repository's history that had never
existed anywhere.** An exhaustive grep before this fix found `setClean()`
called NOWHERE and only `resetClean()` (inv. 50's `collectExternalMedia_()`,
the one place a non-action change had to say "now dirty"); `hasUnsavedChanges()`
reads `!stack->isClean()`, so it stayed true forever after the first edit,
however many times the project was saved — Ctrl+S then Ctrl+W always prompted,
with nothing between them.

Two entry points reach a save and both must clean the stack, because they take
DIFFERENT routes to the file:

* **The interactive path** (`saveToPath()`, called from `fileSave()` /
  `fileSaveAs()`) applies `SSaveProjectAction` DIRECTLY — `action.apply(
  currentProject_)` — never through `SActionHistory::submit()`. It calls
  `setClean()` itself, right after a successful write.
* **A SCRIPTED `<save-project>`** goes through `submitAction()` →
  `SActionHistory::submit()`, which never sees `saveToPath()` at all. The fix
  there is `SAction::marksProjectClean()` (`main/actions/include/app/actions/
  saction.h`), a hook `SSaveProjectAction` overrides to `true`;
  `SActionHistory::onApplied_()` (`main/actions/CONTRACT.md`) calls
  `setClean()` for any action that does, AFTER any inverse is pushed (a
  `setClean()` before a push marks the position the push then leaves BELOW the
  new command — dirty again immediately; `save-project` is not undoable today,
  so the ordering does not currently bite, but it is correct either way).

This is what makes undo's clean-INDEX tracking — `QUndoStack`'s own, not a
hand-rolled bool — give D4 for free: undoing back to the exact command a save
marked clean re-cleans the stack, and redoing past it dirties it again, with no
extra bookkeeping anywhere.

**inv. 52. `promptSaveUnsavedChanges()`'s `QMessageBox::Save` case now
PROPAGATES the real outcome of the save, instead of hard-coding `true`.**
`fileSave()` and `fileSaveAs()` are now `bool`-returning (`false` on a write
failure, or on the user CANCELLING the Save As file dialog an untitled
project routes through) — the old code called `fileSave()` and unconditionally
`return true`, which meant choosing "Save" and then cancelling the Save As
dialog closed the project and DISCARDED the work the user had just asked to
keep. `promptSaveUnsavedChanges()` now `return`s `fileSave()`'s result
directly, so every caller — `fileClose()`, `fileNew()`, `openProjectFile()`,
`closeEvent()` — correctly treats that combination as a CANCELLED close, the
same as choosing Cancel outright.

`unsavedChangesForTest()`, added for `assert-unsaved-changes`
(`main/testkit`), is NOT a forward to the private `hasUnsavedChanges()` —
found while writing the gate: that predicate also gates on `currentProject_`,
this window's own notion of "a project is open" (set by `fileNew()`/
`openProjectFile()`/`adoptCurrentProject()`), which a `--test-case` run never
populates, because `SActionRunner` puts the project on `SApplication`
directly and never routes it through this window at all. Both read the SAME
undo stack's clean bit once a project genuinely exists — `unsavedChangesForTest()`
just does not require this window to have "opened" it first.

Gate: `save_marks_clean.qxa` — `add-track` (dirty), `<save-project>` (must
clean), `add-track` again (dirty again), `<undo>` (re-clean — D4), `<redo>`
(re-dirty — D4's other half), a SECOND `<save-project>` (must clean again, from
a state the first save never saw). Watched failing on the pre-fix binary: the
assertion right after the first `<save-project>` read `expect="0"`
(clean) where the stack was still `expect="1"` (unsaved) — `setClean()` had
never run. **NOT gated, hand-verified only** (say so in every PR that touches
this): D3 (Save As) shares `saveToPath()`/`setClean()` with plain Save, so it
is covered by construction rather than by a separate headless assertion — the
file DIALOG a Save As needs cannot be driven from a script. D5 (choosing
"Save" and then cancelling the Save As dialog cancels the close) is entirely
dialog-modal; the correctness argument is the bool-propagation change itself,
verified by reading. inv. 50's `collectExternalMedia_()` `resetClean()` call
is UNCHANGED by this fix — that line was not touched — but remains
un-headlessly-gated for the reason inv. 50 already names: the
`collect-external-media` testkit verb calls `smediadrop::collectExternalMedia`
directly and does not go through this button handler, the only caller of
`resetClean()`.

## inv. 53 — Ctrl(Cmd)+Shift+A clears the active arranger's selection (issue f, 2026-08-23)

`SMainWindow::deselectAllInActiveArranger()` mirrors `selectAllInActiveArranger()`
(above) exactly, including WHY it must set the path root explicitly:
`SClearSelectionAction::apply()` honours `pathRoot_`
(`main/selection/src/sclearselectionaction.cpp:15,18`), and
`SApplication::submitClearSelectionAction()` — the OTHER, older way to reach
this action, used elsewhere in the app — builds one with NO path root, which
resolves to the MASTER. A bare "clear selection" bound to this shortcut would
therefore clear the master's selection while an arrangement tab was active;
`action->setPathRoot(v->rootName())` is what keeps the two tabs independent,
the same fix inv. (AC-a3's Select All) already needed for the SAME reason.

`sendDeselectAllShortcut()` is `sendSelectAllShortcut()`'s twin: a
`QEvent::ShortcutOverride` offered to the focus widget first (a focused piano
roll claims it and clears its OWN note selection — `eventui/CONTRACT.md`
inv. 16 — never the arranger's), falling through to the window's "Select None"
`QAction` (Edit menu, `Ctrl+Shift+A`, spelled as an explicit `QKeySequence`
rather than `QKeySequence::Deselect` because Qt only defines that standard key
on X11 and this chord must be the same on every platform this app builds for).

Gate: `deselect_all_scope.qxa`, the deselect-all twin of `select_all_scope.qxa`
— select all in the master, deselect, undo (restores); switch to an
arrangement tab with a DIFFERENT shape, select-then-deselect there, and confirm
the master's selection (set earlier) is untouched — the pair that fails were
the two roots not kept independent. **Not gated**: the piano roll's own branch,
for the `QApplication::focusWidget()` reason `eventui/CONTRACT.md` inv. 16
already names.

## inv. 54 — `smaragdOrderlyShutdown()` drains `QEvent::DeferredDelete` before `std::exit()` (issue a follow-up, 2026-08-23)

`main.cpp`'s `smaragdOrderlyShutdown()` — already responsible for stopping the
plugin scan thread and flushing the logger before a `--test-case` run's
`std::exit()` — now ALSO calls `QCoreApplication::sendPostedEvents( nullptr,
QEvent::DeferredDelete )` first, while `QApplication` is still fully alive.

**Found chasing a SIGSEGV**, downstream of fixing `main/objects/track/
CONTRACT.md`'s `SPluginSlot::slotDestroying()` bug: once an editor correctly
closes DURING project teardown, `QDialog::close()` on a `WA_DeleteOnClose`
widget POSTS a deferred delete rather than running it, and `std::exit()`
leaves through no event-loop pump at all. That deferred `~QWidget()` (and the
`~QWindow()`/`QOpenGLContext` teardown it drags in) then ran from a
Qt-internal atexit hook AFTER the platform integration had already torn
itself down — SIGSEGV, and a DIFFERENT crash from the one fixing
`slotDestroying()` was chasing.

`main.cpp`'s own long-standing comment on `std::exit()` ("destroys no stack
object") already flagged the general hazard for OTHER things (the plugin scan
thread, the log sink); this is the same hazard reaching a THIRD kind of
resource — a widget's own deferred teardown — that nobody had needed to drain
before because nothing used to close cleanly enough to post one.

Gate: `qxa.plugin_native_editor_teardown_safe` (`main/pluginui/CONTRACT.md`),
watched crashing with this drain reverted (and the `slotDestroying()` fix
kept) — a DIFFERENT stack trace than reverting `slotDestroying()` alone,
confirming the two fixes address genuinely separate failure points rather
than one bug wearing two disguises.

## inv. 55 — the Feel Flow puppet dock (proposal 40 M3e AC 5)

The EIGHTH dock. `qDockFeelFlowPuppet_` / `feelFlowPuppet_`, objectName
`dock_feel_flow_puppet`, created in the ctor beside the other seven for inv. 4's
reason (the restore order is fixed — `openMostRecent()` → `restoreWindowLayout()`
→ `show()`, and `restoreState()` can only place docks that already exist), a
View-menu `toggleViewAction()` with no shortcut, persisted entirely by its
objectName through the existing `ui/windowState` blob. **Hidden on a first run**
— it is a lab instrument for a feature under development, not something every
user should meet on launch — and hidden under `--test-case` as well, the media
browser's own trap-T10 rule; the main window is never shown in a `--test-case`
run at all, so that is belt AND braces, and the PNG-grab verb builds its own
parentless instance rather than touching this one.

**`updateFeelFlowPuppet_( offset_t pos )` is the whole pump, and its order is
load-bearing:**

1. **A HIDDEN DOCK DOES NO WORK.** The visibility check is the FIRST statement,
   before any model walk — the Feel Flow panel's own rule.
2. **Track resolution is the ACTIVE LANE, with a fallback.** The active lane
   when it is an `STrack` (the same `activeLane()` `STrackRendererInline::
   laneFillColor` reads), else the first `STrack` in the tree with a completed,
   non-stale result. A puppet that goes blank because the user clicked the
   master lane would be read as a bug; the one thing a lab instrument must do is
   show the data that exists.
3. **STALE ⇒ THE INVALID POSE**, and that decision lives HERE rather than inside
   `sFeelFlowPoseAt` (`main/objects/track/CONTRACT.md` inv. 31: the pose function
   never sees a track). `assert-feel-flow-pose` MIRRORS this line for line, which
   is what makes the gate a statement about what is painted.
4. One cached, lock-free `feelFlowForUi()` read plus one pure function. No
   demand, no store access, no freeze — the level meters' discipline verbatim.

The pump rides `SApplication::meterTick`, never a timer of its own: it is the one
main-thread tick that keeps running at a standing playhead and for a tail after a
stop, which is exactly what an animation driven BY POSITION needs.

`grabFeelFlowPuppet( path, trackPath, frame, w, h )` is the test seam, here for
the standing reason (testkit may not include `app/timeline`). It builds a
parentless, never-shown `SFeelFlowPuppetWidget`, fills it from the SAME pose
function under the SAME stale rule, and saves a PNG — coverage, never an oracle.

Gate: `qxa.feel_flow_puppet`. NOT gated: the dock's docked/floating/closed round
trip through Qt's opaque `ui/windowState` blob (the media browser's own unrun
manual gap), the View-menu item itself, and the pump's track-resolution fallback
under a project with several analyzed tracks.

## inv. 56 — a stored plugin search-path list is merged with missing-format defaults

`plugins/searchPaths` is written into the user's INI once and then wins forever:
`SSettings::pluginSearchPaths()` consults `SOpt::def()` only when the key is
ABSENT, deliberately, so that an emptied list can mean "search nowhere" rather
than "give me the defaults back".

The cost is that a stored list is frozen at the set of **FORMATS** that existed
the day it was written. Found in the field on macOS (2026-08-25), where an INI
predating VST3 hosting (proposal 08 M6) read exactly

    searchPaths=/Library/Audio/Plug-Ins/CLAP, /Users/…/Library/Audio/Plug-Ins/CLAP

so the scanner never walked a VST3 directory, every VST3 slot in every project
resolved to the transparent placeholder, and **the user was told nothing** — the
plugins were simply, silently absent. Measured on that box: the plugin cache
held 4 CLAP and 30 AudioUnit modules and **zero VST3 records, not even failed
ones**.

`spluginpaths::mergeMissingFormatDefaults` (`app/shell/spluginsearchpathmerge.h`)
appends the defaults of every format the stored list does not mention AT ALL.
Three properties are contractual and each is gated by
`plugin_search_paths_test`:

1. **The test is PER FORMAT, never per directory.** A user who deleted ONE of a
   format's two standard folders still mentions that format, so their deletion
   stands. A per-directory rule would silently undo every such deletion on the
   next launch.
2. **An EMPTY stored list is returned untouched.** "Search nowhere" is the one
   thing the absent/empty distinction exists to express.
3. **Nothing is written back.** This is a read-time merge, so it cannot rewrite
   a preference the user never touched.

It lives as a pure function on two string lists precisely so the gate needs no
`QSettings`, no config directory and no platform — the test STATES the macOS and
Windows default shapes rather than asserting whatever the box it runs on
produces.

## inv. 57 — `planSignature()` covers the MASTER LANE, not only the closure members

`SLiveMonitor` has exactly ONE rebuild trigger for an edit that does not move
the live SET: the 40 ms `pumpEdits()` tick, which republishes when
`planSignature()` differs from what was published. Everything design section 3
calls a rebuild trigger and that is not an arm, a disarm or a transport edge
arrives through that one comparison — a fader move, an insert added, removed or
reordered, an input device change, a tempo edit.

**The master lane is not a closure member** (D2 keeps it out of `childLinks()`),
so the loop over `current_.ordered` never reaches it, and for two milestones an
insert, a fader move, a mute or an automation lane ON THE MASTER changed nothing
in the signature at all. `pumpEdits()` never fired and the live plan kept the
master shape it was built with for the life of the arm. Every other master gate
in the suite builds the master chain BEFORE arming, which is why it survived.

Measured: with the master insert applied 2.6 s into a monitored run instead of
before the arm, the output read **0.082073** — the no-master reference of
0.082071 to five significant figures — where the same chain built early reads
0.164142. The insert was completely inaudible on the live lane.

Two properties are contractual:

1. **A closure member and the master lane are asked THE SAME QUESTION**, through
   the one `appendTrackSignature()` helper. It was inlined in `planSignature()`
   and the master simply was not asked; a second hand-written copy for the
   master would be the same bug waiting on a third property being added to only
   one of them. (Proposal 41 M7's `tagChipRect()` lesson, and the take-lane
   geometry's, applied a third time.)
2. **`pumpEdits()` re-asks `masterShapeRefusesMonitoring()`** before it
   republishes. An edit that changes the signature can also change whether
   monitoring is LEGAL: a mixer-caused non-linear master has no representable
   plan, and republishing one hands the pump a shape it silently mis-renders.
   **This half has NO gate** — no verb in this repo can set a master input level
   or a channel map — and reverting it leaves
   `master_insert_while_monitoring` green. It is kept on reasoning; say so
   rather than letting the green case imply otherwise.

Gate: `master_insert_while_monitoring` (RUN_SERIAL, `SMARAGD_CAPTURE_SPEED=1`,
the sawtooth input), which arms with a CLEAN master and edits it afterwards —
the ordinary user gesture of monitoring a take and then dropping a limiter on
the master.

## inv. 58 — entering a Closure RETIRES the queued root freezes before taking ownership

`SLiveMonitor::publishPlan` enters a Closure in three steps and the middle one
is not optional:

1. `twSpeaker::setLiveMasterClosure( true, busSum )` — re-roots the frozen lane
   below the master chain (AC3.1).
2. **`retireMasterLaneNodes()`** — retires the scheduler nodes that would freeze
   a page THROUGH the master chain.
3. `setMasterLaneOwned( true )` — the pump becomes the only legal renderer of
   the master lane's processors.

**Step 2 exists because step 1 cannot un-queue what step 1 came too late for.**
Re-rooting stops the readahead DEMANDING root pages; the demands already issued
are sitting in the scheduler at priority 9 and execute on worker threads
afterwards. Each one freezes a rewire page, which runs the master lane's
processors, which by step 3 are live-owned — so the guard fires, the frames come
back silence, and `liveOwnedRefusals` climbs.

**It was found by a gate, not by reading.** `monitor_master_flip_midplay` failed
its entering-flip assertion in **5 runs of 8**; with the retirement it is **8 of
8**. It is the same shape and the same fix as `retireClosureNodes`, which the
exclusion path has always needed for exactly this reason — a departing member's
queued nodes outlive the decision to exclude it.

**The three steps cover the engine that EXISTS when the closure is entered, and
only that one.** A transport start from stopped later mints a new
`AudioEngine`, whose readahead issues root demands of its own. Step 2 cannot
retire those: it ran at arm time, before they existed. The new engine is
therefore given the below-master root by `twSpeaker` **before its readahead
starts** (QBX-275; playback CONTRACT, re-rooting property 4). Handed the root
after the readahead started, which is how it was, the first pass froze page 0
through the master chain. `master_closure_heard_root` counted
`liveOwnedRefusals` 2 on CI that way, and `master_closure_attach_hold` widens the
window with a test-only hold to make the race certain.

**The ORDER OUT is the mirror**, and asymmetric on purpose: `endMasterClosure()`
releases ownership FIRST and re-roots back second, because the guard fires on
whoever is not the pump. Re-rooting above the master while its processors are
still owned makes the next root freeze refuse.

A methodological note worth keeping: `assert-render-policy` does **not** reset
the counters. A case that appears to pass because an extra assertion was added
before it has not been fixed — the counter is cumulative, so what changed was
the timing, and the failure is a race.

## inv. 59 — `saveWindowLayout()` is the ONE writer of the window layout, and Quit goes through `close()` (proposal 46 M1/M2)

`ui/windowGeometry` and `ui/windowState` are written by
`SMainWindow::saveWindowLayout()` and by nothing else. Its callers are
`closeEvent()`, a `QCoreApplication::aboutToQuit` handler, and a 120 s autosave
timer.

**THE BUG THIS REPLACED IS THE WHOLE REASON THE INVARIANT IS WORTH STATING.**
The two `SSettings` calls were inlined in `closeEvent()` and reached from
nowhere else, while `fileExit()` was `::exit( 0 )` — and on macOS Qt gives an
action titled "Exit" the `QuitRole` and moves it into the application menu, so
**Cmd-Q was that slot**. Measured on the reporting machine: no `ui/windowState`
key in `smaragd.ini` at all, and **zero** occurrences of the post-`exec()`
`"Smaragd exiting"` line in a 4.8 MB log. The persistence machinery had been
complete and correct for years — every dock has its `objectName` (inv. 4) and
`saveState()` carries dock visibility, area, floating state, tabification,
toolbar placement and the SEPARATOR positions — and none of it had ever run.

The same line cost two more things, neither of them reported:
`promptSaveUnsavedChanges()` was skipped, so Cmd-Q **discarded unsaved work
with no dialog**; and `smaragdOrderlyShutdown()` was skipped, so the plugin
scan thread was never stopped and the log's file writer never flushed.

`fileExit()` is now `if( close() ) qApp->quit();`. **`close()` returning false
means the user cancelled the save prompt, and cancelling the prompt must cancel
the quit** — it could not before.

**`layoutFrozen_` is not belt-and-braces; without it `aboutToQuit` corrupts the
blob.** `closeEvent()` saves and then calls `closeProject()`, which removes the
central widget; `aboutToQuit` fires afterwards, and a save taken then records a
layout that does not round-trip through `restoreState()` — the exact hazard the
closeEvent comment has named since it was written. The flag encodes "the UI
this blob describes no longer exists". Call ordering encodes it only by
accident.

**A separator drag emits NO signal.** `QMainWindow` has no layout-changed
notification of any kind, so there is nothing to connect an on-change save to
and the timer is the only thing between a crash and the session's layout work.
It skips the INI write when the blob is unchanged.

**Every automatic caller is suppressed under `SApplication::isTestCaseMode()`**
— `ctest -j4` is four processes sharing one `smaragd.ini`, and the main window
is never shown in a `--test-case` run at all, so a stored geometry would
describe a window nobody mapped. The `save-window-layout` verb passes
`force=true` deliberately and restores both keys afterwards, pass or fail.

Gated by `qxa.window_layout_save` (the method and the suppression, watched
failing under both sabotages). **NOT gated: the wiring itself** — `close()`'s
prompt is a modal `exec()` and its success ends the process, so neither
`fileExit()` nor `aboutToQuit` has a headless route. Hand-verified.

## inv. 59a — a relaunch NEVER comes back full screen (QBX-294)

Full screen is a state of the session it was entered in, never of the next
one. `QWidget::saveGeometry()`'s blob carries the full-screen flag (byte 45 of
the version-3 layout, `0x04`), and stored unchanged in `ui/windowGeometry` it
put every later start back into full screen: on macOS, where the window had
been flagged full screen without ever being a native full-screen Space, with no
menu bar and no way out short of deleting the key by hand.

Two halves, each enforced on its own, both through the pure functions of
`app/shell/swindowgeometry.h`:

- **save** — `saveWindowLayout()` stores `withoutFullScreen( saveGeometry() )`:
  the full-screen byte cleared and the maximized byte (44, `0x02`) set. No INI
  written since carries the flag.
- **restore** — `restoreWindowLayout()` maps the state `restoreGeometry()` left
  through `relaunchState()`: full screen becomes maximized, which is what the
  first-run path shows. An INI written before the fix is harmless too.

Every other state restores exactly as before. Qt's `restoreGeometry()` also
REFUSES a whole blob whose stored screen width is off from the current
screen's by more than 0.8..1.25 (a high-DPI sanity check); `restoreWindowLayout()`
then reports nothing restored and `main.cpp` takes the maximized first-run path.

Gated by `window_geometry_test` (the offsets asked of a blob Qt writes, the
patch judged by Qt's own restore, the field report's blob verbatim and adapted)
and `qxa.window_layout_fullscreen` (both call sites, through the
`restore-window-layout` verb and `save-window-layout`'s `windowState` /
`expectStored`; each half watched failing under its own sabotage). Asserted as
window STATES, never rectangles: a `--test-case` run never shows the window.
**NOT gated: what the platform does with a maximized state at `show()`** —
on macOS, that the menu bar is back. Hand-checked.

## inv. 60 — `SLoadProjectAction` does NOT rebind the arranger (pre-existing, recorded 2026-09-06)

`ensureArranger_()` returns the active tab's existing editor whenever there is
one, and a scripted `load-project` loads into the SAME `SProject` while giving
it a NEW root mixer. So **every arranger reach-through after a second
`load-project` in one script answers from the PREVIOUS load's mixer.** Measured
while building `qxa.lane_view_persists`: a `set-lane-view laneScaleRow="0"`
issued after a reload silently wrote to the old project's track, and the model
kept its pre-reload value.

This is not new and this branch does not fix it. It is recorded because it
silently weakens assertions rather than failing: a row-count or zoom/pan check
placed after a reload measures the stale view and passes whatever the code
under test does. `qxa.track_list_view_roundtrip`'s post-load
`secondWidth`/`scrollX` assertions have the same blind spot.
**Put arranger-side assertions on the NEAR side of a save/load**; only
model-side reads (`trackAtPath_`, i.e. `assert-lane-view`'s `collapsed` /
`laneScale` / `takesExpanded` / `automation`) are trustworthy after one.

**SUPERSEDED BY QBX-316 (2026-11-24): a load into the current project now
REBINDS the shell.** The stale view was worse than orphaned: once the previous
root's deferred delete was delivered (`drain-pending-deletes`, and in the app
the next turn of the event loop) the old `SStdMixerView` -- still connected to
the project's `arrangementChanged()` -- rebuilt its rows from the freed mixer
(`lane_view_persists`: SEGFAULT 3 in 3), while `SViewTabs::onRootDestroyed()`
(QBX-300) removed the master tab and left the set empty (`tabs_master_only`:
`()`, 3 in 3). The mechanism:

- `SLoadProjectAction::apply()` raises `SProject::loaded()` on SUCCESS, after
  the post-load passes and after invalidation resumes.
- `installMasterEditor_()` connects it (UniqueConnection) to
  `SMainWindow::rebindAfterLoad_()`, so every project the shell has installed
  an editor for is heard, the `--run-actions` path included.
- `rebindAfterLoad_()` does what `openProjectFile()` does after its load --
  `installMasterEditor_()` + `linkEventEditorAxis()` -- when the shell exists
  and its master tab is not already the loaded root's, and then DELETES every
  editor the shell held. `setMasterEditor()` only detaches them, and a detached
  view stays wired to the project (sabotage "no delete": SEGFAULT 3 in 3).
  Arrangement tabs close, as they do on File -> Open.
- File -> Open never takes the branch: `closeProject()` has dropped the shell
  before the load, so `viewTabs_` is null when `loaded()` fires.

Arranger reach-throughs after a `load-project` therefore answer from the
LOADED document, and a post-load row/zoom/pan assertion means what it says.
What a scripted load still does NOT do is the project SWITCH: same `SProject`,
same properties, same undo history, no `SLiveMonitor::projectChanged()`. For
that, use `open-project` (testkit CONTRACT, "load-project vs open-project").

## inv. 61 — the MIXER PANE is the ninth dock, and it joins the detach seam (proposal 48 M1)

`dock_mixer`, created in the constructor like every other one (inv. 4:
`restoreState()` can only place docks that already exist), bottom area,
**hidden on a first run** and thereafter placed entirely by `ui/windowState` —
no settings key of its own for visibility. View menu + `Ctrl+Shift+M`, checked
against the two bindings that already own a bare letter (the event editor's Q
and the virtual keyboard's note keys).

`detachMixerPane()` is on `destroyDocksToolbars()`'s list. Without it the pane
holds one `STrack *` and one `twLevelProbe` per strip while `closeProject()`
deletes the project underneath, and the next 33 ms meter tick dereferences
freed tracks — a crash, not a glitch, and the same class as the `SCut`
revalidation UAF and the `SViewTabs` dangling-root hazard.

## inv. 62 — a mixer TEST SEAM builds its own pane, because a scripted run has no bound project

**`SActionRunner` builds a `--test-case` run's project straight on
`SApplication`, and `main.cpp` calls `adoptCurrentProject()` only when
`!testMode`.** So the live `mixerPane_` is empty for the whole of a scripted
run and a seam that read it would report `strips=0` forever — measured, not
inferred. `buildScratchMixerPane()` therefore constructs one on demand, which
is the same reason `describeTrackDetailLayout` and `describeSendStrip` build
their own `STrackDetailPanel`.

**Consequence to know rather than rediscover:** a gesture and the assertion
after it run against DIFFERENT pane instances, so what is gated is the VERB
PATH — the button's own signal reaching the model — and never the persistence
of widget state across the two. Anything that IS per-pane view state (the
narrow flag) cannot be asserted this way at all, and `mixer_inserts` says so
where the assertion would otherwise sit.

**SINCE M3 THE PANE IS KEPT, one per arrangement, for the run.** A pane
destroyed before the next verb cannot hold a METER READING, cannot accumulate a
tick counter and makes every per-pane view state unassertable; M3 needs all
three. It is shown with `WA_DontShowOnScreen` (a widget that is not visible
never receives a resize event, and a `QScrollArea` lays out from its own
`resizeEvent`) and re-rooted on every call, because a second `load-project`
gives the project a new root mixer.

**`describeMixerPane` COMPARES the two mounts' colours (proposal 48 M4 /
AC4.3), and that comparison is the reason `sClipBodyOf()` moved up this file.**
It is the classifier `assert-take-lane` and `assert-lane-overlay` run over
grabbed PIXELS; the seam asks it for each strip's track and reports
`colorMismatch=`. No audio and no geometry assertion anywhere can see a colour,
so without this field a mixer that grew a palette of its own would ship green.
`colors=` counts DISTINCT header colours, which is what makes "the auto index
is the lane's position in the walk" bite rather than merely hold.

**`describeMixerLayout` MEASURES the pinned master rather than reading the
widget tree** (AC4.4): "is it a child of the scroll area" and "does it move
when the row scrolls" are different questions and only the second is the
promise. It drags the pane's own horizontal scrollbar to its maximum and
compares both strips' GLOBAL positions, reporting `scrolled=` as the control —
a pane that did not scroll at all would report `masterPinned=1` for the wrong
reason.

**inv. 53. EVERY WIDGET LAYS OUT BY ITS OWN RECT** (QBX-118). `SApplication`'s
constructor installs an application-wide filter that sets
`Qt::WA_LayoutUsesWidgetRect` on every widget, at `ChildAdded` and at `Polish`.

Qt lets a style report a *layout item rect* smaller than the widget rect, so a
control with decorative margins can be packed by its visible body rather than
its frame: `QWidgetItem` reserves the small rect and `setGeometry()` expands the
widget back to the large one. On Fusion and Windows the two are equal and none
of it shows. `QMacStyle` reports real margins, and the measured consequence was
a 20 px M/S/R button handed an **8 px cell** (`item 0 min=20x8 max=20x8`,
`widgetGeom 20x20`), three buttons 12 px apart overlapping by 8 px each, and
`assert-mixer-layout` reporting 24-28 overlapping pairs with `crushed=0` —
nothing squeezed, the cells simply too small.

It was not cosmetic: the same deficit made `msrColumn`, `msrBesideFader` and
`narrowUnderMsr` read 0 on macOS and 1 on Windows, so three arrangement
guarantees QBX-100/115/116 gated were false on this platform and invisible.

**THIS IS WHAT MAKES `sAuditLayout()` MEAN THE SAME THING ON ALL THREE
PLATFORMS.** That audit compares WIDGET geometries, which is only a statement
about the layout while the style's layout rect equals the widget rect. Every
layout gate in this repo rests on that equality; this is where it is established.

UNCONDITIONAL, not `#ifdef Q_OS_MACOS`: where the two rects already agree it
changes nothing, and an `#ifdef` would be two code paths of which only one can
ever be gated on a given machine — which is exactly how the discrepancy
survived. Both hooks are needed: `Polish` is the documented about-to-be-laid-out
moment and the only one a parentless top-level gets, while `ChildAdded` catches
a widget as it is parented, which covers the scratch widget trees the layout
gates build and never show.

## inv. 63 — the CENTRAL WIDGET is `centralHost_` for the window's whole life; projects swap INSIDE it

`SMainWindow` installs one `QStackedWidget` as its central widget in the
constructor, before any dock, and never replaces it. `installMasterEditor_()`
adds the project's `SViewTabs` to it; `closeProject()` removes it, hides it and
`deleteLater()`s it, which is what `setCentralWidget( nullptr )` used to do.
Nothing calls `setCentralWidget()` again.

**The bug this replaced: every project close/open wrecked the dock layout, and
quitting saved it.** A `QMainWindow` without a central widget gives the dock
areas all of its space, and a central widget installed afterwards gets back only
its minimum. Measured with a standalone Qt 6.11.1 program shaped like this
window (a left dock column at 187 px, maximized at 1920 px): after
`setCentralWidget( nullptr )` and a new `setCentralWidget( tabs )` the column
was **1610 px** and the centre **306 px**, its minimum. With the stacked host
and the same swap, both stayed at 187/1729. File → Open, New, Close and Recent
all went through `closeProject()`, so one project switch was enough.
`closeEvent()` then saved that layout faithfully (inv. 59) and every later start
restored it, which made it look as though the saved layout was being ignored.

The order-independent property is the point. Dock sizes no longer depend on
when, or whether, a project is open. A run with no project at all now also
saves a layout that round-trips. Before, that layout had no central widget.

On a first run, with nothing restored, `applyDefaultDockWidths()` sets the left
column to 1/8 of the maximized width, 240 px at 1920. Before, it took the
Track Detail panel's 400 px `sizeHint`.

NOT gated: a `--test-case` run never shows the window, so no headless case can
observe dock geometry. The standalone measurement above is the evidence.

## inv. 64 — an armed lane the recorder could NOT place on is REPORTED, and the rest of the pass still lands (plan 53 B6, QBX-164)

A skipped lane used to be a `TW_LOGW` and a `continue`. From the user's side
that is indistinguishable from the take never having been recorded: they armed
a lane, watched the meters move, pressed stop, and got nothing — the only
explanation in a log nobody reads. The capture FILE is on disk in every case,
so the two things worth saying are which lane missed out and that its audio was
kept.

`SAudioRecorder::commitPlacement_()` collects `SkippedLane{ path, file, why }`
into `skipped_`, cleared at the top of every commit so the report always
describes the pass that just ended — a punch-out reaches the same function by
its own path and gets its own report. `skippedLanes()` exposes the list and
`unusedRecordings()` the distinct capture files no lane took (plan 53 Q13). The
LIST is this invariant's; the Unused recordings dock that presents it is P6's.
A THIRD thing used to exist here — `scleanupdialog`, which swept the recordings
DIRECTORY for files no project references, housekeeping rather than "the take
you just made went nowhere". **It was retired in QBX-197** because once QBX-195
gave P6's path a UI the two became visible to a user as alternatives, and they
selected different file sets: the dialog carried its own regex over the
recorder's naming (matching the OLD `<stamp>_<trackName>` shape), did not know
about extern files with no placements, and deleted with `QFile::remove` where
`cleanup-takes files="1"` moves to the trash. The looser name test was the one
with the irreversible delete. `srecfiles` is now the only answer, and the
resources window's context-menu item opens the dock instead of a dialog
(`SMainWindow::showUnusedRecordings`).

**TWO CAUSES REACH IT.** The capture file was never written, and the lane's
PLANNER REFUSED the pass. The second only became reachable when QBX-172 gave
`takes-split` and `replace` the wrapped-column rule (plan 53 G11), which is why
the plan made this row wait for P1.

**HOW THE RECORDER LEARNS OF A REFUSAL.** `SApplication::submitAction` returns
void, and the planner's refusal travels no further than a `qWarning`, so the
recorder samples `SActionHistory::rejectedCount()` around each lane's submits.
That is not an invention: `SActionHistory`'s own header documents the pattern
("the test runner samples this around each submit to detect rejected actions
... which previously vanished silently"), so this adds no second mechanism to
keep in step with the first. Finishing `SActionHistory::onRejected_`'s
"TODO: Log error and notify UI" is the general answer and is QBX-176 — an
app-wide change in another module, which is why this lane-level report does not
wait for it.

**ONE REPORT PER PASS, NEVER ONE PER LANE.**
`SApplication::notifyRecordingLanesSkipped()` is called once, after the loop,
and logs always before emitting `recordingLanesSkipped( count, firstWhy )`. A
band punch across eight lanes that all refuse must not produce eight notices.
Unlike `notifyAudioOutputUnavailable()` it is **not** interactive-only, and the
difference is the surface rather than the severity: that one opens a MODAL,
which a headless `--test-case` run could never dismiss, so it checks
`isTestCaseMode()` first. This one is a status-bar line — nothing blocks,
nothing has to be dismissed — and suppressing it under test would mean the
signal is exercised by nothing at all. `SMainWindow::onRecordingLanesSkipped`
writes it to the transient message area, the same one `"Saved %1"` uses, and
**not** to `modeLabel_`, which is the mixer view's hover/drag mode line and
would fight with it.

**A REFUSAL COSTS ONLY ITS OWN LANE.** `commitPlacement_` places per lane
inside one macro, so an early return or a discarded composite would take the
good lanes with it. `record_lane_skipped_reported` arms TWO lanes for exactly
this: track 0 holds a wrapped column under mode `replace` and refuses, track 1
is empty under `takes` and takes the pass, and the case asserts both together.

**`placeGrowingClips_` USES `placementLaneAt`, NOT `laneAt`**, for symmetry with
the verb: `place-recording` already refuses a lane that does not accept clips
and announces it, and the growing clip is the same question asked half a second
earlier, so asking it the same way means the preview and the placement can
never disagree about where a pass may land.

**Gated** by `record_lane_skipped_reported.qxa`, which reads the report off
`describe()` (`skipped=1 unused=1`) through `assert-recorded-clip contains=` —
an attribute the audio verb did not have until this change, though its MIDI
sibling has had it since proposal 21 L4, and whose absence is why the report
would otherwise have been unassertable. The two `assert-log` lines pin the
planner's announcement and the app's.

NOT gated: the status-bar line itself. No verb reads the transient status
message, and adding one for a single string is a worse trade than saying
plainly that the surface is hand-verified while the CONTENT it shows — the
count and the reason — is gated.

*Amended, QBX-176:* the general answer now exists (actions CONTRACT inv. 3):
every refused action is logged, recorded and, by `SMainWindow::
onActionRefused`, put on the same transient message area as its plain reason
for 8 s -- never a dialog, never the verb name, which stays in the warn line.
The recorder's notice is KEPT and stays the one the user reads for a pass:
its submits of `place-recording` and `place-sampler-recording` run inside
`SActionHistory::CallerReports`, so the history records the planner's
refusal (with its plain reason, "This track can't take the recording in the
“replace” record mode.") but does not announce it a second time. The
un-armed edit-group members' submits are NOT in that scope: their refusal had
no report at all, so the history's announcement is now theirs.
`record_lane_skipped_reported` asserts the refusal was recorded and NOT
announced (`assert-last-refusal … announced="0"`). The sampler editor's
`submitCounted()` and the drum-kit builder's `submit()` hold the same scope
for their own reports, and both now quote `lastRefusal().reason` when the
action gave one instead of "the log says why". The editor's drag preview
(QBX-393) refuses BEFORE anything is submitted, so it never reaches the
history at all: it and the history cannot both speak about one gesture. `placeGrowingClips_`'s guard has no reachable
case either: `arm-track` already refuses a system lane
(`splacements::refuseSystemLane`, proposal 45 AC5.2), so `armed_` cannot hold
one, and `acceptsClips()` is true for every other lane. It is correctness
against the next lane kind, not a fix for something a case can reach today.

## inv. 65 — the recorder enumerates an armed lane's UN-ARMED edit-group members, and computes the group extent (plan 53 §3.4/§5.3, D4 (a), QBX-182)

In a takes mode a recording pass does not belong to the armed lanes alone. The
members of an armed lane's EDIT GROUP are edited by it too, and the reason is
that correspondence inside a group is POSITIONAL:
`seditgroups::correspondingClip` matches `startTime` AND `getDuration()`,
exactly. The moment a pass folds an armed lane's child into a union column, a
member left at its own shape stops being that lane's twin — and every later
grouped edit (comping, splitting, slipping a take) silently applies to one lane
only. So the pass gives every member the same column, and the un-armed ones get
it with no new take: plan 53 §4.2's union placeholder.

**`SAudioRecorder::commitPlacement_()` owns `C_g`, because it is the only party
that sees every armed lane of the pass.** Per armed lane with a non-zero
`getEditGroup()` and a resolved mode of `takes` or `takes-split`, it snapshots
the lane and unites `srecplan::columnExtentFor()` over the pass's segments; the
union is the group extent. It computes that extent with the PLANNER's
arithmetic rather than its own, which is why `shell` gained an edge to
`objects/recplan` — what `C` means is plan 53 §3.1's rule, and a second copy of
it here would be a second thing to keep in step. It is computed BEFORE anything
is submitted, because the first thing the plan does is change the lanes it was
computed from.

Then `seditgroups::membersOf` minus the lanes already in `armed_` gives the
members, and each gets one `place-recording ... armed="0" groupStart=
groupLength=` per segment, inside the SAME commit scope — so a press that
restructured four lanes is one Ctrl-Z (B7). The armed lanes receive the same
group extent, which is §3.4's "ONE rule for EVERY member, armed or not": an
armed lane whose own `C` is smaller than the group's folds in children that
were R0 for its own span, and its column comes out as long as the group's.

**A MEMBER'S SUBMISSION CARRIES AN ARMED MEMBER'S CAPTURE PATH**, which looks
wrong and is not: `place-recording` reads the file for the pass's LENGTH — the
span the plan is about — and an un-armed plan places nothing from it. Passing no
file would make the verb refuse before it could plan anything.

**TAKES MODES ONLY.** `overdub` and `replace` never touch an un-armed lane
(G9), so the recorder does not even enumerate a group under them. That is
belt-and-braces with the planners' own `!ctx.armed` lines, deliberately: an
un-armed lane losing material it was never recorded over is the one failure in
this area a user does not notice until far too late.

**TWO ARMED MEMBERS OF ONE GROUP IN DIFFERENT MODES** each plan their own lane
under their own mode, and the un-armed members follow the FIRST armed member's,
logged when they disagree. The group's structure is then not symmetric; saying
so out loud is better than picking silently.

**THE PASS-WIDE SNAP (§3.5) SEES THE MEMBERS TOO.** `snapPassWide_` collects
child edges from the armed lanes AND, in a takes mode, from their groups'
members, because P4 makes the pass edit those members: a landing a few frames
inside a member's clip edge is the same quantisation noise there as on the armed
lane.

**THE TAKE'S NAME** is `stakenames::recorded( n, "HH:MM" )`, with the minute
taken ONCE per press so that every lane of a band take agrees, and both
recorders take it so that a mixed press stamps the same minute. It travels as
`place-recording takeStamp=` / `place-midi-recording takeStamp=` and the
PLANNER composes the name, because only the plan knows `n`. It is decision D5's
origin marker as much as a label.

**Gated** by `takes_group_record_unarmed.qxa` (a punched press on one armed lane
of a group of two: both lanes end with a column of the same extent, the
broadcast reaches the member, `select-take take="newest"` answers differently on
each, one undo restores both) and `record_mode_replace_group.qxa` (the same
fixture under `replace`: the member is untouched down to its single child).
`takes_group_record_crossing.qxa` drives the verb directly for the arithmetic a
recorder cannot make exact.

**THE MIDI RECORDER DOES THE SAME (QBX-191).** `SMidiRecorder::commit_` carries
a copy of the block above, for events: per armed lane in an edit group under a
takes mode it unites `srecplan::columnExtentFor` (with `Context::kind = Event`)
over the passes that PLACE something — a pass with no events is never
submitted for the armed lane, so it widens nothing — passes `C_g` to the armed
lanes' `place-midi-recording` as `groupStart`/`groupLength`, and submits one
`place-midi-recording armed="0"` per un-armed member per pass, with NO events
(the structure-only plan never calls `placePass`), inside the same commit
scope. Members are enumerated WHATEVER THEY HOLD: an audio lane in the group
gets a call too, and the planner's `columnsFor` classifies its clips as
`OtherKind` and leaves them alone — plan 53 §3.4's kind filter, which this
recorder relies on rather than duplicates. Its `describe()` reports the calls
as `members=`, so a case can tell "never asked" from "asked and left alone".
**Gated** by `takes_group_record_unarmed_midi.qxa` (the event twin of
`takes_group_record_unarmed`, plus an AUDIO member that is asked and stays
untouched, and a second press whose two armed lanes have different own extents, so the ARMED lanes are shown to take `C_g` as well). The mixed case — one audio and one MIDI lane both ARMED in one
group, so each recorder enumerates an ARMED lane of the other kind as an
un-armed member — is not gated: it is `record_mixed_band_punch` with an edit
group, which the ticket names as the follow-up.

**NOT gated**, three things, measured rather than assumed:

- **The pass-wide snap's MEMBER edges.** Both new live cases are PUNCHED, and a
  punch span is the markers exactly — §3.5 rule 3 — so neither reaches the snap
  at all. A case that did would have to land a non-punched press within one
  snap window (10 ms or one device buffer) of a MEMBER's clip edge and not of
  any armed lane's, which is a wall-clock race rather than a fixture.
- **That the takes modes' `takeStamp` does not BROADCAST.** `nameTake` passes
  `broadcast="0"` for the same reason every split in a recording plan does, but
  with it on there is no observable: on a twin the name would land on that
  lane's own pass take (harmless), and on a member `set-clip-name` resolves the
  take index to one the member's column does not have and is skipped. It is
  correctness against the next change here, not something a case can reach
  today.

**THREE DEFENCES KEEP AN UN-ARMED MEMBER SAFE UNDER `replace`, and each alone is
sufficient**: this recorder's takes-mode filter, `Replace::plan`'s `!ctx.armed`
line, and `srecplan::columnExtentFor` answering "no extent" for a mode that
stacks nothing (so `C_g` is absent and the member loop finds nothing to
enumerate). Measured by sabotage: `record_mode_replace_group` stays green until
all three are removed. It is therefore a regression gate on the conjunction, and
the planner's half is isolated instead by `takes_group_record_crossing`, which
hands `armed="0"` to `replace` and `overdub` by hand.

## inv. 66 — the 3 ms auto-fade is SEEDED where a project is BORN, and a change to it is a plan-rebuild trigger (plan 53 §8 P5, D3a (a), QBX-183)

Two things in `shell` and nothing else: the seed's call sites, and the one
connection that makes a change to the property audible.

**THE SEED.** `sautofade::seedInto( project )` runs beside
`srecmodeseed::seedInto` at exactly the places a project is CREATED with no
file behind it — `SMainWindow`'s fileNew path, and `close-project`'s fresh
project, which exists so the real new-project path is reachable without a GUI.
**NEVER after `fileOpen()`**, and this is not a style preference: `fileOpen`'s
`new SProject()` is the empty shell the loader fills, and
`SProject::readPreChildrenAttributes` MERGES the file's keys over whatever is
already there. A seed written on that path would survive for every file that
LACKS the key — i.e. for every project saved before plan 53 — and all of them
would start rendering with a 3 ms fade at every clip edge. `srecordmodeseed.h`
states the same rule for the record mode at length; the auto-fade's version of
getting it wrong is louder, because it changes the AUDIO rather than a mode.

*(Correction, QBX-192, 2026-11-28: the seed is now
`sautofadeseed::seedInto` in `app/shell/sautofadeseed.h`, and it reads the
user's `SOpt::AutoFadeMs` (`audio/autoFadeMs`, default 3 ms, clamped to the
Options control's 0..100) instead of a literal — which is why it moved out of
`model`, exactly as the record-mode seed sits here because it reads the INI.
Same two call sites, same never-after-a-load rule. Unlike the record-mode seed
it always writes the property, because the auto-fade's read default (0) is not
its seed default (3). `auto_fade_seed.qxa` owns the key and gates it through to
a fresh project's render.)*

For the same reason `SProjectProps::AutoFadeMs` is deliberately absent from
`SProjectProps::defaults()` and its read default is 0. There is then no default
to be merged over, which makes the hazard structurally impossible rather than
merely avoided.

*(Correction, QBX-169, 2026-12-02: the load path now RESETS the properties to
`SProjectProps::defaults()` before the file's keys are read — `load-project`
loads into the live project, and the author decided it must answer as File ->
Open does. So a seed written into the project BEFORE the load is wiped by the
load itself, on every path, and `auto_fade_seed.qxa` / `record_mode_ini_seed.qxa`
now gate exactly that: a file lacking the key, loaded into a project the INI
just seeded, renders unfaded / reads `takes`. The rule above still stands for a
seed written AFTER the load, which would survive; no .qxa reaches that
placement, because `open-project` repeats `openProjectFile()`'s steps rather
than calling it.)*

**THE PLAN-REBUILD TRIGGER.** The auto-fade is a project PROPERTY, so the only
signal it raises is `SProject::propertyChanged`: no clip changed, no
arrangement changed, and the fade lengths live in `twTrackMix`'s per-clip
entries where only `STrack::refreshClipGainCurves` writes them. So
`onProjectPropertyChangedForLive` turns the key into
`sautofade::reapplyAll( currentProject_ )`, exactly as it turns the metronome
key into `liveLanesChanged()` (inv. 58's neighbourhood, proposal 21 L5).
Without it, changing the auto-fade was INAUDIBLE until some unrelated edit
happened to bump the chain — the silent-failure shape proposal 45 D3a names,
and `auto_fade_seam.qxa` asserts the negative directly: the property set back
to 0 must return the original file byte for byte with no other edit in between.

**NOT GATED HERE.** The fileNew call site itself has no gate — a .qxa cannot
reach `SMainWindow::fileNew`, only `close-project`'s copy of it, which
`auto_fade_seed.qxa` drives. The two are one line apart and the comment at each
says so; a seed added to one and not the other would show up as a new project
from the File menu behaving differently from one after File → Close, which no
gate in this repo can see.

## inv. 67 — a landing OPENS the take lanes or SAYS it did not, and the Unused recordings dock holds no project pointer (plan 53 §8 P6, Q11/Q12, §6.3, QBX-184)

Three things in `shell`, all of them about what the user can see after a take.

**Q11, THE LANDING.** A recorded take goes onto a take COLUMN, and a collapsed
track draws a column as one clip: the pass is there and it plays, and nothing
on screen says a second take arrived. So `applyLandingFeedback_` either
expands the take lanes or posts a line saying what happened. The cut-off is
`kMaxAutoExpandTracks` = 2, and it is about the ARRANGER rather than taste —
expanding a track adds one row per take, so a band pass across eight lanes
would rearrange the whole arranger at the moment the user is reaching for stop.

WHICH LANES GAINED A TAKE comes from the SAME `rejectedCount()` sampling the
skipped-lane report already uses. A lane that refused is exactly a lane that
gained nothing, so the two answers come from one measurement rather than two
that could disagree.

IT RUNS AFTER `endRecordCommit()`, so the expansion is NOT part of the undo
step: the take is the edit, how the arranger is folded is not, and an undo that
re-collapsed the lanes would hide the thing being undone. It announces itself
with `SProject::notifyArrangementChanged()` because `setTakesExpanded` is a
plain model write with no signal of its own, and
`SStdMixerView::onArrangementChangedRows` is already the slot for exactly this
class of change (its own comment names add-take / remove-take / stack split).

**Q12, THE LOCATOR.** `transport/locatorAfterRecord` is read at the END of
`stop()`, and the lateness is deliberate. The record mode and the quantise
setting are read at START because they must not move under a running take or
the commit would disagree with the capture; this one is consumed once, after
everything is committed, so reading it late is both harmless and what lets a
user change their mind during a take. `stay` leaves the locator where the take
stopped; the transport still stops either way and the standing limitation above
is unchanged.

*(Since QBX-374 the dock is named "Unused files" and also lists the media
folder's unreferenced files: inv. 90. What follows still holds for it.)*

**THE UNUSED RECORDINGS DOCK HOLDS ONLY STRINGS.** It is created in the
constructor like every other dock (inv. 4), bottom area, hidden on a first run,
placed thereafter by `ui/windowState` with no settings key of its own — and it
is deliberately **NOT on `destroyDocksToolbars()`'s detach list**. That is a
property, not an omission: with no pointer into the project there is nothing to
dereference after `closeProject()` deletes it. The obvious implementation —
keep the `SExternFile *` you found so the row can act on it — would have
exactly the crash inv. 61 records for the mixer pane, and stating the absence
here is what stops someone adding one.

It accumulates the SESSION's skipped lanes rather than the last pass's, because
`SAudioRecorder::skippedLanes()` is reset at the start of every press and what
a user wants is everything this session lost. The accumulation is in the VIEW,
not the recorder: "what have I been told so far" is view state, and the
recorder has no business growing a session-lifetime list for a dock to read. It
pulls the full list off the recorder when the signal fires, because the signal
carries a count and the first reason — all a status-bar line needs, less than
this dock wants.

**NOT GATED.** The dock's widgets have no bespoke gate: a scripted run has no
dock, and what matters is the SCAN, which `assert-unused-recordings` holds
directly. `files="1"` — moving a recording to the OS trash — is exercised by
nothing and is hand-verified; the PR says so. `SMainWindow::fileNew`'s own
seed call site is still unreachable from a .qxa (inv. 66).

## The clean-up sweep's three entry points (plan 53 §6.3, QBX-195)

P6 shipped `cleanup-takes` and nothing that invoked it: a user could open the
Unused recordings dock, read the list, and had no command to act on it — and
the dock's own tooltip named "Clean up takes", which did not exist. Three
surfaces reach it now, and all three go through ONE worker
(`SStdMixerView::cleanupTakesGesture`, see `main/timeline/CONTRACT.md`):

| surface | scope |
|---|---|
| **Edit > Clean up takes...** (`SMainWindow::cleanupTakesFromMenu`) | the CLIP SELECTION, or the whole project when nothing is selected |
| the arranger's **lane context menu** | the clicked track and the other selected tracks |
| the Unused recordings dock's **button** | the same as the Edit menu's |

**ONE ITEM IN EDIT, NOT TWO.** Its scope follows the selection, so there is no
"sweep selection" / "sweep project" pair for the user to choose between — the
confirmation says which it is about before anything happens. It is in **Edit**
rather than in a Takes menu because there is no Takes menu and one command does
not earn one.

**THE DOCK IS STILL READ-ONLY, and the button is an application of that rule
rather than an exception to it.** The button REMOVES NOTHING: it emits
`SUnusedRecordingsView::cleanupRequested()` and the shell runs the same gesture
the menu runs. What the dock's header forbids is a second destructive path with
its own confirmation to get wrong; one signal into one gesture is the opposite
of that. The button is there because the dock is where the user is looking when
they want the sweep.

**THE CONFIRMATION IS NOT OPTIONAL, AND A HEADLESS RUN DECLINES IT.**
`SCleanupTakesDialog::ask` returns false under `--test-case` without opening
anything (a modal nobody can dismiss is a hang, not a failure), and FALSE is
the load-bearing half: a scripted menu click must not sweep a project as a side
effect of being unable to ask. A case that wants the sweep supplies the answers
itself through `cleanup-takes-gesture`, which goes round `ask()` rather than
through it — `SMainWindow::cleanupTakesGesture`'s `scripted` flag is that one
seam, and it exists so the interactive path and the gated path are otherwise
the same code.

**NOT GATED.** The menu ITEM and the dock BUTTON are not clicked by anything:
no verb in the testkit triggers a QAction by name, and the dock has no widgets
in a scripted run. What is gated is everything from the gesture inwards
(`cleanup_takes_gesture.qxa`: scope resolution, the selection-to-`clips=`
translation, the decline branch, `includeOriginals`, one undo step, an event
take coming back) and the dialog's own surface
(`cleanup_takes_dialog_test.cpp`: the numbers are the ones it was handed, both
boxes default off, the zero case still offers them, Cancel is the default
button). The two wires in between — `editMenu->addAction(...)` and
`connect( view, &cleanupRequested, ... )` — are read, not measured.

## inv. 68 — the transport toolbar shows the PLAYHEAD and the TIME SELECTION, and each value arrives by its OWN signal (QBX-215)

`STransportReadout` sits right of Play / Stop / Record: `▶ <position>` and
`[ <start> – <end> ] (<length>)`, in the ruler's mode (`rulerMode`: bars as
bar.beat.tick, 1-based, a length 0-based; time as m:ss.mmm). It only formats;
`SMainWindow::refreshTransportReadout()` gathers the state.

- **The range is the ACTIVE arranger's**, read from the view
  (`SMVActualView::hasRange/getRangeStart/getRangeEnd`), never from
  `SProjectProps::Range*`: it is what the user SEES, live mid-drag, and each
  arranger view holds its own. `retargetTransportReadout()` re-points at the
  active one on `SViewTabs::activeRootChanged`. A zero-length range is no
  selection. *(Correction, 2026-12-03, QBX-350: this bullet also said "the
  arranger may show a default it made up and never stored". It no longer
  can: `loadRangeFromProject` shows exactly the stored range, and a new
  project's bars 5-9 are stored at creation by `srangeseed::seedInto` --
  File > New and `close-project`, never after a load and never in
  `SProjectProps::defaults()`. The made-up default was in any case an EMPTY
  range at 0, computed before the view's grid spec was set (QBX-288), never
  the bars 5-9 it was meant to be. The readout's `sel=` (the view) and
  `rangeRole=` (the properties, via `srecrange::resolve`) therefore agree;
  `range_seed_new_project.qxa` asserts it on a new project, with Home/End and
  the render dialog's time selection.)*
- **Bars go through the project's `twTempoMap` only**, exactly to ticks and
  then to the NEAREST tick: a bar line at 143 BPM is a fractional frame, the
  render boundary floors it, and a floor to ticks would read bar 10 as
  9.4.959.
- **Every value has its own signal, and none is `arrangementChanged`**:
  `globalLocatorMoved` / `locatorAdvanced` (the playhead), the arranger's
  `rangeChanged` (live, every drag step), `bpmTempoChanged` and
  `sampleRateChanged` (the tempo map and the rate), `propertyChanged` (the
  ruler mode). `arrangementChanged` fires after EVERY applied action, test
  verbs included: it would refresh for nothing on each edit, and it hid three
  missing connections from the case until it was taken out (measured).
- **The project is `SApplication`'s**, not `currentProject_`: a scripted run
  never goes through the attach sites, and the readout must show what the
  engine plays.
- **THE WIDTH DOES NOT FOLLOW THE POSITION**, and fixed-width digits are only
  half of that. **Correction, 2026-11-01:** this invariant said "fixed-width
  digits, so the toolbar does not twitch" and that was not enough. Equal-width
  glyphs keep the digits from shuffling; they do not keep the LABEL from
  resizing, and `9.4.959` is nine characters where `10.1.000` is ten — so the
  hint grew the moment the playhead crossed bar 10 and the tempo box, the
  master meter, the latency readout and every toolbar sharing the row moved
  with it. Measured through `describe()` in the running app: 65 px up to bar 9,
  73 px from bar 10, +7 px per further digit. The position label therefore
  RESERVES the width of the longest reading it can show (four bar digits) as a
  MINIMUM — not a fixed width, which would elide the bar number past the
  reservation instead of moving once. The selection label deliberately does
  not: it changes only when the user changes the selection, never with the
  playhead. `describe()` appends `posPinned=<0|1>`, and
  `transport_readout_width_is_stable.qxa` asserts it at all four bar-digit
  counts — one position cannot tell a reserved width from a measured one.
- **EVERY MEMBER OF THE ROW KEEPS A CONSTANT WIDTH** (QBX-364, the author:
  "all members of the title status display do have constant width, and the
  layout does not move"; reported on the latency readout, `0.0 ms` ->
  `15.3 ms`). **Correction:** the bullet above exempted the selection label
  and inv. 68's range reading (QBX-174) was hidden while empty; both moved the
  row. Now:
  - the **selection** reserves its widest reading (four bar digits at each
    end and in the length) as a MINIMUM, like the position;
  - the **range reading** has a FIXED width, the widest of
    `srecrange::allLabels()` (the finite vocabulary `label()` speaks; a new
    wording goes there in the same commit), and stays in the row while empty;
  - the **latency readout** has fixed-width digits and a MINIMUM its widest
    plausible reading (`↺ 9999.9 ms`) fits, its text spelt by one function
    (`latencyText_`) shared by the refresh, the reservation and the seam;
  - the **tempo box** has a FIXED width (its hint came from its range, so it
    never moved; pinned, it is a constraint the gate can read), and the
    **master meter** was already fixed at 96 px (`setPinnedLength`).
  `SMainWindow::describeTransportRow()` lists every widget of the transport
  toolbar as `<objectName>=<0|1>` from the widget's OWN constraints (min ==
  max, or a reserved minimum its hint fits; the readout answers for its three
  labels), then `latency=`; `STransportReadout::describe()` appends
  `selPinned=` and `rolePinned=`. Gate: `transport_row_width_is_stable.qxa`
  (`assert-transport-row`, `show-latency-reading`): every member pinned while
  the latency shows `--`, 0.0, 15.3, 999.9 and 9999.9 ms and back, the
  selection at one to four bar digits and cleared, and the reading through
  all five of its states. **Not gated:** pixels (a test run never shows a
  window, so no rectangle means anything; the claim is the constraints), the
  palette and tracks toolbars that share the row (fixed-size icon buttons),
  and the time ruler mode's widths beyond the bars reservation (equal
  character counts by construction). The cost is width: the selection
  reserves its four-digit reading even for `[ — ]`.

Gated by `transport_readout.qxa` through `assert-transport-readout` (no forced
refresh: it re-targets and reads the labels; `selFrames=` carries the raw
range frames for exactness claims, QBX-212) and `drag-range` (the real ruler
gesture; `phase=` splits it to look MID-drag). Sabotages that bite: floor
instead of nearest, no live `rangeChanged`, locator / tempo / ruler mode not
connected, a zero-length range shown. The release's own `rangeChanged` is a
second defence behind `saveRangeToProject()`'s `propertyChanged` and bites
nothing alone. Not gated: `locatorAdvanced` under real playback.

## inv. 69 — Track Detail follows the ACTIVE TAB's selection, and a dock that holds a track POINTER addresses it through the root that HOLDS it (QBX-231)

- `attachTrackDetail()` follows `SViewTabs::activeRootChanged` and, through
  `followTrackDetailRoot_()`, that root's `SStdMixer::selectedTrackChanged` —
  the mixer pane's rule (proposal 48 D12). It followed the master mixer
  alone, so a track selected in an arrangement tab (an asset opened in its
  own arranger) never reached the dock.
- A widget that holds a track pointer and submits an action about it asks
  `splacements::specOf()` for the address — never `pathOf( rootContainer() )`,
  which answers only for the master and came back empty for an arrangement's
  track. The insert strip, the native editor, and the dock's volume and pan
  faders (`stimeline::submitRooted`) all take the qualified spelling now.
- Gated by `arrangement_track_inserts.qxa`; each of the three halves — the
  strip's path, the dock's following, the fader's root — was sabotaged alone
  and the case failed each time.
- NOT GATED: Add Effect / Add Instrument themselves (a modal plugin browser,
  which no headless case may open — they submit to the same path the gated row
  commands use), and `restoreOpenEditors()` reopening a native editor on an
  arrangement's track (it returns at once under `--test-case`). The dock's
  METER still asks `ssolo::isLaneAudible()` against the master root.

## inv. 70 — the status bar SAYS a solo is engaged and WHERE, and the badge is the command (QBX-257)

- **ITS OWN PERMANENT WIDGET.** `SSoloIndicator` is added by
  `buildStatusBar()` beside `modeLabel_` and not inside it: `modeLabel_` is
  the mixer view's hover/drag mode line and would fight with it, while the
  transient `showMessage()` area — "Saved %1", the skipped-lane notice — is
  for notices that pass, not for state that persists until the user acts on
  it. The same reasoning inv. 64's B6 note records for the skipped-lane
  message, read in the other direction.
- **IT NAMES WHERE, and that is the whole value.** `SOLO` when the soloed
  lane is in the root on screen, `SOLO · Drums` when it is not,
  `SOLO · Drums (3 lanes)` for several in one other root, `SOLO · 3 lanes`
  when they are spread over several. In `global` scope (the QBX-256 default) a
  solo's effect is project-wide while its cause can be off screen, and
  "why is everything quiet?" is otherwise answered in a tab nobody is looking
  at. The master's label is read from the TAB BAR
  (`SViewTabs::tabNames().value( 0 )`) rather than spelled again here,
  because the badge's job is to send the user to a tab.
- **IT ASKS NO SOLO QUESTION OF ITS OWN.** Which lanes are soloed comes from
  `ssolo::soloedLanesInProject()`, the scope from `SProject::soloScope()`, and
  where a lane lives from `splacements::specOf()` / `rootHolding()` — which
  come out of one walk in one order, so the spelling and the root cannot
  describe different places. ssolorules.h's own header records the cost of the
  alternative: the audibility rule was written out three times and all three
  were wrong the same way.
- **THREE SIGNALS, AND EACH IS LOAD-BEARING.** `attachSoloIndicator_()` wires
  `SProject::soloSetChanged` (a flag moved, said in BOTH scopes — QBX-257
  added it for exactly this reason, see objects/mixer inv. 30),
  `SProject::soloTopologyChanged` (the SCOPE changed, which `setSoloScope`
  emits) and `SViewTabs::activeRootChanged` (the root on screen decides
  whether the badge must name where). The tabs outlive every project, so that
  one is wired once; the project's two are re-pointed per project.

  **THE TWO PROJECT SIGNALS OVERLAP IN `global` SCOPE, and that decides where
  the gate for the second one has to live.** A flag moving in `global` emits
  both, so the topology signal carries every update on its own there and
  `soloSetChanged` is pure redundancy; it is the SOLE carrier only in
  `arrangement` scope, where the topology signal is deliberately withheld.
  Measured: deleting the `notifySoloSetChanged()` call was NOT GATED over six
  sections of solo gestures until the case grew one that moves a flag WHILE
  the per-root scope is in force (section F of
  `solo_indicator_status_bar.qxa`).
- **ATTACH ONCE, NEVER AGAIN**, `soloIndicatorAttached_`.
  `describeStatusBar()` attaches on its first call because a scripted run
  never reaches the attach sites, and refreshes on NO later call — if it
  re-read the model each time, a build with none of the three signals
  connected would describe the right badge anyway and the gate would be gating
  nothing. `describeTrackDetailDock`'s rule, plus that reason.
- **THE COMMAND IS THE `QAction`**, `actClearSolos_`, carried by both the Edit
  menu ("Clear all solos") and the badge, so there is one owner of the enabled
  state, the two cannot drift, and the clear is keyboard-reachable and
  scriptable rather than reachable only through a mouse target that exists
  only while a solo is engaged.
- **THE CLEAR IS ROOTED PER LANE, NEVER PER TAB.** `clearAllSolos()` builds
  one `set-track-solo solo="0"` per soloed lane, each stamped with the root
  `splacements::specOf()` qualified it with. A macro rooted at the ACTIVE
  TAB's root would resolve "1" against whatever the user happens to be
  looking at — clearing a lane nobody asked about and leaving the soloed one
  soloed, which is the QBX-243/244/245 defect class in one line. One
  `SCompositeAction` means ONE undo step.
- **SYSTEM LANES ARE PRE-FLIGHTED OUT**, not left to `SSetTrackSoloAction`'s
  own refusal (AC5.2 / D6): `SCompositeAction::apply` rolls the WHOLE macro
  back on the first failing child, so one such lane would turn "clear every
  solo" into "clear none of them". None can appear today —
  `ssolo::collectSoloedLanes` walks `childLinks()` only and a system lane is
  deliberately not a member — so the test keeps that true rather than assumed.
  It looks at the LAST step only: a user track nested under the master lane
  reads `{-1,0}` and is an ordinary track the verb accepts.
- **THE CLICK SEAM DOES ITS OWN REFUSAL.** `clickSoloIndicator()` returns
  false when `actClearSolos_` is disabled, because `QAction::trigger()` emits
  whatever the enabled state — a seam that merely triggered would report
  success over a build that greys nothing, and "the badge does nothing when
  there is no solo" would hold over it.
- Gated by `solo_indicator_status_bar.qxa` (absent; on-screen; the off-screen
  discriminator `soloRoots=Drums` with the master tab active; the tab switch
  back; several over two roots; both scopes; and a flag moving INSIDE the
  per-root scope) and `solo_indicator_clear_all.qxa` (two solos at DIFFERENT
  indices in different roots, cleared from the master tab, one undo restoring
  exactly those two). **Eight sabotage arms, each applied alone, all eight
  bite**: the per-lane rooting, the active-tab read, the text that names the
  root, the set signal, the scope wire, the click seam's own refusal, the
  hide, and the single composite (one submission per lane instead).
- NOT GATED: the colour (taken from `QPalette::Highlight` so it follows both
  themes — a headless case cannot tell it from any other role) and the tooltip
  text, whose two scope sentences are asserted only through `soloScope=`. MUTE
  is deliberately out of scope: a mute is local and visible on its own lane,
  and a "something is muted" badge would light nearly always and teach the
  user to ignore that corner of the window.

## inv. 70a — ...and the same badge says a track is ARMED, and where

Asked for by the author beside inv. 70: "the same display for at least one
track is armed would also come handy". It IS the same display, so everything
above holds one flag over — and the mechanism is shared rather than copied.

- **ONE MECHANISM, `SLaneBadge`.** The counting, the root naming
  (`splacements::specOf()` paired with `rootHolding()`), the on-screen
  question, the explicit hide, the Highlight-role colour and the describe()
  shape live there; `SSoloIndicator` and `SArmIndicator` each supply only
  their lane set, their word, their three tooltip sentences and their
  describe() PREFIX. A second copy of the root-naming pair is exactly what
  ssolorules.h's header warns about, and it is the part of a badge that can be
  subtly wrong.
- **WHY AN ARM EARNS A BADGE.** Since QBX-260 the arm is what puts a lane in
  the live set: an armed track whose monitor is on has its input open and its
  instrument live. "What is armed" therefore stopped being a question only the
  Record button cares about, and an armed lane can sit in an arrangement tab
  nobody has open — inv. 70's case, one flag over.
- **A LOADED ARM COUNTS LIKE ANY OTHER.** Until QBX-382 a project saved with
  a track armed came back armed but NOT live (design D9), and the badge
  counted it because the track's own Arm button showed it. Since QBX-382
  (11b) there is no such arm: an instrument track loads armed AND live, and an
  audio-input track loads DISARMED, so badge, button and live set agree. The
  tooltip still states what an arm MEANS rather than claiming a device state
  the badge does not read.
- **`sarmcensus.h` IS A SIBLING OF `ssolorules.h`, NOT A SHARED WALK.** Solo's
  walk lives with the audibility RULE because solo's effect IS that rule (in
  `global` scope it follows the reference graph, not the lane tree). An arm
  never travels through a placement — what is armed is the lane the user armed
  — so folding the two together would put a plain flag behind a doorway marked
  "here be solo scope".
- **ONE SIGNAL, AND IT IS A SUPERSET.** There is no per-project arm signal to
  wire: `arm-track` is the only writer of the flag (every button and every
  script goes through the verb) and it ends in
  `SAppContext::liveLanesChanged()`. `SApplication` raises
  `liveLanesMayHaveChanged()` there, AFTER the rebuild, and the badge
  recomputes — "may", because the same call carries an input or monitor
  change. `SApplication` outlives every project, so the connection is made
  once; the tab signal moves BOTH badges.
- **THE DISARM IS ROOTED PER LANE, NEVER PER TAB**, system lanes pre-flighted
  out, one `SCompositeAction` for one undo step — `clearAllSolos()`'s three
  rules, for its three reasons.
- Gated by `arm_indicator_status_bar.qxa`: absent at rest; two arms at
  DIFFERENT indices in different roots; `armRoots=Arrangement;Drums` and
  `armOnScreen=0` with the master tab active; the painted text
  (`ARM · 2 lanes`); the solo badge unmoved by any of it (a shared base that
  leaked state between the two would show up there); the click; the seam's own
  refusal afterwards; and one undo restoring exactly those two flags. Watched
  failing: dropping the macro's per-lane root fails eight assertions, four of
  them the post-click ones; walking only the master root in the census fails
  the count and the list.
- NOT GATED: the colour and the tooltip text, for inv. 70's reasons. RECORDING
  is deliberately not this badge: that is a transport state the transport bar
  owns, while this is the SET of lanes a pass would capture into.

## inv. 71 — a track armed inside an ARRANGEMENT goes live, and is heard STRAIGHT OUT (QBX-286)

Until QBX-286 the live monitor walked the master root only, so an armed
instrument inside an arrangement reported `live=off tracks=0` with no refusal
and played nothing. Not intended (the author, 2026-11-07); proposal 21 gave no
reason for it. Where such a track should be HEARD is the author's answer of
2026-11-09: **straight out** — through its own chain, the arrangement's
folders and the ARRANGEMENT's master lane, then onto the device output after
the master's chain, wherever and whether the arrangement is placed. Rejected:
routing it through a placement's host track (positions map through slip, loop
and warp, N placements need a choice, and a stopped transport hears nothing),
and refusing visibly.

- **ONE CLOSURE OVER EVERY ROOT.** `SLiveMonitor::computeLiveClosure` runs
  `sliveplan::computeClosure` on the master and then on each registered
  arrangement mixer (name order), merged by `sliveplan::mergeArrangement`.
  Each root is walked on its own, so a MIDI consumer, a folder's members and a
  skip reason are that root's. The members go into `ordered`/`sources`/
  `midiFeeds` like any other, so every retire, ownership and exclusion loop
  covers them unchanged; `SLiveClosure::arrangements` says which root holds
  them, and `topLevel` stays MASTER-only. `refresh()` and `projectChanged()`
  both use it, so an instrument arm loaded inside an arrangement is as live as
  one on the master, and the load disarms an arrangement's audio-input arm
  exactly as it does the master's (QBX-382, 11b).
- **THE PLAN.** One node per arrangement, shaped like the master node: its
  members as `liveChildren`, the arrangement's master-lane inserts, fader and
  channel map. The nodes are summed AFTER the master's half ("live output"),
  so the master's chain is never applied to them. An arrangement's folders
  sum NO frozen inputs: its unarmed tracks sound from its capture, and their
  pages are in the arrangement's domain.
- **NO SEQUENCED FEED** (`twLiveTrackPlan::sequenced = false`). The pump
  hands such a track's inserts the plan's transport with `feedEnabled` off
  and the automation held at 0, and its fader curves are dropped for its
  static value: it has no position in the transport's domain, and its clips
  keep sounding from the arrangement's last capture (QBX-283 Option A).
- **NO MASTER MEMBER, NO SPLIT TO PROTECT.** With every member held by an
  arrangement nothing leaves the master's frozen sum, so the plan stays
  LINEAR whatever the master's shape (the RT adds the ring to a root page
  that already has the master's chain), `publishPlan` passes no epoch gate,
  and a disarm that takes only arrangement members has no tail (the epoch it
  would wait for is already there, so the tail would cut the ring and
  silence any master member still live).
- **THE ARRANGEMENT'S OWN MIXER.** `applyExclusion` runs `applyAudibility()`
  on every arrangement mixer (and on one just unregistered with members still
  live), so no freeze of the arrangement runs a processor the pump owns; its
  master lane is owned, retired and signed into `planSignature()` like the
  master's under a closure. `SProject::arrangementUnregistered` triggers a
  `refresh()` while an arrangement is live (the root is out of the dictionary
  and still alive at that point); a REGISTRATION does not, because a load
  registers arrangements before its post-load pass has disarmed the
  audio-input arms the file carried (QBX-382, 11b).
- Gates: `live_arrangement_arm` (unplaced; arrangement master lane 0.5, master
  lane 2.0: 0.278399 against the closed form 0.278385, every wrong route
  outside the band; released on disarm), `live_arrangement_with_master` (a
  master track and an arrangement track in one plan under a non-linear
  master: 0.497717 against 0.497995), `live_arrangement_no_feed` (a held clip
  in the arrangement is NOT played by the pump; a live note is) and
  `live_arrangement_master_plays` (the master's own material keeps playing
  under a master insert: 0.445281 against 0.445420) and
  `live_arrangement_placed` (placed in the master and armed while playing: its
  clip sounds ONCE, from the capture, 0.222748 against 0.222710, with no
  live-owned refusal). All five fail on main at their first `live=on`
  assertion.
- SABOTAGES, nine. Biting: no arrangement walk (all five, plus
  `live_skip_reasons`); the arrangement node without its master lane (`_arm`);
  the pump feeding arrangement tracks (`_no_feed`, `_placed`); no linear
  override (`_master_plays`); and the REJECTED design, the arrangement node
  through the master's chain as well (`_arm`, `_with_master`). NOT biting, and
  so NOT GATED: the no-tail rule for an arrangement-only disarm (it matters only
  while PLAYING with a master member still live, and no case measures that
  ring); the epoch gate on an arrangement-only plan (the master's epoch does not
  move for an arrangement's exclusion in any reachable case, so the gate passes
  either way); and the arrangement mixer's exclusion and master-lane ownership,
  even sabotaged TOGETHER, because QBX-283's capture hold already keeps every
  freeze away from a live arrangement. They stay as the guard that the pump is
  the only renderer of those processors.
- NOT GATED either: the master-shape refusal (`masterShapeRefusesMonitoring`)
  still applies to an arrangement-only lane, which is conservative; recording
  into an arrangement is QBX-247 and unchanged.

## inv. 72 — a view does not outlive the model it shows, and a RETIRED view hears nothing (QBX-300)

**A root that dies takes its tab with it, the master's included.**
`SViewTabs::onRootDestroyed` used to stop at index 1, reading "the master is
never closed" (a rule for the user's close button) as "the master editor never
goes". `closeProject()` detaches the whole shell before it deletes the project,
so the window's own close never met it; `open-project` and `close-project`
delete the project under a shell the window keeps, and `ensureArranger_()`
went on answering an `SStdMixerView` of the freed mixer.

**A head cuts its connections from senders that outlive the project when its
TRACK is destroyed** (`SSMVMixerControl::outlivingConnections_`: the meter
tick, the meter reset, `SLiveMonitor::skipsChanged`). Heads and views are
retired with `deleteLater()` and the project is deleted synchronously (a
`--test-case` run may not deliver the deferred delete for the rest of the run
at all). So between a project's delete and the retired head's
own, the head holds a reference to a freed `STrack`; the next app-wide signal
read it (`armTooltipText_`, from `reportSkips_()` in the next
`setCurrentProject`).

- GATED: `live_skip_reasons` section F asserts that open-project's
  `skipsChanged` emit reaches **0** listeners (a debug log line counting
  `receivers()`, never dereferencing one) — red without the head half on an
  ordinary heap. `qxa.poisoned_heap.live_skip_reasons` (Linux, glibc perturb)
  turns the master-tab half red: `describeTrackHead`'s `rootName()` on the
  freed mixer.
- NOT DONE until QBX-301 (below): `SStdMixerView` itself kept two
  `SApplication` connections and one `SSettings` connection to its content
  after its model died.

**The VIEW cuts its own outliving connections when its MODEL is destroyed
(QBX-301)** (`SStdMixerView::outlivingConnections_`): `SApplication::
globalLocatorMoved` and `locatorAdvanced` to the lane area, and
`SSettings::changed` to the lane area's wheel config, which `SMVActualView`
appends to the view's list. A census of every `connect()` in
`sstdmixerview.cpp` found these three and no other sender that outlives the
mixer; every other one is the mixer, its project, or a child of the view. The
two locator slots were a live use-after-free, not a theory: in the window
after `open-project`, one locator tick ran `SMVActualView::localPlayhead()`,
whose `smv_.rootName()` read the freed `SStdMixer` (SIGSEGV in
`SObject::getProjectSafe` under the glibc perturb, measured). The settings slot
reads only `SSettings`, so it was a dead view hearing rather than a read of
freed memory; it is cut with the rest because the rule is the sender's
lifetime, not what today's handler happens to touch.

**The window is ONE action wide in a scripted run, not the rest of the run.**
open-project and close-project delete the project inside a QUEUED handler, so
the editor's `deleteLater()` is posted from inside event processing, and the
runner's `processEvents()` after the NEXT action delivers it (measured: the
view's destructor ran there). A gate for this class must observe every sender
in that one action, which is why `assert-signal-receivers` takes a list. (A
`deleteLater()` issued directly by an action at loop level 0 is still never
delivered, which is what `drain-pending-deletes` exists for.)

- GATED: `mixerview_outliving_connections` records, with the master view up,
  how many listeners the six outliving senders reach (the view's three and the
  head's three), and asserts in the window after open-project and after
  close-project that each reaches exactly one fewer, and after the new project
  is shown that each is back. Sabotage, one at a time: leaving
  `globalLocatorMoved`, `locatorAdvanced` or `settings.changed` out of the list
  fails that signal alone; dropping the head's track-destroyed cut (QBX-300)
  fails `meterTick`, `meterReset` and `skipsChanged`; with the whole view half
  reverted, `qxa.poisoned_heap.mixerview_outliving_connections` SEGFAULTs on
  the locator tick its section D sends in the window.
- FILE → OPEN (QBX-301's second question). `closeProject()` detaches the shell
  and `deleteLater()`s it, then deletes the project; `openProjectFile()` then
  emits `SSettings::changed` (`setLastDir`), calls `setCurrentProject` twice
  (the second emits `skipsChanged` for an armed track), and only then returns
  to the loop that deletes the old shell. Not gated through the menu:
  `fileOpen()`'s modal dialog has no seam, and a `--test-case` run never binds
  its project into the window, so `closeProject()` would return at once and
  gate a different path. It is covered by the equivalent window instead: the
  case above shows that in it NONE of the six outliving senders reaches the old
  view or its heads, whatever File → Open's synchronous tail emits, and its
  project is armed so the reopen's second `setCurrentProject` does emit
  `skipsChanged`. ASan was not run for this ticket; the poisoned-heap variant
  is the memory evidence.

## inv. 73 — a SOLO flip is a live-plan rebuild trigger (QBX-307)

`SLivePlanBuilder` asks `ssolo::isLaneAudible` which unarmed lanes a live
folder (or, under Closure, the master node) reads as **frozen inputs**, so the
plan's membership is a function of the solo topology, and the plan is a
snapshot. The mixers hear a solo (`applyAudibility`) but the pump does not sum
through them: it sums the frozen inputs it was handed. Before this, nothing
rebuilt the plan on a solo, so a sibling a solo had just silenced went on
sounding through the ring until an unrelated arm, option, transport or load
rebuilt it.

`SApplication::setCurrentProject` connects BOTH `SProject::soloSetChanged`
(a flag moved, in either scope; the only one raised in `arrangement` scope)
and `SProject::soloTopologyChanged` (also the SCOPE changing, where no flag
moved) to `liveLanesChanged()`. Neither covers the other; in `global` scope a
flip raises both and the second rebuild takes the `sameSet` republish path.

Gate: `solo_rebuilds_live_plan` reads the PUBLISHED plan through
`assert-live-plan` (`SLiveMonitor::describePlan()`, off `LiveGraphPump::plan()`).
Measured on main `c9b7a256`: every post-flip stage still read
`[F live=Arm frozen=A,B]`. Sabotaged: removing the soloSetChanged wire fails
section 4 (arrangement scope) only; removing the soloTopologyChanged wire fails
section 5 (scope flip) only; a seam that recomputes audibility instead of
reading the pump PASSES on the unfixed build, which is why the seam reads the
pump.

Not covered, and measured open: a MUTE on a frozen sibling (`set-track-mute
trackPath="0,0" muted="1"` in the same shape) also leaves the published plan at
`frozen=A,B` — `isLaneAudible` reads `isMuted()` too, and nothing on a mute
rebuilds the plan (`planSignature()` asks only closure members and the master
lane). Whether that is audible depends on whether the muted lane's root page
goes silent on its own, which was not measured here; it is a separate ticket.

*Correction, 2026-11-27 (QBX-311):* it does not go silent, and the stale mute
was heard. A user lane's mute is a property of its mixer CHANNEL
(`STrack::onTrackMuteChanged`): the summing parent enforces it — the root
mixer nulls the plug, a folder `setClipMuted`s its entry — and the lane's own
root pages keep its material on purpose, so an asset can window a muted
track. The pump reads a frozen input straight out of those root pages, never
through the folder's `twTrackMix`, so the plan's build-time `isLaneAudible`
is the only place the live path honours a mute. Measured on main `3670ccab`
with `mute_rebuilds_live_plan` (A at RMS 0.2749 beside the 0.2309 input):
`dump-playback-capture` read 0.3591 in every 0.5 s window, muted or not — the
sum, where the input alone is 0.2309.

So a MUTE flip is a rebuild trigger too. `SProject::muteSetChanged` (readers
only, like `soloSetChanged`; mute has no scope and no topology half) is raised
by BOTH summing parents after their own pass — `SStdMixer::trackMuteChanged`
for a root child, `STrack::childTrackMuteChanged` for a nested lane — and
`SApplication::setCurrentProject` wires it to `liveLanesChanged()`.

Gate: `mute_rebuilds_live_plan`. With the fix the three windows read 0.3584,
0.2310 and 0.3584 (before, muted, unmuted), the longest near-silent run is 1
frame, and the plan reads `frozen=` while muted. Section 3 mutes a TOP-LEVEL
lane under Closure (a unity master insert), which is the root mixer's raise
site: `[master live=F frozen=C]` loses `C`. Sabotaged: no `SApplication`
wire fails sections 1 and 3 and the muted energy (0.3584); no root-mixer raise
fails section 3 only; no folder raise fails section 1 and the muted energy
only. The UNMUTE stages bite none of these, by construction — a plan that
never moved still lists the lane — and stay as the other direction of the
claim.

Not measured: a mute on a closure MEMBER (the armed lane, or the folder
itself). Members join the plan whatever their audibility, so that is a
different question from frozen-input membership.

*Since proposal 60 M8 (QBX-413)* a plugin's REAL latency change is a rebuild
trigger too, because M10 builds the live path latencies and the backing delay
D into the plan. `SPluginSlot` raises `SAppContext::pluginLatencyChanged()`
(queued, after it re-published the path; never for a re-report of the same
value) and `SApplication` hands it to `SLiveMonitor::pluginLatencyChanged()`,
which runs `refresh()` and counts a plan it published in answer as
`latencyRepublishes=` at the end of `describePlan()`. Beside it,
`SAppContext::pathLatencyPublished()` (raised by every
`SProject::publishLatency()`) makes `SApplication` call
`twSpeaker::followPathLatency()`, so a RUNNING transport's read-ahead follows
any publication at once (playback CONTRACT, the read-ahead section). Gate:
`latency_change_republishes_live_plan` (one republish for a real change, none
for a same-value edit or fifty same-value resets).

## inv. 74 — Edit > "Purge unused clips..." is greyed on the same list it confirms and the verb indexes (QBX-319)

The menu entry for `purge-unused-clips`. Its model side is model/CONTRACT.md
"Loaded orphans"; this is the shell's part.

**ONE LIST.** `refreshPurgeUnusedClipsEnabled_()` greys the item on
`sunusedclips::list().isEmpty()`, `purgeUnusedClipsGesture()` builds the
dialog's rows from the same list, and the rows it submits are indices into
that list. Nothing here counts or sorts on its own. A second reading could
tick one clip and release another.

**GREYED ON `aboutToShow()`**, not by a model signal: no signal announces a
change to the list (a load, a purge), and the menu opening is the only moment
the answer is read. The seams emit that same signal before they read
(`purgeUnusedClipsMenuEnabled()`) or trigger (`triggerPurgeUnusedClipsMenu()`).
So a missing `connect()` leaves the item greyed for good, and a case sees it.
The trigger seam refuses a greyed item itself, because `QAction::trigger()`
fires one anyway.

**THE CONFIRMATION DECLINES HEADLESS.** `SPurgeUnusedClipsDialog::ask` returns
false under `--test-case` without opening anything. A case that wants the
purge supplies the rows to `purgeUnusedClipsGesture()`, which goes round it,
the `cleanup-takes-gesture` split.

**THE COUNT COMES BACK THROUGH A SINK** (`SPurgeUnusedClipsAction::reportTo`).
The verb leaves no undo step, so the history deletes it after the submit.

**NOT GATED.** No case clicks the item through a real `QMenu` popup. The
seams emit `aboutToShow()` and call `QAction::trigger()`, which is what a
popup does on the way. The dialog's `exec()` path (OK with boxes ticked) is
hand-verified. Its widget surface is gated by `purge_unused_clips_dialog_test`.

## inv. 75 — File > "Project Settings..." opens the per-song dialog on the APP's project, and never exec()s headless (QBX-326)

The item sits under File after Render..., before Set Audio Device to Project
Rate. It is greyed with no project, by `syncPaletteToProject` (the one place
Save as..., the tempo box and the device-rate toggle are greyed too), and its
`menuRole` is `NoRole`: Qt's text heuristic would otherwise give an item
containing "setting" the PreferencesRole on macOS and move it into the
application menu beside Options.

`openProjectSettings()` reads `SApplication::getCurrentProject()`, not
`currentProject_`, for the reason `onRecordTriggered()` gives. Under
`--test-case` it builds the dialog, logs `[PROJECT-SETTINGS] would open (test
mode, not shown): <describe>` and returns: `exec()` headless is a hang. The
dialog itself is `servicesui` inv. 13.

**THE TEST SEAM BINDS ONCE.** A `--test-case` run never routes its project
through this window, so the palette is unbound and disabled for the whole run.
`describeProjectSurfaces()` binds it (`syncPaletteToProject(app project)`) on
its first read and records the project in `paletteProject_`; later reads force
nothing, so a checked state seen after that arrived through `propertyChanged`
-> `onProjectPropertyChanged`. `noProject` syncs with nullptr (what
`fileClose()` does) and the next read re-binds; the `propertyChanged`
connection is `Qt::UniqueConnection` so a re-bind does not double it.
`triggerProjectSurface()` refuses a disabled action itself, since
`QAction::trigger()` would not.

**A REMOVED KEY IS ITS DEFAULT.** `onProjectPropertyChanged` and
`SApplication::onProjectPropertyChangedForLive` read an INVALID value as the
key's read default, because the undo of an Apply on a key the project never
had REMOVES it (`SProject::removeProp` emits `propertyChanged(key,
QVariant())`), and `QVariant().toBool()` is false, which for
`deviceAtProjectRate` is the wrong answer.

**NOT GATED.** No case opens the real `QMenu` or `exec()`s the dialog; the
modal path (Apply, OK, the toolbar following, Ctrl+Z) is the PR's hand check.

## inv. 76 — a take recorded into an ARRANGEMENT lands in it, through its placement (proposal 58, QBX-247, QBX-330)

The author's decisions of 2026-11-30, recorded on QBX-247: recording into an
arrangement works, for MIDI and for audio, and the master's time is mapped
into the arrangement's through the placement — with the walk the
arrangement tab's cursor takes (`splayhead::visits`, model CONTRACT
§splayheadmap), so a take and the cursor cannot disagree about where the
arrangement is heard.

1. **Every root is collected.** Both recorders walk the master and then every
   arrangement **sorted by name** (`srecroots::all`; `arrangements()` is a
   QHash, and the collection order is the contract between capture and
   placement). Each armed entry carries its root, and every site that indexes
   its path resolves THAT root: the lane, the mode (`srecmode::resolveMode`),
   the edit group and its members (a group is a group in one root), the
   growing clip, the landing feedback, and the root on the submitted verb
   (`setPathRoot`). The seven `check_root_resolution: suspect QBX-247`
   markers are gone.
2. **A pass is a traversal.** An arrangement lane's material is cut into the
   arrangement's PASSES (`srecroots::passes`): one per traversal of its
   region, whatever caused it — a loop wrap, a second placement, the master's
   cycle, a comp edge on a master take column. Input while the arrangement is
   not heard is DROPPED and counted (`SMidiRecorder::describe()` `dropped=`).
3. **Where a pass lands.** An EVENT pass bounded by a loop lands at the loop
   start and spans the loop (plan 53 §3.1 step 5's cycle rule), so the passes
   of one loop are takes on one column; any other pass lands where it was
   first heard (the punch-in rule). An AUDIO pass always lands where it was
   first heard, with the loop's END as its extent when a loop bounds it: the
   capture frames in front of it were played while the arrangement was not
   heard. The master's plain-pass snap is not applied to arrangement passes —
   they are cut at exact model positions.
4. **What is refused, and said.** An armed lane in an arrangement no placement
   reaches is skipped with "'<Arr>' is not placed in the master"
   (`splayhead::reachable`), and a press with nothing else armed is refused
   with it; an AUDIO pass through a stretch or warp is not placed and its lane
   says "'<Arr>' is stretched where it is placed; audio cannot be recorded
   through a stretch"; MIDI records through a stretch. The "Cannot Record"
   box shows `SApplication::recordRefusal()` — the reason of the recorder
   that had something armed — instead of the audio recorder's message
   whatever was armed.
5. **The growing clip** of an audio take on an arrangement lane grows in the
   arrangement, in its frames, and starts over at each pass — only while
   every placement of the arrangement is HELD on its last good capture
   (QBX-283, `srecroots::held`); otherwise the lane grows nothing, because the
   clip would re-render the master mid-take.
6. **After the take**, the recorder leaves the arm as it was, so a held
   arrangement keeps playing its previous capture in the master until the
   disarm (QBX-283, the author's decision, kept) — and the press says so:
   "recorded into '<Arr>'; disarm to hear it in the master", logged and shown
   on the status line, only for an arrangement that IS held.
7. **One press, one undo step**, across roots, as before (plan 53 §5.4).

**Two defects found on the way, both fixed here because the path runs through
them.** (a) `place-recording` and `place-midi-recording` resolved their LANE in
their root but built their plan as a composite with NO root, and a composite
hands its children its own root: a pass for `Arr:0` landed on the master's
lane 0. Both set the plan's root now. (b) Every clip added to a lane
invalidates [0, INT64_MAX), and `SCut::mapChildRangesToSelf` warped that
range through a stretched placement BEFORE clamping it — an int64 overflow, the
Fraction red-line assert (abort) in a debug build. It clamps to the window's
own source span first.

Gates: `arr_record_midi_master`, `arr_record_midi_tab`,
`arr_record_midi_two_placements`, `arr_record_midi_master_cycle`,
`arr_record_midi_comp`, `arr_record_midi_unplaced`, `arr_record_audio_loop`,
`arr_record_audio_late`, `arr_record_audio_stretched`,
`arr_record_audio_growing`, `arr_record_held`, `arr_record_undo`,
`arr_stretched_placement_edit` (plus R0's `arr_visits_seam` and
`arr_cursor_comp`).

**NOT GATED.** The growing clip's PAINT (only its model state is asserted); a
partial skip in a MIXED press (one MIDI lane refused for an unplaced
arrangement while another records) is logged and in `describe()`, but not
shown on the status line; the status note after a punch-out that ends the take
by itself (it is raised from `SApplication::stopRecording`).

## inv. 77 — the palette's RECORD-MODE SELECTOR edits the PROJECT's mode, and only its default item writes the INI (plan 53 §5.2, QBX-170)

One palette cell beside Punch: a button whose glyph is the project's mode
(`Tk` takes, `Ts` takes-split, `Od` overdub, `Rp` replace) and whose menu holds
the four modes as an exclusive group, then "Use as default for new projects".
A menu button and not a combo because the palette is a grid of 24 px cells,
and the default item needs a menu to live in.

1. **A PICK IS AN UNDOABLE PROJECT EDIT** (the author's decision of
   2026-12-02): `pickRecordMode_` submits `set-property recordMode undoable=1`,
   one undo step that dirties the project, like the Punch toggle (inv. 28) and
   Project Settings' Apply (inv. 75). Its undo removes the key when the
   project never stated one. Picking the mode already in force
   (`srecmode::projectMode`, what the recorders read) submits nothing.
2. **THE SELECTOR SHOWS THE PROPERTY**, never its own last click:
   `refreshRecordModeSelector_` reads `srecmode::projectMode` on bind
   (`syncPaletteToProject`) and on `propertyChanged(recordMode)`, so a script,
   Project Settings, an undo and the selector all move it alike; a refused or
   no-op pick puts the check back. Like every palette control it also
   re-reads the project on `SProject::loaded()`, because `load-project`
   replaces the properties without a `propertyChanged` (inv. 78, QBX-349).
3. **ONLY THE DEFAULT ITEM WRITES `midi/recordMode`**, and it writes nothing
   else: `srecmodeseed::storeAsDefault` stores the project's mode in the INI's
   spelling (`takes` -> `new-take`, the others as themselves), with no
   property and no undo step. A pick never reaches the INI. The Options ->
   Recording page remains the key's other writer (QBX-192) and now offers
   `takes-split` too, which the seed already read back as itself.
4. **THE HEAD'S MARK** is timeline inv. 14's: a dot on R, shown only when the
   lane's resolved mode differs from the project's.

Gates: `transport_record_mode_selector` (the pick, its undo, no-op picks, the
selector following `propertyChanged`, a refused mode, and the head's mark on a
fresh head and on the arranger's own) and `record_mode_ini_seed` (the default
item, because that case OWNS `midi/recordMode`: a pick does not write the INI,
the item writes the INI's spelling and nothing in the project, and the seed
reads it back). **NOT GATED:** the menu's popup itself (`QToolButton::
InstantPopup`; the seam triggers the items), the glyph's pixels (the
`iconText` set beside the icon is what is read), and the status-bar message.

## inv. 78 — after `load-project` the palette shows the LOADED file: it re-reads every property on `SProject::loaded()` (QBX-349)

`load-project` loads INTO the bound project: it resets the properties to
`defaults()` and merges the file's keys over them (QBX-169), and sends no
`propertyChanged` for either step (persistence inv. 5c). Every palette control
followed `propertyChanged` alone, so after a scripted load the snap, grid,
metronome, cycle and punch toggles, the record-mode selector and the
"Set Audio Device to Project Rate" check went on showing the PREVIOUS
document. File -> Open never had the defect: it builds a new project and
`syncPaletteToProject()` reads everything on the bind.

1. **ONE SIGNAL, THE LOAD BOUNDARY.** `syncPaletteToProject()` connects
   `SProject::loaded()` (QBX-316's boundary, raised once per SUCCESSFUL load,
   after the post-load passes) to `onPaletteProjectLoaded_()`, pointer-to-
   member with `Qt::UniqueConnection`, which re-reads through
   `readPaletteFromProject_()` -- the same function the bind uses, so the two
   cannot drift. It acts only for the project the palette is bound to.
2. **WHY NOT A `propertyChanged` PER KEY.** Not every listener of
   `propertyChanged` only SHOWS. `SApplication::onProjectPropertyChangedForLive`
   ACTS: `autoFadeMs` re-applies every lane's fades and invalidates its pages
   (`sautofade::reapplyAll`), `metronome` rebuilds the live plan,
   `deviceAtProjectRate` re-arms the engine's device-rate choice. A load has
   already built every clip with the file's own fade, so per-key signals
   would re-render a document that was just rendered, and they would break
   persistence inv. 5c, the author's decision that a load emits none, as
   File -> Open emits none. A view that shows a property listens to the
   boundary instead.
3. **THE LISTENERS, AND WHAT A LOAD DOES FOR EACH** (the survey of every
   `propertyChanged` connection, 2026-12-03):
   - the palette and the device-rate check (`onProjectPropertyChanged`): now
     re-read on `loaded()`, this invariant;
   - the transport readout (inv. 68) and the RULER's range: they already
     followed a load, measured on main. `rebindAfterLoad_()` builds a new
     arranger, which reads the stored range in its constructor
     (`SMVActualView::loadRangeFromProject`), and the readout re-targets to
     it (`activeRootChanged` in the app, the describe seam in a scripted run)
     and refreshes because the arranger changed;
   - `SMVActualView`'s repaint: the arranger is rebuilt, and paints from the
     properties;
   - Track Detail's sections (timeline): re-applied on every `setTrack()`,
     and a load clears the selection, so a section is next shown after a
     re-read;
   - `SApplication`'s live listener (auto-fade, metronome, device rate):
     left SILENT, as QBX-169 left it. Auto-fade: the load built the clips
     with the file's value, so nothing is stale. Metronome and device rate:
     what a load into the same project does NOT do is the project SWITCH
     (`setCurrentProject`, which pushes the device-rate choice and runs
     `SLiveMonitor::projectChanged()`); that is inv. 60's and the testkit's
     "load-project vs open-project", and a script that needs it uses
     `open-project`. `syncCyclePlayback()` is not called on a load either:
     both play paths push the cycle from the properties before output
     starts.

Gate: `load_project_refreshes_transport.qxa` (each palette control on both
sides of two loads; the second loads a file with no `punch` key into a
project with Punch on, and Punch reads off on the property, the button and
the readout), plus `transport_range_reading`'s post-load button. **NOT
GATED:** the Punch tooltip (`refreshPunchToggle_`), which no describe reports,
and the live listener staying silent (nothing reports a reapplyAll).

## inv. 79 — the USER VAULT has one owner, `SVault`, and with no vault nothing changes (plan 59 V0, QBX-356)

`SVault` (`svault.h`) answers "is there a vault, where, which one" and
nothing else yet; V1's index (QBX-357) and V6's roaming preferences
(QBX-358) hang off it, reading `root()` and listening to `changed()` rather
than resolving the location themselves.

1. **Where it is, in this order.** `SMARAGD_VAULT_DIR=off` -> DISABLED.
   `SMARAGD_VAULT_DIR=<dir>` -> that folder, created if missing, and it WINS
   over the INI (the knob isolates a test's processes, as
   `SMARAGD_MEDIA_CACHE_DIR` does). Otherwise the INI's `vault/path`
   (`SOpt::VaultPath`, a machine fact, a NEW key: no frozen key moved,
   plan 51) -> OPENED, never created. Otherwise ABSENT. Resolved once, by
   `SApplication`'s constructor beside the sidecar store, and it never asks.
2. **A configured folder that is missing at startup is UNAVAILABLE, not
   recreated.** It is an unmounted drive or a sync that has not run; a new
   `.vault/id` at its path would fork the vault when the old one comes back.
   Nothing is created there until the user chooses it again, and the
   first-use dialog then proposes that same folder. *(A decision this
   milestone made: plan 59 §3.1 says only that nothing is created before the
   user confirms.)*
3. **The skeleton.** `.vault/id` is a random UUID, written exactly once,
   NEVER rewritten, not even with the same bytes; an existing one is adopted
   as is, and an empty one makes the vault unavailable rather than being
   rewritten. `.vault/format` is `1`, written only when missing; a present
   one, whatever number it holds, is left alone (a newer build elsewhere may
   have written it). Both through `QSaveFile`. V0 writes nothing else.
4. **First use asks, and headless says no** (plan 59 §8.1).
   `SVault::request()` asks only when a vault is neither open nor disabled
   nor owned by the environment; the question is `SVaultDialog::ask()`
   (servicesui inv. 14), proposing `<Documents>/<product name> Vault` with
   the name READ from `applicationDisplayName()`. A confirmed folder goes to
   `choose()`, which creates or adopts it and only then stores `vault/path`;
   `forget()` removes the key and no file. Both refuse while the environment
   owns the location.
5. **No vault, no change** (plan 59 inv. 9): with nothing configured, the
   startup reads one INI key and touches no file, and nothing else in V0
   consults the vault.

Counters (`created`, `idWrites`, `formatWrites`, `asks`, `declined`) are part
of `describe()` because "written exactly once" is a claim about WRITES, which
a byte compare cannot see. Gate: `vault_absent_headless.qxa` (no vault, a
headless first-use request and the Options Choose create nothing) and
`qxa.vault_xproc` (`tests/run_vault_xproc.cmake`: nine processes over one
vault and one INI — created by the environment, a second start byte-identical
and write-free, an existing id adopted through the environment and through
the INI, the INI opened at startup, a refused choice (a file) storing nothing and
keeping the open vault, the environment winning over the INI,
`off` creating nothing, Forget keeping the folder, a missing configured
folder not recreated). **NOT GATED:** the real dialog and its Browse button;
the `<Documents>` location on Windows and macOS (Linux CI proves only the
spelling of the folder name); what happens when two devices create a vault
in the same synced folder before either has synced (two ids race; plan 59
does not address it); a manual `--test-case` run WITHOUT
`SMARAGD_CONFIG_DIR` opens the developer's configured vault (V0 at most
completes a missing skeleton there; V1, which scans, should decide whether
test mode ignores it, as
`SSettings::setTestMode` does for device ids).

## inv. 80 — the vault's INDEX is per machine, hashes BYTES lazily, and writes nothing into the vault but a sidecar the user asked for (plan 59 V1, QBX-357)

`SVaultIndex` (`svaultindex.h`) is the vault's per-machine index. It re-binds
on `SVault::changed()` and never resolves the location itself (inv. 79).

1. **Identity is SHA-256 of the file's bytes** (`QCryptographicHash`),
   written `sha256:<64 lowercase hex>` (plan 59 §3.3, D4, inv. 1). Not
   `twcontenthash`, which hashes decoded PCM and is a cache key.
2. **Lazy, on one worker.** A scan only STATS. A path whose (size, mtime)
   equals what the index holds keeps its hash unread; anything else is queued
   for a private one-thread `QThreadPool`. A result is applied on the GUI
   thread only if the file's size and mtime did not move while it was read (a
   sync tool still writing); otherwise the next scan queues it again. A
   renamed file is a new path and is hashed again; its hash finds it.
3. **The index lives at `<base>/<vault id>/index`**, `<base>` being
   `SMARAGD_VAULT_INDEX_DIR` (tests; every qxa case gets its own under
   `test-config/<case>/vault-index`) or `CacheLocation/vault`. A base that
   would put it inside the vault is refused and the index stays in memory
   (inv. 3: no shared index in the synced folder). JSON through `QSaveFile`;
   a missing, foreign or unreadable index is ignored and rebuilt.
4. **What is an item:** every regular file below the root except names
   starting with `.` (and everything under such a folder: `.vault/`,
   `.prefs/`, `.trash/`, and the sync tools' own bookkeeping and temp files),
   sidecars, conflict copies, and folders reached through a symbolic link.
   *(The dot rule is a decision this milestone made; plan 59 names only
   qbx's own dot-folders.)* Two files with one hash are ONE item with two
   locations, logged once, neither touched.
5. **Conflict copies** (§3.11): `name (conflicted copy <date> <time>).ext`
   (Nextcloud), `name.sync-conflict-<date>-<time>[-<dev>].ext` (Syncthing),
   `name (<who>'s conflicted copy <date>).ext` (Dropbox) are recognised by
   pattern, never indexed, listed with the file they copy, and logged ONCE per
   process and vault, naming both files. A conflict copy of a sidecar is a
   conflict too.
6. **Sidecars** (§3.4): `<file>.qbxv`, `{format, hash, size, tags, note,
   added}`, read on every scan. An item's tags come from the sidecar beside
   one of its files, else from a sidecar whose own file is gone and whose
   `hash` names the item — RE-PAIRED by hash; a scan does not move the stray
   sidecar. `writeSidecar()` is the only writer (a user's tag, later "Add to
   vault"); it hashes first if needed, keeps `added`, and writes nothing when
   the bytes would not change. A scan never writes into the vault (inv. 2).
   - 6a. **A stray sidecar is merged when its item is next written**
     (QBX-367, the author's answer of 2026-12-05). `writeSidecar()` takes
     every sidecar whose own file is gone and whose `hash` is the item's —
     re-paired or not, so also where the item already has one beside a
     file — and merges it into what it writes: the UNION of the tags; the
     note written now, followed (after a blank line) by each stray's note
     that is non-empty and not already contained in it, so both are kept
     when they differ; the earliest `added`. The merged sidecar is written
     atomically beside the path tagged, and only THEN the strays are
     removed (a failure between leaves two sidecars, never none; one that
     cannot be removed is logged and merged again next time). With several
     locations of the item the strays go with the one tagged. Only
     sidecars move; no user file is touched. A consequence of the union:
     the write that merges a stray cannot also remove one of its tags, nor
     clear its note; the next write, with no stray left, can.
7. **The watcher and the startup scan.** A `QFileSystemWatcher` on every
   indexed folder rescans after a 300 ms debounce; bind schedules a scan from
   the event loop (startup, or a new vault), so what a sync tool brought in
   while qbx was closed is picked up. With no vault the index is inert and
   touches no file (inv. 9).

Gate: `vault_index.qxa` (one process: the known hash of a fixed text file,
one item in two places, a dot-folder skipped, the three conflict spellings
recognised and reported once, an unchanged rescan reading nothing, a changed
file rehashed once, a rename found by hash, a sidecar written only by tagging
and re-paired by hash after it was moved, a file without one still an item,
the watcher picking up a new file in a new and in an existing folder, and
— 6a — a stray merged into the sidecar beside the file tagged, also where
one was already there, and removed) and
`qxa.vault_index_xproc` (`tests/run_vault_index_xproc.cmake`: every index
hash against CMake's `file(SHA256)`, the vault's tree exactly the generated
files plus `.vault/id` and `.vault/format`, a second start rehashing only the
renamed and the changed file, a deleted index rebuilt to the same hashes,
and — 6a — a stray written by the driver merged: the tree then exactly the
user files plus the one sidecar beside the file tagged, the merged JSON's
tags, note and `added`, and every user file's SHA-256 unchanged).
**NOT GATED:** real sync tools (only their file names are); the watcher's
latency on Windows and macOS, and a file modified IN PLACE without a folder
event (the next startup scan catches it); a change that keeps both size and
mtime (it is not rehashed, by design); the drop of a hash read while the file
was still being written; very large collections — the stat walk runs on the
GUI thread, and Linux's inotify watch limit bounds the watcher; (6a) a stray
whose removal fails (only the log path), and a sync tool bringing the stray
back from another device after the merge (it is merged again, a union).

## inv. 81 — WORK-STYLE PREFERENCES ROAM WITH THE VAULT, one file per group; precedence is decided in `SSettings::value()` alone (plan 59 V6, QBX-358)

`SSettings` (`ssettings.h`) answers every key. A key in a ROAMING GROUP
(`sprefgroups.h`) is answered by `<vault>/.prefs/<group>.json` first, then by
this machine's INI, then by the caller's default; a MACHINE FACT is the INI
alone, as is every key while no vault is bound. `SRoamingPrefs`
(`sroamingprefs.h`) reads, writes and migrates the files and is owned by
`SSettings`; nothing else reaches it, so no caller can skip a step.

1. **Precedence: the vault's group file, then the INI, then the default**
   (plan 59 §3.10), in `SSettings::lookup_()`, which `value()`, `contains()`
   and `sourceOf()` all call. With no vault, `SMARAGD_VAULT_DIR=off`, or a
   vault that is unavailable, nothing is bound and every key reads the INI as
   before (plan 59 inv. 9).
2. **A write goes to the group file AND the INI.** `setValue()` on a roaming
   key while bound rewrites that group's file whole through `QSaveFile`, after
   re-reading it from disk, changing one entry and keeping everything else in
   it (another device's values, a newer build's keys); it also writes the INI,
   so the INI keeps the latest value for a run without the vault. A value equal
   to the one stored writes nothing. `remove()` takes the key out of both.
   *(A decision this milestone made: the plan names the precedence, not where
   a write lands.)*
3. **One file per group, and a write touches only its own** (plan 59 inv. 3):
   `recording.json`, `mixer-sampler.json`, `look-and-feel.json`,
   `media-browser.json`, each `{ "format": 1, "group": <stem>, "values": {…} }`
   with sorted keys, so equal values are equal bytes. The newest write of a
   group wins whole. A file a sync tool replaced while qbx runs is read again
   (the cache is keyed on size, mtime and ctime).
4. **First use copies once.** When a vault is bound and this machine's INI key
   `vault/prefsMigrated` does not list its id, every roaming group whose file
   does NOT exist gets the INI's values for its keys (no INI values, no file);
   then the id is added. A group file that exists is never overwritten by the
   migration, and a second start migrates nothing. Marked only when every copy
   landed AND something was copied: a first use with nothing to copy writes
   nothing at all, the INI included (V0's "nothing goes into the INI" for an
   environment vault holds), and since a later first use still copies only
   into groups with no file, no vault value can be overwritten by it.
5. **A conflict copy is never read, and is reported once per process**,
   naming both files: only `<stem>.json` is read; `… (conflicted copy …).json`
   (Nextcloud, ownCloud, Dropbox's `(…'s conflicted copy …)`),
   `….sync-conflict-<date>-<time>-<id>.json` (Syncthing) and
   `…_conflict-<date>-<time>.json` (ownCloud) are recognised. Neither file is
   touched.
6. **A restore never writes.** Binding, reading and a reader's fallback
   write nothing: a vault value this machine cannot offer (a plugin format it
   lacks, a solo scope a newer build added) is handed on as stored, the reader
   falls back for this run, and the file keeps it. A group file that exists but
   cannot be parsed reads as empty and is never rewritten: a write to that
   group is refused and lands in the INI alone.
7. **A `--test-case` run binds only a vault `SMARAGD_VAULT_DIR` names**, never
   the developer's configured `vault/path` (the reason `setTestMode()` exists
   for the device ids): a case's `set-option` must not land in a synced vault.
8. **Binding announces what moved.** `attachVault()` (called by
   `SApplication` right after `SVault::init()`, before `main()` reads the log
   and theme keys) binds now and re-binds on every `SVault::changed()`;
   every roaming key whose answer moved is emitted through `changed()`, so
   the solo scope, the monitor policy and the default monitoring (inv. 99)
   follow a vault chosen mid-session.
9. **Every key is classified.** A key no row matches is treated as a machine
   fact and logged once at run time; `tools/check_pref_groups.py`
   (`ci/gates.sh`) fails when a key spelled in the product sources matches no
   row, and when this table and `sprefgroups.cpp` disagree. A new key is
   classified in both, in the commit that adds it.

The table (`key` | match | group). `prefix` matches the key and every key
below `key/`.

<!-- pref-groups:begin -->
| Key | Match | Group | Why |
|---|---|---|---|
| `midi/recordMode` | exact | recording | the record-mode seed for new projects |
| `midi/recordQuantize` | exact | recording | input quantise while recording |
| `midi/recordCatchRangeMs` | exact | recording | catch range of a take |
| `transport/locatorAfterRecord` | exact | recording | where the locator goes after a take |
| `takes/expandOnLanding` | exact | recording | take lanes opening on landing |
| `takes/extendReveals` | exact | recording | what extending a take group's edge reveals, a way of editing takes (QBX-472, inv. 110) |
| `audio/autoFadeMs` | exact | recording | the auto-fade seed for new projects |
| `metronome/level` | exact | recording | metronome |
| `metronome/clickWhileRecording` | exact | recording | metronome |
| `transport/constrainDelayCompensation` | exact | recording | whether the live lane delays the backing (proposal 60 D3, D15) |
| `transport/countInBars` | exact | recording | count-in |
| `transport/preRollBars` | exact | recording | pre-roll |
| `midi/chaseNoteOns` | exact | recording | how this person starts playback mid-note, a work style (QBX-365; was machine) |
| `recording/defaultMonitorMode` | exact | recording | what a Default track monitors, the audible default monitoring (QBX-141) |
| `mixer/sections` | exact | mixer-sampler | mixer display options |
| `mixer/soloScope` | exact | mixer-sampler | solo scope (the audible one, D9) |
| `mixer/monitorArming` | exact | mixer-sampler | whether a monitor mode needs the arm |
| `mixer/masterSide` | exact | mixer-sampler | which side of the mixer pane the master strip sits on (QBX-136), a mixer display option like `mixer/sections` |
| `sampler/defaultView` | exact | mixer-sampler | the sampler's default view |
| `mouse/wheelPlain` | exact | look-and-feel | mouse |
| `mouse/wheelShift` | exact | look-and-feel | mouse |
| `mouse/wheelCtrl` | exact | look-and-feel | mouse |
| `mouse/wheelCtrlShift` | exact | look-and-feel | mouse |
| `mouse/zoomToCursor` | exact | look-and-feel | mouse |
| `mouse/invertZoom` | exact | look-and-feel | mouse |
| `mouse/wheelSensitivityPercent` | exact | look-and-feel | mouse |
| `eventEditor/mouse/wheelPlain` | exact | look-and-feel | editor preferences |
| `eventEditor/mouse/wheelShift` | exact | look-and-feel | editor preferences |
| `eventEditor/mouse/wheelCtrl` | exact | look-and-feel | editor preferences |
| `eventEditor/mouse/wheelCtrlShift` | exact | look-and-feel | editor preferences |
| `eventEditor/mouse/zoomToCursor` | exact | look-and-feel | editor preferences |
| `eventEditor/mouse/invertZoom` | exact | look-and-feel | editor preferences |
| `eventEditor/mouse/wheelSensitivityPercent` | exact | look-and-feel | editor preferences |
| `view/followPlayhead` | exact | look-and-feel | editor preferences |
| `ui/shortcuts/clipProperties` | exact | look-and-feel | a key binding |
| `ui/theme` | exact | look-and-feel | theme |
| `log/console` | exact | look-and-feel | log settings |
| `log/level` | exact | look-and-feel | log settings |
| `log/capacity` | exact | look-and-feel | log settings |
| `log/toFile` | exact | look-and-feel | log settings |
| `plugins/browserFormat` | exact | look-and-feel | the plugin browser's format filter, a preference (QBX-78) |
| `plugins/stateMarkDebounceMs` | exact | look-and-feel | how long a plugin's state mark waits before the state compare, a work-style preference (QBX-435) |
| `media/categoryMask` | exact | media-browser | media browser options |
| `media/searchRecursive` | exact | media-browser | media browser options |
| `audio/deviceId` | exact | machine | audio device |
| `audio/inputDeviceId` | exact | machine | audio device |
| `audio/outputLatency` | prefix | machine | per device |
| `audio/inputLatency` | prefix | machine | per device |
| `audio/inputDeviceChannels` | prefix | machine | per device |
| `audio/recordingOffsetMs` | prefix | machine | per device calibration |
| `audio/loopbackInputChannel` | prefix | machine | which input the loopback cable is plugged into, per device (QBX-457, inv. 106) |
| `midi/inputOffsetMs` | prefix | machine | per MIDI port calibration |
| `midi/portId` | prefix | machine | MIDI ports |
| `midi/inputPortId` | prefix | machine | MIDI ports |
| `midi/inputPortIds` | exact | machine | MIDI ports |
| `midi/outOffsetMs` | exact | machine | compensates this rig's MIDI interface |
| `plugins/searchPaths` | exact | machine | paths, the plugin scan |
| `plugins/scanOnStartup` | exact | machine | the plugin scan |
| `pluginui/editorGeometry` | prefix | machine | window layout |
| `paths` | prefix | machine | paths |
| `recent/projects` | exact | machine | paths |
| `ui/windowGeometry` | exact | machine | window layout |
| `ui/windowState` | exact | machine | dock layout |
| `ui/optionsLastPage` | exact | machine | dialog state, like the layout |
| `MixerView/TrackControlWidth` | exact | machine | a splitter width, layout |
| `media/nextcloud` | prefix | machine | accounts and secrets |
| `media/lastSourceId` | exact | machine | names an account, which is per device |
| `media/lastPath` | prefix | machine | paths |
| `media/cacheCapMB` | exact | machine | this machine's cache on this disk |
| `vault/path` | exact | machine | where the vault is on this device |
| `vault/prefsMigrated` | exact | machine | this machine's first use, per vault |
<!-- pref-groups:end -->

Gate: `qxa.vault_prefs_xproc` (`tests/run_vault_prefs_xproc.cmake`: eleven
processes over one vault and two machines' INIs). Pass 1, no vault: the INI,
and the default. Pass 2, first use: four group files, the machine fact
(`midi/outOffsetMs`) in none of them, the marker in the INI, and every
precedence step answered through `assert-option source=`. Pass 3,
`SMARAGD_VAULT_DIR=off`: the INI, and no vault byte moved. Pass 4, a second
start: the INI step (a key only the INI holds), nothing migrated or written.
Pass 5: another device's group file beats this machine's INI and is not
overwritten. Pass 5b: a deleted group file is not re-migrated. Pass 6, a
second machine: copies only into groups with no file. Pass 7: a sync
delivery mid-run is read at once, and one write leaves the other three files
byte-identical (`assert-file-identical`), the delivered one included. Pass 8:
three tools' conflict copies, not read, not touched, reported once across a
rescan. Pass 9: a plugin format, a solo scope and a sampler view this machine
cannot offer are kept, with ZERO group writes. Pass 10: a test run with a
configured (not environment) vault binds nothing. Pass 11: an unparseable
group file is not rewritten. Pass 12 (QBX-365): the Options dialog's OK, untouched,
keeps a solo scope this build cannot offer with zero group writes, and with
one Recording control changed writes only `recording.json` (servicesui
inv. 15). Passes 1-2 also carry `midi/chaseNoteOns` from the INI into
`recording.json` (it was a machine fact until QBX-365). `tools/check_pref_groups.py` gates the table.
Each claim was watched failing under its own sabotage (QBX-358's PR lists the
arms). **NOT GATED:** two real devices and real sync tools (only their
conflict-copy file NAMES are); a sync tool replacing a group file within the
same millisecond with the same size (the cache would not notice until the
next change); the announcement of moved keys when a vault is chosen or
forgotten mid-session (a test run binds only an environment vault, which
cannot change mid-run); Windows and macOS file systems (Linux CI only).
*(Correction, QBX-365, 2026-12-05: this list also named the Options dialog's
OK writing every control's shown value, which replaced a vault value this
build does not offer with the combo's fallback. OK now writes only the
controls the user changed (servicesui inv. 15), gated by pass 12.)*

## inv. 82 — a VAULT REFERENCE resolves by HASH ONLY, to a LOCAL path, before anything downstream sees it; one that does not resolve is a placeholder saved back verbatim (plan 59 V2, QBX-359)

A project refers to a vault item by `SVaultRef` (`app/model/svaultref.h`):
`<vaultref hash="sha256:…" size="…" name="…" hint="…" vault="…"/>`. The
model, the wave and the sampler slices cannot see the index, so the shell
installs ONE resolver into `svaultref` (`SVaultIndex::installResolver()`,
from SApplication's constructor right after `bind()`).

1. **Identity is the hash, and nothing else resolves** (plan 59 inv. 1).
   `SVaultIndex::find( hash, size )` takes no name and no hint: a path the
   index holds for the hash whose file is unchanged since it was hashed (a
   changed one is hashed again first), else an entry not hashed yet whose
   SIZE matches, hashed on demand, synchronously (§3.7). A pending startup
   scan runs first, so a project opened at startup resolves.
2. **A size match with a hash mismatch is reported, never used** (§7 V2):
   `why` names how many files of that size hash differently and one of them.
   The rejected design — resolving by name, hint or size — is what the gate's
   fixture would catch: other bytes of the same size sit at the hint's path,
   under the recorded name.
3. **Downstream sees a LOCAL path** (inv. 4). The wave links the resolved
   file through `SProject::linkToFile()`; a sampler layer's job decodes it.
   Nothing stores the local path: the wave is saved as the reference
   (`filename='vault:<hash>'` plus the `<vaultref>` child, so an older build
   keeps a placeholder), a layer's src stays `vault:<hash>` in the program
   text, with the other fields as `<vaultref>` children of qbx's
   `<SSamplerProgram>` element, one per hash the program (or its library's
   base or overlay) names. The hint is updated to where the item was found.
4. **Missing** — no vault (absent, `SMARAGD_VAULT_DIR=off`, unavailable), no
   entry, or a hash mismatch — **is the existing placeholder** (inv. 5): the
   clips are kept, silent; the layer plays nothing and keeps its src; the
   reference is written back VERBATIM (unknown attributes included, and a
   bare `filename='vault:…'` gets no `<vaultref>` it did not have). Announced
   in the log with name, hint, hash and why (once per wave, once per layer
   and hash), listed in `SProject::missingFiles()` for the load's one dialog
   (clips) and in `SProject::missingVaultRefs()` (clips and layers).
5. **Writing.** Only a NEW placement from the vault writes a reference:
   `place-vault-item` (the seam V4's and V5's callers will use) resolves the
   hash and places add-sample over the LOCAL path, stamped with the
   reference, or set-layer `src="vault:<hash>"`. A placement from disk copies
   into the project as before (D6/D8). `add-sample` carries the reference
   (`vaultHash`…`vaultId`) and `remove-sample`'s inverse hands it back, so an
   undone and redone vault placement is a vault placement still; when its
   local path no longer links, add-sample resolves the hash again.
6. **Find missing** (`find-missing`): searches folders the user names for
   files whose BYTES are one of `missingVaultRefs()` (only files of a wanted
   size are hashed), and may copy each find into a vault folder (never moved,
   nothing overwritten, the same bytes reused). Every find re-links LIVE
   (inv. 85, QBX-368).

Gate: `vault_ref_roundtrip.qxa` (a clip and two sampler layers — a plain
program and a library's overlay — placed from the vault, saved with no path
into the vault, undone to the project before and redone (per element: every
`<vaultref>`, `filename` and program text), a deleted vault clip's undo
restoring the reference, saved -> loaded -> saved with every reference element verbatim, and resolved
again after both items moved inside the vault with the background hasher
held, so both were hashed on demand), `vault_ref_missing.qxa` (other bytes
of the same size at the hint's path under the recorded name: reported, not
used, placeholders, every reference saved back verbatim; the same with
no vault; find-missing by hash from a folder outside the vault, a decoy of
another size not read, the finds added to the vault and resolved at the
next load) and `vault_ref_off.qxa` (`SMARAGD_VAULT_DIR=off`, a committed
project with both kinds of reference: placeholders, every reference, the `filename`
and the program text saved back byte-identical to the committed file, an
attribute no build knows included). A whole `.qxp` is never byte-identical
across a load (object ids are addresses, the loader orders objects), so
"verbatim" is gated per element (`assert-file-matches`). **NOT GATED:** a vault reference in a preset (no presets yet); hashing on demand
of a very large vault at load (it is synchronous, on the GUI thread, but only
for files of the reference's size).

## inv. 83 — SELF-CONTAINED means no vault reference, no outside path and no outside sampler source; making it so is ONE undo step, and an export changes nothing (plan 59 V3, QBX-360)

Plan 59 §3.8 and inv. 7. `sselfcontained.h` holds the four verbs; they live
in the shell because only the shell sees all three holders of a media
reference: the extern files (model), the sampler programs (objects/sampler)
and the vault (`SVaultIndex`). Every copy goes through
`smediadrop::materialiseIntoDir` (plan 38 §B.6: sanitised, `"name (2).ext"`,
never an overwrite, the same bytes reused).

1. **The check** is `SProject::externalMediaPaths()` (model CONTRACT): a vault
   reference counts as outside wherever the vault keeps the file, and so does
   a sampler layer's `vault:` or outside `file:` source (sampler inv. 39). The
   banner's number is that list's length, one entry per item.
2. **`make-self-contained`** copies every outside item into
   `<projectdir>/media/` and rewrites the references in ONE undoable step:
   an extern file is re-pointed (`relocateExternFile`, no reload) with its
   vault reference cleared; a layer's src becomes `file:<project-relative
   copy>` -- an overlay set-layer on a library instance. Its inverse holds
   the objects and the states before and after (`sselfcontained::Changes`):
   undo puts every key, reference and program state back byte for byte, and
   the COPIES STAY (no undo step deletes a file the user may already use; a
   redo is the pass again and reuses them by their bytes). A copy never
   reuses a name another extern file holds (two references cannot share a
   dictionary key). Refused on an untitled project. A placeholder or an
   unresolved layer is NAMED (`missing`), never counted. Nothing to do is no
   undo step. The dock's button and the testkit's `collect-external-media`
   both run it.
3. **`export-bundle path=`** writes `<folder>/<name>.qxp` and every item the
   project references -- inside its folder or not -- into `<folder>/media/`,
   named relative to the bundle's own file. The project is written through
   `SProject::MediaRewrite` (the wave and the program write the rewritten
   references; the program's are computed on a copy), so the project's path,
   references and undo state do not change. REFUSED, writing nothing, when the
   file exists (an export never overwrites) or an item is missing here (a
   bundle without it would not open as the project does). Zip bundles are not
   written (no zip writer exists; miniz is the decompressor, QBX-351).
4. **Import** is File > Import Bundle: the user picks the bundle's `.qxp` and,
   when a vault is open, chooses "Into my vault" or "Keep with the project"
   (no vault: it stays with the project); the bundle is OPENED where it is,
   and "into the vault" then submits **`bundle-media-into-vault into=`**:
   each file of `<projectdir>/media/` a clip or a layer uses becomes a vault
   item -- the vault's own when it holds those bytes anywhere (BY HASH,
   counted `present`), else a copy into `into` (default the bundle folder's
   name, as a folder import is named, §3.9; counted `added`) -- and the
   references become vault references, in ONE undoable step (the vault copies
   stay). The bundle's own `media/` is left as it is (qbx never deletes a
   user file).
5. **`export-sampler-program`** writes the program an instance PLAYS (a
   library's base with its overlay applied) with every file layer copied into
   `<folder>/audio/` and named `file:audio/<name>` (nassau-digital DESIGN
   §10/§12). Refused on a live asset link (baking it is not built), a missing
   item or an existing file.

Gates: `self_contained_vault.qxa` (AC1/AC2: a vault clip, an outside clip,
vault layers on a plain program and a library's overlay, an outside layer;
`externalMediaPaths()` from 3 items to 0, the render byte-identical before,
after and after undo, the saved `.qxp` after one undo byte-identical to the
one before, a redo making no second copy), `self_contained_sampler_source.qxa`
(AC5: only a sampler outside source; watched failing on main with `external
is 0 expected 1`), `qxa.vault_bundle_xproc` (AC3: the bundle exported with the
vault on opens with `SMARAGD_VAULT_DIR=off`, nothing missing, and renders
byte-identically), `bundle_import_vault.qxa` (AC4: the bundle's a440, already
in the vault under another folder, is recognised by hash and not copied:
`added=1 present=1`, the vault holds no duplicate; export leaves the source
project byte-identical; a second export is refused; one undo restores the
bundle's references byte-identically), `export_sampler_program.qxa`, and
`collect_external_media*.qxa` through the testkit verb.

**NOT GATED (hand checks):** the banner's button, its confirmation and report
dialogs, File > Export Bundle… and File > Import Bundle… (their file dialogs
and the vault/project choice) -- the verbs they submit are gated, the widgets
are not (no testkit seam builds them off screen, inv. 49's gap). Zip bundles
(no zip writer). Playing an exported sampler program back (a library file's
`file:` sources resolve against the project, plan 59 §2). The refusal of a
live asset link by `export-sampler-program`.

## inv. 84 — a vault item is DELETED INTO `.trash/`, with its sidecar, after a warning that names the users this machine knows; only an explicit empty deletes for good (plan 59 V7, QBX-363)

`svaulttrash` (`svaulttrash.h`) is the trash; `SVaultTrashDialog`
(servicesui inv. 16) is its confirmation. The verbs `trash-vault-item`,
`restore-vault-item` and `empty-vault-trash` are the CONFIRMED acts, as
`purge-unused-clips` is; the user's route asks first.

1. **A delete is a MOVE** to `<vault>/.trash/<folder>/<the item's path>`,
   the sidecar beside it (`<file>.qbxv`) moved along; if the sidecar cannot
   move, the item is moved back and the delete refused. `<folder>` is the
   local date `yyyy-MM-dd`, or `yyyy-MM-dd-2`, `-3`, ... when that folder
   already holds a file at the same path: a trash entry is never
   overwritten. *(The suffix is a decision this milestone made; plan 59
   says only `.trash/<date>/…`.)* Nothing else in the vault is written: the
   folder the item was in stays, even when it is left empty (it is the
   user's). The index skips `.trash/` (a dot-folder, inv. 80) and is
   rescanned at once, so a trashed item stops resolving.
2. **The warning names the users this machine knows** (§3.12, §8.6): the
   open project (SERIALIZED IN MEMORY, so unsaved edits count), the recent
   projects (their files; the open project's own file is skipped, and a file
   that cannot be read is named as such), and the files under the vault's
   `Presets/` and `Templates/`. A document USES the item when its text names
   the item's hash -- a `<vaultref>`, a wave's `filename='vault:…'` and a
   layer's `src="vault:…"` all spell it -- so the check needs no parser per
   document kind, and a preset format the presets plan has yet to define is
   covered as long as it spells the hash. Other vault paths holding the same
   bytes are named too (the references keep resolving to them). The
   warning ALWAYS ends saying that projects this computer has never opened
   cannot be checked. There is NO registry of referencing projects (it
   would write into the synced folder on every save).
3. **Headless, the confirmation answers NO**, without building a widget,
   and logs the warning it would have shown; nothing changes.
4. **Restore moves the entry back to its original path**, with its sidecar,
   creating the folders it needs, and REFUSES (changing nothing) when a file
   or the sidecar it brings is already there: a restore never overwrites.
   It prunes the trash folders it leaves empty and rescans. References are
   by hash (inv. 82), so every user resolves again at its next load.
   `path=` restores the NEWEST entry for that path.
5. **Emptying the trash is the only permanent delete**, and only on an
   explicit request (`empty-vault-trash`, behind its own confirmation): it
   removes `.trash/` and nothing else.

Gate: `vault_trash.qxa` (a headless delete without an answer asks the real
question, declines and leaves the vault tree byte-identical; the warning names
the open project through a clip and through a sampler layer, a recent project
and a vault template that use the item, and not a recent project or a preset
that do not; a recent project that cannot be read is named; an item nobody
uses gets no names and the same never-opened sentence; a delete leaves every
other file and folder byte-identical and puts the item and its sidecar in the
trash; a load in between finds both items missing; restore makes the tree
byte-identical again, the tags come back, the project loads with no missing
reference and renders byte-identical to before the delete; a restore over an
existing file is refused and changes nothing; a second delete of the same path
the same day gets its own folder and `path=` restores the newest; the empty
declines headless, then removes the trash and nothing else; another copy of
the same bytes is named). **NOT GATED:** any UI entry point (there is none:
plan 59 places the delete in no menu, and V5's Vault source, where a user would
meet an item, is not built; nor is there a UI to list or restore the trash --
*since QBX-370 there is: inv. 88, gated by `vault_trash_browser.qxa`*);
the message box on screen; a LIVE re-link of the open project's placeholders
after a restore (they resolve at the next load, as with V2's find-missing --
while the project stays open it keeps the samples it already decoded, so a
delete does not silence it until it is reloaded: measured once, a render after
both deletes byte-identical to the one before, and deliberately not pinned); renaming an item that is
open in another program (Windows refuses to rename a file opened without
`FILE_SHARE_DELETE`; the delete is then refused, untested); a vault whose
`.trash/` is on another file system (Qt then copies and removes); a stray
sidecar re-paired by hash (inv. 80) stays where it is and is not trashed with
the item; the users a library program in the vault, or a preset in a user
folder, would be (only `Presets/` and `Templates/` are read); recent projects
larger than 64 MB are not read (named as unreadable).

## inv. 85 — the load's ONE "Samples not found" dialog lists every missing item, clips and sampler layers alike, and its "Find missing…" RE-LINKS LIVE by hash (plan 59 §3.7, QBX-368)

The author's decisions of 2026-12-05. `SMissingSamplesDialog` (servicesui)
is what `SMainWindow::reportMissingSamples_()` exec()s after File > Open
(never under `--test-case`); `smissingsamples` (shell) is its engine, and the
`find-missing` verb's.

1. **One row per missing ITEM** (`smissingsamples::rows`): every vault
   reference of the document that did not resolve
   (`SProject::missingVaultRefs()`, a clip's and a sampler layer's), and every
   file referenced by its PATH that is not there (`SProject::missingFiles()`
   minus the vault items' lines: a clip's placeholder, and since QBX-368 a
   sampler layer's `file:` src, noted by `SSamplerProgram::layerPath_` with
   `where` = "sampler layer" and announced once per layer and src). A row
   names the item by **name and hint** (a file's path) and what uses it; the
   **hash and the reason are detail only** (tooltip, Details).
2. **Find missing… searches BY HASH** (inv. 82 item 6): the user picks one
   or more folders; only files of a wanted size are read; a name is never
   used. Only a vault item can be looked for: a file referenced by its path
   has no recorded contents to compare, so its row stays, and the button is
   disabled when no row can be looked for. Ticked, "Add found files to the
   vault, in folder:" copies each find there.
3. **A find re-links LIVE, without a reload.** The clip placeholder keeps its
   identity and becomes the wave of the found file
   (`SProject::relinkMissingExternFile` -> `SPlainWave::relinkMissingTo`;
   the dictionary is rekeyed as `relocateExternFile` does), and every object
   built over it is told (`SObject::notifyDependentsRebound` ->
   `SCut::contentRebound`: the capture, the last good capture and the reader
   built over the placeholder's silence are dropped and the reader rebuilt
   over the file, the render path staled). Each sampler layer on the item
   resolves again and decodes (`SSamplerProgram::relinkVaultItem`; its src
   stays `vault:<hash>`). What is linked is the vault's copy when the vault
   has the item now (the hint then follows it, as a load sets it), else the
   found file -- for THIS document only: the next load misses it again unless
   it was added to the vault. The found item leaves both missing lists
   (`SProject::forgetMissingVaultRef`), so the dialog shows what is left.
4. **Not an undo step, and not a modification.** There is no existing
   missing-file relink to follow but a load resolving the reference, which is
   neither; and what is SAVED does not change (a vault item is saved as its
   reference either way; only the hint can move, as a load moves it).
5. **The wave's component is replaced on the main thread**, read atomically
   off it (`SPlainWave::getRootComponent`/`getRandomSource`, a capture build
   on a worker), and the placeholder's silent component is retired, never
   freed, for the object's lifetime.

Gate: `vault_find_missing_live.qxa` -- the dialog's list over a project with
a vault clip, a vault layer and a missing `file:` layer (every row by name
and hint, no hash in the list, the hash in the Details); the button clicked
over a folder holding both vault items under other names AND decoys under
their own names with other bytes of the same size: both re-linked with no
load in between, no placeholder left, and the render byte-identical to the
project loaded with both present from the start; the saved references
unchanged; a reload missing them again; the same click with "Add found files
to the vault": the copies in the vault, the hint moved there, the render
identical, and the next load resolving both. `vault_ref_missing.qxa` drives
the same engine through `find-missing`. **NOT GATED:** the folder picker
itself (a QFileDialog; the seam answers it), the dialog's layout and the
wait cursor; a re-link refused because the found file is already in the
project as another sample (logged, reported in the dialog's Details).

**A re-linked item counts as PRESENT for inv. 83.** A sampler layer re-linked
from OUTSIDE the vault plays from the found path, so the program's media
census (`fileSources()`) resolves it the same way the layer's job does, through
`SSamplerProgram::resolveVault_` (vault first, then the found path): "Make
self-contained" copies it and an export takes it, instead of reporting a
playing layer "missing here". Gate: `vault_find_missing_self_contained.qxa`
(found by gating #467 with #469 together; each was green alone).

## inv. 86 — the media browser's VAULT source shows the INDEX, places a REFERENCE (Alt: a project COPY), and tags through the one sidecar writer (plan 59 V5, QBX-362)

`SVaultMediaSource` (`app/shell/svaultmediasource.h`) is plan 38's fourth
`SMediaSource`: id `vault`, `CanBrowse | CanSearch | CanTag`, NO `NeedsFetch`
(the vault is a local folder). It lives in the shell because the index does;
`app/media` cannot see it.

1. **Present only with a vault** (plan 59 inv. 9). Created in SApplication's
   constructor after `installResolver()`, registered while `SVaultIndex` is
   bound to a vault and unregistered otherwise, re-evaluated on every
   `SVault::changed()`. With no vault the combo does not offer it and
   selecting it by id shows the dock's "not available" banner.
2. **What it shows is the index, never a second walk.** Browse and search read
   one SNAPSHOT of `SVaultIndex::items()` (rebuilt on the first request after
   `indexChanged()`), so what is an item -- no dot-names or anything below
   them (`.vault/`, `.prefs/`, `.trash/`), no sidecar, no conflict copy -- is
   decided in ONE place, the index. A folder is listed when an item lies below
   it; a path with a `.`-segment, `..`, or naming no folder is refused into
   the banner. Paths are vault-relative (`Drums/Kick 01.wav`), `/` the root.
   *(Since QBX-370 one exception, inv. 88: `.trash` is the Trash folder at
   the bottom of the root, read from disk and never through the index.)*
3. **Search (D14)** is over names, folders and tags: the needle is split on
   white space and EVERY term must occur, case-folded, in the file name, its
   vault-relative folder or one of its tags. Files only, under the request's
   folder (directly in it unless recursive), the suffix filter applied, sorted
   by path, bounded and announced (app/media inv. 4). An item not hashed yet
   takes its tags from the sidecar beside it when that records its size
   (`SVaultIndex::tagsAt()`).
4. **Async and id-tagged** (app/media inv. 1-3): the id is returned first, the
   answer comes from the event loop in batches with `final` once; a request
   cancelled or superseded before its turn computes nothing.
5. **A drag places a REFERENCE.** A row's payload is `vaultitem:<path>`
   (`dragPayload()`); the arranger's drop hands it to `place-vault-item`
   (`SPlaceVaultItemAction`, inv. 82.5) -- the same code a script runs, so the
   saved `.qxp` holds the `<vaultref>` and no path into the vault. **With Alt
   held at the drop** it is `place-vault-item copy="1"`: the file is copied
   into `<project>/media/` and a plain clip placed over the copy (no
   reference). In a never-saved project that copy has nowhere to go: the drop
   places nothing and says so in the status bar, and the action refuses too.
   One undo step each; undoing a copy leaves the copied file (plan 38 §B.6).
6. **Tagging writes one sidecar.** `setTags()` calls
   `SVaultIndex::writeSidecar()` -- the only sidecar writer (inv. 80),
   atomic -- for that item, with the note it already has; no other sidecar is
   touched. The dock reaches it through `SMediaBrowserPanel::tagRowNamed()`.
7. **The tags are EDITED from the row's menu and SHOWN in its tooltip**
   (the author's decision of 2026-12-05, QBX-372). `svaultbrowsermenu`
   (inv. 88's provider) puts **"Edit tags…"** (`row-edit-tags`) on every
   vault ITEM row -- in browse and in search, never on a folder, the Trash
   folder or a trash row (browse-only, inv. 88). It opens a small text
   dialog holding the item's tags as a comma-separated list; OK writes
   `svaultbrowsermenu::parseTagList()` of the text through the source's
   `setTags()` (6. above: one sidecar, atomic, the note kept) and re-lists
   the dock. The list is split on commas, each tag TRIMMED, empty ones
   DROPPED and duplicates removed CASE-INSENSITIVELY, the FIRST spelling
   kept with the case the user typed (`Dusty, dusty` is `Dusty`); an emptied
   field clears the tags. Cancel writes nothing. A refusal (the item left the
   index meanwhile) is shown with its reason. The row's TOOLTIP is
   `Size: …` and, for a source with `CanTag` and a file with tags, a second
   line `Tags: a, b` (`tagsOf()`, sorted, in the panel's `makeItem()`:
   mediabrowser item 11). Headless, the dialog takes the panel's
   `scriptedText()` as typed-then-OK (`media-browser-menu text=`), a
   scripted "no" as Cancel, and with neither it is cancelled without
   opening, logged.

Gate: `vault_media_source.qxa` (no vault: absent; a generated vault with a
conflict copy, `.trash/`, `.prefs/` and a `.hidden/` folder, each holding an
AUDIO file, browsed two levels deep with the filter on and off; a hidden
folder and a missing one refused; search by tag (the untagged kick of a
similar name not found), by name, by folder, AND of terms, non-recursive,
through the real debounce; a tag through the browser: the item's sidecar
written, the other two byte-identical, the note kept, the next search finding
the new tag; a drag saved as a `<vaultref>` with no vault path in the `.qxp`,
an Alt drag copied byte-identical into `p/media/` with no reference, an Alt
drag in an unsaved project placing nothing; one undo each, redo; forgotten:
gone again). **NOT GATED:** a real drag gesture (`startDrag`, the cursor, a
hand holding Alt -- a window manager may take Alt-drags for itself, so a hand
check per platform), the Up button, the dock's pixels, and search latency on a large
vault (measured by hand for the PR; the search is a linear pass over the
snapshot on the GUI thread).

Gate for 7.: `vault_edit_tags.qxa` (through `media-browser-menu text=`: the
item offered on items, not on a folder, the Trash folder or a trash row; a
headless dialog with no text and a "no" change nothing; a typed list with
blanks, an empty entry and case-different duplicates written as exactly the
de-duplicated tags, first spelling kept, in the sidecar's own JSON and after a
rescan, the note kept, the old tag gone from search and the new ones found;
every other file of the vault byte-identical on each edit, a whole-tree
capture; an untagged item given its first sidecar; an emptied field clearing
the tags and keeping the note; the tooltip, in browse and in search, before
and after each edit). **NOT GATED:** the right-click and the `QInputDialog` on
screen, its pre-filled current tags, and the tooltip popping up (hand checks).

## inv. 87 — content ENTERS the vault only by an explicit act: "Add to vault", a zip or folder IMPORT into a NEW vault folder, or the banner's CONVERSION of old outside paths; one decompressor serves every zip (plan 59 V4, QBX-361)

`svaultentry.h` holds the verbs, `svaultentryui.h` the gestures that submit
them. They are built from inv. 83's passes, exposed in `sselfcontained.h`
for this: `planIntoVault()` (a file becomes a vault item -- the vault's own
when it holds the BYTES anywhere, else a copy -- and every reference to it a
vault reference), `planIntoProject()` (make-self-contained's copy, for the
files a filter takes), `finish()` (the programs rewritten once over every
src, then everything moved in ONE step, whose inverse puts every reference
back byte for byte). make-self-contained and bundle-media-into-vault run on
the same pieces, so the copy rules (`smediadrop::materialiseIntoDir`: never an
overwrite, the same bytes reused) and the undo are one implementation.

1. **Add to vault** (`add-to-vault`, §3.9) is a command on a clip's file (the
   extern file list's row menu), a media-browser sample (mediabrowser item
   12) and a sampler layer (the sampler editor's zone menu: the files of the
   selected zones' layers). The file is copied into the vault folder the user
   picks (default `Inbox/`, created when missing), HASHED, and its SIDECAR
   written (§3.4: "Add to vault" is one of the two writers' callers; inv.
   80's `writeSidecar()` keeps tags and note an item already has). Bytes the
   vault already holds anywhere are NOT copied again: the item is that one
   (`present`). This is a decision of this milestone: identity is the hash
   (D4), and a second copy would only be a duplicate the index notes.
2. **The reference is offered, and undoable.** When the project uses the
   file, the dialog offers "Use the vault copy in this project" (checked);
   with it, every clip and every sampler layer that names the file BY PATH
   becomes a vault reference in ONE undo step, and one undo restores the old
   references exactly (the saved `.qxp` byte-identical to the one before; the
   vault copy stays -- no undo step deletes a file). Without it, or for a
   sample nothing in the project uses, the project does not change and there
   is no undo step.
3. **Zip or folder import** (`import-into-vault`) goes into a NEW folder at
   the vault's top named after the archive or folder -- `"<name> (2)"`, ...
   when taken: an import never merges into, or writes over, anything the
   vault holds (D13, inv. 2) -- and the index rescans and hashes everything
   before the verb returns (§3.9: "hashed and indexed"). No sidecar is
   written (§3.4). Not an undo step: it changes no project, and what it
   copied stays, as every vault copy does. The DESTINATION FOLLOWS WHERE THE
   USER IMPORTS TO (the author, 2026-12-05): File > Import Zip / Folder into
   Vault... and the media browser's row menu import into the vault; an
   import into a PROJECT (QBX-351 stage 4, the drum mapper's zip input) calls
   the same decompressor with the project's folder.
4. **ONE DECOMPRESSOR** (the author, 2026-12-05): `app/media/smediaarchive.h`
   over miniz (MIT, `smaragd/third_party/miniz` with its LICENSE). Deflate64,
   encrypted (and AES) entries, any method but stored and Deflate, symbolic
   links, a path that leaves the destination (`..`, a drive letter) and an
   entry that fails its CRC are REFUSED with the reason, and the REST OF THE
   ARCHIVE STILL IMPORTS; the import's report names each refusal. Folder
   entries, hidden entries and `__MACOSX/` are skipped and counted. Each file
   lands by the copy rules. Nothing else in the product reads a zip.
5. **Conversion of old outside paths** (D7, `convert-outside-media`): the
   self-contained banner's "Convert outside files..." lists every OLD outside
   path (`sselfcontained::outsideFiles()`: a file a clip or a layer names by
   path outside the project folder; vault references are not old paths) and
   offers, per file, "Add to vault and reference" (as item 2), "Collect into
   the project" (as make-self-contained) or "Leave as it is" -- ALL IN ONE
   UNDO STEP. A file not in that list (or missing here) is left alone and
   logged. With no vault the vault choice is greyed. Its default is "Add to
   vault and reference" when a vault exists, else "Collect into the project"
   (a decision of this milestone; the plan names the two choices only).
6. **The drum mapper over a vault folder writes references** (§3.9):
   `map-drum-folder` asks `svaultref::itemAt()` (the index's inverse lookup,
   installed beside the resolver) per file, and a vault item becomes
   `vault:<hash>`, never a path into the vault (D6).

Gates: `vault_add_to_vault.qxa` (AC1: a clip's file added to `Inbox/` with its
sidecar and referenced, the render byte-identical; one undo restoring the
saved `.qxp` byte-identically, the copy kept; redo without a second copy;
bytes the vault holds found BY HASH for a clip and a layer at once; a layer's
file by the layer form; a media-browser sample with no reference leaving the
project byte-identical; refusals), `vault_zip_import.qxa` (AC2/AC3: a
GENERATED zip into a new folder, files=3 refused=2 skipped=1, the Deflate64
and encrypted refusals logged with their reasons, every file byte-identical
and HASHED when the verb returns, no sidecar; the same zip again into `"My
Kit (2)"`; a folder import; refusals; map-drum-folder over the imported
folder writing `vault:` layers that play), `vault_convert_outside.qxa` (AC4:
two files to the vault, two into the project, one step; no `src/` left in
the `.qxp`; the render byte-identical; one undo byte-identical) and
`media_archive_test` (the decompressor: ordinary, Deflate64 / encrypted /
AES, zip slip, hidden entries, never-overwrite, a CRC mismatch, not a zip, a
symbolic link -- every archive generated in the test).

The media browser's items are a row-menu provider (`svaultentrybrowsermenu`,
mediabrowser items 12/13); which rows offer them is gated in
`vault_zip_import` through `media-browser-menu`.

**NOT GATED (hand checks):** the widgets -- the extern file list's row menu,
triggering the media browser's items, the sampler editor's zone-menu item, the "Add to
vault" and "Convert outside files" dialogs, File > Import Zip / Folder into
Vault... and their reports (no testkit seam builds them off screen, inv. 83's
gap); a REAL archive from another tool (7-Zip, macOS Archive Utility, a
WinZip AES file) -- the gates' archives are generated, so a third-party
writer's quirks (data descriptors, ZIP64, CP437 names) are exercised only by
miniz's own reading of them; an import of a very large archive or folder
(synchronous, on the GUI thread, with a wait cursor); Windows paths outside
the ANSI code page (the archive is read through QFile for them, not
exercised here).

## inv. 88 — the vault's TRASH lives in the media browser's Vault view: "Move to vault trash…" on an item, a Trash folder with "Restore", "Empty trash…" on the folder; trash items are browse-only (plan 59 §3.12/§3.14, QBX-370)

The author's decision of 2026-12-05: V7's trash (inv. 84) is reached where a
user meets a vault item, the Vault source of inv. 86. Two halves: the LISTING
is the source's (`SVaultMediaSource`), the ITEMS are the shell's
(`svaultbrowsermenu::install()`, registered on the dock by `SMainWindow`
through the panel's generic provider hook, mediabrowser CONTRACT item 13), so
the dock learns no vault verb.

1. **The Trash folder closes the root's listing, always** -- empty or not, so
   a user knows where a deleted item went. It is the row `Trash` with the path
   `.trash`, the one dot-folder the source reads, and it reads it FROM DISK
   (`svaulttrash::entries()`), never through the index, which keeps skipping
   `.trash/` (inv. 80): a trashed item stays out of every resolution and every
   search. `.trash` lists one folder per date folder (`2026-12-05`,
   `2026-12-05-2`); a date folder lists its items FLAT, each row named by its
   ORIGINAL path (`Drums/Kick 01.wav`) with the path `.trash/<entry>`. The
   suffix filter applies there as everywhere; a file lying loose in `.trash/`
   is no entry and does not show.
2. **Trash rows are BROWSE-ONLY.** `canDrag()` is false for every `.trash`
   path, so the panel gives the row no drag flag and builds no payload at all
   (not even the capability rule's `file:`); `dragPayload()`, `fetch()` and
   `setTags()` refuse; a search rooted in the trash is REFUSED into the banner
   with the reason ("not searched; browse it instead"), never answered empty.
3. **The items, by row.** A vault ITEM (a file row outside the trash, browse
   or search) offers "Move to vault trash…": `SVaultTrashDialog::deleteItem()`
   -- inv. 84's known-users warning, then the move on a yes. The Trash FOLDER
   offers "Empty trash…": `emptyTrash()`, behind its own confirmation, greyed
   while the trash is empty. A TRASH ITEM offers "Restore":
   `SVaultTrashDialog::restoreEntry()` (inv. 84.4's restore of that ENTRY,
   no question), and a refusal ("a file is already at …") is SHOWN with its
   reason. A vault folder and a date folder offer nothing (a delete is per
   item). Headless, both questions answer NO (inv. 84.3).
4. **Every act that changed the vault re-lists the view** (`reload()`),
   keeping the folders that were open open; a declined question and a refused
   restore change nothing, the listing included.

Gate: `vault_trash_browser.qxa` (the menus each row kind offers, the greyed
Empty trash on an empty trash; the Trash folder last at the root; the delete
asked for real and declined headless, declined by "no", both with the vault
byte-identical; a yes: item and sidecar in the trash, the view re-listed
with Drums and Trash open, the date folder's row named by the original path;
a dragged trash item refused at the panel and nothing placed; a trash item
not taggable; search by name and by the trashed item's tag never returning
it; a search inside the trash refused with the reason; a load in between
finding the reference missing; Restore from the Trash folder: the vault
byte-identical again, the project loading with no missing reference and
rendering byte-identical to before the delete; a restore over a file at the
path refused, the user told exactly that, nothing changed; Empty trash
declined headless and by "no" with the vault byte-identical, then a yes
removing the trash and nothing else) and `vault_media_source.qxa` (the Trash
row at the root; `.trash` browsable and empty while `.prefs` is refused).
**NOT GATED:** the right-click itself (`customContextMenuRequested`,
`itemAt()`, `QMenu::exec()` -- the seam builds the same menu from the same
providers and triggers the item's `QAction`), the message boxes on screen, a
real drag gesture of a trash row (`startDrag` reads the same `mimeForItem`),
and the dock's pixels. Hand checks are listed in the PR.

## inv. 89 — a ZIP DROPPED FROM OUTSIDE goes where it was dropped: on the asset store into the PROJECT (`import-into-project`), on the media browser's Vault view into the VAULT (`import-into-vault`); the arranger refuses it and the sampler editor builds a drum kit from it (QBX-373, QBX-376)

The author's decisions: zips are read through the same interface as other
media, and a zip dropped from outside is handled the same way as one picked
in the browser (2026-12-06); the DESTINATION FOLLOWS WHERE THE USER IMPORTS
TO (2026-12-05). Two drop targets take a zip:

1. **The asset store (the resources dock's `SExternFileList`) imports it into
   the PROJECT.** The list lives in app/model and knows no archive: it asks
   the hook the shell installs (`SExternFileList::setDropHook`,
   `sarchivedrop::dropOnProject`), and takes a drop only when the hook says
   so -- a drop carrying at least one `.zip`, as an OS drop's file URL or as
   the product's own `file:` payload (a zip row of the media browser), so a
   zip from outside and one picked in the browser are one thing. Each zip of
   the drop, in order, is `import-into-project path=<zip>`
   (`SImportIntoProjectAction`, `sarchivedrop.cpp`): extracted by the ONE
   decompressor (inv. 87.4) into `<project>/media/<archive name>/`, whose
   ONE spelling is `smediadrop::archiveFolderInProject` -- the folder
   `map-drum-folder` extracts the same zip into (objects/sampler inv. 42), so
   a kit built from it later reuses every file, and the same zip dropped
   twice lands in the same folder with every file `reused`, never a
   `"(2)"`. The folder layout of the archive is kept (a single top folder
   included). Any other file in the drop is left alone; a drop holding no zip
   is not taken (the list keeps taking no other drop).
2. **Not an undo step, not a modification.** Nothing in the project changes:
   no clip is placed and no reference written, so the extracted files are
   what "Unused files" lists until something uses them. REFUSED, extracting
   nothing: an untitled project (no folder), not a zip, an archive that
   cannot be read, an archive of which nothing could be extracted. What
   happened is said on the status bar (`<zip>: N file(s) extracted into
   media/<name>`, or why not); a refusal is also a warning box, except under
   `--test-case`.
3. **The media browser's Vault view imports it into the VAULT.** A drop
   provider (`svaultentrybrowsermenu`, mediabrowser CONTRACT item 14), while
   the dock shows the Vault source: each `.zip` of an OS drop is
   `svaultentryui::importIntoVault()` -- the row menu's "Import into vault…"
   (inv. 87.3): the yes/cancel question, then a NEW vault folder named after
   the zip, the listing re-read. On any other source the dock takes no drop.
   `importIntoVault()` takes an `answer` (the seam's, or the row menu's
   `scriptedAnswer()`); with one, or under `--test-case`, its report is
   logged instead of shown in a box, and with neither a test run answers NO.
4. **The other drop targets** (measured on main 9fa877c6: the arranger's
   lane drop submitted `add-sample` over the zip, which loaded nothing; the
   sampler editor made a zip row dropped on a key a one-key zone whose layer
   named the zip). **Decided by the author on 2026-12-06 (QBX-376):** a zip
   dropped on an ARRANGER lane is REFUSED with a reason that says where a zip
   goes -- the project's file list (this invariant's item 1) or the vault --
   and never placed (timeline CONTRACT, the zip refusal under item 56); a
   zip dropped ANYWHERE in the SAMPLER EDITOR builds a drum kit on that
   instance through "Build drum kit from zip …"'s one flow, the key it lands
   on ignored (objects/sampler CONTRACT inv. 43; it reads a drop with
   `sarchivedrop::zipsOf()`, this invariant's reading). The plugin chain
   strips take plugins, not media. *Since QBX-388* the editor reads a
   dropped FOLDER the same way, with `sarchivedrop::foldersOf()` (an OS
   drop's local directories; a media-browser folder row's own MIME,
   mediabrowser item 15, a vault row's `vaultitem:` folder resolved by
   `sdrumkitui::vaultFolder`) and `filesOf()` (the files a folder drop
   refuses beside it): objects/sampler CONTRACT inv. 47. The asset store
   and the arranger never accept the folder MIME type (what they do with an
   OS directory dropped from outside is unchanged and not gated here).

Gate: `media_browser_archives.qxa` (the asset store: refused on an untitled
project; extracted byte for byte with nothing unsaved; again with every file
reused; `map-drum-folder` over the same zip into the same folder; a zip and a
wav dropped together, only the zip imported; a wav alone not taken; the verb
refusing a wav. The Vault view: a wav not taken, a zip not taken on the
local source, answered no nothing imported, yes a new folder and the listing
re-read; the row's "Import into vault…" triggered no / yes).
**NOT GATED:** a drag from a real file manager (the platform's drag; the
seam sends the same three events with `QMimeData::setUrls`), the status bar's
text on screen and the warning box (hand checks in the PR).

## inv. 90 — files an undone import leaves in `<project>/media/` are LISTED: the "Unused files" dock shows the recordings group AND the media folder's unreferenced files, read from disk against references (QBX-374)

The author's rule of 2026-12-06: files an undone import leaves on disk STAY
there, but they are never left untracked. Project-side files are listed in
Unused files; vault-side files are among the vault's own. Every verb that
copies into `<project>/media/` keeps its copies on undo (a plan-38 drop copy,
`map-drum-folder`'s copies and zip extraction -- sampler CONTRACT inv. 41/42
-- `make-self-contained` and `convert-outside-media`, inv. 83/87,
`place-vault-item copy=`), and until this nothing listed what an undo left.
`import-into-project` (a zip dropped on the asset store, inv. 89) places
nothing at all, so what it extracts is listed here until something uses it.

1. **ONE SCAN, TWO GROUPS.** `sunusedfiles::scan()` (model CONTRACT, "The
   unused-files scan") returns the RECORDINGS group -- `srecfiles::scanUnused`
   as inv. 67 has it, never WIDENED, because `cleanup-takes files="1"` acts
   on that list and a media copy must never become something the takes sweep
   offers to bin -- and the MEDIA FOLDER group: every regular,
   non-hidden file below `<project>/media/` that nothing references. A file
   both would list (the recording scan's MODEL half sees a still-alive extern
   file nothing places, which may be a drop copy whose clip was undone) is
   listed ONCE, in the media group, the one that does not depend on whether
   its objects are alive yet. *(Measured: a drop copy's extern file leaves
   the project with its last CLIP, by undo or by `remove-sample`, so the
   model half has nothing to say about it; but after `remove-asset` of a
   file-backed asset over it, the extern file stays in the project, alive
   and placed by nothing, until a collecting drain -- that is the overlap,
   and `unused_files_drop_copy` reaches it.)*
2. **FROM DISK, AGAINST REFERENCES, never from object lifetime** (convention
   unused-recordings-independent-of-lifetime). The disk is the list; a
   reference only strikes a file off it. A reference is an extern file a root
   PLACES or an asset body holds (the recording scan's own walk), a LOADED
   ORPHAN's file (it is saved with the project; Edit > Purge unused clips is
   where that clip is offered), and what a slice reports through a
   `sunusedfiles::ReferenceProvider` -- objects/sampler reports the local
   file of every layer that PLAYS on a lane a root places (sampler inv. 39).
   A program on a track an undo removed is alive (the inverse pins it) and
   references nothing.
   **THE RECORDINGS GROUP COUNTS THE SAME REFERENCES** (QBX-375), minus a
   loaded orphan's file: what an asset BODY reaches
   (`srecfiles::collectAssetContent()`, one walk for both scans) and what a
   ReferenceProvider reports (`sunusedfiles::providedFiles()`). Until then
   the recording scan asked `assetNameOf()` of the extern file ITSELF, which
   a file-backed asset (`create-file-asset`; every recording made in the
   sampler) never is -- its body is an `SCut` over the file -- so the dock
   listed a sampler recording from the moment it landed, and "Clean up
   takes..." with its trash choice moved to the OS trash the WAV the asset
   and the sampler play. A file a group calls used is never one the sweep
   bins.
3. **THE NAME IS "Unused files"**: the dock's title, the View menu entry
   (`&Unused files`) and the resources list's item (`Unused files...`). The
   list shows a bold, inert HEADING per group that has rows -- "Recordings"
   (the scan's entries, then the session's skipped lanes, inv. 67) and "Media
   folder" -- and a media entry by its path relative to the project folder
   (`media/My Kit/Kick 01.wav`). The dock's objectName stays
   `dock_unused_recordings` and the class `SUnusedRecordingsView`: the
   objectName is the key `ui/windowState` places the dock by, and renaming it
   would only lose a user's placement.
4. **STILL READ-ONLY** (inv. 67's rule). "Clean up takes..." removes unused
   TAKES, and the trash choice in its dialog acts on the recordings scan
   only; a media-folder file is LISTED, never removed from here. An untitled
   project has no media folder, so the group is empty.
5. **THE VAULT SIDE NEEDS NOTHING NEW.** The vault index lists every regular
   file below the vault root except dot-names (inv. 80.4), and every verb that
   writes into the vault (`add-to-vault`, `import-into-vault`,
   `bundle-media-into-vault`, `convert-outside-media`) writes a regular file
   there, so what an undo leaves in the vault is among the vault's own files
   by construction; what a delete moves into `.trash/` is listed by the Trash
   folder (inv. 88).

Seams: `SMainWindow::describeUnusedFilesDock()` (`dock=<title>|menu=<View
entry>|` + `SUnusedRecordingsView::describe()`: `recordings=|media=|skipped=|row0=...`)
and `sunusedfiles::describe()`; `assert-unused-files` reads either
(`dock="1"`). Fields are only ever appended.

Gates: `unused_files_drum_zip.qxa` (AC1: a zip kit extracted into
`media/My Kit/`, its samples in use and not listed, the archive's
`notes.txt` listed; undo lists the two samples, before and after
`drain-pending-deletes collect="1"`; redo takes them off; the sampler's
track removed lists them, its undo does not; a user's own file in `media/`
listed, a hidden one not; the dock's title, menu label, heading and rows;
a zip `import-into-project` extracted, listed at once)
and `unused_files_drop_copy.qxa` (AC2: a `testdelay` drop on a saved project
copied into `media/`, in use and not listed; undo lists it in the media
group, the dock with no Recordings heading; still after a collecting drain;
redo takes it off; `remove-sample` lists it again, the recording scan
listing nothing; a `create-file-asset` over it takes it off -- the asset's
BODY is walked -- and `remove-asset` lists it again, before and after a
collecting drain; the undos take it off; since QBX-375 the recording scan
lists nothing while the asset holds it). `unused_recordings_list.qxa` and
the cleanup cases are unchanged and still pass. `unused_recordings_file_asset.qxa`
(QBX-375, on a saved project): a user's own file and a capture in the
project folder, each held by a `create-file-asset` (count 0, the dock's
Recordings group 0) and listed again by `remove-asset` (the capture before
and after a collecting drain); a `place-sampler-recording` landing (not
listed; its asset removed, still not listed, because the sampler plays it;
both undone, listed; redone, not); then `cleanup-takes files="1"` -- the one
case that runs it -- logging `binned 0 orphan recording(s), 0 could not be
moved` with all three files still on disk. Its CTest entry points
XDG_DATA_HOME into its own output folder, so on Linux a defective sweep
moves the files into a trash of the case's own; with the fix nothing moves.
Sabotage, each measured: the old `assetNameOf()` check restored, the
providers left out, and main's scan whole each fail it.

**NOT GATED (hand checks):** the dock's pixels -- the bold heading, the
summary line's wording -- and the resources list's right-click item (no seam
opens its `QMenu`); a project whose folder sits behind a symbolic link
(compared by canonical path, measured nowhere); a very large media folder
(the scan walks it on every refresh, on the GUI thread).

## inv. 91 — the project's FILE LIST shows the media folder too: every file below `<project>/media/`, the ones nothing uses marked UNUSED, read by the Unused files dock's own walk (QBX-377)

The author's decision of 2026-12-06: the project's file list (the asset
store, the resources dock's `SExternFileList`) shows project media that
nothing uses yet -- files unpacked from a zip (inv. 89), a drum kit's copies,
copies an undo kept (inv. 90) -- as well as the files clips use; Unused files
is not the only place they appear.

1. **ONE WALK.** The list's media rows are `sunusedfiles::mediaFiles()`
   (model CONTRACT, "The unused-files scan"): every regular, non-hidden file
   below `<project>/media/` with whether the project references it. The
   Unused files dock's media group is `scanMedia()`, that walk's unused
   entries, so the two can never disagree about a file. There is no second
   reading of the folder.
2. **ONE FILE, ONE ROW.** A media file a clip uses already has its
   extern-file row; it is shown there, and marked there when the walk says
   nothing uses it. Every other media file gets a MEDIA ROW: its path below
   the project folder (`media/My Kit/Kick 01.wav`), type `Media` when the
   project references it (a sampler layer that plays, an asset body) and
   `Unused` when nothing does. The media rows are the list's tail, after the
   clip and asset rows, in path order. When a clip comes to use a media
   file its media row goes at once (`externFileAdded`).
3. **THE MARK.** A row nothing uses is drawn italic in the disabled text
   colour, with a tooltip saying nothing uses it and that Unused files
   lists it too (`setUnusedMark_`, the one spelling). The seam reads the
   mark off the row's own font, which is what the user sees.
4. **WHEN IT IS READ.** The walk lists a directory and walks the project's
   references, so no signal runs it. These only mark the media rows STALE
   (`scheduleMediaRefresh`): every applied action, undo and redo
   (`SProject::arrangementChanged`, raised by `SActionHistory`'s chokepoint
   -- this is what catches `map-drum-folder`, whose references are sampler
   layers no extern-file signal announces), a load (`SProject::loaded`),
   binding a project, an extern file added or removed, a drop the list took
   (`import-into-project` from the list is applied directly, not submitted,
   so no action announces it), the application becoming active again (files
   copied into `media/` from outside), and the shell's Save As (the media
   folder moved). A single-shot 250 ms timer, restarted by each, reads the
   folder once the burst settles, and only while the list is VISIBLE; a
   hidden list (its dock closed or a background tab) stays stale and reads
   when shown. Measured (QBX-377, Linux, ext4, warm cache, a project of
   two tracks): a read costs about 24 µs per file below `media/` -- 2,000
   files 49-51 ms, 20,000 files 481-486 ms, the first read (which builds the
   rows) 115 ms and 616 ms. So a visible list over a very large media folder
   pauses the GUI for that long once a burst of edits settles; a typical
   kit-sized folder (tens to hundreds of files) costs a few milliseconds.
5. **A PROJECT DELETED UNDER THE LIST** (a scripted run binds the live list
   through the seam and never unbinds it) is forgotten on its `destroyed()`
   without touching a row's file: they are gone by then.
6. **NOTHING ELSE CHANGED.** The list still drags only clip and asset rows
   (a media row starts no drag), "Add to vault..." is still offered on clip
   rows only, and a drop is still the shell's hook's (inv. 89).

Seam: `SMainWindow::describeExternFileList()` -- binds the LIVE list to the
app's project on the first call, then `flushMediaRefresh()` (re-reads only
if a trigger marked the rows stale) and `SExternFileList::describe()`:
`files=N|assets=A|media=M|unused=U|scans=S|row<i>=<name> — <type> —
<refs>[ — unused]`. `assert-file-list` reads it (`scansSinceLast=` counts
reads between two calls). Fields are only ever appended. The list's older
seams are unchanged and still pass: `drop-files target="assets"` (the three
drop events on its viewport, `media_browser_archives`, `unused_files_drum_zip`
via `import-into-project`), the `extern` mount of `describeUiFonts`
(`ui_fonts`), and `assert-extern-files`, which reads the project's
extern-file dictionary, not the widget.

Gate: `file_list_unused_media.qxa` (untitled: no media rows; a zip dropped
on the list: its three files rows marked unused, the Unused files dock
listing the same; `map-drum-folder` over that folder, used in place: the two
samples `Media`, unmarked, the notes file still unused, no clip row; undo:
unused again, also after a collecting drain; redo: used; a user's own file
in `media/`: a media row first in path order; a clip placing it: its clip
row, no media row, the media rows after it; the clip undone: its extern
file lives on, placed by nothing, until the event loop collects it, and
for that one action its CLIP row is marked unused, still with no media row;
collected: a media row again, unused; four actions in a burst: one read of
the folder).
**NOT GATED (hand checks):** the pixels of the mark (italic, the dimmed
colour) and the tooltip -- the seam reads the font only; the 250 ms timer
and the visibility test (a `--test-case` run never shows the list, so the
seam flushes instead); the application-activation and Save As triggers
(no seam raises either); a drop from a real file manager. MEASURED AS NOT
REACHED by the gate (sabotage, QBX-377): the drop's own trigger -- the
seam's `drop-files` is itself a submitted action, so `arrangementChanged`
marks the rows stale anyway; the trigger exists for the real drop, which
is not -- and `externFileAdded` taking a media row away at once, which the
next read does too (it only spares a visible list a duplicate row for up to
250 ms).

## inv. 92 — a file DROPPED FROM DISK comes INTO THE PROJECT: copied into `<project>/media/`, used in place when it is already inside the project folder, used where it lies only on an untitled project and SAID so -- on the arranger and in the sampler editor, for an OS drop and a local media-browser row alike (QBX-380)

The author's rules (plan 59): "a file dropped from disk is copied into the
project"; a path outside the project is never newly written -- a new
placement goes through the vault (by hash) or into the project (a copy).
QBX-378 measured two places that broke it: the arranger placed an OS drop's
file where it lay (`SAddSampleAction` over an absolute path outside the
project), and a media-browser `file:` row -- the LOCAL source's payload --
kept its path as written, on the arranger and in the sampler editor.

1. **ONE RULE, ONE PLACE.** `smediadrop::bringIntoProject( path, project )`
   (main/media) decides what a dropped local file references, the first that
   applies:
   - an **untitled** project (no project file): the file WHERE IT LIES,
     absolute (`projectDir()` is "" then, so no path is ever built from it);
   - a file **inside the project's folder** (the project file's directory or
     below, symbolic links resolved -- map-drum-folder's reading, sampler
     CONTRACT 41): USED IN PLACE, nothing copied;
   - **anywhere else**: COPIED into `<project>/media/` by plan 38's one
     copier, `smediadrop::materialiseIntoDir` -- "name (2).ext" on a clash,
     never an overwrite, a file whose bytes are already there REUSED. A copy
     that fails refuses the drop with the reason.
   A relative input path (a script's) is read as `SProject::linkToFile` reads
   one: next to the sample base dir when it exists there, else the working
   directory. There is no second copier.
2. **WHO CALLS IT.** The arranger's `file:` branch
   (`SMVActualView::dropEvent`, timeline CONTRACT under item 56) for an AUDIO
   file (`smedia::kAudio`; a `.mid` is materialised inline and names no file),
   and the sampler editor's drop rule (`SSamplerEditor::dropOn`, objects/sampler
   CONTRACT 46) for every `file:` source. An OS drop is normalised into the
   same `file:` payload a local browser row carries, so the two gestures
   cannot differ. Each calls it only once the target is resolved (a lane, a
   key, a pad's key or a zone that takes the file), so a refused drop copies
   nothing.
3. **THE REFERENCE IS PROJECT-RELATIVE.** A clip's extern file is the copy
   (or the in-place file), so `externalMediaPaths()` stays empty and the
   saved project names it `media/<name>` (`SFilePathRef`); a sampler layer's
   src is `file:` + `SFilePathRef::toStored`.
4. **SAID ON THE STATUS LINE** -- the main window's status bar for the
   arranger, the editor's status line for the sampler: "Copied “<name>” into
   the project as media/<name>." / "“<name>” is in the project folder
   already: the clip (layer) uses it in place as <relative path>." / "The
   project is unsaved, so “<name>” was not copied into it: the clip (layer)
   uses it where it lies. Save the project and drop it again to copy it in."
   The log has the same (`arranger: drop <copied|in-place|untitled> …`,
   `sampler editor: drop …`).
5. **UNDO LEAVES THE COPY** (plan 38): it is not part of the placing verb, so
   its undo cannot know of it. It is never left untracked: Unused files
   (inv. 90) and the project's file list (inv. 91) list it until something
   uses it again; the redo uses it again.
6. **WHAT IS NOT A DROP FROM DISK.** A vault row (`vaultitem:`) places a vault
   reference (inv. 86), a remote row (`media:`) is fetched and copied by plan
   38's own path, an `asset:` row links an asset: all unchanged. A row of the
   project's file list (`SExternFileList`) also emits `file:`; it is read by
   the same rule, so a clip row whose file lies OUTSIDE the project (an old
   project's path reference) is copied in when dragged onto a lane, and the
   old clips keep their reference (old path references stay readable).
   The arranger's Insert-sample DIALOG is not a drop and is unchanged: it
   still places the chosen file where it lies.

Gates: `arranger_drops_copy.qxa` (an OS drop and a local browser row on the
arranger: untitled used where it lies and said; copied byte for byte, the
clip's file the copy, nothing outside, the saved project naming
`media/<name>` and not the source; undo: the copy listed by Unused files and
the file list, redo: in use; the same bytes reused, the media folder
unchanged; a file inside the project folder used in place, nothing copied)
and `sampler_drops_copy.qxa` (the same for a browser row and an OS drop in
the sampler editor, the layer's src asserted). `sampler_audio_drops`
(QBX-378) still gates the copy rules' clash and reuse in the editor.
**NOT GATED (hand checks):** a drag from a real file manager or out of the
real browser panel into the sampler editor (the seams send the same three
events: `drop-files` with `QMimeData::setUrls`, `sampler-editor action="drop"`
with the row's payload); the status bar's text on screen; a copy that fails
(a full or read-only volume); a project folder behind a symbolic link
(resolved by `canonicalFilePath`, measured nowhere); the file-list row drag of
an outside clip (row 6, same code path as a browser row, no case drives it).

## inv. 94 — the live path RE-DERIVES FROM THE MODEL after every edit: an armed track whose instrument, chain, MIDI input, thru route, parent, root or existence an edit changes is heard as the model now says - or is not live and says why - with no re-arm (QBX-384, QBX-385)

The author's rule (main/shell, 2026-12-06): no ordinary edit may leave an
armed track needing a re-arm; the live path follows the edit by itself. The
QBX-383 audit measured two causes on main 36c2a2c4, one per ticket:

- **(A, QBX-384) NO TRIGGER.** `refresh()`, the only place the live set is
  recomputed, was reached only through `liveLanesChanged()`, which the arm,
  input, monitor, solo/mute and metronome paths raise and the STRUCTURAL verbs
  did not: insert/remove/move/copy-plugin, set-track-midi-routing,
  reparent-track, remove-track, extract-arrangement, and the undo/redo of
  each. `pumpEdits()` republishes only the CURRENT closure's plan, and only
  while it is non-empty, so an armed track that was skipped was never looked
  at again, and one that moved, left or lost its instrument kept its old plan.
- **(B, QBX-385) KEYED BY TRACK.** A live MIDI entry was found by its consumer
  TRACK and then never asked whether the processor holding its source, the
  port, the channel or the thru route had moved (the thru route was a stated
  limitation, which this rule overrides). Ownership was granted to ARRIVING
  tracks and released for LEAVING ones by walking each one's chain as it
  stood, so a processor that joined a live chain was never owned and one that
  left it (move-plugin) was never released.

1. **ONE NOTIFICATION, ASKED RATHER THAN WIRED.** `SLiveMonitor::onModelChanged()`
   is connected (in `projectChanged()`, pointer-to-member, `UniqueConnection`)
   to the current project's `SProject::arrangementChanged()`, which the action
   chokepoint (`SActionHistory::drain_()` / `reapply()`) already raises after
   EVERY applied action - each verb, its undo, its redo - and a load raises once
   (`enableInvalidation()`), AFTER its post-load passes, so a loaded audio arm
   is already cleared when it is read (11b). No verb knows about the live lane.
   It computes the DERIVATION - the closure's members, sources, top level,
   roots and feeds, each feed with its consumer's slot-0 processor and thru
   route, and the owned set below - and compares it with the one the last
   `refresh()` acted on (`appliedDerivation_`, read at the end of every
   refresh, so a refused one is not asked again until something moves). Both
   are computed for the TRANSPORT STATE that refresh used, never the flags as
   they stand at the edit: only the model is compared, and a transport edge
   stays the transport triggers' business. (A take's own placement is an
   action that `SAudioRecorder::stop()` submits after the capture went
   inactive and before the transport stops; read against the live flags it
   looked like "monitor Auto, playing, not recording" - a disarm, the input
   closed under the recorder's hold, and an arm again at the stop.)
   - the live SET or its SHAPE moved (`sameLiveShape()`: members, sources,
     feeds, top level, which root holds them), or nothing is live, or a tail is
     in flight: `liveLanesChanged()`, the whole arm/disarm protocol, and every
     reader of `liveLanesMayHaveChanged()` hears it as it hears an arm verb;
   - only a CHAIN moved (a plugin added to, removed from or swapped in a live
     member): the owned set and the sources follow and the plan is republished
     with NO epoch gate, as `pumpEdits()` republishes a fader - nothing joined
     or left the frozen sum, and gating on the epoch the edit bumped would cut
     the monitored signal mid-take while the root re-freezes;
   - only a SKIP REASON moved: it is re-reported, no plan rebuild (item 11).
   `refresh()`'s own `sameSet` now compares the shape too: an extracted track
   keeps its pointer in `ordered` and needs an `arrangement` node.
2. **WHY NOT THE 40 ms TICK** (the other design the ticket offered). The
   notification runs SYNCHRONOUSLY inside the chokepoint, while the inverse the
   edit just produced still pins a removed track, so the disarm path reaches a
   live object; a tick could meet it freed by a queued delete. And a model walk
   25 times a second with nothing edited costs on every idle armed session.
   The tick keeps one job: `pumpEdits()` still compares `planSignature()` while
   a lane is live, and now re-attaches and re-syncs ownership before it
   republishes, so a processor that changes with no action behind it (a plugin
   rebuilding its instance) is followed too.
3. **THE ATTACHMENT IS KEYED BY WHAT IT IS ATTACHED TO.** A `MidiLive` entry
   carries the processor its source is ON (weak), the port, the channel and the
   thru route asked for. `attachLiveEvents()` compares each with the model:
   - a different PORT or CHANNEL is a different sink: the entry is released and
     attached afresh with its chase, and the processor's voices are reset
     (`forgetContinuity()`, the pump's next block repositions) - the new sink
     never saw the old note-ons, so a key held under the old feed must not hang;
   - a different PROCESSOR gets the SAME source moved onto it with a chase: its
     ring and held-note table survive, so a key held across the swap sounds on
     the new instrument;
   - a different THRU route panics the old port and routes the fan-out to the
     new one;
   - nothing moved keeps everything - the source is never rebuilt under a
     finger (gate: a held note across an effect insert, regressions N).
   Two armed children feeding one consumer share one source, attached where
   the FIRST of them listens (an SPSC ring has one reader), as before.
   `releaseLiveEntry()` detaches from the processor the source is on, not from
   whatever the consumer's slot 0 holds now.
4. **OWNERSHIP IS A SET OF PROCESSORS, DERIVED AND DIFFED.** `owned_` is every
   processor this monitor made live-owned. The set the model asks for is
   every processor in every member's chain plus each live arrangement's master
   lane (`wantOwned_()`; the MASTER root's lane keeps its own route,
   `setMasterLaneOwned()` under a Closure plan). An arm takes what it lacks -
   retiring the holders' queued nodes and asking the asset captures first, the
   arm order of item 12; a release gives back EVERY owned processor the
   members that stay do not hold, keyed by the processors owned and never by a
   leaving member's chain as it stands now. `syncOwned_()` is both halves, run
   before every attach. A processor is identified by its weak handle as well as
   its address, so a dead one whose address was reused is not taken for owned.
5. **THE SEAM.** `describe()` gives each MIDI entry a `proc=ok|stale|none`
   (the source is on the processor slot 0 holds now, live-owned and carrying
   it | it is not | the consumer has no running instrument) and APPENDS
   `owned=N`, every live-owned processor in the project counted off the
   processors in every root and on every master lane - so a processor left
   owned under a track nobody renders shows as one too many, with no wall
   clock.

Gates (each section watched FAILING on main 5d8eda70 and passing here; the
regression sections pass on both): `live_rederive_instrument` (A p02 sine
swapped, B p36 sampler -> sine, C q02 303 remove/undo, D q03
remove/undo/redo/undo, E p35 sampler remove/undo, F p07 instrument inserted
under an armed track that had none, G p33 a sampler so, H p23 move-plugin in,
I p24 copy-plugin in), `live_rederive_feed` (A t02 thru cleared, B t01 thru
set, C p11 any -> ch 1, D p12 ch 1 -> any, E p13 capture -> keyboard;
regressions F p14, G p15), `live_rederive_structure` (A p16 routing none ->
parent, B p17 parent -> none, C p03 instrument removed, D p22 moved out, E p18
reparented into a folder, F p19 out of it, G p37 extract-arrangement, H
p21/p21b track removed and undone; regressions I p20, J p38),
`live_rederive_moved_out` (p22b/p22c: the moved instrument's new track renders
its clips, `liveOwnedRefusals=0`, `owned=0`), `live_rederive_audio` (A a06 the
folder's fader heard on the live input, B a05 a removed audio track silent and
an undo live again; regressions C-F a02, a03, a07, a08) and
`live_rederive_regressions` (p04, p05, p09, p10, p25-p28, p30, p32, p34, q01,
q06, and N: a held note survives an edit that moves nothing it keys).
Measured: the closed forms hold to the 5th digit (sine 0.556767 against
0.556769; the folder at -20 dB 0.0230958 against 0.023094; the saw undone
0.230956 against 0.230940). SABOTAGE, each arm built and all six cases run:
**A** (`onModelChanged()` returns at once) fails instrument F-I, feed A-B,
structure A-H and audio A-B - and NOT instrument A-E or the moved-out case,
which `pumpEdits()` catches on its own because a live member's chain moved
(item 2's tick); **B1** (main's keying: an entry kept whatever its port and
channel, the processor and thru never compared) fails feed A-E; **B2**
(main's release: the leaving members' chains as they stand, no release on a
sync) fails structure D (`owned=0`) and both moved-out sections (silent
render, `liveOwnedRefusals`); **R**, the rejected design (every entry
re-attached on every re-derivation), fails regressions N, the held note.
**NOT GATED:** item 3's processor branch - the SAME source moved onto a new
processor with its held notes - is reached by no case, since every verb that
swaps an instrument passes through a member leaving or arriving (B1 left
every instrument section green); it is what a processor changing under a live
member with no action behind it (a plugin rebuilding its instance, which no
verb or headless plugin does) takes, through `pumpEdits()`; the use-after-free the synchronous
notification avoids (a passing run cannot show a race on freed memory); two
armed children of one folder whose first moves its port (attached where the
first listens, item 3 - unchanged behaviour); a real USB keyboard (see the PR's
hand checks).

## inv. 95 — a MIDI input port FOLLOWS ITS DEVICE: a port that failed to open, or whose device was unplugged, re-opens by itself when the device is (back) there, and every armed track, the recorder and the Options page follow with no re-arm (QBX-386)

The author's rule (main/shell, 2026-12-06): no ordinary event may leave an
armed track needing a re-arm to be heard; the live path follows by itself.
The QBX-383 audit found the worse case (row C): `SMidiInputHub::portFor()`
put a port whose `open()` failed on a `failed_` list and refused that name for
the rest of the PROCESS, and no backend reported a disconnect, so a
controller plugged in after the arm, or unplugged and plugged back in while
armed, stayed dead until an application restart. Re-arming did not help.

1. **A PORT IS AN ENTRY; ITS DEVICE COMES AND GOES BENEATH IT.** The hub's
   `Port` (name, fan-out, every sink on it, the recorder's included) is made
   on the first ask and kept for the process, OPEN OR NOT. `live` is the
   hub's view: opened and its device still there. `isOpen()` and `describe()`
   report it, not the backend's `isOpen()` (an ALSA port whose device left
   still has its client).
2. **A FAILED OPEN IS RE-TRIED, LOGGED ONCE.** Every attach (`fanoutFor`,
   `recorderSink`) asks again while the device is LISTED - an unlisted name
   (a project from another machine) waits for the poll, so a refresh never
   makes and drops a sequencer client. `... would not open; it is retried
   while it is listed` is logged once per failure streak.
3. **ONE POLL, EVERY BACKEND.** `SApplication` runs `SMidiInputHub::poll()`
   every `kPollMs` (500 ms) on the main thread. No backend notification is
   used: WinMM has none, and the CoreMIDI notify proc and the ALSA announce
   port would be two more mechanisms compiled nowhere this repository's CI
   runs. One tick lists the ports once and, for every held port:
   - **gone** - its device left the list (or, WinMM, its index now names a
     different device), or `MidiInput::isConnected()` says the connection
     died: ALSA checks the subscription (`snd_seq_get_port_subscription`),
     which dies with its sender even when a fast replug lands at the same
     `client:port` between two ticks; CoreMIDI and WinMM answer `isOpen()`
     and rely on the list. The port is CLOSED and logged `went away`; the
     fan-out and its sinks stay.
   - **back** - not live and its device is listed: re-opened into the SAME
     fan-out (same `MidiInput` object, the callback never moves). The id is
     re-resolved by NAME (`resolveIn`); a port held by an id that no longer
     resolves - ALSA renumbers a replugged client, WinMM shifts indices, and
     the Options selection stores ids - is found by the device NAME it had
     when it was last open.
   The ALSA probe keeps ONE enumeration client for its `listPorts()` while
   not open, rather than one throwaway client per call: a client per tick
   would announce a client start and exit to every sequencer user twice a
   second.
4. **WHO FOLLOWS.** `pollMidiInputs()` raises `liveLanesChanged()` when a
   port went or came back, then `SSamplerKeyTaps::sync()`, then
   `midiInputPortsChanged()`:
   - a port that came back WITH sinks is heard already (the live lane's,
     the recorder's and the sampler taps' rings sit on its fan-out); one that
     was never open re-attaches through the refresh, whose attach asks again;
   - while a live entry's port is gone, `attachLiveEvents` keeps the entry,
     RELEASES its held notes (`requestAllNotesOff`: the device that would
     have sent the note-offs is gone, so a key down at the unplug would sound
     until the next disarm) and reports `its MIDI input '<port>' went away;
     it plays again when the device is back` as the head's NOT MONITORED
     reason; an arm while the port fails still reads `its MIDI input
     '<port>' is not open`;
   - the Options MIDI page, while open, rebuilds both port lists from
     `midiInputPortsChanged()` (`refreshMidiPorts`), keeping the user's
     selection, and showing a port the STORED selection names selected when
     it appears; an untouched list is re-remembered, so OK still writes
     nothing for it (servicesui inv. 15).
5. **NOTHING WAITS FOR A DEVICE.** A failing or vanished port costs one
   failed `open()` per tick; every backend's `open()` fails fast, and a gone
   port's close joins only our own ALSA poll thread.

Gates (all fail on main 36c2a2c4 with this PR's capture seam in place - the
shell files reverted, the devices and testkit halves kept):
`midi_port_recovery_arm` (gate 1: armed while the capture port FAILS, the head
and log say why, logged once across three polls; back, no re-arm, a note's
onset within 12288 frames and the closed-form level),
`midi_port_recovery_replug` (gate 2: a held note, the port GOES, the note is
released, the head says why; back, the next note heard with no re-arm; gone
and back between two polls, re-opened through `isConnected`),
`midi_port_recovery_record` (gate 3: a take refused while the port fails,
then four notes recorded once it is back; gone and back, four notes again),
`midi_port_recovery_options` (an open Options page loses and regains the
capture port). The seam is `midi-in-port-state` (gate 0): the capture
backend's simulated device, process-wide per port id (`fail` | `gone` |
`back`; gone kills every open connection for good, as an ALSA subscription
dies).
**NOT GATED (hand checks):** a real USB controller unplugged and plugged back
in on Linux (ALSA), macOS (CoreMIDI) and Windows (WinMM); the ALSA
`isConnected()` subscription check and the persistent enumeration client run
only against a real sequencer, and the CoreMIDI and WinMM paths are not
compiled by Linux CI (their backend files are unchanged: they rely on the
list poll); the Options page on screen while a device is plugged in; a
CoreMIDI device whose endpoint keeps its unique id across a replug and is
re-connected by CoreMIDI itself (the hub then sees nothing to do).

## inv. 96 — an OUTPUT DEVICE changed while a track is armed is used without a re-arm: the live lane is re-opened on it at once, or at the transport stop; an input device changed during a take lands at the stop that ends it (QBX-387)

The author's rule (2026-12-06): no ordinary event may leave an armed track
needing a re-arm to be heard. The QBX-383 audit read two device events that
would, from the code: `twSpeaker::setOutputDevice()` only STORES the id, so a
device the live lane held open stayed the OLD one until every armed track was
disarmed (measured: it did); and an input device change during a take was
deferred by `ensureBridge()` and, it read, never re-applied (measured: it is,
row 4).

1. **ONE ROUTE FOR AN OUTPUT DEVICE.** `SApplication::applyOutputDevice( id )`
   is what Options -> Audio's Apply/OK does with a changed output device and
   what `set-output-device` does: the "device unavailable" notice reset for a
   genuinely different choice, `twSpeaker::setOutputDevice()`, then
   `SLiveMonitor::outputDeviceChanged()`. The dialog then writes
   `audio/deviceId`; the verb does not (a `--test-case` run reads `default`
   whatever is stored, and shares the INI with the developer).
2. **A LIVE LANE THAT IS UP IS RE-OPENED ON THE NEW DEVICE**, in the live
   lane's own order for the DEVICE half only: the pump stopped (closeLive()
   requires it, and openLive() resets the ring it writes), the master-closure
   flag cleared, `closeLive()`, `openLive()` at the project rate, the plan
   republished, one reposition and a chase. The closure, its ownership and
   its exclusion are untouched: nothing about WHAT is live changed. The
   speaker says which device the open session is on
   (`twSpeaker::openOutputDevice()`, playback CONTRACT item 11), so a lane
   already on the chosen device is left alone. A refused open (the new device
   will not open, or not at the project rate) hands the closure back to the
   frozen lane exactly as a refused arm does (`openLiveOrRefuse_()`, shared
   with refresh()'s step 6); picking a device that works then arms it through
   `refresh()` - `outputDeviceChanged()` with no lane up - not a re-arm.
3. **THE TAKE-IN-PROGRESS SAFETY.** While the FROZEN lane holds the device -
   playing, recording, a count-in - the change is DEFERRED (logged once:
   `[LIVE] output device '<old>' -> '<new>' deferred: the transport holds the
   device until it stops`) and lands at the stop: `transportChanged()` asks
   again, and so does the 40 ms demand tick. A tail in flight is finished
   against the old device first.
4. **AN INPUT CHANGE DEFERRED DURING A TAKE LANDS AT THE STOP THAT ENDS
   IT.** `ensureBridge()` still defers a device or channel-mask change while a
   recording holds the bridge (reopening would throw the take away). The
   audit read that nothing re-applied it; MEASURED on main 36c2a2c4, the
   transport stop does: every take ends with one, and its `refresh()` runs
   after `SAudioRecorder::stop()` released the bridge, whether the record
   button ends the take (release, then the transport stop) or the transport
   is stopped first (the take ends inside the transport edge, whose rebuild
   comes after). The rebuild republishes the plan, which re-runs
   `ensureInput()` against what each track asks for now. A re-apply inside
   `releaseBridge()` was tried and dropped: no case could tell it from that.
5. **THE PUMP STOPS BEFORE A BRIDGE IS REPLACED.** Every live input source
   holds a RAW pointer to the bridge it was built on, and the pump renders
   the plan holding those sources until it adopts the next one, so closing
   the bridge under a running pump was a use-after-free on the pump thread -
   on every input device change while monitoring (Options', a track's, and
   row 4's re-apply), measured on main as `closeBridge()` reached from
   `publishPlan()`'s source builder with the pump running. `ensureBridge()`
   stops the pump before `closeBridge()`; every route there is followed by a
   republish that restarts it on the NEW bridge (`publishPlan()` itself,
   `refresh()`'s step 7, and for `acquireBridge()` the transport edge the
   recorder's start makes).

Gates: `live_output_device_switch.qxa` (armed and stopped: one more open, on
`capture-b`, a live note heard in the new device's capture; armed and
playing: deferred - no open - and landed at the stop, a note heard again) and
`live_input_device_after_take.qxa` (the track's input changed during a take:
deferred, the take kept its device; after the take - ended by record-stop,
and again with the transport stopped first - the live input is on the new
device with a live peak, no re-arm; it PASSES ON MAIN, row 4, and is a
regression guard).
**NOT GATED (hand checks):** a real output device switch while armed on
CoreAudio, ASIO, WASAPI and ALSA (the capture backend opens any id, and no
real backend runs on CI); Options' app-wide INPUT device changed during a take
(a test run reads `audio/inputDeviceId` as `default`, QBX-329 - the case moves
the track's own input, which reaches the same deferral and the same
re-apply); a new device that refuses to open or to run at the project rate
(no backend in the suite refuses); the pump-before-bridge order of row 5 (a
race on freed memory, which a passing run cannot show).

## inv. 97 — the live lane DELAYS THE BACKING by its latest live path D, so a track monitored through a latent chain is heard with what it is played against (proposal 60 M10, D3, D12; QBX-414)

1. **D IS THE PLAN'S, COMPUTED ONCE.** `twLivePlan::computeLatency()` (main
   thread, from the values the graph PUBLISHED: each insert's cached latency,
   each frozen root's path) gives every plan track its own latency (its
   inserts in series; a bypassed insert keeps it, D13), its live path (own +
   its latest live child), the REAL DELAY LINE that aligns it at its parent's
   sum, and the read offset of every frozen input and of a positional source
   (the metronome). D is the output track's live path, where live and frozen
   material meet (the ring in LinearSplit, the pump's master in Closure); 0
   with constrain on (inv. 98) or no lane. Every latency 0 is today's plan
   byte for byte (proposal 60 inv. 7).
2. **THE BACKING IS READ D LATE WHEREVER IT ENTERS.** The RT reads the root at
   P + path(root) - D (`twSpeaker::setLiveBackingDelay()`, the engine's read-ahead
   made SIGNED: a root-read position below 0 is a LEAD-IN of silence, playback
   CONTRACT "The root is read ahead"); the pump reads a frozen input at
   pos + path(input) + S - D, S being the latency between that input's sum and
   the plan's output; the metronome is pulled at pos + S - D (across a change
   of D, by item 5), so the click stays with the backing it counts (stopped too, so a count-in runs on into
   the take without a gap). The monitored input is not moved: it is late by
   its chain, and so is everything it is heard with.
3. **D REACHES THE RT BEFORE THE PUMP ADOPTS THE PLAN** (`publishPlan()`), and
   before a closure re-root, whose seek then reads at path - D. A running
   engine flips at once under M8's crossfade (D12): an arm of a latent chain
   is one flip to path - D, the backing repeating the difference once. The
   flip waits for pages of the new WIRING only when there is one -- the walk
   re-aligned the root, or the plan's ring gate (an arm or disarm re-wiring
   the master) is newer than the page the RT serves -- and then the ring gate
   is raised to the same epoch, so an entry built for the new D is never summed
   onto a root read at the old offset (trap T4). A change of D alone (constrain,
   a live member's latency) holds nothing: the next pull flips.
   **THE ARM/DISARM PROTOCOL OF THE RING (QBX-436, QBX-437, QBX-438,
   2026-12-15).** The author's rule (`live-handback-no-doubling-not-accepted`):
   a flip while playing neither doubles nor drops any track's material, not
   for one block. Over a LINEAR master the RT adds each ring entry to the root page
   it serves, so an entry must be summed exactly when that page lacks what
   the entry holds:
   (a) **THE GATES ARE FOR THE ROOT PAGE ONLY.** An arm gates its entries
       (`flipEpoch`) only when a TOP-LEVEL member joins the master's closure,
       a disarm runs its tail and cut only when one leaves it. A child of a
       folder that stays live was never in the root page (the folder is
       nulled there): its flip gates nothing (`describePlan()`'s `gate=0/0`),
       as an arrangement member's does (QBX-286).
   (b) **THE DISARM EPOCH IS READ BEFORE THE RE-WIRE.** T = the root rewire's
       `contentEpochNow()` + 1, read after ownership is released and before
       `applyExclusion()`, is the first epoch the un-wire can produce. The tail
       plan carries it as `flipEpochPrime`.
   (c) **THE DISARM CUT.** The entries the pump queued before it adopts the
       tail plan - up to a lead of them - hold the departing track too, but
       carry the previous plan's gate (an arm epoch, or none): a re-summed
       page landing inside the lead had them summed on top of it, the track
       DOUBLED for one or two blocks (measured on main: rms 0.223 = 2 x 0.111
       over 1024 frames, 1.0 s after the arm). They cannot be re-stamped, so
       BEFORE the bump the monitor publishes `twLiveMixRing::setDisarmCut(T,
       next plan generation, flux tag)`: every entry of an older plan
       generation (`twLivePlan::generation`, committed with each entry) is
       gated as a disarm entry on T - on its FLUX alone when that flux is the
       departing members' (the tag, (g)), whole otherwise; an arm entry under
       a cut is right only between its arm epoch and T. Since QBX-438 the cut
       is the fallback: the PAGE HOLD (h) keeps those entries off the
       re-summed page in the first place.
   (d) **THE CROSSFADE FOLLOWS THE VERDICT.** The ring fades out over the
       first span the disarm gate REFUSES (the re-summed page has just brought
       the track back) and fades in on the first span summed after any
       refusal. It used to fade out on the first entry CARRYING a disarm
       epoch, which silenced the departing track from the disarm until the
       re-summed page landed. Since QBX-439 the page no longer takes the
       track back hard on top of that fade: the engine crossfades it in over
       the same frames ((i)). Since QBX-444 the ARM's mirror is crossfaded
       too: the page that drops the arriving track no longer does so hard
       while the ring fades it in ((i)).
   (e) **THE TAIL ENDS ON EVIDENCE.** The monitor polls (`kDisarmPollMs`) the
       ring's `servedRootEpoch()` - the newest root epoch the RT has summed
       against - and finishes the disarm when it reaches T; the pump has
       rendered the departing members until then. After `kDisarmTailMaxMs`
       (4 s) it finishes anyway and counts `tailTimeouts` (`describe()`). The
       fixed 250 ms it replaces ended the tail whether or not that page had
       landed: measured with the re-summed page held back 800 ms, the track
       silent for 765 ms. When members stay live, the rebuild that starts
       the tail publishes the plan without the departing ones at once, as
       before, and the tail's end republishes nothing: the second
       publication repositioned every staying processor for no reason (on
       main the staying track lost a block 250 ms after the disarm).
   (f) **A NEW PLAN ON THE PLAYING TIMELINE KEEPS THE QUEUED RUN**
       (`LiveGraphPump::requestPlanReposition()`, inv. 12's amendment) -
       a top-level ARRIVAL too since QBX-438. The queued blocks lack the
       arriving member, so a root page that lacks it too must not be served
       under them (measured with the run kept and nothing else: the arriving
       track missing for 1024 frames): the page hold (h) sees to it. The new
       run a top-level arrival used to open made the RT drop the queue and
       starve one block while the pump pre-rolled: every live track but the
       arriving one silent for exactly 1024 frames at every such arm
       (measured on main a97fb16c: ring gated:0, dropped:3, starved:1).
   (g) **THE FLUX LAYER (QBX-438).** One entry carries every live member's
       sum, so a gate that keeps or refuses it whole cannot keep a member that
       STAYS while another flips: on an arm the staying member was refused
       with the arriving one until the re-summed page landed (main: 810 ms
       with the page 800 ms late), on a disarm cut with the departing one
       (main: 905 frames). So a plan whose flip moves only SOME top-level
       members of a linear master (`publishPlan(..., flux)`: an arm's
       arriving members, a disarm tail's departing ones) has the pump write a
       second layer beside the sum: the flipping members' share of it
       (`twLivePlan::fluxTracks`; the "live sum" is a unity sum, so the share
       is exact). The gate's verdict and the crossfade apply to the flux
       alone - a refusal sums `full - flux`, the members that stay
       (`describe()`'s `split=`). A plan whose output IS the flipping member
       (it is the only one) or that has no flip writes none, and the gate
       takes the whole entry as before; under a Closure nothing is gated.
       `describePlan()`'s `flux=` is the number of flux members.
       **AMENDED BY QBX-521 (2026-12-28): A REPUBLISH INSIDE AN ARM'S
       WINDOW KEEPS THE ARM'S FLUX.** A plan republished on the playing
       timeline with nothing joining or leaving - refresh()'s fast path (a
       live member's latency, a fader, a transport edge) and a seek - gates
       its entries on the root's epoch, which inside a top-level arm's
       re-freeze window is at least the arm's while the page the RT serves is
       older and still HOLDS the arriving members. It carried no flux, so the
       gate refused its entries whole: every member that STAYS was silent
       until the arm's page landed (measured on main 292b6db7 with the page
       held 800 ms, `live_republish_in_arm_window`: the staying track silent
       27661 frames after a latency change of another member 200 ms into the
       window, 28677 after a seek, 3 of 3 runs). Such a republish now carries,
       as its flux, every top-level member whose arm epoch
       (`armEpochOf_`) is newer than the ring's `servedRootEpoch()`
       (`SLiveMonitor::armWindowFlux_()`, describePlan()'s APPENDED
       `armWindowCarries=`): the refusal takes only them - the page in hand
       has them - and the members that stay are summed throughout. The gate
       itself is unchanged (still the root's epoch, so the arriving members'
       seam is the arm's, (i)). LIMIT: when the republish also moves D (a
       live member's latency), the engine's backing flip waits for a page of
       that epoch (item 3's first paragraph), so for the rest of the window
       the staying members, built for the new D, are summed over a root read
       at the old offset - late against the backing by the change in D, not
       silent; it ends with the window (read off the code, not measured). The device re-open republishes (a
       fresh ring, `servedRootEpoch()` 0) and a tail plan's republish
       (`publishWithTail_()`, QBX-511's) are not changed.
   (h) **THE PAGE HOLD (QBX-438).** The flux makes the entries a flip
       produces right over either root page. The ones queued BEFORE it are
       right only over the page they were queued for - an arm's lack the
       arriving track, a disarm's hold the departing one whole. So the
       monitor publishes `twLiveMixRing::setPageHold(epoch, beforeGen)` with
       the cut's terms (before the bump, the first epoch the bump can
       produce, the flip plan's generation), and the RT asks
       `twlive::pageHoldFor()` before every pull of the root: while an entry
       it is about to play is of an older generation, the engine does not
       ADOPT a root page that new (`AudioEngine::setLiveHoldEpoch`): it keeps
       the page in hand or the stale fallback (proposal 16), and a pending M8
       flip that needs such pages waits too. The root page thereby switches
       where the ring does, at the flip plan's first entry (`holds=`). The
       hold is SOFT - with no older page covering the position the new one
       is served rather than silence (`holdMisses=`, the cut then guards the
       entries) - and BOUNDED, kPageHoldMaxFrames (32768) per hold
       (`holdTimeouts=`): a hold that outlived its entries would freeze the
       backing.
   (i) **THE SEAM IS A CROSSFADE (QBX-439; the author's
       `live-handback-seam-is-a-crossfade`).** The page that ends the tail
       (epoch >= T) came in at full level in one frame while the ring faded
       its copy out over 120 frames: the departing track DOUBLED for those
       frames, and the sample after the seam jumped by the track's own value
       there - measured on main be52a6ce 0.04 - 0.16 on a 0.157-amplitude
       sine at every hand-back, the audition's included (inv. 101), its size
       set by WHERE IN THE CYCLE the seam lands, not by the hold's length
       (QBX-434's "short holds are worst" pair came out the other way round
       when re-measured). It was a level transient, not a phase step: the two
       copies were in phase. Now twSpeaker hands the engine the ring's disarm
       epoch and fade length before every pull (`AudioEngine::setLiveSeam`),
       and the frozen lane, having served a page OLDER than T, crossfades the
       first page at least T in from the page it replaces at the same root
       position (M8's `fadeOldPage_`/`blendFlipFade_`; `liveSeamFades()`, describe()'s APPENDED `seamFades=`):
           out = old + t (new - old) + (1 - t) ring
       - the old page plus the track exactly when the ring's copy and the
       page's are the same material, a linear 2.5 ms crossfade when they
       differ. It fades only from the page IN HAND at that position (a frozen
       page carries no stale predecessor), so a seam fades once and an edit's
       re-freeze afterwards is adopted hard; none while an M8 flip fade runs. Rejected: cutting the ring hard at the verdict
       (exact on equal material, a step on unequal).
       **THE ARM'S SEAM IS ITS MIRROR (QBX-444).** The page that ENDS an arm
       (epoch >= the arm epoch A the ring's entries carry) came in hard while
       the ring faded the arriving track IN: the track dipped to 0 at the
       seam and came back over the 120 frames - measured on main 902da469
       0.110 - 0.157 on the 0.157 sine at every arm, the lane's opening one
       (a fresh fade) and the re-arm alike, and on the held arm of a flux
       (Flip's, `live_flip_staying_member` (B): 0.129 at 134144). Now
       twSpeaker also hands the engine the arm epoch of the entries the pull
       plays (`twlive::armSeamFor`, the third argument of `setLiveSeam`), the
       engine crossfades that page in from the page in hand by the same rule
       and REPORTS it (`liveArmSeamStarted()`, counted apart:
       `liveArmSeamFades()`, describe()'s APPENDED `armSeamFades=`), and the
       speaker then restarts the ring's fade-in at that pull's first frame:
           out = old + t (new - old) + t ring
       The restart is what keeps the two sides one crossfade where the ring
       would not have faded on its own: under a page hold the flip's first
       entries are summed with no refusal before them, the flux at full gain
       - exact on main over a page cut hard, DOUBLED over a fading one. Only
       the flux fades in a split entry, the steady members stay at unity.
       A latent arm (D moves) is M8's flip, whose crossfade already does
       this (the ring gate is raised to its epoch).
   (j) **THE FREEZE PATH'S RUN SURVIVES THE TAIL (QBX-439; the author's
       `freeze-run-replay-past-preroll-cap-accepted`).** Ownership is
       released at the disarm, so the tail's pump blocks render the departing
       instrument on the SAME instance between the freeze path's re-frozen
       pages. Each such page was a reposition pre-rolled from max(held note,
       P - 4 s): a note that began more than 4 s before the page was chased
       at another position than on the run's previous page, a PHASE step at
       the page boundary (measured on main: p0 = 70144 / 135680 at 262144 /
       327680, 0.32 - 0.75 rad, in 16 of 21 baseline captures). A frozen page
       that continues the freeze path's own run now REPLAYS that run from its
       origin (plugins inv. 40, `resumeFrozenRun_nolock`) - the page the
       uninterrupted run would have rendered. The cost, accepted: 214144 -
       303680 discarded frames where the capped pre-roll was 192000, on 1 - 2
       pages per hand-back.
   LIMITS: (1) OPEN DEFECT, not an accepted limit - QBX-445: a hand-back
   whose first re-frozen page starts more than 4 s after the LIVE run's
   origin (the arm's own pre-roll, capped at 4 s) carries the note at another
   phase than the ring's copy, and the pump block that repositions after
   that page (the tail's interleave, (j)) chases at P - 4 s: a step in the
   RING'S OWN copy, heard when it lands before the seam (a 1 s arm on a note
   held 5.5 s: 0.206 at the seam on main, 0.087 with (i)/(j), 3 of 3 runs -
   the step at the block's first frame, (i)'s ramp after it).
   (2) When members STAY, a disarm publishes the plan without the departing
   ones at once ((e)); the departing track is then heard from the queued
   entries and its re-summed page only, and silent between them when the
   page lands after the lead: measured ~37000 frames with the page held
   800 ms, 1025 frames in 1 of 3 runs with a latent departing chain, none in
   6 plain runs (main the same). Keeping the TAIL plan (the departing
   members as its flux) until the page is served was built and covered the
   held page, but the tail renders the departing processors alongside the
   freeze path (E5, the overlap (j) replays across) and with the latent chain made the
   pump late: the STAYING track lost 1024 frames in 3 of 4 runs. QBX-440,
   after QBX-439. (3) Not this protocol's, found with it (proposal 60 M10):
   a staying track whose alignment delay GROWS (another member's latent
   arm) is silent for the difference the first time - the new line has no
   history - QBX-441; a latent insert is silent for its latency on a
   re-arm - QBX-442. (4) Found by QBX-444's windows: with members STAYING,
   the departing track steps at its disarm seam (0.155 / 0.121, no tail to
   crossfade, (e)) - left to QBX-440 with (2) - and at the second disarm of
   a pair the STAYING track's live voice stepped in phase (0.152: re-chased
   with its note held past the 4 s pre-roll). The staying track's step is
   FIXED by QBX-449 (2026-12-18, playback inv. 17 as amended: a kept plan
   reposition no longer re-chases a live processor whose mapping did not
   change); the departing track's seam is not, and the two staying cases
   name its windows as uncovered.
   AMENDED BY QBX-455 (2026-12-18): the STAYING track also faded in from
   exactly 0 over the ring's fade at the first block of a disarm plan, 1 run
   in 12 (Stay at 147456 or 243712 in the two staying cases): the departing
   member's flux, gated by the cut on the old plan's last entry, left the
   ring's one fade state fading out, and the disarm plan's first entry - no
   flux - was summed on it. A whole entry after a split one now starts at
   unity (playback inv. 13 as amended); describe()'s APPENDED
   `fluxHandoffs=` counts the boundaries where the old rule would have
   faded (1 in a run that reaches such a boundary, 0 in most - a timing
   condition, so no case asserts its value).
   (k) **THE DEPARTING MEMBERS' TAIL IS PRE-RENDERED (QBX-454, 2026-12-19;
       the author's `handback-tail-is-pre-rendered-no-second-renderer`).**
       A disarm while playing that takes a TOP-LEVEL member out of the master
       - linear or, since QBX-527, a Closure - in a pass that arms nothing, no
       longer releases, cuts and un-wires at once. It publishes the TAIL PLAN with the departing
       members as its TAIL (`publishPlan(..., TailMode::NewTail)`,
       `twLivePlan::tailTracks`): they stay live-owned and wired out, the
       pump hands them to its tail worker at its next block and plays what
       the worker renders ahead of the clock (playback inv. 22). When the
       worker is done - its buffer complete (the 4 s cap: 191488 frames in
       ~20 - 30 ms for the test sine) or cancelled - `checkDisarmTail_()`
       makes the hand-back (`completePreRender_()`) in (b)/(c)/(h)'s order:
       release, T read before the re-wire, cut and page hold, un-wire - and
       republishes the tail plan carrying T, so the buffer plays on, summed
       while the served page lacks the members and refused from the
       re-summed one on, under (i)'s crossfade, and (e)'s evidence ends it.
       From the release the freeze path has the instances to itself: no pump
       block between its pages (so a hand-back no longer reaches (j)'s
       resumes) and no re-pre-roll on the live thread.
       WHEN MEMBERS STAY they get the tail too (QBX-440): the tail plan stays
       published through both stages, and the tail's end republishes the plan
       without them (a kept reposition, which since QBX-449 re-chases nothing
       whose mapping is unchanged; a D that the departing member held moves
       there, not at the disarm). This corrects (e)'s "publishes the plan
       without the departing ones at once". A republish during the tail (a
       fader move, a transport edge) republishes the tail plan
       (`publishWithTail_()`), never one without the members; an ARRIVAL in a
       later pass finishes the tail first (a re-arm may name a member the
       worker renders); a seek RESTARTS the tail while the worker still
       holds the members (QBX-481, below); a stop ends it at the next
       poll; a tail the pump never hands off, or a worker that does not finish
       within kDisarmTailMaxMs, is handed back anyway (`tailTimeouts`). Any
       other disarm (stopped, a folder's child, an arrangement's member, a
       pass that also arms) hands back at once, as before.
       UNDER A CLOSURE (QBX-527, 2026-12-29; the author's convention: no
       Closure-only exception to the no-gap hand-back) the same two stages
       run, with the RT side left out and another evidence. The tail worker
       renders the departing track and the pump sums its buffer at the
       master node (`tailParent`, before the master chain: the ring is the
       whole master). The hand-back releases and un-wires as above but takes
       no T, no cut, no page hold and no retake or arm window (QBX-528: an
       entry is the whole master, and nothing is summed under the ring), and
       `publishWithTail_()` carries no prime. It ends on THE DEPARTING ROOTS'
       OWN PAGES: the plan without the members reads each one as a frozen
       input of the master node from the end of the queued run on, at
       `closureReadAt_()` (the tail's `pumpAt()` plus path(root) + S(node) -
       D off the tail plan), and is published - a kept reposition - only once
       the page there, and the one `kClosureReadyFrames` on, are CURRENT
       (`closureHandbackPagesReady_()`, the re-root warm-up's test).
       `pumpDemands()` demands them from the hand-back on (they are the
       freeze path's from then); kDisarmTailMaxMs bounds the wait
       (`closurePageTimeouts`, also counted in `tailTimeouts`). A lane that
       closes (no member stays) reads none and ends at the hand-back.
       MEASURED ON MAIN d62d25cd (handed back at once, the plan reading the
       root published in the disarm's own pass): `live_arm_closure_seam`
       left Flip's channel silent one block at either disarm in ~1 run in 15
       (`misses=1`; the page at the playhead being frozen, or locked, at the
       pump's first read, with no page to keep yet). `describe()` APPENDS
       `closureHandbacks= closurePageTimeouts=`. Gates:
       `live_disarm_closure_late_page` (deterministic: `inject-late-pages`
       makes every page the freeze path starts in 300 ms land at the
       window's end, Flip's page at both disarms included - `closureHandbacks=2 closurePageTimeouts=0`, `misses=0`,
       `tailReleasedRenders=0`, both channels continuous under an envelope
       fit) and `live_arm_closure_seam` (the same counters, unforced).
       NOT COVERED: a seek or a wrap after the claim under a Closure ends the
       hand-back at once (take-back, inv. 34's retake, needs T; the members'
       pages then bring them back at the new position, as every track's do).
       The departing members stay owned while their tail is rendered: the
       owned-set sync keeps them (`syncOwned_`).
       `describe()`'s APPENDED `tailPreRenders= tailCompletes= tailCancels=
       tailRunOuts= tailRendered= tailPlayed= tailWaits=` and, after them,
       `tailReleasedRenders=` - plugins inv. 71's count of live-thread renders
       of a released processor, summed from each tail's pre-render to its end
       (0: the author's rule; a disarm that hands back at once, outside a
       tail, is not counted there). THE COST, per
       hand-back: one render of the departing chain over the cap off the live
       thread (the report's model: ~150 ms at 27x, ~570 ms at 7x) and the
       re-summed page that much later; ~1.5 MB (the buffer holds the members'
       sum at the master's width). A buffer that runs out before the page
       lands ends in a fade (the worker fades its end at the cap; the pump
       fades its last block on a run-out) and the members are silent until
       the page fades them in: `set-live-tail-cap` forces it.
       MEASURED ON MAIN 230a8b20, the cases' own construction, then FIXED:
       `live_flip_staying_member` (A) Flip's channel through both disarms
       0.155 at 146433; (B) Flip silent 37890 frames at its held disarm
       (residual 0.0415); `live_flip_staying_folder` Fold's channel 0.155 at
       146433; `live_handback_phase` (C) the whole hand-back 0.0868 at 338944
       and (E), QBX-445's H2 (a 5 s arm on a note 1.5 s old), 0.150 at
       338945; `live_handback_long_hold` (H3, a 30 s arm) 0.147 at 1538048.
       All clean on the fix (loops: the PR). LIMITS (1)'s ring-side step,
       (2) and (4)'s departing-seam half are fixed by it (corrections below).
       A SEEK OR A WRAP RESTARTS THE TAIL (QBX-481, 2026-12-21; playback
       inv. 31). While the tail is pre-rendering (the PreRender stage), a seek
       no longer hands back at once. `seeked()` asks the tail to restart
       (`twLiveTail::requestRestart()`), republishes the tail plan and
       requests the pump's reposition: the pump names the new position at
       its seek (a loop wrap reaches it the same way, from the clock), the
       worker repositions the members there and renders on, and the
       pump plays that render, so the departing track keeps sounding while
       its re-summed page is under way. The hand-back is the same CLAIM in
       both places: `checkDisarmTail_()` and `completePreRender_()` take the
       tail with `claimForHandBack()` (Complete to Released, atomically
       against a restart). A restart that wins makes the buffer Running again,
       and the poll waits for it to finish once more. After the claim (the
       Handback stage) the freeze path owns the members, so a seek still ends
       the hand-back at once as before: the tail is cancelled and the track is
       silent at the new position until its page. That is the half not
       covered. `describe()`'s APPENDED `tailRestarts=` (the pump's restarts,
       the tail in flight included) and `tailSeekRestarts=` (the seeks this
       monitor kept the pre-render for), then `spanSplits= spanHardEdges=`
       (playback inv. 32: RT callbacks gated span by span, and the epoch
       edges among them). `set-live-tail-pace speed="N"` (a test fault)
       paces the worker to N x realtime, so that a seek can land inside the
       pre-render. Gates: `live_handback_seek_restart`, and
       `live_handback_no_doubling`'s seek section (restarted, completed).
       A SEEK AFTER THE CLAIM TAKES THE TAIL BACK, AND NO SEEK LEAVES A GAP
       (QBX-485, 2026-12-22; playback inv. 34; the author's `seek-after-
       handback-claim-takes-tail-back`, `seek-inside-handback-no-gap`). This
       corrects the paragraph above in three places. (1) `SApplication::
       setGlobalLocatorPos()` calls `aboutToSeek()` before the engine is
       told: in the PreRender stage it HOLDS the claim (`twLiveTail::
       holdForSeek()`) until the pump has made the seek's restart, or for
       `kSeekHoldMaxMs` (1000) - so a cheap tail, done ~10 ms after the
       disarm, is no longer claimed between the seek and the pump's sight of
       it (`live_handback_no_doubling` on CI's fast runner: claimed, then
       ended at the jump). `seeked()` no longer calls a positionless
       `requestRestart()`. (2) In the Handback stage it TAKES THE MEMBERS
       BACK (`takeBackTail_()`, in the arm's order: captures asked, lane
       owned, the retake window `twLiveMixRing::setRetake(T, T2)` and an
       arm's page hold before the bump, exclusion, drain, ownership last),
       back to the PreRender stage with the tail in `Restart`. A wrap, which
       no one announces, is taken back when the pump asks
       (`twLiveTail::takeBackWanted()`, read by `checkDisarmTail_()`'s poll),
       late by that poll. (3) The pump makes every restart itself, so the
       departing track sounds from the first block after the seek (playback
       inv. 34 (a)). The ring's retake windows are cleared at
       `finishDisarm()`. `describe()`'s APPENDED `tailTakeBacks=
       tailSeekHolds= tailHoldExpiries= tailPumpRestarts= tailPumpFrames=
       retakeSeamFades=`; `tailRestarts=` counts a seek's or a wrap's
       restarts, not a re-render at the seek's own request. The verb
       `wait-live-handback` waits for a stage (a test seam). Gates:
       `live_handback_seek_restart` (S), (H), (P), (C), `playback_test`
       "QBX-454" (7h), (8), (8w) (QBX-487: now (8l)).
       THE SEEK CARRIES ITS TARGET AND TICKET (QBX-538, 2027-01-01; playback
       inv. 34 (e), plan 61 §3.7). `setGlobalLocatorPos()` keeps the ticket
       `twSpeaker::requestSeek()` returns and calls `seeked(o, ticket)`;
       while playing, `seeked()` asks `LiveGraphPump::requestSeekTo(o,
       ticket)` in place of `requestReposition()` (both the PreRender branch
       and the plain one), so the pump pre-renders the seek run the RT adopts
       when it jumps. Stopped, or with no ticket, it is the plain request as
       before. Gate: `live_handback_short_seek_back`.
       A WRAP AFTER THE CLAIM IS SEEN COMING (QBX-487, 2026-12-23; playback
       inv. 34 (d)). This corrects (2)'s last sentence: the pump knows the
       cycle end (`twSpeaker::setCycle()` writes it onto the live clock), so
       within 200 ms of it it asks for a claimed tail back AHEAD of the wrap
       - the same `takeBackWanted()` this poll answers, now before the RT
       wraps - and holds the claim of a tail still pre-rendered
       (`twLiveTail::holdForWrap()`, which `checkDisarmTail_()`'s claim meets
       as it meets a seek's hold). The wrap then restarts the tail on the
       pump as an announced seek does: no gap. A wrap that does not come
       hands the members back once more (the tail Complete again, claimed
       at the next poll). Only an answer later than the window is still
       late. `describe()`'s APPENDED `tailWrapHolds= tailWrapAsks=
       tailWrapNoShows= tailLateTakeBacks=`. Gates: `live_handback_wrap_claim`
       (C), (N), `playback_test` "QBX-454" (8w), (8n), (8x), (8l).
       A DISARM WHILE THE JOIN WORKER STILL RENDERS PART OF THE DEPARTING
       TRACK (QBX-488, 2026-12-23; playback inv. 36) hands that part to the
       tail instead of cancelling the job. `describe()`'s APPENDED
       `tailJoinHandOvers= tailJoinLate=`: the join's hand-overs to the tail
       and those made late, folded in at each hand-back. Gate:
       `live_disarm_mid_rechase`.
   (Corrections 2026-12-19, QBX-454: LIMITS (1) - the RING-SIDE step is
   fixed: nothing renders the released instrument between the freeze path's
   pages, so the ring's copy is the live run's own continuation up to the
   seam. What remains of QBX-445 is the seam's DIFFER half for a note held
   past the 4 s cap (the live run and the re-frozen page chase it from
   different capped points), which (i)'s crossfade blends - under 0.01 in
   (C), (E) and H3; the bounded replay that would make the copies equal is
   QBX-445's. (2) is FIXED: members that stay get the tail ((k)). (4)'s
   departing-seam half is FIXED with it: Flip's and Fold's channels are now
   asserted through every disarm.)
4. **A REPUBLISH NEVER CANCELS A PENDING FLIP.** `twSpeaker::setLiveMasterClosure()`
   runs on every publication and used to re-sync the read-ahead as a
   seek-adopted target every time, which silently turned a pending running
   flip (M8's, or this one) into one that waits for a seek. It re-syncs only
   when the root it plays actually moves.
5. **THE CLICK CROSSES A CHANGE OF D BEAT BY BEAT, ONCE AND WHOLE (QBX-428).**
   The backing repeats or skips the difference under a crossfade (item 3); a
   click must not: a beat sounded twice is a false beat to play to, one
   skipped is a lost count, and main's jump did both (measured: the downbeat
   twice, 9600 frames apart, on an arm; a beat lost on constrain on). When an
   adopted plan moves the metronome's read, `LiveGraphPump` hands the source
   the old offset, the new one and the first block position of the new plan
   (`twLiveInputSource::pullAcrossMove()`; the move is carried by track key
   across a republish that does not move it, survives the explicit
   reposition an arm or a finished disarm makes onto the timeline already
   playing, and ends at a seek, a wrap or a transport edge), and
   `twMetronomeSource` applies ONE rule: **a beat sounds at
   the new read only when its onset is at or after the flip under BOTH reads;
   every other beat sounds at the old read.** So the click in flight finishes
   where it started; when D grew, a beat that already sounded is not started
   again (the click waits the difference, one interval of a beat + |dD|);
   when D shrank, the beat the jump passes over still sounds, at the old
   read, and the next is on the new grid (one interval of a beat - |dD|).
   Before the seam the click is on the old backing's grid, after it on the
   new one's, and a count-in keeps its count. Nothing is cut or begun
   mid-click, so there is no crossfade: blending the two reads as the backing
   does would still sound the repeated beat and still lose the skipped one.
   LIMITS: a jump of more than a beat less a click (|dD| > 480 ms at 120 BPM)
   puts a passed-over beat on top of a new one (the count still holds); a
   second change of D before the first one's seam has passed is measured
   against the previous plan's read only.

Gates: `live_backing_delay` (an arm while playing: one flip to -9600 with a
120-frame fade, the backing's next onset exactly 9600 later and the monitored
input late by the chain plus the lane, aligned; constrain on through the
transport toggle: a second flip, the backing on time, the input still late by
the chain), `live_backing_delay_pump` (a live folder's unarmed child and,
under a Closure, an unarmed top-level track, both read by the pump D late),
`live_metronome_backing_delay` (the click at +9600, and on the grid with
constrain on), `playback_test` "proposal 60 M10" (the lead-in, a flip into and
out of it, a cycle starting in it); item 5: `live_metronome_d_change` (one
play, five changes of D -- arm, constrain on, constrain off, a latency report,
disarm -- each leaving exactly its one seam interval, through
`assert-metronome-clicks seamIntervals`) and `playback_test` "QBX-428"
(bit-exact at chosen flips: a click in flight on a grow and on a shrink, a
passed-over beat, the move carried across a republish and across an arm's
reposition, a count-in through a shrink and a grow keeping four beats, a seek
ending the move).
The ring protocol (item 3, QBX-436/437): `live_handback_no_doubling` (one
track armed and disarmed while playing, 1.0 s and 1.5 s apart, and with the
re-summed page held back 800 ms by `set-readahead-hold`: every 8000-frame
window of the sustained note at one note's level +-3 %, `tailTimeouts=0`),
`live_folder_child_flip` (a child of a live folder armed and disarmed twice
while playing, constrain off, D moving: no silent run over 64 frames on the
constant backing, `gate=0/0`), `live_folder_instrument_lag` (D)'s two
continuity windows, and `playback_test` "QBX-437" (the disarm cut and the
verdict-keyed fade, frame by frame). Items (f)-(h), QBX-438:
`live_flip_staying_member` (two top-level sines on the two channels, the
second armed and disarmed twice while the first stays live, then with the
re-summed page held 800 ms across an arm and a disarm: every 8000-frame
window of each channel at one note's level +-3 %, no silent run over 64
frames, `split=` used, `holdTimeouts=0`; and (C) the keyboard audition's
hold of the second track, inv. 101, with the first one's channel asserted
throughout), `live_flip_staying_folder` (the
flipping member a folder whose child is armed), `live_flip_staying_latent`
(the flipping member latent, D moving with constrain off, the alignment with
it on; and (C), QBX-452, a third latent member keeping the staying track
aligned on both sides of the disarm, playback CONTRACT item 7's QBX-452
amendment), and `playback_test` "QBX-438" (the flux's split sum and fades, the
cut's tag, an arm entry under a cut, `pageHoldFor()`'s cover and cap) and
"QBX-438: the live page hold" (the engine keeps the page in hand while held,
adopts the new one when released, and serves it softly with no older page).
Items (i)/(j), QBX-439, FRAME BY FRAME with `assert-audio-continuity`'s sine
predictor (`frequency`, `maxResidual="0.01"`; a steady sine reads ~6e-5, a
120-frame crossfade between differing copies under ~0.003):
`live_handback_phase` ((A) a 1.0 s and (B) a 2.5 s arm on a held E4, every
frame from after the arm's seam to the note's end; (C) a 1 s arm on a note
held 5.5 s, its later re-frozen pages past the cap - the tail and seam left
out for QBX-445), the same windows on each capture of
`live_handback_no_doubling` and on `piano_roll_audition_play` (inv. 101);
all three failed 3 of 3 runs on main be52a6ce, every section, at the seam
(0.04 - 0.21) and in 16 of 21 captures at a later page too. The crossfade's
DIFFER half is unit level only: no hand-back a qxa reaches carries
different material across the seam without QBX-445's step in the ring.
`playback_test` "QBX-439: the live hand-back seam crossfade" (content that
CHANGES across the seam: every sample the exact blend, one fade, none at the
next page, an edit with no seam epoch adopted hard) and `plugins_test`
"QBX-439 the freeze path's run across a pump tail" (the replay, its length,
and each forget site a unit can reach ending the run).
The arm's seam (QBX-444), with the same predictor: every window of
`live_handback_phase` and `live_handback_no_doubling` starts BEFORE the arm
(the lane's opening arm in each section, and (D) of the first: arm, disarm,
re-arm, disarm in one play), `piano_roll_audition_play` covers the hold's
start up to the release (the auditioned A4 fades in with the ring on top of
the E4), and `live_flip_staying_member` and `live_flip_staying_folder` have
one window per channel through every arm - Stay's (the lane opens), the
flipping member's twice under a page hold as the flux (the folder's: C
armed, Fold joins; the same entries, the same seam), and Flip's held arm.
The flux arms under a hold did not dip on main (summed at full over a page
cut hard: exact); their windows are what the restarted fade-in answers to.
The arm's DIFFER half reaches a qxa, unlike the disarm's: in
`live_handback_phase` (C) the note is held 5.5 s at the arm, so the live run
(pre-rolled from the 4 s cap) and the frozen page carry it at different
phases, and the seam reads ~0.0014 - the linear crossfade's ramp - where a
hard cut steps.
Every one of these cases failed 3 of 3 runs on main 902da469 at an arm's
seam (0.088 - 0.157; the folder case on the branch with the fix removed,
3 of 3, 0.147 at Stay's arm as in its sibling). Left out, by name, in the two staying cases: the flipping
member's DISARMS (a step on its channel) - QBX-440. Stay's window runs
through both disarms since QBX-449 (main b3f6a602: 0.152027 at 242689, 3 of
3 runs in each case). `playback_test` "QBX-444: the live arm seam
crossfade" (content that CHANGES across the seam: the exact blend, the
report, one ARM fade counted apart, none past the seam, a disarm seam never
reported as an arm one) and "QBX-444: the arm seam through the real
callback" (a ramp of 0.25/N where the page cut hard under the ring's
fade-in steps 0.75).
The pre-rendered tail (item 3 (k), QBX-454), with the same predictor: the
staying cases now assert the flipping member's channel THROUGH every disarm
(`live_flip_staying_member` (A) and (B) - (B) also by the gap and level
windows through its held disarm, QBX-440's criterion - and
`live_flip_staying_folder`), `live_flip_staying_latent` asserts Flip's channel
(gap and level) through both disarms in all three sections, `live_handback_phase`
(C) covers the whole hand-back and its new (E) is QBX-445's H2, and
`live_handback_long_hold` is H3; each ends with the reader -
`tailReleasedRenders=0` (plugins inv. 71: no live thread rendered a released
processor during a hand-back), `assert-render-policy
minTailPlayedFrames="1024"` (the pump played the worker's buffer) and
`tailPreRenders=N tailCompletes=N tailCancels=0` - and
`live_handback_no_doubling` checks the worker is Qt-free (`assert-qt-free`)
and that a seek during the tail cancels it and hands the member back (its
page brings it back at the new position). `playback_test` "QBX-454" is the deterministic half
(playback inv. 22), including the heavy-instrument fixture.
**The late take is gone (proposal 60 M11, QBX-415).** M10 merged ahead of M11
with a KNOWN LIMIT the author accepted on 2026-12-12: with constrain off, a take
recorded while monitoring through a latent chain landed D frames late, because
the placement still assumed the undelayed backing. M11 subtracts D in
`SRecordPlacement` (inv. 19, 22) and puts the MIDI clock, the meters and the
drawn playhead on the same heard conversion, out + D (inv. 6, 25). **NOT GATED:** a D change crossfading a frozen read inside the pump
in a qxa (gated at unit level, `playback_test` "M10" pump crossfade); item 5's
count-in kept across a change of D (unit level only: a qxa count-in runs
stopped and no case changes D inside one), a seek ending the move (unit
level only) and its two limits (a jump longer than a beat, two changes
inside one seam); a cycle shorter than D at the
timeline's start (handled in the engine, unit-level only); the ring gate
raised to the publication's epoch (`twlive::ringGateEpoch`) and the epoch-0
flip for a D-only change (`twlive::backingFlipEpoch`) are gated at UNIT level
only (`playback_test` "M10 T4" and "M10 D-only"): on the cases' graphs the
pages and the flip land within a pull, so no qxa bites, and a call site that
stopped calling them would be seen by nothing; Windows and macOS. Of item 3's
ring protocol: the tail's END ON EVIDENCE is told apart from a fixed tail
only when the fixed tail is shorter than the hold (a 1000 ms fixed tail
passes the 800 ms case); the `kDisarmTailMaxMs` cap is reached by no case;
a Closure's tail (still the fixed `kDisarmTailMs`); the LIMITS above
(QBX-440, QBX-441, QBX-442, QBX-445 - each case says which windows it
leaves out for them); of (i), a seam under RESAMPLING (the engine fades
engine-rate frames, the ring device-rate ones) and a seam whose page is
adopted mid-callback at a page boundary (the ring's verdict is per
callback), and its guard that no seam fade starts while an M8 flip fade runs
(no case makes the two coincide); of (j), the forget sites in `setRoutedOutBuses`,
`setKeyChannels`, `rebuild_nolock` and the latency restart (no unit rig
reaches them; the six one does are gated). Of the arm's seam (QBX-444): the
ring's restarted fade-in assumes the engine's fade began at the pull's first
frame (a page adopted at the root position of the page in hand is the first
batch's; a cycle wrap back into the same page mid-pull could break it, and
no case makes the two coincide); an arm under resampling, as for (i); an
arm of a metronome-only lane, whose whole entry (the click included) then
fades in as after any refusal; `armSeamFor` skipping an abandoned run's
entries (as `pageHoldFor` does; no case has one queued at an arm). The
ring's restart is gated by the staying cases alone (`playback_test` passes
without it: its arms are refused first, so the ring fades on its own). Of (g)/(h): a hold the engine could not keep
(`holdMisses`) and a hold reaching its cap are reached by no case (unit
level only); the both-epochs rule for an arm entry under a cut and the cut's
flux tag are unit level only (a disarm before the arm's page lands, or two
flips inside one lead).

## inv. 98 — CONSTRAIN DELAY COMPENSATION stops delaying the backing and nothing else; live paths stay aligned with each other through REAL delay lines (proposal 60 M10, D3, D14, D15; QBX-414)

1. **ONE KEY, `transport/constrainDelayCompensation`** (`SOpt::
   ConstrainDelayCompensation`), a bool, DEFAULT OFF, a work-style preference
   that roams in the RECORDING group (`sprefgroups.cpp` and inv. 81's table).
   The palette's toggle (`Cd`, `describeProjectSurfaces()`'s `|constrain=`) and
   Options -> Audio's checkbox read and write it; the toggle follows any write
   (`SSettings::changed`). The live monitor asks it on every plan build and in
   `planSignature()`, so a write from anywhere -- either control, `set-option`,
   a vault delivery -- republishes the plan within one demand tick.
2. **ON: D = 0. No plugin is bypassed**, the backing is read on time and the
   monitored input plays late by its chain, as before PDC.
3. **THE ALIGNMENT STAYS (D14).** Each live track shorter than its parent's
   latest live child is delayed by the difference in the pump
   (`twLivePlan::DelayLine`, allocated by `finalize()`, run in place by the
   pump after the track's fader and map), with constrain on or off. A latent
   insert also has a line for its BYPASS copy (D13): the processor's bypass
   copies undelayed, so the pump feeds the line every block and outputs its
   delayed copy while the slot is bypassed.
4. **A DELAY LINE IS STATEFUL ACROSS PLANS.** A plan is rebuilt for a fader
   move as readily as for an arm, so the pump hands each line's history to the
   new plan's line with the same (track key, slot) at adoption
   (`carryDelayLine`), and sizes the new one from the old (`finalize(previous)`)
   so a tap that moved is crossfaded from the old tap (`fadeFrames`, the RT's
   2.5 ms). A line with no history (a delay inserted into a running stream)
   fades out of the undelayed stream, is silent for the delay, then fades in:
   a hole, never a click. A frozen input whose read offset moved is read at
   both offsets for the crossfade.
   AMENDED BY QBX-493 (2026-12-28; the author's `live-alignment-history-
   always-running`): THE HISTORY IS ALWAYS RUNNING. Every keyed,
   non-positional live track has its alignment line in every plan, at delay
   0 too and as the plan's output too (a lone top-level member is the output;
   the next plan's sum makes it a child), sized to hold the newest
   `twLivePlan::alignHistoryFrames()` - the 4 s pre-roll cap at the plan's
   rate - plus a block, allocated by `finalize()` on the main thread and
   carried at adoption like any line (only the frames it really holds are
   copied). A line at delay 0 passes its block through unchanged. So a delay
   that GROWS while playing - 0 -> N at a first latent arm, N -> M by more
   than a block, an arriving root's line at a join's hand-back (carried from
   the job's plan, where the worker wrote it) - reads real history at once
   and crossfades from the old tap (the undelayed signal at 0), repeating
   the difference once (the author's `live-alignment-growth-may-repeat-once`:
   accepted). The hole above is left only for a track with no history to
   carry - an arrival, which fades in anyway - and for a growth past the
   4 s history (the part never held). Measured on main e866623b: Stay silent
   4681 frames at a 0 -> 4800 grow and 3657 at 4800 -> 9600
   (`live_arrival_lag_grow`, `live_arrival_second_arm`). The pump counts the
   grows of an alignment line of a track live before (`alignGrows`) and the
   ones that reached past its history (`alignHoles`), in `describe()` and
   `assert-frozen-lane`.
   A LINE'S RING HAS EXACTLY ONE OWNER, AND THE PUMP MOVES IT (QBX-493, the
   cost fix). Every line (alignment and D13 bypass) owns its ring
   (`DelayLine::ring`, a `twLiveRingPool::Ring`); no plan-wide arena.
   `finalize()` takes rings from the pool on the main thread - reused, never
   zero-filled, because a line never reads a frame it was not written
   (`runDelayLine` reads `d` back only while `d <= history + i`; the bypass
   history reader the same against `timeline`). At adoption the pump MOVES
   each of its lines' rings into the new plan's line of the same (key, slot),
   capacity and width (`carryDelayLine(..., CarryMode::Swap)`, O(1): the old
   line takes the fresh ring and holds nothing, history 0); a different
   capacity or width falls back to copying the frames held. A line the join
   or tail worker owns (a join-held or masked track) is never moved; a job's
   line is moved at the hand-back only once the worker has let go
   (`twLiveJoin::idle()`) and no tail holds the job, else copied; a tail
   copies. AMENDED BY QBX-511 (2026-12-28): WHOSE LINE IT IS, IS JUDGED ON
   THE SOURCE. A line is the worker's by the plan it is carried FROM - a job
   track's line in the job's plan (until the hand-back), a masked track's
   line in the plan the tail was handed - not by the new plan's masks
   (`LiveGraphPump::workerOwnsLine`). The new plan alone cannot tell: a plan
   that hands an arriving track's part of a Complete job to a still-Pending
   tail (the arrival disarmed before its hand-back) neither join-holds nor
   masks-off that track at adoption, yet the plan it replaces is the job's
   and the tail carries from the job's line again at its join hand-over.
   Moved there, that line held nothing by then: the track was cut hard to
   silence for its delay + 1 frames, then faded in (the sweep's
   `arriving.complete.disarm`, moved by #596). Such a line is copied. Gate:
   `playback_test` "QBX-511 (NC)" and the sweep cell.
   The plan an adoption replaces - and a join's or tail's plan let
   go - is RETIRED, not dropped (`LiveGraphPump::retirePlan`, a fixed queue
   of 64; a full one drops it on the pump, counted in `retireOverflows()`),
   and freed on the main thread (`drainRetired()`, at every `publishPlan()`
   and every 40 ms demand tick), its rings back to the pool (kept up to 96
   MB, the rest freed). So the pump's adoption copies, allocates and frees
   nothing for the lines. Measured (48 kHz stereo, full 4 s histories,
   probe on this branch): carry over all lines 0.002 ms at 16 tracks, 0.003
   ms at 32 (was 4.4 and 7.7 ms copying, plus 1.5 - 5.9 ms freeing the old
   plan on the pump); `finalize()` at most 0.25 ms at 16 tracks and 0.47 at
   32 (was 10.9 and 21.7 ms zero-filling). Memory: 4 s x channels x 4 bytes
   per keyed live track and plan (1.5 MB stereo), plus what the pool keeps.
   Gates: `playback_test` "QBX-493" (the swap path over rings filled with
   NaN plays the copy path's output exactly, copies nothing, leaves the old
   line empty) and "QBX-460" (the arm's adoption with the pump the old
   plan's last owner: no frame copied, two rings moved, no plan destroyed
   and no ring freed or pooled, one retired, freed by the drain; (R) an
   adoption inside a join moves the pump's line's ring and not the
   worker's).
   The D13 bypass line keeps delay + block (moved the same way). Gates:
   `playback_test` "QBX-493" (0 -> 4800 -> 9600 through finalized plans, a
   plan adopted with no block between, exact crossfade, no silent run, no
   second difference > 0.01; past 4 s a counted hole),
   `live_arrival_lag_grow`, `live_arrival_second_arm` (Stay bounded at one
   block, alignHoles 0), `live_arrival_top_second_arm` (a top-level latent
   arm during a join: Stay grows twice, the arriving root Fold at the
   hand-back, alignHoles 0).
5. **AUTOMATION FOLLOWS THE LIVE MATERIAL, WITH CONSTRAIN ON OR OFF**
   (QBX-426, proposal 60 D10). The pump hands each slot the live path in
   front of it as `render(..., automationLag)` and evaluates the fader
   Envelope (volume, mute, pan, the mute ramp's anchor) at pos minus the
   track's live path (`twLiveTrackPlan::insertLin`, `faderLin`, computed in
   `computeLatency()` from the same reads as the delay lines), as the frozen
   graph does at P - Lin. Constrain moves the BACKING and nothing in the live
   lane's processing, so the lags do not depend on it: a step written at T
   acts on the live material that entered at T and is heard with it, late by
   the chain under constrain. Under constrain a live FOLDER's frozen inputs
   are read ahead (item 2) and so are not on that position; the folder's
   curves follow its live material. A republished plan carries its lags with
   its delay lines: a moved lag jumps at adoption, with the material's own
   crossfade (item 4); a plugin's runtime latency change reaches the lags
   behind it at the republish (M8). Every latency 0 is today's render byte
   for byte.

Gates: `live_automation_follows` (item 5: two tracks on one input, dry and
behind a 4800 insert, with a plugin gain step and a fader step: the channels
equal around both steps and the step's onset difference 0, as in the frozen
render of the same chain; with the latent insert bypassed; with constrain on),
`playback_test` "QBX-426" (the live chain equals the frozen chain sample for
sample, and constrain keeps the lags), `live_lanes_aligned` (two armed tracks on one input through 2400 and
7200: the onset difference 0 with constrain off, with the 2400 insert
bypassed, and with constrain on; two instrument tracks on one live note, one
through 4800: 0 with constrain off and on; the plan's backingDelay, liveLatency
and per-track align), `live_backing_delay` (the transport toggle and
`set-option` both reach the plan), `playback_test` "proposal 60 M10" (exact
delays across blocks, a carried history, a moved tap's crossfade, a new line's
fade), `check_pref_groups` (the key in the Recording group).
**NOT GATED:** the Options checkbox (a hand check: the dialog writes the key,
the transport toggle follows); a bypass TOGGLED while monitoring (the case
bypasses before the arm; the line is fed either way); the hole a new delay
line leaves when a second, latent track is armed beside a monitored one.
Item 5 (QBX-426): a lag that MOVES while playing for an EFFECT's lanes or a
fader (a republish with a changed live path; the code takes the new plan's
lags at adoption, nothing gates the instant -- for a folder INSTRUMENT it is
gated since QBX-430, below); a live folder's curves under constrain; the pan
and mute lanes in the live lane (the same applyGain call as the volume lane,
gated only for volume).
Since QBX-430 a live FOLDER INSTRUMENT over a latent live child (its note
feed and context shifted since QBX-425, plugins CONTRACT D10 item) is gated:
`live_folder_instrument_lag` (the hits on the frozen render's frames with
constrain off, on the live material - Lin later than the on-time backing -
with constrain on, the lag moving under held notes with one voice each, a
live track's own instrument at lag 0) and `playback_test` "QBX-430" (sample
for sample against the frozen chain and the cold render at each lag across
the flips). What is heard at such a flip is recorded there: the instrument's
material repeats or skips Lin frames with a hard cut. Arming or disarming
a child of an ALREADY-LIVE folder while playing used to drop whole 1024-frame
blocks of the live lane (every channel exactly 0) at the flip (QBX-436); fixed
in the ring's arm protocol (inv. 97 item 3) and gated by
`live_folder_child_flip` and the continuity windows of
`live_folder_instrument_lag` (D).

## inv. 99 — the DEFAULT MONITORING is LIVE: changing `recording/defaultMonitorMode` re-derives the live lane of every track whose monitor mode is Default at once - armed, stopped or playing, with no re-arm - and a track set by hand is not touched (QBX-141)

The author's decisions (2026-12-12, thinktank convention
`monitor-mode-default-follows-option`): a track's monitor mode gained a fourth
state, Default (track inv. 50), which follows a per-user option on the Options
-> Recording page, in the Recording roaming group (inv. 81), default `auto` so
nothing audible changed until the user sets it; and changing the option
changes every Default track at once, "the way existing live-path
re-derivation works".

**Amended by QBX-431 (2026-12-14, inv. 100).** The Auto a Default track
resolves to is the tape machine for an AUDIO input only. A MIDI input on
Auto -- explicit or resolved from this option -- is live in every state,
so for a MIDI lane the option moves it only between "live" (Auto, On) and
"out" (Off). The option's shipped default stays `auto`. Every item below
holds as written; what changed is the answer `monitorEffective()` gives for
Auto, not who asks it or when.

1. **ONE READER.** `SLiveMonitor::defaultMonitorMode()` turns the stored
   string into an `STrack::MonitorMode` (Auto, On or Off, never Default; an
   unrecognised value is Auto). Nothing else parses the key: the live closure,
   the track head's speaker and Monitor menu, and the testkit
   (`assert-system-lane monitorResolved=`) all ask it, so two of them cannot
   disagree about what the INI or the vault says. `app/objects/track` may not
   read settings, so the option reaches the model as a PARAMETER:
   `STrack::resolvedMonitorMode( userDefault )` and
   `monitorEffective( playing, recording, userDefault )`, the latter with no
   default argument.
2. **THE CLOSURE ASKS THE RESOLVED MODE.** `computeLiveClosure()` reads the
   option once per computation and hands it to `sliveplan::computeClosure()`
   for the master and every arrangement root; both terms of the live set -
   `{armed && monitorEffective}` and, under `mixer/monitorArming=any`,
   `{mode == on}` - ask the RESOLVED mode, so a Default track is in or out of
   the set exactly as the explicit mode it resolves to would be. A skip reason
   names the resolved mode and, for a Default track, says the Options default
   is why ("its monitor is Off (the default monitoring in Options)"), placed
   right after the mode's name so the explicit wording's prefix still reads.
3. **THE TRIGGER IS THE KEY, NOT AN EDIT.** The option changes no track and
   runs no action, so inv. 94's `onModelChanged()` never sees it, and
   `planSignature()` cannot either. SApplication's one `SSettings::changed`
   handler - the one that already serves `mixer/soloScope` and
   `mixer/monitorArming` - raises `liveLanesChanged()` for the key: `refresh()`
   recomputes the closure with the new option and rewires only on a
   difference (the whole arm/disarm protocol, as an arm verb's), and
   `liveLanesMayHaveChanged()` follows it. Every route that writes the key
   arrives there: the Options dialog's OK/Apply (which writes the key only
   when its control changed, servicesui inv. 15), `set-option`, and a vault
   bound or re-synced mid-session (inv. 81 item 8 emits every roaming key
   whose answer moved).
4. **THE HEAD FOLLOWS TOO.** The speaker's glyph shows what a Default lane
   resolves to (timeline inv. 70), which no `trackInputChanged` announces, so
   the head also listens to `SApplication::liveLanesMayHaveChanged()` - an
   outliving sender, cut with the track (QBX-300) - and its lit face follows
   `monitoredInputsChanged()` as before.

Gates: `monitor_default_live.qxa` (real time, RUN_SERIAL: an armed Default
instrument lane goes live and out with the option while PLAYING and while
stopped, no re-arm; a lane set to Auto by hand ignores it; set back to
Default it follows at once, undo and redo included; under
`mixer/monitorArming=any` an UNARMED Default lane is live when the option says
On; the head's lit face, `monRes=` and skip reason throughout) and
`monitor_default_option.qxa` (the resolved mode and the arranger head's
`monRes=` following the option for Default lanes and not for explicit Auto,
On or Off; the Options -> Recording control's OK writing the key the lanes
then follow). Every key write in the live case, and the first two in the
option case, is `set-option deferred="1"`: a plain `set-option` is an applied
action, so the chokepoint's `arrangementChanged()` re-derived the lane through
inv. 94 and MASKED a missing trigger (measured: arm 1 below passed the live
case on plain writes). SABOTAGE, each arm built and seven cases run (the two
above, `monitor_default_load`, `track_head_monitor_speaker`,
`track_head_monitor_lit`, `master_refuses_arm_and_structure`,
`live_skip_reasons`): **1** (no `liveLanesChanged()` for the key) fails the
live case at section B and the option case's heads; **2** (the closure
resolves Default as Auto) and **15** (the one reader always answers Auto) fail
the live case at B; **3** (the `any` term reads the mode as set) fails live
F; **4** (the skip reason without its Options suffix) fails live A;
**11** (the head not listening to `liveLanesMayHaveChanged`) and **18** (the
speaker not told the resolved mode) fail the option case's `monRes=`.
**NOT GATED:** the vault route (a roaming `recording.json` changed by a sync
tool mid-session reaches the same `SSettings::changed` emission inv. 81 item 8
gates for its own keys, but no case binds a vault and moves this key); the
option changed DURING A TAKE (the same refresh() runs, but no case records
while it moves the key); a real audio-input lane CHANGED BY THE OPTION
(no case moves the key with an audio lane armed; `live_midi_on_top` C gates
an audio-input Default lane's tape machine itself, since QBX-431).

## inv. 100 — an armed track with a MIDI INPUT is live under Auto in EVERY state, its live notes ON TOP of its sequenced ones; the tape machine is the AUDIO input's (QBX-431)

The author's decision of 2026-12-14 (thinktank conventions
`auto-monitor-midi-input-always-live`, `monitor-off-silences-midi-live-input`,
`live-midi-track-latency-delays-backing`,
`live-and-sequenced-same-key-independent`), reversing design D9's tape
machine for MIDI. The author compared Cubase, Logic, Pro Tools, Live and
Studio One: every one keeps an armed MIDI or instrument track live and applies
auto monitoring to audio only.

1. **THE RULE IS IN `STrack::monitorEffective()`, AND ONLY THERE.** Under
   Auto (explicit, or a Default track resolving to Auto through inv. 99's one
   reader) a track whose input is MIDI answers true whatever the transport
   does; an audio input keeps `recording || !playing`. On is always true and
   Off always false, for every input. `sliveplan::computeClosure()` asks it
   for the live set, so the closure, the skip reason (`skipReasonFor`'s Auto
   wording is reached by an audio input alone), the speaker's lit face
   (timeline inv. 70, which reads the published closure) and the arm tooltip
   all follow with nothing of their own.
2. **"MIDI INPUT" MEANS THE INPUT SPEC, NOT AN INSTRUMENT.** The test is
   `STrack::hasMidiTrackInput()` -- a `midi:` or `keyboard` track input, the
   one spelling `sliveplan::isMidiInput` reads -- never the presence of an
   instrument in slot 0: an instrument track fed by an AUDIO input is an audio
   monitor and keeps the tape machine, and an armed MIDI child whose notes a
   folder instrument sounds is a MIDI input too.
3. **ON TOP, NOT INSTEAD, AND NOT TWICE.** Live, the lane's slot-0 instrument
   is live-owned and merges the two feeds (proposal 21 design D2,
   `twPluginSlotProcessor`): the sequenced feed while the transport plays (it
   is masked while stopped, as before), the live source always, the live note
   ids namespaced to `kLiveNoteIdSource`. The lane leaves the frozen sum (its
   plug nulled, design D3), so its sequenced notes are rendered once, by the
   pump. A live note and a sequenced note on the SAME key are two voices and
   each ends on its OWN note-off (the note-off carries its source's note id);
   this already held under On on main and is now gated under Default.
4. **NO SPECIAL CASE FOR LATENCY.** A live MIDI lane through a latent chain
   delays the backing by D like any live lane (inv. 97), during plain
   playback now as well; constrain (inv. 98) is the escape hatch.
5. **THE OPTION'S DEFAULT STAYS `auto`** (inv. 99). The menu row keeps its
   label "Auto (tape machine)" (a `click-monitor-speaker item=` and the
   Options combo spell it); its tooltip, and the Options control's, state
   both rules.

Gates: `live_midi_on_top.qxa` (RUN_SERIAL, CAPTURE_SPEED=1, the file audio
input backend): A, a MIDI lane on Default armed while PLAYING is live (meter
and arranger head), the clip's onset at 1.0 s, its sequenced note at one
note's level (not doubled), a live note on another key on top of it at the
two-note level and the sequenced note going on alone after the live note-off,
the live note's onset against the audio block log (live_instrument_play's
12288-frame bound), and both same-key halves: the live note still held at the
live velocity after the sequenced note-off, the sequenced note still sounding
at the sequenced velocity after the live note-off; B, Off: out stopped and
playing, the clip alone and silence where only live notes are down; C, an
AUDIO-input lane on Default holding an instrument keeps the tape machine
(live stopped, out on Play with the Auto reason, live at Stop). Flipped to the
rule: `monitor_default_live` A, D, E (D now tells a hand-set Auto from
Default by the option Off, which takes a Default MIDI lane out and leaves a
hand-set Auto one live), `live_skip_reasons` E (Auto while playing is no reason for a MIDI lane; the
no-repeat half moved to Off), `track_head_monitor_lit` B (lit on Play);
`track_head_monitor_speaker` reads the new tooltip.

SABOTAGE (each arm rebuilt and run against the five cases above):
**1** (the old Auto rule: the MIDI test removed, so every input is the tape
machine) fails `live_midi_on_top` A (meter, head, the live onset, the
two-note window, both live-G4 windows), `monitor_default_live`,
`live_skip_reasons` and `track_head_monitor_lit`; **2** (audio treated like
MIDI: any input live under Auto) fails `live_midi_on_top` C; **3** (Off
ignored for a MIDI input) fails `live_midi_on_top` B (meter, head, both audio
windows), `monitor_default_live`, `live_skip_reasons` and
`track_head_monitor_lit`; **4** (the rejected alternative: the presence of an
instrument instead of the input spec) fails `live_midi_on_top` C, the
audio-input lane holding an instrument; **5** (the live note-off sent by key,
note id -1) fails A's sequenced A4 after the live A4's note-off; **6** (the
sequenced note-off sent by key) fails A's live G4 after the sequenced G4's
note-off. `track_head_monitor_speaker` fails none (it reads the tooltip,
which no arm touches).

**NOT GATED:** a real hardware MIDI device (the capture port and the computer
keyboard reach the same fan-out; the probes measured both alike); a MIDI lane
inside an ARRANGEMENT under Auto while playing (inv. 71's path is the same
closure, asked per root with the same `monitorEffective`); a latent instrument
delaying the backing during plain playback (inv. 97's own gates cover D for a
live lane; none arms a latent MIDI lane on Auto and plays); a MIDI take while
recording (unchanged: Auto was already live while recording).

## inv. 101 — the piano roll's KEYBOARD AUDITION holds the edited track in the live lane for the gesture and its tail, never moves D, and never records (QBX-434)

The author's decisions (2026-12-14, thinktank conventions
`piano-roll-keyboard-audition-live-hold`, `piano-roll-audition-velocity-96`,
`piano-roll-audition-channel-is-draw-channel`, and the three design points
settled on the ticket): a press on the event editor's key column sounds the
key on the instrument of the track that owns the EDITED clip (eventui
inv. 24), at velocity 96 on the editor's draw channel, through a temporary
LIVE HOLD - only a live-owned slot can take a note in real time; an unarmed
track's instrument is rendered ~1.4 s ahead in the frozen graph.

1. **ONE OWNER, `SKeyAudition`** (SApplication's, built after the live monitor
   and the MIDI-out pump, destroyed before the monitor). It keeps every key
   down per (view, pointer) - the mouse one key at a time, each touch point its
   own - finds the target under PLAYBACK routing on each press
   (`sliveplan::midiConsumerFor`: the edited track's slot-0 instrument or the
   folder it bubbles to; `sliveplan::midiOutRouteFor`: every MIDI out on that
   route, audible by the playback's own solo/mute rule, remapped to its
   `midiOutChannel` or on the draw channel for "as authored") and sends the
   MIDI outs NOW through the port's one scheduler (`SMidiOutPump::sendNow`,
   enqueue() on the main thread, the pump's own producer). With neither it
   emits `hint()` ("Nothing sounds: ..."), which the main window puts in the
   status bar; the key still lights (eventui inv. 23/24).
2. **THE HOLD IS AN ARM WITHOUT THE ARM.** A consumer with no live event
   source is held: `SLiveMonitor::setAuditionHold()` adds the EDITED track to
   `auditionHolds_` and raises `SApplication::liveLanesChanged()`, the one arm
   trigger, so refresh() runs the ordinary arm protocol (retire, live-own,
   exclusion, epoch, publish, reposition) and the disarm protocol at the end.
   No arm flag, no record state, no arm indicator (`armLit=0`, `monLit=0`), no
   undo step, no input device: `sliveplan::computeClosure()` turns each held
   track into an `SLiveClosure::Audition` {edited, consumer}, the consumer
   joins `sources` if it is not one already, and every member ONLY a hold put
   in the closure is `heldOnly` - `hearsAudioInputOf` and `needsInput()` are
   false for those, and refresh() opens no input for them. The consumer's
   source has a PRIVATE sink from `auditionPool_` as its only sink (an
   `auditionOnly` MidiLive entry: no port, no fan-out, no thru); a consumer
   that is LIVE already (armed and monitored, or a MIDI input live under Auto,
   inv. 100) gets the same private sink BESIDE its port's
   (`twLiveEventSource::setSideSink`) and no hold at all. The main thread is
   that ring's one producer, the pump its one consumer.
3. **THE TAIL.** The hold ends `tailMs` after the LAST key on that track is
   released: max(500 ms, the instrument's own `tailFrames()`), at most 4 s
   (`SKeyAudition::kMinTailMs`/`kMaxTailMs`, decided here: the hand-back resets
   the instance, so a hold ending inside a release would cut it; the test sine
   and most instruments report 0). A press inside the tail keeps the hold.
   Then the ordinary disarm, with its 250 ms tail. While held, the track's
   sequenced material plays through the live lane exactly as an armed
   track's does: the take-over is the arm path's hand-over (the frozen voice
   cut at the hand-over block and the live slot's re-attack, at full level
   within ~110 frames, as main's arm-track measured), and the hand-back is
   the disarm with inv. 97 item 3's ring protocol (QBX-436/437, PR #547: the
   disarm cut before the un-wire's bump, a tail that ends when the re-summed
   page is served; gated there by `live_handback_no_doubling`,
   `live_folder_child_flip` and `playback_test` "QBX-437"), so the track is
   neither doubled nor dropped at either end - the author's rule
   `live-handback-no-doubling-not-accepted`. Before #547 the hold's hand-back
   doubled the track for one 1024-frame block (3/3 runs, and 3/3 with a 3 s
   minimum hold, which therefore never shipped); on the merge
   `piano_roll_audition_play` passes 5/5, unchanged. What a level gate
   could not see at the hand-back (QBX-439): a jump of 0.13 - 0.16 on the
   0.157 sine at the seam, every run - not a phase step, as first read, but
   the track doubled for the ring's 120-frame fade-out under a page that
   took it back hard, the jump being the track's own sample at the seam (so
   its size was where in the cycle the seam landed, `arm-track`'s 1.0 s /
   2.5 s pair included) - and a phase step at a later page re-frozen with a
   capped pre-roll. Both are inv. 97 item 3's, fixed there ((i) the seam's
   crossfade, (j) the freeze path's run replay), and
   `piano_roll_audition_play` asserts the sustained note frame by frame
   through the hand-back. The hold's START dipped the E4 to 0 over the
   ring's 120-frame fade-in (the arm's seam: 0.088 - 0.110 on main 902da469, every
   run) until QBX-444 crossfaded it (inv. 97 item 3 (i)); the case asserts
   it frame by frame from before the press to the release.
   A hold BESIDE another live top-level track is a top-level arrival and
   departure for it (QBX-438): on #548's build the staying track lost 1024
   frames at the hold's start and ~905 at its end (3/3); inv. 97 item 3
   (g)/(h) - the flux layer and the page hold - keep it, gated by
   `live_flip_staying_member` (C).
4. **A HOLD NEVER CHANGES D** (the author's decision on design point 1). A
   `heldOnly` member is `twLiveTrackPlan::unaligned`: `computeLatency()` leaves
   it out of its parent's `linLatency`, so it raises neither D nor any other
   track's alignment, and aligns it at its parent's sum only when it is no
   later than the rest (`alignDelay = lin - livePath`, else 0: it plays late
   by its own chain, as under constrain). A plan that exists for holds alone
   (no aligned source, no metronome) keeps D at 0, what it is with no plan
   (`computeLatency( constrain, backingFixed )`, which does not report
   `constrain`). `describePlan()` APPENDS ` auditionHeld=<names|->`.
5. **IT NEVER RECORDS** (the author's decision on design point 2). The
   private sink never passes a port's fan-out, which is what the MIDI
   recorder reads (`SMidiInputHub::recorderSink`), so an audition works while
   the transport records, on any track - the one being recorded into
   included - and no auditioned note lands in a take.
6. **EVERY EXIT RELEASES.** The view's exits are eventui inv. 24's. Here: a
   track that leaves every root (checked on every `arrangementChanged`) drops
   its keys and its hold at once; a document boundary (a project switch, or
   `arrangementsCleared` for a load into the project) forgets every key - the
   MIDI outs still get their note-offs - and every hold WITHOUT a rebuild
   (`dropAuditionHold`), since the load's own rebuild hands the old tracks
   back; `forgetLiveState()` clears the set too.

Gates: `piano_roll_audition` (RUN_SERIAL, CAPTURE_SPEED=1: stopped - the hold
on press, `auditionHeld=Keys`, D 0, no arm or monitor light, velocity 96 at the
closed form 0.534498 after the press and silence after the release, the hold
and the plan gone after the tail; a glissando and a three-finger chord on the
instrument's own held-note table; MIDI out on channel 2 at 96 with no hold,
and an instrument plus an "as authored" MIDI out on the draw channel; no
target (the hint, the key still lit, no plan) and a child sounding on its
folder's instrument; focus-out, a clip switch, the editor closing, the track
removed and the project closed, each while held; an armed MIDI track taking
the note with no hold; D 0 for a hold alone and D 2400 kept beside an armed
2400 chain while a 46976 track is held, the armed track also selected),
`piano_roll_audition_record` (a take with a computer-keyboard note, an
audition on the track recorded into and a hold of another track: the take
holds ONE note), `piano_roll_audition_play` (while playing: the clip's own
note at one note's level in every 8000-frame window after the release,
through the hand-back, and the two notes together while held; and, QBX-439,
the note as ONE sine frame by frame from after the release to its end -
3 of 3 runs failed on main be52a6ce at the seam, 0.15 - 0.16).
SABOTAGE (each arm built from its own saved bytes and run against
`piano_roll_audition` and `piano_roll_audition_record`): **1** no release on a
clip switch fails the first (key 62 still lit); **2** the hold never ends fails
both (`hold=Keys` / `hold=Other` after the tail); **3** the audition sent to
the ARM target fails both (`consumer=Armed`, `consumer=Rec`); **4** the hold
counted in its parent's lin fails the first at G2 (`backingDelay=46976`);
**5** the rejected design, the computer keyboard's port, fails the record case
(the recorded track's live source holds two notes); **6** no release on
focus-out fails the first; **7** the MIDI out ignoring `midiOutChannel` fails
the first (`out=capture:0`); **8** no re-check when a track leaves fails the
first (the removed track's key still held). The record case passes arms 1,
4, 6, 7 and 8, which it does not exercise.
**NOT GATED:** the dip at the hold's start (the arm's, QBX-444), the
QTouchEvent unpacking (the seam hands a touch point to its
handler), the editor-kind switch (one kind is registered), the dock's
`visibilityChanged` connection (the seam calls its handler), the status-bar
text on screen, an instrument with a real `tailFrames()` (the test sine
reports 0), the hand-back while stopped against a sustained note (stopped,
the sequenced feed is masked), a hold inside an ARRANGEMENT root (the same
closure, asked per root), Windows and macOS. Hand checks: a mouse glissando,
a touch chord on a touchscreen, an audition while playing on a latent chain.

## inv. 102 — a flip that moves a live processor's mapping CHASES IT WHEN THE PLAN IS ADOPTED, and a chase still too slow for that is a COUNTED, BOUNDED miss, never an unexplained hole (QBX-443)

The author's decision (2026-12-18, thinktank convention
`live-flip-chase-early-missed-block-is-a-bound`): where a flip changes a live
processor's mapping (a folder instrument's lag, when the flip moves D) the
re-chase is unavoidable; it is rendered as soon as the new plan is adopted,
not when the clock is one block away, and a block still missed beyond that
under overload is an accepted limit - counted, reported and gated as a bound,
never hidden and never a loosened silence check without a counter.

1. **THE PLAN AND ITS KEPT REPOSITION REACH THE PUMP TOGETHER.** An arm, a
   top-level arrival and the end of a disarm tail publish with
   `publishPlan(..., keptReposition = true)`, which hands the pump
   `setPlan(plan, true)`: the request is stored before the plan's generation
   moves, so the pump call that adopts the plan makes the kept reposition
   (playback inv. 17) in that same call. Two separate calls (as before) left a
   window in which a block was rendered under the new plan first, and that
   block met the moved lag by the processor's own continuity rule - at the
   block.
2. **THE CHASE IS MADE AT ADOPTION.** The kept reposition calls
   `twPluginSlotProcessor::chaseLive()` for every processor whose mapping
   changed (playback inv. 17 and plugins inv. 45a as amended by QBX-443): the
   reset, chase, pre-roll and live `requestChase()` the block would have made,
   at the block's material position, a lead plus up to a block ahead of the
   clock; the block itself then renders only its frames, bit-identically.
3. **WHAT IS LEFT IS COUNTED AND REPORTED.** `LiveGraphPump::chaseMisses()` /
   `chaseMissFrames()` (and `earlyChases()`): a kept-reposition chase whose
   first block reached the ring after the RT had played past the chased
   position is one miss, with the frames the RT went without. Reported in
   `SLiveMonitor::describe()` (APPENDED: ` earlyChases= chaseMisses=
   chaseMissFrames=`) and `assert-frozen-lane` (`minEarlyChases`,
   `minChaseMisses`/`maxChaseMisses`, `maxChaseMissFrames`), and logged as a
   WARNING (`[live] CHASE MISS`).
4. **A HOLE IS ACCEPTED ONLY AS THAT COUNT.** `assert-audio-continuity
   chaseMissGaps="1"` tolerates a silent run longer than `maxGapFrames` only
   while there are no more such runs than counted misses and no more silence
   than the counted frames (plus `maxGapFrames` a run); any other run fails as
   it always did. The flip cases bound the counter itself.

MEASURED (L1 regime: a concurrent `ctest -j6` plus 10 CPU spinners on 12
cores, the regime QBX-443's report used): `live_folder_child_flip`, 35 runs a binary: main 4c888ad8 (QBX-449
merged, so the staying tracks are no longer re-chased) holed 4 runs - every
time 1024 frames at 434176, the second disarm's first block, the ring
`starved:1 dropped:1`; with the early chase 1 run had a hole, a counted miss
of 3072 frames at 434176 whose silent run was exactly that account
(`3072@434176`), and no other run missed. `live_flip_staying_folder` held no
chase hole on either binary (0 of 35 since QBX-449); its one ~1026-frame run
on the DEPARTING Fold's channel at a disarm, 1 of 35 on BOTH binaries with
`earlyChases=0`, is inv. 97 item 3 LIMITS (2), QBX-440's.

Gates: `playback_test` "QBX-443: a kept reposition chases early; a late chase
is counted" (deterministic: the chase's duration is stamped onto the engine
clock from the processor's chase hook - 1536 frames misses nothing early and
one block at the block, 2560 is one counted miss of 512 frames and no second
chase, and `chaseLive()` then the block is bit-identical to the block's own
chase); `live_flip_chase_miss` (`inject-slow-chase` makes the arm's first
chase sleep 100 ms: one counted miss, and the silent run on Back's channel is
exactly that account); `live_folder_child_flip` (the continuity window under `chaseMissGaps`, `minEarlyChases="6"` - Fold at
all four flips, Late's sine at both arms - and at most ONE miss of at most
`kLiveCatchUpMaxFrames` plus a block, 5120 frames, a run: beyond that the pump
falls behind and repositions, QBX-453).
SABOTAGE (each arm from its own saved bytes, rebuilt, restored and rebuilt):
**1** the chase left to the block (`applyReposition()` forgetting instead of
`chaseLive()`, i.e. main's behaviour) fails `playback_test` (A) - at a chase
of 1536 frames ONE miss of 1024 (`early=0 misses=1 missFrames=1024`) where
the early chase has none - and (B) (a miss of 1536 instead of 512), and fails
`live_flip_chase_miss` and `live_folder_child_flip` (`earlyChases 0 below
2` / `below 6`); **2** the miss not counted (`settleChaseAccount()` without
its two increments) fails `playback_test` (B) and `live_flip_chase_miss`
twice - `chaseMisses 0 below 1`, and the continuity window's `silent runs the
pump did NOT count as chase misses - runs over 64: 1 [3072@218112]` -
while `live_folder_child_flip` passes it (no miss on a quiet box: its bound
is a load claim, the forced case is the count's gate).
**NOT GATED / LIMITS:** a chase so slow that the pump falls behind by more
than `kLiveCatchUpMaxFrames` repositions every processor and chases again in
the block (QBX-453; counted here as one miss for as long as it lasts); the RT
reaching a block's start in the microseconds between the pump's clock read
and its commit is not counted (the entry is then an instant late); an
EFFECT is not chased early (a forgotten effect's reset costs nothing worth
moving); a plain reposition (start, seek, wrap) renders its block at the
clock's next frame, so there is no earlier moment to chase it; Windows and
macOS.
(Correction 2026-12-18: the first of those LIMITS is solved - AMENDED BY
QBX-453 below.)

AMENDED BY QBX-453 (2026-12-18): **A CHASE THAT MAKES THE PUMP LATE PAST A
CATCH-UP IS NOT CHASED AGAIN.** The pump's catch-up bound counts from where
its own chase or catch-up ended (playback inv. 17 and plugins inv. 45a as
amended by QBX-453): the lateness that work cost is one EXCUSED catch-up of
the whole gap, every processor caught up through `catchUpLive()`, and only
lateness after it is held to `kLiveCatchUpMaxFrames`. An arm on a heavy
instrument therefore sounds after its one chase and a catch-up, the staying
members keep their runs, and the RT's loss is the one counted chase miss of
item 3. Reported in `SLiveMonitor::describe()` (APPENDED: `
excusedCatchUps=`) and `assert-frozen-lane` (APPENDED: `excusedCatchUps=`
`pumpRepositions=`, bounded by `minExcusedCatchUps` / `maxPumpRepositions`).
Gate: `live_heavy_arm_chase` - Stay (test sine, hard left) armed and
playing, then Heavy (test sine, hard right) armed at 4.5 s over its held
note with `inject-slow-chase ms="250" count="40"`, every live chase as slow as
a heavy instrument's 4 s pre-roll: `assert-frozen-lane minExcusedCatchUps="1"
maxChaseMisses="1" maxPumpRepositions="5"`, Heavy's channel without a hole
from 0.75 s after its arm, and Stay's under `chaseMissGaps`. MEASURED (quiet
box, 3 runs alike): one excused catch-up of 10240 frames, one chase miss of
10240, `pumpRepositions=3`. Main 586653e6 (the pump and slot sources at
main's bytes) fails all three assertions; with the excuse sabotaged the pump
had repositioned 9 times by the stop, one every 500 ms (Stay and Heavy each
chased again, 250 ms apiece), `excusedCatchUps=0`, and both continuity
windows failed.
SABOTAGE (each arm from its own saved bytes, rebuilt, restored with `cmp`,
rebuilt): **S1** no excuse (main's decision) fails `playback_test` QBX-453
(1)-(3) (20x arm: 16 repositions, Heavy reset 16 times and Stay 15, never
heard; 27x first arm: 21 repositions; 4x: 4) and `live_heavy_arm_chase`
(`excusedCatchUps 0 below 1`, both continuity windows); **S2** the excuse
without `catchUpLive()` fails (1)-(3) - the pump catches up but every slot's
own 4096 bound re-chases (20x: 15 excused catch-ups, Heavy reset 16 times,
never heard) - and `live_heavy_arm_chase` (an excused catch-up of 24576
frames every 500 ms, both continuity windows); **S3** the excuse not renewed
by a catch-up's block fails (3) alone (4x: 4 repositions, never heard);
**S4** the bound dropped (every lateness excused) fails (1)'s genuine
lateness (`forceLateForTest(8192)`: 0 repositions where 1 is due); **S5** the
4 s cap removed fails (4) (0.8x: catch-ups of 493568 frames, one
reposition). S3 - S5 pass `live_heavy_arm_chase`, whose sine is light: they
are `playback_test`'s claims.
NOT GATED / LIMITS: the chase is still synchronous on the pump thread, so the
whole live lane (staying tracks and live input included) goes without for
its duration - the counted miss; a requested reposition arriving while the
pump is still behind past the bound (a second arm inside the chase) is not
kept and forgets every processor, as before; Windows and macOS.
(Correction 2026-12-21: the first of those LIMITS is solved for an ARRIVING
track - AMENDED BY QBX-460 below.)

AMENDED BY QBX-460 (2026-12-21): **ANOTHER TRACK'S HEAVY ARM DOES NOT
INTERRUPT THE LANE.** An arrival on a kept run while playing is chased on the
pump's JOIN WORKER (playback inv. 29): its reset, chase and pre-roll are
rendered there into a buffer while the pump renders the staying tracks and
the live input on every block, and the pump takes the processor back at the
worker's frontier (the arriving track faded in when it is first heard after
its arm). Reported in `assert-frozen-lane` (APPENDED: `joins=`
`joinHandBacks=` `joinLate=` `joinCancels=`, bounded by `minJoins` /
`maxJoinLate`; `SLiveMonitor::pumpJoins()` and siblings). Gate:
`live_heavy_arm_chase` as amended - `assert-frozen-lane minJoins="1"
maxJoinLate="0" maxChaseMisses="0" maxPumpRepositions="5"`, Heavy's channel
without a hole from 0.75 s after its arm, and Stay's channel continuous with
NO chase-miss allowance. MEASURED: (quiet box) one join, handed to the worker at 218112, Heavy heard
at 231424 (13312 frames after its arm, behind the 250 ms chase, fading in),
handed back on time at 234496; `chaseMisses=0 excusedCatchUps=0
pumpRepositions=3 joins=1 joinHandBacks=1 joinLate=0`; Stay's longest gap
1 frame. With the join sabotaged off (main's path) the case fails three
ways: `chaseMisses 1 above 0`, `joins 0 below 1`, and Stay's continuity
window (`longest silent run 11264 frames at 218112`).
NOT GATED / LIMITS: a staying track whose mapping moved (a RE-CHASE) is still
chased on the pump; a first arm on a fresh pump (no kept run), an arrival
while a join is in flight and an arriving track with an audio input stay on
the pump's path; Windows and macOS.
(Correction 2026-12-22: the RE-CHASE is no longer the pump's - AMENDED BY
QBX-482 below.)
(Correction 2026-12-30, QBX-501, plan 61 M3: nor is an arrival while a join
is in flight - it JOINS the running job as a member of its own, playback
inv. 29's A SECOND ARRIVAL; gated by `live_arrival_top_second_arm`, a second
slow chase inside the job: `joinHandIns>=1 joinMaxClaimLagSteps<=1
chaseMisses=0`.)

AMENDED BY QBX-482 (2026-12-22): **A STAYING TRACK'S RE-CHASE DOES NOT
INTERRUPT THE LANE EITHER.** A staying live generator whose lag moved on a
kept run (a folder instrument when another member's latent arm moves D) is
re-chased on the pump's join worker (playback inv. 33): the pump renders its
track and the rest of the lane on every block and substitutes the worker's
buffered block at that insert, so only that instrument waits - faded out at
the republish, faded in when the worker has caught it up. Reported in
`assert-frozen-lane` (APPENDED: `rechases=` `rechaseFadeOuts=`
`rechaseFadeIns=` `rechaseGapFrames=`, bounded by `minRechases` /
`maxRechaseGapFrames`; `SLiveMonitor::pumpRechases()` and siblings). Gates:
`live_heavy_rechase` (new), and `live_flip_chase_miss` and
`live_folder_child_flip` as amended: the chase miss QBX-443 counted there is
gone, and Back's channel is continuous with NO chase-miss allowance.
MEASURED (main e123e03b -> the fix, 15 runs each, 10 of them under ten CPU
spinners): `live_heavy_rechase` two counted chase misses (32768 - 33792
frames) and Back dark 22528 at the arm -> no miss, Back's longest gap 1
frame, Fold's sine alone missing 23434 - 24458 frames at the arm (faded:
largest step 0.045, the sine's own slope); `live_flip_chase_miss` one miss
of 3072, Back dark 3072 -> no miss, Back's longest gap 1. With the re-chase
sabotaged back onto the pump the new case fails on its chase misses and on
Back's continuity window (sabotage arm S1 of playback inv. 33; Back dark
22528 at 218112, as on main).
NOT GATED / LIMITS: a re-chase while a join is in flight is still chased on
the pump; a disarm of the re-chased track while its chase runs (the tail's
hand-off is deferred until the worker lets go) is not exercised by a gate;
Windows and macOS.
(Correction 2026-12-22, QBX-486, playback inv. 35: the deferral is gated by
`playback_test` "QBX-486"; `live_disarm_mid_rechase` (new, registered
DISABLED: flaky on the open item below) disarms every lane while the
re-chase runs. `assert-frozen-lane` APPENDS
`tailDeferrals=` (`minTailDeferrals`; `SLiveMonitor::pumpTailDeferrals()`).
That case found the pump's adoption waiting for the join worker's lock -
the lane dark 37889 frames on main - now fixed; the departing track's own
material at such a disarm (Back dark 13313 frames at the tail's first
block) is NOT COVERED, an open decision recorded in playback inv. 35.)

## inv. 104 — an ARM wires its exclusion BEFORE it drains and takes the processors, the mirror of inv. 13's disarm (QBX-451)

`SLiveMonitor::refreshPlan_()`'s arriving block runs, in this order: ask the
asset captures about the arriving tracks (QBX-283) → `setLiveOwnedLane(true)`
→ the arm's PAGE HOLD (QBX-438) → `applyExclusion()` (the plugs nulled, every
member invalidated) → `retireClosureNodes()` → `setClosureOwned(true)` (which
asks the captures again, drains the holders again and only then calls
`setLiveOwned(true)`). Until QBX-451 the drain and the ownership came FIRST
and the exclusion last, the order inv. 12 recorded.

1. **WHY THE OLD ORDER LEAKED.** `retireComponentNodes()` drops the queued
   nodes of the named components, waits for running ones, and RELEASES a
   dropped node's dependents to run with that input unbound (schedule inv. 10).
   A released dependent's legacy fallback renders the retired component itself
   (schedule_test R-4, pinned by QBX-451). So a readahead root page in flight
   at the arm - the root mixer's node waiting on the arriving folder's rewire -
   ran after the drain, pulled the folder through the legacy path and reached
   the folder's insert, which the arm had just made live-owned: one render
   answered with silence and counted. Seen twice by QBX-443 under load in
   `live_folder_child_flip` (`liveOwnedRefusals 1`), each time in the same
   millisecond as the first arm, with `[SCHED] incomplete plan: a render of
   twMixer@196608 read twRewire@196608`; on main 4c888ad8 the same
   arm-instant miss showed in 4 of 30 loaded runs (missPages 4-6) without a
   refusal, the dependent having run before the ownership. And the drain
   completes the readahead's demand, so a re-demand inside the window planned
   the folder's chain afresh (the `replan` shape below, also measured on main
   as refusals outside the seam's own window).
2. **WHY THIS ORDER HOLDS.** Once the plugs are nulled a released node reads
   nothing of the member and `planPage()` skips a nulled plug (inv. 13), so
   neither a released dependent nor a demand issued after the exclusion can
   reach the chain; the drain then removes only what was planned before it,
   and the ownership comes last. It is design 21 section 5's own order ("the
   exclusion wiring precedes the drain") and the order the master lane's
   re-root has always used (`retireMasterLaneNodes` "between the re-rooting and
   the ownership"). The live event source still goes on only after the
   ownership (inv. 20).
3. **WHAT DID NOT MOVE.** The page hold is still taken before the bump; the
   asset captures are still asked before anything flips (a first ask now
   precedes the exclusion, because the exclusion's invalidate is what sets a
   capture build off); `flipEpoch` is still read after all of it; the disarm
   (inv. 13) is unchanged and was already the mirror of this.

GATE: `live_arm_inflight_freeze` - a folder Fold with tw.test.clap.gain in
slot 0, a frozen lane Back and an armed MIDI child Plain (tw.test.clap.sine),
armed while playing, twice: `set-arm-interleave mode="dependent"` (the root
page at 393216 demanded with the revalidator paused before the arm, so the
drain finds its nodes queued and releases the root's node) and
`mode="replan"` (the root page demanded right after the arm's drain); either
way the revalidator resumes right after the processors are owned and the arm
waits for the demand. `expect="fired"` is the witness (fired and completed),
`assert-render-policy liveOwnedRefusals="0"` the claim.
MEASURED: on main's order (4c888ad8's arriving block, the seam added) 3 of 3
runs fail BOTH sections, exactly 1 refusal while each forced demand ran -
the sighting's count; with this order 0 in 3 of 3, and 0 in 15 runs under a
concurrent `ctest -j6` and ten spinners (load 15-22), where
`live_folder_child_flip` also counted 0 refusals and missPages=0 in 15 of 15
(main, same regime, load 11-17: missPages 4-6 at the arm instant in 4 of 30,
0 refusals - the dependent ran before the ownership). SABOTAGE (each arm built
from its own saved bytes): **1** main's order (drain -> own -> exclude) fails
both sections 3/3; **2** drain -> exclude -> own PASSES 3/3, and that is the
invariant's exact shape rather than a hole: `acquireOwned_()` drains the
holders AGAIN right before the hand-over, so the drain that matters - the
last one before the ownership - already follows the exclusion; **3** this
order with no drain at all fails 3/3 (2 refusals in the dependent section -
the nodes planned before the exclusion run after the ownership, Fold's gain
and Plain's sine both; the replan section never reaches a drain, so its
`expect="fired"` fails): the exclusion stops new plans, the
drain removes the ones made before it, and neither alone suffices.

AMENDED BY QBX-477 (2026-12-20): a THIRD consumer neither the exclusion nor
the drain stopped - a node of another component (the root mixer) already PAST
its first render with the member's page bound. The exclusion's per-member
invalidate stales that dep, so the node's verify-at-publish retry re-rendered
it through the legacy pull on its worker, after the drain and the ownership
(live_flip_staying_latent under load, `liveOwnedRefusals 1` at Stay's first
arm, 1 of 20 runs on main). The arm order is unchanged; the drain now marks
such a dep retired and the retry keeps its page (schedule inv. 17). GATE:
`live_arm_retry_freeze` (`set-arm-interleave mode="retry"`: the root node is
held after its first render, before its verify, across the arm).
NOT GATED: the folder's idle instrument case (a child's instrument with no
events is not rendered by the pull at all - with only Plain's sine and no
insert on Fold, main's order passes the seam 3/3, which is why the case gives
Fold an insert); an arm inside an ARRANGEMENT root (the same arriving block);
an audio-input arm (the same block, no headless input backend in the case);
Windows and macOS. The natural sightings were under load and are not
reproducible on demand; the load loop below is evidence, not a gate.

## inv. 106 — the loopback measurement LISTENS ON THE INPUT THE USER CHOSE, requests that input alone, and remembers it per input device as a MACHINE fact (QBX-457)

The author's request (2026-12-18): a 16-input interface with the loopback
cable in input 9, the socket in reach, could not be measured - Options ->
Audio -> "Measure with a loopback cable..." hard-coded `inputChannel = 0` /
`inputChannelMask = 1`.

1. **THE PICKER IS BESIDE THE BUTTON** ("Loopback cable into: [Input n]
   [Measure with a loopback cable...]"), not inside the confirmation: the
   choice is visible before the press, the confirmation stays a plain
   question (now naming the input), and a re-measure after a buffer change is
   one click. It offers one entry per input of the SELECTED input device, as
   the input combo knows the count (`listDevices()`, or the probe
   `onAudioInputDeviceSelected()` runs for an ASIO entry), at most 64 (the
   channel mask's width), and input 1 alone when the count is unknown
   ("System default", a driver that would not open) - what the measurement
   always listened on. The probe is still played on every output.
2. **ONLY THE CHOSEN INPUT IS REQUESTED.** The run hands the device
   `requestChannels( 1 << n )` and the runner `inputChannel = n`; on ASIO a
   fresh driver then opens that one input (devices `asio_channels.h`: the
   stream is `n + 1` wide, bit n == input n, only opened inputs are
   converted), so a 16-input open stays cheap. `loopback_runner` is
   unchanged: it already validated `inputChannel < channels`.
   AMENDED BY QBX-462 (2026-12-19): ...but it NAMED the input by its 0-based
   index ("the input has no channel 8" for the picker's "Input 9"). Every
   runner message that names an input now names it FROM 1, as the picker
   does: "the input device has no input 9 (it opened inputs 1 to 8)", and a
   refused run "no probe found on input 9 — check the cable, that it is
   plugged into input 9, ...". The dialog shows `run.error` as it is, in the
   warning and in `describeAudioPage()`'s `why=`, so the runner is the one
   place the wording lives. Gated by `loopback_runner_test` (2b: the
   missing-input text at index 7 and at the boundary index == width, index
   width-1 still measuring, the no-cable text) and by this case's steps 2
   and 4 (`why=no probe found on input 1 ` / `input 10 `). Watched failing
   on main: all three runner checks and both case steps.
3. **REMEMBERED PER INPUT DEVICE, AS A MACHINE FACT.** Where a cable is
   plugged is this rig's physical patching, so the choice is stored as
   `audio/loopbackInputChannel/<input device id>` (the channel INDEX, 0 =
   input 1), classified `machine` in inv. 81's table, and never roams. It is
   written on OK only when the picker was changed (servicesui inv. 15),
   against the device the input combo names at OK, like the recording
   offset. A device switch re-fills the picker with THAT device's stored
   input and remembers it as shown, so the switch is not an edit; a stored
   input the device does not have (today) shows input 1 and is NOT written
   back by an untouched OK.
4. **HEADLESS, ONE DUPLEX TEST DEVICE.** The measurement refuses two devices
   (their start skew is not a latency), so the case lists the file input under
   the capture output's id (`SMARAGD_AUDIO_INPUT_DEVICE_ID=capture`, devices
   inv. 23) and selects it in both combos; the file input now lists its WAV's
   own channel count before it is opened.

Gate: `loopback_input_channel` (`set-audio-options` on the real off-screen
dialog; test_loopback16.wav: 16 inputs, silent but for the probe on input 9,
480 frames after the emit): the picker sized 16 and showing input 1; input 1
refused (`requestedMask=0x1`); input 9 found, `roundTripFrames=480`,
`requestedMask=0x100`; input 10 refused; two devices refused before anything
runs; Cancel writes nothing, OK writes index 8, a reopened page shows input 9
and finds it untouched; a stored 20 (of 16) shows input 1 and survives an
untouched OK; "System default" offers input 1 alone; inputs 2 (of 1) and 17
(of 16) refused by the seam.
SABOTAGE: each arm built from its own saved bytes, the case run on it. **A** main's `inputChannel = 0; inputChannelMask = 1` in place of the chosen input ("the chosen channel ignored") fails input 9 found, input 10 and the reopened page's find - input 1 alone still passes, as it does on main; **B** the chosen input with main's mask 0x1 fails the same three on `requestedMask`; **C** a picker of one input whatever the device has fails the picker's size and every step that picks above input 1; **D** the apply writing the picker untouched fails only the stored 20 (overwritten with 0); **E** the file input listing its placeholder 2 channels fails the same steps as C (`inputChannels=2`); **F** the picker not reading the stored input fails only the reopened page.
**NOT GATED:** the ASIO path itself (not compiled by CI; the file backend's
`requestChannels()` is a no-op, so "one input opened" is gated as the mask
HANDED to it, not as the driver's open set), a device switch re-remembering
the picker (a switch shows the new device's stored input; writing it back
would write the same value, which no case can tell from no write), the
dialog on screen and its message boxes. Hand check (author, Windows/ASIO):
patch the cable into input 9, choose Input 9, measure.

## inv. 107 — an input picked, changed or added on an ARMED track is HEARD: the live lane asks the device for every channel a track listens on before it opens it, and a channel set the device defers (ASIO, its driver held running) is landed by re-opening the lane (QBX-465)

The author's report (2026-12-19, Windows, ASIO, an audio input): new track,
arm, monitor Auto or On, play - nothing, correctly, no input is chosen; choose
an input, play - STILL nothing. Choosing the input before arming worked.

1. **THE LIVE LANE ASKS FOR THE CHANNELS A TRACK LISTENS ON, NOT ONLY THE ONES
   IT RECORDS.** `ensureInput()` hands the device the union of the track's
   recording channels (`SObject::recordingChannels_`) and the mask of its
   `audio:<device>:<mask>` (what `SLiveAudioInputSource` reads; mask 0 means
   input 1). It asked for the recording channels alone, and the two are
   written by different code: the input verb writes the mask, the head's menu
   writes the recording channels - AFTER its first `set-track-input`, which on
   an armed track has already made it live. So the device opened on input 1
   (the default recording channel) for a track listening on input 3, and the
   bare verb (no recording channels at all) did the same for good.
2. **A DEFERRED CHANNEL SET IS LANDED, NOT WAITED FOR.** On ASIO the input and
   the live output are one refcounted driver (devices inv. 31), and the input
   set changes only while it is stopped (devices inv. 32): the head's second
   verb, a channel changed while monitored, or a second armed track on another
   input asks for a wider set while the live output runs the driver, and the
   device defers it to "the next start" - which never comes while the lane
   monitors. `CaptureBridge::inputChannelsDeferred()` says so (the device's
   own `requestChannels() == 1`, asked again after the open), and
   `reconcileInputChannels_()` then re-opens BOTH ends - pump stopped, master
   closure ended, `closeLive()`, the bridge closed, the input opened with the
   whole set, `openLive()`, republished with a reposition and a chase -
   inv. 96's device re-open, for the input. The closure, its ownership and its
   exclusion stay. At once while the transport is stopped (asked at the end of
   every `refresh()` and on the demand tick); while the frozen lane holds the
   device (playing, recording, a count-in) it waits for the stop, under
   inv. 96's take-in-progress safety, and a take's bridge hold defers it to
   the stop that ends the take. ONE re-open per set: a set still deferred
   after it (another application holds the driver) is logged and left, never
   retried every 40 ms; the guard clears when a re-open lands or the device
   is let go.
3. **WHAT IS NOT A CHANGE.** A re-open happens only for a set the device
   DEFERRED - never on a backend that opens every channel (WASAPI, ALSA,
   CoreAudio, the file input by default), so this costs Linux and macOS
   nothing. The monitored signal gaps for the re-open (about one device open,
   stopped only); that is the price inv. 96 already pays for an output device
   switch while armed.
4. **`describe()` REPORTS IT**, appended: ` inMask=0x<hex> inPending=<0|1>
   inReopens=<n>` - the set asked for, whether the device deferred it, and the
   re-opens made this project.

Gate: `live_input_after_arm` (RUN_SERIAL, wall clock), on the shared-driver
emulation (`SMARAGD_AUDIO_INPUT_DEMAND_CHANNELS=1`, devices inv. 32's
amendment: the file input and the capture output share one emulated ASIO
driver) and `test_channels4.wav` (480 Hz, inputs at rms 0.5 / 0.25 / 0.125 /
0.0625, so a two-sided band names the input heard). Through the head's own
menu builder (`pick-arm-menu`, `track-head-toggle`): A the author's steps with
monitor On, input 3: not live and "NOT MONITORED: it has no input selected"
before the pick, then `inMask=0x5 inPending=0 inReopens=0`, input peak and
rms 0.125 in the capture; B the same with monitor Auto; C the bare verbs
(`arm-track`, `set-monitor-mode`, `set-track-input audio:file:4`); D input
before arm (`inMask=0x4`); E input 2 monitored, then input 4: the re-open
logged, `inMask=0xa inPending=0 inReopens=1`, rms 0.0625; F a second armed
track picking input 3 while input 2 is heard: `inMask=0x7`, one re-open,
rms 0.375 (the two inputs' sum); G the MIDI sibling.
WATCHED FAILING ON MAIN 62a9f730 (the same case and emulation, main's
shell and record bytes): input peak 0 and the band missed in A, B, C, E and
F; D and G pass, as D did by hand; every describe assertion fails (the
fields are new).
SABOTAGE (each arm built from the harness's own saved bytes, restored and
rebuilt after): **S1** item 1 reverted (the recording channels
alone) fails C's peak and band (the bare verb is never asked again, so nothing
re-opens) and the describe assertions of A, B and F, whose audio item 2 then
rescues with a re-open (`inReopens=1` where none is due); **S2** item 2's
re-open made a no-op fails E and F (peak, band, the log line, `inPending=1`);
**S3** the bridge dropping the device's deferral answer fails the same E and
F; **S5** main with the emulation OFF passes every audio assertion - the
defect was invisible to the suite until the backend deferred.
**NOT GATED:** the ASIO driver itself (not compiled on Linux, and no CI job
has ASIO hardware); the emulation is the gate's model of devices inv. 31/32,
so a driver that behaves otherwise is a hand check. The re-open while PLAYING
landing at the stop (no case plays here; inv. 96's same guard is gated by
`live_output_device_switch`). The one-retry guard (a set still deferred after
a re-open needs a second holder of the driver, which the emulation does not
model). A device CHANGE while armed on ASIO (one driver at a time; outside
this ticket). The head menu's undo (its recording channels are a direct model
write, so an undo of "Set track input" restores the input and not the
recording channels - recorded, not changed here). MIDI and keyboard inputs
are siblings, not subjects: an input picked after the arm goes through the
same `set-track-input` -> `liveLanesChanged()` re-derivation and no device
channel set is involved (section G gates the MIDI case: live, its source on
the instrument, no reason shown - green on main too).
HAND CHECKS (author, Windows, ASIO): the report's steps exactly - a new
track, arm, monitor On (and again with Auto), play the instrument into an
input other than input 1 (silence), pick that input from the arm button's
right-click menu, play: heard at once, no re-arm. Then, still armed and
monitored, pick another input: heard after a short gap. Then arm a second
track on a third input while the first is monitored: both heard.

## inv. 110 — what extending a take group's edge reveals is a PER-USER, ROAMING choice, read AT THE EDIT, default prior material (QBX-472)

1. **THE KEY.** `takes/extendReveals` (`SOpt::TakesExtendReveals`):
   `material` (default; QBX-466's rule, cut inv. 9) or `silence` (cut inv.
   10). The author's decision (convention take-lane-reveal-silence-is-per-user):
   a per-user work-style preference, not a project property and not a drag
   modifier. It is in the **Recording** roaming group, beside
   `takes/expandOnLanding`: both are about how this person works with take
   lanes, and there is no editing group to put it in (inv. 81's table carries
   the row).
2. **THE CONTROL.** Options -> Recording, "Extending a take group reveals:",
   a combo in the INI's vocabulary; OK and Apply write it only when it was
   changed (servicesui inv. 15), and a value the combo does not offer is kept
   as an extra item, never rewritten.
3. **READ AT THE EDIT, NEVER PUSHED.** `app/objects/cut` may not read
   SSettings, so `SApplication` installs a reader
   (`STakeStack::setRevealSilencePolicy`) that the take column asks at the
   press of an edge drag and at the first apply of a `resize-clip` that names
   no `reveal`; the action pins the answer. Nothing is re-derived when the key
   changes, so an existing take keeps what it shows. Anything but `silence`
   reads as the default.
4. Gate: take_reveal_silence.qxa (it owns the key, set with `restoreAtExit`).
