# app/objects/recplan — the record planner

**HOW A RECORDING PASS LANDS ON A LANE THAT ALREADY HAS MATERIAL.** One
`srecplan::Planner` per record mode (plan 53 §5.1). `place-recording` and
`place-midi-recording` are THIN VERBS: each reads its lane once into a
`LaneSnapshot`, picks the planner for the mode it was handed, and applies
whatever the planner appended to one composite. The verb decides nothing.

## Why this is its own module

It used to live in `objects/cut`, beside the verbs it emits — and that put it
out of the EVENT side's reach for good. `tools/check_layering.py` gives
`objects/midi` the edges `{actions, model, persistence}`, deliberately:
proposal 37 §3.5 says *"objects/midi sits at the RANK of objects/cut … it is a
second window/content pair, not a layer above one, and it must stay
independent of the audio window."*

So `place-midi-recording` could name neither `srecplan::snapshot()` nor
`merge-columns` — the verb plan 53's mode A is built on — and P3 could not be
the wiring it was scoped as (QBX-181, QBX-188).

This module sits at the RANK of both. `objects/cut` and `objects/midi` each
depend on it; **neither depends on the other, and no existing edge was
broken.** One copy of the union rule, reachable from both kinds.

Its own dependencies are the floor — `{actions, model, persistence}` in the app
layer and nothing beyond `_ENG_BASE` in the engine layer. It names no concrete
clip, no concrete column and no concrete verb.

## The four rules every planner is held to

1. **A PLANNER EMITS EXISTING VERBS and never mutates the model.** Its undo is
   the composite's inverse chain, and it is testable by the verbs it emits
   rather than only through the model it leaves behind.
2. **`snapshot()` IS THE ONE READER OF LANE STATE**, and it CLASSIFIES without
   mutating. No planner may look at the lane again: a planner that read the
   live tree halfway through its own plan would be reading a tree its own
   earlier verbs have not been applied to yet.
3. **INDEX BOOKKEEPING IS THE PLANNER'S, IN APPLY ORDER** (plan 53 G10). Lane
   child indices are INSERTION order, not time order, and the verbs a planner
   emits change them: a placement and a split APPEND, adding a take preserves
   its operand's index, and `merge-columns` keeps its FIRST operand's index and
   REMOVES the others. So a plan that needs a path after it has emitted
   anything structural asks `ChildList`, never the snapshot.
4. **IT NAMES NOTHING CONCRETE.** Every verb goes through
   `srecplan::PassVerbs`, supplied by the caller's own module; every fact about
   a lane child comes from `SObject`'s kind-agnostic accessors.

## `PassVerbs` — the seam

`objects/cut` implements it as `SAudioPassVerbs` (`place-clip`, `add-take`,
`split-clip`, `remove-sample`, `merge-columns`, `set-clip-name`);
`objects/midi` implements it as `SEventPassVerbs` (`insert-midi-clip`,
`add-midi-take`, `split-clip`, `merge-columns`, `set-clip-name`) since
plan 53 P3. It follows the precedent
`SClipWindow::registerTakeColumnFactory` already set for this exact layering
problem — `smidirecordactions.cpp` wraps a clip into a take column through the
model's registered factory precisely so that *"`objects/midi` never names
STakeStack"*.

**EVERY POSITION ACROSS THE SEAM IS A TIMELINE POSITION, and the SOURCE
arithmetic belongs to the implementation.** The planner knows where the pass's
material has to start on the timeline; only the audio side knows that this
means `srcOffset + (takeStart − a)` frames into a WAV, and only the event side
knows it means a tick rebased through the clip's own window. A planner doing
that arithmetic itself would be doing it in one domain for both.

`Span::filePath` and `Span::srcOffset` are therefore the AUDIO payload, read
only by the audio implementation. An event implementation carries its own
events and ticks, handed to it by its verb for that one pass.

**A plan with no verbs REFUSES** rather than emitting nothing: an empty
composite applies as SUCCESS, which is exactly how a recording goes missing
silently (the defect `place_recording_over_earlier_clip` gates).

## The group extent `C_g`, and what `armed == false` means (plan 53 P4)

`Context::armed` is false for an un-armed member of an armed lane's edit group,
and `Context::group` is the GROUP EXTENT `C_g` — the union of the ARMED
members' own column extents `C` for this pass. Both default to "no group", and
that default is the whole compatibility story: every call written before P4
leaves `group` absent and every planner then behaves exactly as it did.

**THE RECORDER COMPUTES `C_g`, WITH THIS MODULE'S OWN ARITHMETIC.** Only the
recorder sees every armed lane of a pass, so the union is its to take; but what
`C` *is* is §3.1's rule, so `columnExtentFor()` is exported rather than
re-derived in `shell`. It deliberately does not ask whether the merge would
SUCCEED: a lane whose operands disagree on their mix parameters degrades to a
plain placement, and its `C` is still what the group should span, because the
group extent describes the BARS the pass covers and that does not change
because one lane cannot fold its own material.

