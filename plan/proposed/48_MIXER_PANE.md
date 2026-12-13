# Proposal 48 — The mixer pane: one horizontal dock, one channel strip per lane

> **STATUS: M0-M4 EXECUTED, 2026-09-07/12. The milestone list is CLOSED.** Each
> executed milestone below carries an "as executed" section with what was
> measured and what the design did not anticipate — read those before the
> design text they follow. It rests on proposal 45 M4
> (the master lane has a row and a head) and on proposal 47 (send routing),
> both of which ARE executed — 45 M4 at `890fb00d` / `4274da86`, 47 M0-M6 at
> `eaeed762`.
>
> **RENUMBERED FROM 46 TO 48 (revision 3).** It was filed as 46 while
> `46_WINDOW_LAYOUT_PERSISTENCE.md` already held that number, and that one is
> executed and cited as "proposal 46" from CLAUDE.md, `main/shell/CONTRACT.md`
> inv. 59-60, `main/objects/track/CONTRACT.md`, `main/testkit/CONTRACT.md`,
> `docs/ACTIONS.md` and eight source files. Every one of those means the window
> layout; **none of them meant this document**, which is why this is the one
> that moves.
>
> **Revision 3 (2026-09-07) — PROPOSAL 47 LANDED, AND IT DELETES A DECISION.**
> Revision 2 was written on 2026-09-06 against a tree in which the per-track
> send tap did not exist. It does now: 47 M0-M6 built `SSendTap`, the send bus,
> the cycle break, and — M5 — **`SSendStrip`, a working sends UI in the Track
> Detail dock**. So D7's whole subject is gone:
>
> - **D7 said the sends section ANNOUNCES that it is empty.** It no longer can;
>   there are sends to show. D7 becomes an ordinary MOUNT, which is what this
>   proposal's own governing rule asks for anyway.
> - **`SSendStrip` lives in `app/timeline`**, the edge D4 already declares for
>   `SLevelMeter`. No new edge, no second spelling, and the widget is gated
>   (47 M5 sabotaged its `connect()` and five assertions failed).
> - **D5a's narrow mode has a SECOND occupant.** `SSendStrip`'s row is a
>   checkbox + a name label at `setMinimumWidth( 60 )` + a `QDoubleSpinBox` +
>   a `QComboBox` in one `QHBoxLayout` (`ssendstrip.cpp:97-125`) — the same
>   ~230 px layout minimum, against the same 60/96 px strips. The narrow mode
>   is two widgets in two modules, not one.
> - **AC4.5's contract numbers were taken while this sat.** 47 M5 claimed
>   `main/timeline/CONTRACT.md` **inv. 63** and moved the file's numbering note
>   to "currently 64". This proposal takes **64 and 65**.
>
> The Why table, the prerequisite reading, D5's diagram and the Non-goals each
> carried the same false statement and are corrected in place. **Nothing
> structural moved**: D1, D6a, D11b, D12, D13 and T11 are untouched by 47.
>
> **Revision 2** after an adversarial review against the tree (2026-09-06).
> **Six claims in revision 1 were WRONG**; each is corrected in place rather
> than quietly dropped, because each was the reason for a decision:
>
> - **D1/D3 put both extractions in `app/model`.** Neither can live there.
>   `STrack` is defined two layers up (`main/objects/track/.../strack.h`) and
>   each layer publishes only its own include dirs, so an `app/model` walk
>   cannot name `STrack` at all; and `SAppContext` exposes **no** submit and no
>   undo stack, so a helper down there cannot commit anything. Both move to
>   `app/objects/mixer`, and the SUBMIT half does not move at all (D3).
> - **D4 said mixerui needs no `app/timeline` edge.** `SLevelMeter` — the
>   widget the strip is built around — is `app/timeline/slevelmeter.h`. The
>   edge is declared, and with it **AC0.4's `sfadercurve.h` move is deleted as
>   pure churn**: its only includers are three timeline files.
> - **D6 pinned a master strip that a default project does not have.**
>   `SObject::laneHiddenByDefault()` returns TRUE for every system role
>   (`sobject.h:781`) and `appendSystemRows` returns early on it
>   (`sstdmixerview.cpp:4490`). D1 omitting hidden lanes + D2 honouring hidden
>   = a mixer with **no master strip until the user un-hides the arranger
>   lane**. D6a is the exemption.
> - **D5 said `SPluginEffectStrip` mounts "unchanged".** Its rows carry
>   Edit(70) + Reload(80) + Remove(80) px of buttons beside a name label
>   (`splugineffectstrip.cpp:335-350`), a layout minimum well over 200 px
>   against AC1.7's 60/96 px strips. D5a.
> - **D9's pruning inventory was stale.** The FOLD set left `pruneUiState` when
>   fold moved onto `STrack::isCollapsed()` to be saved with the project
>   (`sautomationlane.cpp:795-810`). That also breaks **D2's argument** — both
>   fold and hidden are model state now — without breaking its conclusion.
> - **AC0.3 said "seven call sites".** `SSMVMixerControl` has ONE
>   (`toggleTargets()`); `sstdmixerview.cpp` has eleven more, most wrapped in
>   `pruneNestedTargets()`, which revision 1's API omitted entirely.
>
> Three omissions of the same severity are now D12, D13 and D11's extension:
> the ARRANGEMENT ROOT, the project-close detach seam, and the automation
> recorder. Each is a bug class this repository has already paid for once.

Prerequisite reading, in this order. The first three each contain a sentence
that invalidates the obvious design:

1. `main/timeline/CONTRACT.md` **inv. 45** — "THE TRACK DETAIL PANEL SCROLLS; IT
   NEVER COMPRESSES". The bug it records (`qSmartMinSize()` REPLACES a
   layout-derived minimum with an explicit one rather than taking the larger)
   is the single most likely way this proposal ships broken, because a pane of
   N strips in a short dock is that same situation N times over.
2. `plan/proposed/34_LEVEL_METERS.md` and the CLAUDE.md metering table — the tap
   is a track's ROOT component, read BY POSITION, and **a page miss must DECAY**.
   A mixer is the first mount that will have thirty of them at once.
3. `plan/proposed/45_SYSTEM_LANES.md` **D10, D11, D12** — the master lane's
   place in the lane order, and why its meter tap is `getRootComponent()`.
   (D10's "a send lane exists and nothing can feed it" is CLOSED by 47; read
   it for the lane ORDER, not for the state of routing.)
4. `plan/proposed/47_SEND_ROUTING.md` **D2, D3, D9** and its **M5 as
   executed** — the tap on `SObject`, pre = post-FX/pre-fader against post =
   post-fader, the fact that **a live-owned source contributes nothing to a
   send** (which this pane's meter must not contradict), and the rules
   `SSendStrip` already implements: a row per send LANE rather than per tap,
   unticking DISABLES rather than removes, and a lane's own strip offers every
   other lane and no row for itself.
5. `main/mediabrowser/CONTRACT.md` — the precedent for a new app_ui module that
   is "the DOCK and nothing else", including how it stays out of `app/timeline`.
6. `main/pluginui/CONTRACT.md` invariant 3 (every model mutation is an ACTION)
   and the generic editor's **module-level registry keyed by slot** (the
   `fix/editor-ui-and-shortcuts` lesson).

---

## Why

**1. There is no mixer.** The only channel strip in this application is
`SSMVMixerControl` — the arranger's track HEAD, 1761 lines, in a 120 px column
beside a lane. It is wide-and-short by construction, which costs it three
things a mixer needs and it cannot have: its meter is capped at **two lanes**
(`SLevelMeter::MONITOR_LANES`, and proposal 34 measured the column as having
~13 px of slack), its buttons drop out under a **density ladder**
(`Full → Compact → Tiny`) as the lane gets shorter, and it shows **no inserts
at all**. The FX chain is reachable only through the Track Detail dock, which
shows exactly **one** track — the one that is selected.

So the question "what is on track 7, and is it louder than track 3" cannot be
answered on one screen today, at any zoom.

**2. Everything the strip is made of already exists and is gated.**
`SLevelMeter` already takes an orientation and already has a Grow mode for
showing every channel (`setGrowWithLanes`, proposal 36 B8).
`SPluginEffectStrip` already renders an ordered insert list with bypass, edit,
reload, remove, add and drag-reorder, every one of them through an action.
`SApplication::meterTick` is already the one main-thread pump that keeps
running at a static position. Proposal 45 M4 already made the master a real
`STrack` with a head. **This proposal is composition, not capability** — and
that is the reason it is worth doing now rather than after the routing work
below.

**3. What is NOT there, measured rather than assumed.** Three things a
reference mixer has that this application does not, each of which would be a
proposal of its own:

| Missing | Evidence | Consequence for this proposal |
|---|---|---|
| ~~**Sends**~~ **— CLOSED by proposal 47, 2026-09-06** | Revision 2 measured `grep -rni "sendtrack\|auxsend\|send bus"` over `main/` returning nothing. It now returns `SSendTap`, `rewireSendBuses`, `wireAsSendLane` and `SSendStrip`: 47 built the tap, the bus, the cycle break and a working UI. | D7 is no longer an announcement. The pane MOUNTS `SSendStrip`. |
| **Track pan** | `SObject::pan_` exists and is written only by `set-clip-pan` (clip properties). `grep -i pan` over `tw303a/mix/include` finds one comment and no law. CLAUDE.md: "`self:Pan` is still absent — what is missing is the pan itself". | D8: **no pan control.** A knob that moves and is never heard is worse than no knob. |
| **Pre-fader metering** | Proposal 34: the tap is the track's root component, which is post-fader, post-FX, pre-summing. "a pre-fader meter is not available without new engine work". | The strip's meter is post-fader and the tooltip says so. |

---

## The rule this proposal adopts

> **The mixer is a second MOUNT of rules the arranger already owns — never a
> second COPY of them.** Lane order, the selection broadcast, the solo/mute
> audibility rule, the fader curve, the meter's lane cap and the clip palette
> each have exactly one spelling in this tree, and this proposal adds a mount,
> not a spelling.

This repository has paid for that rule four times already — the meter and the
ear disagreeing about a nested lane (`timeline` inv. 10), paint and hit-test
disagreeing about z-order (inv. 32, shipped green for two milestones), the
loop-marker geometry (`fix/loop-behaviour`), and the take-lane body fill
(inv. 35). Each was two implementations of one rule that drifted. **M0 exists
solely to make the two shared rules shareable before there is a second mount of
them**, exactly as proposal 45's M0 split `isPathContainer()` from `isLane()`
before a second container kind existed.

---

