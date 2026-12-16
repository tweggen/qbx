# app/eventui — CONTRACT

Purpose: the EVENT EDITOR — the piano roll and the widgets around it
(`SEventEditorDock`: toolbar + `SEventTimeRuler` + a view from the kind
registry; `SEventEditorView` + `SPianoRollView`; `SEventTimeAxis`), and the
`SVirtualKeyboardDock`. Proposal 37 P4, design §6.2 and §6.3.

Public headers: app/eventui/*.h

Depends on (engine): tw/core, tw/graph, **tw/events** (the project's
`twTempoMap`, and nothing else — this module never touches a page).
App edges: actions, model, objects/midi, objects/mixer, objects/track,
servicesui, shell (per tools/check_layering.py). It sits at the RANK of
`pluginui`. `servicesui` (mouse-wheel pan/zoom, below) is read-only: `SOpt`
key names and defaults, never a widget from that module.

**It deliberately does NOT depend on `timeline`.** The editor mirrors the
arranger's zoom and scroll, but the wiring lives in the SHELL — the one module
that already sees both — so a 400-line piano roll does not acquire the
4000-line arranger as a dependency. `SMainWindow::linkEventEditorAxis()` is the
whole seam.

Invariants:

1. **Nothing here ever caches an `SLink*`, an `SMidiCut*` or an
   `SMidiSequence*`.** A view holds an index PATH and re-resolves it on every
   use (`SEventEditorView::resolve()`), because any action can destroy a
   selected link — the use-after-destruction class this codebase has been
   burned by. Same rule as timeline inv. 8, same reason.

   **The path is always held WITH ITS ROOT** (QBX-244): `clipRoot_` beside
   `clipPath_`, resolved through `splacements::rootNamed()`, and every action
   a view commits goes through `SEventEditorView::submitForClip()`, which
   stamps that root onto it. `bindClip()` takes a ROOT-QUALIFIED spec
   (`Drums:0,0`) parsed with `parseQualified`; the selection follower and the
   virtual keyboard ask the ACTIVE TAB's root (`activeSelectionRoot()` plus
   `getCurrentSelectionPathsFor()`), never `getCurrentSelectionPaths()`, which
   spells the active list against the master. Until then an event clip inside
   an arrangement could not be opened here at all: index `{0,0}` exists in
   every root, so a master-rooted resolution finds a real clip and edits the
   wrong one. Gate: `arrangement_event_editor.qxa`.
2. **Every edit commits through a P1 verb, ONE action per GESTURE** (timeline
   inv. 3). A drag of N notes is one `set-notes`, not N `add-note`s; a
   quantize is one `quantize-notes`; a CC point is one `set-events`. The batch
   verbs are absolute, so the previous table IS the inverse.

   **AND ONE UNDO STEP PER GESTURE, which this rule did NOT get for free**
   (QBX-203). `set-notes` carries a merge key, `SActionUndoCommand::id()` is
   its hash, and `QUndoStack::push` folds a new command into the one on top
   whenever the keys match — with no gesture and no time boundary, in a layer
   `SActionQueue`'s own tail merge knows nothing about. The key was the CLIP,
   so one action per gesture still became one ENTRY for every gesture on a
   clip: two drags collapsed, one Ctrl+Z took back the whole editing session,
   and a subsequent edit cleared the redo it would have needed. The key is
   gesture-qualified now. A surface that commits ONCE passes no token, gets
   one of its own and stands alone; the ONE surface that submits a stream
   within a single gesture — a held arrow key, which nudges once per
   auto-repeat — passes the same token for the whole hold
   (`SAction::newGesture()`, `event-editor-key repeat=`). QBX-206 found the same
   defect on the fader, the pan knob, the plugin slider, the tempo and the two
   automation keys and moved the token to `SAction`, so this view now USES the
   shared mechanism rather than owning one; the rule it states is unchanged and
   `main/actions/CONTRACT.md` carries the general form.
3. **A live drag never touches the model.** It paints out of `SPianoRollView::
   drag_` and the release DISCARDS that preview and submits the action
   (revert-then-action). There is consequently nothing to roll back when a
   gesture is cancelled — the model was never wrong. Do not "optimise" this
   into a live model write; that is what makes a cancelled drag consistent and
   an undo step singular.
4. **The dock is a SELECTION FOLLOWER and must survive its own commit**
   (timeline inv. 9). `refresh()` hangs off `SProject::arrangementChanged`,
   which every committed action — the editor's own included — ends in; hence
   `updating_`, and hence no `setFocus()` from the refresh path. An audio-clip
   selection CLEARS the editor (`empty=1`) rather than leaving the previous
   MIDI clip on screen: an editor that lags the selection is how a user edits
   the wrong clip.

   That reactive connection is wired exactly ONCE, by
   `SMainWindow::attachEventEditor()` — which a HEADLESS test run never
   calls (`SActionRunner` sets the project straight on `SApplication`), and
   which even the interactive app only wires once a project exists. "Opening"
   the dock must therefore not rely on it alone: `SEventEditorDock::
   showEvent()` re-`refresh()`es whenever the dock actually becomes visible
   (best-effort — a hidden top-level window, which is what a headless run
   leaves `SMainWindow` as, delivers no `QShowEvent` to a still-docked
   child), and `SMainWindow::showEventEditor()` — the ACTIVE, TESTABLE half,
   used by the double-click-opens-the-editor gesture below — always
   `refresh()`es or `bindClip()`s explicitly rather than trusting either
   signal. The double-click handler works BECAUSE of Qt's own delivery
   order: `MouseButtonPress` (which already selects the clip through the
   arranger's ordinary single-click handler) always precedes
   `MouseButtonDblClick` — there is no SECOND press event to rely on — so by
   the time `mouseDoubleClickEvent` asks what is selected, it already is.
5. **`SEventTimeAxis` is the ONE px↔frame conversion**, and it is
   deliberately the SAME arithmetic as `SMVActualView::getXPosOfOffset` /
   `getTimeOf`, integer truncation included (timeline inv. 4). A "nicer"
   conversion here puts the piano roll's notes half a pixel away from the
   arranger's clip that contains them at some zooms. `leftPixels` is a PIXEL
   count (the arranger's `upperLeftX_`), not a frame.
6. **Ticks cross to frames only through the project's `twTempoMap` and the
   clip's own rate** (POSITION_DOMAINS rule 7). `SEventEditorView::frameOfTick`
   / `tickOfFrame` are the only place this module does that arithmetic, and
   `tickOfFrame` goes through `SMidiCut::timelineToSourceExact` so a round trip
   lands where `resize-clip`'s slip arithmetic would put it.
7. **One grid parser.** A division ("1/16", "1/8t") is parsed by
   `SQuantizeNotesAction::gridTicks()` — the same function `quantize-notes
   grid=` and (since P4) the arranger's `SSnapSpec` use. Three spellings of
   "an eighth-note triplet" is three chances to disagree.
8. **The kind REGISTRY is a static initializer** (`SEventEditorRegistry`,
   `SPianoRollView`'s `s_reg_pianoroll`), which is why `app_ui` must stay an
   OBJECT library — a STATIC one drops it silently and the dock comes up with
   no editor at all. Adding a tracker grid or a score view is a new file plus
   one registration; the dock never learns which view it is showing.
9. **The piano roll is ONE widget with three BANDS** (note grid / velocity /
   CC lanes), not three sibling widgets. Every band shares the one time axis
   and must stay column-aligned with the ruler and with the arranger above it;
   three layouts is exactly how that alignment drifts. `bandAt(y)` is the
   dispatch, and it is what makes `drag-note lane="velocity"` drive the same
   handlers a pointer does.
10. **The virtual keyboard must not steal Space.** Space is the transport,
    everywhere, always: an unmapped key is `ignore()`d so it reaches the
    shell's shortcut. Auto-repeat is dropped too — a held key is one note.
11. A gesture verb resizes the widget it drives before synthesising events
    (`SPianoRollView::tkDragNote`). A headless run never SHOWS the dock, so
    the view has whatever size the layout last gave it; the handlers work off
    the axis rather than off screen geometry, so growing it changes nothing
    but the hit-testable area. Same trick as `SStdMixerView::dragClipEdge`.

How to test: `piano_roll_edits.qxa` (virtual-key, the move / transpose /
resize / velocity-lane drags, each with an explicit `<undo count="1"/>` and
the prior assertion, plus the no-clip rejection), `event_editor_dock.qxa`
(the dock's `describe()`, the selection-follower clear on an audio clip, the
kind registry, quantize-from-the-toolbar, and PNG grabs of the piano roll and
the empty state), `event_editor_open.qxa` (double-click on an EVENT clip opens
the dock through the REAL gesture, the fixed 6 px row height, and the vertical
key scrollbar reaching both ends of 0-127), `action_roundtrip_test` rows for
`virtual-key` / `drag-note` / `scroll-event-editor-keys` / `double-click-clip`
/ `assert-event-editor` / `event-editor-double-click`, and
`event_editor_delete.qxa` (invariant 19).

Known debt:
- **CC lanes are draw-one-point, not curve editing.** A press in a CC lane
  sets one controller value at the snapped tick through `set-events`; there is
  no line tool, no ramp, no selection. Curve drawing arrives with the
  automation UI (proposal 37 P6), which needs the same gestures.
- **Zoom exists on both axes now, but only through the wheel (mouse-wheel
  pan/zoom follow-up).** Horizontal zoom goes through the shared
  `SEventTimeAxis` (invariant 5); vertical zoom changes
  `SPianoRollView::keyHeight_` (default 6 px, was a FIXED constant before
  this) the same way the arranger's Ctrl+wheel changes track height. Neither
  has a dedicated numeric control (a spinbox, a toolbar zoom slider) and
  neither PERSISTS: a rebuilt `SPianoRollView` (switching editor kind and
  back) starts `keyHeight_` at the 6 px default again, and the axis is
  whatever the arranger last pushed if linked. A per-view, persisted zoom
  setting is still later work.
- The `SStepGridView` (tracker) and score kinds named in design §6.2 are not
  built; the registry exists so they are additions rather than surgery.

12. **The virtual keyboard PLAYS as well as writes** (proposal 21 L2, design
    D9). `holdNote`/`releaseNote` send note-on/note-off on the computer
    keyboard's in-process MIDI port, which a live-armed instrument track hears
    exactly as it hears hardware; `pressNote` still writes at the locator. A
    mouse or key press does BOTH, in that order, and a `pressNote` that fails
    (no clip selected) must not stop the note from sounding.

    They go through `SApplication::keyboardNoteOn/Off`, NOT through
    `tw/devices`: this module's engine budget is `core`, `graph` and `events`
    (tools/check_layering.py), and routing the two calls through the shell is
    the same arrangement the arranger's zoom uses.

    EVERY exit from a key must release it - key-up, mouse-up and focus-out -
    or a note sounds forever. Auto-repeat is refused on BOTH edges: X11
    delivers a release before every repeated press, so a repeat read as a
    finger coming off the key would stutter the note.

13. **`SPianoRollView::wheelEvent` matches `SMVActualView::applyWheel`'s
    default gesture mapping and per-notch feel byte-for-byte** (mouse-wheel
    pan/zoom follow-up), through the piano roll's OWN `SOpt::Event*` keys
    (`main/servicesui/soptions.h`) — never the arranger's `SOpt::Wheel*` ones
    — so the two views can be retuned independently but open with the exact
    same behaviour. Plain wheel scrolls `keyScroll_` (the note grid's key
    rows); Shift+wheel pans the shared `SEventTimeAxis`; Ctrl and Ctrl+Shift
    zoom it (horizontal) or `keyHeight_` (vertical) — `SOpt::WheelAction` and
    its four values are reused verbatim, only the KEYS differ. The macOS
    accessibility-zoom early-out (physical Ctrl == `Qt::MetaModifier`) and the
    trackpad X→Y swap are duplicated from `sstdmixerview.cpp` rather than
    shared, because `eventui` may not depend on `timeline` (see "App edges"
    above) — a change to one must be checked against the other by eye.
    `main/servicesui/src/soptionsdialog.cpp`'s "Event Editor" page is the
    config UI, built/loaded/applied exactly like the arranger's "Mouse
    navigation" page. **No headless gate exists for either the piano roll's
    OWN wheel gestures or the options page** (no verb drives a synthetic
    wheel event into `SPianoRollView` specifically, and no verb builds the
    Options dialog off screen the way `assert-midi-options` does for the MIDI
    page) — hand-verified only. (AC-g1 since added `wheel-scroll`, a real
    `QWheelEvent` into the ARRANGER canvas, `SMVActualView` — a different
    widget, in `app/timeline`; it does not reach this module at all.)

14. **Ctrl-drag on a note BODY copies it (AC-a2), and only the copies end up
    selected.** `DragKind::Copy` is a distinct kind from `Move`: `previewNotes()`
    APPENDS a new `SEvent` per dragged note rather than mutating the original
    in place — the whole point of a copy is that the original stays exactly
    where it was. A Ctrl press that never crosses `QApplication::
    startDragDistance()` is still a plain TOGGLE (deferred from press to
    release, checked in `commitDrag()`), exactly as a Ctrl-click behaved
    before this gesture existed — `piano_roll_edits.qxa`'s plain-click path is
    untouched. A copy whose computed address exactly equals its source
    (e.g. a drag that crossed the pixel threshold but snapped back to the
    start) is REFUSED rather than produced, since `idStr()` cannot tell it
    apart from the original. Ctrl on an EDGE stays a resize; Ctrl on the
    velocity/CC lanes is unchanged. Gate: `note_copy_drag.qxa`.
15. **Ctrl/Cmd-A selects every note of the bound clip (AC-a3), through a
    `QEvent::ShortcutOverride` this view accepts in `event()` before the shell's
    window-level "Select All" `QAction` can claim the keystroke.** Accepting the
    override is what routes the ordinary `QKeyEvent` into `keyPressEvent()`
    instead — the same technique a `QLineEdit` already relies on for its own
    Ctrl-A. View state only (like every other selection change in this file);
    nothing here is undoable. **Not gated headlessly**: `QApplication::
    focusWidget()` is always null in a `--test-case` run (the main window is
    never shown), so `select-all` (main/testkit, driving
    `SMainWindow::sendSelectAllShortcut()`) can only ever exercise the SHELL's
    default (arranger) branch in a script — see `select_all_scope.qxa`, which
    gates that branch's per-tab independence instead. This view's own branch
    is reviewed, production code, hand-verification-only.
16. **Ctrl/Cmd-Shift-A clears THIS view's own note selection (issue f,
    2026-08-23), through the SAME `event()`/`keyPressEvent()` fork invariant 15
    describes** — `hasPrimaryMod()` only tests the Ctrl bit, so the
    `QEvent::ShortcutOverride` accept already covered Shift held or not; the
    fix is `keyPressEvent()` branching on `ev->modifiers() & Qt::ShiftModifier`
    to clear `selected_` instead of filling it. View state only, like every
    other selection change in this file; nothing to undo. Deliberately does
    NOT touch the arranger's clip selection — it is a different `SAction`
    entirely (`SClearSelectionAction`, reached only through
    `SMainWindow::deselectAllInActiveArranger()` when nothing claims the
    override). Same gap as invariant 15: `select-all`'s twin, `deselect-all`,
    can only reach the SHELL's arranger branch headlessly
    (`deselect_all_scope.qxa`); this view's own branch is
    hand-verification-only, for the identical `QApplication::focusWidget()`
    reason.
17. **`previewNotes()`'s `touchedIds` out-parameter is the ONLY source of truth
    for "which notes did this gesture actually move" (fixed 2026-08-23).**
    `commitDrag()`'s shared Move/Resize/Velocity tail used to derive the
    post-drag selection from `wholeSelection || id == done.anchor` evaluated
    over EVERY note in the clip — and `wholeSelection` (`selected_.contains(
    done.anchor)`) is true for essentially every drag, because
    `mousePressEvent()` already selects the grabbed note (or leaves an
    existing multi-selection alone) before any drag begins. Once true, that
    condition is constant-TRUE, so every drag — a Resize most visibly, since
    `idStr()` is `(tick,key,channel)` and a resize changes none of them, but a
    plain Move and a velocity-lane drag carried the identical defect — left
    THE WHOLE CLIP selected on release. `previewNotes()` now fills
    `touchedIds` with the POST-mutation `idStr()` of every note its own
    predicate actually touches, in the SAME loop that mutates it (mirroring
    `nudgeSelection()`'s `moved.insert(idStr(e))`, which never had this bug);
    `commitDrag()` seeds `keep` from that set instead of re-deriving
    membership. Gate: `note_resize_selection.qxa` (new) — resize one note among
    several, move one, velocity-drag one, and a real multi-note group move
    built the way `note_copy_drag.qxa`'s own Ctrl-toggle is, asserting
    `selection=N` through `assert-event-editor` at every step. Watched failing
    on the pre-fix binary: the very first assertion (`selection="1"` after
    resizing ONE of three notes) read `selection=3`.
18. **"Q" quantizes the bound clip to the toolbar's current grid (issue e,
    2026-08-23), scoped to `SEventEditorDock` via `Qt::WidgetWithChildrenShort
    cut`.** A bare, window-wide `Key_Q` would collide with the virtual
    keyboard's OWN Q = note-12 binding (`svirtualkeyboarddock.cpp:36`), so the
    shortcut is a `QAction` added to the dock itself (`buildUi()`), not a
    window-level menu entry — it fires only while the dock (or a child, the
    piano roll included) has focus, and `SPianoRollView::keyPressEvent()`'s
    `default: ignore()` is what lets an unhandled key bubble up here from the
    view. It runs the identical `SQuantizeNotesAction` the Quantize button
    submits (`onQuantizeClicked()`), one undo step. Discoverable from the
    button's own tooltip ("… — Q"), per this repo's convention of putting a
    shortcut where the control it duplicates already is, rather than only in
    a menu. **Not gated headlessly**, for the same `QApplication::
    focusWidget()` reason as invariants 15/16 — there is no verb that builds
    the event editor dock WITH FOCUS and sends it a bare `Q`; verified by
    review that the WidgetWithChildrenShortcut scope is the one other Q-owning
    dock in this app (the virtual keyboard) cannot be shadowed by, and that
    the shortcut and the button call the SAME slot so there is only one
    behaviour to verify.
19. **No modes: Delete/Backspace remove notes, a double-click creates one
    (QBX-221).** The Select / Draw / Erase tool buttons are gone, and with them
    `SEventEditorView::Tool` and `describe()`'s `tool=` field. A press selects,
    moves or resizes; a DOUBLE-click on EMPTY note grid creates a note there
    (snapped, one grid division, selected, one `add-note`) — on a note or in a
    lane it is a second press, which is QWidget's own default.

    **Delete and Backspace belong to the editor while the focus is anywhere in
    it, and never reach the clip.** The arranger's "Remove sample" binds both
    keys as a WINDOW shortcut, and Qt fires a window shortcut BEFORE any
    `keyPressEvent` unless the focus widget or an ancestor accepts the
    `ShortcutOverride`: Delete in the editor used to remove the clip being
    edited. `SEventEditorDock::event()` accepts the override for the bare
    keys (Shift allowed; Ctrl/Alt/Meta left alone), which covers every
    focusable child of the dock since a `ShortcutOverride` propagates to the
    parents; `keyPressEvent()` hands a key a toolbar child did not use on to
    the view. The view CONSUMES both keys even with nothing selected, and the
    dock's forward carries a re-entrancy guard — two further lines behind the
    override that no case can tell apart, recorded as such in
    `event_editor_delete.qxa`'s header.

    Gated through the SHORTCUT MAP, not around it: `event-editor-key`
    (`SPianoRollView::tkPressKey`) now offers every press as a
    `ShortcutOverride` first and, when nobody accepts it, fires the enabled
    window `QAction` that binds the key instead of delivering the press —
    `shortcutThatWouldWin()` approximates Qt's private matcher by enabled
    state, window and context, and deliberately ignores visibility because a
    headless run never shows the window. Sabotaging the dock's override fails
    the case with the clip gone; the same sabotage with the old direct-send
    seam passes, which is how the defect went unseen. The forward from a
    toolbar child is hand-verification only (the seam presses keys on the view).

20. **The editor scrolls horizontally: a scroll bar, and auto-scroll under a
    drag (QBX-216).** `SEventEditorDock` puts a horizontal `QScrollBar` under
    the view, inset by the keyboard column like the ruler. Its value IS the
    shared `SEventTimeAxis`'s `leftPixels`, so it moves the ruler and every
    band at once; linked, the arranger's next scroll overrides it exactly as
    it overrides a Shift+wheel pan (the link stays one-way). The range covers
    the bound clip's end plus a quarter page, and never less than where the
    axis already is, so a linked arranger scrolled past the clip cannot make
    the bar jump and drag the axis back. `syncHScroll()` re-derives it on
    every `axisChanged`, bind, refresh, kind switch and resize.

    **Auto-scroll:** while a MOVE, COPY, RESIZE or MARQUEE drag is past an
    edge of the note grid (`timeLeft()`/`timeRight()` horizontally; above or
    below the grid for everything but a resize), a 30 ms timer runs
    `autoScrollStep()`: it pans the axis (or scrolls the key rows) toward the
    pointer, faster the further out it is, and moves `drag_.press` WITH the
    content. That last part is load-bearing: the press is in widget pixels,
    so without it a move would not follow the scroll at all (its delta is
    `tick(cur) - tick(press)`, and both shift together) and a marquee would
    start in the wrong place. A velocity or CC drag never scrolls.

    `SMainWindow::linkEventEditorAxis()` now re-seeds the axis only for a NEW
    arranger content view. Every test seam calls it, and the old
    unconditional re-seed threw away the editor's own scroll between two
    actions, which the app never does.

    Gated by `event_editor_hscroll.qxa` through `scroll-event-editor-time`
    and `drag-note-past-edge`; seven sabotages bite (no pan, press anchor not
    moved, a move that does not arm the timer, no key scroll, the bar not
    wired to the axis, a range that ignores the clip, the re-seed on every
    call). The 30 ms timer itself is the one piece the seam replaces with
    direct steps; that it is ARMED by the real move is gated.

21. **A CC lane runs 0..127; the velocity lane runs 1..127 (QBX-342).** Two
    clamps in `spianorollview.cpp`, never one: `clampVel()` for a note
    velocity (a MIDI 1.0 Note On at 0 is a note-off, and Nassau stores no
    velocity 0 meaning "play", QBX-337) and `clampCc()` for a controller
    value, where 0 is sustain off, a mod wheel at rest, CC7 silence. The CC
    lane used to share `clampVel()`, so 0 could not be drawn. The raw value
    is `127 * (laneFloor - y) / laneHeight`, so the lane's lowest row reads
    one pixel's worth (3.2 for a CC lane, 2.6 for velocity) and 0 comes only
    from a release ON or below the floor - a drag down past the lane's bottom
    edge; 127 is the top row.

    Gated by `piano_roll_cc_zero.qxa` through `draw-cc` (which shows the lane
    through the dock's own CC combo and "Lane" button, so only the
    controllers the combo offers are reachable) and `drag-note
    lane="velocity" toValue="0"`. Neither seam clamps its target - a seam
    that did would pass a sabotaged handler - and both read the stored table
    through a save as well as the snapshot, because QBX-341 floors a
    NoteOn's velocity where the snapshot is built.

22. **The playhead is a vertical line at the HEARD position, and the editor
    never scrolls to follow it (QBX-433; the author's rules
    at-the-playhead-means-heard-position and
    event-editor-playhead-line-no-follow).** `SEventEditorView::playhead()`
    is the ONE function: `SPianoRollView::paintEvent()` draws the line from
    it and `assert-piano-roll-playhead` reads it, so the seam cannot report a
    line the paint does not draw. Its source is
    `SApplication::drawnPlayheadPos()`, the function the arranger's cursor
    reads (`SMVActualView::localPlayhead`), with the QBX-424 hold at Play
    and settle at Stop inside it - never the raw locator, which leads what is
    heard by out + D, and never a recomputation of out + D here. In an
    arrangement root the master frame is walked down with
    `splayhead::derivedPos`, the walk the arrangement tab's cursor takes,
    and while the root is not heard the line RESTS where it was last heard
    (`parkedFrame_`). The frame goes through `SEventTimeAxis::xOfFrame`
    (inv. 5) plus `timeLeft()`, the same chain as every note.

    What it shows, decided here and stated in the PR: stopped, the line is
    at the locator (the arranger's cursor while stopped). It is drawn in the
    arranger's cursor green, BRIGHT exactly when the edited clip is under it
    in a root that is heard (`bright = sounding && inClip`), DIMMED
    otherwise - outside the clip's span, or the root not sounding - and
    never hidden for being outside the clip, because the editor's axis is
    the timeline and the line still says where the transport is. Off the
    visible time span it is simply not drawn; no code here moves the axis
    for it. Only the shell's link to the arranger moves the view (inv. 20).

    The repaint is the base view's own: `globalLocatorMoved` (every advance
    and every locate) and `SApplication::transportRunningChanged` (the Play /
    Stop edge, which under the hold and settle moves no drawn position)
    invalidate the old and the new 3 px column, as the arranger does; the
    seam's `moves` counts those column changes. Gate:
    `piano_roll_playhead.qxa` on a monitored latent chain (D = 46976,
    out + D = 48000): stopped in and out of the clip, the hold at Play
    (`frame=96000`), `lag=48000` and a growing frame while playing, the
    settle at Stop, an arrangement root's derived and resting frame, and the
    line leaving the view without the view following. Not gated: the pixels
    (a `--test-case` run never shows the dock) and the two greens, which are
    hand-checked.

23. **The keys light in two shades: INPUT while the note is held on the
    EDITED TRACK's MIDI input, PLAYBACK while the edited clip sounds it at
    the heard playhead (QBX-432; the author's rule
    piano-roll-lit-keys-input-and-playback).** `SPianoRollView::litKeys()`
    is the ONE function the paint and `assert-piano-roll-keys` read.

    INPUT comes from `SMidiInputHeldKeys` (shell): a private sink of the
    track's input port's `SMidiInputHub` fan-out, acquired with the TRACK's
    channel as the fan-out's own mask - the same consumer pattern as the
    NassauDigital editor's hand-selection tap and the shell's key taps, so
    the hub's interface did not change. The edited track is the lane that
    holds the bound placement, re-resolved from the path (inv. 1) on every
    `refresh()` and on `liveLanesMayHaveChanged` / `midiInputPortsChanged`.
    A device port, the computer keyboard's `keyboard` port (the virtual
    keyboard plays through it, inv. 12) and the capture port are all ports;
    another track's input never lights a key here. `markAuditionKey()` is
    how the keyboard audition (inv. 24) lights its key: it holds a key
    LOCALLY, merged into the input shade, because an audition plays the
    instrument directly and never reaches the track's input port.

    PLAYBACK is `SEventEditorView::soundingKeys()` at `playhead()`, the
    line's own frame: a one-clip `twEventClipSet` keyed and resolved exactly
    as `STrack` inserts an event placement into its own clip set (the set the
    instrument slot and the MIDI-out pump collect), collected over one frame
    - its chase notes, with a note-on or note-off at the frame itself on top.
    So it is the PLAYBACK WALK, not a second reading of the note table: the
    key is the one HEARD, the clip's transpose included, and nothing sounds
    while stopped or while the root is not heard. The view repaints when the
    sounding set changes under the line's own signals (inv. 22); the seam's
    `shown` is that set.

    The shades are fixed, like the rest of this view's palette: amber
    (255,170,40) for input, blue (60,170,255) for playback, distinct in hue
    from each other and from the white and black keys; a C label on either
    is drawn in near-black at above 7:1. A key lit both ways shows input on
    the left half and playback on the right; the grid row of a lit key is
    tinted in its shade at low alpha so its notes are easy to find. Gate:
    `piano_roll_lit_keys.qxa`. Not gated: the pixels and the shades'
    readability (hand checks), and a HARDWARE port (the capture port stands
    in for it).

24. **A press on the key column SOUNDS the key, on the instrument of the
    track that owns the EDITED clip (QBX-434; the author's rules
    piano-roll-keyboard-audition-live-hold, piano-roll-audition-velocity-96,
    piano-roll-audition-channel-is-draw-channel).** Press is note-on,
    release note-off, at velocity 96 on `drawChannel()` (0, the channel a
    double-click draws on), through `SKeyAudition` (shell inv. 101), which
    finds what the clip's notes play on under PLAYBACK routing: the slot-0
    instrument `sliveplan::midiConsumerFor` names - the edited track's own,
    or the folder it bubbles its events up to - and every MIDI out on the
    same route, remapped to its `midiOutChannel`. Never the selection, never
    the arm target, never the computer keyboard's port.

    ONE KEY PER POINTER. The mouse drags along the column as a GLISSANDO -
    note-off on the old key, then note-on on the new - and each touch point
    holds its own key, so a chord is several fingers
    (`WA_AcceptTouchEvents`; a TouchBegin with no point on the column is
    ignored, so Qt synthesises the mouse events every other gesture here is
    built on). Only the note-grid band's column plays; the velocity and CC
    labels do not.

    EVERY EXIT RELEASES, the virtual keyboard's rule (inv. 12):
    `releaseAudition()` runs on mouse-up and touch end or cancel, on
    focus-out, on hide, from `setClip()` for a DIFFERENT clip, from the
    dock's kind switch, from `SMainWindow::onEventEditorVisibility(false)`
    (the dock closed or tabbed away) and from the view's destructor; a track
    removed from the project and a document boundary are SKeyAudition's own
    (`keyReleased` takes the light down).

    The key LIGHTS in the input shade through `markAuditionKey()` (inv. 23)
    whether or not anything sounds; with nothing to sound it (no instrument
    and no MIDI out on the route) the status bar says why
    (`SKeyAudition::hint`, the author's decision on design point 3) and the
    column stays usable.

    Gates: `piano_roll_audition.qxa` (stopped: the hold, the light, velocity
    96 at the closed form after the press and silence after the release, the
    hold gone after the tail; a glissando and a three-finger chord; MIDI out
    on channel 2 at 96 and an instrument plus a MIDI out; no target and a
    folder instrument; focus-out, a clip switch, the editor closing, the
    track deleted and the project closed, each while held; an armed track
    taking the note with no hold; D unchanged by a hold),
    `piano_roll_audition_play.qxa` (while playing),
    `piano_roll_audition_record.qxa` (while recording). `piano-roll-key`
    sends REAL mouse events; a touch point is handed to the handler the
    QEvent::Touch* events reach, because a synthetic QTouchEvent needs a
    registered touch device. Not gated: the QTouchEvent unpacking itself, the
    editor-kind switch (one kind is registered, so `setKind` never switches
    in a case), the dock's `visibilityChanged` connection (a headless run
    never shows the dock; the seam calls the handler it is connected to),
    and the status-bar text on screen - hand checks: a mouse glissando, a
    touch chord on a touchscreen, an audition while playing on a latent
    chain.
