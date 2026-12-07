# app/samplerui — CONTRACT

Purpose: NassauDigital's EDITOR — one window per instance with four
fixed-size views (Key, Pad, Map, Zone), the hand-selection tap, the XML
command pane and the drop target (proposal 56 §4.11, milestone Q7;
nassau-digital `docs/DESIGN.md` §7, §9.3, §13 "Settled on 2026-11-03,
editor"; QBX-279).

Public headers: app/samplerui/*.h

Depends on (engine): tw/core, tw/graph, **tw/devices** (the `MidiInFanout`
sink of the hand-selection tap), **tw/sampler** (`twSamplerProgramModel`'s
readers and parameter ranges, which the views draw and the knobs span),
tw/plugins, tw/events (declared with the slice, proposal 56 §4.4). App edges:
actions, media, model, objects/sampler, objects/track, pluginui, shell (per
`tools/check_layering.py`; `media` since QBX-378, for plan 38's copier and
`smedia::kAudio`, invariant 19). It sits at the RANK of `pluginui` and `eventui`.

* `pluginui` because it REGISTERS into pluginui's app-editor registry
  (`spluginappeditors.h`); pluginui never names this module.
* `shell` for `SApplication` (submit, the MIDI input hub) and
  `ssamplerwiring` (`slotHostsNassauDigital`, `programOf`,
  `newInstanceView`): the uid test, the program lookup and the per-user
  default view each have ONE reader, and it is the shell's.
* Not `servicesui`: the default view's `SOpt` key is read by the shell. The
  testkit reaches this module (`testkit -> samplerui`) for its three verbs.

Files: `ssamplereditor.h` (the window, its registry, the tap, the seams),
`ssamplerviews.h` (the four views), `ssamplerxmlpane.h` (the pane),
`ssamplerzones.h` (what the views draw, as pure functions over the program).

## Invariants

1. **ONE WINDOW PER INSTANCE, NOT A DOCK, OPENED FROM THE FX STRIP.** The
   window registers into pluginui's app-editor registry by the NassauDigital
   uid from a static initializer; the strip's Edit (button, double-click, row
   menu) consults the registry first (pluginui CONTRACT, "The app-editor
   registry"). The window is keyed by SLOT in a module-level registry and is
   owned by the strip's `window()` (the main window), never by the strip,
   which is deleted on every track switch. It is a top-level **`Qt::Tool`**
   window (QBX-289; it was a plain `Qt::Window`): on macOS an owned plain
   window is not kept above its owner and does not join a full-screen Space,
   so a click in a full-screen main window — the Extern file list, where an
   asset drop starts — buried the editor and the drop had no target. A tool
   window is an NSPanel there (floats above the app's windows, joins the
   Space, hides while the app is inactive); on Windows and X11 an owned tool
   window stays above its owner. Gated as `windowType=tool` in
   `sampler_q7_views`; that it floats is the author's hand check on macOS.

2. **NO CACHED ADDRESS.** The window holds the TRACK and the SLOT
   (`QPointer`s). Every submit derives `trackPath` — qualified by the root that
   holds the track, `splacements::specOf` — and `slotIndex` afresh; both are
   positions that move under a window that outlives the strip (the native
   editor's rule). An empty answer (the track left the project) refuses the
   submit with a reason. The slot going away closes the window
   (`SPluginSlot::slotDestroying`).

3. **THE `editorOpen` FLAG IS KEPT HERE**, by the native editor's rule: set
   when the window opens (before any show, so a headless open is right),
   cleared in `closeEvent`. A project saved with the editor open says so, and
   `restoreOpenEditors()` reopens it (not under `--test-case`).

4. **CLOSED MEANS DEAD, BEFORE THE DEFERRED DELETE.** `WA_DeleteOnClose`
   deletes through `deleteLater`, which a `--test-case` run may never deliver.
   `closeEvent` therefore leaves the registry at once, disconnects every
   project, program and application signal, releases the tap and sets
   `closed_`, which `refresh()` and `syncTap()` honour. Measured: without it a
   closed window re-acquired its tap on the next `arrangementChanged` and kept
   selecting zones from the device input.

5. **FOUR VIEWS AT FIXED SIZES** (DESIGN §7): Key 896×144, Pad 392×432, Map
   808×416, Zone 760×400, each `setFixedSize` in its constructor. The stack is
   pinned to the CURRENT page's size (a `QStackedWidget` otherwise takes its
   largest page) and the window's layout is `SetFixedSize`, so the window is
   exactly as large as the view shown plus the pane. Drawn in the application
   palette (the app theme sets it); the velocity gap in `BrightText`.

6. **THE VIEW IS THE INSTANCE'S, AND A SWITCH IS `set-sampler-view`.** The
   view buttons submit the verb (undoable, saved with the instance); the
   window follows the program's `viewChanged`, so an undo or a script moves
   it too. An instance with no program object yet shows the per-user default
   (`ssamplerwiring::newInstanceView`, `SOpt::SamplerDefaultView`, default
   `key`); the resolver gives a program object it CREATES the same view.

7. **KEY, PAD AND MAP DISPLAY AND SELECT; THE ZONE MENU AND THE EDGE DRAG
   ARE THE EXCEPTIONS** (the author, 2026-11-03; amended by proposal 57 Z2,
   QBX-338, the author's answers of 2026-11-29 and 2026-11-30, and by the
   author's decision of 2026-12-06, QBX-379). A press on the Key view
   selects the zones covering the key, on the Map view the zones whose
   rectangle holds (key, velocity): one `select-zones mode="replace"` each,
   undoable (the scripted verb's rule). A pad press is `set-sampler-view
   padBank pad`; a bank button the same, keeping the pad when it exists in the
   new bank and falling back to pad 0 when it does not (bank F's pads 12..15
   have no key without a `<Pads>` row). *Since QBX-393 (item 22) a press on
   a Key-view key or a pad that a zone covers ARMS a sound drag, so that
   click's selection comes on RELEASE; a drag submits one
   `exchange-zone-keys` instead, the third exception below.*
   **The exceptions: a right-click on the Key, Map or Zone view opens the zone
   menu**, which adds and deletes zones, **and a left press on a zone's EDGE
   in the Key or Map view drags it** (item 20; QBX-280 is absorbed there): the
   Key view's low and high edges and root-key marker, the Map view's key and
   velocity edges, ONE `set-zone` per drag. A press on an edge starts the
   drag INSTEAD of the selection; a press anywhere else selects as above.
   **And a key or pad dragged onto another exchanges the two sounds** (item
   22, QBX-393; objects/sampler 48): ONE `exchange-zone-keys` per drag.
   Nothing else in Key, Pad or Map writes. The Pad view has no menu (the
   author, 2026-11-30, plan 57 §7 q3).
   * The view resolves the click with its OWN hit test (`menuTargetAt`): the
     clicked key (Key, Map; none on the Zone view or outside the Map grid) and
     the zones under it, the same answer a left click there selects.
   * A right-click on a zone that is NOT selected selects it first, with that
     left click's `select-zones` (its own undo step), so Delete deletes what
     was pointed at; on zones already selected, or on no zone, the selection
     is kept (the author, 2026-11-30, §7 q2).
   * ONE BUILDER, `SSamplerEditor::buildZoneMenu( view, key, vel )`, shown
     with `popup()` (never `exec()`). Its two items call what the top bar
     calls: **New zone** `newZone( key )` (invariant 16's rule 3 is this key),
     labelled `New zone C3–G3` / `New zone E3` from `newZoneRange( key )`;
     **Delete** `deleteZones()`, labelled `Delete zone 7` / `Delete 3 zones`.
     A refused item is greyed and its label carries the reason after ` — `.
     The labels are re-read on every refresh and tap poll while the menu is
     open, so a key played with it open re-labels New zone with what it would
     now make.
   *Proposal 57 Z1 (QBX-331) adds the TOP BAR's New zone and Delete zone
   buttons and the WINDOW's Delete/Backspace action (invariants 16–18); they
   live outside Key, Pad and Map. A DROP on Key, Pad or Map writes too, as it
   always has (invariant 14: a media-browser row; invariant 19, QBX-378: an
   audio file from outside), and its new zone takes the drop rule's range,
   not invariant 16's.*

8. **WHAT A VIEW DRAWS IS `ssamplerzones`, AND SO IS WHAT `describe()`
   REPORTS.** Every value comes from `twSamplerProgramModel::value()` (the
   core's text, parsed with the C locale). THE VELOCITY GAP (DESIGN §2): the
   velocities of `[zone.velLo, zone.velHi]` outside the window of every layer
   THAT HAS A SAMPLE, the window clamped into the zone's; a zone with no layer
   is one gap. **A layer with no sample (an empty `src`) closes no gap**: it
   plays nothing, like a velocity no layer covers (the author, 2026-11-30,
   proposal 57 §7 q5); a linked asset (`src` `link:<n>`) is a sample. So New
   zone's empty layer is hatched until a sample is dropped on it or an asset
   linked. This is what the view MARKS; what plays is unchanged. The Map view
   hatches each gap across its zone's keys; it never invents a fill.

9. **THE ZONE VIEW'S KNOBS ARE THE EDITING SURFACE.** Rows Amp (level, pan,
   tune), Drive (drive, driveMix), Filter (cutoff, resonance,
   filterEnvAmount, filterKeyTrack), Envelope (attack, hold, decay, sustain,
   release), Layers (level, tune, pan of layers 1..4), and the zone's Choke
   group in the Amp row's spare columns (QBX-352: `choke`, an Int 0..127, one
   step per group, 0 shown as "Off"; appended LAST to the `knobs=` describe
   field). A knob is a `QDial` of
   1000 steps (an Int with a smaller range: one step per value) over the
   parameter's range in the CORE'S table (`twSamplerProgramModel::paramRange`;
   cutoff on a log scale), so a value lands on the nearest step. The view shows
   the FIRST selected zone; a zone knob submits `set-zone zones="<every
   selected zone>"` (DESIGN §2.1's "the selected zones"), a layer knob
   `set-layer layer="<that layer of the shown zone>"`, always ABSOLUTE (`=`
   prefix). A knob with nothing to edit (no zone selected, a layer the zone
   lacks) is disabled.

10. **ONE KNOB DRAG IS ONE UNDO STEP.** The dial's `sliderPressed` mints a
    gesture token (`SAction::newGesture`), `sliderReleased` drops it, and every
    action of the drag is stamped with it; `set-zone` / `set-layer` merge on
    it (objects/sampler `SSetSamplerValuesAction::mergeKey`/`mergeWith`). A move
    with no press (a wheel notch, a key step) carries no token and is a step of
    its own (QBX-206's default).

11. **HAND SELECTION IS THE WINDOW'S OWN TAP, AND NOT AN UNDO STEP** (A12;
    the author's answers of 2026-11-03). While the window is open and the
    track's input is MIDI, it holds ONE sink of that port's `MidiInFanout`
    (`SMidiInputHub::fanoutFor`), with the input's channel mask: a second
    private ring, so the engine's live source and the shell's key taps keep
    theirs. It follows the track's input (`arrangementChanged`,
    `liveLanesMayHaveChanged`) and is released on close; a re-acquired sink is
    empty, so a note played while the window was closed selects nothing. A
    10 ms poll drains it: a note-on with velocity > 0 starts a new chord when
    no key was held, else joins it; a note-off or a velocity-0 note-on releases.
    The selection is every zone covering a key of the chord
    (`zonesCoveringKey`, the core's), each once, in the order the keys came, set
    DIRECTLY with `SSamplerProgram::setSelection` — not `select-zones`, so no
    undo step — and it stays after the keys are released, until another key
    is held. A chord whose keys cover no zone leaves an empty selection. Not
    saved (objects/sampler's rule for the selection).

12. **THE XML PANE APPLIES ONE VERB AS ONE SUBMIT.** The text must be ONE
    element (two are a parse error, and refused); the verb must be one of the
    instrument's (`SSamplerXmlPane::verbs()`: the twelve forward verbs, not the
    inverse forms); every attribute must be one the verb declares
    (`knownAttributes()`); `trackPath` and `slotIndex` are filled in when the
    element leaves them out (DESIGN §9.3) and taken as written when it does
    not. The action is built through the registry and `readXml` (the same path
    a `.qxa` takes) and submitted once, so one undo step; a refusal — by the
    pane or by the verb (the history's rejection count moved) — says why in
    the status line and adds no step.

13. **COMPLETION IS ONE ROUTINE OVER THE DECLARED ATTRIBUTES.**
    `completionsAt(text, cursor)`: right after `<`, the instrument's verbs;
    inside a tag after a blank, outside a quoted value, the verb's
    `knownAttributes()` minus `trackPath`, `slotIndex`, `gesture` and what the
    tag already has, filtered by the name being typed. Typing fills the
    completer's model from it (the popup shows only on a visible pane);
    accepting replaces the typed prefix — a verb followed by a blank, an
    attribute followed by `=""` with the cursor between the quotes.

14. **A DROP RESOLVES ITS TARGET IN THE VIEW, THEN ONE SUBMIT.** A view takes
    `application/x-smaragd-resource` and hit-tests the position itself: a key
    (Key view, empty Map grid), a pad's key (Pad view), a zone (a Map
    rectangle, the Zone view's zone). The rule (`SSamplerEditor::dropOn`, the
    simplest reading of DESIGN §9.3, mirroring §7's pad landing): a zone's
    layer 1 takes the source (`set-layer src`), a zone with no layer gets one
    (`add-layer`); a key's ONE covering zone is that zone; no covering zone,
    a new zone (`add-zone`) over the run of FREE keys around the key inside
    its octave (C..B, MIDI octave = key / 12), stopping before any key a zone
    covers, so it may be one key; rootKey is the key dropped on
    (`SSamplerEditor::dropZoneRange`; the author, 2026-12-06, QBX-378, which
    replaced the one-key zone for browser rows and outside files alike;
    velocity as `add-zone` defaults, 1..127); more than one, REFUSED with the
    zones named. `file:<path>` comes INTO THE PROJECT first (QBX-380,
    item 19 below, objects/sampler CONTRACT 46): copied into `media/`, or
    in place when inside the project folder, the src naming it
    project-relative (untitled: where it lies, absolute); `asset:<name>`
    links the asset, which only `set-layer` can do, so a new zone or layer for
    an asset is ONE `SCompositeAction` (the add with an explicit id from
    `nextId`, QBX-265, then `set-layer` on the layer id after it). `media:` is
    refused (the media cache's fetch hook is not in reach). Every landing drop
    is one undo step.
    **A ZIP is not a source** (QBX-376, objects/sampler CONTRACT 43): a drop
    carrying a `.zip` — an OS drop's file URL or a zip row's `file:` payload,
    as `sarchivedrop::zipsOf()` reads it — never reaches `dropOn`; every view
    and the editor's own body take it ANYWHERE (no hit test) and build a drum
    kit on this instance through `buildDrumKitFrom()`, the flow the top bar's
    button runs. An OS drop without a zip is invariant 19's. *Since QBX-388*
    a FOLDER is not a source either: it builds a kit the same way (item 21).

15. **NO PRODUCT NAME IN USER-VISIBLE TEXT** (`check_product_name`). The
    window title is the track's name and the instrument's descriptor name.

16. **ONE RANGE RULE** (proposal 57 §2.1; the author, 2026-11-29 and
    2026-11-30). Every New-zone entry point resolves its keys through
    `SSamplerEditor::newZoneRange( clickedKey )`, so the button, its tooltip,
    `describe()`'s `newZone=` and the zone menu's New zone item and its label
   (invariant 7) cannot disagree.
    In order: the keys HELD on the tap (lowest..highest; the held keys, not
    the chord, which may hold a key already let go); else the LAST CHORD
    (`chord_`, kept after the keys are released, until another key is held);
    else the right-clicked key (the Key and Map views' menu; the button and
   the Zone view's menu pass none); else the
    program's last key played (`lastKey()`); else refused, *"Hold the keys the
    new zone should cover, or play one key."* The New zone button is enabled
    exactly when it does not refuse, with the reason as its tooltip while it
    is greyed; it is re-read on every refresh and every tap poll.

17. **EACH EDIT IS ONE SUBMIT, SO ONE UNDO STEP.** New zone is ONE
    `SCompositeAction`: `add-zone id keyLo keyHi rootKey=keyLo velLo=1
    velHi=127` with one empty `<layer/>` — the id predicted as the drop
    predicts it (the program's `nextId`, on a library the overlay's next id)
    — then `select-zones mode="replace"` on it; one undo removes the zone and
    gives back the previous selection. Velocity starts at 1 (the author,
    2026-11-30): a velocity-0 note-on is a note-off. Overlap is allowed and
    named in the status line; the view does not change. Delete zones is a
    `remove-zone` per selected zone that EXISTS (`selectedZones()`, in
    selection order; the raw list keeps removed ids for their undo and
    `remove-zone` refuses an unknown one), one submit, nothing else, no
    prompt: the removed zones drop out of the selection and come back with
    the undo (objects/sampler). Greyed with nothing selected, reason *"Select
    the zones to delete first (click them, or hold their keys)."* On a library
    instance both go through the verbs' overlay paths (`add-zone` an overlay
    add, `remove-zone` a `hide-zone`).

18. **THE XML PANE OWNS DELETE AND BACKSPACE WHILE IT HAS THE FOCUS.** The keys
    are a window-wide `QAction` (`WindowShortcut`), enabled with the Delete
    zone button. `QPlainTextEdit` accepts their `ShortcutOverride`, so Qt never
    fires the action while the pane has the focus, and the key edits the text.
    The four views take the focus on a click (`Qt::ClickFocus`), so a zone
    clicked after typing moves the focus out of the pane.

19. **AN AUDIO FILE DROPPED FROM OUTSIDE LANDS BY THE VIEW IT IS OVER**
    (the author, 2026-12-06; QBX-378, objects/sampler CONTRACT 44). An OS
    drop (`text/uri-list`) carrying a local audio file (`smedia::kAudio`, the
    Insert-sample dialog's seven suffixes) and NO zip
    (`SSamplerEditor::carriesOutsideAudio`; a product resource drag is never
    read as one) is the VIEW's: its `dragEnterEvent` accepts it, so Qt sends
    its moves and its drop there (the QBX-376 measurement under invariant 14),
    the move is accepted only over a target (`dropTargetAt`, the hit test a
    browser row gets), and the drop is `outsideAudioDrop` -> invariant 14's
    rule (`dropOn( "file:<path>", key, zone, why )`): on a pad
    the pad's key (the pad-recording rule; a pad with no key takes nothing),
    on a key or empty Map grid the key, on a Map rectangle or the Zone view
    the zone.
    * **The file is COPIED into the project** once the target is known to
      take it (a refused drop copies nothing): plan 38's copier,
      `smediadrop::materialiseIntoDir` into `<project>/media/`, so "name
      (2).ext" on a clash, never an overwrite, and the same bytes REUSE the
      copy; the layer's src is `file:` + the copy project-relative
      (`SFilePathRef::toStored`). Undo leaves the copy (plan 38). A copy that
      fails refuses the drop with the reason. The status line names the copy.
      *Since QBX-380* the decision is `smediadrop::bringIntoProject` (shell
      inv. 92), taken by `dropOn` for EVERY `file:` source, so a
      media-browser row is copied the same way, and a file already INSIDE
      the project folder is used IN PLACE (src project-relative, nothing
      copied, the status line "“<name>” is in the project folder already:
      the layer uses it in place as <path>.").
    * **An untitled project** has no folder: as plan 38 does (its
      `materialiseIntoProject` falls back to the source), the layer names the
      file WHERE IT LIES, absolute, and the status line says it was not copied
      and to save and drop again.
    * **One audio file per drop**: two or more are REFUSED with the files
      named ("Drop one audio file: …"), nothing changed. Other non-audio files
      beside the one are left alone; a drop of no audio file and no zip is
      not taken (its enter is ignored).
    * **A zip and audio files together** are REFUSED by the zip path (the
      body, invariant 14), with the files named, nothing asked.
    * The editor's BODY takes no audio (it has no key to land on); the XML
      pane, a text edit, takes a dropped file as text, as before.

20. **A ZONE EDGE DRAG IS ONE `set-zone`, PREVIEWED LOCALLY** (the author,
    2026-12-06; QBX-379, absorbing QBX-280; objects/sampler CONTRACT 45). The
    rules are `ssampleredges` (pure functions over what the views draw, so
    the hit test, the seam's grab point and the value are one set of rules);
    the gesture is `SSamplerViewBase`'s.
    * **What drags.** Key view: a zone bar's LOW and HIGH edges and its
      ROOT-KEY marker, in the bar's own row. Map view: a rectangle's key
      edges (LOW, HIGH) and velocity edges (VLO at the bottom, VHI at the
      top). An edge is a band 2 px either side of its border; the root marker
      the centre 3 px of the root key's column. Within one zone the bands
      never overlap (a one-key zone included); a Map corner is the key edge's.
    * **Which zone.** Several zones' edges under the pointer (a shared
      border, overlapping zones): a SELECTED zone first, then the one drawn on
      top, the later in program order.
    * **Click or drag.** The press ARMS a drag and submits nothing (no
      selection). The drag STARTS once the pointer is
      `QApplication::startDragDistance()` (Manhattan, 10 px offscreen) from
      the press, and stays started if it comes back. Released before it
      started, the press was a CLICK: it selects what a plain click at the
      press point selects (one `select-zones`). So a click near an edge
      still selects, and a hand's jitter never edits.
    * **The value** is the grabbed value plus the pointer's movement in whole
      steps (Key view 7 px a key, Map view 6 px a key and 3 px a velocity,
      rounded), clamped to 0..127, velocities to 1..127 (no editor writes a
      velocity 0). Edges snap to whole keys.
    * **Nothing is submitted during the drag.** The views paint the dragged
      zone from the local preview (`previewOf`); `describe()` reports the
      program, unchanged, and the preview in `drag=`.
    * **The release** of a started drag submits ONE `<set-zone zone="<id>"
      <attr>="=<value>"/>` (keyLo, keyHi, rootKey, velLo or velHi of the one
      zone grabbed, absolute, no gesture), so ONE undo step; on a library
      instance the verb records it as an overlay `set-zone` with `.was`, as
      the Zone view's knobs do. A drag back to where it began submits
      nothing.
    * **Overlap is allowed**: an edge may be dragged over a neighbour.
    * **An inverting drag is REFUSED, not clamped** (QBX-280's criterion): a
      low edge past its high edge, a high past its low, velocities alike.
      While the pointer is past, `drag=` says `refused`, the zone is drawn
      unmoved and the status line says why; a release there submits nothing
      and leaves the reason. Moving back inside clears it.
    * **The root key may leave the range**: the core's `rootKey` is an Int
      0..127 tied to no range (nassau-digital `nd_program.cpp`'s table), so a
      root drag is never refused, and an edge drag past the root does not
      move it. The Key view draws the marker wherever it is, outside the bar
      too, so it can always be grabbed again.
    * **Escape cancels**: the view accepts Escape's `ShortcutOverride` while a
      drag is in progress (no window shortcut can take it), drops the drag,
      submits nothing; the release that follows does nothing.
    * **The cursor**: the Key and Map views track the mouse; over a key edge
      or the root marker `Qt::SizeHorCursor`, over a velocity edge
      `Qt::SizeVerCursor`, elsewhere none set.

21. **A FOLDER DROPPED ANYWHERE IN THE EDITOR BUILDS A DRUM KIT; THE CHOOSER
    OFFERS THE VAULT** (the author, 2026-12-06; QBX-388, objects/sampler
    CONTRACT 47).
    * **What counts as a folder drop**: `SSamplerEditor::carriesFolder`, i.e.
      `sarchivedrop::foldersOf()`: an OS drop's local DIRECTORY URLs, and a
      media-browser FOLDER row's own drag (`SMediaBrowserPanel::folderMime()`,
      mediabrowser item 15) -- a local row's `file:<path>`, a VAULT row's
      `vaultitem:<folder>` resolved against the open vault. A folder or a zip
      is a KIT drop (`carriesKit`); `kitDrop` is item 14's zip path widened.
    * **Anywhere, the key ignored**: every view ACCEPTS a folder's enter
      (from outside too, unlike a zip from outside, which the body takes),
      takes its moves at any point and routes its drop to `kitDrop` before
      anything else; the editor's body takes it as it takes a zip. It never
      reaches `dropOn`, and an audio file beside it is not invariant 19's
      (`carriesOutsideAudio` is false for a drop that carries a kit).
    * **The one flow**: `buildDrumKitFrom(<absolute folder>)`, so the replace
      question on a program that plays a zone, ONE `map-drum-folder`, the
      report, one undo step. A local folder's samples come INTO the project
      (objects/sampler 41); a vault folder's are `vault:` references.
    * **One kit source per drop**: two or more folders, a folder with any
      file beside it (audio, a zip, anything), are REFUSED with the names on
      the status line, nothing asked, the drop not accepted.
    * **The chooser's third entry** (`sdrumkitui::chooserEntries()`): "From a
      folder…", "From a zip archive…", "From the vault…". The vault entry
      asks for the vault first when none is set up (the first-use rule; a
      `--test-case` run declines), then a folder dialog rooted at the vault;
      a pick outside it, the vault itself or a hidden folder of it is refused
      with the reason and the dialog asked again (the status line has the
      reason when the queued seam's pick is refused). Greyed, with the reason,
      only where no vault can be opened (turned off; the environment names
      one that cannot be opened).
    * **Seams**: `dropMime( mime, at )` sends the three real events for any
      MIME data (`dropFiles` is it with URLs); `media-browser-drag
      target="sampler-editor"` sends a browser row's REAL drag MIME through
      it; `drum-kit-queue vaultFolder=` answers the vault dialog;
      `assert-drum-kit-report chooser=` reads `describeChooser()`.
    * **Gate**: `sampler_drum_kit_folders`. **Not gated**: a drag from a real
      file manager, the chooser's menu and the vault dialog themselves (hand
      checks).

22. **THE SOUND DRAG: A PAD ONTO A PAD, A KEY ONTO A KEY, IS ONE
    `exchange-zone-keys`** (the author, 2026-12-07; QBX-393; objects/sampler
    CONTRACT 48). The gesture is `SSamplerViewBase`'s, beside the edge drag
    (item 20), with the same shape.
    * **What drags.** Pad view: a pad whose key a zone covers. Key view: a
      key a zone covers, pressed anywhere in its column that is not a zone
      edge or root marker (those are item 20's, and win). A press on a pad
      or key with no sound is a plain click AT ONCE, as before (a pad with
      no key still takes no click).
    * **Click or drag.** The press ARMS a sound drag and submits nothing (no
      `select-zones`, no `set-sampler-view`). The drag STARTS at
      `QApplication::startDragDistance()` (Manhattan) from the press;
      released before that, the press was a CLICK and does what a plain click
      at the press point does -- the Key view selects the covering zones, the
      Pad view selects the pad -- now on RELEASE instead of on press. So a
      press that becomes a drag leaves no selection step behind.
    * **The target** is the key under the pointer (Key view, inside the
      view) or the pad's key (Pad view, the bank shown); none outside the
      view or off the pads. While it lasts, `ssamplerexchange::plan` (the
      verb's own rule) says whether the release would be refused; if so
      `soundDrag=` says `refused` and the reason is on the status line. A pad
      with no key is refused the same way.
    * **The release** of a started drag over a different key submits ONE
      `<exchange-zone-keys fromKey toKey/>`, so ONE undo step; on a library
      instance the verb records overlay `set-zone`s. Over its own key or no
      target it submits nothing; a refused one submits nothing and leaves the
      reason. **Escape cancels** (the view claims Escape's
      `ShortcutOverride` while a sound drag is in progress, as for item 20).
    * **It is a gesture inside the view, never a `QDrag`**: it carries no
      MIME data, so it can never be taken for a file drop and a file drop
      (items 14, 19, 21) never reaches it; the drop rule is untouched. (The
      ticket proposed "its own mime type" to keep the two apart; inside one
      fixed view there is no other drop target, so no MIME data is needed.)
    * **Painted**: the key it came from and the target key outlined (Key);
      the target pad outlined (Pad); the closed-hand cursor while it is
      started.
    * **Seams**: `soundPress( view, at )` (a real left press at key `at`'s
      keyboard centre or pad cell `at`'s centre on the view shown),
      `soundMove( at )`, `soundMoveBy( dx, dy )`, `soundRelease()`;
      testkit `sampler-editor action="sound-press|sound-move|sound-release|
      sound-drag"`; `describe()`'s appended `soundDrag=<key|pad>:<from>><to>:
      <armed|dragging|refused>`.
    * **Gate**: `sampler_exchange_sounds`, `sampler_exchange_render`,
      `sampler_exchange_drop_regression`.

## Seams (off screen, the arranger-menu precedent)

No headless case can look at a widget, so the window has a DESCRIBE seam and
TRIGGER seams over the real widgets, and nothing is ever asserted through
geometry or a grab (sizes are asserted as constraints, minimum == maximum).

* `describe()` — one line of `|`-separated fields, APPENDED to and never
  inserted into: `open view page pageSize pageFixed sizes fixedAll program
  bank pad padKeys selected held tap zones gaps zoneShown knobs completions
  xml xmlStatus undoIndex title status windowType newZone deleteZones buttons
  deleteKey menu`. `newZone=<lo-hi:rule|refused:reason>` and
  `deleteZones=<ids|refused:reason>` come from the functions the edits call;
  `buttons=zone-new:<0|1>:<tooltip>;zone-delete:<0|1>:<tooltip>` and
  `deleteKey=<0|1>` are the widgets' own state; `menu=<item:0|1:label;…>`
  (proposal 57 Z2) is the open zone menu's actions as a user sees them
  (`zone-new`, `zone-delete`), empty while none is open.
  `drumKit=<0|1>:<tooltip>` (QBX-351 stage 3) is the drum-kit button's own
  state. `drag=<view>:<zone>:<edge>:<from>><to>:<armed|dragging|refused>`
  (QBX-379) is the zone edge drag in progress on the view shown (empty with
  none) and `cursor=<arrow|hsize|vsize|other>` that view's pointer shape.
* `clickView` / `clickBank` (a real `QPushButton::click`), `clickPad` /
  `clickKey` / `clickMap` (a real mouse press at the target's position in the
  view SHOWN — a hidden view refuses, as a user cannot click it),
  `knobPress` / `knobSet` / `knobRelease` (`setSliderDown`, Qt's own spelling
  of a press, so the production slots mint and drop the token), `xmlType`
  (text and cursor, then the typing's own handler), `xmlAcceptCompletion`
  (the completer's own `activated`), `xmlApply` (the Apply button),
  `dropResource` (a real `QDragEnterEvent` + `QDropEvent`), `pollTap`;
  since proposal 57 Z1 `clickZoneNew` / `clickZoneDelete` (a real
  `QPushButton::click`, which does nothing on a greyed button) and `pressKey`
  (Delete or Backspace with the focus on the view shown or in the XML pane,
  through the shortcut map as Qt does: a `ShortcutOverride` to the focus
  widget first, which travels up to the window; the window's action fires
  only when nobody accepted it, else the key press goes to the widget);
  since Z2 `rightClick` (a real `QContextMenuEvent` to the view SHOWN, at a
  key, a (key, velocity), the Zone view's corner or a pad's cell, so the view's
  own hit test and handler run and only `popup()` is skipped; the Pad view
  opens nothing) and `triggerMenuItem` (the open menu's item whose label
  starts with `item`; a GREYED item is refused here, as a menu refuses it,
  since `QAction::trigger()` would not; the menu closes as an item is chosen);
  since QBX-351 stage 3 `clickDrumKit` (a real `QPushButton::click` on
  "Build drum kit from folder…", whose chooser and question take the answers
  `drum-kit-queue` queued; objects/sampler invariant 40); since QBX-379
  `dragPress` (a real left press, the button kept down, at
  `ssampleredges::grabPoint` of a zone's edge on the view shown, so the
  view's own hit test decides what it grabs), `dragMove` / `dragMoveBy` (real
  moves with the button held, to a value or by pixels from the press),
  `dragRelease` (the real release) and `hover` (a real move with no button);
  `pressKey` takes `Escape` too.
* The testkit verbs: `sampler-editor` (trigger), `assert-sampler-editor`
  (describe, the registry, the flag), `sampler-hold-keys` (injects into the
  capture MIDI input, then `pollTap`).

## Gates

| Case | Claim |
|---|---|
| `sampler_q7_views` | Q7.1: the strip's Edit opens this window and no slider editor; the four views at their fixed sizes; a switch is one undo step and the window follows undo, redo and a script; the view and the flag survive a save and reload; a close clears the flag |
| `sampler_q7_default_view` | Q7.1: a new instance starts in the per-user default (editor without a program; the program a verb creates, by `add-zone` and by a pad-only `set-sampler-view`); an existing instance keeps its view; an unknown value reads as Key; saved views survive a reload whatever the setting says |
| `sampler_q7_hand_select` | Q7.2: one key selects its zone, two keys select both (each zone once, in key order), a chord grows while a key is held, the selection stays after release, another key replaces it, velocity 0 releases, a key with no zone empties it; no undo step (one undo takes back the view switch made before every key); the tap follows the input and its channel, exists only while the window is open, starts empty; a sequenced note selects nothing; not saved |
| `sampler_q7_xml_pane` | Q7.3: one apply is one undo step (`undoIndex`), the address implied (on a second instance on track 1: the verbs' own `trackPath` default is "0", so track 0 cannot show it) or written; five refusals add no step and say why; verb and attribute completion, the address and written attributes left out, nothing inside a value or outside a tag, the cursor deciding |
| `sampler_q7_knobs` | one drag one step, two drags two, no press one step per move; layer knobs; several selected zones in one step; the verbs' gesture merge without the widget, and what never merges (relative, other targets, other parameters) |
| `sampler_choke_knob` | QBX-352: the Choke knob shows "Off" for 0 and the group otherwise; it sets every selected zone in one step, undo restores both; on a library instance it is an overlay `set-zone` with `choke.was`, the base untouched |
| `sampler_choke_render` | QBX-352: the Choke knob, turned in the editor, puts an open and a closed hat in one group, and the closed hat cuts the open hat's tail within the core's 5 ms fade (rendered); with the groups different, and after the knob's undo, the tail rings on (two-sided bands) |
| `sampler_q7_select_views` | what the views are handed (zones, gaps with clamping, a layerless zone, a closed gap, pad keys with a reassigned pad); Key and Map presses select (undoable, editing nothing); pad and bank presses; bank F's keyless pads |
| `sampler_q9_zone_new` | proposal 57 Z1.1, Z1.2: each rule of `newZoneRange` in its own section with the later rules' inputs present and losing (held keys over a stale chord and a last key; the chord over a last key; the last key with no chord; refused, the button greyed with its reason and the reason absent when it is not); rootKey, `velLo=1 velHi=127`, one empty layer, the new zone selected, overlap allowed and named; one undo removes it and gives back the selection, the redo the same ids |
| `sampler_q9_zone_delete` | proposal 57 Z1.3, Z1.4: greyed with nothing selected (reason both ways, key and button do nothing); three of five selected out of order go in one step, one undo restores them and the selection in its order; the Delete key with the focus on a view, Backspace on one clicked zone; in the XML pane both keys edit the text and delete no zone; `remove-zone` of an unknown id refused |
| `sampler_q9_zone_menu` | proposal 57 Z2.1–Z2.4: no menu on the Pad view or on a view not shown; on the Zone view with nothing to make or delete both items greyed with their reasons and `menu-trigger` refusing both (nothing changes, no step); the clicked key (no chord, a different last key) offers and makes E3, the reason absent; a right-click on an unselected zone selects it first (one step), on a selected zone or empty grid keeps it (no step), and the menu deletes it; the Key view too, and `Delete 2 zones`; held keys beat the click, the last chord beats the click (the keys let go with the menu open re-label it), each label equal to the zone it makes; the menu closes after a choice |
| `sampler_q9_empty_layer_gap` | proposal 57 §7 q5: New zone's empty layer is one gap over 1..127; a file dropped on it closes it, the undo opens it again; a linked asset closes it; an empty layer beside a sampled one on 0..63 leaves 64..127 a gap, and its sample closes it |
| `sampler_q9_zone_library` | proposal 57 Z1.5: on a library instance New zone is an overlay `add-zone` with the overlay's next id, selected; Delete of a base zone and an overlay zone records two `hide-zone`s; each one undo step (`libraryEqualsCaptured`) |
| `sampler_drum_kit_editor` | QBX-351 stage 3 (objects/sampler inv. 40): "Build drum kit from folder…" with nothing queued cancels and changes nothing; on a program that plays no zone nothing is asked and the kit goes in with its report; on one that plays a zone the question is asked, NO keeps it exactly with no step, YES replaces it in one undo step; the report marks the unclassified, ambiguous, by-audio, split-by-sound and not-one-shot lines; a folder with nothing to map is refused in words |
| `sampler_q7_drop` | a file on an empty key, on a covered key, on a key two zones cover (refused, unchanged), on a Map rectangle and on empty Map grid, an asset as one composite (one undo), on a pad, on the Zone view's zone with and without a layer; media and unknown payloads and a hidden view refused |
| `sampler_audio_drops` | QBX-378 (item 19, objects/sampler inv. 44): untitled, the file used where it lies and said so; an empty octave gives the whole octave rooted on the drop key; between two zones only the free run; at the octave's top it stops at B; a covered key replaces layer 1; copied into `media/` byte for byte, the same bytes reused, a same-named file "(2)", undo keeps the copy, a key two zones cover refused and nothing copied; a pad (uncovered, covered, two zones), a Map rectangle and empty grid, the Zone view; each one undo step, redo the same zone; several audio files and a text file refused; an outside wav on the arranger still a clip |
| `sampler_drops_copy` | QBX-380 (item 19, objects/sampler inv. 46, shell inv. 92): a browser row and an OS drop each: untitled used where it lies (absolute) and said; copied into `media/` byte for byte, the src `file:media/<name>`, nothing outside; undo lists the copy in Unused files and the file list, redo takes it off; a file inside the project folder used in place (`file:loops/Loop.wav`), nothing copied |
| `sampler_zone_edge_drag` | QBX-379 (absorbing QBX-280), item 20: Key-view low and high edge drags, each one `set-zone` and one undo step, undo/redo; nothing submitted mid-drag (zones, `undoIndex` unchanged, `drag=` the preview); a high edge over the neighbour overlaps; the root marker inside and OUT of the range, grabbed again outside; inverting drags refused (`refused` live, the reason on the status line, nothing submitted, the reason leaving when the pointer comes back); a 3 px press-move-release is a click (selects as a plain click, one step), one key (7 px) not yet a drag, two keys start it, back to one stays one; a drag back to its start submits nothing; Escape cancels and the release after it does nothing; Map key and velocity edges, velocity clamped at 1, an inverting velocity drag refused; two zones on one border (on top first, then the selected); the cursor over edges, the root marker and elsewhere; a library instance's Key and Map drags as overlay `set-zone`s with `.was`, one undo each |
| `sampler_drum_kit_folders` | QBX-388 (item 21, objects/sampler inv. 47): an OS folder on a key (nothing asked, copies, one undo) and on the body (NO keeps, YES replaces, one undo restores); two folders, a folder and a wav, a folder and a zip refused with the reason; a local folder row's and a vault folder row's real drag build the kit (the vault's as `vault:` references only); the chooser's "From the vault…" builds the same kit and refuses a pick outside the vault, the vault itself and a hidden folder; with no vault it asks (first use) and a headless run declines |
| `sampler_exchange_sounds` | QBX-393 (item 22, objects/sampler inv. 48): the Pad view's clap pad onto the snare pad exchanges both clap zones (one sound) with the snare zone, roots with them, pads not re-pointed, one step, no selection step, undo exact, redo; a 3 px press is a click (the pad selected), a plain pad click still selects, Escape cancels, a pad with no sound clicks at once, back to its own pad nothing; onto an empty pad the sound moves; the Key view's exchange, the selection kept by id, a key click selecting on release, a move to an empty key, two 12-key sounds swapping ranges, a move by a sound's own key (inside its range too); a refused drag live and on release; every verb refusal; a library instance's overlay `set-zone`s with `.was`, the base untouched, undo exact |
| `sampler_exchange_render` | QBX-393: rendered, after the Pad view's drag a note on each key plays the other sound, undo puts them back (two-sided bands, silence between) |
| `sampler_exchange_drop_regression` | QBX-393: a browser row and an OS file on a covered and an empty pad and key land exactly as before the sound drag; passes on main |
| `zip_drops` | QBX-376 (objects/sampler inv. 43): a zip from outside or a browser zip row, dropped on a key, a pad with no key, a Map point, the Zone view or the editor's body, builds a drum kit through the one flow (untitled refused; nothing asked on an empty program; NO keeps a program that plays a zone, YES replaces it, one undo restores it); no layer names the zip; two zips refused with the reason; a zip and a wav refused with the reason (QBX-378), on a key and on the body |

### Sabotages (QBX-279)

38, each watched failing (the harness restores every file from its own saved
bytes and touches it); 37 bite. The one that cannot: an asset drop on an empty
key without the explicit zone id — `add-zone` takes `nextId` anyway, the same
id the composite's `set-layer` names, so the id only pins what already holds.
Two needed the cases sharpened first: the implied address (the instance moved
to track 1, see above) and completion inside a quoted value (a value holding a
blank). The full list is in proposal 56 §11 "Q7 as built".

### Sabotages (QBX-379)

19 arms on `sampler_zone_edge_drag`, each watched (the harness restores every
file from its own saved bytes and touches it); 18 bite, each at the
assertion it names: a submit on every move (mid-drag zones and
`undoIndex`), no inversion refusal, no live refusal (only at release), the
Key and the Map press selecting instead of dragging, an edge click that does
not select, no start threshold, a threshold that reverts once crossed, Escape
ignored, no selected-first and earliest-on-top tie rules, a root marker that
cannot be grabbed, a root refused outside the range, velocities clamped at
0, the velocity edges swapped, the hover setting no cursor, a drag that also
selects, a drag back to its start that submits. The one that cannot: the view
NOT claiming Escape's `ShortcutOverride` -- the window has no Escape shortcut
today, so the key reaches the view either way; the claim is a guard for a
later one.

## Not gated / known limits

- **Q7.4** (every label and value readable in every view; a velocity gap
  visible in the Map view) is the AUTHOR'S hand check. The cases gate that the
  view is HANDED the gaps (`gaps=`), not that a person can see them.
- Nothing is painted in a gate: `paintEvent` runs on no headless path, so a
  view that drew nothing would pass every case. The popup of the completer is
  never shown either (it shows only on a visible pane).
- `restoreOpenEditors()` reopening the window after a load returns at once
  under `--test-case`; the flag's round trip is gated, the reopen is not.
- A `media:` drop is refused, not placed; an OS file drop (`text/uri-list`)
  is taken for a zip (item 14) or one audio file (item 19, QBX-378). A drop's
  key on the Pad view is the pad's key as the program maps it; a pad with no
  key takes no drop. *(QBX-380: a media-browser `file:` row is brought into
  the project as an OS drop is -- item 19; it used to be the src as
  written.)*
- QBX-378: a drag from a real file manager and the drag cursor over a view
  (the seam sends the same three events with `QMimeData::setUrls`); a copy
  that fails (a full or read-only volume).
- The knob step (1000 per range, linear except cutoff) is coarse for wide
  ranges such as the envelope times (`kMaxTime`); a value typed in the XML
  pane is exact.
- Proposal 57 Z1: a real click on the buttons and a real key from the keyboard
  (the seams click the button and send the key through the shortcut map as
  Qt does, but no window is active in a test-case run); that the focus moves
  to a view on a click (`ClickFocus`) is the author's hand check.
- Proposal 57 Z2: the menu on screen (`popup()` runs on no headless path; the
  seam sends the real `QContextMenuEvent` and skips only the popup) and a
  real mouse right-click; that the labels read well. That the hatched empty layer is VISIBLE is the author's hand check, as for
  every gap (Q7.4).
- Clicking a zone in the Key or Map view is an undo step (`select-zones`)
  while a held key is not; that split follows the author's answer for held
  keys and Q1's verb for the rest.
- QBX-379, the zone edge drag: the PREVIEW is painted and nothing paints in a
  gate, so that the dragged bar or rectangle moves on screen, that a refused
  drag leaves it unmoved and that the root marker is drawn outside the bar
  are the author's hand check (`drag=` gates what the paint is handed). The
  cursor is gated as the widget's own shape, not as what a screen shows. A
  real mouse and a real Escape key (the seams send the real events; no
  window is active in a test-case run). The start-drag distance is the
  platform theme's (10 px offscreen and on the default theme; Windows and
  macOS desktops may answer their system setting), so the case pins the
  offscreen value.
