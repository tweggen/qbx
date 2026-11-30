# Proposal 57 — Adding and removing zones in the sampler editor

**Ticket:** QBX-331. **Status:** PROPOSED (2026-11-29); §7 answered by the
author on 2026-11-30; **Z1 built** (QBX-331, see "Z1 as built" at the end);
**Z2 built** (QBX-338, see "Z2 as built" at the end), with §7 q5 answered.
Written against `origin/main` `fb006914`.

**Why.** The NassauDigital editor (proposal 56 Q7, QBX-279) can edit a zone but
cannot make or delete one. Today a zone is added in four ways:
- a drop on a key that no zone covers, which gives a one-key zone;
- a recording;
- the XML pane;
- a `.qxa` script.

The only way to remove one is the XML pane or a script. A user building a split
or a drum map has to type `add-zone`/`remove-zone` by hand. This proposal puts
both edits in the editor.

**The author's answers (2026-11-29)**, recorded in thinktank under
`main/samplerui`:
1. **Entry points:**
   - **New zone** and **Delete zone** buttons in the editor's top bar;
   - a **right-click menu** on the Key, Map and Zone views;
   - **Delete / Backspace** removes the selected zones.

   This relaxes samplerui CONTRACT invariant 7 ("Key, Pad and Map display and
   select only", 2026-11-03) for these two edits only.
2. **A new zone's keys:**
   - the lowest to the highest key **held** on the instance's device MIDI
     input (DESIGN §7: "setting a range is done by playing its lowest and
     highest key");
   - with no key held, the **last chord** (answered 2026-11-30, §7 q1);
   - else the **right-clicked key**;
   - otherwise the **last key played**.
3. **A new zone's contents:**
   - **one empty layer**: silent, and hatched by the Map view as a velocity gap
     until a sample is dropped or an asset linked *(not so in Z1, where a
     layer with no sample covered its velocities; the author confirmed the
     hatching on 2026-11-30, §7 q5, and Z2 builds it)*;
   - `rootKey` = the zone's **lowest** key;
   - velocity **1..127** (answered 2026-11-30, §7 q4; it was 0..127), and the
     core's defaults for everything else.
4. **Delete** removes **every selected zone** in **one undo step**, with **no
   confirmation**, and leaves the selection empty.

---

## 0. Reading list

1. `smaragd/main/samplerui/CONTRACT.md`:
   - invariants 7 (the views' scope), 11 (hand selection), 12 (one submit);
   - invariant 14 (the drop's composite, the pattern for a multi-verb gesture).
2. `smaragd/main/objects/sampler/CONTRACT.md`:
   - the inverse table: `add-zone` re-inserts the same ids, and `remove-zone`'s
     inverse is `reinsert-zone` at the zone's index;
   - selection order: a removed zone drops out of the selection and comes back
     with the undo;
   - the library overlay: `remove-zone` records `hide-zone`.
3. nassau-digital `docs/DESIGN.md` §2 (zones may overlap; a velocity no layer
   covers plays nothing and is marked) and §7 (views, ranges by hand), §13
   ("Settled on 2026-11-03, editor").
4. `docs/ACTIONS.md`: `add-zone`, `remove-zone`, `select-zones`,
   `sampler-editor`, `assert-sampler-editor`, `sampler-hold-keys`.
5. The menu-gate conventions in thinktank. Their gist:
   - one builder with three seams (build, describe, trigger);
   - the trigger seam refuses a disabled item;
   - assert a reason-carrying label in both directions;
   - deliver a key through the shortcut map, ShortcutOverride first;
   - a verb reachable from a menu and from a script needs both gates.

## 1. What exists

**No new program verb is needed.** Both edits are compositions of verbs that
already exist, are undoable, and handle library instances:

| Edit | Verbs | Undo |
|---|---|---|
| New zone | `add-zone keyLo keyHi rootKey` with one empty `<layer/>`, then `select-zones mode="replace" zones="<new id>"` | one step; the redo re-inserts the same ids (objects/sampler inverse table) |
| Delete zones | one `remove-zone` per selected zone | one step; each comes back at its index with its layers and unknown attributes, and the selection with it |

The editor already builds such composites: `SSamplerEditor::dropOn` collects
verbs from `buildVerb()` and submits them once.

**What the editor already has:**
- **The held keys:** `held_`, filled by the 10 ms poll of its own device-input
  tap. The current chord is `chord_`; it persists after the keys are released,
  until another key is held.
- **The last key played:** `SSamplerProgram::lastKey()`.

**What the editor does not have:**
- buttons other than the four view buttons;
- any context menu;
- any keyboard shortcut.

## 2. Design

### 2.1 Resolving a new zone's range (one function)

`SSamplerEditor::newZoneRange( int clickedKey ) -> {lo, hi} | refusal`, used
by every entry point:

1. Keys are held (`held_` not empty): `lo = min(held_)`, `hi = max(held_)`.
2. Else **the last chord** (`chord_` not empty): `lo = min(chord_)`,
   `hi = max(chord_)`. `chord_` is every key held since the last all-up, in
   order; it persists after the keys are released, until another key is held
   (the author, 2026-11-30, §7 q1). This is the one-handed path for the
   button: play the range, let go, click.
3. Else `clickedKey >= 0` (a right-click on the Key view or the Map view, Z2):
   `lo = hi = clickedKey`.
4. Else `lastKey() >= 0`: `lo = hi = lastKey()`.
5. Else refused: *"Hold the keys the new zone should cover, or play one
   key."*

Rule 1 comes before the chord and the click. A user who holds C3 and G3 and
right-clicks anywhere gets C3..G3: the hands choose, as DESIGN §7 says. While
keys are held the chord contains them, but it may contain more (a key let go
while others stay down): the HELD keys decide then, not the chord. Since the
chord persists, rule 2 answers whenever the editor's tap has seen a key since
it opened, so rules 3 and 4 answer only for an editor whose tap has seen none
(the last key was played while it was closed, or the tap was re-acquired). Overlap with existing
zones is **allowed** (DESIGN §2: overlapping zones are how layering is done); the
status line says which zones the new one overlaps, and changes nothing else.

### 2.2 New zone

- **The composite:**
  - `add-zone keyLo=lo keyHi=hi rootKey=lo velLo=1 velHi=127` with one
    `<layer/>` and no `src`;
  - then `select-zones mode="replace" zones="<the id it takes>"`.

  The id is taken as `dropOn` takes it: the program's `nextId`, or on a library
  instance the overlay's next id, passed as `add-zone id=`.
- **Selection:** the new zone becomes the selection, so the Zone view's knobs
  and a following drop act on it.
- **One undo** removes the zone and restores the previous selection.
- **The view does not change.**

### 2.3 Delete zones

- **The composite:** one `remove-zone` per id in `selectedZones()`, in
  selection order. *(Correction from the build: the plan said
  `rawSelection()`, which keeps the ids of zones that no longer exist;
  `remove-zone` refuses an unknown id, so one stale id would have refused the
  whole composite.)*
- **When greyed:** with nothing selected, with this reason: *"Select the zones
  to delete first (click them, or hold their keys)."*
- **Selection:** the selection is empty afterwards. Removed zones drop out of
  the selection by objects/sampler's rule, so no extra verb is needed.
- **Status line:** says how many zones were deleted, and that Ctrl+Z restores
  them.
- **No prompt** (the author).

### 2.4 Entry points

- **Top bar:**
  - two buttons after the view buttons, `New zone` and `Delete zone`, with
    object names `zone-new` and `zone-delete`;
  - each is enabled exactly when its function would not refuse, and its
    tooltip carries the reason when it is greyed;
  - they refresh on `programChanged`, `selectionChanged` and every tap poll
    (which moves `held_` and `chord_`).
- **Right-click menu** on the Key view, the Map view and the Zone view:
  - **one builder**, `SSamplerEditor::buildZoneMenu( View, int key, int vel )`,
    shown with `popup()`; *(as built: the views' `contextMenuEvent` runs
    `openZoneMenu`, which selects first and calls it; the Zone view passes no
    key, so its New zone answers without a click)*
  - its items:
    - `New zone C3–G3` (the label names the resolved range);
    - `Delete zone 7` or `Delete 3 zones`;
    - each greyed with its reason as a label suffix when it would refuse.
  - **A right-click on a zone that is not selected** first selects it
    (`select-zones mode="replace"`, its own undo step, as a left click is).
    The menu then deletes what the user pointed at. A right-click on a zone
    already in the selection keeps the selection. **Answered yes by the
    author, 2026-11-30 (§7 q2).**
  - The Pad view gets **no menu**, because the author's answer named Key, Map
    and Zone. A pad's zone is created by a drop or a recording, as now.
    **Confirmed "not now" by the author, 2026-11-30 (§7 q3).**
- **Delete / Backspace:**
  - a window-scoped `QAction` (shortcut context `WindowShortcut`) that triggers
    Delete zones, enabled exactly when the Delete zone button is;
  - the four views take the focus on a click (`Qt::ClickFocus`; a plain
    `QWidget` takes none), so a click on a zone moves the focus out of the
    XML pane and the key then deletes. *(Added in the build: without it a
    zone clicked after typing in the pane left the focus in the pane.)*
  - the **XML pane must keep the keys** for editing text. `QPlainTextEdit`
    accepts the `ShortcutOverride` for Delete and Backspace, so the action does
    not fire while the pane has focus. That is gated, not assumed (§5, Z1.4).

### 2.5 Seams (the arranger-menu precedent)

New `sampler-editor` actions, all driving the real widgets:

| Action | What it does |
|---|---|
| `zone-new` | clicks the New zone button |
| `zone-delete` | clicks the Delete zone button |
| `menu` | builds the menu at `view` + `key` (+ `vel` on the Map view) and records it; its first read also wires it, as the right-click does |
| `menu-trigger` | `item` = the label's prefix; refuses a disabled item |
| `keypress` | `key` = `Delete` / `Backspace`, with `focus` = `view` \| `xml`; goes through the shortcut map: ShortcutOverride first, then the window's QAction |

**New `describe()` fields, appended:**
- `newZone=<lo-hi:rule|refused:reason>` (Z1; `rule` = `held` \| `chord` \|
  `click` \| `last`, which rule of §2.1 answered)
- `deleteZones=<ids|refused:reason>` (Z1)
- `buttons=zone-new:<enabled>:<tooltip>;zone-delete:<enabled>:<tooltip>` and
  `deleteKey=<0|1>` (Z1: the buttons' and the key action's state, so the
  greying and its reason are asserted on the widgets, not on the function)
- `menu=<item:enabled:label;…>` (Z2)

`expect="0"` asserts a refusal, as for the existing actions.

## 3. Invariants (samplerui CONTRACT)

- **7 (amended).** Key, Pad and Map display and select. **The only
  exceptions:** the right-click menu of Key and Map (and Zone) adds and deletes zones
  (proposal 57, Z2). Nothing else in these views writes, and QBX-280 still owns
  edge dragging. *Z1 amends nothing here: its buttons and its key live in the
  editor's top bar and window, not in Key, Pad or Map, so invariant 7 gains
  only a note saying so; the menu's amendment comes with Z2.*
- **16 (new). ONE RANGE RULE.** Every New-zone entry point resolves its range
  through `newZoneRange()`, so the button, the menu and its label cannot
  disagree.
- **17 (new). EACH EDIT IS ONE SUBMIT, SO ONE UNDO STEP.**
  - New zone is `add-zone` plus `select-zones`.
  - Delete zones is a `remove-zone` per selected zone, and nothing else.
- **18 (new). THE XML PANE OWNS DELETE AND BACKSPACE WHILE IT HAS FOCUS.**

## 4. What does not change

- No core change, no new program verb, and no change to the file format.
- Library instances go through the verbs' existing overlay paths: `add-zone`
  becomes an overlay add, and `remove-zone` becomes `hide-zone`.
- Hand selection stays as it is: not an undo step.
- `add-zone` already accepts a layer with no `src`; the drop's asset path
  relies on that.

## 5. Gates

Cases `sampler_q9_zone_new.qxa`, `sampler_q9_zone_delete.qxa`,
`sampler_q9_zone_menu.qxa` and `sampler_q9_zone_library.qxa`. "q9" follows
proposal 56's Q-numbering; rename if the author prefers.

**New zone.** Each rule of §2.1 has its own section, and in each the inputs
of the LATER rules are present and lose, so a sabotage of one rule can fail
only its own section:
- **Held range, a stale chord present:** play 50, 57 and 62, let 62 go while
  50 and 57 stay down. Held is 50..57, the chord 50..62, the last key 62:
  `zone-new` makes 50..57.
  - `zones=` gains `50-57/1-127`, with rootKey 50 and one layer with no src.
  - `selected=` is the new id.
- **The last chord, the last key present:** play 55 then 48 and let both go.
  The chord is 48..55, the last key 48 (48..48): `zone-new` makes 48..55.
- **Held keys win over the click (Z2):** a right-click on key 60 while 48 and
  55 are held makes 48..55. **The chord wins over the click (Z2):** a chord
  48..55 let go, then a right-click on key 60 makes 48..55. Both need a
  fixture where the click and the hands disagree.
- **Clicked key (Z2):** with nothing held and NO chord (an editor whose tap
  has seen no key since it opened) and a different last key, a menu at key 62
  makes 62..62.
- **Last key played:** with nothing held, no chord (the key was played while
  the editor was closed) and no click, the button makes the zone on
  `lastKey`.
- **Refused:** nothing held, no chord, no click and no key played; the button
  is greyed with its reason.
- **The velocity floor:** the zone's `velLo` is 1 and `velHi` 127 as the core
  writes them.
- **Overlap is allowed:** over an existing zone, both zones remain.
- **Undo and redo:** one undo restores the program (`equalsCaptured`) and the
  previous selection; the redo gives the same id.

**Delete zones**
- **Undo restores all of them:** select three zones of five, out of their
  order in the program, then `zone-delete`. Two remain. One undo restores all
  three, at their indices with their layers (`equalsCaptured`), and the
  selection in its order.
- **Greyed with nothing selected,** with the reason in both directions: the
  label is present when greyed, and absent when it is not.
- **The script path refuses too:** `remove-zone` itself refuses an unknown id.
  The UI and the verb each have their own gate.
- **Delete / Backspace:** with the focus on a view, `keypress Delete` deletes.
  With the focus in the XML pane it deletes a character, and the program
  changes nothing (Z1.4).

**Right-click menu**
- **Items:** the describe lists both items, with the resolved range in the New
  zone label.
- **A right-click on an unselected zone selects it first.** The case asserts
  `selected=` and the undo index.
- **Disabled items:** a disabled item refuses `menu-trigger`.

**Library instance:** New zone takes the overlay's next id, and Delete records
`hide-zone`. One undo restores `libraryEqualsCaptured`.

**Sabotage**, one arm per claim, each restored from its own saved bytes and
touched:

| Arm | Should fail |
|---|---|
| The range ignores the high key | the held-range case |
| The held rule skipped (the chord answers) | the held-range case (stale chord) |
| The chord preferred over the held keys | the held-range case (stale chord) |
| The chord rule skipped | the chord case (the last key answers) |
| The last key preferred over the chord | the chord case |
| The last-key rule skipped | the last-key case (refused) |
| No refusal (a default key instead) | the refused case |
| The click is preferred over the held keys (Z2) | the held-over-click case |
| The click is preferred over the chord (Z2) | the chord-over-click case |
| rootKey is set to 60 | the held-range case |
| `velLo=0` | the velocity-floor assertion |
| No `select-zones` in the New composite | the selection assertion |
| Delete removes only the first selected zone | the delete case |
| Delete is submitted as N separate submits | the one-undo assertion |
| A shortcut that fires even when the XML pane has focus | Z1.4 |
| The button or menu item not greyed | the greying assertions |
| The menu computing its own range instead of calling `newZoneRange()` | the label-versus-result assertion |

**Not gated:** the real popup on screen, and a mouse right-click (the seams
call the builder the handler calls). Both go to the hand check.

**Hand check (the author):**
1. Hold two keys on a MIDI keyboard and press New zone: a zone over that range
   appears, selected.
2. Drop a sample on it: it plays.
3. Right-click a zone in the Map view and choose Delete; then Ctrl+Z.
4. Delete in the XML pane edits text and deletes no zone.
5. Every label is readable.

## 6. Milestones

- **Z1: buttons, the range rule and the Delete key.**
  - §2.1–§2.3;
  - the top bar;
  - the Delete/Backspace action;
  - the seams `zone-new`, `zone-delete` and `keypress`;
  - the New-zone, Delete and library gates;
  - CONTRACT invariants 16–18.

  Acceptance:
  - **Z1.1** held range;
  - **Z1.2** fallbacks and refusal;
  - **Z1.3** delete with one undo;
  - **Z1.4** the XML pane keeps Delete;
  - **Z1.5** the library;
  - **Z1.6** sabotage;
  - **Z1.7** `./ci/gates.sh` green.
- **Z2: the right-click menu**, after Z1.
  - §2.4's menu, with `menu` and `menu-trigger`;
  - invariant 7 amended;
  - the menu gate.

  Acceptance:
  - **Z2.1** items and labels;
  - **Z2.2** a right-click on an unselected zone selects it first;
  - **Z2.3** a disabled item refuses;
  - **Z2.4** the label equals the result;
  - **Z2.5** gates green.
- **Docs, in both:**
  - `docs/ACTIONS.md`;
  - samplerui CONTRACT;
  - a nassau-digital DESIGN §13 entry "Settled on 2026-11-29, editor: adding
    and removing zones". That is a docs-only PR in nassau-digital; the core pin
    does not move.

Two PRs, Z2 stacked on Z1 only if Z1 is still open when Z2 starts; otherwise
from main.

## 7. The author's answers (2026-11-30)

The four questions this plan asked, with the author's answers (logged on
QBX-331, 2026-11-30). Where an answer differs from the proposal, the sections
above have been changed to it.

1. **Held keys or the last chord? — The last chord, yes.** When no key is
   held, New zone uses the last chord (`chord_`, which persists after the
   keys are released) BEFORE the clicked key. The rule order is held keys →
   last chord → clicked key → last key → refused (§2.1). The plan had
   proposed "no".
2. **A right-click on an unselected zone selects it first** — yes, as
   proposed in §2.4 (Z2).
3. **The Pad view gets no menu, not now** — as proposed.
4. **Velocity 1..127**, not 0..127: New zone writes `velLo=1 velHi=127`
   (§2.2). Velocity 0 is a note-off on the wire, so a zone starting at 0
   claims a velocity that never plays. The core's own use of velocity 0 (its
   defaults, its schema range, its crossfade edge) is QBX-337, filed for
   triage; this plan does not wait for it and does not touch nassau-digital.

**Left open by the build (Z1), for the author:**

5. **The new zone's empty layer is not drawn as a gap.** The answers of
   2026-11-29 (item 3 at the top) say the empty layer is "hatched by the Map
   view as a velocity gap until a sample is dropped". The Map view's gap is
   DESIGN §2's "a velocity no layer covers" (samplerui invariant 8): a layer
   with no `src` still covers its velocity window, so `ssamplerzones` reports
   no gap for it and nothing is hatched. Z1 leaves the gap rule as it is.
   Marking a layer with no sample would be a second kind of mark (or a change
   to invariant 8), which is the author's call.

   **Answered by the author, 2026-11-30: hatch it.** The Map view shows a
   layer that has no sample as a velocity GAP, hatched like a velocity no
   layer covers, since both play nothing. This amends samplerui invariant 8
   and the gap rule (DESIGN §2's "a velocity no layer covers plays nothing
   and is marked"): a gap is now a velocity no layer WITH A SAMPLE covers. The
   playing rule is unchanged. Built in Z2 (QBX-338, "Z2 as built").

## Z1 as built (QBX-331, 2026-11-30)

**Code:** `SSamplerEditor::newZoneRange( clickedKey )` (§2.1 with the last
chord), `zonesToDelete()`, `newZone()`, `deleteZones()`; the top bar's
`zone-new` and `zone-delete` buttons; the window's `zone-delete-key` action
(Delete and Backspace, `WindowShortcut`); the four views take `ClickFocus`.
Seams `sampler-editor action="zone-new" | "zone-delete" | "keypress"`;
`describe()` appends `newZone`, `deleteZones`, `buttons`, `deleteKey`.
samplerui CONTRACT invariants 16–18; invariant 7 gains only a note (Z1 adds
nothing to Key, Pad or Map).

**Corrections from the build** (also marked in place above):
- Delete takes `selectedZones()`, not `rawSelection()` (§2.3).
- The views take the focus on a click (§2.4), or a zone clicked after typing
  in the XML pane left the focus in the pane.
- The new zone's empty layer is not drawn as a gap (§7 q5, open).

**Gates:** `sampler_q9_zone_new` (Z1.1, Z1.2), `sampler_q9_zone_delete`
(Z1.3, Z1.4), `sampler_q9_zone_library` (Z1.5). All three fail on
`origin/main` (the seams do not exist there). `sampler_q9_zone_menu` is Z2's.

**Sabotage (Z1.6):** 23 arms, each restored from the harness's own saved
bytes and touched; **all 23 bite.** For the six rule arms (A2–A7) the first
failing action of `sampler_q9_zone_new` was read back: each fails first in
its own section, and every section before it passes (A7 in the refused
section, A6 in the last-key section, A4 and A5 in the chord section, A2 and
A3 in the held section).

| Arm | Failed |
|---|---|
| A1 the range ignores the high key | zone_new, zone_library |
| A2 the held rule skipped | zone_new (held section), zone_library (rule label) |
| A3 the chord preferred over the held keys | zone_new (held section), zone_library (rule label) |
| A4 the chord rule skipped | zone_new (chord section) |
| A5 the last key preferred over the chord | zone_new (chord section) |
| A6 the last-key rule skipped | zone_new (last-key section) |
| A7 no refusal (key 60 instead) | zone_new (refused section) |
| A8 rootKey 60 | zone_new, zone_library |
| A9 `velLo=0` | zone_new, zone_library |
| A10 no `select-zones` in the New composite | zone_new |
| A11 New as two submits | zone_new, zone_library (one-undo) |
| A12 Delete removes only the first selected zone | zone_delete, zone_library |
| A13 Delete as N submits | zone_delete, zone_library (one-undo) |
| A14 Delete reads the raw selection | zone_delete (greyed after the delete) |
| A15 the window takes Delete from the XML pane (a filter that refuses the pane's ShortcutOverride) | zone_delete (Z1.4) |
| A16 New zone never greyed | zone_new |
| A17 Delete zone never greyed | zone_delete |
| A18 New zone's reason in the tooltip unconditionally | zone_new (`absent=`) |
| A19 Delete zone's reason in the tooltip unconditionally | zone_delete (`absent=`) |
| A20 the key action not added to the window | zone_delete (the Delete key) |
| A21 Backspace not bound | zone_delete (Backspace) |
| A22 the key action never greyed | zone_delete (`deleteKey=`) |
| A23 on a library, the program's nextId instead of the overlay's | zone_library |

The plan's arms for the click (held over click, chord over click) and for the
menu are Z2's: the click has no entry point before the menu.

**Not gated:** a real click on the buttons and a real keystroke (no window is
active in a test-case run; the seams click the button and send the key
through the shortcut map as Qt does); that a click on a view moves the focus
out of the XML pane; whether a person can read the buttons and tooltips. Hand
check, as §5 (steps 1, 2, 4 and 5; step 3 is Z2's), plus: type in the XML
pane, click a zone in the Map view, press Delete: the zone goes.

**What remains for Z2:** the right-click menu on the Key, Map and Zone views
(one builder `buildZoneMenu`, shown with `popup()`); the `menu` and
`menu-trigger` seams and the `menu=` describe field; a right-click on an
unselected zone selecting it first (§7 q2); invariant 7's amendment; the
`sampler_q9_zone_menu` case and its sabotage arms (held over click, chord
over click, the clicked key, a disabled item refusing, the label computing
its own range). The nassau-digital DESIGN §13 entry (§6, "Docs, in both") is
not written yet either.

## Z2 as built (QBX-338, 2026-11-30)

**Code:** `SSamplerViewBase::contextMenuEvent` with each view's own hit test
`menuTargetAt` (Key: the key and the zones covering it; Map: the cell and the
rectangles holding it, or nothing outside the grid; Zone: no key and no zone;
Pad: no menu); `SSamplerEditor::openZoneMenu` (select first, then the builder,
then `popup()`); `buildZoneMenu( view, key, vel )`, the one builder, whose
items call `newZone( key )` and `deleteZones()`; `updateZoneMenu_()`, which
labels and greys them from `newZoneRange( key )` and `zonesToDelete()` and is
re-run on every refresh and tap poll while the menu is open. The left click
and the right-click share one hit-test answer (`zonesOnKey`, `zonesOnCell`).
Seams `sampler-editor action="menu"` (`rightClick`: a real
`QContextMenuEvent` to the view shown; only `popup()` is skipped) and
`action="menu-trigger"` (`triggerMenuItem`: by label prefix, refusing a greyed
item); `describe()` appends `menu=<item:0|1:label;…>`. samplerui CONTRACT
invariant 7 amended (the menu is its one exception), invariant 8 amended (§7
q5), invariant 16 names the menu's key.

**The gap rule (§7 q5):** `ssamplerzones::velocityGaps` reads only the layers
with a sample (non-empty `src`; a linked asset's `link:<n>` counts).

**Labels:** `New zone C3–G3`, `New zone E3` (one key), `Delete zone 7`,
`Delete 3 zones`; a greyed item's label is followed by ` — ` and its reason.

**Gates:** `sampler_q9_zone_menu` (Z2.1–Z2.4) and `sampler_q9_empty_layer_gap`
(§7 q5, both ways). Both fail on `origin/main`: the menu case at its first
`menu=` assertion (the seams and the field do not exist there), the gap case
at exactly the three assertions the new rule changes (an empty layer is a
gap; the gap comes back on undo; an empty layer beside a sampled one closes
nothing).

**Sabotage (Z2):** 19 arms, each restored from the harness's own saved bytes
and touched; **all 19 bite, each failing first in its own section** (the
lowest failing action of the case lies in the section the arm targets; the
other five `sampler_q9`/`sampler_q7` editor cases stayed green under every
arm).

| Arm | First fails in |
|---|---|
| B1 the click preferred over the held keys | zone_menu, held-over-click |
| B2 the click preferred over the chord | zone_menu, chord-over-click |
| B3 the click rule skipped (the last key answers) | zone_menu, clicked key |
| B4 the label from `newZoneRange( -1 )`, not the clicked key | zone_menu, clicked key (label) |
| B5 New zone item never greyed | zone_menu, disabled |
| B6 Delete item never greyed | zone_menu, disabled |
| B7 `menu-trigger` does not refuse a greyed item | zone_menu, disabled |
| B8 New zone's reason in the label unconditionally | zone_menu, clicked key (`absent=`) |
| B9 Delete's reason in the label unconditionally | zone_menu, select-first (`absent=`) |
| B10 no select-first | zone_menu, select-first |
| B11 select-first on a zone already selected | zone_menu, select-first (no step) |
| B12 the Pad view gets a menu | zone_menu, Pad |
| B13 the Map view has no menu | zone_menu, select-first (Map) |
| B14 the New zone item not wired | zone_menu, clicked key (result) |
| B15 the menu stays open after a choice | zone_menu, clicked key (closed) |
| B16 the Zone view passes a clicked key | zone_menu, disabled |
| B17 the open menu not re-labelled on a tap poll | zone_menu, chord-over-click (keys let go with it open) |
| G1 an empty layer covers its window (the old rule) | empty_layer_gap, New zone's gap |
| G2 a linked asset counts as no sample | empty_layer_gap, asset |

**Not gated:** the popup on screen and a real mouse right-click (the seam
sends the real event to the view and skips only `popup()`); that the labels
and the hatching can be read. Hand check: §5 step 3, plus a right-click on the
Zone view, and the hatching of a New zone until a sample is dropped on it.
