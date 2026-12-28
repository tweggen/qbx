# Proposal 61: Live lane ownership

**Ticket:** QBX-495. **Status:** PROPOSED (2026-12-28), not built. Written
against `origin/main` `e866623b`; every `file:line` below was re-read there.

**Why.** The live lane's transitions (arm, disarm, latency change, seek and
wrap while playing) have been the subject of 27 or more tickets since
2026-12-01 (28 distinct `QBX-` keys in the subjects of non-merge commits that
touched `twlive*`; 25 of those commits touched `twlivepump.cc`, now 2873
lines). Each fix was right and gated. Each one also added a state or a
pairwise case to a protocol in which four parties (the freeze path, the pump,
the tail job and the join job) hand processors between them. A read-only
architecture review on 2026-12-28 (thinktank finding on `tw/playback`, entry
`6b51bdd0`) found that the invariants are sound and that the code is
accreting rather than converging. It named two missing abstractions:
**who owns a processor** and **what holds a node's rendered output**. The
author decided to restructure before adding more transition fixes, ownership
first (§2, A1).

This plan restructures the live lane in small steps, each behind the existing
gates. It does not rewrite it. Every milestone except the ones that say so
changes no audible behaviour.

---

## 0. Prerequisite reading

1. `plan/proposed/60_PLUGIN_DELAY_COMPENSATION.md` §3 (the vocabulary `own`,
   `path`, `align`, the backing delay D) and the build corrections in §8. This
   plan's §1 summarises it, but the decisions D1-D15 are there.
2. `smaragd/tw303a/playback/CONTRACT.md` invs. 11-36, above all 22 (the tail),
   24/25 (pre-roll), 29 (the join), 33 (re-chase), 35/36 (disarm during a
   re-chase). Read their NOT COVERED paragraphs: they are the cells §5's sweep
   visits.
3. `smaragd/main/shell/CONTRACT.md` inv. 97 item 3 (the ring/root protocol
   around an arm or disarm: `flipEpoch`, the flux layer, `setLiveHoldEpoch`,
   the ring cut, `servedRootEpoch()`) and inv. 101 (audition-only plans).
4. `smaragd/tw303a/playback/include/tw/playback/twlivetail.h:23-36`
   (`twLiveWorkerJob`), `twlivejoin.h:53-130` (`twLiveJoin`'s state machine
   and its buffers), `twlivepump.h:455-490` (the ownership helpers).
5. `smaragd/tw303a/playback/tests/playback_test.cc:611` (`HeavyGen`, QBX-453's
   virtual device clock) and the stepping seams `twlivepump.h:294-330`
   (`renderOneBlock()` on the test thread, `stepTailWorkerForTest()`,
   `setJoinStepForTest()`, `stepJoinWorkerForTest()`).

---

## 1. What is true today

§1.1-§1.6 are a description of delay compensation and the live transitions
that passed an independent accuracy review against the code (GREEN,
2026-12-28). §1.7 and §1.8 were added for this plan and were checked against
the code at `e866623b` for this document.

### 1.1 Two worlds

qbx renders in two ways, and delay compensation is done differently in each:

- **The frozen world.** The arrangement is rendered ahead of time into pages by
  a pull-based, random-access page graph (`twComponent`). Any page can be
  rendered at any position, in any order.
- **The live world.** Armed tracks (their chains, their folders, the master in
  Closure, the metronome) are rendered block by block, in time, by the live
  pump (`LiveGraphPump`) into a position-stamped ring that the real-time
  callback sums. A live chain can only render forward.
- How they meet depends on the mode (playback invs. 11, 21, 27). In
  **LinearSplit** the RT sums the frozen root and the ring. In **Closure** the
  pump itself sums frozen inputs into its live folders and master.

### 1.2 One vocabulary (plan 60 §3.1, D1)

All values are in project frames, computed on the main thread when the wiring
or a latency changes, and published as plain values. No render thread walks
the graph.

- `own(c)`: a component's own latency. It is non-zero only for a plugin insert
  (its slot's cached reported latency; a bypassed slot keeps it, D13, and the
  bypass copy is delayed by it) and for delay lines.
- `path(c) = own(c) + max over inputs path(i)`.
- `align(s, i) = max_j path(j) − path(i)`: the delay a sum adds on input i so
  every input of every sum is coherent. Sums: the master, folders, send buses,
  the clip sum, and a keyed insert's main/key pair (D5).

### 1.3 The frozen world: offset reads, no state

- An alignment delay is an **offset read**: the sum reads input i's producer at
  `[P − d, P − d + N)`, spanning two producer pages. It holds no state, needs
  no pre-roll, and survives out-of-order pages.
- The root's own latency is removed **once, where the root is consumed**
  (D11). Playback readahead and the RT read the root at `P + path(root)`, as
  does the offline render. A capture (freeze, arrangement capture, sampler
  bounce) stores aligned pages and reports 0 (D8).
- A latent effect is pre-rolled by `min(latency, 4 s)` on a page that does not
  continue the last one (D9).
- Automation and an instrument's note feed are evaluated at the timeline
  position of the material being processed (`P − Lin`, D10).
- The offset lives at one seam: inside `AudioEngine` positions are root-read;
  across its API they are timeline positions.

### 1.4 The live world: real delay lines, lags and the backing delay D

- **Lag (the live D10).** Each live insert k has a lag `insertLin[k]`, the live
  path latency in front of it. The pump renders insert k with its automation,
  context, note feed and (for a generator) its material at `pos − lag`, and
  the fader at `pos − faderLin` (`twliveplan.cc:211-221`, `twliverender.cc`).
- **Delay lines.** The pump cannot read ahead, so live delays are stateful
  `twLivePlan::DelayLine`s (`twliveplan.h:369-403`) allocated by `finalize()`.
  There are two kinds: an **alignment line** per delayed live track
  (`alignDelay`, `slot = -1`), and a **bypass line** per latent insert, which
  is both the D13 bypass delay and the insert's input history for refilling a
  latent effect after a restart (plugins inv. 72, read through
  `twLiveInputHistory`, `twpluginslotproc.h:118`). A line's capacity is
  `delay + block`. Lines are carried from plan to plan (`carryDelayLine`,
  `twliveplan.cc:323`) and count their own real history (QBX-452).