## Part A — the shared seams (M0)

### D1. The lane ORDER is one walk: `slaneorder::flattenTrackLanes()`

Today the flattened depth-first lane list is `SStdMixerView::appendRowsFor` /
`appendSystemRows` / `rebuildRows`, producing `QVector<STrackRow>` — *track*
lanes interleaved with take and automation SUB-lanes, each carrying a pixel
height. A mixer wants the track lanes and nothing else.

**The walk goes in `app/objects/mixer`, NOT `app/model`.** It has to name
`STrack` (the arranger's own walk `dynamic_cast`s to it,
`sstdmixerview.cpp:4374`), and `strack.h` is two layers above `app/model`,
whose include dirs a lower layer cannot see. `objects/mixer` already declares
`objects/track` (`check_layering.py:156`), and `objects/cut` and
`objects/fragment` besides — it is the lowest layer that can express the type.

```
namespace slaneorder {
    struct Lane { STrack *track; SLink *link; SObject *parent; int depth;
                  bool hasChildren; SSystemRole role; };
    // Depth-first over childLinks(), then the system-lane tail in proposal 45
    // D11's fixed order (sends, then master last). FOLD state is NOT consulted
    // (D2); laneHidden() is (D2), EXCEPT for the master (D6a).
    QVector<Lane> flattenTrackLanes( SObject *root, bool honourHidden );
}
```

`rebuildRows` consumes it and adds, per lane, its fold decision, its sub-lanes
and its height — the arranger's business, which stays there. The mixer consumes
it raw.

