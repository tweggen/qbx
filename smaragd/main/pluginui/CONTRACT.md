# app/pluginui — CONTRACT

Purpose: plugin UI — browser dialog (lists the tw/plugins registry), effect
strip, parameter editor, plugin slot widget.

Public headers: app/pluginui/*.h

Depends on (engine): tw/plugins (+core/graph). App edges: model,
objects/mixer, objects/track, shell.

Invariants:
1. The browser reflects pluginRegistry().rescan() — no separate plugin list.
2. Parameter edits reach the plugin on the UI thread; the audio thread reads
   params lock-free inside the plugin. They reach it THROUGH an action (see 3),
   never by calling twPlugin::setParam() from a widget.
3. Every model mutation from this module is an ACTION, never a direct chain or
   slot poke from a dialog. Since proposal 08 M5 that is all five of them:
   `insert-plugin`, `remove-plugin`, `set-plugin-bypass`, `reorder-plugin`,
   `set-plugin-param` (objects/track). The two exceptions are deliberate and
   are not document mutations: `SPluginSlot::reloadPlugin()` (see 5) and
   opening/closing an editor window.
4. A slot's state is READ from the model, never inferred from the widget
   (proposal 08 M4 supplies it): SPluginSlot::getSlotState() is Active /
   Missing / Unsupported, getSlotMode() is the channel mapping, and
   getDescriptor() is what the project file said (getEffectiveDescriptor() is
   what the registry resolved). A Missing slot is transparent and its stored
   state chunk (getSavedState()) is untouched — a UI that "helpfully" wrote a
   fresh chunk for it would destroy the user's patch. The greyed row therefore
   shows getDescriptor()'s name, NOT the placeholder's, because the point of
   the row is to say which plugin is missing.
5. Reloading a previously-missing plugin is SPluginSlot::reloadPlugin() (UI
   thread; it reaches twPlugin::prepare()). It re-resolves the descriptor
   against the registry, re-instantiates in place — the DSP graph is not
   rebuilt — re-applies the stored state chunk, stales the pages and emits
   pluginReloaded(). Any editor showing that slot's parameters must re-read
   them on that signal. It is NOT an action: it mutates no document state (a
   re-save produces the same bytes), so there is nothing to undo.

   **The app also runs it unasked, after a scan (QBX-302, thinktank convention
   `late-plugin-reattach`).** The startup scan runs in the background next to
   the default project's load, so a plugin it has not reached yet loads as a
   Missing placeholder. `SApplication::pluginScanFinished` is answered by
   `SApplication::reattachLatePlugins()`, which walks every track of every root
   (send and master lanes included) and calls
   `SPluginSlot::reattachIfAvailable()`: `reloadPlugin()` for a slot that is
   Missing AND whose (format, uid) the registry now resolves, nothing for any
   other. The STARTUP scan does it silently; any LATER scan (the options
   dialog's re-scan) also emits `latePluginsReattached(notice)`, which the main
   window shows as a status message ("1 plugin insert became available and was
   re-attached"), counting only the inserts THAT scan re-attached. Same rule as
   the button: not an action, so the undo stack and the modified flag are left
   alone. Gate: `qxa.plugin_late_reattach`, through `simulate-plugin-scan`.
6. An edit is inaudible unless the slot is told. A cache sits in front of the
   plugin — the slot's single twPluginInsert's frozen pages (before proposal 36
   B4 there were two, because the processor also kept an all-bus page cache for
   its sibling taps) — so a parameter write must be followed by
   SPluginSlot::notifyPluginEdited(), and a bypass must go through
   SPluginSlot::setBypass(). Both then invalidate UPWARDS by emitting
   SPluginSlot::audioInvalidated(), which the owning STrack turns into
   invalidateRenderPath(). The slot cannot do that itself: an SPluginChain is
   deliberately not an SLink child of its track, so
   SObject::invalidateRenderPath()'s root-down walk never reaches a slot. That
   was a real defect — after M3, bypass and parameter edits still rendered
   byte-identical audio (proposal 08 M5 fixed it and gates it in
   plugin_bypass_and_param.qxa).
7. An editor must survive its slot dying and its slot MOVING. SPluginEffectStrip
   keys its editor windows by slot and closes one on the slot's destroyed()
   signal (remove-plugin deletes the slot), and re-points every open editor at
   the slot's new index on each rebuildUI() — reorder-plugin moves a slot without
   touching the dialog, and an editor holding the old index would aim its next
   parameter edit at a DIFFERENT plugin. A per-row signal connection whose
   context is the strip would also pile up one per rebuild; use the row's
   container widget, which dies with the rebuild.
8. The strip addresses its track by INDEX-PATH from the root mixer
   (trackPathString() -> strackpath::pathOf), never by scanning the mixer's
   direct children. Every button handler early-returns when that string is
   empty, so a wrong answer disables the ENTIRE strip silently — buttons
   enabled, clicks accepted, no action ever submitted — rather than misbehaving
   visibly. It did exactly that for any track nested in a folder, which is what
   "I cannot remove a plugin even if it is missing" turned out to be: the
   missing-ness was incidental (remove-plugin is Missing-tolerant and the Remove
   button is enabled in every state), the nesting was the bug. Because the
   failure is invisible from outside, describeSlot() reports the resolved
   `trackPath=` and `assert-plugin-strip` takes a `trackPath` attribute;
   `qxa.plugin_strip_nested_track` is the gate.

9. **A slider write during a Touch/Latch/Write pass goes to the RECORDER, not
   to `set-plugin-param`** (proposal 37 P6). `onParamSliderChanged` offers the
   value to `SApplication::automationRecorder()` first and returns if it was
   taken; the whole pass then lands as ONE `set-automation-points` when the
   control is released or the transport stops. Its release is also a PUNCH-IN
   signal — and **since proposal 33 M5 it is no longer the only one.** A native
   plugin editor raises the other: `SPluginNativeEditor::applyEdit` offers every
   value the plugin's own GUI reports to the same recorder, first, exactly as
   the slider does. (What is still unreachable is the gesture stream inside
   `process()`: `ParamGestureBegin/End` arrives on a worker thread at freeze
   time and nothing consumes it. The editor's gestures come from
   `IComponentHandler` on the MAIN thread instead, which is why they are usable
   and those are not.)

   **A native editor's phases are HINTS, not undo boundaries** (proposal 33
   §4.1, measured): Dexed brackets every single value in its own
   `beginEdit`/`performEdit`/`endEdit`, so one drag is dozens of gestures. One
   undo entry per gesture would be one per mouse step. Coalescing is by
   `(track, slot, paramId)` through `SSetPluginParamAction::mergeWith()`, and
   the poll batch is coalesced per parameter before anything is submitted
   (§4.2 — a batch can hold several moves of one knob).
   While a Read-family `param:` lane exists the slider DISPLAYS the curve at
   the position being heard (pumped from `SApplication::meterTick`), except on
   a control that is being recorded, which must show the hand and not the
   curve.

10. **Edit TOGGLES the plugin's window (QBX-208).** The row's Edit button, its
    double-click and its menu's Edit item all call
    `SPluginEffectStrip::toggleParamEditor()`, in the mixer and in the Track
    Detail dock alike: closed → `openParamEditor()`; open and IN FRONT →
    closed; open but buried → raised and activated (never closed: a click
    must not close a window the user cannot see); a FLOATING CLAP editor →
    closed (a plain toggle; the host can neither raise nor read it). "In
    front" is not "the active window now", because the press that starts the
    gesture activates the main window first: it is the window active just
    before that press's own activation, within `kActivationGraceMs` (100 ms)
    — `spluginedittoggle.h` holds the history, the press snapshot and the
    rule. A CLAP GUI floats only when embedding is refused
    (`attachPlugin()` tries embedded first, proposal 33 D1), so a plugin that
    can embed behaves exactly as a VST3 one does.

11. **An insert is DRAGGED (QBX-225).** A left press on a row and a move past
    `QApplication::startDragDistance()` start a `QDrag` whose payload
    (`insertMimeType()`) names the insert by its track's qualified spec, its
    slot index, the slot's address and this process. Every row is draggable,
    the instrument's too. A drop is answered by the row it reached (the
    strip's event filter on the row container — never geometry) or by the
    strip's own empty space (append). The drop re-resolves the payload and
    refuses, logged, a slot that is no longer the one grabbed. Then:
    within the chain → `reorder-plugin` to the dropped-on row (an effect
    dropped on the instrument's row lands behind it); onto another strip →
    `move-plugin`; with Ctrl held (Qt's ControlModifier, which is Cmd on
    macOS) → `copy-plugin`. The strip RESTATES NO RULE: the instrument, key,
    return and cycle refusals are the verbs' (docs/ACTIONS.md), so a drop the
    verb refuses is accepted by the strip and changes nothing. A move relinks
    the SAME slot, so the editor windows keyed by the slot stay open; every
    editor (native, generic, the sampler's) derives its (track, slot index)
    from `SPluginSlot::ownerTrack()`/`indexInChain()` at each commit, because
    the track it was opened on is no longer the slot's after a move. The
    gesture seam is `driveRowDrag()`: the real press and move to the real
    row, then real drag events to the target, with only `QDrag::exec()` (a
    modal loop, a hang headless) replaced by a capture of its payload.
12. **Every add gesture takes ONE route, and the Add row stays in view
    (QBX-467/468/469).** "+ Add Effect", a double-click in the empty space
    BELOW the rows (the Track Detail mount only: in the compact mixer mount
    that space is the mixer strip's, as its context menu is) and "+ Add
    Instrument" all open the browser through `openAddDialog_()`: Effects for
    the first two, Instruments for the third. Where the chosen plugin lands
    is the DESCRIPTOR's decision (an instrument to slot 0, which
    `insert-plugin` enforces; an effect appended), never the gesture's.
    "+ Add Instrument" is offered only where an instrument can go: not once
    the track holds one, and not on a SYSTEM lane, asked of
    `splacements::refusesSystemLaneVerbs()` (timeline inv. 70's rule), so on
    the master and on an instrument track every add gesture offered opens on
    Effects. The Add row is LEFT-aligned with "+ Add Effect" first: a
    plugin row's minimum width is the strip's, so a dock narrower than a row
    scrolls sideways, and a right-aligned button sat outside the viewport.
    The test seam is `setAddDialogCaptureForTest()`: the browser is built and
    described instead of exec()'d, with `driveDoubleClickBelowRows()` and
    `driveAddButton()` making the real gestures.

How to test:
- `qxa.plugin_bypass_and_param` — a bypass toggle and a parameter edit each
  change the rendered level, and each undoes (invariants 3 and 6).
- `qxa.plugin_remove_restores_param` — undoing a removal restores the plugin's
  PARAMETERS, not just the slot.
- `qxa.plugin_edit_toggle` — invariant 10: closed → open, in front →
  closed, buried → still open and raised, through the Edit button, the
  double-click and the menu, for the native, the generic and the app editor,
  with the 100 ms grace asserted on both sides. Activation is the one input
  written by the case (`activation=`); the rule and the decision are the
  product's. Not reachable headless: a floating editor, the popup exclusion,
  and what a real window manager does with raise().
- `qxa.plugin_editor_persistence` — D2's project half: the flag starts false,
  opening sets it, it survives save+load, closing clears it, and the real
  post-load walk opens NOTHING in a test-case run (watched failing with the
  guard removed). Also asserts that a headless run leaves no
  `editorGeometry` key in the shared `smaragd.ini`.
- `plugin_editor_geometry_test` — D2's SSettings half: the off-screen clamp,
  which cannot be reproduced by hand without unplugging a monitor.
- `qxa.plugin_native_editor` — the native editor END TO END with no display:
  the "native" answer from `editorKindFor()`, the plugin's own knob reaching the
  render (0.0667 -> 0.1666, exactly 2.5x, set by nobody in the script), ONE undo
  entry that actually restores the level, and the window closing before the
  plugin is torn down. Watched failing before the `previousValue` fix.
- `qxa.plugin_ui_strip_and_editor` — the two testkit verbs
  `assert-plugin-strip` / `plugin-editor-set-param` build the real
  SPluginEffectStrip and SPluginParamEditor off screen (never shown: a qxa run
  on Windows uses the real platform plugin) and assert the Active row, the
  greyed Missing row with its reason tooltip and Reload, the editor→action
  wiring, and reorder-plugin.
- `qxa.mixer_insert_row_menu` — the ROW's own context menu and the COMPACT
  row's shape (QBX-201): what the menu offers on an Active and on a Missing
  row, every command through the item itself (including the three refusals),
  the double-click as a real event, and the stacked row's fonts, layout and
  width floor. Watched failing under eleven sabotages.
- `qxa.plugin_strip_nested_track` — the strip resolves a NESTED lane's path, and
  insert/remove on it work (invariant 8). Negative-control proven: restoring the
  top-level-only scan makes it fail with `trackPath=` empty.
- `qxa.plugin_slot_roundtrip` — extended with a bypass on a LOADED slot, which is
  the only gate on the `STrack::adoptPluginChain()` half of invariant 6's wiring
  (a loaded chain's slots never emit `slotInserted` at anyone).
- `qxa.render_sawtooth_with_effects` covers the hosted chain audibly.
- `qxa.plugin_drag_move`, `qxa.plugin_drag_copy`, `qxa.plugin_drag_routing`,
  `qxa.plugin_drag_refusals`, `qxa.plugin_drag_instrument` — invariant 11,
  through `plugin-strip-drag` (`driveRowDrag`): a reorder, a move across chains
  with its automation lane, its shown lane row and its open editor, a copy that
  keeps a non-default parameter and leaves automation behind, a return that
  follows, a key that travels and is copied, an instrument moved and DEEP-copied
  (the copy's program edited, the original's unchanged), undo of each, and every
  refusal by its own text.
- `qxa.plugin_pane_add_dblclick`, `qxa.plugin_pane_add_kind`,
  `qxa.plugin_pane_add_narrow` — invariant 12, on the REAL Track Detail panel
  (`track-detail-add-gesture`, `assert-track-detail-layout`'s `addEffect=` /
  `addInstrument=`): the double-click below an empty and a filled list opens
  the browser on Effects; on the master and on an instrument track there is no
  Add Instrument and every gesture opens on Effects, while an empty track keeps
  both kinds; "+ Add Effect" lies inside the viewport at 320, 240 and 160 px
  with a row wider than that. Each watched failing under its sabotage.
- Still manual: that the strip and the editor LOOK right, the real `QDrag`
  (its pixmap, the cursor, the platform's modifier for copy reaching the drop),
  the browser dialog, and `QMenu::exec()` itself — including the one
  claim that follows from the row menu accepting its event, that the mixer
  strip's TRACK menu no longer answers over a plugin row. (The double-click
  gesture came off this list with QBX-201: `plugin-row-command
  gesture="double-click"` delivers a real event to the row's container.)

**THE INSERT ROW IS WHERE A PLUGIN IS MODIFIED, AND IT MUST ANSWER IN BOTH
MOUNTS** (QBX-201). The same `SPluginEffectStrip` is mounted in the Track
Detail dock with its full row and in a 60-96 px MIXER column with
`setCompact(true)`, where Edit, Reload and Remove are hidden. Compact mode's
founding condition (proposal 48 D5a) is that nothing becomes UNREACHABLE, only
smaller — and it was not met: there was no context menu anywhere in this
widget, so in the mixer a plugin could not be removed at all, and a right-click
aimed at one PROPAGATED to `SMixerStrip::contextMenuEvent`, which answered with
the TRACK menu ("Remove track" first, under a gesture meant for a plugin).

- **Every row carries its own menu**: Edit (the plugin window), Bypass
  (checkable), Reload on a non-Active slot, Remove. It is handled on the STRIP
  and not on each row widget, because Qt carries an unaccepted context-menu
  event up the parent chain and translates its position as it goes — one
  handler therefore sees a right-click on the row, its name, its checkbox and
  its buttons alike (`rowIndexAt`). A click over NO row is left unaccepted on
  purpose, so the mount's own menu still answers for the strip's empty space
  and its Add buttons.
- **The menu's items do nothing themselves.** Each is wired to
  `runRowCommand( row, command )` and that is all it calls, which is what makes
  a context menu gateable at all — the same seam `SMixerStrip::runMenuCommand`
  established for the mixer strip's three track commands. `buildRowMenu_` is
  the ONE builder behind the real menu, `describeRowMenu()` and
  `triggerRowMenuItem()`, so what a user sees and what a case asserts cannot
  drift apart.
- **The menu's enablement is READ OFF THE ROW**, never re-derived: Edit and
  Bypass follow their own button and checkbox, so the greying the user sees and
  the refusal `runRowCommand` returns are one decision. Remove is offered in
  EVERY state, because `remove-plugin` is Missing-tolerant and "I cannot remove
  a plugin even if it is missing" is the complaint inv. 8 was filed under.
- **Bypass from the menu CLICKS THE REAL CHECKBOX** rather than submitting
  `set-plugin-bypass` a second time. The item then takes the control's own path
  through `onPluginBypassToggled`, so a connection lost there fails the menu
  too, and the box the user can see cannot disagree with the menu it sits under.
- **The compact row STACKS**: the plugin name on its own line in
  `suifonts::denseFont()` — one step smaller than the row, DERIVED rather than
  an absolute size, because an absolute 8 pt would be LARGER than the row on a
  platform whose dock-title font is smaller — and a small UNLABELLED bypass
  checkmark on the line below it. The name label is also told it may be
  squeezed (`QSizePolicy::Ignored`): a QLabel's minimum width is its FULL TEXT,
  and a plugin name is longer than a mixer column, so without that the row
  demands 377 px where 14 px will do and the column cannot be a column. The
  full name stays in the row's tooltip, exactly as `SMixerStrip` keeps an
  elided track name there.
- **The strip SHOWS no editor under `--test-case`** (`openParamEditor`), while
  still building and attaching it — the rule
  `SPluginNativeEditor::restoreOpenEditors` already follows, for the same
  reason: a qxa run uses the real platform plugin, so a shown editor would
  appear on the developer's desktop mid-suite. That is what lets a case drive
  the real double-click and the real menu item and then read the editor
  registry, instead of asserting around the dispatch.

Value display: `SPluginParamEditor::formatValue()` prefers the live plugin's own
value-to-text — `livePlugin()->paramValueText(id, v)` — so a value shows in the
plugin's units / enum names (e.g. "-6.0 dB", "440 Hz", "Sine"), and falls back to
the numeric rendering (int if `isStepped`, else 3 decimals) only when the plugin
returns empty. `valueLabelText(row)` (a headless seam) reads back what a row's
label displays; `SPluginEffectStrip::editorValueText()` exposes it, and
`plugin-editor-set-param`'s `expectValueText` asserts it in
`qxa.plugin_ui_strip_and_editor`.

Instruments in the UI (proposal 37 P3b, design 6.1). Everything the user sees
about an instrument is DERIVED from `slot->getDescriptor().isInstrument` and
`STrack::instrumentSlot()`; nothing about the role is stored twice.
- The browser has a KIND filter (`SPluginBrowserDialog::Kind` All / Instruments
  / Effects). It NARROWS the one list rather than being a second dialog — an
  instrument and an effect are the same kind of object with a different role —
  and the user can always widen it back to All, because refusing to SHOW a
  plugin is not the same as refusing to insert it (the insert rules live in the
  action, `objects/track/CONTRACT.md` inv. 11).
- The FX strip has "+ Add Instrument" beside "+ Add Effect". It opens the
  browser on Instruments and submits the SAME `insert-plugin` action, which is
  what puts the slot at index 0 and refuses a second one; the button HIDES
  itself once the track has an instrument, and on a system lane (QBX-468),
  because an affordance that can only fail is worse than none
  (`addInstrumentEnabled()`, invariant 12).
- The instrument's row is row 0 because it IS slot 0. It carries an ACCENT
  BORDER (never a background fill — no row sets one, because a colour written
  here is a colour the theme cannot reach, and the near-white fill this row
  used to carry was unreadable under the shipped dark theme's `#E6E0DD` ink),
  is prefixed with an eighth note, carries its own tooltip line, and is NOT
  draggable — a reorder across slot 0 is refused, so offering the grab would
  only produce a rejection. `describeSlot()` reports `kind=instrument|effect` between `mode=`
  and `bypass=` (see ACTIONS.md for why not next to `name=`).
- The arranger head's "I" button was already derived, by P4
  (`SSMVMixerControl::hasInstrumentSlot`); P3b made it non-empty for the first
  time and gated it (`assert-track-head contains="I=1"` in
  `qxa.instrument_slot_rules`).

Native editors: a **VST3 or CLAP** plugin's OWN GUI opens embedded in
`SPluginNativeEditor` (proposal 33 M4/M6), and the generic slider list is the
FALLBACK, not an alternative — it is what opens when there is no native editor,
when `createEditor()` returns null, when `attach()` is refused, or when the
plugin needs an X11 run loop we do not provide. There is deliberately no second
entry point to the sliders while a native GUI exists (decision D3), which is
why every native edit has to be undoable.

**THE PRE-EDIT VALUE TRAVELS WITH THE EDIT, and skipping it makes undo a
silent no-op.** `twPluginEditor::poll()` applies each Change to the mirror and
the DSP on its way through — that is what makes a plugin's own knob audible
whatever the host does — so by the time `applyEdit()` runs, `getParam()` already
returns the NEW value. `SSetPluginParamAction::apply()`'s ordinary baseline is
exactly that call, so its inverse restored the value it had just set. Shipped in
M5, caught by `qxa.plugin_native_editor` (the undo render read the GAINED level),
fixed by `twEditorParamEdit::previousValue` plus
`SSetPluginParamAction::setPreviousValue()`. The native editor is the ONLY caller
of that setter and must stay so: every other edit reaches the plugin THROUGH the
action.

**`twEditorSize` IS THE PLUGIN'S OWN UNITS, AND THE CONVERSION TO Qt's IS A
NO-OP ON macOS.** VST3 (`iplugview.h:98-100`) and CLAP (`gui.h`) both state
cocoa geometry in LOGICAL units — already `QWidget` units — and in PHYSICAL
pixels on Windows and X11. Both backends pass the plugin's numbers through
untouched, and `hostSizeFor()` / `nativeSizeFor()` convert in exactly two call
sites, `resizeToPlugin()` and `resizeEvent()`. They are pure statics for the
same reason `clampOntoAScreen()` is, and gated in the same binary.

**THE macOS IDENTITY HAS A PRECONDITION: Qt's logical unit must BE an AppKit
point**, i.e. `devicePixelRatioF() == NSWindow.backingScaleFactor`. That is true
of every configuration this app ships — it never sets a Qt scale override — but
`QT_SCALE_FACTOR` and `QT_SCREEN_SCALE_FACTORS` are opt-in and break it by
exactly their own factor, because `QtDPR = backingScaleFactor x QT_SCALE_FACTOR
x QT_SCREEN_SCALE_FACTORS`. Measured on a built-in Retina display (backing scale
2 throughout), sizing one `QWidget` to Qt logical 944 and reading `view.frame`
back in AppKit points:

| environment | Qt `devicePixelRatioF()` | AppKit `backingScaleFactor` | 944 as POINTS |
|---|---|---|---|
| (default) | 2.0 | 2.0 | 944 |
| `QT_SCALE_FACTOR=1.5` | 3.0 | 2.0 | 1416 |
| `QT_SCALE_FACTOR=2` | 4.0 | 2.0 | 1888 |
| `QT_SCALE_FACTOR=0.5` | 1.0 | 2.0 | 472 |
| `QT_SCREEN_SCALE_FACTORS=1.25` | 2.5 | 2.0 | 1180 |

At `QT_SCALE_FACTOR=0.5` a 944 pt editor lands in a 472 pt window — the half-size
symptom below, returning by a different route.

**This is known and deliberately not fixed (QBX-123).** The correct scale would
be `QtDPR / backingScaleFactor`, and every way to obtain it reintroduces the
thing the fix below refused: `NSWindow.backingScaleFactor` is a second scale
source and the first Objective-C++ in a module that today only passes `void*`;
CoreGraphics is the same second source wearing a C API, and is per-DISPLAY where
the ratio is per-WINDOW; reading the variables re-implements Qt's own resolution
order badly. Paying that for a configuration nobody runs is the wrong trade, so
the precondition is written down here instead. If it ever has to be honoured,
`pluginToHostScale()` must take the ratio as a PARAMETER — the two conversions
stay pure and exact inverses, and the case is then testable off a Mac, which is
the shape the gate below already has.

This was wrong in the shipped M4: `twplugineditor.h` declared `twEditorSize`
PHYSICAL PIXELS ALWAYS and asked the backends to scale cocoa sizes up so the
host would have one convention. Neither backend ever did — each deferred to
"the caller that knows the scale" while the caller divided by the dpr on the
strength of the rule — so on a 2x Retina Mac every native editor window opened
at exactly half size with the plugin's view painting full size inside it, right
and bottom cropped. Found 2026-09-21 against NassauAnalogue (a 944x712 iPlug2
editor in a 472x356 window). A change here must keep the two conversions
INVERSES: `resizeEvent()` feeds its result back to the plugin, and a round trip
that does not land where it started makes the two argue one poll at a time.

**A PLUGIN IS NEVER HANDED A NON-POSITIVE SIZE OR SCALE, AND THE CONTAINER'S
MINIMUM IS NEVER ZERO** (QBX-119). `container_` is a bare `QWidget`, so its
`sizeHint()` is `(-1, -1)`: it has no opinion about its own size, and
`QWidgetItem::sizeHint()` therefore falls back to the widget's MINIMUM.
`resizeToPlugin()` used to relax that minimum to `(0, 0)` for a resizable plugin
BEFORE calling `adjustSize()`, so the layout's hint was `0x0` and the window
collapsed to nothing the moment a plugin answered `canResize`. Measured on
`tw.test.clap.gui` with the old code: `dialog=0x0 container=640x480 min=0x0
hint=0x0`. The plugin's view was then parented into a container with no area,
which is how NassauAnalogue died: an iPlug2/Skia editor turns a zero-area view
into a `CAMetalLayer` drawable of `0x0` (`ignoring invalid setDrawableSize
width=0.000000 height=0.000000`, verbatim in the ticket), `nextDrawable` answers
nil, and it dereferences the null `SkCanvas` that follows — `EXC_BAD_ACCESS` in
`SkCanvas::restoreToCount`, inside the plugin, where no host guard can catch it.

The rule is now enforced at four places, and the duplication is deliberate
because each closes a different hole:

1. **The order in `resizeToPlugin()`.** `setFixedSize()` stays in force across
   `adjustSize()` — so the hint is `min == max == want`, a real one — and only
   then are the bounds widened. Setting the size explicitly instead
   (`container_->resize(); resize()`) was tried and MEASURED not working: the
   dialog is still at Qt's default 640x480 there, a hidden top-level loses that
   resize to the next layout pass, and the container came back stretched to
   640x480.
2. **The floor is the PLUGIN's**, `minimumContainerSize()` — `constrain({1,1})`,
   which is the resize-constraint protocol used in the one direction it answers
   reliably — floored at `1x1` because `hostSizeFor()` DIVIDES on Windows and
   X11 and would round a `1` down to `0`.
3. **`resizeEvent()` negotiates only for a window that was really mapped**
   (`shown_`, now set from `showEvent()` rather than `openFor()`), never sends a
   size that fails `twEditorSize::valid()` either before or after `constrain()`,
   and never sends a size the plugin already reports. That last one is not
   tidiness: a plugin may read `onSize()`/`set_size()` as a USER gesture —
   `tw.test.clap.gui` queues a parameter edit from it — so an echoed resize
   turned the Gain the fixture's own GUI had just set back down again.
4. **The backends refuse it too.** `twClapEditor::setSize()` always had
   `if( !s.valid() ) return false;` and `twVst3Editor::setSize()` did not, which
   is the whole of why the crash was VST3-only: CLAP dropped the zero and VST3
   forwarded it to `IPlugView::onSize()`. Both now also refuse a non-finite or
   non-positive `setScale()` factor, for the same reason in the other currency —
   a `contentsScale` of 0 gives a `0x0` drawable however big the view is.

`isSendableScale()` is a pure static gated in `plugin_editor_geometry_test`, and
it rejects NaN explicitly: every comparison against NaN is false, so a guard
spelled as the negation of a rejection (`if( !(scale <= 0) ) send`) passes it
straight through. A REJECTED SCALE MEANS SAY NOTHING rather than send 1.0 — the
plugin's own default is already its best guess, and this is the opposite choice
from `hostSizeFor()`'s "a dpr of 0 counts as 1" because there a divisor of 1 is
the identity while here a scale of 1 is a positive claim about the monitor.

The gate is `minContainerAtLeast="1x1"` on `qxa.plugin_native_editor`'s open. It
is a FLOOR, never an equality, and for the same reason the conversion above is
platform-split: the fixture's floor is 16 in PLUGIN units, which `hostSizeFor()`
leaves at 16 on macOS and divides to 8 on a 2x Windows display, so an equality
would be a Mac-only assertion wearing a general one's clothes. What it does NOT
prove is that the floor came from the plugin rather than from the `1x1`
fallback; no portable equality can. The `resizeEvent()` guards in (3) are NOT
gated at all — a qxa case opens with `showWindow = false`, so `shown_` is false
and that handler is unreachable there by construction.

**A SIDE EFFECT WORTH KNOWING: this made `qxa.plugin_native_editor`
deterministic.** On `main` it depends on sticky state in the developer's real
`~/.config/Smaragd` — it passes on a machine that has never stored a plugin
editor geometry and fails once one exists, because the restored geometry gives
the collapsed container a real size and the resulting echo resize made the
fixture report a knob move that displaced the Gain the case asserts. That is why
QBX-118's 21-failure inventory does not list it.

**A REOPENED EDITOR IS NEVER SHOWN AT 0x0, AND A FIXED-SIZE ONE DOES NOT
WALK DOWN THE SCREEN** (QBX-219). Reported as "when I close a plugin window I
cannot open it again". The window did open; it opened with no area. Every
iPlug2 plugin on the dev box (NassauAnalogue, NassauEQ; CLAP and VST3 alike)
answers `get_size()`/`getSize()` truthfully on the FIRST attach of an instance
and with 0x0, returning true, on every attach after it, from the moment it is
given its parent. That is a plugin bug. The host's share was believing it:
`resizeToPlugin()` met an invalid size with a bare `return`, which is harmless
for a window that already has a size and fatal for the first sizing of a new
one. The container was never fixed, its minimum stayed 0x0, the hint was 0x0
(the QBX-119 mechanism above), and `show()` mapped nothing.

1. **An invalid size on a window's FIRST sizing is replaced, not obeyed**
   (`sized_`, `sizeWithoutAnAnswer()`): the last good size this plugin key gave
   in this run (`lastGoodSizes()`, in memory so a headless window counts too),
   else the stored window size, else 640x480, with a warning naming the
   plugin. Once a window has a size, an invalid one changes nothing, as before.
   The plugin's own view is created at ITS size whatever it reports, so a
   container of the last good size shows it whole (measured on all three).
2. **The stored geometry is restored with `setGeometry()`, never `move()`.**
   `saveGeometryToSettings()` stores `geometry()`, the CLIENT rectangle;
   `move()` places the FRAME. A fixed-size editor therefore came back one title
   bar (31 px) lower on every reopen and saved the lower spot on every close.
   `restoredGeometry()` is the rule (position always; the stored size only if
   resizable; clamped at the size the window will really have).

Gated: `qxa.plugin_native_editor_reopen` over `tw.test.clap.reopen`, a
windowless fixture that answers 0x0 after its first attach and cannot be
resized. Its `windowSizeAtLeast` reads `windowSizeFor()`: Qt's own first-show
rule (`QWidgetPrivate::setVisible`, Qt 6.11), `size()` for a window something
resized, else the `sizeHint()` that `adjustSize()` applies. Watched failing
with the old `return` restored: the second and third opens report 0x0. The case
also walks open/close/open/`open-via-strip` on `tw.test.clap.gui`; before it
nothing in the suite opened an editor twice. The DRIFT is not reachable
headlessly: a window the suite never maps has no frame. `restoredGeometry()` is
gated in `plugin_editor_geometry_test`, and the reopen position was checked by
hand on mapped NassauAnalogue/NassauEQ windows (client position identical
across reopens).

**A floating editor is a real outcome, not an error path** (decision D1, CLAP
only). When `attach()` refuses, `attachFloating()` is offered before the generic
fallback: the plugin owns a top-level window of its own and this `QDialog` is
never shown — it stays alive purely as the poll pump and the registry entry, so
`openFor()`, the already-open branch and `resizeToPlugin()` all check
`isFloating()`. The transient parent handed to `set_transient` is the
APPLICATION window, not this dialog: an invisible parent keeps nothing above
anything. VST3 and AU have no floating form and never take this rung.

**THE EDITOR'S OPEN STATE AND ITS GEOMETRY ARE PERSISTED IN DIFFERENT PLACES,
and that split is the design** (decision D2). WHETHER the editor was open goes
in the PROJECT (`<SPluginSlot editorOpen='true'>`), because "this project opens
with the synth's editor up" means the same thing on any machine. WHERE the
window was goes in `SSettings`, per user, keyed `<format>:<uid>`, because
monitor layout is machine-local and a window at x=2400 restored on a laptop is
a window nobody can reach. It is the same split, and the same reason, as
proposal 37 P7's portable `midiOutPort` NAME against the machine-local
`midi/portId/<name>`.

Four consequences a change must preserve:

- **`editorOpen` is written only when true**, so every project file saved before
  D2 — and both render goldens — stay byte-unchanged. Same discipline
  `SObject::serialize()` already follows for automation lanes.
- **It is NOT an action.** Opening a window is not an edit to the arrangement,
  and an undo stack that has to be walked past a window-open entry to reach a
  real edit is worse than a project flag that is not undoable.
- **A restored geometry is never trusted blindly.** `clampOntoAScreen()` is a
  pure static (hence gateable: `plugin_editor_geometry_test`) and keeps the SIZE
  while moving the position only as far as it takes to land on an available
  `QScreen`. The size is restored ONLY when `caps().resizable` — a fixed-size
  editor has one correct size, the one it just reported, and forcing a
  remembered one on it clips its own drawing silently.
- **`restoreOpenEditors()` does nothing in a `--test-case` run.** A qxa run uses
  the REAL platform plugin (the suite does not set `QT_QPA_PLATFORM=offscreen`),
  so an unguarded restore would put plugin windows on the developer's desktop
  mid-suite. A case asserts the flag through the MODEL, never through a window.
  It is called from the END of `SMainWindow::openProject()` — the one place that
  happens once per load and where every dock already exists — which is why
  `shell -> pluginui` is a declared edge in `tools/check_layering.py`.

**The window is NOT owned by the strip**, and must not become so:
`STrackDetailPanel::rebuildUI()` deletes the strip on every track switch, so a
window parented to it would vanish when the user clicks another lane. It lives
in a module-level registry keyed by `SPluginSlot*`. For the same reason it does
not cache `(trackPath, slotIndex)`: both are positions that move under a window
that outlives the strip, so they are DERIVED at every commit. Inv. 7's
re-pointing is the generic editor's answer to the same problem; a native window
has no rebuild to hang it on.

Known debt: generic sliders are still a fixed 1000-tick normalization;
**AudioUnit has no native editor yet** (proposal 33 M7) and neither does
Linux/X11 (M8 — VST3 there needs `IRunLoop`, which the app must bridge to
`QSocketNotifier`/`QTimer`; CLAP on X11 does not, so `caps().needsRunLoop` is
false in that backend on every platform). D2 persistence IS implemented (see
above); what it does NOT do is remember a per-SLOT geometry, only a per-plugin
one. **What is gated headlessly is the parameter FLOW, not the window**: `qxa.plugin_native_editor` drives a real `SPluginNativeEditor`
against `tw.test.clap.gui`, a fixture that implements `clap.gui` and creates no
window at all, with `showWindow = false` so nothing reaches the screen (a qxa
run uses the real platform plugin). Whether a real plugin's GUI actually draws
inside our container — and keyboard/focus routing, host-driven resize, and a
real window on a scaled monitor — remains hand-verification only. The DPI
ARITHMETIC is no longer in that list: `hostSizeFor()`/`nativeSizeFor()` are pure
and gated by `plugin_editor_geometry_test`, which is what the half-size Retina
bug needed and did not have. (This paragraph used to record that the drop
handler's `dragSourceIndex_` was never assigned by any drag START, so
drag-to-reorder could not fire at all. QBX-225 built the drag; see invariant
11.)

## The plugin latency badge (proposal 21 L5)

The FX strip shows each slot's `SPluginSlot::reportedLatencyFrames()` in ms, and
the chain's total below the rows — both only when they are non-zero, so a chain
of ordinary effects looks exactly as it did.

Two invariants:

- **`describeSlot()` appends `|latency=<frames>` AT THE END.** The proposal-08 M5
  cases assert contiguous SPANS of that string (`name=…|state=…`,
  `nameEnabled=…|…|reload=…`), so a field inserted among them would break
  assertions that are about something else entirely. Gated by
  `plugin_ui_strip_and_editor` (`contains="latency=0"` — the test CLAP reports
  none, which is the honest expectation and still proves the number reaches the
  widget).
- **The number is REPORTED, and COMPENSATED, and every mount says how.**
  Since proposal 60 M4 (QBX-409) the frozen graph aligns every sum and the
  render and playback read the root ahead (the FROZEN half). Since M10
  (QBX-414) the LIVE lane delays the backing by its latest live path, so a
  track monitored through the chain is heard with the backing -- unless
  "Constrain delay compensation" (`SOpt::ConstrainDelayCompensation`) is on,
  when the backing is not delayed and the track is heard late by exactly the
  badge's number. The row tooltip, the chain footer's tooltip and the
  transport bar's latency readout say both; "Chain latency" is what
  monitoring through the chain costs while not constrained. (Until M10 this
  said the live lane had no delay line and every mount said it was not
  compensated.)

## A plugin restart is metadata, and only acted on when it changed something

**Since proposal 60 M3 (QBX-407, D7) the guard is `SPluginSlot`'s**
(`objects/track/CONTRACT.md` inv. 21): `SPluginNativeEditor::handleRestart()`
hands the report to `SPluginSlot::pollLatency( true )`, which compares the
plugin's latency and parameter count with the slot's CACHE and baseline, and
the slot's own timer does the same for every slot with no window open. What
follows is the history of the editor's guard, and its reasoning holds for the
slot's unchanged; two details moved: the comparison is against the cache, not
against what the window last saw, so the "first restart after the window opens
is always acted on" rule below is gone; and a latency change now moves the
cache and the badge only, never `notifyPluginEdited()` (a parameter-count
change still calls it). Since the author's ruling of 2026-12-10 an external CLAP
`request_restart` is honoured with a restart before the comparison, and the
requests raised during that restart are drained as echoes; the comparison
still decides whether anything beyond the restart happens, and nothing it
decides invalidates a page.

Until M3: `SPluginNativeEditor::handleRestart()` called
`SPluginSlot::notifyPluginEdited()` only when the slot's
`reportedLatencyFrames()` or its `paramRows()` count differed from the one the
window last saw. Identical means the restart carried nothing, and it is logged
at debug and dropped.

**Without this, playback does not start.** `twPluginSlotProcessor` resets a
plugin instance whenever a page arrives out of order; an iPlug2-built plugin
answers a reset by re-reporting its latency, and both SDK backends notify the
host UNCONDITIONALLY (`IPlugVST3::SetLatency` → `restartComponent`,
`IPlugCLAP::SetLatency` → `request_restart`), whether or not the number moved.
`notifyPluginEdited()` stales the whole render path above the slot, so the pages
are re-frozen out of order and the instance is reset again — the readahead never
reaches the three seconds the transport waits for. Measured with the guard
disabled: **about 25 restarts per second**, each one an invalidation.

Three things about the shape of it:

- **Comparing those two values compares everything a restart can tell us.** A
  parameter VALUE change does not arrive this way — VST3's `kParamValuesChanged`
  is filtered out in `twVst3Editor::poll()`, and CLAP values come as out-events.
  What is left is metadata: the latency badge and the parameter list.
- **The first restart after the window opens is always acted on** (both
  baselines start at −1, which no latency or count can be). The host has not
  read the plugin's configuration since the window existed, so it has nothing to
  compare against and must not guess.
- **Rate-limiting was considered and rejected.** A slow loop is still a loop.

The engine-side twin — a restart raised from inside a call the host itself made
is never reported at all — is `tw303a/plugins/CONTRACT.md` invariant 53. That
one is VST3-only by construction; this one is what catches CLAP, where iPlug2
defers the request to the main thread and it arrives long after its cause.

Gated by `qxa.plugin_restart_no_livelock` against the `tw.test.clap.restart`
fixture, which is `tw.test.clap.gui` plus that one habit (since M3 it asserts
that the slot's guard acts on NONE of the restarts -- the fixture's latency and
parameter count never move -- and that the slot's invalidation count across the
window is the parameter edit's own; the editor-less route and a real change are
`qxa.latency_cache_follows`). The case asserts the
MECHANISM (at most one restart acted on per second of playback, and the guard
seen declining the rest) and deliberately not the SYMPTOM: on a 4-second
sawtooth through one arithmetic-only plugin the freeze outruns the loop and the
playhead advances even with the guard disabled.

## A plugin's own state change marks the project modified, with no undo step (QBX-313)

The author decided on 2026-11-24 (thinktank convention
plugin-ui-state-marks-modified): a change to a plugin's saved per-instance UI
state marks the host project modified, like any other state change. When the
poll reports `twEditorFeedback::stateDirty` (VST3 `setDirty`, CLAP
`mark_dirty`; `tw303a/plugins/CONTRACT.md` inv. 69), `SPluginNativeEditor::
onPoll()` logs `native editor: plugin marked its state dirty` and calls
`SActionHistory::markModified()` -- `QUndoStack::resetClean()`, the route
Collect Media already took. NOT an action: the plugin owns that state, so an
undo entry would undo nothing, and the unsaved-changes prompt reads the
stack's clean marker and nothing else. It runs before the close check, so a
mark made in the poll where a plugin also closed its own window still counts.

Gated by `qxa.plugin_state_dirty_marks_modified`: a control window that
changes nothing leaves a saved project clean, the `tw.test.clap.dirty` window
makes it modified with the undo stack's entry count unchanged
(`assert-unsaved-changes undoEntries=`), and after a save the next mark
modifies it again.

**Since QBX-435 the same poll may also re-freeze the insert -- debounced, and
only if the state moved** (the author's review of #552, convention
`plugin-state-mark-debounced-and-compared`). A state change that is not a
parameter can be audible (a preset picked in the plugin's own browser), and the
pages frozen before it kept the old sound. So `onPoll()`, right after the
modified mark (which stays immediate), calls `SPluginSlot::notePluginStateMark(
SSettings::pluginStateMarkDebounceMs() )`: the mark opens or extends the slot's
window, and when it closes the slot hashes the plugin's state and re-freezes
only if it differs from the state its pages were frozen from.
`attachPlugin()` asks the slot for that baseline BEFORE `createEditor()`, since
a mark can only come from the GUI about to exist. The log line reads `native
editor: plugin marked its state dirty; project modified, state compare
scheduled`, so the older assertion on its first half still matches. The rule,
the window option, the measured cost and what is still not covered (QBX-450:
VST3 `kParamValuesChanged` alone, CLAP `params.rescan`) are
`tw303a/plugins/CONTRACT.md` inv. 69. Gated by
`qxa.plugin_state_edit_frozen_pages` and `qxa.plugin_state_mark_debounce`.

## The native editor window is never parented to the FX strip (fixed 2026-08-23)

`SPluginNativeEditor`'s own header comment already said the window must not be
parented to `SPluginEffectStrip` — `STrackDetailPanel::rebuildUI()` deletes the
strip on every track selection change (a lane click, a clip click, or an
explicit track switch), which would take the window down as a Qt child — but
the implementation contradicted it: the constructor did `QDialog( parent )`
with `parentForPosition` passed straight through as the real Qt OWNERSHIP
parent, and `SPluginEffectStrip::openParamEditor()` passes THE STRIP ITSELF.
`SPluginNativeEditor::restoreOpenEditors()` passes `SMainWindow` instead, which
is why a RESTORED editor never showed the bug and only an Edit-button-opened
one did — that asymmetry is what gave the root cause away.

**The fix**: the constructor now climbs to `parentForPosition->window()` — the
durable TOP-LEVEL ancestor — before handing it to `QDialog`. A dock, a strip, a
panel: whatever transient widget a caller has on hand, its `window()` is the
long-lived `QMainWindow`, which is never deleted while the app runs.
`parentForPosition->window()` on `SMainWindow` itself is `SMainWindow`
(`window()` on a window is itself), and on `nullptr` is `nullptr` — both
existing callers (`restoreOpenEditors`, the testkit's headless open) are
unaffected. `parentForPosition`'s only remaining job is that one climb; it is
not read for anything else — `attachPlugin()`'s D1 floating-rung transient
parent already reads `parentWidget()->window()`, which now equals what the
constructor computed.

**A window that survives a strip rebuild also fixes the "will not reopen"
report**, though this could only be verified by removing the abrupt teardown
rather than proven by isolating the original failure: the FX strip being
deleted destroyed the window as a Qt child WITHOUT running `closeEvent()`
(a plain `delete`, not `close()`), so geometry was never saved and
`slot_->setEditorOpen(false)` never ran — every subsequent Edit press then
depended on the plugin backend surviving an unclean teardown to attach a second
time, which is exactly the kind of thing a real plugin SDK is not guaranteed to
tolerate. With the window never destroyed by a rebuild, there is nothing left
to fail to recreate.

**No transport guard exists and none should be added.** The only `isPlaying()`
read in this module is the automation-recorder routing inside `applyEdit()`
(`SApplication::app().isPlaying()`), which decides whether a knob move is
captured as a Touch/Latch/Write point — it never gates whether `openFor()`
opens a window.

Gated: `qxa.plugin_native_editor_survives_strip` (new), which drives the exact
FX-strip-parented open through the testkit's new `plugin-native-editor
action="open-via-strip"` mode — build a throwaway `SPluginEffectStrip`, open
through it (exactly `openParamEditor()`'s own call), then destroy the strip
(exactly `rebuildUI()`'s `delete pluginStrip_`) — and asserts the editor is
STILL open. Watched failing on the pre-fix binary: `expectOpen="1"` read
`isOpenFor()==false`. **NOT gated, hand-verify only:** whether a REAL plugin's
window visually stays anchored above the main window after the reparent (no
display in a `--test-case` run); the reopen-after-abrupt-teardown failure mode
itself, since it needs a real plugin GUI and is removed by construction rather
than independently reproduced; raising a FLOATING (CLAP D1) editor on a second
Edit press — the ABI (`twPluginEditor`) has no "bring to front" call for a
window the plugin itself owns, so a floating editor's Edit press is a no-op by
design, unchanged by this fix, and is a genuine gap rather than something this
fix could close.

## Follow-up (2026-08-23, same day): the generic editor had the IDENTICAL bug, and "will not reopen" was never the native editor at all

Two more things were found chasing the "does not reopen" report further, both
from a coordinator's review that (correctly) pushed back on the previous
section's "removed by construction rather than independently reproduced"
claim — that claim was too weak, and the real mechanism turned out to be
different from the one guessed at above.

**1. `SPluginEffectStrip::ensureParamEditor()` had the SAME parenting bug as
`SPluginNativeEditor`**, and on a platform where a plugin's native editor is
refused (Linux/X11 VST3, `caps().needsRunLoop`), the generic slider list is
the window the user actually sees — so fixing only the native path left a
live field bug for exactly that case. It did `dlg = new QDialog(this)` (the
STRIP) and kept the dialog in `editors_`, a STRIP MEMBER — so
`STrackDetailPanel::rebuildUI()`'s `delete pluginStrip_` destroyed this
editor too, on every track switch, for the identical reason.

**Fixed the same way**: the dialog now parents to `window()` (the strip's own
durable top-level ancestor, computed via the SAME QWidget method the native
editor's constructor climbs to), and the registry moved OFF the strip into a
MODULE-LEVEL map keyed by `SPluginSlot*` (`genericEditorRegistry()` in
`splugineffectstrip.cpp`), mirroring `SPluginNativeEditor::registry()` —
critically, NOT just the parenting: reparenting the dialog while leaving the
registry on the dying strip would have made the map die with the strip while
the dialog survived as an orphan, and the NEXT strip would create a
DUPLICATE editor for the same slot. `SPluginEffectStrip::isGenericEditorOpenFor()`
/ `closeGenericEditorFor()` are new statics giving this path the same
`isOpenFor()`/`closeFor()` symmetry the native editor already had — needed by
the testkit (`plugin-generic-editor`) and available to any future caller.

Gated: `qxa.plugin_generic_editor_survives_strip`, over `tw.test.clap.
stereoskew` (no `clap.gui`, so `openParamEditor()` genuinely falls through to
`ensureParamEditor()` rather than merely failing a native attach) — a
throwaway strip parented to the REAL main window (the same caveat as the
native gate's own case: a parentless strip's `window()` is itself, which
would silently retest the pre-fix shape), opened twice, then closed.

**2. A SEPARATE, PRE-EXISTING crash, unrelated to either parenting bug**, was
found while testing the "why does a second open fail" hypothesis directly
with gdb rather than assuming: open a native editor, never close it, let the
project tear down. `SPluginNativeEditor` closed its window by connecting to
`QObject::destroyed()` on the slot — a signal that fires from `~QObject()`,
the BASE class, which runs strictly AFTER `~SPluginSlot()`'s own body and
every member (`proc_`, the live plugin instance) has already been destroyed.
`close() -> closeEvent() -> twPluginEditor::detach()` therefore touched an
ALREADY-FREED plugin — SIGSEGV inside `twClapEditor::detach()`.

Fixed by `main/objects/track/CONTRACT.md`'s new `SPluginSlot::slotDestroying()`
signal, emitted first thing in a no-longer-`=default` `~SPluginSlot()`, while
the plugin is still alive; both this class and the generic editor's
`ensureParamEditor()` now connect to it instead of `destroyed()`.

**A THIRD, downstream crash was uncovered fixing the second**: correctly
closing an editor during project teardown POSTS a deferred delete
(`QDialog::close()` on a `WA_DeleteOnClose` widget), and a `--test-case` run
leaves through `std::exit()` with no event-loop pump in between — so that
deferred `~QWidget()`/`~QWindow()` ran from a Qt-internal atexit hook AFTER
the platform integration had already torn down. SIGSEGV inside
`QWindow::~QWindow()`, downstream of `QOpenGLContext`. Fixed by draining
`QEvent::DeferredDelete` in `smaragdOrderlyShutdown()` (`main/shell/src/
main.cpp`), before `std::exit()`, while `QApplication` is still fully alive —
see `main/shell/CONTRACT.md`.

**The generic editor's own connection was ALSO switched to `slotDestroying()`,
but for consistency, not a proven crash**: `SPluginParamEditor` holds no ABI
`twPluginEditor` to `detach()`, and a dedicated probe (open it, never close
it, let the project tear down) found no repro under the old `destroyed()`-based
connection either way. Recorded rather than silently assumed safe — it still
reads `slot->getProcessor()` in a few of its own slots
(`onParamsChanged()`, `onMeterTick()`), and nothing guarantees none of those
can fire in the gap `destroyed()` leaves open.

Gate: `qxa.plugin_native_editor_teardown_safe` — deliberately violates
`qxa.plugin_native_editor`'s own stated discipline ("a case that opens one
MUST close it"): a forgetful caller, or simply closing a project with an
editor still open (the ordinary shape for a real user), must not crash the
app. There is no explicit "did not segfault" assertion; CTest catches that by
EXIT CODE, the same mechanism that already catches `qxa.split_plain_
screenshot`'s teardown crash (CLAUDE.md, "Two known crash flakes"). Watched
segfaulting, reliably, under BOTH sabotages independently (reverting
`slotDestroying()`'s connection alone; restoring that but reverting the
`DeferredDelete` drain alone) — each crashes at a DIFFERENT point in the
stack, confirming they are two distinct fixes, not one. A two-plugin variant
of the same script (adding a second track/slot for the generic editor) was
tried FIRST and did not reproduce reliably: a use-after-free's crash depends
on allocator state, so it can silently read stale-but-harmless memory once
the heap shape changes underneath it. The committed gate is deliberately the
smallest script that reproduces every time.

### A parameter slider resets to the PLUGIN'S declared default on double-click

`SPluginParamEditor` wires every slider through `sdefaultreset::onDoubleClick`
(`app/model/sdefaultreset.h`, shared with the two detail panes — see
`main/timeline/CONTRACT.md` inv. 46) to `info.defaultValue`, the value the
plugin itself reports.

It restores through `setParamFromUi()`, never `slider->setValue()`. A
parameter already at its default quantises to the SAME tick it currently
holds, `setValue()` then emits nothing, and the reset would silently do
nothing on a control the user had moved between two values sharing one tick.
`setParamFromUi()` exists precisely to run the handler in that case, so the
reset always travels the production path: the quantisation, the automation
write-pass offer, and the `set-plugin-param` action that broadcasts to every
instance and stales the slot's pages.

Gate: `qxa.detail_pane_reset_defaults` section 5, through
`plugin-editor-set-param gesture="double-click"` — watched failing with the
wiring removed (the label still read the moved value, "250", where the
plugin's default is "100").

### The FX strip has no scroll area and no minimum height of its own

Both were removed in the same fix as `main/timeline/CONTRACT.md` inv. 45, and
for the reasons stated there: an explicit `minimumHeight` REPLACES the
layout-derived one (so a 100 px floor over a row list plus a button row laid
the button row on top of the list), and the panel above now scrolls as ONE
surface. The strip reports what its rows actually need and lets that panel's
scroll area absorb the rest. A strip that reintroduces either will crush again
at exactly the sizes `qxa.track_detail_layout` measures.

## The FX strip has a COMPACT mode (proposal 48 D5a / M1)

`SPluginEffectStrip::setCompact( true )` collapses each row to its name and
bypass box and shortens the two Add buttons to `+I` / `+FX`.

**NOTHING BECOMES UNREACHABLE, only smaller**, and that is the condition on
the whole idea: Edit is already the row's own DOUBLE-CLICK, and Reload and
Remove stay on its context menu.

It exists because the mixer pane mounts this widget in a 60 or 96 px strip
while the full row's layout minimum is far past that — **measured at 113 px
for the two Add buttons alone**, which made proposal 48's AC1.7 fail on a pane
that was otherwise clean. A SECOND, compact insert list in `app/mixerui` was
the alternative and was rejected: the editor registry, the drop handling and
the Missing / Unsupported states would each have to be written again and could
then disagree with this one.

The Track Detail dock does NOT take it, and `mixer_inserts` asserts both sides
— the mixer's mount reports `compact=1` while the dock's send strip still
shows its level and pre/post controls and its own layout stays clean.

## The browser's Format filter is a VIEW filter, and it is remembered (QBX-78)

`SPluginBrowserDialog` has three filters, and they compose: the Filter text
box (matched against every column), the Kind combo (All / Instruments /
Effects, proposal 37 §6.1) and now a **Format** combo.

**What the Format combo is.** Its entries are "All" plus one per format
**something in the list actually has**, sorted, labelled (`CLAP`, `VST3`,
`Audio Unit`, `Built-in` for the in-house `tw`) and carrying the RAW format
string as item data — the string the descriptor, the Format column, the
`(format, uid)` selection and the stored preference all speak. A format is
never offered over nothing: such an entry is a filter whose only possible
result is an empty browser, and the entry a user would then have to find
again to undo.

**Rows are matched on `kFormatRole`, never on the Format column's text.** The
two are equal today, which is exactly why this is written down rather than
measured: the column is display text that a later change may relabel, and the
role is what the registry handed over.

**What it is NOT.** It hides rows. It does not fold a product's formats
together — two Mangroves, one `.clap` and one `.vst3`, remain two rows — and
it has no say in what a saved project's slot resolves to. Both of those need
cross-format product IDENTITY, which nothing in the codebase has;
`plan/proposed/54_PLUGIN_IDENTITY_MATCHING.md` §4 (tiers T3/T4) is the design
for it and its §8 Q2 is the preference question. Deciding that QBX-78 was the
view filter and not the resolver was the author's call, recorded there.

### The remembered value has ONE writer

The choice persists in `SOpt::PluginBrowserFormat` and is written **only** by
`onFormatFilterChanged`, i.e. only when a user picks an entry. A rebuild never
writes what it restored, which is what makes the cross-machine case safe: a
config that says `au`, opened on Linux, shows **All** and leaves the key
alone, so the Mac that does have AU still honours it. Restoring through the
combo and persisting the combo's fallback would silently erase the preference
on the first launch on the other machine.

`wantedFormat_` is a separate member from the combo's current entry for the
same reason: the combo can only hold a format the list has. The browser can be
opened **while the startup scan is still running**, when the registry holds the
two built-ins alone; the first populate then falls back to All, and the
rebuild the finished scan triggers has to recover the choice. Keeping
`wantedFormat_` is what lets it, and a user's explicit "All" sticks for that
dialog's lifetime because picking it sets `wantedFormat_` empty.

### What the gate reaches, and what it does not

`qxa.plugin_browser_format_filter` builds the real dialog off screen through
the `assert-plugin-browser` verb and asserts `describeBrowser()`. Nine
sabotages were tried and all nine bite, including the two that are not about
the filter at all: a rebuild that persists what it restored, and a rebuild
that keeps the combo's value instead of the wanted one.

**NOT GATED: that the list comes from the registry.** The verb supplies a
literal plugin list, because the registry holds what is installed on the
machine — the two `tw` built-ins alone on a CI runner — and a format filter
cannot be told apart from a no-op unless at least two formats are present.
That read is one unchanged line, and the case's phase 0 checks the combo over
the real registry as far as any machine allows: it must offer at least one
format, which the built-ins guarantee.

### The built-ins are listed whatever format is chosen (QBX-261)

A chosen EXTERNAL format (`clap`, `vst3`, `au`, …) hides the other external
formats and **never the built-ins**: the plugins of the in-house format `tw`,
linked into the build rather than scanned — the pass-through, the native 303
and whatever `twPluginRegistry::registerBuiltin()` hands in (NassauDigital).
They are installed from nowhere and present in every build, so choosing the
format one works in for installed plugins must not take them away. What counts
as built in is `audio::isBuiltinPluginFormat()` (`twplugindescriptor.h`); a
Nassau plugin shipped as `.clap` or `.vst3` is an installed plugin like any
other vendor's.

The rule is ONE predicate, `SPluginBrowserDialog::formatFilterAdmits(row,
filter)`, and `filterPlugins()` makes no other format test. There is one
selector — this dialog, opened by the strip's "+ Add Effect" (Kind Effects)
and "+ Add Instrument" (Kind Instruments) — so both entry points take it. Two
things it is NOT: it does not exempt the built-ins from the Kind filter or the
typed Filter box, which narrow them like any row; and choosing **Built-in**
itself still narrows to the built-ins alone, rather than becoming All.

Gated in `qxa.plugin_browser_format_filter` phases 2, 5 and 9–12, each
two-sided (`visibleFormats=` spelled up to the next field, so a hidden external
showing fails it as surely as a hidden built-in). NOT GATED, as for QBX-78:
the real registry's built-ins under a real external format, which needs a
machine with an installed plugin; the supplied list stands in for it.

## The app-editor registry (proposal 56 §4.11, QBX-279)

An instrument whose MODEL lives in the app — NassauDigital, whose truth is an
`SSamplerProgram` — has no plugin GUI to embed and no flat parameter list the
slider editor could show. Its editor is a window of the app's own, in a module
ABOVE this one (`samplerui`), which this module may not name.

`spluginappeditors.h` is the seam: a table keyed by the plugin's descriptor
`uid`, each entry three functions (`open`, `isOpen`, `close`). The editor's
module registers from a static initializer (legal in an OBJECT library). Rules:

1. **The registry is consulted FIRST.** `SPluginEffectStrip::openParamEditor()`
   opens a registered editor and returns, before the native editor and the
   generic slider list; `editorKindFor()` answers `app` for such a slot (the
   same predicate, called, not restated); `SPluginNativeEditor::
   restoreOpenEditors()` restores an app editor through its entry when the
   slot's `editorOpen` flag says so (and, like every restore, does nothing
   under `--test-case`). A slot whose uid registered nothing takes the old
   path unchanged.
2. **The `editorOpen` flag is the registering window's to keep**, by the native
   editor's rule: set when the window opens (before any show, so a headless
   open is right), cleared when it is closed. The registry itself writes
   nothing.
3. **The edge points one way.** `pluginui` never includes the editor's module;
   `samplerui -> pluginui` is declared in `tools/check_layering.py`.
4. **Gated** through the real strip: `plugin-row-command command="edit"` on a
   NassauDigital slot opens the sampler editor (`assert-sampler-editor
   open="1" flag="1"`) and no generic editor (`plugin-generic-editor
   action="assert" expectOpen="0"`), in `sampler_q7_views` and every other
   `sampler_q7_*` case.