- **D** is the live plan's output path latency (`liveLatency`). The **backing
  is delayed by D** (D3) so the monitored live signal lines up with it:
  - LinearSplit: the RT reads the root at `P + path(root) − D` (the read-ahead
    is signed; a negative one is a lead-in of silence).
  - The pump reads frozen input k of track t at `pos + path(input) + S(t) − D`,
    where S(t) is the latency between t's sum and the plan's output (t's
    inserts, its alignment line, everything above). With constrain off that
    equals `pos + path(input) − linLatency(t)`: a frozen input lands on the
    live children's alignment at each live sum. The one positional source,
    the metronome, is rendered at `pos + S(t) − D` (`twliveplan.cc:236-261`,
    shell inv. 97 item 2). A monitored device input is a stream pulled at
    `pos` and not moved: it is late by its chain (`twliverender.cc:110`).
- **D = 0** with constrain on (per-user, Recording group, default off; live
  paths stay aligned with each other, D14; no plugin is bypassed), with no live
  lane, and for an audition-only plan (`backingFixed`, QBX-434, shell inv.
  101). An `unaligned` member raises nothing above it.
- **One "heard" conversion**: `heardLatencyFramesProject() = out + D` drives
  record placement (D4), meters, MIDI out and record, and the drawn playhead
  (D6).

### 1.5 Changes while playing (D7, D12)

- A latency is re-read on the main thread and acted on only on a real change
  (cached per slot; a re-report of the same value changes nothing).
- **A change of `path(root)`** flips the root read-ahead. The RT HOLDS until
  every page the pull needs is of the new alignment and the frontier is past
  it, then moves read-ahead and `currentPos_` together under a 2.5 ms
  crossfade. Old and new pages carry the same material at the same timeline
  frame, so nothing is repeated or skipped and what is heard does not move.
- **A change of D** moves the backing reads to the new offset under the same
  crossfade, so the backing repeats or skips the difference once. A D-only
  change flips on the next pull with epoch 0, from the page in hand (inv. 28);
  an arm or disarm, which re-wires the master, flips on the newer of the
  walk's epoch and the plan's ring gate.
- **In the live world** a change republishes the live plan. A processor whose
  **mapping** (lag, feed enabled) is unchanged keeps its continuity. An
  alignment change is absorbed by the delay line (see the open defect in
  §1.6). A staying **effect** whose lag moved keeps rendering and is refilled
  from its bypass line. A staying **generator** whose lag moved must be
  **re-chased** (reset, chase held notes, pre-roll up to 4 s), because its
  material position moved. That is where the recent work concentrated.

### 1.6 The live transitions (playback invs. 22-36, shell inv. 97 item 3)

**Four parties render.** The freeze path renders the same plugin instances as
the live lane (an instance cannot be cloned), so a processor must never have
two renderers. Around that rule:

- **The pump** renders the live lane block by block.
- **The join job** (inv. 29) chases an ARRIVING track off the pump, and (inv.
  33) re-chases a STAYING generator whose lag moved. Only that track waits,
  then fades in.
- **The tail job** (inv. 22) pre-renders a DEPARTING track's tail at a disarm,
  so the pump never renders a processor the freeze path is re-freezing.
- Both jobs are `twLiveWorkerJob`s run by `twLiveTailWorker` instances
  (`tailWorker_`, `twlivepump.h:520`; `joinWorker_`, `twlivepump.h:607`).
  `twLiveJoin` and `twLiveTail` are the job and buffer objects.

**The ring/root protocol around an arm or disarm** (shell inv. 97 item 3): the
master is re-wired to exclude the live member and the flip waits for the
epoch gate (`flipEpoch`); a flux layer keeps a staying member from being gated
with the flipping one; at an arm and at a disarm the root page is held
(`setLiveHoldEpoch`); at a disarm the ring is cut and the tail ends on
`servedRootEpoch()`. Both seams are crossfaded (arm: QBX-444; disarm:
QBX-439).

**Limits of the join.** It runs only on a kept reposition while playing, one
job at a time. Still chased or pre-rolled on the pump thread: a first arm on a
fresh pump, any track with a device input, an arriving root with no
live-owned generator under it, every track after a seek, wrap or transport
edge (inv. 24's pre-roll), the tracks of a cancelled join, and a second
arrival during a join (QBX-494; decided: it will join the running job, §2 A3).

**The pairwise cases added since:** a seek or wrap inside a tail (31, 34); the
gate per served page (32); a disarm while the join re-chases (35, 36: the
job's buffer is handed to the tail); a lag that grows during a re-chase (36
(b), QBX-490: the generator's own output kept 1 s by material position, the
difference repeated, the job reopened); a part departing under a tail already
handed off is dropped from the job (36 (c)); an arriving live-owned
generator's lag moving, and a new child under an arriving folder (29
corrected, QBX-492; an arriving root's alignDelay or frozen offsets moving
during the job is still not covered). Supporting rules: a chain that starts
over is pre-rolled (24, 25), a delay line counts its own history (QBX-452), a
torn clock read is skipped.

**Open defect on main:** any alignment-line grow past the line's history
(capacity `delay + block`, so any grow of more than one block, including
0 → N) fades the old tap out at adoption and reads silence until the new line
has history: about 4700 frames measured. This violates the author's
convention (`dec11a35`) to hold the old tap until the new line has history.
QBX-493 (in progress) closes it by keeping every live line's history running
at all times (§2 A2).

### 1.7 The ownership predicates, counted (added for this plan)

Who may render a processor, or touch a track's per-track state (its delay
lines, its held frozen pages), is decided today by these, each with its own
lifetime and thread rules:

| Predicate / state | Where | Meaning |
|---|---|---|
| `twLivePlan::tailMask`, read through `masked(i)` | `twliveplan.h:279-282`, filled `twliveplan.cc:71-105` | track i (and all below it) is the tail job's |
| `rs_.joinMask`, read through `jm(i)` | `twliverender.h:78`, `twlivepump.h:472-473` | track i is the join job's (on the pump) |
| `twLiveJoin::mask_` | `twlivejoin.h:115`, `:258` | the join's own copy of the same set |
| the tail worker's `rs_.joinMask` | `twlivetail.cc:158-238` | a third copy: the part of a joined track a tail took over (inv. 36) |
| `rechaseHeld(p)` | `twlivepump.h:476-477` | p is a staying generator the join re-chases |
| `joinHolds(p)` | `twlivepump.h:481-488` | p is rendered by the join (re-chase OR arriving insert); a linear scan of `processors()` |
| `joinPumpOwns()` with `rootOwner_` / `rechaseOwner_` | `twlivepump.cc:2577-2585`, `twlivepump.h:613, 616` | the pump still plays a join root's or re-chase's buffer |
| `joinDone_` | `twlivepump.h:581` | the join's processors are the pump's again |
| `preMask_` | `twlivepump.h:569` | track i is pre-rolled at this reposition |
| `twLiveTail::pumpTake()` / `busy_` / `pumpHeld_` (a Dekker pair) | `twlivetail.cc:437-455`, `twlivetail.h:422-424` | the pump renders the tail itself at a seek (QBX-485) |
| `seekHold_`, `wrapHold_`, `joinAttached_`, `joinGone_`, `joinAbandoned_` | `twlivetail.h:426, 433, 488-490` | more holds on the tail's processors |
| `twLiveTail::State` (6 values) | `twlivetail.h:133-134` | Pending, Running, Complete, Cancelled, Released, Restart |
| `twLiveJoin::State` (3 values) | `twlivejoin.h:55` | Running, Complete, Cancelled |
| `twPluginSlotProcessor::liveOwned()` | `twpluginslotproc.h:336-337`, set only by `SLiveMonitor` (`slivemonitor.cpp:362, 415, 453`) | the freeze path refuses the slot (`liveOwnedRefusals()`) |
| `SLiveMonitor::TailStage` {None, PreRender, Handback}, `TailMode` | `slivemonitor.h:883, 612` | the main thread's view of the same hand-back |

**Call sites.** In `twlivepump.cc` 45 lines reference these predicates
(`masked(`, `jm(`, `joinMask`, `rechaseHeld(`, `joinHolds(`, `joinPumpOwns(`,
`pumpTake(`, `liveOwned(`, `holdsRechase(`), excluding comment lines: 313,
318, 324, 413, 443, 650, 686, 696, 724, 738, 1037, 1086, 1089, 1182, 1205,
1249, 1261, 1312, 1315, 1354, 1355, 1513, 1515, 1799, 1824, 1832, 2037, 2038,
2043, 2051, 2094, 2098, 2232, 2344, 2397, 2401, 2413, 2448, 2473, 2577, 2594,
2595, 2644, 2814, 2826. About 38 of them are tests (the rest fill or define a
mask). Beside those: `twliverender.cc:126, 131`; `twlivetail.cc:158-238, 669,
682`; `twlivejoin.cc:59`. `renderOneBlock()` alone is 730 lines
(`twlivepump.cc:570-1300`).

**Inv. 22's skip list.** The contract names six pump paths that must each skip
a masked track: the block, `applyReposition()` (kept, chased, forgotten), an
excused catch-up, the transport application, the kept-mapping map, and, once
the tail runs, `carryLatencyState()`. The code tests the mask at more places
than the contract names: `decidePreRoll()` (`:443`), `decideJoin()` (`:2043,
2094`) and the join adoption scan (`:2344, 2397, 2448`). Each new path has had
to remember the rule. Inv. 29 added a second mask with its own list.

### 1.8 The buffers that hold rendered output for later reading (added)

| Kind | Where | Indexed by | Validity bookkeeping |
|---|---|---|---|
| Alignment line | `DelayLine`, `slot = -1`, `twliveplan.h:369-403` | stream (ring write index) | `run`, `validFrom`, `history`, `timeline`, `fadeFromDelay/fadeLen/fadeDone` |
| Bypass line | `DelayLine`, `slot >= 0` | stream | the same; read back by `twLiveInputHistory` |
| Join root buffer | `twLiveJoin::buf_`, `twlivejoin.h:269` | job block from `want` | `written_` (the frontier), `margin_` |
| Re-chase buffer | `twLiveJoin::rbuf_`, `twlivejoin.h:273` (`Rechase`, `:77`) | job block | the frontier, per-rechase fade |
| Generator history and taps (QBX-490, QBX-492) | `hist_`, `twlivejoin.h:327`; `abuf_`, `:310`; written from `twLiveRenderState::taps`, `twliverender.h:111-118` | **material position** | `histFrom_`, `rampFrom_`, `missingFrames_`, `heldFrames_`, `glagDone_` |
| Tail buffer | `twLiveTail::buf_`, `twlivetail.h:416` | tail block from the hand-off | `start_`, `written_`, `restartTo_`, `takeBackTo_`, plus the join fade-out `joinFadeOut_` (`:482`) |

Only one of the six, the generator history, is indexed by material position.
That is the one QBX-490 needed when a lag moved under it: a stream-indexed
record cannot answer "what did this generator produce for material frame m"
after its lag changed.

### 1.9 Corrections to the architecture review

The review's findings stand. Checked against the code, four details are
corrected here:

1. **"About 23 call sites in `twlivepump.cc`"** is low. There are 45 lines
   (about 38 tests) in `twlivepump.cc` alone, plus those in `twliverender.cc`,
   `twlivetail.cc` and `twlivejoin.cc` (§1.7).
2. **"Inv. 22 lists seven pump paths"**: it names six. The code tests the
   mask on at least five more paths the contract does not name (§1.7). That
   makes the review's point stronger.
3. **"Two state enums in two classes"**: there are two on the render side
   (`twLiveTail::State`, 6 values; `twLiveJoin::State`, 3). The main thread
   has two more for the same hand-back (`SLiveMonitor::TailStage`,
   `TailMode`). The review also left out `rootOwner_`/`rechaseOwner_`,
   `joinDone_`, `preMask_` and the tail's five further hold flags.
