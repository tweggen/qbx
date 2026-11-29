# Proposal 57 — Adding and removing zones in the sampler editor

**Ticket:** QBX-331. **Status:** PROPOSED (2026-11-29), not built. Written
against `origin/main` `fb006914`.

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
   - with no key held, the **right-clicked key**;
   - otherwise the **last key played**.
3. **A new zone's contents:**
   - **one empty layer**: silent, and hatched by the Map view as a velocity gap
     until a sample is dropped or an asset linked;
   - `rootKey` = the zone's **lowest** key;
   - velocity 0..127, and the core's defaults for everything else.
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
2. Else `clickedKey >= 0` (a right-click on the Key view or the Map view):
   `lo = hi = clickedKey`.
3. Else `lastKey() >= 0`: `lo = hi = lastKey()`.
4. Else refused: *"Hold the keys the new zone should cover, or play one
   key."*

Rule 1 comes before the click. A user who holds C3 and G3 and right-clicks
anywhere gets C3..G3: the hands choose, as DESIGN §7 says. Overlap with existing
zones is **allowed** (DESIGN §2: overlapping zones are how layering is done); the
status line says which zones the new one overlaps, and changes nothing else.

### 2.2 New zone

- **The composite:**
  - `add-zone keyLo=lo keyHi=hi rootKey=lo velLo=0 velHi=127` with one
    `<layer/>` and no `src`;
  - then `select-zones mode="replace" zones="<the id it takes>"`.

  The id is taken as `dropOn` takes it: the program's `nextId`, or on a library
  instance the overlay's next id, passed as `add-zone id=`.
- **Selection:** the new zone becomes the selection, so the Zone view's knobs
  and a following drop act on it.
- **One undo** removes the zone and restores the previous selection.
- **The view does not change.**

### 2.3 Delete zones

- **The composite:** one `remove-zone` per id in `rawSelection()`, in
  selection order.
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
    that changes `held_`.
- **Right-click menu** on the Key view, the Map view and the Zone view:
  - **one builder**, `SSamplerEditor::buildZoneMenu( View, int key, int vel )`,
    shown with `popup()`;
  - its items:
    - `New zone C3–G3` (the label names the resolved range);
    - `Delete zone 7` or `Delete 3 zones`;
    - each greyed with its reason as a label suffix when it would refuse.
  - **A right-click on a zone that is not selected** first selects it
    (`select-zones mode="replace"`, its own undo step, as a left click is).
    The menu then deletes what the user pointed at. A right-click on a zone
    already in the selection keeps the selection. This is a proposed reading;
    see §7 q2.
  - The Pad view gets **no menu**, because the author's answer named Key, Map
    and Zone. A pad's zone is created by a drop or a recording, as now.
- **Delete / Backspace:**
  - a window-scoped `QAction` (shortcut context `WindowShortcut`) that triggers
    Delete zones;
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
- `menu=<item:enabled:label;…>`
- `newZone=<lo-hi|refused:reason>`
- `deleteZones=<ids|refused:reason>`

`expect="0"` asserts a refusal, as for the existing actions.

## 3. Invariants (samplerui CONTRACT)

- **7 (amended).** Key, Pad and Map display and select. **The only
  exceptions:** the right-click menu of Key and Map adds and deletes zones
  (proposal 57). Nothing else in these views writes, and QBX-280 still owns
  edge dragging.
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

**New zone**
- **Held range:** `sampler-hold-keys keys="48;55"`, then `zone-new`.
  - `zones=` gains `48-55/0-127`, with rootKey 48 and one layer with no src.
  - `gaps=` shows the hatched gap.
  - `selected=` is the new id.
- **Held keys win over the click:** a right-click on key 60 while 48 and 55 are
  held makes 48..55. This needs a fixture where the click and the held keys
  disagree.
- **Clicked key:** with nothing held, a menu at key 62 makes 62..62.
- **Last key played:** with nothing held and no click, the button makes the
  zone on `lastKey`.
- **Refused:** nothing held, no click and no key played; the button is greyed
  with its reason.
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
| The click is preferred over the held keys | the held-over-click case |
| rootKey is set to 60 | the held-range case |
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

## 7. Open questions for the author

1. **Held keys or the last chord?** Holding two keys and clicking a button
   needs one hand on the keyboard and one on the mouse. The editor already
   keeps the *last chord* (`chord_`), which persists after the keys are
   released. Should New zone use the last chord when nothing is held (rule
   1b, before the click)? Proposed: **no**, keep the answer as given. The
   right-click on the key is the one-handed path, and a stale chord would
   surprise.
2. **Right-click on an unselected zone selects it first** (§2.4), as most
   editors do, at the cost of one extra undo step. Or should it act on the old
   selection?
3. **The Pad view:** should it get the menu too, with New zone on the pad's
   key, a one-key zone? Proposed: **not now**; a drop or a recording already
   creates a pad's zone.
4. **Velocity 0..127 or 1..127?** Velocity 0 is a note-off on the wire, so 0
   never plays. The core's default is 0..127, and the plan keeps it.
