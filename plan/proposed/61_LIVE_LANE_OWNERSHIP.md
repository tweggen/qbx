# Proposal 61: Live lane ownership

**Ticket:** QBX-495. **Status:** PROPOSED (2026-12-28), not built. Revised the same day through seven
independent review rounds until GREEN (§11). The author answered every open
question on 2026-12-28 (§2, A5-A7). Written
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
| `seekHold_`, `wrapHold_` | `twlivetail.h:426, 433`; set at `:205-216`, by the monitor at `slivemonitor.cpp:2457, 2495` | holds against the monitor's CLAIM of a tail (main thread and pump), not ownership of a processor (corrected after review, F4) |
| `joinAttached_`, `joinGone_`, `joinAbandoned_` | `twlivetail.h:488-490` | the join's processors handed to the tail; `joinGone_` is set by the TAIL WORKER at the frontier (`twlivetail.cc:245`) |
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
   `joinDone_`, `preMask_` and the tail's further flags (two of them,
   `seekHold_` and `wrapHold_`, are claim holds rather than ownership, §1.7).
4. **The NOT COVERED lines** it cited as "around 1173-1179" are at
   `CONTRACT.md:1189-1194` (the QBX-492 correction) and `:1231-1241`.

Confirmed as stated: six buffer kinds (§1.8); `twLiveWorkerJob` has exactly
two implementations (`twLiveTail`, `twLiveJoin`, both `final`), with a
five-function interface (`twlivetail.h:23-36`); inv. 22 says the tail was
"BUILT TO BE REUSED" for the join (`CONTRACT.md:879-882`); `pumpTake()` is a
Dekker handshake (`twlivetail.cc:437-455`).

---

## 2. The author's decisions

Each is a stated convention in thinktank (notebook qbx2), or for A7 the
author's recorded answer. This plan makes no
new decision of its own. A1-A4 came before it. A5-A7 are the author's answers
to the questions it raised (2026-12-28; §9).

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
- **A5, `rechase-shrink-skipped-material-kept`** (2026-12-28, the answer
  to Q7): after a lag shrink inside a re-chase, the skipped material is KEPT
  in the generator's history. The job brings the generator through it with
  `bringForward_()`, and the history is written. It is not treated as
  never-rendered material (no A4 dip). M4b builds it (§3.2, §8).
- **A6, `cancelled-join-tracks-taken-over-by-new-join`** (2026-12-28, M3):
  when a new arrival's adoption lands while a cancelled join's worker is
  still in its last block, the new join takes over the cancelled join's
  tracks that are still in the plan. The cancelled join never releases them
  to the pump (§3.5, option (ii)).
- **A7, Q1-Q6 accepted as recommended** (2026-12-28; §9):
  - failing sweep cells are pinned with a ticket and do not block a
    milestone, except a P1 failure (a race), which is fixed or excluded
    before M2;
  - one owner per track, plus a per-insert override for a re-chased
    generator;
  - records keep QBX-493's bound for alignment and 1 s per generator, and
    an alignment line stays stream-read (no material-indexed alignment line
    now);
  - the Freeze edges stay in `SLiveMonitor`, and the pump's table mirrors
    them;
  - two worker threads stay;
  - all reachable pairs run in `ctest`; chosen triples and a threaded
    subset under load run nightly.
- **A8, the scheduling model and `live-overload-order`** (2026-12-28). The
  author asked for, and adopted, real-time scheduling as the target
  vocabulary, narrowly: it shapes M1-M7's interfaces, and a worker pool comes
  only on measurement (M9) (§3.6). The author confirmed the overload order
  (stated convention `live-overload-order`): an arriving member comes in
  later, faded in; then a re-chased generator fades out and back in; then a
  departing tail ends early with a run-out fade; never a staying member,
  never the RT. With it goes the derived convention
  `pump-never-blocks-on-plugin`: the pump never waits on a plugin resource
  another party holds.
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
- **One record per TRACK output for everything** (QBX-493's alignment line is per
  track). Rejected for the generator history: QBX-490 had to record the
  GENERATOR's own output, so the effects downstream stayed continuous while
  only the generator was re-chased. Records are per NODE output (a track's
  output or input, or an insert's own output, §3.2). Ownership, by contrast,
  is per track (§3.1), because the masks partition per-track state.
- **Option B for Q7** (the skipped range after a shrink reads as missing,
  with A4's silence and fade-in, and a gap list in the record). Rejected by
  A5: the material is rendered anyway, so dropping it creates a dip that
  need not exist.
- **Option (i) for M3's cancelled join** (exclude its tracks, so they start
  over on the pump). Rejected by A6: it chases on the pump, which A3
  avoids.
- **A material-indexed alignment line.** Rejected for now by A7: it would
  change samples in the lag-move cells. It is to be revisited only if the
  sweep shows an audible defect there.
- **Priority inheritance or the stack resource policy on the slot mutex.**
  Rejected: inheritance cannot make a plugin's chase run faster, one critical
  section can be 4 s long, and the pump must not wait at all, boosted or not
  (§3.6).
- **Least remaining distance first** as the within-class pick rule (the
  member nearest its hand-back goes first). Rejected: a long arrival could be
  pushed back by each further short one, without bound. Earliest `want`
  (deadline order) was rejected too: `want` is never moved after a miss
  (`joinLate_` is only a counter, `twlivepump.cc:2861-2863`; `retargetRechase`
  and `retargetArrival`, `twlivejoin.cc:171, 185`, change a lag, not the
  target), so the first arrival would always win and nothing would
  interleave. Round-robin within a class is used instead (§3.5, M3).
- **One pool shared with `CaptureRevalidator`.** Rejected: that pool is a
  fixed-priority heap with no deadlines
  (`tw303a/schedule/include/tw/schedule/capture_revalidator.h:36-49`), and its
  threads are not live threads, so the ownership guard would refuse their
  renders of a live-owned slot. A deadline for the READAHEAD (the playhead) is
  a possible separate later change, not part of this plan.
- **Cloning plugin instances** so the freeze path and the live lane never
  share one. Not possible for third-party plugins (no clone API, state
  transfer is not sample-exact). This is why the tail exists (§7).

---

## 3. Design

*(Revised 2026-12-28 after an independent review of the first draft,
`136023e7`, came back RED with ten findings, F1-F10. Each finding was checked
against the code and is resolved below; §11 lists what changed per finding.)*

### 3.1 One owner per track, with a per-insert override (milestones M1, M2)

**The unit is the TRACK, not the processor** (F3). Today's masks are per
track, and they partition more than processors: a track's delay lines, its
held frozen pages and its scratch (`twliverender.cc:121-131`,
`twlivepump.cc:313-324`). A live folder or an audio track with no inserts has
an alignment line and frozen inputs but no processor slot, so a per-processor
table could not say who carries its line. So:

- **Track owner.** Every track of the live lane has one owner: Freeze, Pump or
  one Job. The owner of a track owns its processors, its delay lines, its held
  frozen pages and its scratch.
- **Insert override.** One insert of a track may have a different owner from
  its track: the re-chased generator (inv. 33, 36 (b)). The job owns the
  generator, the pump owns the rest of the chain and sums the job's output in
  through `subst`. This is exactly what `joinMask` plus `rechaseHeld()` encode
  today. The override is the only per-insert entry.

**Indexed by the pump's adopted plan, remapped by identity at adoption** (F2,
round-2 N4). Workers render an OLDER plan than the pump's: the join keeps its
job plan across adoptions (inv. 29), and the tail renders the plan it was
handed off with (`twlivepump.h:521-523`). Plan indices therefore do not match
across the parties. Because no worker reads the table (below), it can be
indexed by the PUMP's adopted plan and remapped at each adoption by a track's
identity:

- **Identity** is the track's `key` when it is non-zero (`twliveplan.h:152-159`,
  the key delay lines are carried by). Otherwise it is the track's first
  insert pointer, which is the rule `adoptJoin()` already uses to find the
  job's tracks in a new plan (`twlivepump.cc:2282-2298`).
- **A track with neither** (key 0 and no insert) has no identity. It cannot
  be carried across an adoption today either: `prevLine` refuses key 0
  (`twliveplan.cc:144`), and `adoptJoin()` cannot match it. In the table it
  starts at Pump in each adopted plan, unless it is a member of a running job.
  Membership is plan data and is remapped exactly as today, so that case
  does whatever today's `heldOf = -1` path does. M1's shadow check proves
  the table agrees with the masks in every such case.
- **Uniqueness.** `finalize()` counts duplicate non-zero keys and duplicate
  first inserts among a plan's tracks. A test build asserts the count is 0,
  and it is exposed as a counter. Most `playback_test` plans set no key (19
  `.key =` assignments in `playback_test.cc`), so key 0 is the common case
  in the tests and must work. M1 does not make keys mandatory.
- **The insert override** is keyed by processor pointer, as `renderedMap_`,
  `joinHolds()` and `holdsRechase()` key today.

Storage: one entry per track of the adopted plan, plus a small fixed list of
overrides. It is allocated at adoption (inv. 15, §6 T4). Each entry packs
owner and job id into one `std::atomic<std::uint32_t>`.

**Workers never read the table** (F2). A worker renders exactly its job's
member list, which is fixed for the job, or changed only through M3's hand-in
slot (§3.5), and trusts it. The table is read by the pump (`mayRender()`), by
the shadow check (M1) and by the observer (§5). That removes the
reader-during-resize race and keeps the worker's hot path unchanged.

**The edges, who writes them, and the ordering they keep** (F4). The table is
a MIRROR of where the authority lives today, not a new authority over the
main thread or the workers:

| Edge | Authoritative event today | Thread | Table entry written | Ordering kept |
|---|---|---|---|---|
| Freeze → Pump (arm) | `SLiveMonitor` sets `setLiveOwned(true)` (`slivemonitor.cpp:453`) before publishing the plan (`d81498cb`) | main | by the pump, at adoption of the plan that names the track | the slot's own lock; adoption is after the publish |
| Pump → Job (arrival, re-chase) | `decideJoin()` posts the job (`twlivepump.cc:2186`) | pump | pump, before the post | the post is a release |
| Pump → Job (departure) | `decideTail()` hands the tail off (`twlivepump.cc:1403`) | pump | pump, before the hand-off | the same |
| Job → Pump | `releaseJoin()`, the join hand-back, `pumpTake()` at a seek | pump | pump, after the job's Complete (acquire) or the Dekker take | `pumpTake()`'s seq_cst pair with `busy_` (T1) |
| Job(join) → Job(tail) (inv. 35/36) | the TAIL WORKER takes the join's processors at the frontier in `joinBlock()` (`twlivetail.cc:245`, `joinGone_` seq_cst) | tail worker | pump, when it next observes `joinGone_` | `mayRender(·, Pump)` is false in both states, so the pump's lag in mirroring changes no decision |
| Job(tail) → Freeze (claim) | `claimForHandBack()`, then the monitor's `setLiveOwned(false)` (`slivemonitor.cpp:415`) | main | pump, at adoption of the plan without the track | `waitIdle()`: no block in flight |
| **Freeze → Job(tail) (take-back, inv. 34)** | `SLiveMonitor::takeBackTail_()` re-owns the departing members, `setLiveOwnedLane(true)` (`slivemonitor.cpp:2502-2527`, at `:2516`), and the tail restarts | main, then pump | pump, when it re-posts the restarted tail | as the take-back orders it today (shell inv. 104's arm order) |

So `transfer()` is pump-thread code that RECORDS each edge at a block
boundary. The edges that happen on the main thread or the tail worker keep
their own authority and ordering, and the pump mirrors them at the next point
where it can observe them. The **claim holds** (`seekHold_`, "any thread", set and dropped by the
main thread and the pump, `twlivetail.h:205-209`; `wrapHold_`, pump,
`:210-216`; the monitor writes at `slivemonitor.cpp:2457, 2495`) hold off the
monitor's CLAIM. They are not ownership of a processor, and they stay out of
the table and out of M2.

**One may-render check**, `mayRender(track or insert, Pump)`, replaces the
pump's OWNERSHIP reads: `rechaseHeld()`, `joinHolds()`, the pump half of
`joinPumpOwns()`, and the `masked()`/`jm()` tests on the pump's render,
reposition, carry, pre-roll and transport paths. Inv. 22's skip list becomes
one rule. **Membership stays plan data** (F8). The tail's member set
(`tailTracks`, `tailMask` and `tailParent` derived by `finalize()`,
`twliveplan.cc:71-105`), the job's member list, the tail worker choosing what
it renders (`twlivetail.cc:669, 682`) and the sum-side skip of a member child
in `renderLiveTrack()` (`twliverender.cc:126`) answer "which tracks belong to
this job", not "who renders now", and keep their reads. M2 renames them to
membership accessors (`isTailMember()`, `isJobMember()`) so the gate can tell
the two apart.

The job STATE enums stay. They describe a job's progress, not ownership.

### 3.2 One record type for rendered output (milestones M4-M6)

**One record type, two index domains, one writer, no overwrites** (F5,
revised again after round-2 N2/N3). The first draft indexed every record by
material position and called M4 a pure representation change. Those two
claims contradict each other. After a lag move L → L' on a node, today's
stream line keeps returning frames rendered under L for the next d frames
(`twLivePlan::runDelayLine()`, `twliveplan.cc:272-320`). A material read at
`pos − d − L'` returns other frames there, so any cell with a latency change
under a sum that has a delayed sibling would change its samples. Round 1
then added a segment table to one stream ring. Round 2 showed that table
models a case that never happens (N2). The record is now:

```
struct twLiveOutputRecord {
    std::uint64_t key;            // node identity (track key / first insert / processor)
    Domain        domain;         // Stream or Material: what the index means
    idx_t         channels;
    std::size_t   cap;            // frames per channel, set at plan build / adoption
    float        *buf;            // planar ring, at (index % cap)
    offset_t      floor;          // first index really written and still held
    offset_t      frontier;       // first index not yet written
    std::uint64_t timeline;       // Stream only: zeroed by a reposition (QBX-442)
    // Stream: readStream(pos - d) is today's runDelayLine() read, with its
    //         crossfade and fade-in, bit-identical.
    // Material: readMaterial(m, n, dst): a frame outside [floor, frontier)
    //         is MISSING; nothing else is defined. (No gap list: see the
    //         shrink below and §9 Q7.)
};
```

- **Write order is the index order.** The writer advances `frontier`
  monotonically and never rewrites a written index (O4).
- **Stream records** are the alignment line and the bypass line (M4), and the
  rendered-ahead buffers (M6). They are read by stream exactly as today.
- **Material records** hold an insert's own output, the generator history
  (M5). Today that history is already a ring indexed by MATERIAL (`at =
  mat_[e] % cap`, `twlivejoin.cc:243`), written monotonically in material.
  On a lag GROW nothing is rendered twice: the generator holds its run and
  the job replays the difference from the history (`twlivejoin.cc:303-326`,
  `heldBlock_`). So no material frame is ever covered twice. Round 1's
  Older/Newer selector, its overlap unit test and M5's arm (b) tested a case
  that does not exist; they are removed. The only thing a material read
  defines is MISSING: below `floor`, or at or after `frontier`.
  The caller applies A4 (silence, then a fadeFrames fade-in). Never
  invented (O6). (A2's "hold the old tap" belongs to the alignment line, a
  STREAM record, not to a material read.)
- **The shrink case, and today's defect in it.** On a lag SHRINK the
  material jumps forward and `catchUpLive()` renders through the skipped
  range with its output DISCARDED (`twlivejoin.cc:328-332`). When the
  catch-up succeeds, `mat_` moves to the new position but `histFrom_` does
  not, so the ring indices of the skipped range keep whatever they held
  before: material from one ring length earlier, or zeros. A later grow that
  reads back into that range plays those frames as history
  (`readHistory_()`, `twlivejoin.cc:255-280`: only `m < floor || m >= mat_`
  counts as missing). Confirmed from the code by two reviews; not yet run
  (run and fixed by M4b, QBX-503: see the corrections after §8's table).
  The fix (A5, the author's answer to Q7) keeps the material: the job brings
  the generator through the skipped range with `bringForward_()`, which
  already renders forward in blocks and writes the history
  (`twlivejoin.cc:226-248`), instead of `catchUpLive()` with its output
  discarded. The history then stays contiguous in material and the record
  needs no gap concept. `catchUpLive()`'s gap bound
  (`twpluginslotproc.cc:1532`, `maxGap`) is kept: a skip beyond it still
  takes today's `histFrom_ = need0` path, which moves `floor` and reports
  everything before it MISSING. Either way this is a BEHAVIOUR CHANGE in the
  "shrink, then grow back past the shrink, inside the history, during a
  re-chase" cell, so it is handled outside M5 (§8). M0 pins the cell with
  its measured result. A small ticket before M5 (M4b) runs it first to
  confirm the stale read, then fixes it and flips the cell. M5 is then
  bit-identical to M4b. (Option B, reading the range as missing with A4
  and a gap list, was rejected; §2.1.)
- **Sum nodes are stream-only.** A sum (the tail parent's summed input, a
  join root's output) has no single material offset.
- **One writer**: the owner of the node's track (or the override's owner, for
  an insert's own output). Readers read below `frontier` only, the rule the
  join's buffer already keeps.
- **Carried by identity** from plan to plan, as `carryDelayLine()` carries
  lines.
- **What each of today's six kinds becomes:**

  | Today | As a record | Domain |
  |---|---|---|
  | alignment line | the track output's record (M4, on top of QBX-493) | stream |
  | bypass line | the insert input's record; `twLiveInputHistory` reads it (M4) | stream |
  | generator history (`hist_`, taps) | the generator's own-output record (M5) | material |
  | join root buffer | the arriving root's output record, written ahead (M6) | stream (sum) |
  | re-chase buffer (`rbuf_`) | ITS OWN record of the ASSEMBLED output the consumer plays, written ahead by the job (M6) | stream |
  | tail buffer | the tail parent's summed-input record, written ahead (M6) | stream (sum) |

- **Why the re-chase buffer is not merged with the history** (N3). They are
  two different signals. `hist_` is the generator's raw own output by
  material. `rbuf_` (`twlivejoin.h:271-273`) is the block stream the
  consumer plays, by job block: the history replay, the seam crossfade from
  the old run (`xOld_`/`xDone_`) and the fade-in after missing material
  (`rampFrom_`), all assembled by the job (`twlivejoin.h:321-331`). Merging
  them would move that seam assembly to the readers (the pump, and the tail
  after a hand-over), and carrying fade state between readers is the defect
  class sabotage A9 exposed (`CONTRACT.md:2000-2004, 2119`). So the job keeps
  assembling, and its output stays a stream record of its own. M6 is then a
  representation change for it too.

**No material-indexed alignment line** (A7, §9 Q2). The first draft's idea,
an alignment grow as a read further back by material, would change samples
in the lag-move cells. It is not built now, and it is to be revisited only
if the sweep shows an audible defect there.

### 3.3 One worker job (milestone M7)

`twLiveTail` and `twLiveJoin` become one `twLiveJob : twLiveWorkerJob` with a
member set and, per member, a direction:

- **Arriving**: chase, pre-roll and render ahead from `want`; hand back to
  the Pump at the frontier (inv. 29).
- **Re-chased**: a staying generator rendered alone; the pump substitutes it
  into its chain; it fades out and back in (inv. 33, 36 (b)).
- **Departing**: render ahead from the hand-off until the 4 s cap or silence;
  hand to the Freeze side through the monitor's claim (inv. 22).

Inv. 35 and 36 become a change of a member's direction inside one job. Two
worker threads stay (§9 Q5: merging them would serialise a tail behind a
chase). QBX-494 is M3 on today's join (§3.5); M7 carries its member hand-in
over.

### 3.4 The generated interleaving sweep (milestone M0)

A deterministic sweep on QBX-453's virtual clock. It drives `renderOneBlock()`
on the test thread and steps the workers with `stepTailWorkerForTest()` and
`stepJoinWorkerForTest()`, as the QBX-454/460 gates already do.

- **Events** E = {arm, disarm, latency change (grow and shrink of a lag or an
  alignDelay), seek, wrap}.
- **Owner state of the target track** when the second event lands: Pump,
  Job-arriving, Job-re-chased, Job-departing (tail running), tail claimed
  (Released), taken back.
- **Worker phase**: posted and not started; Complete and not handed back;
  reopened (QBX-490/492); cancelled; and **inside a block**. A stepped
  harness never reaches that last phase by itself: the pump never decides
  while the worker is inside a block, which is why inv. 35's deferral went
  ungated (`CONTRACT.md:1784-1790`) (F7). The sweep reaches it with a
  MID-RENDER PARK, the shape of the QBX-486 gate (`CONTRACT.md:1812-1818`).
  A hook inside the worker's block (an event source's `collect()` of the
  worker's block length, as `playback_test.cc:7950-7960` does, or the
  live-chase hook, `:8083-8090`) makes the second event and PARKS the
  worker there. The pump's wake then runs on a REAL SECOND THREAD with a 2 s
  limit. It is not re-entered on the worker's thread (round-2 N1): a nested
  call would see the worker's `busy_` set by its own thread, so `pumpTake()`
  and `waitIdle()` (`twlivetail.cc:437-455`) would always run into their
  timeout, and a pump that takes a slot lock the worker holds (inv. 35's
  class) would self-deadlock instead of being a measurable blocked wake.
  The parked worker is released when the pump's wake RETURNS, or when the
  wake reports itself blocked on the worker. That report is a test counter
  incremented inside the real waiting loops: `pumpTake()`'s spin and
  `waitIdle()`. Inv. 35's deferral is NOT a waiting loop: `decideTail()`
  leaves the tail Pending, returns, and decides again at the next wake
  (`CONTRACT.md:1792-1797`), so it falls under "the wake returned", with
  `tailDeferrals()` as its counter.
  **No real-time race after the release** (round-3 R1). `pumpTake()` spins
  on the wall clock with a 50 ms budget (`twlivetail.cc:437-455`, called
  with 50000 µs at `twlivepump.cc:1799`), and `waitIdle(timeoutMs)` is
  wall-clock too. After a release on a "blocked" report, success versus
  timeout would be a race between the worker finishing its block and that
  budget, and under load the cell could flip while its baseline is asserted
  exactly. So, under the sweep's test seam, while the harness controls the
  worker, these two budgets are simply UNBOUNDED (a test switch on the
  seam). The wait ends only when the worker's `busy_` clears, never by timing
  out. They are NOT counted on the virtual clock: that clock advances during
  a step, because `HeavyGen` charges every processed frame to it
  (`playback_test.cc:611-613`). A wait reading it on another thread would
  race the worker's remaining block again, in another clock (round-4 S2).
  The only real-time bound is the cell's 2 s hang limit. The TIMEOUT paths
  are visited by cells of their own, in which a second test switch forces
  the budget to expire at a chosen call. Both outcomes are then
  deterministic. The product's budgets are unchanged.
- **The Freeze side** (F7). `playback_test` does not link `SLiveMonitor`. The
  sweep uses a MODEL MONITOR that drives the tail's own API the way the
  monitor does (`claimForHandBack()`, `holdForSeek()`, `requestTakeBack()`,
  release), and the MODEL FREEZE RENDERER of QBX-454 gate (5)
  (`playback_test.cc:10341-10407`: a freeze path that renders the released
  instrument between the pump's blocks). Cells that depend on the real
  monitor's ordering (`setLiveOwnedLane`, the epochs, the flux layer, shell
  inv. 97 item 3 and 104) are covered only by the timing-dependent `live_*`
  qxa cases. The exact baseline does NOT cover them, and the plan says so at
  every milestone that touches those edges (M2, M7).
- **Pairs** (first event, owner state x phase, second event) in the gate;
  chosen triples nightly once M7 lands; and a small THREADED subset under
  load nightly (`loadloop2.sh`-style), because the stepped sweep cannot see
  real preemption (T7).

**The oracle**, built from the conventions in §2:

- **P1 one renderer, over ownership intervals** (F6). A test-only observer in
  `twPluginSlotProcessor` itself records every call that advances a
  processor's run: `render()`, the live chase, the catch-up, the fade-out
  render and a freeze-path render. That covers the paths a hook in
  `renderLiveTrack()` would miss: the join's solo re-chase render
  (`twlivejoin.cc:237`), `catchUpLive` (`twlivejoin.cc:329`,
  `twlivepump.cc:1090`), `chaseLive` (`twlivepump.cc:336`),
  `renderLiveFadeOut` (`twlivepump.cc:2169`), and the freeze path. Each call
  carries a ROLE (pump, join worker, tail worker, freeze), set by a
  SCOPED thread-local tag: set on entry to a party's step, restored on exit
  (RAII), so a nested or interleaved call cannot leave a wrong role behind
  (N1). In the stepped harness the parties share one thread, so a thread id
  would tell nothing. The property:
  **after a hand-off to a new owner, the previous owner makes no call on the
  processor until the hand-back**, judged in CALL ORDER around the recorded
  transfer, not by stream block. This is what lets inv. 33 pass: the pump
  renders the old run's fade-out at `want` BEFORE the post, then the worker
  renders from `want − K`.
- **P2 only the affected track waits.** A staying track that is not the
  target is never dark and never reset.
- **P3 every seam a crossfade.** The largest sample step at any seam stays
  below the existing bound (0.01), except the accepted exceptions, each
  counted: the D12 repeat, A4's silence and fade-in, and an overload block
  miss (`0cbaae74`).
- **P4 no doubled or dropped material** (F9). The fixture's generators use
  QBX-490's material tag: a constant level plus `1e-5 x (material mod 500)`
  (`playback_test.cc:9527-9580`, `CONTRACT.md:2074`). Its wrap step (4.99e-3)
  stays under P3's bound, so the tag does not trip P3. The per-track tag is
  read through a per-track test tap after the fader and decoded. It must
  advance by one per frame through each transition, apart from the counted
  exceptions.
- **P5 zero pump blocking on plugin resources** (O8; the number is reused
  deliberately: the first draft's P5, "no allocation or lock on the RT path",
  was dropped in round 1 because no gate checked it). In every cell, M1's
  counter of pump calls that took a slot mutex on a processor not owned by
  Pump reads 0. Until M1 lands, the cell records the count and pins it.
- **P6 misses only where the overload order allows them** (O9, O10). A miss
  is defined once, in O9: a frame at or after the member's deadline where the
  track's material tag is absent at P4's per-track tap, observed once, at what
  the RT consumed. The sweep generator knows each track's ROLE in the cell
  (arriving, re-chased, departing, staying) and attributes every miss by it.
  In each cell: worker-class misses appear only in the roles O10 allows
  there, never on a staying track; PUMP-class misses (a block the pump itself
  missed: a dropped block under overload, or a seek/wrap re-chase done on the
  pump, `twlivepump.cc:300-343`, `chaseLive` at `:336`) are allowed only where
  the cell charges the pump, and are reported as their own class (QBX-443's
  account). Fade frames are counted separately, as P3 counts its
  exceptions. The per-job counters ("against the job") stay diagnostics.

**The baseline.** M0 records, per cell, PASS or the failing property with its
measured number, and the sweep asserts it exactly. One exception: **a cell
that fails P1 on main is a race and may be nondeterministic.** It is fixed,
or excluded with its ticket, before M2 starts, not pinned (§9 Q1). Any other
cell that fails on main gets a ticket and stays pinned. A refactor that
changes a pinned result fails until its PR updates the cell and says why.

### 3.5 M3's design: a second arrival joins the running join (F1)

The first draft said the join already adds a member for a new child since
QBX-492. **That was wrong.** QBX-492 leaves a new child under an arriving
folder to the PUMP: it is chased on the pump, its frozen copy in the job's
plan is muted (`twLiveJoin::muteFrozen()`), and it is summed into its parent
from the hand-back on (`twlivepump.cc:2510-2526`, `CONTRACT.md:1182-1189`).
Nothing today adds a member to a running job. M3 therefore needs its own
design:

- **The job renders the plan it was posted with.** In that plan the second
  arrival is not a member: it is a frozen input of the job's root, or (the
  QBX-494 case, a top-level arm) not in the job's subtree at all. So the
  second arrival is a **second member set with its own plan**: a
  `twLiveJoinMember` that the PUMP builds at the adoption that brings the
  arrival in. It holds its tracks' mask, roots, buffers, taps and arrival
  list, sized for its own plan. This is the work `decideJoin()` does today
  before `make_shared<twLiveJoin>` (`twlivepump.cc:2186`), allowed by inv. 15
  at an adoption.
- **Hand-in, not growth.** The job's own arrays are never resized while the
  worker may be inside a step that holds a slot lock for a 250 ms chase. The
  pump publishes the member through a SINGLE hand-in slot (an atomic
  pointer, release). The worker claims it at its NEXT STEP BOUNDARY with a
  compare-and-swap to null (acquire) and owns it from then on. Mask entries
  in the pump's view are set at publication (Pump → Job for the new tracks,
  §3.1).
- **The slot's rules** (round-2 N5):
  - **Unclaimed means the pump's.** Until the worker's CAS succeeds, the
    member belongs to the pump. The worker may sit inside one step for a
    whole chase (up to the 4 s pre-roll), so the slot can stay full for that
    long.
  - **A third arrival while the slot is full.** The pump takes the
    unclaimed member back (CAS the slot to null). If that succeeds, it
    builds ONE combined member for the second and third arrivals from the
    newer plan (an adoption, so allocation is allowed, inv. 15), publishes
    it and frees the old one. If the CAS fails, the worker claimed the
    member in between, the slot is now empty, and the third arrival is
    published as its own member. Either way it is never chased on the pump
    (A3) and never queued behind the running members. The slot is never
    waited on.
  - **A cancel while the slot is full.** A seek, wrap or transport edge
    cancels the job. The pump CASes the slot to null first. If it gets the
    member, the member is freed with the job's other state, on the thread
    and at the point where the job object is released today. A member the
    worker already claimed is part of the job and goes with it.
  - **A plan that drops a track of an unclaimed member** rebuilds or drops
    that member the same way, before the worker can see it.
  - **Publishing re-posts the job** (round-3 R2). The worker lets a job go
    when `workerStep()` returns false (Complete, `twlivetail.cc:780-794`).
    Between Complete and the pump's hand-back, no step boundary comes, and a
    member left in the slot would never be claimed, its tracks silent. So
    publishing a member always RE-POSTS the job on the join worker,
    reopening it first if it is Complete: `twLiveJoin::reopen()` (Complete →
    Running, `twlivejoin.cc:211-216`) plus `joinWorker_.post()`, exactly as
    QBX-490's reopen does (`twlivepump.cc:2528-2535`). The worker's
    `postSeq_` check (`twlivetail.cc:787-793`) closes the race between a
    step returning false and the re-post. If `reopen()` refuses (the job
    gave up), the member is posted as a NEW job (an ordinary join, below).
  - **A cancelled job whose worker is still inside its last block.**
    Today's one-join-at-a-time guard (`if( join_ && !joinDone_ ) return
    false`, `twlivepump.cc:2035`) would send the new arrival to the pump,
    which A3 forbids. The worker side is safe to change: `post()` swaps the
    job under the worker's mutex and cancels the old one, and the worker
    takes the new job only after the old step returns
    (`twlivetail.cc:754-765, 778-794`), so two jobs are never rendered at
    once. The PUMP side is not (round-4 S1). `decideJoin()` picks as arriving
    every track none of whose processors the pump has rendered
    (`twlivepump.cc:2041-2053`). The cancelled job's own tracks were never
    rendered by the pump, so they qualify again at any kept adoption in that
    window. Today they are kept out only by that guard, and by the mask
    that holds them from the pump "until the worker lets go" (`:2224-2228`).
    `decideJoin()` clears that mask (`:2038-2039`). The pump's join state
    (`join_`, `joinDone_`, `joinCancelled_`, `rs_.joinMask`) describes ONE
    job. The author decided (A6) that the new job TAKES OVER the cancelled
    job's tracks. (Option (i), excluding them so they start over on the
    pump, was rejected; §2.1.)
    - **(ii) Take over (decided, A6).** The new job takes the cancelled
      job's tracks that are still in the plan as members, chased by the
      worker after the old job's last block. The cancelled job never releases
      them to the pump. Its other tracks (those that left the plan) are
      released when it goes idle, as today. The serial worker guarantees one
      renderer: the old job's block in flight at the post finishes, but the
      old job starts no further block, and the new job starts only after
      that step has returned.
    - **(ii) never parks the pump behind the worker** (round-5 T1). The
      cancelled job's worker may still hold a taken-over processor's slot
      lock for a whole chase (up to the 4 s pre-roll). `decideJoin()` today
      calls LOCKING slot methods on every candidate: `isGenerator()` in the
      scan (`twlivepump.cc:2051`; inv. 35 names it, `CONTRACT.md:1800-1809`)
      and `forgetContinuity()` before the post (`twlivepump.cc:2133-2136`,
      which takes the slot mutex, `twpluginslotproc.cc:577-582`). Doing that
      for a taken-over track would block the pump and darken the lane:
      inv. 35's defect, against its rule that the pump never calls a locking
      slot method on a processor the join worker holds. So, for taken-over
      tracks:
      - the pump asks NO locking question. It takes what it needs (generator
        or not, channel counts, roots, the arrival and re-chase lists) from
        the cancelled job's own lock-free lists, which were built when that
        job was posted. M3 adds a read accessor for the arrival list:
        today `twLiveJoin` exposes only its count, `arrivals()`
        (`twlivejoin.h:211`). The lock-free questions `liveOwned()` and
        `latencyFrames()` (atomic loads) may still be asked. Every locking
        call on the post path is avoided for a taken-over processor (round-6
        U1):
        - `isGenerator()` in the arrival scan (`twlivepump.cc:2051`) and in
          the staying-generator re-chase scan (`:2098`, before
          `renderedBefore()`);
        - `isGenerator()` and `channelCount()` in the `twLiveJoin`
          constructor, which runs on the pump (`twlivejoin.cc:59, 74-78`;
          `channelCount()` takes the slot mutex,
          `twpluginslotproc.cc:55-59`), and `channelCount()` at
          `twlivepump.cc:2150`;
        - `forgetContinuity()` before the post (`:2133-2136`);
        - `renderLiveFadeOut()` per re-chase entry at the post (`:2169`):
          for a taken-over re-chased generator it is SKIPPED, not just made
          lock-free, because no old run is sounding on the pump to fade
          (the cancelled job rendered it);
      - `joinHolds()` and `rechaseHeld()` (`twlivepump.h:476-488`) consult
        `cancelledJoin_` as well as `join_` until the cancelled job lets go
        (after M2 this is `mayRender()`, whose table mirrors both jobs), so
        no pump path takes a lock on a processor the cancelled job still
        renders;
      - the forget moves to the worker. The new job's first step calls
        `forgetContinuity()` on the taken-over processors before their first
        render. The lock is free then, because the old step has returned;
      - the new job treats them as FRESH arrivals: a full chase, the chain
        pre-roll, and the bypass line's timeline zeroed as at any reposition
        (inv. 24). Nothing depends on the old job's interrupted chase state,
        lines or scratch.
      Simply skipping the forget would leave the new job starting on the old
      job's interrupted chase (mid-chase, at the old lag), so the forget is
      moved, not dropped.
    **Why (ii) (A6).** Under (i) a cancelled arrival is still chased
    on the pump, the whole-lane silence A3 and
    `second-arrival-joins-running-join` exist to avoid. Under (ii) it is
    chased off the pump, like any arrival. The price is that the old job's
    release must skip the tracks the new job took over. That is exactly what
    the owner table records: those tracks go Job(old) → Job(new), and the
    mirror of the old job's release skips any track not owned by Job(old).
    **Scope.** Option (ii) applies only when a NEW arrival's adoption lands
    in that window. A join cancelled by an adoption that brings no new
    arrival still returns its tracks to the pump for a synchronous chase, as
    today. That case is deliberately out of M3 and listed in §7.
    **New M3 pump state:** a second job pointer
    (`cancelledJoin_`), kept until the cancelled job's worker lets go, with
    its mask (`cancelledMask_`, the tracks it still holds and the new job did
    not take). The pump watches that job go idle and releases only what that
    mask names. Under (ii) the new job's `rs_.joinMask` includes the
    taken-over tracks from the post. Both are sized at the adoption (inv. 15).
  - **Pump-side reclaim** uses a plain `exchange(nullptr)` on the slot. The
    worker's claim is the same exchange. Whoever gets the non-null pointer
    owns the member, which makes the absence of a race or ABA obvious (the
    round-3 reviewer found none in the CAS form either).
- **Per-member state (new; none of it exists today).** The first draft said
  per-root `rootOwner_` "already allows" a hand-back at each member's own
  frontier. **That was wrong** (N5). `rootOwner_` and `rechaseOwner_` mean
  "the tail plays this entry" (1) or "dropped" (2) (`twlivepump.h:608-616`,
  `twlivepump.cc:2327, 2408`). The job has ONE state, ONE frontier, and its
  buffer is read only once Complete (`CONTRACT.md:1136-1141`). M3 adds, per
  member:
  - its own plan (`shared_ptr`), mask, roots, root buffers, taps, arrival
    and re-chase lists, and its own `rootOwner_`/`rechaseOwner_` with their
    tail-track/slot companions;
  - its own state: Pending (in the slot) → Running → Complete → HandedBack,
    plus Dropped and Cancelled, and Complete → Running again on a reopen
    (QBX-490/492's retarget, now per member);
  - its own frontier and margin test. The read rule becomes per member: a
    member's buffers are read only once THAT member is Complete, or below
    its frontier when it is reopened (the hand-back tail's rule today).
  The JOB's state is the aggregate: Running while any member runs; Complete
  when all are Complete or handed back; Cancelled for all members at once.
- **How the tail addresses a member** (inv. 36). Today the tail attaches to
  the join's entries by root or re-chase index (`rootTailTrack_`,
  `rechaseTailTrack_`/`Slot_`). With members, an entry is (member id, entry
  index). The tail's attachment, `joinGone_` and the hand-over in
  `joinBlock()` (`twlivetail.cc:245`) take that pair. A disarm that hits a
  member still in the slot rebuilds or drops it (above) and never reaches
  the tail.
- **What joined means, measurably.** One worker runs one step at a time, so
  a member handed in during the first arrival's chase starts after that step
  in either design. The difference is what follows. **Joined**: the worker
  interleaves the members step by step (the second's chase, then each one's
  catch-up block alternately), and each member hands back at its own
  frontier (the per-member state above). The pick rule (stated identically
  in M3): among members whose resources are free, the class first by O10
  (Departing, then Re-chased, then Arriving); within a class, ROUND-ROBIN among the class's ready members, one step each in turn (no starvation, no target arithmetic, deterministic). **Queued**: the second starts only
  after the first member has handed back. The gate defines its bound so the
  two separate: a first arrival whose remaining catch-up (after its chase)
  is much longer than the second's chase plus catch-up. A joined second
  arrival is then heard before the first's hand-back; a queued one after
  it. Under round-robin the second arrival converges at half the worker's
  share, so the fixture's cost parameter must make the second's chase plus
  catch-up, at that half share, finish before the first's hand-back.
  Sabotage arm (b) is defined on that fixture.
- **Cancellation.** A seek, wrap or transport edge cancels the whole job, all
  members, with the slot rule above (inv. 29). A plan that drops one track
  drops it from its member only (inv. 29's QBX-488 correction, per member).
- **Still on the pump** (unchanged, §7): an arrival with a device input; a
  new child under an arriving folder (QBX-492's rule stands, folding it into
  a member is a possible follow-up, not M3); a second arrival while a TAIL
  runs and no join does (that is an ordinary join).
- **Size: about 2000-3000 lines**, tests included. (The first draft said
  400-800; round 1 raised it to 1500-2500; the per-member state of round 2
  raises it again.)

### 3.6 The scheduling model (shapes M1-M7's interfaces; a pool only in M9)

*(Added 2026-12-28. The author asked whether real-time scheduling, and the
deadline-scheduled task queues it uses, should be the target abstraction.
An independent analysis answered "yes, narrowly": the vocabulary shapes
M1-M7's interfaces now, and a worker pool comes only later and only on
measurement. The author adopted that (§2, A8).)*

The live lane is a small real-time system: a few tasks of different
criticality share a few exclusive resources. Naming it that way makes the
hard part explicit. The hard part is a limited set of threads meeting
resources that cannot be parallelised (a plugin instance, the audio input),
and betting on more threads does not solve it.

**Tasks.**

| Task | Criticality | Period / deadline | What a miss costs today |
|---|---|---|---|
| RT callback | hard | the device period | an audible dropout; never allowed to wait on anything below it |
| Pump | firm | one block; deadline = the block's START (a block is dead only once the clock's next frame is past its start, `twlivepump.cc:535-537`); the lead is the pump's target, i.e. slack, not the deadline | a late block is dead and dropped (the RT went without), counted by QBX-443's chase-miss account (`twlivepump.cc:534-545`) |
| Worker jobs (join, re-chase, tail) | soft | the pump block that reads the frame | the pump already WAITS at `want` while the RT still has a block queued (`CONTRACT.md:1136-1138`): that queued block is the slack; past it, a fade (late join, run-out) |
| Freeze path and readahead | soft, anticipative | before the playhead needs the page | a page miss, counted; never on the live path |

**Resources.**

| Resource | Holder | Properties |
|---|---|---|
| A plugin instance (its slot mutex and its run) | one owner at a time (§3.1) | exclusive, non-preemptible, material-ordered (a run renders forward only). Worst-case critical section: one chase step, capped at 4 s of material by `kMaxPreRollSeconds` |
| The device input | the pump only | released only when the device block arrives, and cannot run ahead. This is why a track with a device input stays on the pump (inv. 29, `CONTRACT.md:1112`) |
| The ring | the pump (single producer) | the RT is its single consumer; a full ring is a counted drop (inv. 15) |

**The blocking rule.** A task of higher criticality never waits on a
resource a lower WORKER-side party holds (a worker job, or the freeze path's
render). Main-thread holders of a pump-owned slot's mutex are outside this
rule and this plan (§7, QBX-496). It READS ownership (§3.1, `mayRender()`), or it
try-locks and counts. The codebase already does both for lower parties:
- a render from a non-live thread of a live-owned slot (the freeze path)
  gets silence and is counted (`twpluginslotproc.cc:2036-2042`,
  `liveOwnedRefusals()`);
- the main thread's latency poll try-locks (`twpluginslotproc.cc:1007`).
Inv. 35's defect, in this vocabulary, was a PRIORITY INVERSION:
`isGenerator()` takes the slot mutex (`twpluginslotproc.cc:524-528`), and the
firm pump called it while a soft worker held that mutex for a whole chase.
Rounds 5 and 6 of this plan's review (T1, U1) found the same inversion in
the first design of M3's take-over. The rule is author-backed as the derived
convention `pump-never-blocks-on-plugin`. It becomes O8, gated from M1 on.

**The overload order** (author-confirmed, convention `live-overload-order`,
§2 A8). When the live lane cannot do everything in time, what is given up
first:
1. an ARRIVING member comes in later, faded in;
2. a RE-CHASED generator fades out and back in;
3. a DEPARTING tail ends early with a run-out fade.

Never a staying member, and never the RT, for WORKER lateness. The order
does not cover a block the pump itself misses: that is a separate pump-class
miss, counted by QBX-443's account and accepted under overload (convention
`0cbaae74`); the author recorded the scope as `live-overload-order-scope`.
This is O10. Today's behaviour
already follows it in most places (the join's late hand-back, inv. 33's
fade, inv. 22's run-out). The sweep checks it in every cell (P6).

**Anticipative versus real-time-only work.** Frozen pages can be rendered
early, and are. Live input can never be. The tail and the join are
anticipative up to their buffer: they render ahead of the pump by at most
the buffer's capacity (the tail's 4 s cap, the join's margin plus 4
blocks). Records (§3.2) are what makes work anticipative. A node whose
record holds the frame does not need a renderer at the deadline.

**Critical-path bounds.** A new track cannot sound before its chase ends,
however many cores there are: chase, then catch-up, then margin, then the
fade's block form a chain. Inv. 29's arrival bound is exactly that chain.
Capacity can shorten waiting; it cannot shorten the chain.

**What does NOT apply** (stated so nobody builds on it):
- **EDF optimality and admission tests.** The jobs are non-preemptive, have
  precedence (chase before catch-up before hand-back), hold exclusive
  resources, and run third-party code with unbounded execution times. There
  is no schedulability guarantee to be had. The plan uses measured budgets
  and the overload order instead.
- **More threads would not have fixed most of the 27 tickets.** Their causes
  were ownership (who renders, when a hand-over happens), not capacity.
- **A pool still needs per-resource serialisation.** A processor's blocks must
  run on one thread at a time, in material order. That makes a pool a
  partitioned scheduler, which is what the two workers already are (one per
  kind of job).
- **The DAG view is weak today.** Live trees are small (a few tracks and
  folders), so graph-level parallelism has little to win; the plan does not
  restructure around it.

**Where the vocabulary enters the milestones.**
- **M1**: each owner-table entry records the owner's criticality class. The
  shadow check adds: "no pump call takes a slot mutex on a processor not
  owned by Pump". The seam does NOT trust the pump to tag its own calls
  (that would be circular): M0's observer log records (processor, calling
  role, method) for every locking method, and the test JOINS that log
  against the owner table per block. M1 widens the observer from the
  advancing calls to the non-advancing locking methods too (`isGenerator`,
  `channelCount`, `forgetContinuity`). `decideJoin`'s calls today
  (`twlivepump.cc:2051, 2098, 2136, 2150, 2169`) are on Pump-owned
  processors, which is consistent with O8.
- **M2**: O2 is stated as the protocol: ownership is the lock, and
  `mayRender()` is the only way the pump learns it.
- **M3**: a handed-in member's response-time bound is at most one remaining
  non-preemptible step of the running member, plus its own chase, catch-up
  and margin. The gate measures the first term; the joined-vs-queued fixture
  of §3.5 isolates it. **The pick rule is defined here, once**: among members
  whose resources are free, `workerStep()` takes the class first by O10
  (Departing, then Re-chased, then Arriving: the class that sheds last is
  served first); within a class, ROUND-ROBIN among the class's ready members, one step each in turn (no starvation, no target arithmetic, deterministic). "Resources free" READS ownership (§3.1) and the claim holds
  (seek/wrap, take-over); it never try-locks a slot mutex.
- **M7**: `twLiveJob` carries, per member, a release position, a deadline
  (O9's, per direction, kept for O9's accounting only, never for picking), the resources it holds, and its direction, as
  explicit fields. It keeps M3's pick rule unchanged; M7 adds no rule of its
  own. It also owns the counter M9's entry needs: per member, the frames it
  was READY (released, resources free) while the worker ran a step of a
  member with DISJOINT resources count as a capacity miss; every other
  late frame is a resource miss. Two worker threads stay (A7).
- **M9**: a worker pool, only if a real-clock measurement shows capacity
  misses on M7's counter (§8).

### 3.7 Addendum (QBX-538): the seek run

*(Added 2027-01-01. The author's decision on QBX-538: the seek target
travels with the seek's request, the pump pre-renders a run at the target,
and the RT adopts that run when it jumps. Every live track is gapless at a
short seek back, with or without a tail.)*

**What was wrong.** The pump saw a seek only through the clock. The RT
adopts a seek inside its pull, plays that callback's live lane at the OLD
position (`blockStart` is read before the pull), and stamps the clock at
the target plus one callback. So a seek back by d <= one block never reads
as a move back, and d < the lead plus a block fails the distance test
(`nextPos_ > nf + lead + block`). Nothing is repositioned, and every live
track is silent for exactly d frames while the clock catches up with the
queued entries (measured 512 and 1536 frames, with or without a tail;
`live_handback_short_seek_back`). Comparing each clock reading with the
last one cannot see d <= one block and still loses the first block at the
target, so the fix cannot live in the pump alone.

**The ticket.** `twSpeaker::requestSeek(T)` numbers every seek (a ticket,
monotone, never 0) and hands it to the engine with the target
(`AudioEngine::requestSeek(T, ticket)`). When the RT adopts the seek at the
top of `pullBlock()`, it records the ticket. `SApplication::
setGlobalLocatorPos()` passes (T, ticket) to `SLiveMonitor::seeked()`, which
asks the pump `requestSeekTo(T, ticket)` instead of a plain
`requestReposition()` while playing.

**The seek run (pump).** The wake that sees a new ticket is a seek at T,
whatever the clock reads: a reposition at T, not keeping the queue
(`decideTail()` restarts a tail in flight at T on the pump, inv. 34 (a)).
The run it starts is a SEEK RUN: `twLiveMixRing::beginSeekRun(run,
ticket)` stamps the new entries with the new run but leaves the consumer's
current run as it is, so the old run's queue keeps playing until the RT
jumps. Until the RT has adopted the ticket, the pump paces on a VIRTUAL
CLOCK at T (every reading of the clock the pump makes answers T): it covers
[T, T + lead) and idles, and the real clock, still on the old timeline, is
not read as lateness or as a move. A reposition that must drop what is
queued while the seek run is armed (an arm's plan) starts another seek run
for the same ticket. The seek run is ARMED at the top of that wake, before
anything is rendered: the wake's own work (a tail restart at T, a heavy
chase) can outlast a callback, and a run armed only after it would miss the
jump (measured: 2 of 4 seeks in `live_handback_seek_restart` when it was
armed in `applyReposition()`, each costing a second restart). A tail
restarted at a seek run's target renders three blocks past T, the frontier
a restart at the real clock (T plus one callback) reaches, and further if
the RT has adopted meanwhile (by the real clock, not the target).

**The adoption (RT).** After the callback in which the engine adopted the
ticket - after its live mix, which played the old run at the old position,
and after the clock stamp - twSpeaker calls `twLiveMixRing::adoptSeek(ticket)`.
If the armed seek run carries that ticket, the ring's current run becomes
the seek run (the claim word moves with it, as `setRunCounting()` moves it),
so from the next callback the old run's entries are abandoned and the seek
run plays from T. An armed run's entry the RT reaches before the adoption
(the old queue ran dry first) is HELD: silence, the entry kept. The pump
sees the adoption at its next wake, settles the old run's unplayed frames
(QBX-530's count) and reads the real clock again, which now reads T plus one
callback: the queue covers it.

**Not ready in time.** Each case is a pump-class miss (O9, O10), counted,
and never a second renderer:
1. The RT adopts the ticket before the pump's wake has seen the request
   (the pump descheduled): no seek run is armed. The pump, seeing its new
   ticket already adopted, repositions at the REAL clock (an ordinary run),
   whatever the distance (`seekRunsLate`). The RT meanwhile plays what the
   old run still has for its new position: silence or a drop until the new
   run lands.
2. The seek run is armed, but its first entries are not committed when the
   RT adopts (a heavy chase at T, rendered after the arm): the RT starves until they land; entries
   for positions it has passed are dropped, and the pump's usual catch-up
   or fell-behind rule follows from the real clock.
3. The old queue runs dry before the adoption (the pre-render outlasts the
   old queue's lead): the RT holds the seek run's entries, silent, until it
   jumps (counted as starved).
4. The RT never adopts the ticket (a seek that never reached the engine):
   after `kSeekAdoptMaxMs` (200) the pump drops the seek run and repositions
   at the real clock (`seekRunsAbandoned`).
5. A second seek before the first is adopted arms a new seek run for the
   newer ticket; the first run's entries are dropped. If the RT adopts the
   first ticket on the way, nothing switches until it adopts the second.

**Limits.** QBX-530's input replay is a restart's: at a seek run the old
run's unplayed frames are counted, not served again (the live input continues
from where the pump's pre-render took it). *(QBX-545.)* The same holds for
every ticketed seek's reposition at the REAL clock - case 1 (the RT jumped
first) and case 4 (the seek run given up): what it drops is counted in
`seekRunUnplayed` and never served again, and a replay still owed from an
earlier restart is dropped with it. Unannounced jumps (a loop wrap,
a re-root's seek with no ticket) keep the clock rules as before (a wrap
seen coming is inv. 34 (d)).

*(QBX-543, 2027-01-01; the author's decision "accept, gate the rest".)*
**A wrap takes no seek ticket.** The engine wraps inside its pull and posts
none, and `SLiveMonitor::seeked()` is not called: the pump sees the wrap by
the clock moving back, and restarts a tail in flight on the pump there (a
tail already claimed is asked back ahead of the wrap, inv. 34 (d)). With a
cheap chase that is gapless for every live track, with a tail in flight
and after a take-back (`live_handback_wrap_staying` (R), (D), (B), 3 of 3
runs on main 12954a29). **A wrap whose chase outlasts the pump's slack is
case 2 above**, an accepted pump-class miss like a seek's: the pump cannot
render the old timeline further ahead than its lead (the live input
arrives in real time), so a chase longer than about a block cannot be
hidden by arming a run at the loop start early. Measured with
`inject-slow-chase` 60 ms at the wrap: every live track silent 2048 - 3072
frames from the wrap, with no tail (2048, 2048, 3072) as with one (3072,
3072, 2048; taken back 3072 x 3). The sweep's `departing.*.wrap` and
`takenback.steady.wrap` cells show that miss with their heavy departing
member (the restart's 4 s pre-roll at 20x: about 9 pulls in front of the
old run's queued entries, pump class): a sweep-model limit (§7), not a
seek the pump failed to make. The sweep's `seek` and `wrap` events still make
the jump before the request and call `requestReposition()` without a ticket,
so they gate those fallback paths; the `seekback` event models the product's
order with a ticket.

**Gates.** `live_handback_short_seek_back` (R, S, T, U gapless, both
tracks); the sweep's `seekback` cells (pump, departing) pinned, with the
frames the RT sat silent in front of queued future entries counted in P2;
sabotage: the handshake disabled fails both. Recorded in playback inv. 34
(5) as amended (no new invariant number).

*(QBX-544, 2027-01-01.)* **Cases 3 - 5 and the replay, forced.**
`playback_test`'s QBX-544 block (`playback_test --qbx544` alone) steps the
pump, the ring and the RT's stream pull as L1a T2s does, with a stream
input whose frames are a function of position, and forces each case:
(3) the RT plays on the old timeline three blocks past the old queue's
end: held (3 pulls), silent for exactly those 3072 frames, counted
starved, then gapless from T with the seek run's entries kept; (4) the RT
never adopts: no wake before `kSeekAdoptMaxMs` gives up, the first wake
after it does (`seekRunsAbandoned` 1), gapless at the real clock from that
callback, the seek run's material never played; (5) a second seek first,
the first ticket adopted on the way: nothing switches (the old run current,
the second run still armed) until the second is adopted, then gapless from
its target; (5b) the second adopted alone, likewise; (R) QBX-530 across a
seek run: the old run's unplayed frames (1024, one block of the lead) are
counted exactly in `seekRunUnplayed` and not served again (no restart
replay, the input never rewound). Sabotage, one arm each: the hold
removed from `mixStream()` fails (3) (and (5), (5b), whose RT also meets
the armed run first); the 200 ms give-up removed fails (4); `adoptSeek()`
adopting any ticket fails (5); the count dropped at the settle fails (R)'s
count; a replay at the adoption fails (R)'s "not served again". Measured,
not stated above and so not gated: at case 4's give-up the reposition is a
plain restart, so QBX-530 serves the dropped seek run's input again
(2048 frames, one rewind) - a defect, fixed by QBX-545 below; and in case
5 the first seek run's dropped entries are counted in `seekRunUnplayed` at
the second's adoption (2048).

*(QBX-545, 2027-01-01; the author's decision: a replay across a seek is a
defect.)* **A seek gives no input back.** The reposition a ticketed seek
makes at the real clock - case 1, the RT jumped before the pump's wake saw
the request, and case 4, the seek run given up after `kSeekAdoptMaxMs` - was
a plain restart (`setRunCounting()`), so QBX-530 served the input of the
entries it dropped again: the old queue's at case 1, the abandoned seek
run's own (pulled for the target) at case 4. It now takes the seek's
rule, as the adoption does: the wake that makes the seek's reposition
(`seekRepositionOwed_`) marks it a seek, and `applyReposition()` counts
what the run change drops in `seekRunUnplayed` and owes no replay; a
replay still owed from an earlier restart is dropped too. Only a restart
that is not a seek (an arm's or a re-derive's plan, a transport edge, a
fall-behind, the clock moving back - a wrap, an unticketed seek) keeps
QBX-530's replay. Gates: `playback_test --qbx544` (4) now also checks
`restartUnplayedFrames` unchanged, no restart replay and no rewind, and the
seek run's 2048 frames counted in `seekRunUnplayed` exactly; (L), new, the
RT jumps before the pump's wake (no seek run): `seekRunsLate` 1, no replay,
no rewind, the old queue's 1024 counted exactly; `live_seek_no_replay` at
product level (the `inject-seek-late` seam deschedules the pump for 30 ms at
the seek's ticket: `seekLate=1`, `seekUnplayed` > 0, `sinceSeekReplays=0
sinceSeekRestartUnplayed=0`, `inShort=0`, `inMargin=1`; then an adopted
seek, the same). Measured with the fix disabled: (4) 2048 and a rewind,
(L) 1024 and a rewind, the qxa `sinceSeekRestartUnplayed=1024` and the
bridge rewound once; each fails on its own. **A seek while STOPPED keeps
the replay (the author's decision, 2027-01-01).** `SLiveMonitor::seeked()` asks a plain `requestReposition()`
then, QBX-530's stopped restart, and the input is served again (measured:
4096, then 3072 frames, at two stopped seeks). Marking it a seek (tried)
brings QBX-530's defect back - `inShort` 3 then 7 (empty input pulls, a
silent monitored block) and `inMargin=0`. While stopped the input has no
timeline position and the frames served again were never played, so
nothing is heard twice; the replay stays.

### 3.8 Addendum (QBX-515): per-member tails

*(Added 2027-01-02. The author's decision on QBX-515 (D6): shape (b), a
hand-back per departing member set, several in flight at once, with a Fable
review before any code. Revised after review 1 (NOT GREEN, 066e7f3e) and
review 2 (NOT GREEN, narrowly, f8e024d3); review 3 (364c4a9d) is GREEN
with text fixes. The changes are listed in §3.8.12. The rule for this addendum: it EXTENDS the
plan's model - the Departing `twLiveJobMember`, one record with one writer
(O3/O4), the Tail role in the owner table (O1/O2), M3's hand-in, §3.7's
seek run - and adds no local mechanism beside it. The new invariant is
playback inv. 47.)*

**What is wrong (measured on main 3bfa6d54).** A disarm while another
hand-back is in flight does not start a second hand-back next to the
first. `SLiveMonitor::reconcile` first FORCE-FINISHES the first one
(`disarmTimer_` active -> `finishDisarm()`, slivemonitor.cpp ~1764, "two
overlapping tails would race over setLiveOwned"). That claims or cancels
its tail in `completePreRender_()`, publishes the plan without it, and only
then starts the second. The track that breaks is the FIRST departing member:
its ring copy stops at the first entry of the plan without the tail, with no
fade, and its re-summed page fades in whenever it lands.
`live_handback_second_disarm` (Keys E4 left, Pad A3 right, both armed; Keys
disarmed at 3.0 s; 3 of 3 runs):
- (S), Pad disarmed 200 ms into Keys' paced pre-render: Keys drops from
  0.050 to 0 in one sample, then the page fades back in phase. Step 0.057,
  envelope dip 0.147 against 0.1575, no silent run.
- (T), Pad disarmed 20 ms after an unpaced disarm (Keys claimed, its
  hand-back waiting for its page): a 1025-frame hole and a hard onset (step
  0.15) in 2 of 3 runs; cut and faded in, step 0.15, in 1 of 3.
- (R), one disarm, and the SECOND departing member in every case are clean:
  no run over 8 frames, residual 1e-4.

The sweep models the same order (`Rig::applyEvent(kDisarm)` calls
`finishDisarm()` first) and puts the step on the same member:
`departing.*.disarm` has heavy (the first departing member) with steps 1-2
and about 7169 absent frames, and lat (the second) with none. The fixture
is faithful; only the length of the absence is the model's
(`kRefreezeLag`). An ARRIVAL while a tail is in flight takes the same forced
finish (`departing.*.arm`, `released.steady.arm`). That is **QBX-547**, a
separate ticket that lands before M-T3 (the author's decision, §3.8.10).

**Why one hand-back is structural.**
- The monitor keeps one hand-back, all in scalars: `tailStage_`, `tail_`,
  `tailLeaving_`, `tailLeavingTop_`, `disarmEpoch_`, `tailClosure_`,
  `tailStartedMs_`, `disarmStartedMs_`, `tailPlanLive_`,
  `tailReleasedAtStart_`, `seekHoldMs_` and `armEpochOf_`'s entries.
- The plan has one tail (`tailTracks`, `tail`, `tailMask`, `tailParent`),
  one flux layer with one tag, and one `flipEpochPrime`.
- The RT holds one hand-back, spread over four mechanisms:
  - one disarm cut (twlivering.h: "a later cut replaces an earlier one");
  - four retake slots shared by every arm window and take-back
    (`setRetake()` evicts the oldest);
  - ONE engine seam epoch (`setLiveSeam(disarmCutEpoch(), ...,
    newestRetake())`, twspeaker.cc ~1350);
  - inv. 32's span edges on that one cut with tag 0
    (`mixStreamSpans()`, twlivering.cc ~473), writing the one fade state
    (`twSpeaker::liveFade_`).
- The pump has one `tailLive_` and 24 per-tail scalars
  (twlivepump.h ~745-787). `adoptJoin()` lets ONE tail take parts of ONE
  member (`tailClaimer`, `rechaseOwner == 1` meaning "the tail").
- The tail worker's job is a FIXED single-member instance
  (`twLiveJob(fixed_)`; `handIn()` refuses). Posting a new job cancels the
  running one (twlivetail.h `post()`).
- The second member cannot join the running tail's RECORD: the worker has
  written past the pump's next block, and its frames there would overwrite
  published ones (O4, inv. 45). Its prime and page differ too.

So a **hand-back** becomes one thing at every layer: the Departing member
on the worker, one entry in the plan, one RT record in the ring, and one
entry in the monitor.

#### 3.8.1 The hand-back (vocabulary)

A hand-back H is one disarm's departing top-level member set. It carries:
- **Key**: a PROBED, collision-free key. The monitor starts from
  `fluxTagOf(topLeaving(H))` (`SLivePlanBuilder::fluxTagOf`, an additive
  hash of the track pointers, sliveplanbuilder.cpp ~417-427: unique only
  probabilistically). It steps the value (+1, skipping 0) until it differs
  from every LIVE record's key and from the current plan's arm flux tag,
  and passes it explicitly (`Params::tails[].key`), so the pump's layer,
  the record and the monitor all use the one value. No hand-back ends on a
  collision. Without one the key IS `fluxTagOf`, so M-T1/M-T2 stay
  bit-identical. The record also keeps the unprobed `baseTag` for the one
  reading that matches a set by identity: an arm layer of a re-armed member
  (§3.8.4).
- **Tracks**: the tail tracks, their mask (the tracks and everything below)
  and their parent, the one track that sums them. Masks of concurrent
  hand-backs are disjoint: a track leaves the live set once.
- **Tail**: its own `twLiveTail`, a Departing member of the tail worker's
  job (§3.8.5). A hand-back without one is §3.8.3's pump-rendered kind.
- **Stage**: PreRender -> Handback -> finished, per H.
- **RT record** (§3.8.4): its prime `E(H)` (0 until its claim), its cut
  generation, its arm window, its take-back windows and its fade state.

Page holds are NOT per hand-back. They belong to a flip (an arm's or a
claim's), carry no tag, are never cleared by the monitor and age out
(kPageHoldMaxFrames), exactly as today.

At most `kMaxHandBacks` = 4 hand-backs are in flight. A fifth overlapping
disarm **ends the oldest with a COMMANDED END**, O10's run-out fade made on
purpose (§3.8.2 gives the order): the pump plays one more block of that
layer from the tail's buffer, fading it out over `fadeFrames`. Only then are
the members handed back, and the page fades in when it lands. So the oldest
member dips, or is silent until its page, but NEVER steps. This is the
author's decision (2027-01-02, "never a hard cut"), and it is inv. 47's
stated limit, not a §7 entry.

Today's run-out fade cannot do this. It fires only when the pump finds the
buffer exhausted (`tailBlockAt(..., runOut=true)`, twlivepump.cc ~1450 and
~2389-2393). A plan that simply DROPS a tail gets cancel plus the adoption
wait, with no fade (~703-716): the ring copy would end hard at the first
entry without its layer, which is D6 again. So the commanded end is a new
pump step, not the backstop.

#### 3.8.2 The monitor

- The scalars above become `std::vector<HandBack> handBacks_` (at most
  `kMaxHandBacks`), each with: stage, tail, leaving closure, top set, key,
  `E(H)`, closure flag, `tailPlanLive`, the timers, the seek-hold time, its
  arm window, and its released-render account (below). `departing_` (the
  closure the tail plan is built from) is `current_` plus every in-flight
  H's leaving members. `disarmTimer_` stays one timer, polling them all.
- **The forced finish at a second disarm goes away.** In reconcile's disarm
  half, a `leaving` set while hand-backs are in flight starts a NEW
  hand-back beside them, under today's `preRender` conditions (playing,
  pump running, top-level leaving, nothing arriving). Otherwise it is the
  at-once path (§3.8.3), and the in-flight ones are left alone. A
  `kMaxHandBacks`+1-th first COMMANDS the oldest to end (counted
  `tailCapEnds`).
- **The commanded end, in this order:**
  1. The monitor marks H `ending` and republishes. The plan's tail entry
     carries `ending = true`; the monitor waits for nothing here. The new
     hand-back (the fifth) starts in the same publish. The ending one stays
     LIVE until it finishes, so at most `kMaxHandBacks` + 1 hand-backs are
     live, one of them ending, and the record table (eight slots, §3.8.4)
     always has three non-live slots. A further disarm while one is still
     ending is HELD: its hand-back starts at the first poll after the ending
     one finishes, counted `tailCapDeferrals`. The track stays live,
     rendered by the pump, until then, so it is gapless and only its
     disarm is late. That needs six disarms inside one page wait.
  2. The pump, at the first block of that plan, plays H's layer ONE more
     block from the tail's buffer with `fadeFrames` of fade-out (the
     run-out fade's shape, counted as `tailCapEnds`, not as a run-out), cancels the tail,
     and then writes no layer of H. If the buffer does not hold that block,
     it counts `starved` (NC-22.2's one hard edge, reachable only at a tail's
     first block). It records the position it ended at (`endedAt()`,
     release-stored).
  3. The monitor's poll sees `endedAt()` and only then runs
     `completePreRender_(H)` (the members released, H's record and page
     hold written before its bump), and later `finishDisarm(H)` on H's own
     evidence, as for any H. An H already in the HANDBACK stage (claimed:
     members released, record and hold written) skips
     `completePreRender_`; its commanded end only stops its layer, and it
     finishes on its page as before.
  
  A plan that drops a tail WITHOUT `ending` keeps today's backstop (cancel
  plus the counted adoption wait): the monitor never publishes one for a
  live H.
- **Which forced finishes share the commanded end.**
  - **The cap: yes.** It is the one mechanism the commanded end was built
    for.
  - **An arrival: by QBX-547.** QBX-547 moves every hand-back the
    arrival does not re-arm onto the commanded end. A re-armed member's
    processors must come back from its tail synchronously, before the arm
    re-owns them; QBX-547 designs that case. QBX-547 lands after M-T2 (which
    builds the pump's commanded end) and before M-T3, on the one hand-back
    main has then. M-T3 extends its rule to several hand-backs. Until
    QBX-547, an arrival keeps today's synchronous forced finish.
  - **A transport stop and the four device sites: no, by design.** They
    END THE LANE or stop the output, so every live track ends with it, not
    just a departing one. The sites (slivemonitor.cpp, verified):
    - `reconcileOutputDevice_` (~2162) re-opens the output;
    - `reconcileInputChannels_` (~2210) runs only while STOPPED
      (`held` returns) and closes the lane to re-open the input;
    - `suspendForRender` (~2652) suspends every live lane for an offline
      render;
    - `projectAboutToChange` (~2704) tears the lane down.
- **`finishDisarm(H)`** finishes ONE hand-back:
  - it folds H's statistics;
  - it drops H's arm-window entries of `armEpochOf_`;
  - it releases `gone(H)` = H's leaving members not in `current_` and in
    no other in-flight H. Today's `gone` is "departing_ minus current_",
    which under overlap would release the OTHER hand-back's members, still
    rendered by their tail: two renderers (sabotage arm (h));
  - it republishes the tail plan for the Hs that remain, or the plan
    without a tail when none remain (kept reposition, QBX-443).
  - It does NOT clear H's cut. Today's cut is never cleared; a forced finish
    claims and finishes in one call, and entries up to a lead deep still
    need it. H's RT record ages out instead (§3.8.4).
  - `current_.empty()` closes the lane only once no H remains.
- **`checkDisarmTail_()` iterates**, today's steps per H on its own tail:
  - PreRender: the hold expiries, the claim -> `completePreRender_(H)`, the
    4 s timeout.
  - Handback: a take-back ask -> `takeBackTail_(H)`. The evidence is
    `servedRootEpoch() >= E(H)`, or under a Closure
    `closureHandbackPagesReady_(H)` (H's roots only).
  - Finished Hs are removed in creation order, followed by one republish.
- **`completePreRender_(H)`** releases H's members only. It writes H's RT
  record (cut generation and `E(H)`) and a page hold, both before H's bump,
  then republishes with every H. The other Hs are untouched.
- **Stage (T), the measured hole, by construction.** At Pad's disarm,
  Keys' H1 is in Handback (released to the freeze side, `E(H1)` known, its
  record and hold published), and H2 is created in PreRender. The next
  plan carries H1's tail as a kept one (its buffer plays on, nobody renders
  it, as after any claim) and H2's as a new one. H1 ends on its own evidence
  whatever H2 does. Nothing of H1 is cut at H2's disarm, in either stage.
- **Seeks and wraps (invs. 31, 34).** `aboutToSeek()` and `seeked()` apply
  today's per-stage rule to every H:
  - a PreRender H is held and restarted by the pump;
  - a Handback H is taken back (`takeBackTail_(H)`: its members re-owned,
    a take-back window `[E(H), T2)` appended to H's RT record, its own bump).
  - Each take-back is its own bump and its own window in its own record, so
    the order of the take-backs does not matter.
  - The branch that cancels and finishes a tail at a seek it cannot restart
    ends only the Hs in that state.
- **The other forced finishes**, each counted per cause. A stop and the
  four sites above finish ALL hand-backs, synchronously and unchanged. An
  arrival's RE-ARMED hand-back ends by QBX-547's rule.
- **The 4 s bound** (`kDisarmTailMaxMs`, slivemonitor.h ~127) runs per H
  from its start. A PENDING H that was never handed in when it expires (a
  hand-in refused for that long, NC-47.4's chain) is cancelled and handed
  back at once, counted `tailTimeouts`. Its members were unrendered since
  the disarm (the pump carried their lines, the worker never had them),
  so that silence is the first block's `starved`, counted, and their page
  brings them back. No layer of it was ever played, so nothing steps.
- **One renderer, evidenced per hand-back.** Today `tailReleasedRenders`
  is a process-wide delta of `liveReleasedRenders()` over one window
  (MON ~1810, ~2447). Under overlap it counts the other H's legitimate
  freeze renders, so it becomes a per-processor count (the slot's own
  counter beside the global one, twpluginslotproc.cc ~2122). H sums its own
  members' processors from its claim to its end into its account, and each
  H's account must be 0.

#### 3.8.3 The plan

- `tailTracks`/`tail`/`tailMask`/`tailParent` become
  `std::vector<twLivePlan::Tail> tails`, one per in-flight H, each
  `{tracks, tail, mask, parent, key}`. `finalize()` derives each mask and
  parent as today, and drops a tail whose tracks do not share a parent
  (today's rule, per tail). An overlap of two masks is a build error: it is
  refused and logged, and the later tail is dropped.
- `isTailMember(i)` becomes "in any tail's mask", and `tailOf(i)` names
  which. `tools/check_live_ownership.py` pins `isTailMember` at 20
  reads: the M-T2 commit that adds `tailOf()` re-pins both counts with the
  reason. The owner table (inv. 38): a masked track's owner is the Tail
  role with its tail's job id, so one `mayRender` covers all tails (O2).
  The pump's `carries_()` exception and `skipMasked` (twlivepump.cc ~745)
  become per tail: a tail not yet running has its members' lines carried,
  a running one does not.
- **A hand-back without a tail** (the pump renders it), in two cases:
  - the at-once path (MON ~1903): a disarm in a pass that also arrives
    something, or without a running pump, while playing;
  - a tail that could not be built, because the departing members do not
    share one sum (MON ~1838-1842: `completePreRender_` at once, then
    `publishWithTail_()` with `TailMode::None`, ~2414).
  
  Both publish today's `flux` with the plan-wide `flipEpochPrime` (MON
  ~1903): the pump renders the departing members as the flux, on processors
  it no longer owns exclusively (QBX-437's D2). Such an H is an entry of
  `tails` with `tail == nullptr` and `pumpRendered = true`: it is not
  masked, the pump renders its tracks and writes their sum as H's layer,
  and its RT record carries its prime. So it sits beside in-flight tails as
  one more layer with its own gate. A disarm while stopped, or of a member
  that is not top-level, has nothing to gate (prime 0) and needs no record,
  as today.
- `SLivePlanBuilder::Params::tail` (one flux list) becomes
  `tails: vector<{flux list, key (probed, §3.8.1), TailMode, pumpRendered,
  ending}>`. `flux` and
  `flipEpoch` stay the ARM flip's. A pump-rendered H moves off the
  plan-wide `flipEpochPrime` onto its own record in M-T3. Until then the
  one H is the one prime, as today.
- The buffer is still made on the main thread, per NEW tail only. Memory:
  about 1.5 MB per concurrent stereo hand-back, at most 4.

#### 3.8.4 The RT: one record per hand-back, one predicate (B1)

**The record.** The ring keeps `kHandBackRecords` = 8 (2 x
`kMaxHandBacks`) HAND-BACK RECORDS, each written by the monitor under a
serial (the page-hold records' torn-free protocol):

    key        H's probed key (§3.8.1); baseTag, the unprobed fluxTagOf
    prime      E(H), 0 while H pre-renders
    cutGen     the plan generation of H's claim + 1: an entry older than it
               is a disarm entry of H (today's setDisarmCut beforeGen)
    armFrom, armTo   H's arm window (today a retake record, [1, A))
    windows[4] H's take-back windows [from, to), oldest evicted
    live       H in flight (set at its start, cleared at its finish)

- **Slot reuse: never a live slot.** A record is never cleared when its
  hand-back finishes: `live` drops, and the record stays readable. A new
  hand-back takes the OLDEST NON-LIVE slot, never a live one. With at most
  `kMaxHandBacks` + 1 live, one of them ending (§3.8.2), there are
  always at least three non-live slots, so a finished record survives at
  least three later hand-back starts: today's single cut's "by then every
  entry it covered has long been consumed", with three hand-backs of margin
  instead of none. Gated by RECORD-REUSE. For a key seen in more than one
  record (a track disarmed again), the NEWEST record wins.
- **What is read from a non-live record.** Its `prime` and `cutGen` are
  read by EVERY reader (the gate, the cut, the span edges, the engine
  seam) until its slot is reused. Today the cut outlives its hand-back
  (`disarmCutEpoch()` is never cleared and feeds `setLiveSeam()`,
  twspeaker.cc ~1353-1361), and a forced finish claims and finishes in one
  call, so its page lands when the record is already not live.
  Its arm window and take-back windows are read from LIVE records only:
  today `clearRetakes()` runs at the finish (slivemonitor.cpp ~2457).
- **A torn read** (a record rewritten while the speaker snapshots it:
  cut, prime and windows share one serial, and readers skip a torn
  record, twlivering.cc ~600-613): the speaker KEEPS ITS PREVIOUS
  SNAPSHOT of that slot for the callback. Skipping a live record for one
  callback would un-gate its layer for a block, a doubling. The monitor
  writes a record at most at a start, a claim, a take-back or a finish,
  so the previous snapshot is at most one transition old, and that
  transition's bump follows the write (the cut-before-bump order).
- **Sizing.** Arm windows no longer take retake slots: each record has
  its own. A fifth take-back of the SAME H before its page lands evicts
  its oldest window and is counted (`retakeEvictions`). That needs four
  seeks inside one re-freeze, so it is accepted with its count
  [NC-47.3].

**The predicate** `held(e, R)` - "a root page of epoch `e` holds R's
members" - generalises today's `departingHeld()` (twlivering.cc ~67) to
one record:

    held = ( R.armTo != 0 && e >= R.armFrom && e < R.armTo )
        || ( R.prime != 0 && e >= R.prime && !takenBackAt( e, R ) )
        || inAnyWindow( e, R.windows )

Here `takenBackAt` is today's rule (a window starting at the prime, with
`e` past its end). EVERY reader asks it, per record:
- **The gate.** A layer tagged R is refused iff `held(rootEpoch, R)`. An
  entry with `planGen < R.cutGen` and no layer of R's key carries R's
  members inside `data`: see "the cut" below.
- **The cut**, for an entry with `planGen < R.cutGen` and no layer of R's
  key: in M-T1, today's rule - the entry is gated WHOLE (the
  `split = false` of twlivering.cc ~373). In M-T3, REST-GATING: the entry's
  rest (`data - Σ layers`) is gated by R, while the other layers keep their
  own verdicts. Whole-gating would cut another hand-back's layer, D6 one
  level down. It is a behaviour change, so it is M-T3's, with sabotage arm
  (d). The cut stays: the page hold is soft (audio_engine.cc ~674-690 adopts
  a fresh page when nothing older covers the position), a cheap tail is
  claimed about 10 ms after its disarm while pre-tail entries are still
  queued, and there is no per-layer page hold to replace it (review Q2,
  adopted).
- **Inv. 32's span edges.** `mixStreamSpans()` judges a span boundary per
  record (EVERY readable record, with a layer in play or not, as today's
  persisting cut fires for any boundary): a hard edge for R where
  `held(was, R) != held(now, R)`, set on R's fade state. Today's single
  `departingHeld(..., cut, 0, wg)` (twlivering.cc ~473-502), over every
  window of every tag, is this rule with one record, and its one fade state
  is R's.
- **Both engine seams.** The speaker snapshots the records into a fixed
  array each callback (no allocation) and passes it to
  `AudioEngine::setLiveSeams()`. A page switch is a hand-back seam (the
  page fades in from the page in hand) iff for some READABLE record R
  (live, or non-live and not reused: its prime, as above)
  `held(inHand, R) != held(page, R)`. That covers today's disarm seam
  (`crosses(cut)`) and retake seam (inHand inside a window, the page past
  it) for every R at once.
- **The fade state per record.** `twSpeaker::liveFade_` (RT-only
  `twLiveMixState`) gains a parallel array of per-record fade states
  (index = record slot). A layer's fade-out follows its own verdict
  (QBX-437). `restartFadeIn()` at the ARM seam stays on the arm flip's
  state.
- **The layers.** `twLiveRingEntry` carries up to `kFluxLayers` = 5 layers
  `{key, data}`: the arm flip's plus one per tail or pump-rendered H (gated
  by its record). The ARM layer is gated by `flipEpoch`, and, when its tag
  equals a readable record's `baseTag` (a re-armed departing set), ALSO by
  that record's `held()`. That is today's rule: an entry whose flux tag
  matches a retake tag is window-gated (twlivering.cc ~31-40). `data` stays the full
  sum. The storage comes from `reset()` at `cap_ * kFluxLayers * channels *
  frames` (`cap_ = depth * kCapacityFactor`, twlivering.cc ~543), with no
  RT allocation (inv. 15).
- **The sweep's engine model** (`Sim::frozen()`, live_sweep.cc ~455-477:
  one cut, one window) calls the same `twlive::held()` over the model
  monitor's records. It is the production predicate, not a copy.
- **Under a Closure** the RT plays the ring alone: no layers, gates, cuts
  or seams (QBX-528's rule). Each tail is summed at the master node by the
  pump, and each H ends on its own roots' pages.

**Bit-identity in M-T1 (B3).** With one live record and at most one
layer, every reader above must give today's answer. Reading by reading:
- **The cut without a matching layer: DIFFERS.** Rest-gating versus
  today's whole-gating. M-T1 keeps today's under the switch below.
- **The engine's retake seam: DIFFERS.** Today it reads the NEWEST window
  only (`newestRetake()`), while the general predicate also fires on an
  older window, e.g. a switch out of the arm window after a take-back.
  M-T1 keeps today's under the switch.
- **Windows after a finish: identical.** Windows are read from live records
  only, which is today's `clearRetakes()` at the finish.
- **Primes and cuts after a finish: identical.** They are read from
  non-live records too, which is today's never-cleared cut. With one
  hand-back at a time, the newest record is today's one cut.
- **Span edges: identical.** Every readable record, with or without a
  layer: today's persisting cut with tag 0 over every window.
- **Arm-flux entries: identical.** The arm layer keeps its window gating by
  tag match (`baseTag` is today's `fluxTagOf`).
- **Keys: identical.** Without a collision the probed key is `fluxTagOf`.

The two readings that differ sit behind one named compatibility switch
(`kSingleHandBackCompat`, removed in M-T3, with arms (d) and (n)).

The fade state keeps today's single `twLiveMixState` with its `fluxScope`
hand-off (QBX-455) for slot 0 when an entry has one layer or none. The
per-record states engage only with two or more layers. That cannot happen
in M-T1 or M-T2, where the monitor makes one hand-back. The proof is M2's
method (§8: "Bit-identity was checked site by site"), adapted to a
consumer that mutates. The old `mixStream()` pops entries and claims
heads (twlivering.cc ~362-364), so it cannot run on the same ring beside
the new one. The test build therefore keeps a SHADOW RING:
- the producer commits every entry to both;
- every monitor CONTROL write is mirrored too: each record write (today's
  `setDisarmCut`, `setRetake`, `clearRetakes`), each page hold and the
  run changes go to both rings in the same order, so each consumer judges
  its entries against the same control state;
- the old consumer (today's `mixStream()`/`mixStreamSpans()`/
  `departingHeld()`, with its own reader and fade state) claims the shadow
  ring's heads;
- the new one claims the real ring's;
- after every callback, the two outputs are compared sample by sample, and
  so are the per-entry verdicts and hard edges;
- the engine's seam decision is compared per page switch, old test beside
  new, as a pure function of (in-hand epoch, page epoch, inputs).

The build aborts on the first difference. The sweep, `playback_test` and
every live qxa run on it with none.

#### 3.8.5 The pump and the tail worker's job

- `tailLive_` and its 24 scalars become `tails_[kMaxHandBacks]` of one
  struct, matched to the plan's `tails` by the `twLiveTail` pointer at each
  adoption. A plan that drops one runs today's backstop for it: cancel,
  then the counted adoption wait (QBX-542).
- `decideTail()` runs per tail, once per wake each (`tailDecidedWake_` per
  slot):
  - the Pending hand-off at the pump's next position;
  - the QBX-482/488 join handling (below);
  - the seek or wrap restart (inv. 31), the take-back ask (inv. 34), and
    the wrap hold and early ask (QBX-487);
  - `restartTailOnPump`, `anticipateWrap` and `renderLiveTrack`'s tail
    arguments take a tail slot.
- **Playing them.** The pump sums each tail's block at its parent and
  writes it as that H's layer. The commit rule, the wait and the run-out
  fallback (fade, cancel, `runOutFades`, `starved`) all apply per tail:
  one tail's run-out never fades another's layer.
- **A seek or wrap restarts ALL tails in flight on the pump** in the
  seek's wake (`pumpTake`/`pumpStep`/`pumpRelease` each, three blocks past
  T), after §3.7's seek run is armed (review Q3, adopted). A late come-in
  is a defect (convention 21759e5d), so no tail is left for later. The cost
  is counted per seek (`seekTailRestarts`, `seekTailRestartFrames`). The
  worst case is four 4 s pre-rolls of a heavy instrument in one wake: that
  is §3.7's case 2, an accepted pump-class miss, and it delays the staying
  tracks too.
- **The tail worker's job becomes a hand-in job.** It is no longer a
  `fixed_` single-member instance. A new tail is handed in to the running
  job through M3's slot, claimed by the worker at its next step boundary.
  A hand-in after the job is Complete reopens and re-posts it (M3 (f)). It
  is posted as a new job only when no job runs: posting over a running job
  cancels it (twlivetail.cc ~926), and that would cut every tail.
- **A refused hand-in.** `handIn()` fails while the single slot is still
  full (twlivejob.cc ~56-70): two disarms before one worker step boundary,
  which a paced step makes likely in (U). The new tail then STAYS PENDING.
  The pump carries its members' lines (the not-yet-running tail's
  exception, §3.8.3), retries the hand-in at every wake, and counts each
  refusal (`tailHandInRefusals`). A Pending tail has no blocks yet, so its
  first block falls under the commit rule's wait (the RT still has a block
  queued) and, beyond that, NC-22.2's counted `starved`. One worker step is
  about one block, inside the wait.
- **Retirement, and the retired member's lifetime.** `handed_` is
  cumulative and `handIn()` refuses at 16 (twlivejob.cc ~58). Other threads
  reach members through raw `memAt_[i]` pointers: `workerCancel()`,
  `workerActive()` and `workerProgress()` (twlivejob.cc ~95-125), called by
  `post()` and `stop()` on the pump's and the main thread (twlivetail.cc
  ~914, ~926) as well as by the worker. So a SLOT IS NEVER REUSED, and a
  member object lives until its JOB dies. What retires is the member's
  heavy state:
  - The pump marks a tail member retired at the adoption of the first plan
    without it (it plays that tail no more).
  - The worker, at its next step boundary, frees the tail's buffer (about
    1.5 MB) and releases `plan_[i]`, the plan it was handed in with (which
    holds the tail: dropped, it frees the rest of that plan's memory). It
    stops visiting the member, which renders no more anyway (Released,
    Cancelled, or Complete and claimed).
  - The small member object stays in its slot. `memberCancel()`,
    `memberReady()` and `memberProgress()` on a retired member touch no
    buffer: that is a stated requirement, held by JOB-RETIRE under ASan
    and TSan.
  
  The tail job's hand-in bound becomes `kMaxTailHandIns` = 64, so
  `handIn()` counts cumulative hand-ins against 64, not 16. A job whose
  members are all retired, with no hand-in pending, FINISHES
  (`workerFinished()`), and the next hand-back is posted as a fresh job:
  posting over a finished job cancels nothing (`post()`:
  `!job->workerFinished()`). The 65th hand-back of ONE unbroken chain of
  overlapping disarms (never a moment with none live) is refused like a
  full slot: it stays Pending until the chain breaks, counted
  [NC-47.4]. The join job (`kMaxMembers` 16, `full()`) is unchanged.
- **The pick rule** is unchanged: all members are Departing, so
  round-robin, one block each (§3.6). Their resources are disjoint, so a
  late tail frame while another tail ran is a CAPACITY miss (the tail-side
  term for M9's counter).
- **Records (invs. 44-46).** Each tail's record is a stream record with its
  own run from its own hand-off (a restart begins a new run there), and one
  writer: the worker, or the pump holding THAT tail.

**One join member whose parts depart into two tails (B2; invs. 35/36).**
Reachable on main's model:
1. X and Y are re-chased in ONE member (one republish moved both lags, or
   a combined arrival member).
2. X is disarmed: H1's tail takes X's part (`attachJoin`, `tailJoinOf`)
   and plays the member's record for it up to the member's frontier.
3. Y is disarmed while H1 is in flight.

Today's code has two ways to handle step 3, and both break H1:
- `decideTail()` skips a member that has `tailJoinOf` (twlivepump.cc ~1805)
  and falls to cancelling it (`cancelMember_(..., "a track it renders
  departs")`, ~1873-1895), which ends the record H1 plays;
- `adoptMember_()` drops Y's part as "under a tail already handed off"
  (inv. 36 (c), ~3318).

**The rule (in-model): parts are addressed (member, entry, tail).**
- `rechaseOwner[e]` and `rootOwner[r]` keep 0 (the job's) and 2 (dropped).
  "1 = the tail" becomes `TAIL(k)`, the tail slot k.
- `tailJoinOf` becomes one entry per tail slot. `tailClaimer` and
  `tailTakesMore` are per tail: a PENDING tail may take the departing parts
  of any member, including one already attached to another tail, because
  the parts are disjoint by mask.
- At H2's hand-off, `attachJoin()` runs for tail 2 with the member's
  records for Y's parts. H1 keeps X's parts and plays on. The member hands
  each part over at its frontier to the tail that holds it, and the member
  is released when none of its parts is the job's.
- **The at-once path** (a departing part with no Pending tail of its own,
  §3.8.3) no longer cancels the member. Cancelling would end the record
  another tail plays for the member's other parts, against inv. 47's second
  bullet. Instead, only THAT part is dropped from the member (the existing
  per-part drop, `join_->dropRechase()`/`dropTrack()`, as
  `twLiveTail::abandonJoin()` does, twlivetail.cc ~106-116). The other
  tails play on. The pump takes the dropped part's processors only once
  the join worker has let go of them, DEFERRED as today: the hand-off waits
  (`tailDeferrals`, twlivepump.cc ~1890-1897) while the worker is inside a
  block of that member. Then the dropped part's track starts over on the
  pump, as the pump-rendered hand-back's member, with a synchronous chase.
  That is the existing accepted exception `s7:join-cancelled` ("its tracks
  still start over on the pump with a synchronous chase"), now per part,
  and it is no new limit. A member with no other tail attached may still
  be cancelled, as today. Gated in PUMP-2T.
- **Stale TAIL(k) marks.** A part marked `TAIL(k)` whose slot k is reused
  by a NEW tail in the same adoption would read as "has" at the pointer
  compare (twlivepump.cc ~3318). So every mark of a slot whose tail changed
  is cleared BEFORE `adoptMember_()` runs for that adoption.
- §7's "one member at a time attaches to a tail" (NC-29.6) stays per tail:
  a tail still takes the parts of one member only. What is new is that one
  member may feed several tails.
- Inv. 36 (a)-(c) are restated per tail (§3.8.6). Gated by the
  `rechasedpair` cells (§3.8.7) and sabotage arm (k).

#### 3.8.6 Playback inv. 47 (new) and the amendments

> **47. EVERY HAND-BACK IS ITS OWN DEPARTING MEMBER (QBX-515, plan 61
> §3.8).**
> - A disarm while playing starts a hand-back: a Departing member of the
>   tail worker's job, an entry of the plan's `tails`, and one RT record
>   (key, prime, cut generation, arm window, take-back windows).
> - A hand-back in flight is never finished, cut or faded because another
>   one starts, advances or ends.
> - Up to `kMaxHandBacks` run side by side, each through PreRender ->
>   Handback -> finished on its own evidence.
> - Every RT reader - the layer gate, the cut, inv. 32's span edges and the
>   engine's hand-back seams - asks one predicate, `held(epoch, record)`,
>   per record. It never reads one hand-back's state for another's.
> - A join member's departing parts go to the tail of their own hand-back
>   (member, entry, tail).
>
> STATED LIMIT (the author's decision, 2027-01-02): a disarm beyond
> `kMaxHandBacks` ends the OLDEST hand-back with a COMMANDED END:
> 1. the plan marks it `ending`;
> 2. the pump plays one more block of its layer from the tail's buffer,
>    faded out, and cancels it;
> 3. only then does the monitor hand its members back.
>
> The member dips, or is silent until its page, and NEVER steps. This is
> counted (`tailCapEnds`) and gated by `capped.steady.disarm` and the
> qxa's (X).
>
> The other forced finishes are named and counted per cause. They end
> synchronously: a transport stop and the four device sites (the output
> device, the input re-open while stopped, a render suspend, a project
> change), which end the lane or stop the output for every live track. An
> arrival ends only the hand-back it re-arms, by QBX-547's rule; every
> other hand-back takes the commanded end.

**Amended in the milestone named:**
- **Inv. 22** (M-T3): "one tail per hand-back" now reads per hand-back
  within inv. 47. Its CANCELLATION paragraph is per tail. The adoption wait
  is per tail.
- **Inv. 29** (M-T2): the tail worker's instance holds up to
  `kMaxHandBacks` Departing members by hand-in with retirement. This
  corrects M7's "the one Departing member" and the twlivejob.h header.
  NC-29.6 is worded per tail.
- **Inv. 31 and 34** (M-T2/M-T3): restart, take-back, holds and the wrap
  ask are per hand-back. Inv. 34's "inv. 32's hard span edges follow the
  same predicate" names `held()`. The retake seam is per record.
- **Inv. 32** (M-T1): span edges are judged per record.
- **Invs. 35 and 36** (M-T2): (a)-(c) per tail; a part's owner is
  (member, entry, tail).
- **Inv. 38** (M-T2): the Tail role carries its tail's job id, which is the
  pump's per-tail sequence (`tailJob_ = ++jobSeq_`, twlivepump.cc ~3974),
  now one per tail slot.
- **Shell inv. 97 item 3** (M-T3): (b), (c), (g), (h) and (k) amended
  - the cut becomes records keyed by hand-back, never cleared;
  - the page hold is unchanged;
  - (k)'s forced finish at a second disarm is removed, and the finish
    releases `gone(H)`.
- **Plan §7 and §10**: "the ring/root epoch protocol ... unchanged" becomes
  "extended to one record per hand-back (§3.8)".
- **`s7:capacity-and-combine`**: "one member at a time attaches to a tail"
  gains "per tail". `s7:sweep-model-limits` gains the two-primes-in-one-page
  note (§3.8.7).

**The NC register** (M-T3). Its header "invs. 22-46" becomes "invs.
22-47". Rows:

    NC-36.1   cell departing.posted.disarm                     - a second disarm inside a running tail (was failing ... QBX-515; flipped with the cell, or check_not_covered fails a failing label over a passing cell, §8 M8)
    NC-47.3   s7 caps                                          - a fifth take-back of one hand-back inside one re-freeze evicts its oldest window (counted)
    NC-47.4   s7 caps                                          - the 65th hand-back of one unbroken overlap chain stays Pending until the chain breaks (counted)

The cap's fade (NC-47.2 in the first draft) is no longer an NC item: it
is inv. 47's stated limit, gated by a cell.

**NC-47.1 (the arrival) lands in M-T3 too.** `tools/check_not_covered.py`
resolves a row only against an `[NC-<inv>.<n>]` tag inside invs.
22-`LAST_INV` (today 46), so no NC-47 row can exist before inv. 47's text
does. Until then the arrival's defect is tracked by the failing
`departing.*.arm` and `released.steady.arm` pins (D6's arm half, with
their baseline comment naming QBX-547), which QBX-547 flips. In M-T3 the
row reads `NC-47.1 failing departing.posted.arm QBX-547` if that cell
still fails then, and `cell departing.posted.arm` if QBX-547 has flipped
it (the expected order).

#### 3.8.7 The sweep model

- `Rig`: `tail_`, `tailStage_`, `disarmEpoch_`, `released_`, `claimAt_` and
  `takenBack_` become a `HandBack` vector, as the monitor's.
  `applyEvent(kDisarm)` starts one more hand-back and finishes none.
  `monitorPoll()`, `completePreRender()`, `takeBack()` and `finishDisarm()`
  take a hand-back, and the finish releases `gone(H)`.
- `RootModel`/`Sim::frozen()` uses the production `twlive::held()` over the
  model's records (§3.8.4). The bumps are per hand-back, and
  `freezeRender()` renders the released members of every Handback H.
- **Cells.**
  - `departing.{posted,inblock,complete}.disarm`: heavy's steps and
    absence go away. Lat's outcome is predicted, not known: its tail runs
    behind heavy's 20x steps on one worker clock, so the cell either PASSES
    or shows a worker-class CAPACITY miss on lat (O10 allows a departing
    tail's miss; P2 does not count it). Whichever it measures is pinned,
    with the reason.
  - `released.steady.disarm` and `takenback.steady.disarm` (the second
    disarm at stage (T), and after a take-back; `cellsOf()` excludes them
    today): enabled and MEASURED ON MAIN FIRST (expected: heavy cut, as the
    qxa's (T)), pinned as such, then flipped.
  - New contexts, reachable only with the design, so measured on it (none
    can be measured on main: no two tails exist there):
    - `twotails` (heavy and lat both departing, the second handed off
      while the first pre-renders) x {seek, wrap, seekback, disarm} x
      {both PreRender, the first Released}. The disarm is a third hand-back
      (kid).
    - `rechasedpair` (heavy and lat re-chased in one member; heavy departs;
      then lat, with heavy's tail playing the member's record: B2) x
      {posted, complete}.
    - `capped.steady.disarm`, with a TEST CAP `kMaxHandBacks` = 1
      (`setMaxHandBacksForTest`): the second disarm COMMANDS the first to
      end. Expected: heavy faded over the commanded block (fade frames, no
      step: P3 = 0), absent until its page (O9 departing, pinned), its
      members released only after `endedAt()`, `tailCapEnds` 1.
  - Every other cell is unchanged (O5 for M-T1 and M-T2).
- `s7:sweep-model-limits` gains: the model serves one epoch per
  `kRefreezeLag`, so "two primes in one page" is reached only when two
  claims fall inside one lag. `twotails.*` places one such pair on purpose.

#### 3.8.8 Gates and sabotage arms

**`live_handback_second_disarm`** (realtime; each channel is one track):
- (R) and (S) as measured.
- (T), made DETERMINISTIC: `set-readahead-hold hold="1"` FIRST (as
  live_handback_seek_restart (H) does, lines 119-120), then Keys disarmed
  unpaced (its page cannot land), then
  `wait-live-handback stage="handback" trackPath="0"` (a new `trackPath`
  attribute: with several hand-backs the stage is per track), then Pad
  disarmed, then the hold released. This is live_handback_seek_restart
  (C)'s pattern, so no 20 ms window.
- (U): a third track disarmed with two hand-backs in flight.
  `set-live-tail-pace` is process-wide and sleeps inside each member's
  step (twlivetail.cc ~688), so N tails each run at pace/N: (U) sets pace
  12 (three tails at 4x each).
- (V): a seek back inside (S) (two PreRender Hs restarted).
- (W): a seek inside (T)'s hold (H1 taken back, H2 restarted; seams
  deterministic as in (T)).
- (X), THE CAP AT PRODUCT LEVEL: the test verb `set-live-max-handbacks
  n="1"` (restoreAtExit; the monitor's `kMaxHandBacks` for the case's
  duration). Keys and Pad are disarmed as in (S), so Pad's disarm COMMANDS
  Keys' hand-back to end on the real SLiveMonitor path. On Keys' channel:
  - no sample step (residual at most 0.02: a `fadeFrames` ramp on the sine
    stays near 1e-3);
  - the fade's block found where the envelope falls (the envelope floor is
    not asserted in (X));
  - a silent run allowed only up to Keys' page.
  
  Pad's channel: (S)'s bounds. Counters: `tailCapEnds` delta 1, Keys'
  members released only after `endedAt()` (the monitor logs both positions
  into describe()), and released renders 0 per hand-back.
- Bounds per channel over the window: no silent run over 8 frames, sine
  residual at most 0.02, envelope per 1024 frames within [0.14, 0.17]
  (catching a dip or a doubled copy).
- Counters as WINDOW DELTAS kept by the monitor (convention 20cb5976):
  - each phase marks its start;
  - describe() reports, since the mark, the hand-backs started and their
    maximum concurrency, the forced finishes PER CAUSE (stop, device,
    input, arrival, cap), and the largest per-hand-back released-render
    account.
  - The case asserts:
    - concurrency at least 2 (3 in (U));
    - forced finishes 0 for every cause but stop;
    - released renders 0 per hand-back.
  - In (T) and (W), `wait-live-handback` is the stage proof.

**`playback_test`** units (the carriers for what the qxa cannot reach
deterministically):
- **RING-2L**: two tail layers and two records, whose pages land APART, in
  one page and out of order. Each layer is refused at its own prime and the
  other summed. A forced-collision case (two records given one raw key)
  shows what the probed key prevents: it carries arm (s). RING-2L is the
  real carrier of arm (b): in the qxa, with
  pace 4 and two tails round-robin, H1 is usually finished before
  `E(H2)` exists.
- **RING-RETAKE**: after `finish(B)`, A's window stays; a page inside it is
  still refused for A's layer. This is the carrier of arm (f):
  `servedRootEpoch` is monotone and neither the qxa nor the sweep serves
  such a page after B's finish.
- **RING-CUT**: a cut without a matching layer gates the entry's rest and
  keeps the other layer (M-T3); in compat mode it gates whole (M-T1).
- **SPANS-2L**: a served pull across two page spans, where only the older
  record's `held()` changes: a hard edge on that layer's fade state only.
- **SEAM-2R**: `AudioEngine` with two live records and a page switch that
  crosses only the OLDER record's prime: crossfaded. Also a NON-LIVE
  record's prime (finished and not reused): still crossfaded, which is
  today's never-cleared cut.
- **SEAM-WIN** (M-T3, the general retake seam): a page switch out of an
  OLDER window (an arm window after a take-back window exists, and a first
  hand-back's window after a second's) fires the seam. In compat mode
  (M-T1) it does not, as today's `newestRetake()`.
- **RECORD-REUSE**: eight records with four live, then a new hand-back
  takes the oldest NON-live slot and never a live one. A live record
  outlives seven later hand-backs that start and finish inside it (cheap
  tails claiming in about 10 ms). A non-live record's prime and cut stay
  readable until its slot is reused. A torn snapshot keeps the previous one.
- **PUMP-2T**: QBX-454's stepped harness with two tails, one claimed while
  the other renders. Each record is bit-identical to rendering that member
  alone. With a join member split across them (B2), each tail plays its own
  part to the frontier. With the split member's second part taking the
  AT-ONCE path, only that part is dropped, and the first tail plays on to
  the frontier. A tail marked `ending` plays one faded block and is
  cancelled (the commanded end).
- **JOB-RETIRE**: 20 sequential overlapping hand-ins, and a 65-long
  unbroken chain.
  - No slot is reused, and each retired member's buffer is freed at the
    worker's step boundary after the pump's retire mark.
  - `workerCancel()`/`workerProgress()` are called from a second thread
    throughout: no use after free under ASan, and no race under TSan.
  - A job with every member retired finishes, and the next hand-back is a
    fresh job, never posted over a running one.
  - The 65th of the chain stays Pending and is counted.
  - A full slot refuses the hand-in, the tail stays Pending, and the retry
    succeeds at the next wake.

**Sabotage arms**, each failing on its own:

| Arm | Sabotage | Fails |
|---|---|---|
| (a) | the second disarm's forced finish restored | (S), (T); `departing.*.disarm` return to their D6 pins |
| (b) | one gate for all layers (the newest prime) | RING-2L; `twotails.*` cells |
| (c) | one cut record replacing all (today's single cut) | RING-2L (the older H's queued entries doubled); `twotails.complete.disarm` |
| (d) | M-T3: rest-gating off (compat whole-gating) | RING-CUT; `twotails.posted.disarm` |
| (e) | the Released tail dropped from the plan at a new hand-back | (T); `released.steady.disarm` |
| (f) | `finish(H)` clearing every record's windows | RING-RETAKE |
| (g) | one `tailDecidedWake_` for all tails (only the first restarted) | (V); `twotails.*.seek` |
| (h) | `finishDisarm(H1)` releasing `gone` from the union | the per-hand-back released-render account in (S)/(U); P1 in `twotails.complete.disarm` |
| (i) | a span hard edge applied to the wrong record's layer | SPANS-2L |
| (j) | the engine seam on one epoch (the newest record) | SEAM-2R; (W) |
| (k) | B2's member cancel restored | PUMP-2T (split member); `rechasedpair.*` |
| (l) | the commanded end's fade removed (the block played at unity, then nothing) | `capped.steady.disarm` (P3 = 1) |
| (m) | M-T1's differential build with one reader left on the old path | the differential build aborts (its own self-check: the arm must abort) |
| (n) | M-T3: the general retake seam reverted to the newest window | SEAM-WIN |
| (o) | a new record allowed into a LIVE slot (ring-order reuse) | RECORD-REUSE; `twotails.complete.disarm` (the live H's layer un-gated) |
| (p) | the seam reading primes of live records only | SEAM-2R's non-live case; (X) (Keys' page hard, after its commanded end) |
| (q) | the commanded end's release before `endedAt()` (the monitor hands back at once) | (X) (a hard end: step), PUMP-2T's `ending` case |
| (r) | a torn record read as absent (no previous snapshot) | RECORD-REUSE's torn case |
| (s) | the probed key removed (raw `fluxTagOf`, colliding in a unit) | RING-2L's forced-collision case (two records, one key: a layer gated by the other's prime) |

#### 3.8.9 Milestones

| | Scope | Behaviour | Size |
|---|---|---|---|
| **M-T1** | The RT: hand-back records (slot reuse, torn snapshot, non-live primes), `held()`, the layer storage, and every reader on them - the gate, the cut (compat whole-gating), inv. 32's span edges, both engine seams (`setLiveSeams`, compat newest window), the per-record fade states. The sweep's `Sim::frozen()` uses `held()`. The monitor writes one record where it writes the cut, arm window and retakes today, with the probed key. The shadow-ring differential build. Units RING-2L, RING-RETAKE, RING-CUT (compat half), SPANS-2L, SEAM-2R, RECORD-REUSE. Inv. 32 amended. | Bit-identical (O5), by the differential build and every pinned cell. | ~1500-2500 |
| **M-T2** | The plan's `tails`; the pump's COMMANDED-END STEP (the plan's `ending` flag, the faded last block, `endedAt()`; PUMP-2T's `ending` case), which is bit-identical because no monitor sets `ending` yet; the pump's `tails_[]` (the 24 scalars), `decideTail` per tail, `restartTailOnPump`/`anticipateWrap`/`renderLiveTrack` per tail, `carries_`/`skipMasked` per tail, `adoptJoin` with (member, entry, tail), the tail job as a hand-in job with retirement, records per tail, and the per-seek restart count. The monitor still makes ONE hand-back. Units PUMP-2T, JOB-RETIRE. Invs. 29, 35, 36, 38 amended; the check_live_ownership re-pin. | Bit-identical (O5): two tails only in the units. | ~2000-3000 (M3's growth: 400-800 -> 2000-3000 - the same structure) |
| **QBX-547** | An arrival moves every hand-back it does not re-arm onto the commanded end (M-T2's pump step); the re-armed one is designed there. On main's one hand-back. | After M-T2, before M-T3; flips `departing.*.arm`, `released.steady.arm`. | its own ticket |
| **M-T3** | The monitor's `handBacks_`, the forced finish removed, `gone(H)`, the cap's commanded end on the monitor's side (its order over M-T2's pump step; `tailCapDeferrals`) with `set-live-max-handbacks` and the qxa's (X), QBX-547's arrival rule extended to several hand-backs, the per-cause and per-hand-back counters, a pump-rendered H on its own record, rest-gating and the general seam (the compat switch removed; RING-CUT's other half, SEAM-WIN), the sweep's `HandBack` model and the new cells, the qxa's asserts and (T)/(W) seams, inv. 47, invs. 22/31/34 and shell inv. 97 amended, the NC register (NC-36.1 flipped to `cell`, NC-47.1 labelled by QBX-547's outcome, NC-47.3, NC-47.4, the header, `LAST_INV` 47 in check_not_covered). | **Behaviour change**: the D6 disarm cells flip; new cells pinned. | ~1500-2300 |

In order, one ticket each. QBX-515 closes with M-T3. The total is about
5000-7800 lines, tests included. The first draft's 2700-3900 left out the
RT readers, the pump's per-tail state and the job's move to hand-in;
review 2 adds the commanded end with its gate, and M-T1's shadow-ring
proof.

#### 3.8.10 The author's decisions and the review's answers

1. **The fifth hand-back** (Q1, the author, 2027-01-02): it ends the
   oldest with a commanded end (O10's run-out fade, made on purpose),
   accepted with no step, gated by `capped.steady.disarm` and the qxa's (X),
   and stated in inv. 47 (§3.8.1, §3.8.2, §3.8.6). The cell runs with a
   lowered test cap.
2. **Keep the cut records** (Q2, the review's recommendation, adopted):
   §3.8.4's reasons (a soft page hold, a claim inside the lead, the cut
   feeding the seam and inv. 32).
3. **Restart all tails on the pump at a seek** (Q3, the review's
   recommendation, adopted): counted per seek, worst case four 4 s
   pre-rolls (§3.8.5).
4. **An arrival** (Q4, the author): QBX-547, after M-T2 and before M-T3,
   moves every hand-back the arrival does not re-arm onto the commanded
   end (NC-47.1 in M-T3).

#### 3.8.11 Limits (no gate)

- The key probe is reached only by a hash collision, i.e. never in a case.
  Arm (s) forces a collision in a unit instead.
- `set-live-tail-pace` paces the worker, not a tail: a case with N tails
  sets N times the pace it wants per tail.

#### 3.8.12 What the reviews changed

**Review 1** (066e7f3e, NOT GREEN):

- **B1**: §3.8.4 rewritten around one RT record per hand-back and one
  predicate `held()`, read by the gate, the cut, inv. 32's span edges and
  both engine seams, all in M-T1. The sweep's `Sim::frozen()` uses it too.
  Inv. 32 is amended.
- **B2**: the (member, entry, tail) rule (§3.8.5), the `rechasedpair`
  cells, PUMP-2T and arm (k); invs. 35/36 restated per tail.
- **B3**: rest-gating moved to M-T3. M-T1 keeps today's whole-gating and
  newest-window seam behind `kSingleHandBackCompat`, today's single fade
  state for one layer, and M2's differential build as its proof.
- **S1**: arm windows inside each record (no shared retake slots), eight
  records ageing out, a per-hand-back window cap with its count
  [NC-47.3]; the tail job becomes a hand-in job with retirement, never
  re-posted over a running job.
- **S2**: (T) and (W) use the readahead hold and `wait-live-handback
  trackPath`; ring units carry arms (b) and (f); (U)'s pace is 12; the
  counters are window deltas per cause; a per-processor released-render
  account per hand-back; new arms (h)-(m).
- **S3**: NC-36.1 flips to `cell`, NC-47.1 names QBX-547, the register
  header becomes 22-47, and the amendments list (invs. 22, 29 with NC-29.6
  and the twlivejob.h header, 31, 32, 34, 35, 36, 38, shell inv. 97,
  §7, §10, check_live_ownership).
- **S4**: the cut is never cleared. Records age out, and the newest
  record of a key wins.
- **S5**: a hand-back without a tail (at once, or a failed build) is a
  pump-rendered H with its own record and layer (§3.8.3).
- **S6**: only `released.steady.disarm` and `takenback.steady.disarm` are
  measured on main. The `departing.*.disarm` outcome is predicted as pass
  or a counted capacity miss on lat.
- **Nits**:
  - the storage formula uses `cap_`;
  - `armEpoch` is now the record's arm window;
  - page holds are per flip, untagged and unchanged;
  - the fade state is `twSpeaker::liveFade_`;
  - four device/input finish sites;
  - the tag's collision rule (replaced by the probed key in review 2);
  - `tailPlanLive_` and `tailReleasedAtStart_` are in the field list;
  - `carries_()`/`skipMasked` are per tail.

**Review 2** (f8e024d3, NOT GREEN, narrowly):
- **B1, the cap's fade.** A COMMANDED END replaces the "last played
  block faded", which had no mechanism (§3.8.1, §3.8.2):
  1. the plan marks the tail `ending`;
  2. the pump plays one more block faded and cancels it;
  3. the monitor hands back only after `endedAt()`.
  
  Which forced finishes share it: the cap does. An arrival does not until
  QBX-547, with the reason. A stop and the four device sites, named and
  verified, end the lane or the output. The product-level gate is the qxa's
  (X) with the `set-live-max-handbacks` test verb. Arm (q). Inv. 47's
  stated limit is reworded.
- **Departure 3, the key.** A probed, collision-free key (from `fluxTagOf`,
  stepped past every live key and the arm flux tag) is passed in
  `Params::tails[].key`. The cap path on a collision is gone. `baseTag`
  stays for the arm-layer match. Arm (s).
- **S1.** Primes and cuts are read from every readable record, non-live
  included; windows from live ones only. SEAM-2R has a non-live case.
  Arm (p).
- **S5, departure 2.** Slot reuse: never a live slot, always the oldest
  non-live one, with a margin of at least three later hand-backs.
  RECORD-REUSE, arm (o).
- **S4.** No slot reuse in the job. A member lives until its job dies,
  and only its buffer is freed at retirement (the pump's mark, then the
  worker's step boundary). Bound `kMaxTailHandIns` 64; a job with every
  member retired finishes, and the next hand-back is a fresh job.
  [NC-47.4]. JOB-RETIRE under ASan/TSan.
- **S2.** SEAM-WIN and arm (n) for the general retake seam.
- **S3.** The compat list names every reading and says which are
  identical: windows (live only), primes and cuts (non-live too), span
  edges (every readable record, with or without a layer), arm-flux
  entries (window-gated by `baseTag`) and keys. Two differ: the cut and
  the retake seam.
- **S6.** The at-once path drops only its part (the per-part drop) and
  never cancels a member another tail plays. PUMP-2T.
- **S7.** A refused hand-in: the tail stays Pending, the pump carries its
  lines, the hand-in is retried each wake and counted.
- **S8.** A torn record read: the speaker keeps its previous snapshot of
  that slot. Arm (r).
- **Nits.**
  - N1: (T) holds first.
  - N2: the Tail role's job id is the pump's per-tail `jobSeq_`.
  - N3: stale `TAIL(k)` marks are cleared before `adoptMember_()`.
  - N4: the shadow-ring differential build.
  - N5: RING-CUT is in M-T1's list.
  - N6: sizes (M-T1 ~1500-2500, M-T3 ~1500-2300, total ~5000-7800).

**Review 3** (364c4a9d, GREEN with text fixes):
- **R1.**
  - The pump's commanded-end step is in M-T2, bit-identical there because
    no monitor sets `ending`.
  - QBX-547 has one description: it moves every hand-back the arrival does
    not re-arm onto the commanded end, after M-T2 and before M-T3, and
    M-T3 extends it to several hand-backs.
  - NC-47.1 lands in M-T3 with inv. 47, because check_not_covered resolves
    rows only against tags in the invariants. Until then the failing arm
    pins carry the defect, and QBX-547 flips them.
  - Inv. 47's arrival sentence states the rule, not the ticket's timing.
- **R2.** The per-part drop waits for the join worker to let go (deferred
  as today, `tailDeferrals`). Its outcome is the existing
  `s7:join-cancelled` exception, per part.
- **R3.**
  - A Handback-stage H skips `completePreRender_` at its commanded end.
  - One live count: at most `kMaxHandBacks` + 1 live, one of them ending,
    and a further disarm is held until the ending one finishes
    (`tailCapDeferrals`).
  - `plan_[i]` is released at retirement.
  - The shadow ring mirrors the monitor's control writes.
  - `kDisarmTailMaxMs` cancels a never-handed-in Pending H and hands it
    back at once, counted.

---

## 4. Invariants (new)

Numbered locally (O1-O10). Each enters `playback/CONTRACT.md` in the milestone
named, under the number the parent session assigns then.

1. **O1 One owner** (M1). Every track of the live lane has exactly one owner
   (Freeze, Pump or one Job), and a re-chased generator may carry an insert
   override. The pump's table MIRRORS each transfer at a block boundary;
   the edge's authority stays where §3.1's table puts it.
2. **O2 One check** (M2). On the pump, a render, reposition, pre-roll, carry
   or transport application of a track or insert happens only when
   `mayRender(·, Pump)`. A worker renders only its job's members.
3. **O3 Records have one writer** (M4). A record is written only by its
   node's owner and read only below its `frontier`.
4. **O4 A written frame is never overwritten** (M4). A record's writer
   advances its index monotonically, in the record's domain (stream or
   material). A material record never leaves stale frames readable: a
   skipped range is either written (M4b, option A) or moves `floor`.
5. **O5 Representation milestones are bit-identical** (M1, M2, M4, M5-M7; not M3 or M4b, which change behaviour by design). Every
   sample-comparing gate, and every pinned sweep cell, is unchanged.
6. **O6 Missing is never invented** (M4). A material frame outside `[floor, frontier)`
   is reported missing, and the caller applies A4 (silence and fade-in).
   A stream record never reads a frame of another timeline, and a growing
   alignment line holds its old tap until the new one has history (A2,
   `dec11a35`).
7. **O7 A new transition case is a sweep cell** (M0). A fix to a live
   transition adds or flips a sweep cell, never only a hand-written pairwise
   case.
8. **O8 Zero pump blocking on plugin resources** (M1 counts it, M2 makes it
   hold). No pump call takes a slot mutex on a processor the pump does not
   own (`pump-never-blocks-on-plugin`, §3.6). Gated by M1's counter (P5).
9. **O9 Every missed frame is counted once** (M0 measures, M1 onward).
   - **Deadline** per direction: an arrival's is `want` (the position its
     hand-back is aimed at); a re-chase's is the end of inv. 33's bound; a
     tail's is the pump's read position. Waiting before the deadline (an
     arrival silent before `want`) is not a miss.
   - **Miss**: a frame at or after the deadline where the track's material
     tag (QBX-490's tag) is ABSENT at P4's per-track tap. Fade frames, where
     the tag is present but scaled, are counted separately, as P3 counts its
     accepted exceptions.
   - **One observation point**: each (track, frame) pair is counted once, at
     what the RT consumed. Today's counters (ring `starved`,
     `chaseMissFrames`, the tail's `starved_`, `joinSilentBlocks_`,
     `joinLate`, `runOutFades`) can each see the same frame; they stay
     diagnostics and are never summed AS THE ORACLE.
   - **Attribution** by the track's ROLE in the cell (arriving, re-chased,
     departing, staying), which the sweep generator knows, plus the class
     (worker or pump, O10). "Against the job" stays a diagnostic.
10. **O10 The overload order** (A8, `live-overload-order`, scoped by
   `live-overload-order-scope`). It governs WORKER lateness: arriving
   members shed first, then re-chased generators, then departing tails, and
   a worker's miss never costs a staying member or the RT. A block the PUMP
   misses (dropped under overload, accepted per convention `0cbaae74`; or a
   seek/wrap re-chase done on the pump, `twlivepump.cc:300-343`) is a
   separate, counted pump-class miss (QBX-443's account), allowed where the
   cell charges the pump (P6).

---

## 5. Fixture and gate tooling

- **Where a miss is observed.** P4's per-track tap sits in the pump's render,
  while O9 counts at what the RT consumed (the ring). The tap's frames are
  therefore keyed by blocks that were committed to the ring AND consumed by
  the RT: frames of a dead block (rendered too late and dropped) never reach
  the worker or role accounts and land in the pump class only.

- **The sweep** (M0) lives in `playback_test` as a generated family, one
  ctest entry per event pair (so a failure names its cell and runs alone),
  on QBX-453's virtual clock. Fixture: a staying light track
  (`CountingGen`), a heavy generator (`HeavyGen`, 20x), a latent effect
  (`tw.test.clap.latency`'s arithmetic as a unit processor) and a folder with
  one live child, so arrivals, re-chases, folder arrivals and tails are all
  reachable. The generators carry QBX-490's material tag (P4). It also has
  the mid-render callback, the model monitor and the model freeze renderer
  (§3.4).
- **The observer** (M0): a test seam in `twPluginSlotProcessor`. Every call
  that advances a run (render, chase, catch-up, fade-out render, freeze
  render) records (processor, role, material range) into a fixed-size log
  the test drains between steps. The role is a scoped thread-local tag
  (set on entry, restored on exit). The product pays one predictable branch per call.
- **The owner describe seam** (M1): `SLiveMonitor::describe()` appends
  `owners=` (counts per owner) and `transfers=`. A qxa asserts a counter over
  a window, never a log line from a live thread (conventions `12b001b2`,
  `20cb5976`).
- **Shadow mode** (M1): in a test build, every block compares the owner
  table's view with the masks' view for every track and insert, and counts
  disagreements. The sweep asserts 0.
- **The M2 gate** (F8): a grep check that `rechaseHeld(`, `joinHolds(` and
  `joinPumpOwns(` are gone, and that the pump's former ownership reads of
  `masked(`/`jm(` are gone too. Membership reads use the renamed accessors
  (`isTailMember()`, `isJobMember()`), which the check allows.
- **Sabotage.** Each milestone names its arms (§8). Harness rules: restore
  each file from its own saved bytes, touch it, rebuild after every restore,
  and grep for the marker after every restore (conventions `3edd7117`,
  `64363c12`, `05ed877a`).

---

## 6. Traps

| # | Trap |
|---|---|
| T1 | **The Dekker pair in `pumpTake()`** (`twlivetail.cc:437-455`) and `waitIdle()` order the pump against the worker with seq_cst stores and loads. The owner table MIRRORS the Job → Pump edge; it must not replace that pair. A relaxed write in its place reopens QBX-485's race. |
| T2 | **The freeze path is a fourth renderer** on another thread (main/readahead). `setLiveOwned()` takes the slot's own lock (`slivemonitor.cpp:2527`), and code that must act before the live lane owns a processor runs before that flip and drains work in flight (`d81498cb`). The Freeze edges (arm, claim, take-back) keep their authority in the monitor (§3.1). |
| T3 | **Per-track state, not only processors.** `carryLatencyState()` must not carry a line a job owns (inv. 22). That is why the unit is the track (§3.1, F3): a table over processors would not cover a track with no inserts. |
| T4 | **Allocation follows inv. 15** (F10): the pump never allocates in STEADY STATE; it may allocate at plan adoption, at the top of a block, as it does today (`rs_.joinMask.assign()` in `adoptJoin()`, `twlivepump.cc:2232`; the job's `make_shared` at the post, `:2186`). The owner table (grown only at an adoption), the records (plan build or adoption) and M3's join member (built at the adoption that brings the arrival in) follow that rule. Nothing allocates per block, and no worker allocates. Nothing stricter is promised. |
| T5 | **`joinHolds()` is a linear scan** (`twlivepump.h:481-488`). `mayRender()` is one hashed load; do not reintroduce a scan per call site. |
| T6 | **Synchronous harnesses without a worker** keep the pump's path (inv. 29: "NO WORKER, NO JOIN"). QBX-443/453's gates run there. The sweep must say which path a cell takes, and both must stay. |
| T7 | **The stepped sweep bypasses the worker's own loop and real preemption.** Keep the threaded runs (`live_*` qxa cases, `playback_test`'s threaded variants) with loose bounds, sabotage the loop itself (`8f267c57`), and run the nightly threaded subset under load (§3.4). |
| T8 | **RT-thread logs drop under contention.** Gate counters, not `assert-log` on live-thread lines (`12b001b2`). |
| T9 | **A window counter, not a process total** (`20cb5976`). |
| T10 | **A material oracle needs a position-varying signal** (cf. `4219fed1`): a constant tone passes a doubled block. Use QBX-490's tag, not a full-scale ramp, whose wrap would trip P3 (F9). |
| T11 | **`--` inside a `.qxa` XML comment** fails the parse. |
| T12 | **Parallel PRs in this subsystem** (QBX-493 is in flight): merge all open ones into a local integration branch and run the full gates before any is merged (`b94746d5`); assign CONTRACT invariant numbers in merge order (`5595be98`). |
| T13 | **Plan indices differ between parties** (F2, N4): the join and the tail render older plans than the pump. The owner table is pump-only and indexed by the pump's adopted plan, remapped at adoption (§3.1). Only IDENTITIES cross parties (track key, first insert, processor pointer), never a plan's track index. |

---

## 7. What this plan will NOT fix

- **Instance sharing with the freeze path.** (`s7:instance-sharing`) A plugin instance cannot be
  cloned, so the tail (a departing track rendered ahead, then claimed) stays.
  So does the ring/root epoch protocol of shell inv. 97 item 3. The plan only
  makes the Freeze edges named transfers, mirrored by the pump.
- **The cost of an arrival.** (`s7:arrival-cost`) An arriving track has no history: it is chased
  and pre-rolled up to 4 s as today, on the join worker where it runs today.
  A record cannot hold material that was never rendered.
- **Seeks, wraps and transport edges.** (`s7:seeks-wraps`) Every track still starts over and is
  pre-rolled (inv. 24) on the pump; a first arm on a fresh pump still chases
  in its block (QBX-453 (2)).
- **Live-input chains.** (`s7:live-input`) A device stream cannot be rendered ahead. Its record
  is history only, and a departing monitored input still ends at the hand-off
  (inv. 22 NOT COVERED). An arrival with a device input stays on the pump.
- **A join cancelled by an adoption that brings no new arrival.** (`s7:join-cancelled`) Its
  tracks still start over on the pump with a synchronous chase. M3's
  take-over applies only when a new arrival lands in that window (§3.5).
- **A new child under an arriving folder** (`s7:new-child`) stays the pump's (QBX-492's rule).
  M3 does not fold it into the job.
- **The caps and the accepted exceptions** (`s7:caps`): the 4 s pre-roll and tail caps,
  the 8 s bounded replay for held notes (`669cb8ab`), the D12 repeat, A4, a
  block missed under overload (`0cbaae74`).
- **The resampling pull path** (`s7:resampling-platforms`) (inv. 32 NOT COVERED), Windows/macOS-only
  timing, and `docs/MACOS_GATE.md`'s standing failures.
- **A gate for "no allocation on the RT path"** (`s7:no-alloc-gate`) (the first draft's P5, whose
  number now names pump blocking). It stays a code rule (inv. 15).
- **Main-thread holders of a pump-owned slot's mutex.** (`s7:main-thread-holders`) `setKeyChannels`
  (`twpluginslotproc.cc:262`), `setParamCurves` (`:430`), `rereadLatency`
  (`:1060`) and `resetInstances` (`:1096`) take the slot mutex with a plain
  lock on the main thread. A pump render of that slot can wait on them. That
  is a known blocking term, not gated here; ticket QBX-496.
- **A schedulability guarantee.** (`s7:schedulability`) No EDF optimality or admission test
  applies: the jobs are non-preemptive, ordered by precedence, hold exclusive
  resources, and run third-party code for unbounded times. Budgets are
  measured, and overload follows O10 (§3.6).
- **Capacity as a fix.** (`s7:capacity-fix`) More threads would not have fixed most of the 27
  tickets. A pool (M9) comes only if a measurement shows a capacity miss.
- **Cells the sweep finds failing on main.** (`s7:failing-cells`) M0 measures and lists them. Each
  is fixed by its own ticket, placed against a milestone (O7), not inside a
  representation milestone. P1 failures (races) are fixed or excluded before
  M2 (§3.4).

**Added by M8 (QBX-507, 2027-01-01), to be signed by the author.** Each entry
below is named by a NOT COVERED item in `playback/CONTRACT.md`'s register
(invs. 22-46), which `tools/check_not_covered.py` resolves by its anchor. An
entry whose anchor starts `gate-owed-` is a gap owed a gate and names its
ticket.

- **Frozen-page misses.** (`s7:frozen-page-misses`) A frozen-page lookup is
  the RT's and the engine's, outside the live lane's owners: a crossing over
  a stale held page, a cache lock held through a page's whole last quarter,
  a lookup after the held page was dropped (playback inv. 23), a D-only flip
  with no old page in hand or in the cache (inv. 28), a jump onto a
  position with no page and a busy lookup at a seek (inv. 30) still miss as
  before. This plan neither fixes nor gates them.
- **Triples of events.** (`s7:triples`) The sweep generates pairs only;
  chosen triples and their continuous threaded run under load are QBX-536.
- **The job's capacity and combine limits.** (`s7:capacity-and-combine`) A
  member whose combine source is half parted is not combined;
  one member at a time attaches to a tail; a combined member
  renders all its tracks in one step, so a heavy one can give up its bound
  where two members would not (playback inv. 29). (An arrival when the join
  worker's job holds 16 members stays on the pump, `full()`: swept since
  QBX-541, `full.steady.arm`. A cancelled member's processor that lands on
  the plan's output track, found by QBX-541's sweep cell, was confirmed in
  the product and fixed by QBX-546 - the plan's adoption waits for the
  worker - and is gated by `live_join_cancelled_to_master`; it is no longer
  an entry here.)
- **The sweep fixture's limits.** (`s7:sweep-fixture-limits`) The fixture
  has no positional source (the metronome), no parent left out of a
  pre-roll set beside a staying child, and no generator-free departing
  member, so a positional source not pulled in a pre-roll and that parent
  starting as before (playback inv. 24) and the tail's early silence end
  (inv. 22) are not swept, and no qxa asserts them.
  Its plans carry hand-set lags and alignments (no `computeLatency()`),
  so any latency the pump reads from a plan must be set by the fixture
  too: lat's `ownLatency` was missing until QBX-513 (D3, withdrawn).
- **The sweep's model limits.** (`s7:sweep-model-limits`) The sweep models
  no frozen inputs (but one departing member's pages, read by its tail:
  `frozen.steady.disarm`, QBX-541), pages or spans (playback inv. 37): an arriving root's
  frozen read offsets moving during the job (inv. 29) and what the RT does
  with frozen material are outside its model. Its wrap is a jump with
no cycle on the clock and no ticket, so it shows a heavy member's chase at
a wrap as pump-class silence only: `departing.*.wrap` and
`takenback.steady.wrap` meet the old run's queued entries for about 9 pulls
(the tail's restart runs before the run switch; `pump.steady.wrap` starves
instead) - §3.7's case 2, accepted (QBX-543), gated for a cheap chase by
`live_handback_wrap_staying`.
- **Take-back paths gated by a unit case only.** (`s7:takeback-unit-only`)
  The late answer to a take-back ask (`playback_test` "QBX-454" (8l)) and the
  no-show of an anticipated wrap ((8x)) are gated by the unit case; no qxa
  reaches either (playback inv. 34 (1)). So too, since QBX-540, a take-back
  `aboutToSeek()` makes while the pump withdraws an ask ((8u); the sweep's
  wrap has no cycle end on the clock) and the two defensive guards at an
  unticketed seek, `tailSeekExpected_` ((11a)) and the restart's clock-jump
  bound ((11b)), which act only when the RT's jump lands inside a chosen
  pump step (playback inv. 34 (1), (6)); each has a sabotage arm that fails
  its case alone. The order inside the take-back (inv. 34 (4)) is gated by
  `live_takeback_inflight_freeze`.
- **A seek the monitor is not told of.** (`s7:unannounced-seek-caller`) The
  product's only caller of `twSpeaker::requestSeek()` is
  `SApplication::setGlobalLocatorPos()`, which calls
  `SLiveMonitor::aboutToSeek()` first; a caller added later that moves the
  engine without it would, after the claim, be a pump-side ask as a wrap is
  (playback inv. 34 (3)).
- **The adoption's wait on the tail's worker: gated by a unit case only.**
  (`s7:adoption-wait-unit-only`) A plan that drops a tail whose worker is
  still inside a block waits, on the pump, for that block to end (the
  backstop; the monitor never publishes such a plan first). Since QBX-542 it
  is a counted pump wait (O8: `tailAdoptWaits()`, `tailAdoptWaitExpiries()`,
  playback inv. 22), gated by `playback_test` "QBX-542" with the worker
  parked inside its block; no sweep cell and no qxa reaches it (playback
  inv. 37).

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
of one comparison per block. (The independent review of the first draft
agreed with this order: M0 first, shadow before deciding, records before the
job merge.)

| M | What | Gates (new; keeps) | Sabotage arms | Prose that flips | Size |
|---|---|---|---|---|---|
| **M0** | **The interleaving sweep** (§3.4, §5): the generator, the oracle P1-P4, the observer in `twPluginSlotProcessor` with roles, the material-tag fixture, the per-track test tap, the mid-render park with the pump's wake on a second thread (§3.4), the model monitor and model freeze renderer, the baseline table. No product change except the observer seam. | New: the sweep family asserting the pinned baseline; P1 failures listed for fixing before M2. Pins the "shrink, then grow back, during a re-chase" cell with its measured result (§3.2). Keeps: all `playback_test` QBX-443..492 cases, `live_*` qxa cases. | (a) let the pump render a masked track at one path (drop one `masked()` test): P1 fails in the tail cells; (b) skip the re-chase fade: P3 fails; (c) drop one block from the tail hand-back: P4 fails; (d) disable the observer: the sweep fails loudly, not vacuously; (e) disable the mid-render park: the inside-a-block cells report unreached, and the gate fails; (f) run the pump's wake on the parked worker's thread: the `pumpTake()` cells all take the timeout path, and the gate fails. | `playback/CONTRACT.md`: each inv. 22-36 NOT COVERED item gains its sweep cell id and measured result, or "monitor-side: `live_*` only" (otherwise unchanged wording). | ~2000-3000 (mostly test) |
| **M1** | **Ownership, shadow mode** (§3.1): the pump-only table indexed by the adopted plan and remapped by identity at adoption (§3.1), with the insert override, `transfer()` mirroring every edge of §3.1's table, `mayRender()` defined; the masks still decide. A test-build check compares the two views every block. `describe()` gains `owners=`/`transfers=`. Each entry records the owner's criticality class (§3.6). A test seam in `twPluginSlotProcessor`'s locking methods, keyed by M0's role tag, counts pump calls that take a slot mutex on a processor not owned by Pump. | New: shadow disagreements = 0 over the whole sweep and every live qxa case; the pump-blocking counter reported per cell (P5, O8: 0 wherever main already holds it). Keeps: everything, bit-identical. | (a) skip the mirror of the tail hand-off: disagreements > 0; (b) mirror one block late: the same; (c) skip the take-back mirror: disagreements in the take-back cells. | Adds O1 to `playback/CONTRACT.md` (as "maintained, not yet authoritative"). Comments at `twlivepump.h:455-488`. | ~600-1000 |
| **M2** | **Ownership decides** (O2, stated as the protocol: ownership is the lock, and `mayRender()` is the only way the pump learns it; O8 holds in every cell): the pump's ownership reads become `mayRender()`; `rechaseHeld()`, `joinHolds()` and the pump half of `joinPumpOwns()` are removed; membership reads are renamed (`isTailMember()`, `isJobMember()`) and stay. The claim holds (`seekHold_`, `wrapHold_`) and the Dekker pair are NOT touched (T1, §3.1). | New: the §5 grep gate (ownership reads gone, membership accessors allowed). Keeps: the pinned baseline, all gates bit-identical (O5). Monitor-side cells: `live_*` qxa only (§3.4). | (a) `mayRender()` returns true for Job-owned: P1 fails; (b) the seek path skips `pumpTake()`: QBX-485 gates and the seek cells fail; (c) carry ignores ownership: T3 cells fail. | Inv. 22's skip list → one rule (O2); invs. 29, 33, 35, 36 ownership sentences; `twliverender.h:29, 63-80` comments. | ~800-1500 (net negative) |
| **M3** | **QBX-494: a second arrival joins the running join** (A3, §3.5). **Behaviour change.** A second member set with its own plan, built by the pump at the adoption, handed in through a single slot (unclaimed = the pump's; a third arrival is combined into an unclaimed member; a cancel reclaims the slot) and claimed by the worker at its next step boundary; NEW per-member state (plan, buffers, owner entries, Pending/Running/Complete/HandedBack/Dropped/Cancelled, own frontier, reopen); members interleaved, each handed back at its own frontier; the tail addresses (member, entry). | New: the arm x Job-arriving cells flip in the baseline; the response-time bound's first term (at most one remaining non-preemptible step of the running member, §3.6) measured on the joined-vs-queued fixture; `live_arrival_second_arm` asserts no chase on the pump and the staying lane never dark; a unit gate on the §3.5 fixture (the first arrival's catch-up much longer than the second's chase + catch-up): the second is heard before the first's hand-back; a third arrival while the second is unclaimed (combined member) and while it is claimed (own member); a cancel with the slot full (the member freed, none leaked: ASan in the threaded run); a disarm of a claimed member's track (the tail attaches by member and entry); a hand-in after the job is Complete and before its hand-back (the job reopens and is re-posted; the member is claimed and heard); a hand-in while a cancelled job's worker is still inside its last block (the member is posted as a new job, never chased on the pump); an adoption of a new arrival while the cancelled job's tracks are still masked (under (ii): those tracks are members of the new job, the pump renders and chases none of them (P1), and the cancelled job's release skips them; the pump's wake is never blocked during the take-over, QBX-486's "wake never blocked" check; each taken-over processor is reset exactly once, by the new job, and gets no fade-out render on the pump; under (i): they stay masked until the release, then start over on the pump, and the gate says so). Keeps: QBX-460/486/488/490/492 gates. | (a) chase the second arrival on the pump: the lane-dark check fails; (b) start the member only after the first job's hand-back (queued): on the §3.5 fixture it is heard after the hand-back, and the gate fails; (c) resize the job's own arrays instead of handing in: the unit test with a worker inside a chase step fails (or ASan in the threaded run); (d) drop the third arrival when the slot is full: it is never heard, and the gate fails; (e) read a member's buffer before THAT member is Complete: the hand-back step check fails; (f) publish without re-posting: the hand-in-after-Complete gate never hears the member; (g) send the arrival to the pump when the job is cancelled: the lane-dark check fails in the cancelled-last-block gate; (h) let the cancelled job release a taken-over track to the pump: P1 fails (two renderers) in the masked-adoption gate; (i) call `isGenerator()` or `forgetContinuity()` from the pump on a taken-over processor: the wake-never-blocked check fails in the take-over cell; (j) skip the worker-side forget: the reset-once check fails. | Inv. 29's NOT COVERED "a second arrival while the job runs is chased on the pump (QBX-494)" and §1.6's limits; shell inv. 102 if it names it; inv. 29's "read only once Complete" becomes per member. | ~2000-3000 |
| **M4** | **The record type** (§3.2, O3, O4, O6), stream reads only: the alignment line as the track output's record on top of QBX-493's always-running history, then the bypass line as the insert input's record; `twLiveInputHistory` reads it. The material domain is present; no material reader yet. **Depends on QBX-493 merged.** | New: unit tests of the record (stream read equals `runDelayLine()` sample for sample, including the crossfade and fade-in; the timeline zeroed at a reposition; carry by identity). Keeps: QBX-452/442 gates, QBX-493's gates, the D12 crossfade gates, the pinned baseline. | (a) read by material instead of stream: the lag-move cells and the equality test fail; (b) drop the fade-in below `validFrom`: QBX-493's no-hole gate and O6's test fail; (c) carry by plan index instead of identity: the carry tests fail. | `twliveplan.h:369-403` (DelayLine prose); plan 60 §3.4 dated correction; playback inv. 24's sentence on `timeline`. | ~800-1200 |
| **M4b** | **The skipped range of a shrink keeps its material** (§3.2, A5). **Behaviour change**, small. Depends on M0 (the pinned cell), not on M4. Run first on main to confirm the stale read the code shows. Then a shrink within `catchUpLive()`'s gap bound brings the generator through the skipped range with `bringForward_()`, writing the history, instead of discarding a catch-up's output; beyond the bound, today's `histFrom_ = need0` path stays. | New: the pinned cell flips; a `playback_test` unit case (shrink by S, then grow by more than S within 1 s, during a re-chase): the replay plays the real material of the skipped range, matching a reference render frame for frame, with no stale frame and no added `missingFrames`; the generator's run after the shrink matches today's within the step bound (a block-size-dependent plugin may differ, measured and stated). Keeps: QBX-486/488/490/492 gates. | (a) leave `histFrom_` and the ring as they are: the unit case reads stale frames and fails; (b) render through the range without writing the history: the same; (c) ignore the gap bound: a long skip renders past `maxGap` on the worker, and the bound case fails. | Inv. 36 (b) / inv. 29's QBX-492 correction: one sentence on a shrink then grow. | ~150-300 |
| **M5** | **The generator history onto the record**, with the material reader: `hist_` and the taps (QBX-490/492) become the generator's own-output record (material domain, written in material order as today); `histFrom_` becomes `floor` (after M4b the history is contiguous, so there is no gap). `rampFrom_`, `xOld_`/`xDone_` and `glagDone_` stay with the job's seam assembly (§3.2, N3). Bit-identical to M4b. **Depends on M4b.** | Keeps: QBX-486/488/490/492 gates, `live_arrival_lag_grow`, `live_arrival_second_arm`, the pinned baseline; `missingFrames`/`heldFrames` unchanged. New: unit tests of the material read (missing below `floor` and at the frontier; a grow reads history once, nothing written twice). | (a) write from the pump while the job owns it: P1/O3 fail; (b) drop the 1 s capacity floor: QBX-490's repeat gate fails; (c) write the bring-forward's frames at the wrong material index: M4b's unit case fails. | Inv. 29 (QBX-492 correction) and 36 (b) wording on "a 1 s history"; `twlivejoin.h:160-210` comments. | ~700-1200 |
| **M6** | **Rendered-ahead buffers as records**: the join root and tail buffers (sums, stream), and the re-chase buffer as its OWN stream record of the assembled output (replay, seam crossfade and fade-in still made by the job, §3.2 N3), each written ahead with a frontier. The join → tail hand-over (inv. 35/36) passes a record. | Keeps: QBX-454 (bit-identical through the hand-back), QBX-481/485/487 seek/wrap gates, inv. 35/36 gates, `live_disarm_mid_rechase`, the pinned baseline. | (a) read at/after the frontier: QBX-454 (1) fails; (b) hand the tail a record shifted by a block: P4 fails; (c) move the seam crossfade to the reader: the A9-class fade-state gates (`CONTRACT.md:2000-2004`, (C2)) fail. | Inv. 22 (the buffer paragraph), 29, 35, 36. | ~1000-1800 |
| **M7** | **One worker job** (§3.3): `twLiveTail` and `twLiveJoin` merged into `twLiveJob` with, per member, a release position, a deadline (O9's, per direction, for accounting only), the resources it holds, and its direction, plus M3's hand-in and M3's pick rule unchanged; it owns the capacity-miss counter M9's entry needs (§3.6). Two worker threads stay. | Keeps: every live gate, the pinned baseline; adds the chosen triples nightly. Monitor-side cells: `live_*` qxa only. | (a) a direction change that re-chases: the re-chase count gate fails; (b) a Departing member left as Arriving: the claim never comes and the tail cells fail. | Inv. 22 "BUILT TO BE REUSED" (done), invs. 29, 31, 33-36 consolidated into one job rule plus the direction table; the `twlivetail.h`/`twlivejoin.h` class headers. | ~1500-2500 (net negative) |
| **M8** | **Consolidation**: the pairwise invariants 31-36 rewritten as consequences of O1-O10 plus the job directions; every NOT COVERED item is either a passing sweep cell, a ticketed failing cell, a monitor-side cell covered by `live_*`, or a §7 entry. | Keeps: everything. New: a check that every NOT COVERED item in `playback/CONTRACT.md` names one of those. | The new check: delete one cell id and watch it fail. | `playback/CONTRACT.md` invs. 22-36. | ~300-600, mostly prose |
| **M9** | **A worker pool, if measured** (§3.6). Depends on M7. **Entry criterion**: a REAL-clock measurement (the threaded nightly subset, or a `live_*` case with real plugins; the virtual-clock sweep charges invented costs and cannot show this) in which M7's counter reports capacity misses (a member ready, resources free, while the worker ran a disjoint member), not only resource misses. Without that, M9 is not started. Design constraints: partitioned by resource, so a processor's blocks run on one worker at a time in material order; the workers are live threads (`markLiveThread()`, the worker loop at `twlivetail.cc:822`, the stepping seam at `:800`); the frozen pool stays separate. | New: the same cells with the capacity misses gone. Keeps: P1 and P5 unchanged, the pinned baseline otherwise. | (a) let two workers render one processor: P1 fails; (b) start a pool thread without `markLiveThread()`: the ownership guard refuses its renders and the cells fail. | Inv. 22/29's worker sentences; `twlivetail.h`'s worker header. | unknown until measured |

**Placement of the two decided tickets.**

- **QBX-493** (A2) is in flight as its own fix and lands before M4,
  independently of M0-M3. If it lands after M0, its PR updates the sweep
  baseline for the cells it fixes (arm of the first latent track, any
  alignDelay grow), and says so. M4 then re-expresses its always-running line
  as the first record, stream-read, without changing behaviour.
- **QBX-494** (A3) is **M3**, designed in §3.5. It comes after M2 so that its
  new edge (Pump → a running Job, member by member) is an ownership transfer
  and not a third mask case (A1). It comes before the records because its
  member hand-in is what M7 carries over. *(The first draft justified this
  placement by saying the join already added members for QBX-492's new
  children. It does not (F1). The placement stands on the reasons above,
  and the milestone is larger than first estimated.)*

**Corrections from the build of M2 (QBX-500, 2026-12-29).**

- **The carry is not a plain `mayRender()`.** At a hand-off plan the tail is
  still Pending and its members are already Tail in the table, yet their
  lines and frozen offsets must be carried (the worker continues them, inv.
  22). O2's carry is therefore "the pump's own, or a member of a tail that
  does not run yet" (`carries_()`), stated in inv. 43 as the rule's one
  exception.
- **Not every `masked()` read was ownership.** Besides the membership reads
  §3.1 names, these stay membership (`isTailMember()` / `isJobMember()`):
  the kept-mapping map (`adoptedMap_`: a job's tracks belong in it, a
  departing member's never), the flux and a masked output (which block
  stands in), `workerOwnsLine()` (it judges a SOURCE plan the table does not
  index), the tail's restart on the pump (the tail's own members),
  `adoptJoin()`'s mapping (it runs before the table is remapped onto the new
  plan), and the hand-back's line carry and post-fade. The gate pins their
  count rather than forbidding them (`tools/check_live_ownership.py`).
- **`joinPumpOwns()` had no "pump half" to keep apart**: the only caller was
  the pump's wait at a job's first block. It is replaced whole by a table
  read (`jobPartOnPump_()`); `rootOwner_` / `rechaseOwner_` stay the job's
  own bookkeeping for the tail's hand-over.
- **Bit-identity was checked site by site**: a build ran every converted
  read beside its old mask expression and aborted on a difference; the
  sweep, `playback_test` and the live qxa cases ran on it with none.
- **A state the masks already got wrong**: a job cancelled AT an adoption
  (`adoptJoin()`'s `!ok`) leaves its tracks unmasked, so the table says Pump
  for them while the worker may still be inside a block (M1's
  `ownerPredicateConflicts()` counts it; 0 in every cell and case). M2 keeps
  that behaviour (O5), including the one place main guarded it: the
  adoption's moved-mapping scan still skips such a processor without its
  lock (`joinCancelled_ && isJobProcessor_()`). M3's take-over of a
  cancelled job's tracks (§3.5) is where the state is decided.
  (Correction 2026-12-30, QBX-501: decided - see M3's corrections below.)

**Corrections from the build of M3 (QBX-501, 2026-12-30).**

- **The state set is four, not six.** A member is Pending (handed in, not
  claimed), Running, Complete or Cancelled; "HandedBack" and "Dropped" are
  the pump's bookkeeping (`JoinMember::done`, a part's owner) rather than
  states the worker reads.
- **The cancelled-at-adoption state is explicit.** A cancelled member's
  tracks stay masked and the job's in the table until its worker lets go
  (`maskCancelled_()`); the moved-mapping scan's `isJobProcessor_()` skip is
  gone (the checker's pin 3 -> 2). Option (ii) is what was built: an arrival
  in the window takes the tracks over in a NEW job (the old one's worker
  may be inside its last block) and the worker forgets them at the new
  member's first step.
- **The pump must not ask a member's processor anything, not even while
  choosing candidates.** The first build's candidate scan asked
  `isGenerator()` of a member's re-chased generator before seeing it was
  not the pump's (the sweep's P5, "method 6 owned by join", in the
  `rechased.*` cells); it now checks `mayRender()` first, and a carried
  member's facts come from `twLiveJoin::Known`, read when that member was
  built.
- **The tail must wait for a Pending member as for a running one.** The
  first build's `twLiveTail` treated anything but Running as finished and
  handed a departing track over at once (`LATE`), while the worker would
  later claim the member and render the same processor: found by the unit
  gate's (8), not by the sweep (whose `departing.*` cells never disarm a
  member still in the slot).
- **The sweep moved beyond the arm x Job-arriving cells.** The pinned arm
  cells (`arriving.*.arm`, `rechased.*.arm`) were already passing on M2, so
  none of them flips; instead seven CANCELLED cells move, P4 5802 / 5682 ->
  0: `arriving.cancelled.{arm,laggrow,lagshrink}`,
  `rechased.cancelled.{arm,laggrow,lagshrink,shrinkgrow}` - the take-over
  (and the explicit cancelled state) keeps the cancelled member's tracks off
  the pump. What the arm cells could not show (on M2 the second arrival was
  chased on the pump without a miss in the stepped sweep) is now held
  directly: P6, the arm's track first rendered by the join worker.
- **The qxa extended is `live_arrival_top_second_arm`, not
  `live_arrival_second_arm`**: the latter's second arrival is a new child
  under an arriving folder, which stays the pump's (QBX-492's rule, kept by
  this milestone).
- **A combined member renders all its tracks in one step**, so a heavy
  combined member can give up its bound where two members would not (inv.
  29 NOT COVERED).

**Corrections from the build of M4 (QBX-502, 2026-12-30).**

- **A line is a record plus its tap.** `twLivePlan::DelayLine` is now a
  `twLiveOutputRecord` (the frames, by stream index, and the ring's one
  owner) and a `twLiveStreamTap` (the delay, the D12 crossfade, the fade-in
  after `validFrom`): the tap is the reader's state, so a record could have
  several readers later without moving fade state between them (§3.2 N3).
  The record's `held()` is what `history` was; `write` is `frontier % cap`.
  The ring pool moved to the record's header with it.
- **A carry continues the stream at the same indices.** The struct sketch in
  §3.2 has no rule for an adoption; as built, the next plan's record takes
  `frontier` (and `floor` h frames below it) from the one it continues, so a
  stream's index runs on across a plan change; a carry from nothing leaves
  the record empty at its own frontier. The swap still moves the ring; the
  copy writes each frame to the same index in the new ring.
- **Arm (b) does not fail QBX-493's no-hole gate.** That case's grows stay
  inside the 4 s history, so no fade-in runs there; the arm fails M10's
  "a new line with no history fades out, is silent, then fades in" and
  QBX-502 (R) instead (playback inv. 46). The zeroing of `timeline` at a
  seek, which inv. 24 recorded as ungated, now has a direct check (QBX-442
  (3)).
- **Arm (a) is read through the material domain's read**, `readMaterial()`
  at the tap's index (the missing rule only, no crossfade, no fade-in): the
  23 `aligngrow`/`alignshrink` sweep cells and the equality test fail.
- **No forward references to flip**: `git grep -E "until M4|\(M4\)|M4's"`
  finds none that names this plan's M4.

**Corrections from the build of M4b (QBX-503, 2026-12-30).**

- **The stale read, run on main (ba9c7477).** The pinned cell is
  `rechased.complete.shrinkgrow` (P3=2 P4=1): its heavy track had 2400 more
  absent frames than `rechased.complete.lagshrink` (miss 12521 against
  10121), exactly the shrink's S, with a step into and out of that hole. The
  job was younger than the 1 s history, so the grow replayed ring indices
  never written (zeros). The new `playback_test` case "QBX-503" showed both
  forms on main against a reference render: (A) the 2400 replayed frames
  silent, and (A2), shrinking 60 blocks after the chase, the material of one
  ring length earlier; `missingFrames()` 0 in both (the hole was not even
  counted). With the fix the cell reads P3=0 P4=1 (P4=1 is the shrink's own
  seam, D5, as in `.lagshrink`), re-pinned; no other cell of the 134 moved.
- **"`catchUpLive()`'s gap bound" is its whole acceptance test.** The join
  passes `maxGap` = the skip itself (`need0 - mat_`), so the bound decides
  nothing by size there: the catch-up declines only when the slot's run is
  not where the job says (forgotten continuity, not live-owned, another
  rate, off a live thread). As built, `catchUpLiveAccepts()` is that one test
  with nothing done; within it the skip is brought forward, beyond it
  today's `histFrom_ = need0`. Arm (c) is therefore "bring forward even when
  the slot declines": the unit case's (C) (the run forgotten just before the
  shrink) then repositions the generator at the OLD material and renders
  through, and its missing count drops from 3104 to 0 - it fails there.
  A size bound (say the 1 s history) was not added: the render through
  costs what the catch-up cost, and a skip longer than the history still
  leaves a contiguous history of real material.
- **The skipped range is rendered in the slot's own chunks** (`kChunkFrames`,
  4096), not in blocks: the calls are then exactly the catch-up's
  (`runGenerator_nolock()` chunks the gap the same way), so the generator's
  run after the shrink is today's for ANY plugin. Measured with a generator
  whose state counts its `process()` calls: identical to the catch-up path
  frame for frame (case (B)); in blocks (1024, 1024, 352) it differed on every
  frame after the shrink (0.006 there). One difference remains by
  construction: `render()` collects the live event source for the skipped
  range's calls, which the catch-up never did, so a live event mapped
  before the shrink's block lands in the skipped range, not at the block's
  first frame (no gate; the window is one block per shrink).
- **No forward references to flip**: `git grep -E "until M4b|\(M4b\)|M4b's"`
  finds only this plan's own milestone prose.

**Corrections from the build of M5 (QBX-504, 2026-12-31).**

- **`mat_` became the record's `frontier`, not only `histFrom_` its
  `floor`.** After M4b the material a held generator's run has reached and
  the end of its history are the same number at every step (each render
  appends what it rendered; each jump is a restart), so the job keeps one:
  the record's frontier is the slot's continuity. The writes are the
  record's one append (`writeHistory_()`: the block render, the shrink's
  bring-forward, the arriving generators' taps), the jumps `restartAt()`,
  and `readHistory_()` is `readMaterial()` plus the job's fade-in.
- **The record borrows the job's storage** (a null `ring`, as the unit
  tests build records), not `twLiveRingPool`: the pool is taken from on the
  main thread by `finalize()`, while a join is built on the pump in the
  adoption, whose allocation it already is.