4. **The NOT COVERED lines** it cited as "around 1173-1179" are at
   `CONTRACT.md:1189-1194` (the QBX-492 correction) and `:1231-1241`.

Confirmed as stated: six buffer kinds (§1.8); `twLiveWorkerJob` has exactly
two implementations (`twLiveTail`, `twLiveJoin`, both `final`), with a
five-function interface (`twlivetail.h:23-36`); inv. 22 says the tail was
"BUILT TO BE REUSED" for the join (`CONTRACT.md:879-882`); `pumpTake()` is a
Dekker handshake (`twlivetail.cc:437-455`).

---

## 2. The author's decisions

Each is a stated convention in thinktank (notebook qbx2). This plan makes no
new decision. The open choices are in §9.

- **A1, `live-lane-restructure-before-more-transition-fixes`** (2026-12-28):
  live-lane transition work follows this plan. Explicit single ownership per
  processor comes first, then one output record type, one worker job, and a
  generated interleaving sweep, merged incrementally behind the existing
  gates. New transition cases are placed in the plan rather than added as
  further pairwise special cases.
- **A2, `live-alignment-history-always-running`** (QBX-493, in flight): every
  live track's alignment delay line keeps recording its history at all times,
  even while its delay is 0. A delay that grows while playing (0 → N at the
  first latent arm included) reads real history at once and crossfades from
  the old tap. A grow never opens a silent hole. The author asked why the read
  ahead should not run all the time; this is that rule.
- **A3, `second-arrival-joins-running-join`** (QBX-494): a second live arrival
  while a join job runs is added to the running job and brought in by the join
  worker. It is never chased on the pump, and it is not queued behind the
  running job. Held until this plan places it (§8, M3).
- **A4, `rechase-grow-missing-history-silence`** (QBX-490): when a
  generator's lag grows during its re-chase and the history does not yet hold
  the material to repeat, that never-rendered material plays as silence
  followed by a 2.5 ms fade-in: an accepted exception. The generator is
  chased only once.
- **The transition rules this plan must keep**, unchanged:
  - `handback-tail-is-pre-rendered-no-second-renderer` (`526cd2ed`): the pump
    never renders a processor the freeze path also renders.
  - `live-handback-no-doubling-not-accepted` (`2d71bf90`): a hand-back must
    not double or drop the track's own material, not even for one block.
  - `fe1b2562`: a phase step at a live-to-frozen hand-back is a defect.
  - `d54bb9ec`: the ring's copy at a hand-back is crossfaded against the
    re-summed page.
  - `21759e5d`, `55f34bb8`: a seek or wrap in a tail sounds from the first
    block; it restarts the tail even after the claim.
  - `9f246de8`: a disarm during a re-chase hands the job's buffer to the
    tail.
  - `a2987e20`, `21020636`: a re-chased staying generator fades out and in,
    and only it waits.
  - `9f5738e5`: a processor whose mapping is unchanged keeps its continuity.
  - `dec11a35`: a growing alignment delay holds its old tap until the new
    line has history, then crossfades.
  - `23765f3a`: pre-roll by own latency + alignDelay, capped at 4 s.
  - `669cb8ab`: a note held past the cap is exact up to about 8 s of
    replay, done off the audio thread.
  - `0cbaae74`: a re-chase is rendered as soon as the plan is adopted.
  - `a93bdf0b`: a torn clock read is skipped.

### 2.1 Alternatives considered and rejected

- **A big-bang rewrite of the live lane** around an owner table and a record
  type. Rejected by A1 ("incrementally behind the existing gates"), and
  because the existing gates are pairwise: a rewrite that passes them has
  still not been shown to handle the cells between them.
- **Keep fixing pairwise.** The cost is visible in §1.7: every new path has to
  remember every mask, and inv. 36 needed a third copy of the join mask.
  Rejected by A1.