With a group extent, mode A's touched set reaches `C_g` and not `[a, b)`, each
touched child is split at `C_g`'s edges where it crosses them, and the merged
column is exactly `C_g` — which is what `merge-columns`' explicit
`start`/`length` is for. That governs the ARMED lanes too (§3.4's "ONE rule for
EVERY member, armed or not"), because correspondence inside an edit group is
POSITIONAL: `seditgroups::correspondingClip` matches `startTime` AND
`getDuration()` exactly, so a member left at its own shape stops being the
armed lane's twin the moment the pass widens the armed lane's child into a
column, and every later grouped edit silently applies to one lane only.

An un-armed member runs the same plan WITHOUT the pass, which leaves §4.2's
union placeholder. Mode B gets the split at `a`/`b` and nothing stacked: it
never makes one column out of two children, so it has no extent to agree on and
what its members share is the EDGES. `overdub` and `replace` treat
`armed == false` as nothing to do (G9) — an un-armed lane losing material it was
never recorded over is the one failure here a user does not notice in time.

## `Context::takeStamp` — the recorder's name for the pass's take

`"HH:MM"`, or empty for "name nothing", which is every call that is not a live
recording. The planner composes `stakenames::recorded( n, stamp )` and emits
one `nameTake` per placement the pass landed on, because **only the plan knows
`n`**: it is one past what the operands contributed, and a column operand
contributes all of its own takes, not one. Resolving *which* take is left to
apply time (`set-clip-name take="-1"` is the active take), so the verb needs no
index.

The name is decision D5's origin marker as well as a label — `cleanup-takes`
(P6) reads it to tell a recorded take from one that came from the user's
arrangement, and `select-take take="newest"` reads it to decide which takes are
candidates. `stakenames.h` is in `app/model` for that reason: `objects/midi`
needs the same format and may not depend on `objects/cut`.

## What `snapshot()` may ask

Only `SObject`'s kind-agnostic accessors, which is what lets one classifier
serve both kinds:

| question | accessor |
|---|---|
| is it a column? | `windowTakeCount() > 0` |
| DIRECT or WRAPPED? | whether the link's own object is a window (`SClipWindow::of`) |
| how many takes, which is active? | `windowTakeCount()`, `activeWindowTakeIndex()` |
| does it carry a comp map? | `hasCompMap()` |
| its mix parameters | `SClipWindow::parametersOf`, `automationLane`, `clipFade` |

`SCut` FORWARDS all four take accessors to its content, which is what makes the
WRAPPED shape answer for the column it windows. `hasCompMap()` was added for
this module (QBX-188); `Child` carries a BOOLEAN rather than the `twCompMap` it
used to, because nothing ever read the map itself — only the
`Column` / `MappedColumn` distinction, which no planner branches on. That is
what costs this module its last engine dependency.

## Two of the five verbs come through `SActionRegistry` on the event side

`split-clip` and `merge-columns` are kind-agnostic already — the first is gated
on an event clip by `midi_clip_edit_verbs`, the second folds `insert-midi-clip`s
into a column of event takes — but they live in `objects/cut`, which
`objects/midi` may not see. `SEventPassVerbs` therefore builds them through the
registry, by name, configured from their own XML form. That is the precedent
`makeAddTrack()` in `smidifileactions.cpp` already set in that module, for this
same reason: *"a verb, not a type"*.

`SEventPassVerbs::removeChild` is **unreachable by construction** and says so
loudly rather than guessing. Only `takes` and `takes-split` reach a planner on
the event side; plan 53 §3.3 says in as many words that for MIDI `overdub` and
`replace` keep their existing meanings, which are not the audio planners'
meanings, so `place-midi-recording` keeps its own two bodies for them —
and `Replace` is the only planner that removes.

## `Context::landed` — where the pass ended up

Optional, and only the plan can answer it: "the first operand's index after a
merge, the appended index otherwise, and both AFTER every split and removal this
plan emitted" is precisely `ChildList`, rule 3's whole point. A caller
recomputing it would keep a second copy of the index bookkeeping in step by
hand, and getting that wrong addresses the WRONG child SUCCESSFULLY.

`place-midi-recording` is the caller: its input quantise is a step of the same
composite — one undo entry for one recording, not two — so it has to name the
clips the pass is on before any of the plan has been applied. The audio verb
passes null; P6's "N tracks gained a take" will want it.

## A caller may build the composite it plans into on the STACK

No verb a planner emits hands back an inverse that borrows the verb itself
(QBX-173): `unmerge-columns` owns `merge-columns`' operand recipe and column
pins, and `restore-pinned-clip` owns `remove-sample`'s pin. So the composite
and its children may die when the caller's `apply()` returns, and both
`place-recording` and `place-midi-recording` build theirs as a stack local.

Until QBX-173 the opposite held, and this section said a caller MUST hold
its composite: both inverses borrowed their forward through a back-pointer,
so a stack composite left them dangling — a SEGFAULT in
`SUnmergeColumnsAction::apply` on the first undo of a MIDI recording (P3) and
a SIGBUS in `rec_replace_cells` (QBX-172). A NEW verb added to `PassVerbs`
must keep it that way: an inverse that reads back into its forward would make
holding the plan a rule again, and the penalty for forgetting it is a crash on
undo.

## Known debt

- **`removeChild` has no event implementation** (see above). If `replace` ever
  routes through the planner for events it needs a removal verb that captures
  an event clip's whole state in its own `apply()`: `remove-sample` cannot
  restore one (not file-backed, not container-backed) and
  `SRemoveMidiClipAction` wants that state at construction time.
- **An event column resolved through its ACTIVE take only**, so a mode A
  recording over the middle of a part left the part's own bars silent
  (QBX-189). The planner was right; the column's `resolveEventClip` could not
  express two takes at once. **Fixed by QBX-189**: a comped or partial event
  column synthesises one sequence from its takes (objects/cut/CONTRACT.md).
- **`Context::group` on the EVENT side** arrived with QBX-191:
  `place-midi-recording` carries `armed=`/`groupStart=`/`groupLength=` and
  `SMidiRecorder` enumerates the members, exactly as the audio side does. The
  planner needed nothing for it — nothing in its group handling branches on
  `Context::kind` — and the kind filter is `columnsFor`'s `OtherKind`, which
  `takes_group_record_unarmed_midi` asserts with an audio member in the group.