**`collectTracks` rides the same extraction.** `sautomationlane.cpp:122-147` is
a THIRD model walk (the prune sweep's), and the absence of the system-lane tail
from it was itself a proposal-45 defect. Leaving it out of M0 would leave the
tree with three walks after a milestone whose entire purpose is to have one.

**Why this and not "the mixer walks the model itself":** two walks over a tree
with folders, hidden lanes and a system-lane tail is two places to forget the
tail. 45 D11 lists four specific ways that phase goes wrong; a second
implementation earns its own four.

**Risk, stated:** `rebuildRows` is among the most heavily gated functions in the
app. M0's acceptance criterion is therefore the **full suite green with no case
edited**, plus a unit assertion over a fixture holding folders, a collapsed
folder, a hidden lane and the master.

### D2. The mixer does NOT honour the arranger's FOLD state

A folder collapsed in the arranger hides its children's lanes; in the mixer the
children keep their strips. REAPER's MCP and the TCP have independent
visibility; Pro Tools shares Hide and does not share folder collapse.

**The reason is NOT "fold is view state and hidden is model state" — both are
model state.** Fold moved onto `STrack::isCollapsed()` so it could be saved
with the project (`sautomationlane.cpp:795-798`), and `laneHidden()` is model
state because the toggle had to be one undo step (`sobject.h:775-784`). The
distinction that survives is what each one is ABOUT: fold answers "show this
lane's children as ROWS", and a mixer has no rows; hidden answers "show this
track at all", which both mounts must agree on.

**Consequence to know rather than rediscover:** the strip count therefore does
not match the arranger's visible row count, and no gate may assert that it does.

### D3. The selection TARGETS are one spelling; the SUBMIT stays at the mount

`SSMVMixerControl` commits mute, solo, arm, edit-group, track input, monitor
mode and automation mode **over the selection, as one undo macro**, through
`toggleTargets()` → `smv_.selectionTargets( &tk_ )` — "only a gesture aimed INTO
the selection broadcasts" (`sstdmixerview.cpp:1334-1345`). A mixer strip that
toggled only the strip clicked would be a second rule, and the user would find
out which one they touched by undoing.

**What extracts** (into `app/objects/mixer/.../strackbroadcast.h`):

```
namespace strackbroadcast {
    QList<STrack *> targetsFor( SStdMixer *, STrack *clicked );
    QList<STrack *> orderByLane( SStdMixer *, const QList<STrack *> & );
    QList<STrack *> pruneNestedTargets( const QList<STrack *> & );   // structural verbs
}
```

**What does NOT extract: the submit.** Every existing commit goes through
`stimeline::submitActive` (`ssubmit.h:29`) or builds a macro on
`SApplication::app().actionHistory()->undoStack()`
(`ssmvmixercontrol.cpp:411-420`), and `objects/mixer` can reach neither —
`SAppContext` exposes no submit and no undo stack, which is the deliberate
minimalism `docs/ARCHITECTURE.md` asks for. A `submitOverSelection` down there
would mean widening `SAppContext` for one convenience. **The macro shape is
three lines at each mount and is duplicated deliberately**; what may never be
duplicated is the target COMPUTATION, which is where the rule lives.

**`selectionTargets` becomes a one-line delegating member, not a deletion.** It
has twelve call sites, eleven of them in `sstdmixerview.cpp` (1097, 1207, 1235,
1563, 1631, 1668, 1687, 1737, 2944, 4798, 4830) driving remove / indent /
outdent / group / ungroup / asset / drag — the structure-verb family the mixer
never mounts. Migrating all of them buys nothing and churns gated code; one
spelling behind a delegating member is the same guarantee at a tenth of the
risk. (Revision 1 demanded "gone, not wrapped"; that was cost with no property
attached.)

### D3a. `orderByLane` has a behaviour the extraction must not silently change

Today it sorts by **row index** and sends tracks with no visible row LAST —
"Tracks with no visible lane sort last, stably" (`sstdmixerview.cpp:1304-1316`).
D1's walk ignores fold, so a selected child of a collapsed folder has no row
today and would move from the tail to its tree position. That order is
load-bearing for `newTrackReference_()` (`sel.last()`, line 1416) and for the
top-down/bottom-up loops in indent and outdent.

**Either preserve it or change it consciously, and assert which in a unit
test.** Nothing in the qxa suite covers a multi-selection spanning a collapsed
folder, so this is a change the suite would not catch.

---

## Part B — the pane

### D4. A new module, `main/mixerui` (app_ui) — the dock and nothing else

The mediabrowser precedent, for the same reason: the pane is a UI slice with no
model of its own, and putting it in `app/timeline` would add its strips to a
6506-line file whose head widget is already 1761 lines.

Declared edges in `tools/check_layering.py`:

```
'mixerui': {'actions', 'model', 'objects/mixer', 'objects/track',
            'pluginui', 'selection', 'servicesui', 'shell', 'timeline'}
'shell':   + 'mixerui'
'testkit': + 'mixerui'
```

**The `timeline` edge is not optional and revision 1 was wrong to avoid it.**
`SLevelMeter` — the widget the whole strip is built around — is
`app/timeline/slevelmeter.h`. The alternatives are worse: moving `SLevelMeter`
down drags `tw/metering` into a lower layer's engine deps, and re-implementing
it is the second copy this proposal exists to prevent. The mediabrowser's
"no timeline" rule fits a browser that must not know what an arranger looks
like; it does not fit a module whose entire content is the arranger's widgets
mounted differently.

**Revision 3: that one edge now carries the sends section too.** `SSendStrip`
(47 M5) is `app/timeline/ssendstrip.h`, so D7's mount costs no new edge. Worth
noting because it is the second time this edge has paid for itself, and it is
the argument against anyone re-proposing a `timeline`-free `mixerui`.

**And with that edge, AC0.4's `sfadercurve.h` move is deleted.** Its only
includers are three `app/timeline` files. Moving it would be churn bought for a
constraint that no longer exists.

The `servicesui` edge is there because option KEY NAMES live in `SOpt`
(`check_layering.py` gives that as the reason for the `mediabrowser` and
`eventui` edges: "a second spelling of a key is how a setting silently stops
round-tripping"). `Mixer/sections` is an SOpt key, not a raw `SSettings` write.

Engine deps: `_ENG_BASE | {'metering', 'pages'}` — `graph` is already in
`_ENG_BASE`, and this is deliberately smaller than `timeline`'s
`{devices, events, metering, pages, playback, sources}`.

### D5. The strip, top to bottom

Pro Tools' Mix window and REAPER's MCP agree on the order, and the requester
confirmed it against them:

```
┌──────────────┐
│  Drums    ▾  │   name (editable), colour chip, narrow/wide toggle
├──────────────┤
│ FX  Comp   ▫ │
│ FX  EQ     ▫ │   INSERTS  — see D5a
│ +            │
├──────────────┤
│ S  Reverb -6 │   SENDS  — SSendStrip, mounted (D7)
├──────────────┤   ← scroll ends here
│ M  S  R      │
│ ▮▮   ┃       │   METER + FADER, pinned, never scrolled
│ ▮▮   ┃       │
│  -6.0 dB     │
└──────────────┘
```

**The fader/meter/M-S-R block sits OUTSIDE the strip's scroll area**, which is
`STrackDetailPanel`'s own rule and its own words: "the fader and the meter are
what a user looks at while the transport runs, so they stay put however far the
FX content above them is scrolled". Everything above it scrolls.

**M/S/R sit BESIDE the fader**, not above it — the requester's wording, and it
is also what makes the block a fixed height independent of the button count.

> **As built, M1 did NOT follow this**: it put M/S/R in a row ABOVE the fader
> (the diagram above shows the same). QBX-100 (2026-09-19) moved them into a
> vertical column to the fader's left, and the proposal 49 pan slider took
> the freed row. QBX-100 also asked for a square pan KNOB there; the requester
> chose to keep the slider (see `smixerstrip.cpp`). The arrangement is gated
> from widget geometry by `qxa.mixer_pane_layout`
> (`msrColumn=1|msrBesideFader=1|panAbove=1`).

**No widget in the strip that carries a layout sets an explicit minimum
height.** T1.

### D5a. The inserts AND sends sections need a NARROW mode, which does not exist yet

Revision 1 said `SPluginEffectStrip` mounts "unchanged". It cannot: each row is
a name label + a latency badge + a bypass box + **Edit (≤70 px) + Reload (≤80)
+ Remove (≤80)** in one `QHBoxLayout` (`splugineffectstrip.cpp:273-350`), plus
"+ Add Effect" at ≤200. Its layout-derived minimum width is comfortably past
200 px, against AC1.7's 60 and 96 px strips. Mounting it as-is means AC1.7
fails or the strips are 250 px wide, which is not a mixer.

Two answers, and this proposal picks the first:

1. **A narrow mode ON `SPluginEffectStrip`**, in `app/pluginui`: below a width
   threshold the row collapses to name + bypass, with Edit on double-click
   (already the row's own gesture) and Reload/Remove on its context menu. One
   widget, one registry, one set of verbs — and the Track Detail dock gets the
   same behaviour when the left column is dragged narrow, which is a defect it
   has today.
2. A separate compact list in `mixerui` reusing the strip's verbs. Rejected:
   it is a second insert UI, and the editor registry, the drop handling and the
   Missing/Unsupported states would each be re-implemented.

**This is real work in a module this proposal otherwise only mounts**, and it
belongs to M1, not to a polish milestone — AC1.7 cannot pass without it.

**Revision 3: `SSendStrip` (47 M5) has the identical problem, and it is a
SECOND widget in a SECOND module.** Its row is a checkbox + a name label at
`setMinimumWidth( 60 )` + a `QDoubleSpinBox` + a `QComboBox` in one
`QHBoxLayout` (`ssendstrip.cpp:97-125`) — the same ~230 px layout minimum
against the same 60 and 96 px strips, reached by a different route. Its narrow
mode collapses a row to the enable box + an elided lane name, with the level
and the pre/post choice on the row's context menu.

So M1 carries a narrow mode in **`app/pluginui`** and one in **`app/timeline`**,
and the cost table below says so. The alternative — one narrow mode and one
section quietly dropped from a narrow strip — is worse than it sounds: a user
who narrows a strip and loses the ability to SEE that a track feeds the reverb
has lost the answer to the question the pane exists for.

**And the Track Detail dock gets both**, which is the same argument as before:
47 M5 mounted `SSendStrip` in a dock whose left column can be dragged narrow,
so the defect is already there and is fixed for free.

### D6. The master strip is pinned at the right and does not scroll

D1's walk puts sends then the master at the tail (45 D11). In a horizontal pane
the tail is the right-hand end, which is where both reference DAWs put the
master. It goes in a **separate, non-scrolling** container beside the scroll
area, so it is on screen at every scroll position — Pro Tools' behaviour, and
the one strip a user needs while looking at any other.

Its meter needs no special case: 45 D12 already overrode
`STrack::getRootComponent()` for the master role to return the mixer's rewire,
"one answer, at the one place every consumer already asks" (verified,
`strack.cpp:480-505`).

### D6a. **THE MASTER STRIP IS EXEMPT FROM `laneHidden()`**, and without this
### decision a default project has no master strip at all

`SObject::laneHiddenByDefault()` returns **true for every system role**
(`sobject.h:781-784`) and `appendSystemRows` returns early on a hidden master
(`sstdmixerview.cpp:4489-4490`). So on a project nobody has touched, the master
LANE is not in the arranger — which is the arranger's correct default, since a
master row costs vertical space in a list of lanes and most sessions never need
one.

Compose that with D1 (hidden lanes omitted) and D2 (both mounts honour hidden)
and revision 1 shipped **a mixer whose master strip appears only after the user
un-hides a row in a different view**. AC1.2 as written would have gated that
behaviour in.

**The decision: `laneHidden()` governs the ARRANGER's row. The mixer honours it
for user tracks and shows the master unconditionally.** That is what Pro Tools
does — the Mix window shows the master whatever the track list says — and it
follows from what the two surfaces ARE: hiding a lane is about the arrangement's
row list, and a mixer without its summing point is not a mixer.

This is the one place where the two mounts deliberately disagree about a model
flag, so it is stated here, in `mixerui/CONTRACT.md`, and in the strip's own
tooltip. **The M1 fixture must be a project that has never set
`set-lane-hidden`** — a fixture that un-hides the master first would pass
whether this decision was implemented or not, which is exactly the shape of gate
this repository has shipped three times.

### D7. The sends section MOUNTS `SSendStrip` — REWRITTEN in revision 3

**What this section said, and why it is worth keeping the corpse visible.**
Revision 2 decided that the section would show one disabled row reading
"no sends (routing not implemented)", on the rule that a bound is ANNOUNCED
rather than silent (proposal 38), and because the strip's geometry and its
layout gate are easier to get right once with the section present than to
retrofit. That was the correct decision **against the tree it was written
against**, and it survived exactly one day: proposal 47 executed M0-M6 on
2026-09-06 and there are now sends to show.

**The decision now: mount `SSendStrip`, and add nothing.** It is
`app/timeline/ssendstrip.h`, reachable over the edge D4 already declares for
`SLevelMeter`, and it already implements the four rules a mixer would
otherwise have to re-decide — every one of them gated by 47 M5, which sabotaged
its `connect()` and watched five assertions fail:

| Rule 47 M5 already settled | Why the mixer must not re-decide it |
|---|---|
| A row per send LANE, not per tap — ticking one CREATES the tap | "There is a Reverb bus and this track does not feed it" must be VISIBLE, not inferred from an absence. A per-tap list makes an unfed lane invisible in exactly the mount where comparing tracks is the point. |
| Unticking DISABLES; it does not remove | `SSendTap::enabled` exists for this. A level and a pre/post choice must survive being switched off, or a user toggling a send off and on finds it back at 0 dB post. |
| A lane's own strip offers every OTHER lane and no row for itself | The verb refuses a self-send anyway; a control that exists only to be rejected is worse than one that is not offered. Load-bearing here, because D1's walk gives a SEND lane its own strip. |
| Every change commits through 47 M0's ordinary verbs | This proposal's governing rule, and D11's. |

**What the mixer adds is the narrow mode (D5a) and nothing else.** In
particular it does NOT add a plus button, a routing matrix, or a second way to
create a send lane — `add-send-lane` is proposal 45's verb and the arranger
owns that gesture.

**One thing to announce, and it is 47's, not this pane's.** 47 D9 decided that
**a live-owned source contributes nothing to a send** — an armed, monitored
track's send is silent, accepted rather than worked around. A mixer is the
first surface on which a user sees a send row lit and a send lane's meter dark
at the same time, so the send lane's strip carries that in its tooltip. This is
D11b's problem wearing a different hat: the pane must not invent an explanation
for a silence the engine already has a documented reason for.

### D8. There is no pan control, and the strip says why

**SUPERSEDED BY PROPOSAL 49 M4 (QBX-112), 2026-09-16. The strip has a pan
control.** D8's prohibition was conditional on its reason — "the value would be
stored, serialized, undoable and INAUDIBLE, which is the worst of the four
available outcomes" — and 49 M1/M2 made pan audible on every path, which
retires it.

**The disabled "Pan (not implemented)" context entry this decision specified was
NEVER BUILT**: the strip's menu has always been exactly three items (remove,
group, ungroup). So M4 had nothing to delete, and this paragraph is a doc claim
that outlived nothing — it never had code behind it at all. Recorded here
because "delete the entry" was carried forward into QBX-112's own ticket text.

The original text, for the record: *the strip's context menu carries a disabled
"Pan (not implemented)" entry with the same tooltip discipline as D7. Do not add
a knob wired to `SObject::setPan()`.*

### D9. Collapse is TWO mechanisms and they are not the same

| | Pane-wide SECTION toggles | Per-strip NARROW/WIDE |
|---|---|---|
| Where | a toolbar row on the pane: `Inserts` `Sends` `Meter` `Fader` | one button in each strip's header |
| Scope | every strip | that strip |
| Stored | an `SOpt` key, `Mixer/sections` (a bitmask) — never a raw `SSettings` write, because SOpt owns key NAMES (D4) | per-track UI state on the pane, pruned — see below |
| Undoable | **No.** A preference is not an edit to the arrangement — the `set-count-in` / `set-pre-roll` precedent | No, same reason |

**The per-strip state must join THE pruning walk, not add a second one.**
`SStdMixerView::pruneUiState` (`sautomationlane.cpp:799-810`) is the one walk
over the per-track UI-state sets — today `takesExpanded_`, `trackScale_` and the
shown-automation set — and it exists because before proposal 37 P6 there was
none: "a removed track leaves a dangling key that a later track allocated at the
same address would inherit". **The fold set is no longer among them**: fold
moved onto `STrack::isCollapsed()` to be saved with the project, and being an
ordinary object attribute it dies with the object.

That is the cheaper answer and the pane should prefer it: **if the narrow flag
can live on the track, it needs no pruning at all.** It cannot, because narrow
is a per-USER view preference (D9's own table) and `STrack` attributes are
serialized with the arrangement. So the pane keeps a set keyed by `STrack *`,
prunes it in the same shape over the MODEL, and — per D13 — holds nothing that
outlives a project.

**Narrow mode is not a density ladder.** The head's `Full/Compact/Tiny` ladder
exists because a lane's HEIGHT is imposed on it by the arrangement. A mixer
strip's width is chosen by the user, so narrow/wide is a two-state user choice:
narrow hides the name field's text beyond an elision, the inserts and the
sends, keeping M/S/R, the meter and the fader.

### D10. The dock, and the button that shows it

The **ninth** dock. Created in `SMainWindow`'s constructor with
`objectName = "dock_mixer"` — because `restoreState()` can only place docks that
already exist (shell CONTRACT inv. 4) — added to `Qt::BottomDockWidgetArea`,
**hidden on a first run**, and thereafter riding entirely on the opaque
`ui/windowState` blob like every other dock. No settings key of its own for
visibility.

Three ways to reach it, all the same `toggleViewAction()`: the View menu (where
the other eight are), a toolbar button on the transport bar, and
`Ctrl/Cmd+Shift+M`. The shortcut is window-scoped; **check it against the event
editor and the virtual keyboard first** — bare `Q` was shadowed exactly this way
(`fix/editor-ui-and-shortcuts`), and the fix there was
`Qt::WidgetWithChildrenShortcut`.

### D11. Every mutation is an ACTION, and a hidden pane does no work

- Mute, solo, arm, volume, name, insert add/remove/reorder/bypass: existing
  verbs, through D3, one macro per gesture. `pluginui` inv. 3. A fader DRAG is
  one undo step for free — `SSetTrackVolumeAction::mergeWith` coalesces on the
  path key (`ssettrackvolumeaction.cpp:70-77`) — and the redirect that turns a
  volume write into an automation POINT on a Read-family lane is INSIDE the
  action, so the mixer inherits it with no code.
- The pane's `meterTick` handler **returns immediately when the dock is
  hidden** — the Feel Flow puppet's rule ("a HIDDEN dock does no work — not
  even the model walk"), which matters more here because the walk is per strip.
- A strip scrolled out of the viewport still ticks (its meter is 8 px of paint
  and stopping it would freeze a bar the user scrolls back to), but a **page
  miss idles it**, never holds. Proposal 34: "A page miss must DECAY the
  meter." This is what every visible arranger head already does, one probe per
  tick, so N strips cost what N heads cost.
- Double-click resets a value control to its default, through
  `sdefaultreset::onDoubleClick` — the fader to **exactly 0.0 dB** via a direct
  dB commit, because the integer fader's curve does not round-trip
  (`sDbToFader(0.0)` is tick −191 and back is +0.0625 dB).

### D11a. The fader is a THIRD automation control, and two of its three
### obligations are UI-side

`SAutomationRecorder` (proposal 37 P6) is fed by the arranger fader AND the
plugin parameter slider, and neither obligation is inside the action:

| Obligation | Where it lives today | What a mixer fader that skips it does |
|---|---|---|
| Offer each drag tick to the recorder and return if taken | `ssmvmixercontrol.cpp:107-120` | Submits an action **per slider tick** during a Touch/Latch/Write pass — thirty undo entries a second, the precise thing P6 exists to prevent |
| Pump the READ value from `meterTick` while a Read-family lane exists | `pumpReadValue`, `ssmvmixercontrol.cpp:1738-1762` | Freezes at the last hand value while the arranger's fader follows the curve — two faders on one track disagreeing on screen |
| Redirect a write to an automation POINT | inside `SSetTrackVolumeAction` | nothing; inherited |

The mixer fader does all three. The double-click reset must also route through
the recorder while a pass is open, for the same reason the ordinary drag does.

### D11b. The meter reads AUDIBILITY and the LIVE path, not the track's flags

The head's meter tick is not "probe and draw". It idles on
`!ssolo::isLaneAudible(...)` — which `main/timeline/CONTRACT.md` inv. 10 records
MUST NOT be re-derived locally, because two local copies of the
direct-children-only rule are exactly how the meter and the ear came to
disagree about a nested lane — and it has a whole branch reporting the pre-FX
INPUT level for a monitored track, because a live-owned lane has **no frozen
pages to read** (`ssmvmixercontrol.cpp:1195-1223`).

A mixer strip that just runs a probe therefore shows a **dead meter on every
armed or monitored track** and a **lit meter on a solo-muted nested lane**. Both
are the shipped bug inv. 10 exists to prevent. The strip calls the same two
rules.

### D12. WHICH arrangement — the pane follows the active tab and stamps its root

Selection is per-`SStdMixer` (`sstdmixer.h:147-149`), every action carries a
`pathRoot` (`saction.h:70-71`), and `stimeline::submitActive` stamps the
**active tab's** root onto whatever it submits (`ssubmit.cpp:24-35`). A pane
that shows the master arrangement while the user works in a second tab would
broadcast over the wrong selection and resolve its paths against the wrong tree.

**The pane follows `SViewTabs`' active root** and stamps that root on every
action it submits — never `submitActive` blind, and never the master root by
default. This repository has already shipped the wrong-root bug once:
`SClearSelectionAction` honours `pathRoot_` and the convenience helper does not
set one, so Ctrl+Shift+A cleared the master's selection from any tab
(`fix/editor-ui-and-shortcuts`).

A known narrowing inherited rather than introduced: `SPluginEffectStrip`
resolves against the master root only (`splugineffectstrip.cpp:197-209`). The
mixer does not fix that here; it is named so it is not later discovered as this
proposal's doing.

### D13. Project close and open: the pane joins the detach seam

`closeProject()` clears the undo stack (releasing the track pins that
`SRemoveTrackAction` holds), calls `destroyDocksToolbars()` — which explicitly
detaches the three track-holding panels, `detachTrackDetail` /
`detachClipProperties` / `detachEventEditor` (`smainwindow.cpp:871-899`) — and
then deletes the project.

A pane holding one `STrack *` and one `twLevelProbe` per strip, not on that
list, **dereferences freed tracks on the next 33 ms tick**. That is a crash, not
a glitch, and it is the same class as the `SCut` revalidation UAF and the
`SViewTabs` dangling-root hazard, both of which this tree already fixed by
wiring lifetime from the first commit rather than later.

The pane's `detachProject()` joins the list, drops every strip and every probe,
and the strips hold their tracks as `QPointer`. **A teardown gate is judged by
EXIT CODE, not by an assertion** — the `plugin_native_editor_teardown_safe`
precedent, where the crash is the assertion.

---

## Traps

Each of these has already happened once in this tree, at the file named.

**T1. `qSmartMinSize()` REPLACES the layout minimum.** `main/timeline/CONTRACT.md`
inv. 45. A 100 px floor on a section needing 450 told the dock it fitted, and a
`QBoxLayout` handed less than its minimum does not refuse — it distributes the
shortfall and the children overlap. The pane is this situation once per strip
plus once for the pane. **The gate is a GEOMETRY gate** (crushed/overlap counts
from `sAuditLayout`), watched failing at a short dock height, because a
screenshot proves nothing under `QT_QPA_PLATFORM=offscreen`.

**T2. A never-shown widget receives no resize event**, so its layout never
runs. `sSettleLayout()` (`WA_DontShowOnScreen` + `show()` + three layout
passes) is the only way to measure one. The tell that you got this wrong is
**identical counts at two different sizes**.

**T3. Deleting the widget under the hand.** The head's rebuild uses
`deleteLater` and says why. A pane that rebuilds every strip on every model
signal will delete the fader mid-drag; rebuild on STRUCTURE changes only
(tracks added/removed/reordered/hidden), and let per-track signals update the
strip in place.

**T4. The generic plugin editor's registry is keyed by SLOT, module-level.**
`SPluginEffectStrip::isGenericEditorOpenFor()`. A second mount of the strip
must reuse it and must not mint a duplicate editor for the same slot — that was
the shipped bug in `fix/editor-ui-and-shortcuts`, where the registry lived on
the strip and a rebuilt strip made a second window.

**T5. The meter's lane rules.** It reports `min(wantLanes, page->channels())` —
the width of the PAGE IN HAND, never the tap's declared width — and a cached
page whose width no longer matches its producer is a **MISS**, not audio
(reading `channelPtr(1)` of a width-1 page is out of bounds). The pane's strips
use **Grow** mode where the strip is wide enough and the **2-lane cap** where
it is narrow, and the cap is announced in the tooltip exactly as the head's is.

**T6. `test_sawtooth.wav` cannot gate a channel claim** — its two channels are
byte-identical, and 80 of ~90 cases use it. The lane gate is a **PAIR**:
`test_stereo.wav` must show two lanes that differ, and `test_sawtooth.wav` must
have a lane-delta assertion REJECTED. Only a real per-channel meter passes both.

**T7. INI ownership.** Any qxa case that writes `Mixer/*` declares in its header
that it OWNS those keys, restores them, and is `RUN_SERIAL`. Never gate on the
**md5** of `smaragd.ini` — `QSettings` rewrites the whole file from its own map
and does not promise section order.

**T8. A per-track UI-state key outlives its track** unless it joins the pruning
walk. D9.

**T9. `RUN_SERIAL` is already 41 tests and it is the floor on `-j`.** The mixer
cases are layout and model assertions with no wall-clock bound, so **only the
INI-writing ones are `RUN_SERIAL`**. Do not mark the rest.

**T10. Selection highlight follows the selection SET, not just the primary** —
the head is wired to both selection signals for that reason.

**T11. `sAuditLayout` AUDITS HEIGHT ONLY, so the pane's own gate is blind to
the axis it will fail on.** `sHonestMinHeight` / the crushed test compare
`a->height() < minH` and nothing else (`smainwindow.cpp:3097-3115`) — which was
right for a vertical dock. A `QHBoxLayout` handed less than its minimum WIDTH
shrinks its children side by side and they **do not overlap**, so a horizontally
crushed pane reports `crushed == 0, overlap == 0`. Shipping AC1.7 on the
existing audit would be this repository's fourth gate that sits beside the layer
its defect lives in (proposal 39 M2, proposal 41 M5, `fix/take-lane-domain`).
**The audit gains an `sHonestMinWidth` twin and the sabotage is a width crush.**
Also: `scrollNeeded`'s `findChild<QScrollArea *>()` returns the FIRST of the
pane's N+1 scroll areas — the pane audit names the one it means.

**T12. A system lane is HIDDEN by default.** D6a. Any fixture that un-hides the
master before asserting the master strip passes whether D6a is implemented or
not.

**T13. A track-holding dock that is not on the detach list crashes on close.**
D13.

**T14. `stimeline::submitActive` stamps the ACTIVE TAB's root.** D12. A pane
that submits through it while showing a different arrangement edits the wrong
tree, and the failure is silent — the action resolves an empty path and does
nothing.

---

## Milestones, acceptance criteria and gates

Every AC below carries this repository's standing rule: **a gate that was not
watched FAILING on the pre-fix binary has not been shown to bite.** Where an
assertion could pass under a plausible wrong implementation, the sabotage is
named.

### M0 — the shared seams (pure refactor, nothing on screen)

- **AC0.1** `slaneorder::flattenTrackLanes()` exists in **`app/objects/mixer`**
  (D1 — `app/model` cannot name `STrack`); `SStdMixerView::rebuildRows` and
  `collectTracks` both consume it; no `.qxa` case is edited.
- **AC0.2** The flattened order is IDENTICAL before and after over a fixture
  holding folders, a collapsed folder, a hidden lane and the master lane.
- **AC0.3** `strackbroadcast::{targetsFor,orderByLane,pruneNestedTargets}`
  exists in `app/objects/mixer`; `SStdMixerView::selectionTargets` becomes a
  one-line delegating member (D3 — not a deletion; twelve call sites, eleven of
  them structure verbs the mixer never mounts).
- **AC0.4** `orderByLane`'s "no visible row sorts LAST" behaviour (D3a) is
  either preserved or changed deliberately, and a **unit test says which**.
  Nothing in the qxa suite covers a multi-selection spanning a collapsed folder.
- *(Revision 1's `sfadercurve.h` move is deleted — D4.)*
- **Gate:** the FULL suite green with **no case file changed** (that is the
  assertion — a refactor that needed a case edited is not this refactor), plus a
  new `laneorder_test` for AC0.2/AC0.4 and `action_roundtrip_test` unchanged.

### M0 as executed (2026-09-07)

Shipped as committed. `slaneorder::flattenTrackLanes()` and
`strackbroadcast::{targetsFor,orderByLane,pruneNestedTargets}` in
`app/objects/mixer`; `SStdMixerView::rebuildRows` is one walk plus a per-lane
row fold, and the three head members are one-line delegating members.
`appendSystemRows()` is retired with its four rules carried forward in a
tombstone where it stood.

**AC0.4 / D3a resolved as PRESERVED.** "A track with no visible lane sorts
LAST" was an ARTIFACT of `rowIndexOfTrack()` answering -1 rather than a
decision, and it survives because the arranger's row list IS the flattened
walk with fold and hidden honoured — so a track absent from it is exactly a
track with no row. `laneorder_test` is the only thing that says so: the one
shape distinguishing the two orders is a multi-selection spanning a COLLAPSED
folder, and nothing in the qxa suite covers it.

**TWO CLAIMS IN D1 WERE STALE, both found by trying to execute them.**

1. **AC0.1's second consumer does not exist.** D1 calls `collectTracks` at
   `sautomationlane.cpp:122-147` "a THIRD model walk (the prune sweep's)".
   Proposal 46 M3 deleted it, and the file carries a tombstone saying so.
   Revision 2 caught the neighbouring half of that same deletion ("D9's
   pruning inventory was stale") and did not follow it through.
2. **A DIFFERENT `collectTracks` has the very bug the shared walk prevents.**
   `spluginnativeeditor.cpp:172` walks `childLinks()` only, so
   `restoreOpenEditors()` misses the master lane and every system lane —
   proposal 45 AC4.6's shape again. An editor left open on a master-lane
   insert is not restored on load. **Not fixed:** it is a legitimate consumer
   (`pluginui` already declares the `objects/mixer` edge), but
   `restoreOpenEditors()` returns early in `--test-case` mode, so the fix
   would be ungated — and M0's entire claim is that it changes nothing.

**Also found: SEND LANES HAVE NO ARRANGER ROW** — zero mentions in
`sstdmixerview.cpp`, though 45's design text says the tail is "sends above,
master last". `slaneorder.h` records it and offers `SystemLanes::All`; the
arranger keeps asking for `MasterSubtree`, so the row count is unchanged.

**The test caught an error in the AUTHOR's expectations**, which is worth
recording because it is the same class of mistake the milestone exists to
prevent: un-hiding the master lane does NOT reveal its conductor lane —
`laneHiddenByDefault()` is true for every system role, so hidden is per lane.
One check was passing vacuously as a result; both were fixed and the per-lane
rule is now pinned before the check that depends on it.

**Suite:** 367/367 passed, 0 failed, 455 s at `-j4`; 370 registered / 367 run
/ 3 Not Run (Disabled), reconciled both ways — the disabled three are the
macOS-only `au_*` trio. **No case file changed**, which is AC0.1's actual
assertion. **Watched failing under five sabotages**, three of them cleanly
disjoint: fold ignored everywhere (7 checks), the system tail appended FIRST
(4), the D6a exemption descending (2 — the mixer-pane pair only), lane-less
tracks sorting FIRST (2 — the AC0.4 pair only), any multi-selection
broadcasting (1 — the aimed-outside check only).

### M1 — the pane, the strips, inserts, fader, meter, M/S/R

- **AC1.1** A `Mixer` dock exists, ninth, `objectName="dock_mixer"`, hidden on a
  first run, restored from `ui/windowState`, reachable from the View menu, a
  toolbar button and the shortcut. (shell CONTRACT **inv. 7** is the dock rule;
  inv. 4 is the restore ORDER it depends on.)
- **AC1.2** One strip per lane of D1's walk, in that order; a hidden USER lane
  has no strip; a collapsed folder's children DO have strips (D2); **the master
  strip is present on a project that has never called `set-lane-hidden`**
  (D6a, T12) and is pinned right.
- **AC1.3** The strip's sections are in D5's order, and the fader/meter/M-S-R
  block is outside the scroll area.
- **AC1.4** M, S and R over a **multi-selection** are **one undo step** and
  drive every target to the pressed state; a gesture aimed at a strip OUTSIDE
  the selection acts on that strip alone (D3's rule, both halves).
- **AC1.5** The fader commits `set-track-volume`; a drag is one undo step; the
  arranger head and the mixer strip show the same value after either moves.
- **AC1.6** The inserts section reaches the render (add, bypass, remove,
  reorder) and **reuses** the slot's existing editor rather than minting a
  second (T4); `SPluginEffectStrip` has a narrow mode (D5a) and the Track Detail
  dock gets it too.
- **AC1.6a (revision 3)** The sends section is **`SSendStrip` mounted** (D7),
  not a second sends UI: ticking a row creates the tap, unticking DISABLES it
  and the level and pre/post survive, a send lane's own strip has no row for
  itself, and every change is one of 47 M0's verbs. `SSendStrip` has a narrow
  mode (D5a) and the Track Detail dock gets that too.
- **AC1.7 (the layout gate)** At dock heights 180 / 260 / 500 px and strip
  widths 60 / 96 px, `crushed == 0` and `overlap == 0` **on both axes** (T11),
  and the pane SCROLLS instead of compressing.
- **AC1.8** The pane submits with the ACTIVE TAB's `pathRoot` (D12): a
  broadcast made while a second arrangement tab is active edits that
  arrangement, not the master.
- **AC1.9** Closing a project with the pane open and letting one meter tick fire
  does not crash (D13).
- **Gates:** new qxa `mixer_pane_strips` (AC1.2, incl. the default-project
  master and the fold/hidden pair), `mixer_broadcast` (AC1.4/1.5),
  `mixer_inserts` (AC1.6), `mixer_sends` (AC1.6a — over a project with a send
  lane, in the shape 47's `send_strip_ui` already uses),
  `mixer_pane_layout` (AC1.7), `mixer_path_root`
  (AC1.8), `mixer_close_teardown` (AC1.9, **judged by EXIT CODE** — the
  `plugin_native_editor_teardown_safe` precedent). New verbs
  `assert-mixer-pane`, `assert-mixer-layout`, `mixer-strip-toggle`.
  `action_roundtrip_test` gains all three.
  **Watched failing:** AC1.7 twice — once with a `setMinimumHeight()` restored
  on the strip content (the T1 shape, which reproduced 13 crushed / 7 overlap at
  200 px and 0/0 at 500 in `fix/detail-pane-layout`) and once with a **width**
  crush, which the pre-T11 audit reports as 0/0 and is the whole reason for the
  twin; AC1.4 with the broadcast replaced by a single-track commit; AC1.2 with
  the system-lane tail dropped from the walk AND with D6a's exemption removed
  (two different failures); AC1.8 with `submitActive` used blind; **AC1.6a with
  unticking REMOVING the tap instead of disabling it** — 47 M5's own sabotage,
  which bit the two assertions that check the level and the mode survive, and
  which a second mount can reintroduce without touching `SSendStrip` at all.

### M1 as executed (2026-09-08)

The dock, the pane, the strip, D5a's two compact modes, three verbs and six
qxa cases. Every acceptance criterion is met; three of them cost a design
correction and one is not gateable in the shape AC1.9 imagined.

**THE SECOND MOUNT BROKE THE FIRST ONE, and it is exactly what this proposal's
governing rule is about.** `SLiveMonitor::takeInputPeak()` CLEARS the source's
peak — `twLiveInputSource::takePeak()` against its own documented `peekPeak()`
twin. Harmless while the arranger track head was the only caller; with the
pane ticking on the same 33 ms broadcast, whichever ran second read 0 and its
meter sat dead. **Exactly one mount may TAKE and every other must PEEK.**
`peekInputPeak()` added; the head keeps taking, and so keeps clearing.

**D12 WAS IMPLEMENTED WRONG FIRST, and the failure mode is silence.** The
strip used `stimeline::submitActive`, which stamps whichever editor TAB is
active. A pane showing a different arrangement than the tab in front then
submits an action that resolves an empty path and DOES NOTHING — no refusal,
no log line, nothing to notice. `SMixerStrip::submit_` now stamps the strip's
own arrangement. `mixer_path_root` asserts both halves, because the first
alone would pass if the action reached both trees.

**AC1.9's shape had to change, and the reason reshaped every seam.** A
`--test-case` run NEVER BINDS ITS PROJECT INTO THE WINDOW: `SActionRunner`
builds it straight on `SApplication` and `main.cpp` calls
`adoptCurrentProject()` only when `!testMode`, its own comment saying so. The
live pane reports `strips=0` for a whole scripted run — measured before the
fix. Every seam therefore builds a pane on demand, which is why
`describeTrackDetailLayout` and `describeSendStrip` already build their own
panel. **Consequence recorded rather than hidden:** a gesture and the
assertion after it run against DIFFERENT pane instances, so what is gated is
the VERB PATH and never widget-state persistence; anything that IS per-pane
view state (the narrow flag) cannot be asserted this way at all, and
`mixer_inserts` says so where that assertion would otherwise sit.

**AC1.7 COST FOUR LAYOUT FLOORS, every one found by measuring:**

| Floor | Measured | Answer |
|---|---|---|
| A pinned widget reads as crushed | a 20×20 button whose hint is 28, ×12 | `sHonestMinHeight` honours an explicit fixed size as the author's number. The detail-pane gate is untouched: its defect was `setMinimumHeight()` alone (min != max) |
| Three 20 px squares do not fit 60 px | `SMixerStrip(w 60<72)` | narrow uses 16 px squares, drops the dB readout, margins to 1 |
| **A `QScrollArea`'s own minimum** | ~113 px, wider than a WIDE strip | the name header moved OUT of the scroll area — a deliberate departure from D5's diagram, and the better shape: a strip's name is its identity, so D5's own rule for the fader block applies to it at least as strongly. Narrow hides the scroll area outright |
| **A `QLabel`'s minimum width is its FULL TEXT** — the one that actually held 96 px hostage | 91 px for an ordinary generated name; with the toggle and margins, exactly the 113 the strip was reported as owing | the name ELIDES at both widths, as a fixed-width column must; the full name stays in the tooltip and in `describe()` |

**And T11's width twin had to ask the LAYOUT, not the leaf.** The first
version compared every widget's own `minimumSizeHint().width()` and
immediately reported the *Track Detail* dock crushed: `SPluginEffectStrip`'s
Edit button is `setMaximumWidth( 70 )` against an 81 px hint — an author
squeezing a leaf on purpose, where a too-short widget in a vertical stack
pushes its neighbours into each other. Asking only widgets that CARRY A LAYOUT
is precisely T11's sentence and has no benign reading.

**D5a is TWO widgets in TWO modules, as revision 3 predicted**, and the FX
strip's own 113 px is what made AC1.7 fail rather than the >200 px revision 2
estimated. `SPluginEffectStrip::setCompact` and `SSendStrip::setCompact`; the
Track Detail dock keeps the full row in both, which `mixer_inserts` asserts
from both sides.

**Measured:** `crushed 0 / overlap 0` at 96 px and 60 px strips against pane
heights 180 / 260 / 500, on BOTH axes, plus scroll-instead-of-compress at a
200 px pane.

**THE SABOTAGE PASS FOUND A VACUOUS GATE, which is what it is for.** Five
sabotages; four bit immediately and three of those are cleanly disjoint:

| Sabotage | Bites |
|---|---|
| S1 D6a removed (`alwaysShowMaster = false`) | 3 cases |
| S3 the broadcast replaced by `{clicked}` | `mixer_broadcast` alone |
| S4 D12's stamp dropped | `mixer_path_root` alone |
| S5 the FX strip's compact mode dropped | `mixer_inserts` alone |

**S2 — D2 removed outright, the pane switched to `Fold::Honour` — BIT
NOTHING.** Every case passed with the feature deleted. `collapse-track` drives
`SStdMixerView::toggleTrackCollapsed()`, the fold triangle's own call, and a
`--test-case` run has no bound arranger, so the verb is a **no-op**: measured
directly, `assert-lane-view collapsed="1"` reads FALSE immediately after it.
No verb writes `STrack::setCollapsed()` without the arranger, so no script can
put the model into the state D2 is about.

Fixed by moving the claim to where it can bite. `SMixerPane::walkOptions()` is
a static returning the pane's own options, `rebuildStrips()` its only caller,
and `laneorder_test` asserts it — the pane's CHOICE — and then the order that
choice produces over a collapsed folder set on the model directly. The honest
split: the behaviour is the walk's, the choice is the pane's. S2 re-run: **2
failing checks**. The qxa case now states in place why it does not assert D2.

**Suite:** 373/373 passed, 0 failed, 395 s at `-j4`; 376 registered / 373 run
/ 3 Not Run (Disabled) — the macOS-only `au_*` trio — reconciled both ways.

**What M1 did NOT build**, beyond the proposal's own non-goals: the four
pane-wide section toggles are plumbed (`setSectionsVisible`) and have no UI or
storage — that is M2, which also owns the narrow flag's persistence.

### M2 — collapse, persistence, pruning

- **AC2.1** The four pane-wide section toggles hide and show their section in
  EVERY strip, survive a restart through the `Mixer/sections` **SOpt** key, and
  put nothing on the undo stack.
- **AC2.2** The per-strip narrow toggle keeps M/S/R, the meter and the fader,
  and hides the name text, the inserts and the sends.
- **AC2.3** Removing a track removes its narrow-state key: a new track that
  lands at the same address is WIDE. (T8 — sabotage: skip the prune and assert
  the inherited state.)
- **AC2.4** With every section off, the pane is still usable and the layout gate
  still reads 0/0 on both axes.
- **Gates:** `mixer_sections` and `mixer_narrow_strip` (both `RUN_SERIAL`, both
  declaring `Mixer/*` ownership per T7), plus `mixer_pane_layout` re-run with
  sections off.

### M2 as executed (2026-09-09)

The pane-wide section toggles, the per-strip narrow flag, and two cases.
**D9's premise turned out to be STALE, in exactly the shape M0 found in D1**,
so the narrow flag went somewhere D9 says it cannot.

**D9 says the flag "cannot" live on `STrack`** — *"narrow is a per-USER view
preference and `STrack` attributes are serialized with the arrangement"* — and
prescribes a pane-owned `STrack*`-keyed set joined to
`SStdMixerView::pruneUiState`. Both halves are out of date:

- **`pruneUiState()` was RETIRED by proposal 46 M3.** Only tombstones remain,
  so there is no walk to join.
- **The three sets D9 names as still being in it** — `takesExpanded_`,
  `trackScale_` and the shown-automation set — **all moved onto `STrack` in
  that same milestone**, and every one of them is a per-user view preference
  serialized with the arrangement. The reason D9 gives for excluding narrow
  excludes its four siblings equally.

D9's own next sentence is the one that survives: *"if the narrow flag can live
on the track, it needs no pruning at all."* It can, so it does — a fifth
sibling, serialized only when true, not undoable, not dirtying the project.

**Two things fall out, and both are asserted rather than assumed:**

1. **The flag survives a fresh pane, which closes M1's own documented
   limitation.** Every seam builds a pane (shell inv. 62), so under D9's
   pane-owned set a toggle would have been invisible to the very next
   assertion — which is precisely why M1's `mixer_inserts` had to record that
   it could not assert narrow at all. It now can, and does.
2. **AC2.3's hazard cannot arise.** A dangling key inherited by a later track
   allocated at the same address is impossible when there is no key. Asserted
   anyway — remove a narrowed track, drain the deferred deletes, add a new one,
   assert it is WIDE — because "cannot arise" is a claim about the
   implementation and the case checks the behaviour.

**The sections are `SOpt::MixerSections`**, a bitmask (1 inserts, 2 sends,
4 meter, 8 fader), default 15, **re-read on every rebuild**: a pane that only
honoured the mask it was born with would show the defaults forever, since every
seam and every project open builds a fresh one. Not undoable — the
`set-count-in` / `set-pre-roll` precedent — and a SOpt key rather than a raw
`SSettings` write, because that module owns key NAMES (D4).

**AC2.4 measured:** with every section off (`mixer/sections = 0`), the layout
gate still reads `crushed 0 / overlap 0` at 96 px and 60 px strips against pane
heights 180 / 260 / 500. That is the shape most likely to produce a zero-height
container and an overlap.

**Watched failing — three sabotages, each biting exactly one case:** the stored
mask ignored on rebuild (`mixer_sections`), narrow never reaching the track
(`mixer_narrow_strip`), and a new strip never reading the track's flag
(`mixer_narrow_strip` again, by a different route).

**Suite:** 375/375 passed, 412 s at `-j4`; 378 registered / 375 run / 3 Not Run
(Disabled) — the macOS-only `au_*` trio.

**ONE UNREPRODUCED FAILURE, named rather than buried.** The first full run
after M2 landed showed `qxa.metronome_click_while_recording` failing with
*"expected 0 click(s), found 8"* — its `ClickWhileRecording=false` phase
reading true. It had passed in all three earlier full runs (M0's and M1's), so
M2 is the delta and it deserves an explanation this milestone does not have.
What is established: **5/5 in isolation**, **375/375 on the very next full
run**, and **3/3 over the metronome + mixer neighbourhood at `-j4`** — 9 passes
against the one failure. The plausible neighbour is that M2 adds one new INI
writer, `mixer_sections`, to a suite whose INI-ownership convention CLAUDE.md
already records as "the residual hazard, not the locking"; both cases are
`RUN_SERIAL` and each restores its own key, so no mechanism has been
demonstrated. Two mechanisms WERE considered and ruled out by reading: the
pane does not make every process touch `SSettings` (`rebuildStrips()` is
reached only through the seams in a scripted run, and the plugin scan
instantiates `SSettings` in every process regardless). **Root cause not
established; treat it as open.**

**NOT gated:** the toolbar row of four section buttons itself — D9 puts them on
the pane and M2 wires the mask they would write, but there is no verb for a
toolbar any more than for a context menu, so the buttons are hand-verified and
`set-option` is what the case drives. Same for the strip's own narrow button:
`mixer-strip-toggle control="narrow"` drives the code it calls, not the click.

### M3 — meters, audibility, and the live path

- **AC3.1** Every strip's meter reads its own track: with two tracks at
  different gains, the two meters differ in the direction the gains do.
- **AC3.2** The **lane PAIR** (T6): `test_stereo.wav` shows two lanes that
  differ; `test_sawtooth.wav`'s lane-delta assertion is REJECTED.
- **AC3.3** A page MISS decays a strip's meter to the floor; it never holds.
- **AC3.4** The master strip's meter reads the mixer's rewire (45 D12) and is
  non-silent while the arrangement is — **on a default project** (D6a).
- **AC3.5** With the dock HIDDEN, the tick handler does no per-strip work
  (asserted by a counter on the pane, not by timing).
- **AC3.6 (D11b)** A solo-muted nested lane's strip meter is DARK, and an
  ARMED/monitored track's strip meter is LIT — the second one reading the
  pre-FX input level, because a live-owned lane has no frozen pages. Both
  through `ssolo::isLaneAudible` and the head's own monitored branch, never a
  local copy.
- **Gates:** `mixer_meter_lanes`, `mixer_meter_master`, `mixer_hidden_no_work`,
  `mixer_meter_audibility` (`RUN_SERIAL`, `SMARAGD_CAPTURE_SPEED=1`, the L1b
  paced `file:` input — the shape `monitor_through_chain` already uses).
  **Watched failing:** AC3.2 with the meter fed `min(2, lanes)` of channel 0
  duplicated — which passes over `test_sawtooth.wav` alone and is exactly the
  defect that made `channel_assert_dupmono` incapable of detecting a narrow
  sink; AC3.6 with the probe run unconditionally.

### M3a — the fader as an automation control (D11a)

- **AC3a.1** A Touch pass driven from the MIXER fader commits **one**
  `set-automation-points` for the gesture and is reverted by ONE undo — the
  `automation_write_pass` shape, through the other fader.
- **AC3a.2** While a Read-family `self:Volume` lane exists, the mixer fader
  DISPLAYS the curve's value at the position being heard, and a fader being
  RECORDED is exempt (it shows the hand).
- **AC3a.3** A double-click reset during an open pass goes through the recorder,
  not through a bare `set-track-volume`.
- **Gate:** `mixer_write_pass` (`RUN_SERIAL`). **Watched failing** with the
  `writeTick` offer removed — expect an action per slider tick, which the
  undo-count assertion reads directly.

### M3 as executed (2026-09-12)

The meters, the audibility rule and the live path. **Three structural changes
had to land before a single meter could be asserted**, and each is a bug the
milestone found rather than a design it followed.

**THE PANE TAKES THE BROADCAST, not each strip.** `mixerui/CONTRACT.md` inv. 5
says a hidden dock does no work *"not even the model walk"*, and a gate inside
each strip has already walked by the time it runs. One connection instead of
N, and AC3.5's counter falls out of the same change. Fixed on the way: the
strip's early-out was `!meter_->isVisible()`, which never did what it looked
like — a strip scrolled out of a `QScrollArea` is still visible, and inv. 5
explicitly requires such a strip to keep ticking.

**CONTRACT INV. 7 WAS BEING VIOLATED IN PRODUCTION, and the first meter found
it.** M2 connected `SProject::arrangementChanged` straight to
`rebuildStrips()`; that signal fires from the action chokepoint after EVERY
action, so every verb destroyed and rebuilt every strip — seven rebuilds for a
ten-action script. Inv. 7's own words are *"a pane that rebuilt every strip on
every model signal will delete the fader mid-drag"*, so that hazard was live in
the shipped code. It surfaced as a meter that would not read: **the probe
measured peak 0.399994 and the widget reported −60 dB one line later**, because
the strip holding the ballistics had already been thrown away. The signal is
kept — the strip list genuinely changes for things no signal reports, a send
lane added or a lane hidden — and `rebuildIfStructureChanged()` compares the
lane list first.

**THE TEST PANE IS PERSISTENT.** M1 built a fresh one per seam call, which
cannot hold a meter reading, cannot accumulate a counter, and made every
per-pane view state unassertable. One pane per arrangement now lives for the
run, shown with `WA_DontShowOnScreen` so its layout runs, and re-rooted on
every call so a second `load-project` cannot leave it answering from the
previous mixer. `setRoot` had to become idempotent for the same reason — and
**that broke the section mask**, because `rebuildStrips()` was what re-read
`SOpt::MixerSections`; `mixer_sections` caught it on the next run.

**THE DESCRIBE COULD NOT EXPRESS TWO OF THE CLAIMS.**
`SLevelMeter::describe()` carries no label, so `contains="MONITORED"` could
never have matched however the live branch behaved; the strip reports `live=`
from `isLiveOwnedLane()` instead. And `db=` is the MODEL's volume, which the
read-value pump deliberately does not touch, so `faderDb=` reports the widget's
own position — the two differing is D11a's second obligation working.

**Measured:** two equal sources at −8.0 dB each and the master at **−1.9**, the
+6 dB sum, through `getRootComponent()`'s master override with no special case
in the pane (45 D12). A monitored track reads **db=−8.0,−60.0 with live=1**.

**Watched failing — six sabotages, every one biting exactly one case:**

| Sabotage | Bites |
|---|---|
| S1 audibility ignored | `mixer_meter_audibility` |
| S2 the live-owned branch never taken | `mixer_meter_audibility` |
| S3 the dock gate removed | `mixer_hidden_no_work` |
| S4 the recorder never offered the tick (D11a #1) | `mixer_write_pass` |
| S5 the READ value never pumped (D11a #2) | `mixer_write_pass` |
| S6 lane 1 a copy of lane 0 (trap 22's duplicated mono) | `mixer_meter_lanes` |

**AND THE SABOTAGE PASS CORRECTED ITSELF TWICE**, which is the most useful
thing in this milestone:

- **The harness ran cases without their registered environment.** It invoked
  the binary directly, so `mixer_meter_audibility` — `RUN_SERIAL` with the
  paced `file:` input — failed for want of an input backend under every
  sabotage *and under none*, which reads exactly like a bite. Every FAIL in
  that column was false evidence. It runs through `ctest` now, which CLAUDE.md
  already prescribes.
- **With that fixed, S2 bit NOTHING and the live half of AC3.6 was vacuous.**
  Deleting the live-owned branch outright changed nothing: the track's pages
  are frozen and hold audio, so the ordinary probe reads −8 dB and every
  is-it-lit assertion still passes. The discriminator is the LANE SHAPE — the
  live branch builds ONE `twLevelSample`, so lane 0 carries the input and the
  rest idle, while the probe path fills both lanes from a page whose channels
  are identical. A 30 dB lane delta can only come from the live branch.

### M3a as executed (2026-09-12)

D11a's two UI-side obligations. The third — redirecting a write to an
automation POINT — is inside `SSetTrackVolumeAction` and is inherited with no
code, and that asymmetry is the whole reason the milestone exists: two thirds
of the job is at the MOUNT, so a second mount gets it wrong by default.

`mixer_write_pass` drives three fader moves through the REAL slider during a
Touch pass. None submits a `set-track-volume` — each is offered to
`SAutomationRecorder` and taken — and the pass commits one
`set-automation-points` at the stop, reverted by ONE undo. Then a Read-family
lane moves the fader from the meter tick.

**−5.9 and −35.9 rather than −6.0 and −36.0**, asserted rather than rounded
away: the fader is an INTEGER control whose curve does not round-trip, the same
property that makes the double-click reset commit a dB directly instead of
moving the slider. A change to the curve should break this.

**A REAL RACE, found by looping rather than by one green run.** The case failed
**1 in 6**: the pane is connected to the real `SApplication::meterTick`, which
keeps running for an ~8 s tail after a transport stop so meters can decay, and
such a tick calls the same pump at the LIVE playhead. One landing between the
scripted tick and the assertion moved the fader to the curve's value there —
`faderDb=-35.9` where −5.9 was due, which is exactly the curve at 48000.
Parking the locator first makes the two agree. 8/8 after.

**NOT gated:** Latch and Write passes (Touch only, as `automation_write_pass`
also leaves them); AC3a.3's double-click during an open pass is implemented and
reachable through `gesture="double-click"` but has no case of its own; and the
input LEVEL a monitored strip shows, which is the monitor's peak for whichever
block the pump last filled and so a wall-clock quantity — what is gated is
lit-versus-dark and which BRANCH produced it.

### M4 — the finish, and the documents

- **AC4.1** Double-click resets the fader to exactly 0.0 dB and each plugin
  slider to the plugin's declared default (`sdefaultreset`), subject to AC3a.3.
- **AC4.2** The strip's context menu offers the TRACK-verb subset of the
  arranger's menu, extracted and shared — **not** the whole menu, half of which
  is row concepts (lane height scale, take lanes, the automation-lane picker)
  that are meaningless in a pane with no rows, and **not** a second copy. If the
  extraction is not done, the menu is dropped from this milestone rather than
  duplicated.
- **AC4.3** Track colour: the strip's header uses `sclipcolors`' resolved
  colour, so the mixer and the arranger cannot disagree.
- **AC4.4** Scroll: the pane scrolls horizontally, the master stays put, and a
  wheel over a fader is 1 dB per notch (the head's one deliberate exception).
- **AC4.5** `main/mixerui/CONTRACT.md` exists — carrying D6a (the one place the
  two mounts deliberately disagree about a model flag), D12 and D13;
  `main/timeline/CONTRACT.md` gains inv. **64** (the shared walk) and inv. **65**
  (the shared targets) — **not 63/64: 47 M5 took 63 and moved that file's
  numbering note to "currently 64"**, so MEASURE the note rather than quoting
  this line; `main/shell/CONTRACT.md` gains the ninth-dock and detach
  invariants; `docs/ACTIONS.md` gains the new verbs;
  `docs/ARCHITECTURE.md`'s module table gains `mixerui`; CLAUDE.md gains a
  section in the house style, including a **NOT gated** list.
- **Gate:** `mixer_pane_polish`, plus `check_layering.py` / `check_logging.py` /
  `check_includes.py` and a full-suite reconcile (`ctest -N` registered vs run
  vs disabled — MEASURE it, never quote the stale figure).

### M4 as executed (2026-09-12)

Three of the four ACs were mostly ALREADY TRUE and the work was in gating them;
the fourth was a refactor that had to be measured before it could be scoped.

**AC4.1 was M3a's.** The fader's double-click reset landed with the write-pass
milestone (`sdefaultreset::onDoubleClick` -> `applyVolumeDb_( 0.0 )`, committed
as a dB because the integer curve does not round-trip). What M4 adds is the
assertion: `db=0.0` beside `faderDb=0.1`, which is that non-round-trip stated
as a number. The PLUGIN-slider half is inherited with no code — the mixer
mounts the arranger's own `SPluginEffectStrip`, whose generic editor got the
same helper in `fix/detail-pane-layout` — and is deliberately NOT re-gated
here: a second copy would gate the same lines twice and prove nothing about the
mount.

**AC4.2 was scoped by MEASUREMENT, and the answer is three items, not ten.**
The AC's escape clause ("if the extraction is not done, the menu is dropped
rather than duplicated") turned out not to be needed, but only after reading
what each item of the arranger's head menu actually depends on:

| Item | Shareable? | What it reads |
|---|---|---|
| Remove track | **yes** | `pathOf` only |
| Group tracks | **yes** | `pathOf` only |
| Ungroup track | **yes** | `pathOf` + `childLinks` |
| Indent / Outdent | no | `rowIndexOfTrack()` / `rowAt()` — the arranger's visible ROW list |
| Take lanes, lane height, automation picker | no | row concepts outright; the AC excludes them by name |
| Create asset from range | no | the ruler RANGE |
| Insert / remove / delete sample | no | a click POSITION on the timeline |
| New track (below) | no | a row position |

So `app/timeline/strackgestures` holds exactly the three, **with the SUBMIT
INJECTED** — that is the whole reason it is a namespace with a callback rather
than a method on the view. The arranger stamps the active TAB's root and the
mixer stamps its own (D12): one body, two submitters. `SStdMixerView`'s three
`ct*` slots are now four lines each and `ungroupOne_` moved out; `indentOne_`
and `outdentOne_` stayed, and re-expressing them over
`slaneorder::flattenTrackLanes` is named as later work rather than smuggled
into a documentation milestone.

**AC4.3 needed a new KIND of assertion, because nothing existing can see a
colour.** No audio, no geometry and no `describe()` of the arranger's would
move if the strip grew a palette of its own. The strip resolves through
`sclipcolors::indexForLane` from the PROJECT root — the same two calls
`sClipBodyOf()` makes for `assert-take-lane` and `assert-lane-overlay`, the
arranger's own PIXEL classifiers — and `describeMixerPane` now reports
`colorMismatch=` by comparing the two, plus `colors=` (distinct headers), which
is what makes "the auto index is the lane's position in the walk" bite rather
than merely hold. Measured: `colorMismatch=0`, `colors=3` over four strips.

**THE MASTER AND LANE 0 SHARE A COLOUR, and it is the ARRANGER's answer, not
this pane's.** `sclipcolors::autoIndexForLane()` returns 0 for a lane it cannot
find in the project's flattened walk, and a master lane is not in it. That is
why `colors` is 3 and not 4. `colorMismatch=0` says the mounts agree; it
deliberately does not say the answer is a good one, and fixing it is a change
to the arranger's palette rather than to the mixer.

**AC4.4's wheel was a STALE CLAIM in the arranger, not a missing feature in the
mixer.** `SSMVMixerControl::wheelEvent`'s comment read "the fader accepts the
wheel itself (1.0 dB per notch, see its singleStep)" and had been wrong since
it was written: the curve is `x^0.5`, so ten slider units are a tenth of a dB
only nominally — one dB is ~16 units at unity and ~6 at −60 — and
`QAbstractSlider` multiplies `singleStep` by `wheelScrollLines()` (3) on top. A
notch was therefore ~1.9 dB at unity and ~5 dB at −60. `sFaderWheelValue()` in
`sfadercurve.h` does the arithmetic in dB and BOTH faders filter
`QEvent::Wheel` to use it, so the comment is now true in both mounts rather
than in the new one. Its stall guard is load-bearing and not decoration: −96
and −95 dB round to the same slider value, so a pure dB round trip leaves a
notch at the bottom of the range moving nothing at all.

**AC4.4's pinned master was M1's SHAPE and had never been MEASURED.** The seam
now drags the pane's own horizontal scrollbar to its maximum and compares both
strips' GLOBAL positions before and after, reporting `masterPinned=` beside
`scrolled=` — the control, because a pane that did not scroll at all would
report `masterPinned=1` for the wrong reason.

**A REGRESSION THE M1 LAYOUT GATE CAUGHT IMMEDIATELY, which is what it is
for.** The colour tint is a stylesheet with `padding:1px 2px`, and a `QLabel`'s
minimum width is its text PLUS its padding — so the NARROW strip's own layout
minimum went to 61 px against the 60 D9 names. Three cases failed at once with
`SMixerStrip(w 60<61)`. `NAME_PAD_PX` is now one constant used by the
stylesheet and by the elision budget. That is the FIFTH Qt layout floor this
proposal has paid.

**Sabotage: eight, each biting `mixer_pane_polish` and only it** —
`mixer_pane_layout`, `mixer_pane_strips`, `mixer_path_root` and
`mixer_write_pass` stayed green under every one.

| # | Sabotage | Bites |
|---|---|---|
| 1 | the header takes a hardcoded grey | `colorMismatch` |
| 2 | `body( idx, false, false )` — the muted variant dropped | the muted-tint pair |
| 3 | never re-tint on a mute change | the muted-tint pair |
| 4 | let `QAbstractSlider` handle the wheel | the three dB assertions |
| 5 | `sFaderWheelValue` steps in SLIDER units | the three dB assertions |
| 6 | the master strip joins the SCROLLING row | `masterPinned=1` |
| 7 | a system lane is offered the menu | the two `expect="false"` rows |
| 8 | the menu submits through `stimeline::submitActive` | the arrangement-root leg |

**THE FIRST SPELLING OF SABOTAGE 6 WAS A NO-OP AND READ AS A VACUOUS GATE.** It
changed the strip's CONSTRUCTOR parent, which `masterLayout_->addWidget()`
immediately overrides one line later — so the master stayed pinned, nothing
failed, and the honest-looking conclusion was "the master-pinned assertion
proves nothing". It proves plenty; the patch did nothing. **A sabotage that
bites nothing is a claim about the SABOTAGE first and the gate second**, and
the cheap way to tell them apart is to assert the anchor inside the patch, as
the corrected S6 does.

**A HARD FAILURE HID BEHIND A KNOWN FLAKE FOR ONE FULL-SUITE RUN.**
`mixer-strip-menu`'s `readXml` refuses an empty `track`/`command`, so
`action_roundtrip_test` could not build one and failed — reporting
`Exit code 0xc0000374`, which CLAUDE.md records as that test's INTERMITTENT
heap-corruption flake (7 in 30 on `main`). The suite's one failure was exactly
the failure the notes tell you to expect. Looping it said **12 of 12**, which
7-in-30 is not; the fixture and the accept/refuse row fixed it and the same box
then read 11 of 12. **A named flake is a reason to measure the rate, not a
reason to move on** — the two answers are one `for` loop apart.

**The harness refused a dirty tree once, mid-pass, exactly as it is meant to** —
an uncommitted `docs/ACTIONS.md` edit made while the sabotages were running.
That guard exists because this command has destroyed verified work three times
in this repository.

**NOT gated by M4, beyond the proposal's standing list:** the menu POPUP, its
labels and its enabled states (there is no menu verb in this repository, and
what is gated is the command each item calls); the ARRANGER's own three menu
item after the extraction — `ctRemoveTrack` has no headless route at all
(only the context menu reaches it), while `ctGroupTrack` and
`ctUngroupTrack` DO: the `group-track` / `ungroup-track` testkit verbs call
them directly and seven existing cases exercise them
(`group_nested_track`, `multitrack_selection`, `instrument_folder_drums`,
`midi_folder_feed`, `midi_out_offset_and_folder`, `midi_out_render_silent`,
`track_head_density`), all green across the extraction; indent and outdent from a mixer
strip (not offered, for the reason the table above gives); the wheel over the
ARRANGER head's fader (the step is shared, but no case drives that widget's
wheel); and pixels, as everywhere in this proposal — nothing here says the
header is painted at all, only what colour it resolves to.

---

## Non-goals

- **Building any routing.** Revision 2 listed sends here; proposal 47 executed
  them, so the pane MOUNTS the sends UI (D7) and builds none of it. What stays
  a non-goal is everything 47 itself left out: the send-path **latency / PDC**
  *(correction, QBX-369, 2026-12-09: now proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`), D5)*,
  a routing MATRIX, and creating a send lane from the mixer (`add-send-lane` is
  45's verb and the arranger owns that gesture).
- **Pan.** D8. Needs an engine pan law, a stored per-track value and a
  `self:Pan` automation target.
- **Pre-fader metering, gain reduction meters, PDC.** Each needs engine work
  (proposal 34's tap note; proposal 37 P9).
  *(Correction, QBX-369, 2026-12-09: PDC's engine work is proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`). Its
  surfaces in this pane, the strip's latency badge and chain total, flip with
  60's milestones (60 §7), and 60 D6 moves the meters to the same "heard"
  conversion as the playhead.)*
  *(Built, QBX-416, 2026-12-13: the badge and chain-total tooltips flipped in
  60 M4 and M10; each meter reads its tap at pos + path(tap) since M6, and the
  meters and the playhead share the heard position, out + D, since M11.)*
- **A separate mixer WINDOW or tab.** A dock is what was asked for, and the
  view-tab machinery (`SViewTabs`) is per-editor-ROOT, which a mixer is not.
- **Channel-strip EQ, input gain, phase, record-path monitoring controls.**
- **Reordering tracks from the mixer.** The grip drag resolves through
  `move-track`, which the arranger already owns and which 45 D6 refuses for
  system lanes; a second drag surface is its own milestone.
- **VCA / group faders.** The edit-group mechanism exists but is a link, not a
  fader.

## What this proposal will NOT gate

Named up front, so a green suite is not read as coverage it does not have:

- **Pixels and aesthetics.** The layout gate asserts a geometry RELATION
  (crushed/overlap, scroll-instead-of-compress) and the colour assertion a
  LUMINANCE relation — never a palette. No `paintEvent` of the pane is gated
  anywhere.
- **The dock's docked/floating/closed round trip** through Qt's opaque
  `ui/windowState` blob. The same manual gap the media browser's own runbook
  still records as unrun.
- **The toolbar button and the View-menu item themselves**, and the context
  menu. There is no testkit verb for a menu or a toolbar anywhere in this repo;
  what is gated is the VERB each one submits.
- **The shortcut's interaction with real keyboard focus.**
  `QApplication::focusWidget()` is always null in a `--test-case` run, because
  the main window is never shown — `main/eventui/CONTRACT.md` records this.
- **Drag ergonomics** — synthesised presses go straight to the handler.
- **Repaint cost with many strips.** It will be MEASURED at M3 (a canvas grab,
  baseline-subtracted, the shape proposal 41 AC5.4 used) and reported, not
  bounded. A latency bound would be a wall-clock assertion, and this suite
  already carries 41 `RUN_SERIAL` tests because of those (T9).
- **Real device meters and real driver latency.** Everything is measured
  through the capture backend.
- **Either narrow mode below the threshold this proposal picks** —
  `SPluginEffectStrip`'s and `SSendStrip`'s are each gated at the two widths
  AC1.7 names and nowhere between.
- **A send whose destination lane is HIDDEN**, and a send lane's own strip
  showing a send to another send lane (47 T9 calls that shape legitimate and
  47 D6's cycle break governs it). The pane mounts the widget that handles
  both; nothing here measures either.
- **The silent send under monitoring** (47 D9). The pane's tooltip states it;
  47 M4 gates the mechanism, and neither gates what a user HEARS.
- **The master strip's exemption from `laneHidden()` under a project that
  EXPLICITLY hides the master** (D6a says the mixer shows it anyway; the case
  asserts the default-project shape, not the explicit-hide one).
- **A mixer open on a second arrangement tab while the first is edited** —
  AC1.8 gates the root stamp on one submit, not the two-tab interaction.

## Cost, roughly

Revised after the review — M1 grew a narrow mode in `pluginui` (D5a) and three
seams revision 1 missed (D12, D13, and the audit's width twin), and M3a is new.
**Revision 3 moved the total slightly DOWN in risk and slightly UP in lines:**
D7 stopped being a bespoke placeholder and became a mount of a gated widget,
and that same widget brought a second narrow mode with it (D5a).

| Milestone | New code | Touched | New cases |
|---|---|---|---|
| M0 | ~300 lines (two headers + a unit test) | `sstdmixerview.cpp`, `ssmvmixercontrol.cpp`, `sautomationlane.cpp` | 1 unit test |
| M1 | ~900 (`mixerui`: pane + strip) + ~200 (`pluginui` narrow mode) + ~120 (`timeline` `SSendStrip` narrow mode, **new in r3**) + ~300 testkit incl. the width audit | `smainwindow.cpp` (dock, menu, button, **detach list**), `check_layering.py`, CMake | 7 qxa + 3 verbs |
| M2 | ~200 | pane + `SOpt` | 2 qxa |
| M3 | ~200 | pane only | 4 qxa |
| M3a | ~120 | pane only | 1 qxa |
| M4 | ~150 + the context-menu extraction (or drop AC4.2) | contracts, docs, CLAUDE.md | 1 qxa |

M0 is the milestone most likely to cost more than it looks, and it is the one
that must not be skipped: it is the only thing standing between this proposal
and a second spelling of two rules the arranger already owns. Revision 2 cut its
scope where the cost bought nothing (the `sfadercurve.h` move, the "delete
`selectionTargets`" demand) and widened it where a third walk would otherwise
have survived the milestone (`collectTracks`).

**The three findings that changed this proposal most are not in Part A at all.**
D6a (a default project has no master lane), D12 (the pane must stamp the active
tab's root) and D13 (the close-project detach seam) are each a bug class this
tree has already paid for once, and none of them was visible from the feature
description. Whoever executes this should expect the same ratio: the strip is
the easy half.