- **One record per TRACK output** (QBX-493's alignment line is per track).
  Rejected for the general type: QBX-490 had to record the GENERATOR's own
  output, so the effects downstream of it stayed continuous while only the
  generator was re-chased. The record is per node output (§3.2). A track's
  alignment line is the record of the track's output node.
- **Cloning plugin instances** so the freeze path and the live lane never
  share one. Not possible for third-party plugins (no clone API, state
  transfer is not sample-exact). This is why the tail exists (§7).

---

## 3. Design

### 3.1 One owner per processor (milestones M1, M2)

Every live-owned processor has exactly one owner at any instant:

```
enum class twLiveOwner : std::uint8_t { Freeze, Pump, Job };
struct twLiveOwnership {           // one per pump, sized at plan adoption
    twLiveOwner owner;             // per processor slot of the plan
    std::uint16_t job;             // which job, when owner == Job
};
```

- **Unit of ownership: the processor, with its per-track state.** The owner of
  a track's processors also owns the track's delay lines and held frozen pages
  (today the masks partition both, inv. 22: "per-track state is partitioned by
  the mask"). The one case where a track is split is the re-chased generator
  (inv. 33, 36 (b)): the job owns the generator, the pump owns the rest of its
  chain and reads the job's output through `subst`. The table expresses that
  split directly. The masks cannot: they needed `rechaseHeld()` beside them.
- **One transfer function**, `transfer(set, from, to, at)`, called only on the
  pump thread at a block boundary, is the only writer of the table. The
  edges are:

  | Edge | Today | Ordering it must keep |
  |---|---|---|
  | Freeze → Pump | `SLiveMonitor` flips `setLiveOwned(true)` before the plan is published (`slivemonitor.cpp:453`; convention `d81498cb`) | stays in the monitor (§9 Q3); the pump's table starts a processor at Pump only once the plan that names it is adopted |
  | Pump → Job (arrival, re-chase) | `decideJoin()` fills `rs_.joinMask` and posts (`twlivepump.cc:2032-2225`) | the table write happens-before the post |
  | Pump → Job (departure) | `decideTail()` hands the tail off (`twlivepump.cc:1403`) | the same |
  | Job → Pump | `releaseJoin()`, the hand-back in `joinBlockAt()`, `pumpTake()` at a seek | after the job's Complete (acquire) or the Dekker take |
  | Job → Job | inv. 35/36: the join's buffer handed to the tail | under both jobs' holds, as today |
  | Job/Pump → Freeze | the monitor's claim, then `setLiveOwned(false)` (`slivemonitor.cpp:415`) | the tail is done or cancelled and its block in flight awaited (`waitIdle`) |

- **One may-render check**, `mayRender(p, who)`, replaces `masked()`, `jm()`,
  `rechaseHeld()`, `joinHolds()` and the pump half of `joinPumpOwns()` at
  every call site of §1.7. Inv. 22's skip list becomes one rule: "a path that
  renders, repositions, carries or applies the transport to processor p asks
  `mayRender(p, Pump)`".
- **Thread rules.** Entries are `std::atomic<std::uint8_t>`, written relaxed
  by the pump. The existing edges order them: the job post is a release, the
  job's Complete is an acquire, and `pumpTake()` keeps its seq_cst Dekker pair
  with the worker's `busy_`. A worker reads the table only for processors in
  its own job, which no one else writes while the job runs. No allocation:
  the table is sized when the plan is adopted (§6 T4).

The job STATE enums stay. They describe a job's progress, which is not
ownership. M7 merges the two job classes. A track's owner is no longer
inferred from a job's state.

### 3.2 One output record per node (milestones M4-M6)

A **`twLiveOutputRecord`** holds one node's rendered output, indexed by
**material position**, with one writer:

```
struct twLiveOutputRecord {
    std::uint64_t node;           // processor slot, or a track's output node
    idx_t         channels;
    std::size_t   cap;            // frames per channel, set at plan build
    offset_t      validFrom;      // first material frame really written
    offset_t      frontier;       // first material frame not yet written
    std::uint64_t timeline;       // zeroed by a reposition that leaves it
    float        *buf;            // planar ring, channels * cap
    // read(m, n, dst): frames [m, m+n); frames below validFrom or at/after
    // frontier are reported missing, never invented
};
```

- **Material position, not stream position.** A node whose lag is L renders,
  at stream position `pos`, material `pos − L`. When L moves, a stream-indexed
  buffer is wrong from that block on (that is the QBX-490 problem). A
  material-indexed record still answers "what did this node produce for
  material frame m". An alignment line of delay d on a node with lag L is a
  read at `pos − d − L`. A grow of d is a read further back in the same
  record, which is A2 when the record has been running all along. A
  re-chase's "difference repeated" (inv. 36 (b)) is a read of the frames the
  record already holds. A frame it never held is A4's silence and fade-in.
- **One writer.** The writer of a record is the owner of its node (§3.1). A
  transfer of the node transfers the writing. Readers read below `frontier`
  only, which is the rule the join's buffer already keeps ("frames below the
  frontier are final").
- **Allocated at plan build**, on the main thread, carried from plan to plan
  by node key as `carryDelayLine()` carries lines today. Never allocated on a
  render thread.
- **What each of today's six kinds becomes:**

  | Today | As a record |
  |---|---|
  | alignment line | the record of the track's output node, read at delay d (M4, the first instance, on top of QBX-493) |
  | bypass line | the record of the insert's INPUT node, read at the insert's latency; `twLiveInputHistory` reads it (M4) |
  | generator history and taps | the record of the generator's own-output node (output minus pass-through, as `taps` defines it) (M5) |
  | join root buffer | the record of the arriving root's output node, written ahead by the job (M6) |
  | re-chase buffer | the generator's own-output record, written ahead by the job (M6) |
  | tail buffer | the record of the tail parent's summed input, written ahead by the job (M6) |

  M4-M6 change the representation, not the arithmetic: every gate that
  compares samples must stay bit-identical (§4 O5).

### 3.3 One worker job (milestone M7)

`twLiveTail` and `twLiveJoin` become one `twLiveJob : twLiveWorkerJob` with a
member set and, per member, a direction:

- **Arriving**: chase, pre-roll and render ahead from `want`; hand back to
  the Pump at the frontier (inv. 29).
- **Re-chased**: a staying generator rendered alone; the pump substitutes it
  into its chain; it fades out and back in (inv. 33, 36 (b)).
- **Departing**: render ahead from the hand-off until the 4 s cap or silence;
  hand to the Freeze side through the monitor's claim (inv. 22).

Inv. 35 and 36 ("the job's buffer is handed to the tail") become a change of a
member's direction inside the same job, a Job → Job edge with the same job
id. They are no longer a hand-over between two objects with separate state
machines. QBX-494 (A3) is "add an Arriving member to the running job",
which M3 already builds on the join (§8). One job per pump worker is kept;
two workers (the tail's and the join's) stay unless §9 Q5 decides otherwise.

### 3.4 The generated interleaving sweep (milestone M0)

A deterministic sweep on QBX-453's virtual clock. It drives `renderOneBlock()`
on the test thread and steps the workers with `stepTailWorkerForTest()` /
`stepJoinWorkerForTest()`, as the QBX-454/460 gates already do. It generates
the cells:

- **Events** E = {arm, disarm, latency change (grow and shrink of a lag or an
  alignDelay), seek, wrap}.
- **Owner state of the target track** when the second event lands: Freeze,
  Pump, Job-arriving, Job-re-chased, Job-departing (tail running), tail
  claimed (Handback).
- **Worker phase** at that instant: posted not started, inside a block,
  Complete not handed back, reopened (QBX-490/492), cancelled.
- **Pairs** (first event, owner state x worker phase, second event), plus a
  chosen set of triples once M7 lands.

Every cell is judged by the same **oracle**, built from the conventions in §2,
not from one case's expectations:

- **P1 one renderer.** A test-only render observer records, per processor and
  block, which thread rendered it. Two renderers in a block fail.
- **P2 only the affected track waits.** A staying track that is not the
  target is never dark and never reset.
- **P3 every seam a crossfade.** The largest sample step at any seam is below
  the bound the existing gates use (0.01), except the accepted exceptions,
  each counted: the D12 repeat, A4's silence and fade-in, an overload block
  miss (`0cbaae74`).
- **P4 no doubled or dropped material.** The fixture's generators emit a
  signal that encodes material position (a ramp, per track, read through a
  per-track test tap after the fader). The decoded material position per
  track must be continuous through each transition, apart from the counted
  exceptions.
- **P5 no allocation and no lock on the RT path**, checked as the existing
  gates check it.

**The baseline.** M0 records, per cell, PASS or the failing property with its
measured number. Cells that fail on main are not fixed in M0. Each one is
listed with a ticket (they are the NOT COVERED cells, now measured), and the
sweep asserts the baseline EXACTLY. A refactor that changes any cell's result,
for better or worse, fails until the PR updates that cell and says why. That
lets M1, M2 and M4-M7 claim "no behaviour change" with a number behind it.

---

## 4. Invariants (new)

Numbered locally (O1-O7). Each enters `playback/CONTRACT.md` in the milestone
named, under the number the parent session assigns then.

1. **O1 One owner** (M1). Every live-owned processor has exactly one owner:
   Freeze, Pump or one Job. The owner table is written only by `transfer()`,
   on the pump thread, at a block boundary.
2. **O2 One check** (M2). A render, reposition, carry or transport
   application of processor p on the pump happens only when
   `mayRender(p, Pump)`. A worker renders only processors its job owns.
3. **O3 Records have one writer** (M4). A node's record is written only by its
   node's owner, and read only below its frontier.
4. **O4 Records are indexed by material position** (M4). A lag change never
   invalidates frames already written.
5. **O5 Representation milestones are bit-identical** (M1, M2, M4-M7). Every
   sample-comparing gate, and every sweep cell, is unchanged.
6. **O6 Missing is never invented** (M4). A read below `validFrom` reports
   missing, and the caller applies the decided rule (A4's silence and
   fade-in, or holding the old tap under A2). It never reads stale frames of
   another timeline.
7. **O7 A new transition case is a sweep cell** (M0). A fix to a live
   transition adds or flips a sweep cell, never only a hand-written pairwise
   case.

---

## 5. Fixture and gate tooling

- **The sweep** (M0) lives in `playback_test` as a generated family, one
  ctest entry per event pair (so a failure names its cell and runs alone),
  on QBX-453's virtual clock. Fixture: a staying light track
  (`CountingGen`), a heavy generator (`HeavyGen`, 20x), a latent effect
  (`tw.test.clap.latency`'s arithmetic as a unit processor) and a folder with
  one live child, so arrivals, re-chases, folder arrivals and tails are all
  reachable. The fixture's generators write a material-position ramp (P4).
- **The render observer** (M0): a test-only hook in `twlive::renderLiveTrack()`
  that records (processor, thread id, material range) into a lock-free
  per-thread log the test drains between blocks. Compiled into the test seam
  only. The product's hot path pays one predictable branch.
- **The owner describe seam** (M1): `SLiveMonitor::describe()` appends
  `owners=` (counts per owner) and `transfers=`; a qxa asserts a counter over
  a window, never a log line from a live thread (conventions `12b001b2`,
  `20cb5976`).
- **Shadow mode** (M1): in a test build, every block compares the owner
  table's view with the masks' view for every processor and counts
  disagreements; the sweep asserts 0.
- **Sabotage.** Each milestone names its arms (§8). Harness rules: restore
  each file from its own saved bytes, touch it, rebuild after every restore,
  grep for the marker after every restore (conventions `3edd7117`,
  `64363c12`, `05ed877a`).

---

## 6. Traps

| # | Trap |
|---|---|
| T1 | **The Dekker pair in `pumpTake()`** (`twlivetail.cc:437-455`) and `waitIdle()` order the pump against the worker with seq_cst stores and loads. An owner table that replaces the holds must keep that ordering at the Job → Pump edge. A relaxed write without the pair reopens QBX-485's race. |
| T2 | **The freeze path is a fourth renderer** on another thread (main/readahead). `setLiveOwned()` takes the slot's own lock (`slivemonitor.cpp:2527`), and code that must act before the live lane owns a processor runs before that flip and drains work in flight (`d81498cb`). The Freeze edge cannot move onto the pump thread without that. |
| T3 | **Per-track state, not only processors.** `carryLatencyState()` must not carry a line a job owns (inv. 22). With records, the carry follows the record's owner; a table that covers processors but not lines would let the pump carry a worker's line. |
| T4 | **No allocation on a render thread.** The owner table and every record are sized at plan build (main thread) or plan adoption with storage prepared ahead, as `rs_.joinMask` is today (`twlivepump.cc:2232`). |
| T5 | **`joinHolds()` is a linear scan** (`twlivepump.h:481-488`). `mayRender()` is an indexed load; do not reintroduce a scan per call site. |
| T6 | **Synchronous harnesses without a worker** keep the pump's path (inv. 29: "NO WORKER, NO JOIN"). QBX-443/453's gates run there. The sweep must say which path a cell takes, and both must stay. |
| T7 | **The stepped sweep bypasses the worker's own loop.** Keep the threaded runs (`live_*` qxa cases, `playback_test`'s threaded variants) with loose bounds and sabotage the loop itself (`8f267c57`). |
| T8 | **RT-thread logs drop under contention.** Gate counters, not `assert-log` on live-thread lines (`12b001b2`). |
| T9 | **A window counter, not a process total** (`20cb5976`). |
| T10 | **A material-position oracle needs a position-varying signal** (cf. `4219fed1`): a constant tone passes a doubled block. |
| T11 | **`--` inside a `.qxa` XML comment** fails the parse. |
| T12 | **Parallel PRs in this subsystem** (QBX-493 is in flight): merge all open ones into a local integration branch and run the full gates before any is merged (`b94746d5`); assign CONTRACT invariant numbers in merge order (`5595be98`). |

---

## 7. What this plan will NOT fix

- **Instance sharing with the freeze path.** A plugin instance cannot be
  cloned, so the tail (a departing track rendered ahead, then claimed) stays.
  So does the ring/root epoch protocol of shell inv. 97 item 3. The plan only
  makes the Freeze edge one named transfer.
- **The cost of an arrival.** An arriving track's record is empty: it is
  chased and pre-rolled up to 4 s as today, on the join worker where it runs
  today. A record cannot hold material that was never rendered.
- **Seeks, wraps and transport edges.** Every track still starts over and is
  pre-rolled (inv. 24) on the pump; a first arm on a fresh pump still chases
  in its block (QBX-453 (2)).
- **Live-input chains.** A device stream cannot be rendered ahead. Its record
  is history only, and a departing monitored input still ends at the hand-off
  (inv. 22 NOT COVERED).
- **The caps and the accepted exceptions**: the 4 s pre-roll and tail caps,
  the 8 s bounded replay for held notes (`669cb8ab`), the D12 repeat, A4, a
  block missed under overload (`0cbaae74`).
- **The resampling pull path** (inv. 32 NOT COVERED), Windows/macOS-only
  timing, and `docs/MACOS_GATE.md`'s standing failures.
- **Cells the sweep finds failing on main.** M0 measures and lists them. Each
  is fixed by its own ticket, placed against a milestone (O7), not inside a
  representation milestone.

---

## 8. Milestones

Every row is one ticket (`depends_on` QBX-495) and one PR, mergeable on its
own, with every existing gate green. "Keeps" names the existing gates that
carry the milestone's no-change claim; the full `./ci/gates.sh` runs on each.
Sizes are honest guesses in changed lines, tests included.

**Why M0 is the sweep and not the ownership inventory.** The inventory is §1.7
of this document, done; turning it into code without a net is the risk. M1, M2
and M4-M7 each claim "no behaviour change" while touching 40+ decision sites.
The existing gates are one cell each, chosen after the bug. A refactor can
pass all of them and change a cell between them, which is how most of the
27 tickets were found (by the author, by ear). The sweep measures the cells
between the gates, so a no-change claim has a number behind it from the first
refactor on. It is also the only milestone that finds new defects rather than
moving code, so its findings can reorder the rest before the expensive steps
start. The inventory's only further use, shadow mode, comes in M1 at the cost
of one comparison per block.

| M | What | Gates (new; keeps) | Sabotage arms | Prose that flips | Size |
|---|---|---|---|---|---|
| **M0** | **The interleaving sweep** (§3.4, §5): the generator, the oracle P1-P5, the render observer, the material-ramp fixture, the per-track test tap, the baseline table. No product change except the observer hook. | New: the sweep family, asserting the recorded baseline exactly. Keeps: all `playback_test` QBX-443..492 cases, `live_*` qxa cases. | (a) let the pump render a masked track at one path (drop one `masked()` test): P1 fails in the tail cells; (b) skip the re-chase fade: P3 fails; (c) drop one block from the tail hand-back: P4 fails; (d) remove the observer's hook: the sweep fails loudly, not vacuously. | `playback/CONTRACT.md`: each inv. 22-36 NOT COVERED item gains its sweep cell id and measured result (unchanged wording otherwise). | ~1500-2500 (mostly test) |
| **M1** | **Ownership, shadow mode** (§3.1): `twLiveOwnership`, `transfer()` called beside every mask write, `mayRender()` defined; the masks still decide. A test-build check compares the two views every block. `describe()` gains `owners=`/`transfers=`. | New: shadow disagreements = 0 over the whole sweep and every live qxa case. Keeps: everything, bit-identical. | (a) skip one `transfer()` call (the tail hand-off): disagreements > 0; (b) transfer one block late: the same. | Adds O1 to `playback/CONTRACT.md` (as "maintained, not yet authoritative"). Comments at `twlivepump.h:455-488`. | ~500-800 |
| **M2** | **Ownership decides** (O2): every §1.7 call site asks `mayRender()`; `tailMask`/`joinMask` reads, `rechaseHeld()`, `joinHolds()` and the pump half of `joinPumpOwns()` are removed (masks kept only where they size buffers, until M6). The tail's hold flags that encode ownership fold into Job → Pump transfers; the Dekker pair stays (T1). | New: a grep gate that no `masked(`/`jm(`/`rechaseHeld(`/`joinHolds(` remains outside the ownership module. Keeps: sweep baseline exactly, all gates bit-identical (O5). | (a) `mayRender()` returns true for Job-owned: P1 fails; (b) the seek path forgets the take: QBX-485 gates and the seek cells fail; (c) carry ignores ownership: T3 cells fail. | Inv. 22's skip list → one rule (O2); invs. 29, 33, 35, 36 ownership sentences; `twliverender.h:29, 63-80` comments. | ~800-1500 (net negative) |
| **M3** | **QBX-494: a second arrival joins the running join** (A3). **Behaviour change.** On a kept reposition while a join runs, the new arrival's processors are transferred Pump → the running Job; the job adds the member (arrival list, roots, mask), reopening a Complete job as QBX-492 does. | New: the sweep cells (arm x Job-arriving x every phase) flip to PASS in the baseline; `live_arrival_second_arm` asserts no chase on the pump and the staying lane never dark; a unit gate with a third arrival. Keeps: QBX-460/486/488/492 gates. | (a) chase the second arrival on the pump: the lane-dark check fails; (b) queue it behind the job: its fade-in comes after the job's hand-back, the timing bound fails. | Inv. 29 NOT COVERED "a second arrival while the job runs is chased on the pump (QBX-494)" and the same in §1.6's limits; shell inv. 102 if it names it. | ~400-800 |
| **M4** | **The output record** (§3.2, O3, O4, O6), first instance: the alignment line as the record of a track's output node, read at its delay, on top of QBX-493's always-running history; then the bypass line as the record of an insert's input. `twLiveInputHistory` reads the record. **Depends on QBX-493 merged.** | New: unit tests of the record (material indexing across a lag move, missing below `validFrom`, carry by key). Keeps: QBX-452/442 gates, QBX-493's gates, the D12 crossfade gates, the sweep baseline exactly. | (a) index by stream position: the lag-move unit test fails; (b) read below `validFrom`: O6 test and QBX-493's no-hole gate fail; (c) carry by index instead of key: carry tests fail. | `twliveplan.h:369-403` (DelayLine prose); plan 60 §3.4 dated correction ("live delay lines are records since plan 61 M4"); playback inv. 24 sentence on `timeline`. | ~800-1200 |
| **M5** | **The generator history onto the record**: `hist_`/`abuf_`/`taps` (QBX-490/492) become the generator's own-output record, written by its owner. | Keeps: QBX-486/488/490/492 gates, `live_arrival_lag_grow`, `live_arrival_second_arm`, sweep baseline exactly; `missingFrames`/`heldFrames` unchanged. | (a) write the record from the pump while the job owns it: P1/O3 fail; (b) drop the 1 s floor: QBX-490's repeat gate fails. | Inv. 29 (QBX-492 correction) and 36 (b) wording on "a 1 s history"; `twlivejoin.h:160-210` comments. | ~500-900 |
| **M6** | **Rendered-ahead buffers as records**: the join root buffer, the re-chase buffer and the tail buffer become records written ahead by their job with a frontier. The join → tail hand-over (inv. 35/36) passes a record, not a buffer copy. | Keeps: QBX-454 (bit-identical through the hand-back), QBX-481/485/487 seek/wrap gates, inv. 35/36 gates, `live_disarm_mid_rechase`, the sweep baseline exactly. | (a) read at/after the frontier: QBX-454 (1) fails; (b) hand the tail a copy shifted by a block: P4 fails. | Inv. 22 (the buffer paragraph), 29, 35, 36. | ~1000-1800 |
| **M7** | **One worker job** (§3.3): `twLiveTail` and `twLiveJoin` merged into `twLiveJob` with per-member direction; inv. 35/36 become direction changes inside one job. Job state enums merge; `SLiveMonitor::TailStage` keeps its meaning on the main thread. | Keeps: every live gate, sweep baseline exactly; add the chosen triples to the sweep. | (a) a direction change that re-chases: the re-chase count gate fails; (b) a Departing member left as Arriving: the claim never comes, the tail cells fail. | Inv. 22 "BUILT TO BE REUSED" (done), invs. 29, 31, 33-36 consolidated into one job rule plus the direction table; `twlivetail.h` / `twlivejoin.h` class headers. | ~1500-2500 (net negative) |
| **M8** | **Consolidation**: the pairwise invariants 31-36 rewritten as consequences of O1-O6 plus the job directions; every NOT COVERED item either a sweep cell that passes, a ticketed failing cell, or listed in §7. | Keeps: everything. New: a check that every NOT COVERED item in `playback/CONTRACT.md` names a sweep cell or a §7 entry. | The new check: delete one cell id and watch it fail. | `playback/CONTRACT.md` invs. 22-36. | ~300-600, mostly prose |

**Placement of the two decided tickets.**

- **QBX-493** (A2) is in flight as its own fix and lands before M4,
  independently of M0-M3. If it lands after M0, its PR updates the sweep
  baseline for the cells it fixes (arm of the first latent track, any
  alignDelay grow), and says so. M4 then re-expresses its always-running line
  as the first record without changing behaviour.
- **QBX-494** (A3) is **M3**. It is placed right after ownership because, with
  an owner table, it is one transfer (Pump → the running Job) plus "add a
  member", which the join already does for a new child since QBX-492
  (`joinNewChildren()`). Waiting for M7 would hold a decided behaviour
  behind the two largest milestones. Building it before M2 would add another
  pairwise mask case, which A1 rules out.

---

## 9. Questions

1. **Do failing baseline cells block a milestone?** Recommendation: no. M0
   records them exactly with a ticket each, and a representation milestone
   must leave them as they are (O5). A fix is its own ticket that flips its
   cells. Otherwise every refactor is held hostage by the defect list.
2. **How large is a record?** QBX-490 keeps 1 s per generator. A2 needs the
   alignment record to cover the largest grow it must answer without a hole,
   and QBX-493 will choose that bound. Recommendation: the alignment record
   takes QBX-493's bound; a generator's own-output record keeps 1 s; a
   read beyond either is A4's silence and fade-in, counted. Memory is about
   0.4 MB per stereo second at 48 kHz per node, so the bound matters for a
   large live lane.
3. **Does the Freeze edge move into the transfer function?** The slot's
   `liveOwned` flag lives in the plugins layer and is flipped by
   `SLiveMonitor` with ordering rules of its own (T2). Recommendation: keep it
   in the monitor, make it the only Freeze ↔ live writer (it already is), and
   let the pump's table represent Freeze only as "not yet adopted / released".
   Moving it under the pump would cross the layering and the drain rule.
4. **Owner granularity.** Recommendation: per processor, with the track's
   per-track state owned by the owner of its processors, and the re-chased
   generator as the one split (§3.1). Per track would need `rechaseHeld()`
   again.
5. **Two workers or one after M7?** Today the tail and the join each have a
   worker thread, so a departing tail and an arrival render in parallel.
   Recommendation: keep two (one job each) in M7, so that no milestone
   changes timing; merge only if a later measurement shows no cost.
6. **Should the sweep run in every `ctest`, or a reduced set?** The pair
   space is about 5 events x 6 owner states x 5 phases x 5 events, a few
   hundred cells before pruning unreachable ones. Recommendation: all
   reachable pairs in `ctest` if the family stays under about 60 s on the CI
   box (virtual clock, no sleeps); triples behind a label that runs nightly.

---

## 10. Relation to other work

- **Plan 60** (PDC) built D, the delay lines and the runtime flips this plan
  restructures. Its decisions stand. M4 adds a dated correction to its §3.4.
- **QBX-453** built the virtual clock and the heavy fixture the sweep runs on.
- **QBX-454 / QBX-460** built the tail and the join on `twLiveWorkerJob`; M7
  finishes what inv. 22's "BUILT TO BE REUSED" began.
- **QBX-490 / QBX-492** built the one material-indexed buffer; M5 makes it the
  general case.
- **QBX-493** (in flight) is the first record instance (A2); **QBX-494** is M3
  (A3).
- **Shell inv. 97 item 3** (the ring/root epoch protocol) is unchanged; the
  tail's claim stays the Freeze edge.
