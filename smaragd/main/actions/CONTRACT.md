# app/actions — CONTRACT

Purpose: the command framework — SAction (apply → SApplyResult{applied,
inverse, reason}), the string-keyed registry, submission queue, undo history
(rejectedCount and the refusal record and announcement, QBX-176), QUndoStack bridge — plus generic verbs
(set-property, set-project-channels, grid/cycle/metronome/snap toggles,
toggle-playback, load-project, render).

Public headers: app/actions/*.h. The verb reference is docs/ACTIONS.md.

Depends on (engine): tw/core, tw/graph, tw/render. App edges: {model}
ONLY (Phase 6): the framework reaches the app via SAppContext, playback
toggling goes through SAppContext::setPlaybackRunning (no engine speaker
include), and load-project moved to persistence.

Invariants:
1. Every user-visible mutation is an SAction; apply() returns the INVERSE
   action (or null for non-undoable) — never mutate outside apply().
2. Actions are XML-round-trip stable (writeXml/readXml; roundtrip test);
   registration is via static initializers — the app MUST stay an OBJECT
   library or these TUs vanish at link (see main/CMakeLists.txt).
3. Rejected apply() increments SActionHistory::rejectedCount(); the test
   runner turns that into failures (testkit CONTRACT).

   **A REFUSAL REACHES THE USER** (QBX-176; the author's shape, 2026-12-07).
   `SActionHistory::onRejected_()` is the ONE place every refusal passes,
   and it does three things there, for every refused action:
   (a) LOGS it at warn level as `refused '<name()>': <reason>` (`(the action
   gave no reason)` when there is none) -- the verb name lives here and
   nowhere the user reads; (b) RECORDS it as `lastRefusal()` (verb, reason,
   serial == `rejectedCount()` after it, announced); (c) ANNOUNCES it through
   `refusalAnnounced( verb, reason, serial )`, which the main window turns
   into a TRANSIENT, NON-BLOCKING status-bar message carrying the REASON
   ALONE (`refusalMessage()`: the reason, or `genericRefusalMessage()`,
   "That edit isn't possible here.", when the action gave none), replaced by
   the next message and gone after 8 s. Never a dialog: a refused edit is a
   routine event, and a modal reachable from a `--test-case` run is a hang.

   The reason is the action's: `SApplyResult::reason`, one plain sentence
   (`return SApplyResult::refused( QStringLiteral( "Can't arm the master
   lane." ) );`). A technical why -- a plan rule, a frame position, a class
   name -- stays in the action's own log line; the user gets the plain half
   (`place-recording`'s planner is the example). `SCompositeAction` returns
   its first refusing child's reason. A refusal with no reason is still
   logged, recorded and announced, with the generic text.

   A SUBMITTER WITH A REPORT OF ITS OWN says so: it opens
   `SActionHistory::CallerReports` around its submit, and inside that scope
   (b) and (a) happen but (c) does not, so the user is told ONCE. The audio
   recorder (its skipped-lane notice), the sampler editor (its own status
   line, which now quotes `lastRefusal().reason`) and the drum-kit builder
   (its report) do. Anything else that submits is announced by the history.

   `rejectedCount()` stays: the test runner, those three submitters and the
   MIDI recorder sample it around a submit, and a Refusal's `serial` is it.
   Gates: `refusal_status_bar` (the surface, the generic text, a composite's
   reason, transience, never blocking) and one `assert-last-refusal` each in
   `live_recording_delete_refused`, `take_extents_resize`,
   `record_lane_skipped_reported` and `sampler_q7_xml_pane` (told once).
   NOT covered: a refusal during undo or redo (`reapply()` and
   `submit(…, true)` do not pass `onRejected_`), which stays silent.
4. Positions/durations in XML are FRAMES; paths are comma-separated indices.
5. Submission is synchronous today (drain on the GUI thread); do not assume
   that in action code — it may move to the engine thread (Phase 2 of
   proposal 03).
6. **THE ROOT AN ACTION'S PATHS ADDRESS LIVES IN `SAction::pathRoot_`, AND
   NOWHERE ELSE** (proposal 09 D21; enforced by `check_pathroot` job 2 since
   QBX-249). THREE funnels read that one member and nothing else:
   `applyPropagatingRoot()` copies `a->pathRoot()` onto every inverse — the
   one place that rule lives for all 83 inverse-construction sites in the
   tree — `SCompositeAction::apply()` copies the composite's root onto every
   child that names none of its own (QBX-245; see below), and
   `setPathRoot()` is what `stimeline::submitFor()`, `SMixerStrip::submit_()`
   and `SEventPassVerbs::emitVerb()` stamp an action with. An action that keeps its root in a member of its own is invisible to
   both, **and both failures are silent**: `add-track` held an
   `arrangement_`, so the `SRemoveTrackAction` it handed back was
   master-rooted and one undo of an arrangement-side `add-track` DELETED A
   MASTER LANE while leaving the arrangement's standing, and `setPathRoot()`
   was ignored so "New track" in an arrangement tab added the lane to the
   master. A base member cannot go in a member-init list, so a constructor
   taking an `arrangement` argument calls `setPathRoot()` in its BODY. Read
   `pathRoot()` rather than redeclaring either — a derived `pathRoot_` or
   `pathRoot()` SHADOWS the base's non-virtual pair, which `merge-columns`
   and `set-lane-hidden` both did.

   **A CHILD OF A COMPOSITE ACTS IN THE COMPOSITE'S ROOT** unless it names one
   of its own (QBX-245). Every edit-group fan-out in the tree — twelve sites,
   in `objects/cut`, `objects/midi` and `objects/track` — builds its children
   with a BARE index path, because the paths came out of
   `seditgroups::expandClipPaths()` and are relative to the root the composite
   is about. A child left rootless resolved them against the master, and in an
   arrangement that is the silent wrong-tree edit D21 exists to prevent: index
   `{0}` usually exists in both trees, so the edit SUCCEEDS on the wrong clip.
   It is done in the funnel for `applyPropagatingRoot()`'s own stated reason —
   twelve construction sites, and a funnel cannot be forgotten — and each of
   the twelve now also stamps its local `SCompositeAction` with `pathRoot_` so
   there is a root to hand down.

   **The limit, stated because it cannot be expressed:** an empty root means
   both "the master" and "unset", so a child that deliberately means the
   master inside an arrangement-rooted composite has no way to say so. No such
   case exists — the two verbs whose paths are master-rooted by definition
   (`extract-arrangement`, `dissolve-arrangement`) use neither a composite nor
   a `pathRoot` — and a future one needs a third state, not a widening of
   this.
7. **AFTER A REDO, THE UNDO COMMAND HOLDS THE REDO'S INVERSE** (QBX-276).
   `SActionUndoCommand::redo()` re-applies the forward through
   `SActionHistory::reapply()`, which hands back the inverse that application
   produced, and the command adopts it, deleting the old one. A redo that
   returns no inverse keeps the old one. Until QBX-276 the redo's inverse was
   deleted and the FIRST one kept, which is wrong for any inverse that borrows
   from the application that made it. `place-recording` and
   `place-midi-recording` each hold a plan and rebuild it on every apply
   (`place-sampler-recording` holds one too, but re-applies the SAME children,
   so it was never exposed); a held plan's `unmerge-columns` reads its
   operands out of the `merge-columns` child. So an undo after a redo read a
   freed `SMergeColumnsAction`. ASan reported it on every run of
   `midi_rec_union_r2`; an ordinary build crashed only sometimes, because the
   allocator usually handed the freed block straight back to the re-plan's
   own merge. Gate: `undo_redo_adopts_inverse` (`probe-reapply`, whose
   inverse knows which application stamped it).

   An inverse may therefore borrow from its forward's CURRENT application and
   nothing older: a forward may free what an earlier application made,
   provided the inverse it returns now does not reach it.

   *Correction, QBX-173:* neither recording verb holds a plan any more, and
   `unmerge-columns` no longer reads anything out of `merge-columns` — it owns
   the recipe and the column pins, as `restore-pinned-clip` owns
   `remove-sample`'s pin. The rule above still stands, and so does the gate;
   but borrowing from the forward at all also ties the inverse to whatever
   owns the FORWARD, which a composite built on the stack does not do for
   long, so an inverse that can own what it needs should.
8. **A COMPOSITE SAYS "NOT UNDOABLE" ONLY FOR A FORWARD APPLICATION**
   (QBX-187). The inverse a composite returns is flagged
   (`SCompositeAction::isInverse()`), and an inverse runs only as an UNDO,
   whose own inverse `SActionHistory::submit(…, true)` discards, or as a
   composite's ROLLBACK, which discards it too: a redo re-applies the forward
   (inv. 7). So a live-only inverse returning none (`unmerge-columns`,
   `restore-pinned-clip`) costs nothing, and an inverse composite holding one
   logs nothing. Until QBX-187 it logged "the WHOLE step is not undoable" on
   every undo of a mode-A take pass. A FORWARD composite with a null child
   inverse logs one warn line naming EVERY such child, a nested composite
   expanded to its own culprit (`'apply-composite' (child 1: 'set-property'
   (child 0)) returned no inverse`); the nested one stays silent. Gate:
   `composite_undo_log` (both directions, through the testkit's
   `apply-composite` seam for the forward one).
9. **WHOEVER APPLIES AN INVERSE OWNS WHAT THAT APPLY RETURNS** (QBX-344).
   Applying an inverse hands back the inverse's inverse, a redo, and nobody
   else holds it. The three places that apply inverses each settle it: an
   UNDO deletes it (`SActionHistory::submit(…, true)`), a REDO adopts the
   fresh inverse and deletes the old one (inv. 7), and a composite's
   ROLLBACK deletes every redo its rollback produced, after the whole
   rollback has run and before the inverses that produced them, as an undo
   does (an undo deletes the inverse composite's redo once that composite
   has finished, and the inverse itself lives on in the undo command). Until
   QBX-344 the rollback dropped them: one leaked action per rolled-back
   child, a whole composite of redos for a rolled-back nested composite.
   Gate: `composite_rollback_owns_redo` (`probe-lifetime`, which counts the
   objects its applies made and those still alive; its section (d) pins the
   undo and redo paths too).

How to test: action_roundtrip_test.exe; every qxa case exercises the
submit/apply/reject path.

Known debt: sactionhistory reaches SApplication for the current project
(shell edge); expectReject is per-element, not per-verb.

**`SAction::marksProjectClean()` (2026-08-23, default `false`) is an opt-in
hook for exactly one thing today**: `SSaveProjectAction` overrides it `true`,
and `SActionHistory::onApplied_()` calls `QUndoStack::setClean()` for any
applied action that returns true from it, AFTER any inverse has been pushed (a
`setClean()` before the push marks the position the push then leaves BELOW the
new command — dirty again immediately; irrelevant while the only override is
non-undoable, but the ordering is correct regardless). It exists here rather
than as a `name() == "save-project"` string check in the history, for the same
reason `mergeKey()`/`knownAttributes()` are hooks rather than special cases:
the history owns the `QUndoStack` and applies every action the SAME way,
scripted (`<save-project>` in a `.qxa`) or interactive (the menu's Save, which
does NOT go through this history — see `main/shell/CONTRACT.md` inv. 51 — and
calls `setClean()` by hand for exactly that reason). Before this, `setClean()`
was called NOWHERE in this repository, so a project's undo stack never went
clean after a save and `hasUnsavedChanges()` stayed true forever past the
first edit.

**A MERGE KEY MUST CARRY A GESTURE, NOT JUST A CONTROL (QBX-206).** There are
TWO merge layers and they do not bound the same thing:

- `SActionQueue::enqueue` merges only with the **pending tail**, so it is
  bounded by the drain. This is the layer that actually implements "one drag is
  one undo step".
- `QUndoStack::push` folds a new command into the one **on top of the stack**
  whenever `SActionUndoCommand::id()` (`qHash(mergeKey())`) matches, with **no
  time and no gesture boundary at all**.

So a key built from the control's identity alone — a path, a path plus a
parameter, or a constant — merges every edit that control ever receives, for
the lifetime of the stack. Two separate fader drags became ONE undo entry, and
because the stack was then one entry short, the undo after them took back the
action BENEATH them (`control_edit_undo_steps.qxa` pins both halves).

Every `mergeKey()` therefore ends with `gestureKeySuffix()`, and every
`mergeWith()` begins by refusing `!sameGesture( o )`. **Both**, redundantly:
QBX-203 measured that reverting either site alone leaves every gate passing,
because each one prevents the merge on its own — so a single-site regression
must not be able to restore the old behaviour quietly.

`SAction::gesture_` is **unique by default**, which is the safe direction and
also why almost nothing needs wiring: an action nobody stamped merges with
nothing, so a dialog, a combo box, a wheel notch, a double-click reset or a
scripted verb is one committed value and therefore one undo step — which is
what each of them already meant. Only a control that STREAMS through one
gesture has anything to say, and it says it by minting a token on
`sliderPressed` and clearing it on `sliderReleased`.

**THE TWO MERGE SITES NOW AGREE ON AN EMPTY KEY (QBX-206).** They used not to:
`SActionUndoCommand::id()` returns `-1` for an empty key, meaning "never
merge", while `SActionQueue::enqueue` compared keys for equality and **two
empty keys are equal** — so an action that overrode `mergeWith()` but no
`mergeKey()` would merge in the queue and never on the stack. It was harmless
only because `SAction::mergeWith()` defaults to `false`, i.e. because of a
second, unrelated default. The queue now skips the merge for an empty key.

**`metronome-toggle/-enable/-disable` stopped being a stub in proposal 21 L5**,
without one line of this module changing. They still only flip
`SProjectProps::Metronome`; what is new is that `SApplication` watches that
property and turns it into a live-plan rebuild, so the click joins the live lane
while the transport rolls. That is the shape a toggle verb should have — the
verb owns the STATE, the shell owns what the state MEANS — and it is why the
action needed no knowledge of the pump, the plan or the audio device.

## `set-property` is undoable on request (QBX-326)

`SSetPropertyAction` stays NON-undoable by default, which is what the toolbar's
device-rate toggle and every case written before QBX-326 mean. With
`undoable` (ctor argument, XML `undoable="1"`) its inverse is an undoable
set-property built from the state BEFORE the write: the old value when the key
was there, `unset` (remove it, `SProject::removeProp`) when it was not. File ->
Project Settings... submits one `SCompositeAction` of these per Apply, so one
undo step restores every key that Apply changed. `knownAttributes()` is now
declared: `key`, `value`, `undoable`, `unset`.