- **A negative material index is defined now.** The old ring index was
  `m % cap` cast to an unsigned, so a material position below 0 (a block
  earlier than the generator's lag) would have indexed outside the ring;
  the record's `at()` wraps it. No gate or sweep cell reaches it (the sweep
  and every `playback_test` count are unchanged).
- **Arm (a) as built.** The record is the job's member state, so the pump
  has no path to write it; "write from the pump while the job owns it" is
  the pump RENDERING the generator the job owns (its insert override read
  as the pump's, so the generator's own output is produced by a second
  writer). It fails QBX-482's "never two renderers" check and 82 other
  `playback_test` lines, and 42 sweep cells - through P5 (the pump takes
  the slot's lock) and P4, not P1, which stays 0 there (not investigated:
  the arm fails without it).
- **Arm (b)** (the history only the job's buffer) fails QBX-490's
  "never goes without" and (GC), QBX-492's and (AC), QBX-504 (F) and two
  `shrinkgrow` cells. **Arm (c)** (the bring-forward's frames written 64
  frames off their material index) fails QBX-503 (A)/(A2) and
  `rechased.complete.shrinkgrow`.
- **Bit-identity, measured.** The sweep's log is byte for byte a pre-M4b
  build's except the one cell M4b flipped (which matches its pin), with no
  re-pin (62 pass, 72 failing as pinned, 0 shadow disagreements); every
  QBX-486..503 measurement `playback_test` prints is unchanged (only
  wall-clock timings differ).
- **Forward references flipped**, each in its own commit: invs. 44, 45 and
  46, `twliverecord.h`'s domain comment and QBX-502 (M)'s comment.

**Corrections from the build of M6 (QBX-505, 2026-12-31).**

- **The stream index of a rendered-ahead record is the block's position.**
  §3.2 calls a stream index "the n-th frame the node produced"; for the
  join's root and re-chase records and the tail's record it is the
  position of the block the pump plays (the join already indexed its ring
  `pos % cap`), each run starting at the job's `want` or the tail's start.
  A tail restart begins a new run at the restart's position
  (`restartAt()`), as a material record's jump does.
- **A rendered-ahead record is read through PUBLISHED bounds.** Its writer
  (the join or tail worker, or the pump holding the tail) and its reader
  (the pump, or a tail reading a job's part) are on different threads, so
  the reader never reads the record's `floor` or `frontier`: it reads
  `readAhead()` / `heldAhead()` with the bounds the writer published after
  the frames, the job's `written()` and the tail's `startPos()` /
  `written()`, which already existed. The record's fields stay plain (an
  atomic member would make the record unmovable, and the alignment lines
  move theirs at a carry).
- **The tail's sum is assembled in a block, then written.** It used to be
  summed (and its cap faded) in place in the buffer; the record has one
  write, so the block is assembled in `blk_` (sized at `handOff()`, the
  worker state's allocation) and written - the same arithmetic, the same
  frames. A dropped re-chase (no consumer reads it) is written silent, so
  every record's frontier stays the job's.
- **Arm (a) does not fail QBX-454 (1).** Every reader already tests the
  published frontier before it reads (the pump's `pos < W`, the tail's
  `pos + n <= W`, the pump's own wait and run-out on the tail's
  `written()`), so a record that let a read reach the frontier block
  changes nothing they ask for. It fails the direct gate "QBX-505 (A)",
  added for that (the record's test is a second line), and (N)/(S).
- **Arm (b)** (the tail reads the handed records a block early) fails 8
  sweep cells on P4 (905 - 7051); `playback_test` passes it.
- **Arm (c) as built**: the job writes the replay without the seam
  crossfade, and the pump and the tail each crossfade it from the history
  with fade state of their own. It fails the direct gate "QBX-505 (C)" (the
  re-chase record holds the job's assembled seam), QBX-503 (A) and 9 sweep
  cells; not (C)/(C2), whose fade-in is the readers' own already (a seam
  made by the readers differs only when one seam spans the hand-over,
  which no gate reaches).
- **Bit-identity, measured**: the sweep's log is byte for byte 100ffd00's
  (62 pass, 72 failing as pinned, 0 shadow disagreements), with no re-pin;
  `playback_test`'s output differs from 100ffd00's only in wall-clock lines
  (the QBX-439/444 real-callback seams, QBX-287 (c)'s storm, a flip block)
  that differ by the same amounts between two runs of 100ffd00.
- **Forward references flipped**, each in its own commit: inv. 44 and
  `twliverecord.h`'s domain comment.


**Corrections from the build of M7 (QBX-506, 2026-12-31).**

- **The chosen triples and their continuous run are not in M7** (the
  author, 2026-12-31). The sweep generates pairs only (134 cells), no triple
  was ever named, and `tools/rt_runner.sh` runs only `realtime`-labelled
  cases, which the virtual-clock sweep is not. Filed as **QBX-536** (depends
  on QBX-506). M7's acceptance is every live gate green and the 134 pinned
  cells unchanged, with no re-pin.
- **One instance per worker** (the author's option A). §3.3's "a change of
  a member's direction inside one job" is read with A7's two threads: one
  `twLiveJob` instance runs on each worker - the join worker's holds the
  Arriving and Re-chased members (handed in, M3's slot), the tail worker's
  the one Departing member (built at the hand-off, re-posted as the same
  object around a restart). A direction change moves the part to the other
  worker's instance by passing its records, as inv. 36 did; the pick rule is
  unchanged within each instance, so its Departing class is reached only in
  the tail worker's.
- **The per-direction work stays in its two classes.** `twLiveTail` and
  `twLiveJoin` are now `twLiveJobMember`s (the Departing and the
  Arriving/Re-chased work); `twLiveJoinJob` and the members'
  `twLiveWorkerJob` overrides are gone, the job's scheduling is `twLiveJob`'s
  alone. Merging the two state machines' bodies (the tail's restart,
  take-back and claim holds; the join's history records, reopen and
  retarget) was not attempted: it would not be bit-identical by
  construction. So the size is not net negative: +270 lines in the
  sources (+550 / -280, most of it the job's header and the CONTRACT-style
  comments), +510 with the tests and the CONTRACT.
- **The direction is load-bearing where the table says so**: it is the pick
  rule's class (set at construction for a join member, as its class always
  was), and only a Departing member is claimed for the freeze side
  (`claimForHandBack()`) - the hand-off sets it. Arm (b) (the hand-off
  leaving it Arriving) leaves every `released.*` / `takenback.*` sweep cell
  unreached (29 cells, 16 failing as listed), 9 `playback_test` lines
  (QBX-481/485/487) and `live_disarm_mid_rechase`, `live_handback_no_doubling`,
  `live_handback_seek_restart`, `live_handback_wrap_claim` failing. Arm (a)
  (the hand-over at the job's frontier forgetting the generator's run, as a
  re-chase would) fails QBX-488's "each processor is chased ONCE, by the
  job" (14 `playback_test` lines); the sweep's pins hold under it.
- **The capacity-miss account** (the author's definition, 2026-12-31):
  counted on the pump at its existing late points - an arrival or a
  re-chase first heard past its deadline, a join handed back past its
  frontier, a tail's run-out or starved block - and split by the worker's
  stamp. A tail's WAIT is not a late point (it is before the deadline, O9).
  A re-chase's deadline is inv. 33's bound's fixed part (`want` + the
  margin), not its chase. Exposed as `jobCapacityMisses=` /
  `jobResourceMisses=` (docs/ACTIONS.md). Gated directly ("QBX-506" (P),
  (S), (A), (F); QBX-501 (0) a capacity miss, (6) a resource miss); an arm
  that drops the stamp fails (S), (A) and (0).
- **Bit-identity, measured**: the sweep's log is byte for byte 71161f9d's
  (62 pass, 72 failing as pinned, 0 shadow disagreements), with no re-pin;
  `playback_test`'s output differs only in wall-clock lines (a steady loop's
  pass count, QBX-287 (c)'s storm, a T4 pull count).
- **No forward references to flip**: `git grep -E "until M7|\(M7\)|M7's"`
  finds none that names this plan's M7.

**Corrections from the build of M8 (QBX-507, 2027-01-01).**

- **The register covers invs. 22-46 only** (the author): the NOT COVERED
  items of invs. 1-21 predate this plan and are not live-transition items.
- **Four labels, tightened, and no fifth** (the author, on a Fable review):
  a `playback_test` unit case and a ticket without a cell are not labels,
  because neither can be resolved by a checker beyond its spelling. A gap
  owed a gate is a §7 `gate-owed-*` entry naming its ticket (QBX-538,
  QBX-540, QBX-541, QBX-542, filed for it); U1 got its ticket (QBX-539) and
  is a failing-cell label. The §7 entries M8 added are listed under §7,
  each with its `s7:` anchor, for the author's signature.
  CORRECTION (QBX-540, 2027-01-01): `s7:gate-owed-takeback` is paid and
  gone. Inv. 34 (1) and (6) moved to `s7:takeback-unit-only` (stepped
  `playback_test` cases (8u), (11a), (11b); O7's sweep cell does not reach
  them, the reasons in inv. 34), and (4) to `qxa
  live_takeback_inflight_freeze`.
  CORRECTION (QBX-541, 2027-01-02): `s7:gate-owed-departing-frozen-inputs`
  is paid and gone - inv. 22's NC-22.4 is the cell `frozen.steady.disarm`;
  inv. 29's NC-29.4 (`full()`) is the cell `full.steady.arm`. NC-29.7 (the
  unmasked cancelled processor on the output track) stays with
  `s7:capacity-and-combine`: its sweep cell shows two renderers (§7).
  CORRECTION (QBX-546, 2027-01-02): NC-29.7 leaves
  `s7:capacity-and-combine`. Confirmed in the product first (describe()'s
  `ownerConflicts=` 13-19 on main 7299c476, 3/3), then fixed per O1/O2: a
  plan that puts a cancelled member's processor on a track the pump renders
  and the member's mask cannot take (the output track) WAITS to be adopted
  until the member's worker lets go, its kept reposition with it (playback
  inv. 29). Its label is `qxa live_join_cancelled_to_master`: the sweep cell
  `arriving.cancelled.tooutput` is pinned at P1=0 but keeps D3's P2=1000
  P3=1 like every `arriving.cancelled` cell, and D3 has no ticket, so it is
  not a passing `cell` label.
  CORRECTION (QBX-513, 2027-01-02): D3 is WITHDRAWN, a fixture artefact,
  as D1 was the model's. The sweep's plans set lags and alignments by hand
  and never ran `computeLatency()`, so lat's `ownLatency` was 0 and the
  pump's pre-roll (playback inv. 24: own + alignDelay) left LatFx's 1000
  frames out at every reposition; where heavy's chase was on the pump the
  hole fell in a pump-class block, in the cancelled and forced-timeout
  cells it counted (P2=1000 P3=1). Measured in the product first:
  `live_join_cancelled_staying_latent` (main d86966d8, 3/3) has no hole,
  and the log shows the staying chain pre-rolled over [want - own, want)
  at the cancelling seek. The fixture now sets lat's `ownLatency`; 25
  cells re-pinned (P2 and P3 cleared, P4 unchanged), twelve passing: 141
  cells, 80 pass, 61 fail. NC-22.2 and NC-35.1 become `cell` labels
  (`departing.inblock.seek.timeout`, `rechased.cancelled.disarm`), and
  `arriving.cancelled.tooutput` passes. Sabotaged (the pre-roll need
  without `ownLatency`): the 25 cells measure the old signature again -
  before the fix the sweep could not see that term at all. A hole at a
  seek target shorter than one callback (1024 frames) is never heard
  (the RT adopts the seek run one callback past the target), so the qxa's
  latency is 4000; at 1000 it passed with the term removed.
- **Tags, not prose parsing.** The M0 row's "each item gains its sweep cell
  id" was done by `SWEPT` paragraphs, which a checker cannot tie to an
  item; every item now carries `[NC-<inv>.<n>]` and one register row
  (`playback/CONTRACT.md`, after inv. 46). Items that were definitions or
  statements of design (inv. 29's re-chase deadline, inv. 33's re-chased
  effect, inv. 38's two, inv. 44's) read BY DEFINITION / BY DESIGN, and
  items a later ticket covered moved into their correction notes. 55 items:
  1 passing cell, 5 failing cells, 4 qxa cases, 45 §7 entries (6 gate owed).
- **Sabotaged**: a cell id deleted from `live_sweep_baseline.inc`
  (`arriving.posted.aligngrow`) and a cell the sweep cannot generate
  (`released.steady.jump`) each fail `tools/check_not_covered.py`; so do a
  dropped inline tag, a missing qxa, a failing label on a passing cell and
  a gate-owed §7 entry with its ticket removed.

---

## 9. Questions (all answered by the author, 2026-12-28)

Every question this plan raised is answered. The answers are decisions in
§2 (A5-A7), and the rejected options are listed in §2.1.

1. **Do failing baseline cells block a milestone?** ANSWERED (A7): no. A
   failing cell is pinned with a ticket, and a representation milestone
   leaves it unchanged (O5). A cell that fails P1 on main is a race and is
   fixed or excluded with its ticket before M2, not pinned.
2. **How large is a record, and should an alignment line ever read by
   material?** ANSWERED (A7): lines are read by stream, as today. The
   alignment record takes QBX-493's bound, and a generator's own-output
   record keeps QBX-490's 1 s. A material read beyond either is reported
   missing and counted. Memory is about 0.4 MB per stereo second at 48 kHz
   per node. There is no material-indexed alignment line now.
3. **Does the Freeze edge move into the transfer function?** ANSWERED (A7):
   no. `SLiveMonitor` stays the only writer of `liveOwned` (arm, claim and
   take-back), and the pump's table mirrors those edges (§3.1, T2).
4. **Owner granularity.** ANSWERED (A7): one owner per TRACK, covering its
   processors, delay lines, held frozen pages and scratch, plus a per-insert
   override for the re-chased generator.
5. **Two workers or one after M7?** ANSWERED (A7): keep two, because merging
   them would serialise a tail behind a chase.
6. **Should the sweep run in every `ctest`?** ANSWERED (A7): all reachable
   pairs run in `ctest` if the family stays under about 60 s on the CI box;
   chosen triples and a small threaded subset under load run nightly (T7).
7. **After a lag shrink inside a re-chase, what fills the skipped range in
   the history?** ANSWERED (A5, `rechase-shrink-skipped-material-kept`):
   keep the material. The job brings the generator through the range with
   `bringForward_()` (`twlivejoin.cc:226-248`), which costs the same render
   as `catchUpLive()` plus one copy per block on the worker. `catchUpLive()`'s
   gap bound (`twpluginslotproc.cc:1532`) is kept, and beyond it
   `histFrom_ = need0` handles the skip as now. A block-size-dependent
   plugin may produce slightly different samples after the shrink; M4b
   measures that.
8. **M3: what happens to a cancelled join's tracks when a new arrival lands
   in its last block?** ANSWERED (A6, `cancelled-join-tracks-taken-over-by-new-join`):
   the new join takes them over (§3.5).

---

## 10. Relation to other work

- **Plan 60** (PDC) built D, the delay lines and the runtime flips this plan
  restructures. Its decisions stand. M4 adds a dated correction to its §3.4.
- **QBX-453** built the virtual clock and the heavy fixture the sweep runs on.
- **QBX-454 / QBX-460** built the tail and the join on `twLiveWorkerJob`; M7
  finishes what inv. 22's "BUILT TO BE REUSED" began. QBX-454 gate (5)'s
  model freeze renderer is reused by the sweep.
- **QBX-490 / QBX-492** built the one material-indexed buffer; M5 makes its
  missing-material logic a property of the record (M4b, M5).
- **QBX-493** (in flight) is the first record instance (A2); **QBX-494** is M3
  (A3, §3.5).
- **Shell inv. 97 item 3 and 104** (the ring/root epoch protocol, the arm
  order) are unchanged; the claim and the take-back stay the monitor's.

---

## 11. Review of the first draft (2026-12-28) and what changed

An independent review of `136023e7` came back RED with ten findings. It
confirmed the counts in §1.7 and §1.9 and every other `file:line` it checked.
Each finding was re-checked against the code; all ten hold and are resolved:

- **F1** (M3 rested on a false claim about `joinNewChildren()`): corrected in
  §8; §3.5 designs M3 (second member set with its own plan, hand-in at a step
  boundary, joined vs queued made measurable); re-estimated at 1500-2500.
- **F2** (owner table indexed by plan slot, read by workers on older plans):
  keyed by track key and processor pointer, fixed-capacity, packed atomic;
  workers never read it (§3.1, T13). *(Superseded in round 2, N4: the table
  is pump-only, indexed by the pump's adopted plan and remapped by identity
  at adoption.)*
- **F3** (per-processor ownership cannot express a track without inserts):
  one owner per track plus a per-insert override (§3.1, Q4).
- **F4** (`transfer()` is not pump-only; the take-back edge was missing; the
  claim holds were mistaken for ownership): an edge table with the writing
  thread and the ordering; the table mirrors, the authority stays; the
  take-back edge added; the claim holds left out of M2 (§3.1, §1.7, M2).
- **F5** (a material-indexed line is not bit-identical; the record could not
  represent a lag move): records are stream-indexed with a segment table (revised in round 2, N2);
  material reads only for single-lag nodes, with overlap and hole semantics;
  sums stream-only; a material-indexed alignment line was an open behaviour
  question (§3.2, O4, Q2, M4, M5).
- **F6** (thread ids mean nothing in the stepped harness; a hook in
  `renderLiveTrack()` misses chase, catch-up, fade-out, solo re-chase and
  freeze renders; "two renderers in a block" false-fails inv. 33): the
  observer sits in `twPluginSlotProcessor` with roles, and P1 is judged over
  ownership intervals in call order (§3.4, §5).
- **F7** ("inside a block" unreachable when stepped; the Freeze states live in
  `SLiveMonitor`): a mid-render callback; a model monitor and QBX-454's model
  freeze renderer; monitor-ordering cells declared `live_*`-only and outside
  the pinned baseline (§3.4, M2, M7).
- **F8** (the M2 grep gate forbade membership reads): membership is separated
  from ownership and renamed; the gate checks ownership reads only (§3.1, §5,
  M2).
- **F9** (a material ramp trips the step bound; P5 named no gate): QBX-490's
  `1e-5 x (material mod 500)` tag; P5 dropped (§3.4, T10, §7).
- **F10** (T4 cited `twlivepump.cc:2232` as preparation ahead; it is an
  allocation at adoption): T4 restates inv. 15, steady state only, and says
  nothing stricter is promised.

### 11.1 Round 2 (review of `21b32f56`)

The second review found F1-F10 fixed, and checked M4's stream equality, the
edge/thread table and the model monitor's scope as sound. It raised five new
findings in the new text. Each was re-checked against the code; all five hold
and are resolved:

- **N1** (the mid-render callback re-entered the pump on the worker's
  thread): the worker now PARKS in the hook, and the pump's wake runs on a
  real second thread with a 2 s limit, as the QBX-486 gate does. The park
  ends when the wake returns or reports itself blocked on the worker. The
  role tag is scoped. New M0 sabotage arm (f) (§3.4, §5).
- **N2** (the segment table modelled overlaps that never occur): the
  generator history is written and read in MATERIAL order, as it is today
  (`twlivejoin.cc:243`). A grow replays from the history and renders nothing
  twice, so only "missing" is defined. Older/Newer, the overlap test and M5's
  old arm (b) are removed. The skipped range after a shrink, where today's
  code reads stale ring frames (`twlivejoin.cc:328-332`, `readHistory_()`;
  read from the code, not run), becomes a gap (superseded in round 3: Q7 option A keeps the material). That is a behaviour change,
  so it gets its own milestone, M4b: pinned in M0, confirmed by a run, then
  flipped, with the author asked in Q7. M5 is bit-identical to M4b.
- **N3** (the re-chase buffer merged with the history would move seam
  assembly to the readers): the re-chase buffer stays a stream record of its
  own, holding the ASSEMBLED output; the job keeps assembling. New M6 arm (c)
  (§3.2, M6).
- **N4** (key 0 is "no identity" and common in the tests): the table is
  indexed by the pump's adopted plan and remapped at adoption by identity:
  the key if non-zero, else the first insert (today's `adoptJoin()` rule).
  A track with neither starts at Pump unless it is a job member, as today.
  `finalize()` checks uniqueness. Keys are not made mandatory (§3.1).
- **N5** (no full or cancel rule for the hand-in slot; the `rootOwner_` claim
  was wrong; per-member state was missing): an unclaimed member is the
  pump's. A third arrival is combined into an unclaimed member, or published
  as its own member if the worker has claimed the second. A cancel reclaims
  and frees the slot's member. The `rootOwner_` claim is corrected (it means
  "tail plays" or "dropped"). §3.5 lists the new per-member state, the
  per-member read rule, the aggregate job state, and the tail addressing
  entries as (member, entry). M3 is re-estimated at 2000-3000 lines, with
  new gates and arms (d) and (e).

### 11.2 Round 3 (review of `4a3d1417`)

The third review found N1-N5 fixed. It confirmed the stale-history defect
from the code (still unrun; M4b runs it first), found M4b's order sound, the
two-domain record sound, and no race or ABA in the slot CAS. It raised two
findings and a view on Q7, all checked against the code:

- **R1** ("both outcomes are deterministic" was false after a release on
  "blocked", because `pumpTake()` and `waitIdle()` time out on the wall
  clock): under the sweep's seam those budgets run on the virtual clock (superseded in round 4, S2: unbounded instead), so
  waits end only when `busy_` clears. The timeout paths get cells of their
  own, and the 2 s hang limit is the only real-time bound. Inv. 35's
  deferral moved from "blocked" to "the wake returned" (§3.4).
- **R2** (no rule for a hand-in after the worker has let a Complete job go,
  nor for a cancelled job's last block in flight): publishing re-posts the
  job, reopening it if Complete (`reopen()` plus `post()`, with `postSeq_`
  closing the race). A refused reopen, or a cancelled job, gets the member
  posted as a NEW job that the worker takes after the old job's last block;
  never the pump. M3 gains both gates and arms (f) and (g). The pump-side
  reclaim is a plain `exchange(nullptr)`, as suggested (§3.5).
- **Q7**: both options are stated with the reviewer's argument. The
  recommendation changed to A (keep the material through `bringForward_()`),
  so the record has no gap list, and M4b, M5, O4 and O6 follow.

### 11.3 Round 4 (review of `9fee2d98`)

R2's Complete path was found fixed, and option A's knock-on edits
consistent. Two findings, both confirmed in the code and resolved:

- **S1** (the cancelled-job rule claimed the two jobs share no processor,
  but `decideJoin()` would pick the cancelled job's own tracks again once
  the one-job guard at `twlivepump.cc:2035` is gone, and the pump's join
  state is single-job): §3.5 now states both options. (i) excludes the
  cancelled job's tracks; they return to the pump as today. (ii), the
  recommendation, has the new job take them over and the old job never
  release them, with reasons drawn from A3 and
  `second-arrival-joins-running-join`. New pump state (`cancelledJoin_`,
  `cancelledMask_`), a gate where the new arrival's adoption lands while
  those tracks are still masked, and arm (h) are added to M3.
- **S2** (the virtual clock does advance during a step, since `HeavyGen`
  charges it): under the sweep's seam the two budgets are simply unbounded,
  and the timeout cells force expiry with a test switch (§3.4).

### 11.4 Round 5 (review of `f9dd2c64`)

S1 and S2 were found fixed. One finding plus a note, both confirmed in the
code and resolved:

- **T1** (building the take-over job would call locking slot methods,
  `isGenerator()` and `forgetContinuity()`, on processors the cancelled
  job's worker may still hold for a whole chase): §3.5 now has the pump ask
  no locking question for taken-over tracks. It reads the cancelled job's
  lock-free lists instead. The forget moves to the new job's first step,
  and the taken-over tracks are fresh arrivals there. M3 gains the
  wake-never-blocked and reset-once checks on the take-over cell, and arms
  (i) and (j).
- **Note**: a join cancelled with no new arrival still goes back to the pump
  for a synchronous chase. This is now stated as deliberately out of M3
  (§3.5, §7). The loose "renders no block after the post" wording is now
  precise: the in-flight block finishes, and no further block starts.

### 11.5 Round 6 (review of `f3d2cfa5`)

T1 was found fixed and the design sound. Two text findings, both confirmed
in the code and fixed:

- **U1** (the list of locking calls was incomplete): §3.5 now names
  `isGenerator()` in the re-chase scan (`twlivepump.cc:2098`), `isGenerator()`
  and `channelCount()` in the `twLiveJoin` constructor
  (`twlivejoin.cc:59, 74-78`), `channelCount()` at `twlivepump.cc:2150`, and
  `renderLiveFadeOut()` at the post (`:2169`), which is SKIPPED for a
  taken-over re-chased generator. It adds a read accessor for the arrival
  list (today only `arrivals()`, a count), and says that `joinHolds()` and
  `rechaseHeld()` consult `cancelledJoin_` too.
- **U2** (stale text): O3 now reads "below its frontier"; the M1 row now
  describes the plan-indexed table remapped by identity; T13 now says the
  table is pump-only and plan-indexed and only identities cross parties;
  §11's F2 note is marked superseded by N4; O6 and §3.2 no longer attach
  A2's old tap to a material read.

### 11.6 Round 7 and the author's answers

Round 7 (review of `89de5eff`) was GREEN. The author then answered every open
question on 2026-12-28. Q7 is option A (A5), the cancelled-join case is
option (ii) (A6), and Q1-Q6 are accepted as recommended (A7). The answers are
recorded in §2 and §9, and the rejected options in §2.1. No design changed.

### 11.7 The scheduling model (author's request, 2026-12-28)

The author asked whether real-time scheduling (prioritised, deadline-scheduled
task queues, a generalised worker on several threads) should be the target
abstraction, and asked for an independent review of how far it helps name the
real limits: a limited number of threads, and resources that cannot be
parallelised (plugin instances, audio input). The verdict was "(ii)
narrow": the vocabulary shapes M1-M7's interfaces now, and a pool comes only
later and only on measurement. The author adopted it and confirmed the
overload order. This revision adds:

- §3.6, with the task, resource, blocking-rule and overload tables;
  anticipative versus real-time-only work; critical-path bounds; and what does
  NOT apply;
- O8-O10, and sweep properties P5 (the number reused deliberately) and P6;
- the vocabulary in M1, M2, M3 and M7, and the new M9 with an entry criterion;
- A8 in §2; priority inheritance/SRP and a shared `CaptureRevalidator` pool as
  rejected alternatives in §2.1; the §7 entries.

Each code claim was re-checked at `e866623b`. One small correction to the
brief: `twpluginslotproc.cc:1007` is the main thread's latency poll
(try-lock). The freeze path's counted refusal is the ownership guard at
`:2036-2042`. Both are cited as such.

### 11.8 Round 8 (review of `5e9ecd0f`)

The reviewer found every new citation sound and no implied schedulability
guarantee, with two nits and six soundness findings. Each was checked
against `e866623b` and held.

- **Nits.** The pump's deadline in §3.6's task table is the block's start (a
  block is dead only when the clock's next frame is past it,
  `twlivepump.cc:535-537`); the lead is slack. M9 cites `markLiveThread()` at
  `twlivetail.cc:822` (the loop) and `:800` (the stepping seam), not `:821`.
- **V1.** O10 and §3.6 now scope the overload order to worker lateness. A
  block the pump misses is a separate counted pump-class miss, allowed where
  the cell charges the pump; P6 names the class. The author's convention
  `live-overload-order-scope` records it, consistent with `0cbaae74`.
- **V2.** O9 defines a miss: deadline per direction (arrival `want`,
  re-chase inv. 33's bound, tail the pump's read position); tag absent at
  P4's tap; fades counted apart; one observation point at what the RT
  consumed; attribution by the track's role in the cell.
- **V3.** The pick rule is stated once, in M3 (O10 class, then the current,
  re-targeted hand-back target). M7 adds fields only. "Resources free" reads
  ownership and the claim holds, never a slot try-lock.
- **V4.** The blocking rule is narrowed to worker-side holders. §7 lists the
  four main-thread plain lockers (`twpluginslotproc.cc:262, 430, 1060,
  1096`) as a known blocking term, ticket QBX-496.
- **V5.** M1's seam joins M0's (processor, role, method) observer log against
  the owner table per block, widened to the non-advancing locking methods;
  `decideJoin`'s calls are noted as Pump-owned.
- **V6.** M9's entry needs a real-clock measurement and M7's counter
  (ready, resources free, worker on a disjoint member = capacity miss;
  otherwise resource miss).

### 11.9 Round 9 (review of `2d25253d`)

- **W1.** The within-class pick rule cited a mechanism that does not exist:
  `joinLate_` is only a counter bumped at a late hand-back
  (`twlivepump.cc:2861-2863`), `want` never moves after a miss, and
  `retargetRechase()`/`retargetArrival()` (`twlivejoin.cc:171, 185`) change a
  lag, not the target. With `want` unmoved the first arrival would always
  win, contradicting §3.5's interleaving and failing M3's gate. Resolved
  (reviewer's decision, consistent with A3; no new author rule): within a
  class, round-robin among the ready members. Stated identically in §3.5 and
  M3; the `joinLate` reference is gone; M7's deadline field is for O9's
  accounting only. "Least remaining distance first" and earliest `want` are
  listed as rejected in §2.1.
- **Note.** §5 now says the tap's frames are keyed by blocks committed and
  consumed, so frames of a dead block land in the pump class only.

### 11.10 Round 10 (review of `873aff95`)

- **X1.** §8's M7 row still described an EDF pick with the old deadline and
  no capacity-miss counter. It now says: a deadline (O9's, per direction,
  for accounting only), the resources, the direction, M3's hand-in and M3's
  pick rule unchanged, and the capacity-miss counter M9's entry needs. A
  grep for "earliest deadline"/EDF/"needs its frontier" finds nothing else
  outside §3.6's does-NOT-apply paragraph, §7's schedulability entry and
  this history.
- **Note.** §3.5's joined-vs-queued fixture now says the second arrival
  converges at half the worker's share under round-robin, a fixture cost
  parameter.
