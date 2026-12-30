# Proposal 60 — Plugin delay compensation

> **Status: EXECUTED (2026-12-13): every milestone M1-M12 has landed** (§8;
> M2 was QBX-400, the rest one ticket each, M12 = QBX-416). What is still not
> compensated, deliberately or not yet, is listed in the M12 correction at the
> end of §8. The plan stays in `plan/proposed/` with its corrections from the
> build, as every executed plan in this tree does.

**Ticket:** QBX-369. **Status:** PROPOSED (2026-12-09), not built. The decisions
in §2 are the author's: PDC was put in scope on 2026-12-05 (*"Please file
ticket about PDC. We will need to put it in scope now."*). The rulings D1-D10
were given on 2026-12-09. D11-D15 answer the questions the first draft of this
plan raised, and were given the same day. Each is logged in thinktank as a
stated convention on QBX-369. Written against `origin/main` `1c2e8e70`; every `file:line` below
was re-read there.

**Why.** A plugin that reports latency delays its own output by that much, and
nothing in qbx removes it: not the offline render, not playback, not the live
lane (§1.2, measured). Until now that was the standing decision (37 P9), restated
in six plans, four CONTRACTs, `docs/PROJECT_OVERVIEW.md` and `docs/ACTIONS.md`,
and every surface that shows a latency says it is not compensated. This plan
reverses 37 P9, 45's exclusion of sends, 47 D8 and 55 D10. It also lists every
sentence that has to flip when the behaviour lands (§7), because those
sentences describe what the user hears.

---

## 0. Prerequisite reading

1. `plan/proposed/37_MIDI_INSTRUMENTS_AUTOMATION.md` D4 (instrument
   continuity: reset, chase, pre-roll K, capped at 4 s) and P9.
2. `plan/proposed/21_REALTIME_DATAFLOW_INTEGRATION.md` and
   `smaragd/main/shell/CONTRACT.md` "The live lane" (inv. 11-18): the live
   plan, the pump, the ring, LinearSplit versus Closure.
3. `smaragd/main/shell/include/app/shell/srecordplacement.h` (the placement
   conversion and its sign derivation) and shell inv. 6, 19-22, 25 (meters,
   placement, `SPlayheadClock`).
4. `plan/proposed/47_SEND_ROUTING.md` D8/D9 and
   `plan/proposed/55_RETURN_TRACKS_AND_SIDECHAIN.md` D10, T9, Q1: the send
   bus, the aux tap and the key, and why a live lane feeds none of them.
5. `docs/contracts/FREEZE_PROTOCOL.md` and `twcomponent.h` (`freezePage`,
   `planPage`, `fetchInputPage`): the page graph is random access and strictly
   page-aligned today.
6. `smaragd/tw303a/plugins/CONTRACT.md` around line 1251 and
   `spluginnativeeditor.cpp:850-899`: the restart livelock and the guard that
   closed it.

---

## 1. What is true today

### 1.1 Reported everywhere, acted on nowhere

- `twPlugin::reportedLatency()` is at the ABI (`twplugin.h:71`) for all three
  formats (`twclapplugin.cc:1163`, `twvst3plugin.cc:1005`,
  `twauplugin.cc:95`). `SPluginSlot::reportedLatencyFrames()`
  (`spluginslot.cpp:857-862`) surfaces instance 0's value. The FX strip's badge
  and chain total (`splugineffectstrip.cpp:428, 579, 639, 667-680`), the native
  editor (`spluginnativeeditor.cpp:875`) and the transport readout's tooltip
  (`smainwindow.cpp:835-841`) display it.
- **`twComponent` has no latency concept.** It lives in
  `smaragd/tw303a/graph/include/tw/graph/twcomponent.h`; the ticket's
  `tw303a/components/**` does not exist. The graph is strictly page-aligned:
  `twPluginInsert::renderCore_` fetches its upstream at its own position
  (`twplugininsert.cc:233-234`), and `planPage`'s base implementation is "one
  grid-aligned dep per streaming input plug" (`twcomponent.h:710`).
- The live plan renders the same slot processors block by block
  (`twliveplan.h:93`). It sums frozen inputs at the block's own position
  (`twlivepump.cc:554-600`), and the RT adds the ring to the root page at
  `blockStart` (`twspeaker.cc:1196-1228`).
- **Device latency compensation is complete** and is the model:
  `SRecordPlacement` states one conversion with its sign derivation
  (`srecordplacement.h:9-56`), scaled from device to project frames by the
  ratio `SApplication::meterLatencyFrames()` uses (`sapplication.cpp:702-720`).
  `SPlayheadClock` (shell inv. 25) serves MIDI record and MIDI out through
  that same function. **One copy is private.** The audio recorder scales the
  device output latency itself (`saudiorecorder.cpp:425-435`), beside
  `SApplication::outputLatencyFramesProject()`.

### 1.2 The measurement (decision 2), 2026-12-08

**Every path carries an insert's latency, exactly and bit for bit; nothing
compensates.** The fixture was `tw.test.clap.gain`, patched locally so that
`TW_TESTCLAP_LATENCY=N` makes it report N through `clap.latency` and delay its
main out by exactly N frames. N = 1000, 48 kHz.

| path | harness | result, N = 1000 | control (unset) |
|---|---|---|---|
| offline `render` | dry track hard L, latent track hard R, the same stereo sawtooth at frame 48000 on both | `R[t] == L[t-1000]` across the whole file, max difference 0. Onsets 49526 and 50526 | lag 0, max difference 0 |
| playback from 0 | `toggle-playback`, `dump-playback-capture` | lag exactly 1000, max difference 0 over 195584 frames | lag 0 |
| playback from 96000 (inside page 1) | the same | lag 1000, max difference 0 | lag 0 |
| live lane | ONE armed track monitoring the paced `test_gapsaw.wav` through the insert, compared across runs (capture frame 0 is the device start, reproducible) | every onset and end +1000. The N = 1000 capture equals the unset capture shifted by 1000, max difference 0 over 431128 frames, 2 runs each | onsets identical run to run |

The strip saw what the fixture reported (`assert-plugin-strip`:
`latency=1000`, and `latency=0` unset). **Consequence:** the render needs PDC
exactly as much as the live lane (D2). No committed golden moves today,
because both in-repo fixtures report 0 by default (`twtestclap.c:1061`,
`twtestvst3.cpp:330, 1024`; `test_plugin_insert.cc:910, 1077` assert it).

**Two defects the measurement exposed, filed separately, and both FIXED on
main since:**

- **QBX-400 (#510).** An effect had no pre-roll. `twPluginSlotProcessor::render`
  reset it on a non-contiguous page and, unlike the generator half
  (`preRoll_nolock`), did not rebuild its state. A latent effect therefore
  played N frames of exact silence at the start of every page frozen out of
  order. Measured 2 of 2 runs, control 0:
  - Playing from 131072, a page start, the first 1000 frames were silent.
  - A later play from 96000 had a 1000-frame hole mid-playback at timeline
    131072.
  - The fix is D9, now plugins inv. 40: `K = min(latency, 4 s, P)` from
    `effectPreRollLength()` (`twpluginslotproc.cc:1447`), with the latency
    cached at preparation (`effectLatencyFrames()`, `twpluginslotproc.h:438`).
    It is gated by `qxa.effect_latency_preroll` and `plugins_test` "QBX-400".
    M2 is therefore done.
- **QBX-401 (#511).** Two armed audio tracks on one input device split the live
  stream between them, because each `SLiveAudioInputSource` popped the
  bridge's single-consumer live ring. Fixed by a shared fan-out
  (`qxa.monitor_shared_input`, `qxa.monitor_shared_input_resync`), so the live
  gates in §8 may arm two audio tracks.

The harness (cases, runner, analysis scripts) is recorded on QBX-369. Its
fixture patch landed on main with QBX-400 (`3c24184a`):
`TW_TESTCLAP_LATENCY=N` makes `tw.test.clap.gain` report N and delay its main
out by N. M1 turns that environment variable into a runtime parameter (D7).

---

## 2. The author's decisions (2026-12-09)

| # | Decision |
|---|---|
| D1 | **Latency lives in the RENDER GRAPH.** A `twComponent` reports its own latency. The graph aligns paths with delay lines at EVERY sum, whether qbx's own mixer sums or not. |
| D2 | **The offline render and playback need PDC.** This is a measured fact (§1.2), not a presumption. |
| D3 | **The live lane is compensated by DELAYING THE BACKING** by the live chain's latency. A **constrain** switch, while on, stops delaying the backing. It does NOT bypass plugins. Constrain is a per-user, vault-roaming work-style preference, **default OFF**. It gets a row in `sprefgroups.cpp` and in shell inv. 81's table, and a transport toggle reads the same value. |
| D4 | **The take lands where it was heard.** The backing delay D is subtracted inside `SRecordPlacement`'s one formula, with the derivation in its header. First, the recorder's private output-latency scaling (`saudiorecorder.cpp:425-435`) is merged with `SApplication::outputLatencyFramesProject()`. |
| D5 | **Sends, aux/returns and sidechain keys are compensated**, as tracks are. This reverses 47 D8, 55 D10 and 45's exclusion. |
| D6 | **The drawn playhead follows what is HEARD**: device output latency + D. Meters, MIDI out and MIDI record use the same single conversion. Shell inv. 6 changes when that milestone lands. |
| D7 | **Follow real latency changes, and only real ones.** Cache latency per slot and rebuild only on a real change; `SPluginNativeEditor::handleRestart()`'s guard moves into `SPluginSlot`. Watch slots with no open editor. Add CLAP's host latency extension and VST3 `kLatencyChanged` handling. The test fixture takes latency as a runtime parameter and re-reports it on every reset. |
| D8 | **Captures store aligned pages.** A freeze, an arrangement capture or a sampler bounce compensates its contents when it renders, stores aligned pages, and reports latency 0 to the graph outside. Latency is never carried as metadata and never compensated twice. Gate: a latent insert inside a placed arrangement. |
| D9 | **An effect is pre-rolled by its reported latency, capped at the instruments' 4 s**, on an out-of-order page. A latent effect never outputs silence at a page start. This is QBX-400's fix. |
| D10 | **Automation and the note feed follow the material.** A plugin's automation, and an instrument's note feed, are evaluated at the timeline position of the audio the plugin is processing, not at the block's engine position. |
| D11 | **The root is read ahead by its path latency.** The render, the playback readahead and RT, and every capture read a root at `P + path(root)`. Playback starts on time, and the only latency heard beyond the device is D (§3.3). |
| D12 | **A delay change while the transport runs jumps at once**, under the existing flip crossfade. This covers a change of D (arming or disarming a latent chain) and of `path(root)` (a plugin's latency changing). The backing repeats or skips the difference once. |
| D13 | **A bypassed plugin keeps its latency.** The bypass path delays its copy of the input by the cached latency, so a bypass toggle re-aligns nothing. |
| D14 | **Under constrain, live paths stay aligned with each other.** The shorter live path is delayed in the pump. Only the BACKING delay is dropped. |
| D15 | **The constrain key roams in the RECORDING group** (`Group::Recording` in `sprefgroups.cpp`, and the same row in shell inv. 81's table). |

### 2.1 Alternatives considered and rejected

- **Advance the latent insert instead of delaying the others (rejected by
  D1).** qbx's frozen domain is a random-access, pull-based page graph. A
  page at P may ask its producer for any position, so a latent insert could
  have been read at P+L: the plugin's output, re-aligned to the timeline at
  its own output.
  - What it would have bought: zero added latency for everything frozen; no
    delay lines at any sum; sends, returns, keys and captures aligned by
    construction; no playhead or placement term outside the live lane.
    (Ardour does the disk-side equivalent: its disk readers read ahead by a
    route's playback latency.)
  - It was the phase-1 recommendation, and it is recorded here as a
    considered alternative.
  - The author chose the graph model instead. Latency is a property of every
    component and is aligned where paths meet, which is the model every
    real-time DAW uses (Cubase, Pro Tools, REAPER, Bitwig, Logic in "All"
    mode). One vocabulary then covers the frozen graph and the live plan,
    where the same delays are real, stateful delay lines.
- **Compensate only at qbx's own summing points** (`SStdMixer` and the live
  plan builder), leaving `twComponent` ignorant. Rejected by D1. Every sum the
  app does not own (the send bus, the return's aux tap, the key port) would
  need its own special case, and the engine could not answer "what is this
  path's latency" for a gate.
- **Leave the live path uncompensated** (monitoring late by its chain, backing
  untouched). Rejected by D3: the backing is delayed, and constrain is the
  escape. Cubase's "Constrain Delay Compensation", Logic's "Low Latency Mode"
  and Ableton's "Reduced Latency When Monitoring" are the same escape. qbx's
  version, unlike those, never bypasses a plugin.
- **Carry a capture's leftover latency as metadata** for the placing root to
  compensate. Rejected by D8: a capture stores aligned pages.

---

## 3. Design

### 3.1 The vocabulary: own latency, path latency, alignment delay

Three numbers, all in PROJECT frames:

- **`own(c)`**, a component's own latency: the frames between an input sample
  and the output sample it becomes. It is 0 for every component except:
  - `twPluginInsert`, whose own latency is its slot's CACHED reported latency
    (§3.6). It is 0 while the slot is Missing or Unsupported. For a DualMono
    slot it is the max over its instances. **A bypassed slot keeps it (D13).**
    The bypass copy (`twPluginSlotMode::Transparent`'s input-to-output copy)
    is delayed by the same cached latency, so a bypass toggle changes no
    `path` and re-aligns nothing.
  - delay lines (below), whose own latency is their delay.
- **`path(c)`**, the latency of the material at c's output relative to the
  timeline: `path(c) = own(c) + max over c's inputs i of path(i)`. A source (a
  clip reader, an instrument's slot 0 with no audio input) has `path = own`.
- **`align(s, i)`**, the delay a sum s adds on its input i:
  `align(s, i) = max_j path(j) - path(i)`. After alignment every input of s
  carries the same latency, so the sum is coherent.

`path` is computed on the main thread whenever the wiring changes, or when
an `own` changes (§3.6). It is published to the components as plain values.
No render thread walks the graph to compute it.

**What counts as a sum.** Every component with more than one STREAMING input,
plus the keyed insert's two ports:

- `twMixer`: the master sum, a folder sum, a send bus (47's bus is a
  `twMixer`).
- `twTrackMix`'s clip sum. Its inputs are sources with `path = 0`, so it never
  delays today. It is listed so that a latent source added later is not
  missed.
- `twPluginInsert`'s main input against its key port (55 M3). The key and the
  main input are aligned to each other before the plugin sees them, so a
  ducker ducks the beat it is keyed by (D5).
- A return is not a sum. `twPluginAuxTap` reads its insert's side page and has
  `path = path(insert)`, because the aux bus left the same `process()` call.
  The return's material meets the rest at the master sum and is aligned there.

**The delay line, in the page graph, is an offset read.** A delay of d on
input i makes the sum read i's producer at `[P-d, P-d+N)`. That range spans
two producer pages, so `planPage` declares both (`twcomponent.h:710`) and the
read goes through `fetchInputPage` twice (`twcomponent.h:225`). It holds no
state, so unlike a ring buffer it survives out-of-order pages and needs no
pre-roll. Positions before 0 read silence.

**In the live plan the delay lines are real.** The pump renders block by block
and cannot read ahead, so a live sum's alignment delay is a stateful delay
line in the plan's scratch, allocated by `twLivePlan::finalize()` (no
allocation on the pump).

### 3.2 Where latency is read from (D7)

`twPluginSlotProcessor` holds the cached latency as an atomic. QBX-400 started
it: `effectLatency_`, read through `effectLatencyFrames()`
(`twpluginslotproc.h:438, 566`), is cached where the instances are prepared.
This plan makes it THE latency of the slot, for instruments as well as
effects, and writes it on the main thread only:

- at `prepare()`/activation (as today);
- on a real change detected by `SPluginSlot` (§3.6).

The engine never calls `reportedLatency()` on a worker:

- CLAP's `latency.get` is main-thread and needs an activated plugin.
- VST3's `getLatencySamples()` is read today with no host lock
  (`twvst3plugin.cc:1005-1008`).

### 3.3 Where the graph's own latency leaves: the outputs read the root ahead

D1 makes every sum coherent, so the ROOT's output is the timeline delayed by
`path(root)`. Three rulings fix what happens to that delay:

- D2: a render must be aligned to the timeline.
- D8: a capture "compensates its contents when it renders … and reports
  latency 0 outside".
- D3: the backing is delayed "by the live chain's latency". With no live
  chain, it is not delayed at all.

Read together, the frozen graph's own latency is removed where the root's
output is CONSUMED. **Every consumer of a root reads it at `P + path(root)`:**

- the render session (`render_session.cc:309`): the file starts aligned at 0;
- the playback readahead and the RT's root reads (`audio_engine.cc:556,
  1231-1402`);
- a capture of an arrangement root and a sampler bounce: the capture page at P
  holds the inner root at `P + path(inner root)`, and reports 0 (D8).

This is the one place the graph's material is read ahead. It is a single
offset at each consumer, not per insert, so it does not reintroduce the
rejected alternative of §2.1. The author confirmed this reading as D11:
playback starts on time, and the only latency heard beyond the device is D.

### 3.4 The live lane: the backing delay D (D3)

The live closure renders through the pump (armed tracks, their folders, the
master in Closure, the metronome). Its members have live path latencies
computed with the same `path` arithmetic over the live plan.

**D** is the largest live path latency at the point where live and frozen
material meet:

- the ring in the RT, in LinearSplit;
- the pump's folder and master sums, in Closure.

With constrain on, or with no live lane, **D = 0**.

The backing is delayed by D at every point where frozen material enters the
live mix:

- **LinearSplit:** the RT reads the root at `P + path(root) - D`
  (`twspeaker.cc:1205`, the gate's `wantPos`), and the ring at P.
- **Closure, and a live folder:** the pump reads each frozen input at
  `pos + path(input) - D` (`twlivepump.cc:554`, `sumFrozenInput`), and its
  own live members are aligned with real delay lines (§3.1).
- **The metronome** is positional and is rendered at `pos - D`, so the click
  stays with the backing it counts.

*(Correction 2026-12-30, QBX-502, plan 61 M4: the "real delay lines" are
stream RECORDS now - `twLiveOutputRecord` in `twliverecord.h`, the alignment
line as the track output's record and the D13 bypass line as the insert
input's, each read back through a tap with the D12 crossfade and the fade-in
after a hole, bit-identical to the delay lines they replace (playback invs.
44-46). Since QBX-493 every keyed live track has its alignment record, at
delay 0 too, holding 4 s, so a delay that grows reads real history.)*

**Constrain** (`SOpt`, default off) sets D to 0. It roams in the RECORDING
group (D15): a `Group::Recording` row in `sprefgroups.cpp` and the same row in
shell inv. 81's table, in the commit that adds the key. The live path then
plays late by its chain latency, as it does today, and the backing is not
delayed. It never bypasses a plugin. **The live paths stay aligned with each
other (D14):** the pump's live delay lines are kept, and the shorter live path
is still delayed to the longest. A transport toggle and the Options page read
and write the same key.

**A change of D while the transport runs jumps at once (D12).** Arming or
disarming a latent chain, toggling constrain, or a live member's latency
changing publishes a plan with the new D. The RT and the pump move their
backing reads to the new offset under the existing flip crossfade (`liveFade_`,
`flipEpoch`; T4), so the backing repeats or skips the difference once.

Sends, returns and keys add nothing here. A live lane feeds no send (47 D9),
and a live-owned source's returns are silent and its key path absent (55 T9,
Q1). Those remain as they are.

### 3.5 Placement, playhead, meters and MIDI: one "heard" conversion (D4, D6)

What the performer hears at host time t is the frame published at t, minus:

- the device output latency;
- D, because the backing is delayed by D.

There is one function for it, `heardLatencyFramesProject() = out + D`. It
replaces `outputLatencyFramesProject()` as the single conversion:

- **Placement (D4).** `placementFrame(k) = P0 + k - in - (out + D) + user`.
  The derivation in `srecordplacement.h` gains D's line: the performer plays
  to the backing they HEAR, which is D later than the device position. The
  recorder's private scaling (`saudiorecorder.cpp:425-435`) is merged into the
  shared function FIRST (M9), so there is one place to add D. D is read with
  the anchor (shell inv. 22's rule for the output latency) and is constant for
  the take.
- **MIDI record and MIDI out** go through `SPlayheadClock`, which already
  calls the shared function (shell inv. 25), so they follow with no code of
  their own.
- **Meters** (shell inv. 6) and the **drawn playhead** read the heard
  position. Inv. 6's "meters trail the DRAWN playhead by the device latency,
  because the playhead itself is uncompensated" stops being true. That
  milestone (M11) rewrites inv. 6.

### 3.6 Runtime latency changes (D7)

- **The guard moves down.** `SPluginNativeEditor::handleRestart()`
  (`spluginnativeeditor.cpp:873-899`) compares latency and parameter count
  before acting. The comparison moves into `SPluginSlot`, against the slot's
  cached latency. A re-report of the same value changes nothing: no
  invalidation and no rebuild. That is what keeps the iPlug2 restart storm
  (every reset re-reports, `plugins/CONTRACT.md` ~1251) from becoming a
  livelock once acting on latency means rebuilding alignment.
- **Slots with no open editor are watched.** Restarts are drained only by an
  open editor today (`twclapplugin.cc:1306-1320`, `twvst3editor.cc:280`). A
  low-rate main-thread poll in `SPluginSlot` drains them for every slot, so a
  latency change made by a preset load or by automation is seen.
- **CLAP:** the host vends `clap.latency` (`hostGetExtension`,
  `twclapplugin.cc:434-458`, does not today). `changed()` records a pending
  change, and the spec's restart (deactivate, re-activate, re-query) is
  performed on the main thread.
- **VST3:** `kLatencyChanged` is recorded separately from the other restart
  flags (`twvst3host.h:344-347` already separates them) and handled the same
  way.
- **A real change** re-reads the latency on the main thread, recomputes
  `path`, and invalidates the pages whose alignment moved, through the
  existing render-path invalidation. In the live lane it republishes the plan.
- **While the transport runs** (D12), a changed `path(root)` moves the root
  read-ahead of §3.3 at once, under the same flip crossfade as a change of D.
  The backing repeats or skips the difference once. There is no deferral to
  the next transport start.

### 3.7 Effect pre-roll (D9): built by QBX-400

**Executed on main (#510, plugins inv. 40).** On a page that does not continue
the last one, a latent effect is reset and run over its upstream's
`[P-K, P)` with the output discarded, where `K = min(latency, 4 s, P)`
(`effectPreRollLength()`, `twpluginslotproc.cc:1447`; the 4 s is the
instruments' `kMaxPreRollSeconds`, `twpluginslotproc.h:453`). The insert plans
those upstream pages too (`twPluginInsert::planPage`), so a pre-roll is not a
scheduler miss. The live pump hands no input and never pre-rolls an effect.

What this plan adds: once M3 makes the cached latency follow real changes
(D7), `K` follows it with no change of its own, and the alignment delay lines
of §3.1 need no pre-roll (an offset read holds no state).

### 3.8 Automation and the note feed follow the material (D10)

A component whose input path latency is `Lin = max path(i)` (before its own
latency) processes, at block position P, material that belongs to timeline
position `P - Lin`. Its automation is therefore evaluated at `P - Lin`. This
covers:

- a plugin's parameter lanes (`buildAutomationForChunk_nolock`);
- `twGainStage`'s fader and pan curves;
- a send's level.

The same goes for an instrument's sequenced note feed (`events_->collect`): it
is evaluated at the timeline position of the material the instrument is
producing. For slot 0 of an ordinary track `Lin` is 0 and nothing moves. In
the live lane the same rule uses the live path latency.

---

## 4. Invariants (new)

1. **One latency vocabulary.** `own`, `path` and `align` (§3.1) are the only
   latency quantities in the graph and the live plan. They are computed on the
   main thread and published as values. A render thread never calls
   `reportedLatency()`.
2. **Every sum is coherent.** After alignment, every input of a sum carries
   the same `path`. That includes the master, folders, send buses, the clip
   sum, and the main/key pair of a keyed insert.
3. **The root's latency is removed once, where the root is consumed** (§3.3).
   A capture stores aligned pages and reports 0. Nothing is compensated twice
   (D8).
4. **D is the only latency term the user hears beyond the device** (D11). It enters
   the heard conversion, placement, meters, MIDI and the playhead through ONE
   function (D4, D6). With constrain on, D is 0.
5. **A re-report of an unchanged latency changes nothing** (D7). The cached
   value is compared before anything is invalidated.
6. **A latent effect never outputs silence at a page start** (D9). Pre-roll is
   `min(latency, 4 s)`.
7. **With every latency 0, every page is byte-identical to today.** No delay
   is inserted, no read is offset, D is 0. This is what keeps the golden
   corpus still until a case adds a latent plugin.
8. **Bypass never moves alignment** (D13). A bypassed slot reports its cached
   latency and its bypass copy is delayed by it.
9. **A delay change is applied at once, crossfaded, never deferred** (D12).
   One flip per change; the backing repeats or skips the difference exactly
   once.

---

## 5. Fixture and gate tooling

- **The fixture (M1).**
  - A new CLAP entry `tw.test.clap.latency`: the gain arithmetic followed by a
    delay line of `Latency` frames. `Latency` is a parameter (id 1, 0..96000,
    stepped), changeable at runtime and automatable.
  - It reports `Latency` through `clap.latency`. On every `reset()` and every
    `Latency` change it calls `request_restart()` UNCONDITIONALLY, as iPlug2's
    `SetLatency()` does. When the host vends `clap.latency`, it calls
    `changed()` inside activation.
  - A VST3 twin in `twtestvst3.cpp` does `restartComponent(kLatencyChanged)`.
  - It is a NEW id, so `tw.test.clap.gain`'s state blob and every case that
    loads it stay byte-identical. The scan and browser assertions that list
    the fixture's ids grow by one.
  - Starting point: main's `TW_TESTCLAP_LATENCY` patch of `tw.test.clap.gain`
    (`3c24184a`, QBX-400). Its environment variable stays for
    `qxa.effect_latency_preroll`, or that case moves to the new id.
- **The measurement seam.** `assert-audio-onset` with `refChannel` (QBX-271)
  already measures one channel's onset against another in the same file. Two
  tracks panned hard L/R, one dry and one latent, give the lag in one capture
  with no scheduling jitter. §1.2's harness is this shape.
- **A describe seam for the graph:** `assert-path-latency trackPath=…
  own=… path=… align=…`. It reports the same function the product calls, not a
  recomputation, and every field is appended, never inserted.
- **A counter for D7:** latency re-reads, real changes, and rebuilds caused by
  them, asserted with `assert-log` or a describe field, so "a re-report of the
  same value rebuilt nothing" is a number.

---

## 6. Traps

| # | Trap |
|---|---|
| T1 | **The restart livelock, re-armed.** Acting on latency means invalidating pages, which re-freezes them out of order, which resets the plugin, which re-reports its latency. The compare against the cached value must come before any invalidation, and the fixture must re-report on every reset so the gate exercises exactly this. |
| T2 | **A two-page offset read under the scheduler.** An aligned input spans two producer pages. `planPage` must declare both, or the dataflow scheduler records a miss and falls back to the recursive pull on every page. |
| T3 | **The ring is a stream (`twspeaker.cc:1190-1195`).** D shifts the ROOT read, never the ring's cursor. |
| T4 | **The flip epoch.** Arming changes D. The RT's `flipEpoch` gate (`twliveplan.h:150-155`) must cover a D change as it covers an exclusion change, or the RT sums a root read at the old offset onto a ring built for the new one. |
| T5 | **Two copies of the output latency.** Adding D to `outputLatencyFramesProject()` and not to the recorder's private scaling would place every take D frames off while every other surface agreed. M9 removes the second copy before D exists. |
| T6 | **Goldens.** Invariant 7 must hold. A case that wants a latent plugin uses the new id, never a default change to `tw.test.clap.gain`. |
| T7 | **Two armed tracks on one input** split the stream until QBX-401 (#511). A live gate that arms two audio tracks is valid only on a tree that has it, which `1c2e8e70` does. |
| T8 | **`--` inside a `.qxa` comment** fails the whole parse. Every new case keeps comments free of it. |

---

## 7. The prose that flips (the checklist)

The rule today is that every surface showing a latency also says it is not
compensated. Each line below flips **in the same commit as the behaviour it
describes**, in the milestone named. None is edited by this proposal: the
CONTRACT invariants and user-facing strings describe what the user hears
today, and stay true until then. Line numbers are on `1c2e8e70`.

*(M12, QBX-416, 2026-12-13: **the sweep is done.** Every row below is marked
with the milestone and ticket that flipped it, checked against the text on
`2b6d5cd2` and against the code. A sentence that is still not compensated was
left and says so precisely; the list is in the M12 correction at the end of
§8.)*

### 7.1 CONTRACTs (move with their milestone)

| site | today | flips in |
|---|---|---|
| `smaragd/main/shell/CONTRACT.md:1121-1123` (inv. 36) | "PLUGIN DELAY COMPENSATION IS OUT OF SCOPE … the live lane has no delay line" | M10: **flipped, QBX-414** ("THE PLUGINS' LATENCY IS COMPENSATED, AND THIS READOUT DOES NOT SHOW IT"; inv. 97 and 98 added) |
| `smaragd/main/shell/CONTRACT.md:37-48` (inv. 6) | meters trail the drawn playhead, which is uncompensated | M11: **flipped, QBX-415** (meters and the drawn playhead both on the heard position, out + D) |
| `smaragd/main/shell/CONTRACT.md:3399` (inv. 81) | the roaming groups table: gains the constrain row | M10: **flipped, QBX-414** (`transport/constrainDelayCompensation`, group recording; `check_pref_groups` holds it) |
| `smaragd/main/objects/track/CONTRACT.md:419-424` (inv. 21) | reported, never compensated; every mount must say so | M4: **flipped, QBX-409** (tracks), extended by M5-M7; the mounts' wording **finished in M10, QBX-414** |
| `smaragd/main/pluginui/CONTRACT.md:544-563` | the badge section: "REPORTED, never compensated … the LIVE lane has no delay line" | M4 and M10: **flipped, QBX-409 then QBX-414** ("REPORTED, and COMPENSATED, and every mount says how") |
| `smaragd/tw303a/plugins/CONTRACT.md:997-999` | "Insert latency is reported, never compensated." plus QBX-400's note that the effect pre-roll "is not compensation … the output is still `latency` late" | M4: **flipped, QBX-409**. Its tail "Not yet: captures and bounces (M7), the live lane (M10)" outlived both and was **flipped by M12, QBX-416**. QBX-400's note stays, reworded by M4: the pre-roll fills a latent effect's delay line, and is still not compensation |

### 7.2 User-facing strings (move with their milestone)

| site | today | flips in |
|---|---|---|
| `smaragd/main/shell/src/smainwindow.cpp:838-841` | transport readout tooltip: "The live monitoring lane is NOT plugin-delay-compensated." (a `QStringLiteral`, not `tr()`) | M10: **flipped, QBX-414** (one sentence per constrain state: "Plugin delay compensation is on: …" / "Delay compensation is CONSTRAINED: …"; still `QStringLiteral`, as the readout's other strings) |
| `smaragd/main/pluginui/src/splugineffectstrip.cpp:437-440` | the badge tooltip: "NOT compensated: the live monitoring lane has no delay line …" | M4: **frozen half flipped, QBX-409**; M10: **flipped, QBX-414** ("Playback and a render compensate it. Monitored live, the backing is delayed by it …") |
| `splugineffectstrip.cpp:582-583` | the chain footer tooltip: "Reported by the plugins, NOT compensated. Plugin delay compensation is not implemented." | M4: **flipped, QBX-409** ("A render compensates it; live monitoring … does not yet"); M10: **flipped again, QBX-414** ("Playback and a render compensate it. Monitoring live through this chain delays the backing by it …") |
| `splugineffectstrip.cpp:579` | "Chain latency: %1": stays, but now means what monitoring through the chain costs while not constrained | M10: **stays, QBX-414** (the pluginui CONTRACT and `chainLatencyFrames()`'s comment say what it means now) |
| `docs/ACTIONS.md:150` | "There is no PDC across a send (D8)" | M5: **flipped, QBX-410** ("A send is compensated") |
| `docs/ACTIONS.md:216` | "No PDC across an aux bus (D10)" | M5: **flipped, QBX-410** ("An aux bus is compensated") |
| `docs/ACTIONS.md:359` | "No PDC across a key (D10)" | M5: **flipped, QBX-410** ("A key is compensated") |
| `docs/PROJECT_OVERVIEW.md:166-171` | §5 of the standing limitations, "No plugin delay compensation" | M10: **flipped, QBX-414**, extended by M11 (QBX-415); its last line "What is left is the sweep … (M12)" **replaced by M12, QBX-416** with what is still not compensated |

### 7.3 Plans (dated corrections, done by THIS proposal's commit)

`37_MIDI_INSTRUMENTS_AUTOMATION.md` (:63, :739-740, P9 :996, :1083),
`08_PLUGIN_HOSTING.md` (:72-73, :348-349), `33_NATIVE_PLUGIN_EDITORS.md`
(:111-112), `45_SYSTEM_LANES.md` (:11, :520, :606, :1806-1807, :1944-1945),
`47_SEND_ROUTING.md` (:16-18, D8 :214, :594), `48_MIXER_PANE.md` (:1367,
:1372-1373) and `55_RETURN_TRACKS_AND_SIDECHAIN.md` (D10 :417-421, :604)
each carry a correction dated 2026-12-09 pointing here. (Line numbers are
those before the corrections were inserted.) *(M12, QBX-416, 2026-12-13:
47 and 55, and 45's send notes, already carried M5's "built" notes. The
others, whose 2026-12-09 correction still read as "until 60 lands", each
carry a one-line note dated 2026-12-13 saying what was built and by which
milestone; 37's instrument note says where D10 stops short (the note feed).)*

Plans that mention PDC in passing and are corrected when their own area is
next touched, or at M12:

- `49_PAN.md:708`
- `56_NASSAU_DIGITAL_SAMPLER.md:964`
- `21_REALTIME_DATAFLOW_INTEGRATION.md:6`
- `21_ORCHESTRATION.md:426`
- `plan/todo/08_PLUGIN_HOSTING_EXECUTION.md:624-625`
- `plan/STATE.md:13714` (a historical record: a dated correction at most)

*(M12, QBX-416, 2026-12-13: **done.** Each carries a correction dated
2026-12-13 pointing here; `21_ORCHESTRATION.md`'s is a note under its closed
tracker table, `plan/STATE.md`'s an appended dated correction inside the
entry. The sweep found one more passing mention the list missed,
`37_ORCHESTRATION.md:697` (P9's follow-ups name PDC), corrected the same
way.)*

### 7.4 Code and test comments (move with the code they sit in)

- `spluginslot.h:120-124` ("NOTHING COMPENSATES; every mount must say so") and
  `spluginslot.cpp:856`: M3/M4. **Flipped by M4 (QBX-409)** to "a render is
  compensated; the live lane is not until M10", which M10 left stale; the
  header and the `.cpp`'s "Reported, not yet compensated" were **flipped by
  M12, QBX-416**.
- `splugineffectstrip.cpp:424-427, 661-666` and `splugineffectstrip.h:234-235`:
  M4/M10. **Flipped, QBX-409 then QBX-414.**
- `smainwindow.cpp:835-837`: M10. **Flipped, QBX-414.**
- `sstdmixer.h:156-161`: says there is no send tap and that latency
  compensation across a send is unimplemented. The first half is already stale
  (47 built the tap). M5: **flipped, QBX-410** (both halves).
- `tests/cases/plugin_ui_strip_and_editor.qxa:64-69` ("Nothing compensates …
  PDC is out of scope"): M4. **Flipped by M4 (QBX-409)** to "the live lane
  does not (M10)", which M10 left stale; **flipped by M12, QBX-416** (a
  comment: the case asserts `latency=0` and nothing about compensation).
- **Found by the sweep, not in this list** (each a comment or a CONTRACT
  sentence that said the live lane had no latency "until M10"; M10 built the
  live path latencies but NOT D10 in the live lane, so each now says that):
  `docs/contracts/POSITION_DOMAINS.md:114` ("The live pump (M10) does not
  read ahead yet": it reads each frozen input at `pos + path + S - D` since
  M10), tw/mix CONTRACT A4 and `twgainstage.h:186` (the live pump's fader),
  `twpluginslotproc.h:422` (the live pump's `automationLag`) and
  `slivemonitor.h:331`. **Flipped by M12, QBX-416.**
- `tests/cases/send_lane_shape.qxa:12-14` (pre-47 wording): M5: **flipped,
  QBX-410** (a dated note: the case's claim, a send lane with no tap changes
  nothing audible, still holds).

**Not this feature, but the same words:** `twliveclock.h:51` ("deliberately NOT
latency-compensated") is about the device clock the pump follows. It stays
true; M11 re-reads it. **Re-read, QBX-415:** still true (the clock carries
neither the device latency nor D); one sentence added saying that "heard" is
out + D and is the app's conversion (`SApplication::heardLatency()`).

---

## 8. Milestones

Ordered so that the fixture and the gate come before any behaviour, and the
pre-roll fix comes before anything that adds latency to a path. The pre-roll
fix (M2) has already landed as QBX-400. Every other row is one ticket.

| M | What | Gate (watched failing without the change) | Depends on |
|---|---|---|---|
| **M1** | **EXECUTED, QBX-406.** **The latency fixture**, `tw.test.clap.latency` and its VST3 twin (§5): a runtime `Latency` parameter and an unconditional re-report on every reset. Plus `assert-path-latency`'s scaffolding, answering `own` only. | Unit: the reported value follows the parameter; a reset re-requests a restart. A render through it is shifted by exactly `Latency` (§1.2's shape, committed; M4 changes the case's expected lag from `Latency` to 0). | — |
| **M2** | **QBX-400: effect pre-roll = latency, capped at 4 s** (D9, §3.7). **EXECUTED, #510**, before this plan merged. | `qxa.effect_latency_preroll` (playback, `TW_TESTCLAP_LATENCY=1000`, `maxMissPages="0"`) and `plugins_test` "QBX-400". | — |
| **M3** | **EXECUTED, QBX-407** (see the correction below). **Latency cache and change detection** (D7, §3.6): the cached atomic on the processor; the guard moved into `SPluginSlot`; the editor-less poll; CLAP `clap.latency` host extension; VST3 `kLatencyChanged`. No alignment yet: a change only updates the cache and the badge. | Changing `Latency` at runtime updates the cache once. Fifty resets re-reporting the same value rebuild nothing (the D7 counter is 0); `plugin_restart_no_livelock` stays green. | M1 |
| **M4** | **EXECUTED, QBX-409** (see the correction below). **Graph latency and alignment at every sum** (D1, D2, §3.1, §3.3, §3.8 for plugins): `own`/`path`/`align`; offset reads at `twMixer` and the clip sum; `planPage` declaring both pages; the render session reading the root at `P + path(root)` (D11); plugin automation at `P - Lin`; the bypass copy delayed by the cached latency (D13). | The dry-L / latent-R render: lag 0, `R == L` byte for byte (it is the M1 case's verdict reversed). The same with the latent insert BYPASSED: still lag 0 against the dry track, and `assert-path-latency` unchanged across the toggle. A latent insert on a FOLDER child against a dry sibling. An automation step on a plugin after a latent insert lands on the material's frame. `assert-path-latency` reports `path` and `align`. Every golden unchanged (inv. 7). | M2, M3 |
| **M5** | **EXECUTED, QBX-410** (see the correction below). **Sends, returns and keys** (D5): the send bus as a sum, the return through the master sum, the key aligned with the main input; send levels and gain-stage curves at `P - Lin`. | A latent insert on a send lane against the dry track (render lag 0); a latent insert before a split's aux, return against dry; a latent key into `tw.test.clap.duck`: the duck lands on the beat. | M4 |
| **M6** | **EXECUTED, QBX-411** (see the correction below). **Playback** (D2, D11): the readahead and the RT read the root at `P + path(root)`; locate and page warming at the offset position. | The dry-L / latent-R playback capture from 0 and from a locate: lag 0, max difference 0; the first material frame lands where it does with no latent insert (playback starts on time). | M4 |
| **M7** | **EXECUTED, QBX-412** (see the correction below). **Captures and bounces store aligned pages** (D8): an arrangement capture and a sampler bounce read their inner root ahead and report 0. | **The author's gate:** a latent insert inside an arrangement placed as an asset, rendered against a dry reference in the outer root: lag 0, and the inner latency is NOT added again (a second latent insert outside proves single compensation). A sampler bounce of latent content plays aligned. | M4, M6 |
| **M8** | **EXECUTED, QBX-413** (see the correction below). **Runtime changes rebuild alignment** (D7, D1, D12): a real change recomputes `path` and invalidates exactly the moved pages; a running transport jumps the root read-ahead at once under the flip crossfade; the live plan republishes. | Changing `Latency` mid-project re-aligns the next render; changing it during playback moves the capture by exactly the difference after one crossfade, and never stalls; a same-value re-report under playback does not stall playback (the livelock shape with alignment armed). | M3, M6 |
| **M9** | **One output-latency conversion** (D4 prerequisite): merge `saudiorecorder.cpp:425-435` into `SApplication::outputLatencyFramesProject()`. No behaviour change. **EXECUTED, QBX-408 (2026-12-09).** Measured first: the two copies gave the same frames at every anchor over project 48 k / 44.1 k x device 48 k / 44.1 k x input 48 k / 44.1 k, each with a +20 ms user offset (e.g. 1024 device frames at 48 k -> 941 at 44.1 k in both). Gate: `record_rate_44k_on_48k_device`. Measured beside it, NOT changed (input side, readout only): `inputLatencyFramesProject()` does not scale the bridge's input latency, while the recorder's placement does, so on an input whose rate differs from the project's the latency readout and the placement disagree (4800 shown, 5224 placed, for a 44.1 k input in a 48 k project). **Input side EXECUTED, QBX-417 (2026-12-09):** `inputLatencyFramesProject()` scales by `projectRate / inputRate` and the recorder reads it, so each conversion exists once; measured equal to the recorder's former copy first. Gate: `record_rate_input_readout`. | Every `record_*` case unchanged; a 44.1 k project on a 48 k capture device places identically before and after; sabotage the shared function and watch the recorder's case fail too. | — |
| **M10** | **EXECUTED, QBX-414** (see the correction below). **The live lane delays the backing; constrain** (D3, §3.4): live path latencies over the plan; D; the RT and pump offsets; real delay lines at live sums, kept under constrain (D14); the metronome at `pos - D`; a D change applied at once under the flip crossfade (D12); `SOpt` constrain (default off) with its `Group::Recording` row in `sprefgroups.cpp` and the same row in shell inv. 81's table, in the same commit (D15); the Options control and the transport toggle reading the same key. Flips shell inv. 36, the transport tooltip, the badge tooltips and `PROJECT_OVERVIEW` §5. | An armed track monitored through a latent chain plus a backing clip: monitored input and backing aligned through `CaptureBackend`'s host-time log; with constrain on, the backing not delayed and the monitored input late by exactly the latency; arming the latent track during playback moves the backing by D once, crossfaded; two armed tracks on one input (valid since QBX-401, T7) with different chain latencies, panned apart, stay aligned with each other with constrain on and off (`assert-audio-onset refChannel`; the same with two instrument tracks played by one live note, the `sampler_q5_live_play` shape); `check_pref_groups` classifies the new key in the recording group. | M6, M8 |
| **M11** | **EXECUTED, QBX-415** (see the correction below). **The heard conversion** (D4, D6, §3.5): `heardLatencyFramesProject() = out + D`; `SRecordPlacement` subtracts D with its header derivation; `SPlayheadClock`, meters and the drawn playhead on it. Shell inv. 6 rewritten. | A take recorded while monitoring through a latent chain lands where the backing was heard: placement moves by exactly D, and by 0 with constrain on. A MIDI take the same. Meters and playhead agree (the inv. 6 seam). | M9, M10 |
| **M12** | **EXECUTED, QBX-416** (see the correction below). **The sweep**: every remaining §7 item, the passing-mention plans (§7.3), and a re-read of `twliveclock.h:51`. | `git grep -i "not compensated\|delay compensation is"` lists only sentences that are still true. | M5, M7, M11 |

---

**Correction from the build, M1 (QBX-406, 2026-12-09).** What the plan left
open, as built:

- `Latency` DEFAULTS TO 1000 (both formats), not 0. The slot's cached latency
  is read only at `prepare()`, and `SPluginSlot::ensureChannels()` prepares
  BEFORE it replays a saved state, so until M3 a case can get a correct
  non-zero `own` only from a plugin that is latent by default. A runtime
  `set-plugin-param` moves the fixture's report and its delay at once, and the
  cache not at all: M3's gate.
- `own` of a TRACK is its plugin chain component's own latency, the series sum
  of its inserts' (`twPluginChain::ownLatencyFrames()`); `slot=` asks one
  insert. `twComponent::ownLatencyFrames()` (default 0) is the vocabulary M4
  builds `path` and `align` on; nothing reads it to align yet.
- `activate()` calls `clap_host_latency::changed()` when vended and requests no
  restart; `reset()` and every `Latency` value (event, flush, state load)
  request one, unconditionally. The VST3 twin raises
  `restartComponent(kLatencyChanged)` on every `setActive(true)` and every
  `Latency` value.
- Gates: `latency_fixture_test` (a RAW host for both formats, because qbx's own
  backends hide the restart count) and `qxa.latency_fixture_render` (lag
  exactly 1000, 480 after a runtime change, 1000 through the VST3 twin; M4
  flips all three to 0).

**Correction from the build, M3 (QBX-407, 2026-12-09).** As built:

- **The cache.** `twPluginSlotProcessor::latencyFrames()` is the slot's
  latency, an instrument's included (QBX-400's `effectLatencyFrames()` stays
  the effect pre-roll's copy, 0 for an instrument); `twPluginInsert::
  ownLatencyFrames()` and `SPluginSlot::reportedLatencyFrames()` (the badge,
  the strip's `latency=`, the chain total, the transport tooltip) BOTH read it,
  so a badge and a render cannot disagree. It is written on the main thread
  only: at prepare, after a saved state is replayed (`ensureChannels`,
  `restoreState`, `reloadPlugin`), and on a real change.
- **Two kinds of request, two answers** (the author's ruling on #520,
  2026-12-10, convention `clap-request-restart-honoured-echoes-ignored`). A
  LOOK (CLAP `clap_host_latency::changed()`, VST3 `kLatencyChanged`, an open
  editor's report) is compared with the cache FIRST, and only a different value
  runs the restart. An EXTERNAL CLAP `request_restart` is HONOURED every time:
  the restart runs, THEN the read is compared, so a spec-following plugin that
  changes its latency only across a restart is picked up. The restart is
  `twPlugin::restart()` (deactivate + activate at the prepared rate), a
  reset, forgotten continuity and a read the cache takes; every request the
  plugin raises DURING it is an echo and is drained unanswered, so iPlug2's
  re-report from its own activation cannot loop. Measured: fifty resets of
  `tw.test.clap.latency` give exactly 50 restarts, 0 changes, 0
  invalidations. The accepted cost has a second face: during PLAYBACK a
  latent plugin with iPlug2's habit is restarted about once per rendered
  page, because the restart breaks continuity, the next page is pre-rolled
  (D9), and the pre-roll's reset asks again (3 restarts over about 3 s,
  measured). Bounded by the page rate, nothing invalidated, the playhead
  moves. VST3 stays compare-first: inv. 53 keeps its re-report on reset
  inside the host call, and a spec-following VST3 plugin reports the new
  value with `kLatencyChanged`, which the look reads.
- **Nothing is invalidated by a latency change** (no page, no epoch); the
  badge redraws on `SPluginSlot::latencyChanged()`. A parameter-COUNT change
  still calls `notifyPluginEdited()`, as the editor's guard did.
- **The poll** is a 100 ms `QTimer` on every `SPluginSlot`, try-locking the
  processor (a render in flight leaves the request for the next tick). The
  editor's 30 Hz report forwards to the same guard (`pollLatency(true)`).
  Each format keeps the slot's request on a flag of its own
  (`twClapPlugin::restartWatch_`, `twVst3ComponentHandler::latencyChanged_`),
  so the editor's drain and the slot's never steal from each other.
- **A parameter edit reaches the cache only after the plugin applies it**,
  i.e. inside its next `process()` (or a flush): `set-plugin-param` with the
  transport stopped leaves the cache where it was until something renders.
  M8 should know this: "re-aligns the next render" means the render AFTER the
  one in which the plugin first saw the value, unless a flush is added.
  *(Closed for CLAP by M8, QBX-413: the host edit is flushed and answered
  before it stales anything. VST3 keeps it; see the M8 correction.)*
- **VST3's re-report on reset never reaches the slot** (plugins inv. 53 drops
  it at the source); only a `kLatencyChanged` raised outside a host call
  (from `process()`, the plugin's own thread) is recorded. AU is not watched.
- **The fixture default stays 1000.** With M3 a state reaches the cache (a
  state holding Latency 480 answers `own=480` at insert, with no render), so
  a default of 0 would now work; no M3 gate needs it moved, so it is not.
- **Gates:** `plugins_test` "proposal 60 M3" (a watch mock: fifty resets,
  exactly 50 restarts, no echo answered, 0 changes; a look at an unchanged
  value restarts nothing; one real change, one restart; a SPEC-FOLLOWING mode
  whose latency moves only across the restart it asked for; the try-lock; an
  instrument; and both real fixtures through their backends);
  `qxa.latency_cache_follows` (state, runtime change through the editor-less
  poll, `plugin-reset-storm` fifty resets with 0 changes, 0 invalidations and
  50 restarts, playback after it moving and rebuilding nothing, the VST3 twin
  with 0 restarts, a project load);
  `qxa.latency_fixture_render` (B) now asserts `own=480`;
  `qxa.plugin_restart_no_livelock` asserts no restart acted on and exactly
  one invalidation (its own parameter edit). New verbs:
  `assert-plugin-latency`, `plugin-reset-storm`.

**Correction from the build, M4 (QBX-409, 2026-12-11).** As built:

- **Publication.** `twComponent::publishPathLatency(root)` is the one walk:
  main thread, memoised (`LatencyWalk`), path = own + max over a component's
  LATENCY INPUTS (plug producers by default; a view forwards, a clip sum's
  are its clips, a chain's is its last insert because its own is already
  the inserts' sum, an insert's is port 0 only because the key is M5's). It
  publishes path on every component, per-input align on `twMixer` (one
  immutable vector swapped atomically; null while every align is 0) and on
  `twTrackMix` (per clip entry), and Lin on every insert; then bumps the
  content epoch of every component whose OUTPUT a moved value changes and
  of everything downstream on the walk, AFTER the stores. Callers:
  `RenderSession::start()` over its root (so a render can never read pages
  aligned for a latency the cache no longer holds), `SProject::
  publishLatency()` over every root, coalesced onto the next event-loop turn
  after every `invalidateRenderPath(Range)`, and `assert-path-latency`
  before it reads. So a latency CHANGE alone (M3's `latencyChanged`) is
  picked up at the next render start or edit, not at once: M8 keeps that,
  the range-exact invalidation and the running-transport jump. *(M8,
  QBX-413: a real change now publishes at once, and every publication
  reaches a running engine.)*
- **The clip sum's offset read is one freeze at P - align**, not two grid
  pages: a clip freeze already takes any position, and that one freeze is
  what planPage declares. The clip's WINDOW was the open question: it now
  belongs to the MATERIAL, `[start + path + align, end + path + align)` in
  the sum's domain, so a latent folder lane is neither cut `latency` frames
  short at its end nor lets in `latency` frames of pre-material, and its
  gain envelope and fade are evaluated at the material's clip frame. Both 0
  is the pre-M4 window (inv. 7).
- **The mixer's offset read** fetches the two grid pages of
  `[P - align, P - align + N)` and planPage declares both (T2,
  `maxMissPages="0"` after every aligned render). A width-1 mixer keeps its
  streaming read until something is aligned.
- **D13** is an offset read too: a bypassed slot with instances
  (`bypassDelayFrames()`, 0 for a transparent slot and for an instrument,
  whose bypass is silence) gathers its upstream from P - latency for the
  copy, and declares those pages.
- **D10 is the parameter lanes only.** The insert hands Lin to the processor
  (`render(..., automationLag)`, cleared after the render; the live pump
  passes 0) and the lanes are built at P - Lin. NOT shifted yet: an
  instrument's note feed and the transport context's position (`ctx.position`)
  -- Lin is 0 for any instrument in slot 0 of a lane whose clip sum carries
  no latency, so only a folder instrument over latent lanes, or an
  instrument after a latent insert, is early by Lin. Fader/pan/send curves
  are M5's.
  *(Built, QBX-425, 2026-12-13: the frozen graph's note feed and
  `ctx.position` are at P - Lin too. render() moves an instrument onto the
  material's timeline -- feed, context, lanes, continuity, chase and
  pre-roll -- and consumes the lag there so the lanes are not shifted twice;
  an effect's context is P - Lin beside its lanes. An instrument is always
  slot 0, so "after a latent insert" means a folder's latent clip sum.
  Before frame Lin the material's position is negative (no events, a
  count-in context). Lin 0 is byte-identical (inv. 7). Gates:
  `qxa.latency_note_feed_follows`, a folder sampler over a latent lane whose
  hits and round-robin choices equal the dry render's, file for file (on
  main the first hit was 1000 frames early), and the D10 block of
  plugins_test.)*
- **Range invalidation is widened by path**: a component's pages are staled
  over `[s, e + path(this))`, the edit's material reaching it up to path
  later. Conservative, exact at 0.
- **What playback does meanwhile (until M6):** (M6 followed, QBX-411; #524
  merged without it) it reads the root at P, so it hears the ALIGNED mix, late
  by path(root) -- coherent, every track late by
  the same amount, where before M4 only the latent track was late. The live
  lane is untouched (M10): in LinearSplit the RT adds the ring at P to a root
  that is path(root) late; in Closure the pump's frozen inputs are unaligned
  track roots.
- **Sends:** a send bus is a `twMixer`, so its inputs are aligned by the
  same code, but nothing gates it and send levels are not at P - Lin; M5
  owns both.
- **The M1 case's (B)** could not flip to 0 in the render where the plugin
  first sees a new Latency (M3's limit: the cache moves after that render's
  process()). It asserts that render's latent channel 520 frames EARLY,
  then waits for the poll and asserts the NEXT render at lag 0: the render
  start's publication reads 480 and stales the master's pages aligned for
  1000. M8 flips the first half. *(Flipped by M8, QBX-413: the first render
  after the change is at lag 0.)*
- **Gates:** `qxa.latency_fixture_render` (flipped: lag 0 and R == L for the
  CLAP fixture, bypassed, after a runtime change, and the VST3 twin; the
  seam's path/align/lin), `qxa.latency_align_folder` (a latent folder lane
  against a dry sibling at the clip sum), `qxa.latency_automation_follows`
  (a gain step after a latent insert lands on the material's frame, R == L).
  Equality is `assert-channels-differ expectReject minDiffRms=1e-9`, below
  one 16-bit step over the file.

**Correction from the build, M5 (QBX-410, 2026-12-11).** As built:

- **Measured first, on main after M4 (`afcef4d6`).** Two of the three gates
  were already true: a latent insert on a send lane rendered against the dry
  track gave lag 0 and R == L, and a latent insert before
  `tw.test.clap.split`'s aux gave a return equal to the dry track. The send
  bus and the master are `twMixer`s, so M4's alignment already covered them,
  and `twPluginAuxTap`'s default latency input (its insert) already gave it
  `path = path(insert)`. "The send bus becomes a sum" and "the return goes
  through the master sum" are therefore GATES in this milestone, not code.
  What main got wrong was the rest: a `self:Volume` step on a latent send
  lane or on a return opened 997 frames early (the onset scan's window), and
  a latent key put `tw.test.clap.duck`'s duck 1000 frames late (a latent
  main input, 1000 frames early).
- **The key (D5).** A keyed `twPluginInsert` is a sum of its two ports. Its
  walk step visits port 0 and, while the key is wired and the processor
  reads it (`keyChannels() > 0`), port 1; `Lin = max(path(main), path(key))`,
  `mainAlign = Lin - path(main)`, `keyAlign = Lin - path(key)`, and
  `path = own + Lin`. Each aligned port is an offset read (two pages at
  most): the main input from `P - mainAlign` (the effect pre-roll's window
  and the D13 bypass copy move with it), the key from `P - keyAlign`;
  `planPage` declares exactly those pages, port 0's then the key's, and is
  M4's plan unchanged while both aligns are 0. A bypassed keyed slot keeps
  its alignment (D13 with D5). A moved align stales the insert and
  everything downstream. `latencyInputs()` names the key too (the describe
  seam's search reaches it).
- **The fader (section 3.8).** `twGainStage` publishes its own Lin
  (`path(its chain)`) and evaluates the whole Envelope -- the
  `self:Volume`, `self:Muted` and `self:Pan` lanes and the mute ramp's
  anchor -- at `P - Lin`, in the page render and in the width-1 pull. A
  moved Lin stales it. The master lane's fader follows too (its Lin is the
  master sum's path). The live pump applies the same Envelope at the
  block's position: Lin 0 in the live lane until M10.
- **A send LEVEL has no position.** It is the send bus's static per-input
  level (47 D7); no lane drives it, so "send levels at `P - Lin`" holds
  trivially and nothing was built for it. A send-level lane, if one is ever
  added, must be evaluated at the material's position like the fader's.
- **The seam.** `assert-path-latency` appends `faderLin` to a track's
  description and `mainAlign`/`keyAlign` to a slot's (appended, never
  inserted).
- **Gates.** Each new case fails on main as a whole. Section by section,
  send (A) and return (A) PASS on main (measured, above); send (C) was not
  run on main and rests on the same M4 mechanism, so it is a regression
  gate for M4's mechanism; every other section fails on main (measured on
  main for send B, return B and the key's A and B; the later sections by
  the arms below, whose "M4's insert" and "width-1 pull at P" arms are
  main's behaviour for them):
  `qxa.latency_send_lane` (A: a latent send lane against dry, lag 0, R == L;
  B: fader lanes on the dry track and the latent send lane, R == L; B': the
  send lane's Latency changing at runtime re-evaluates the fader; C: the
  send bus as a sum of a latent and a dry tap), `qxa.latency_return_aux`
  (A: the return of a split after a latent insert against dry; B: fader
  lanes on dry and the return), `qxa.latency_key_duck` (a latent key, the
  duck bypassed, a latent main input, and a runtime change of the earlier
  port's latency, each the no-latency reference byte for byte, with
  two-sided energy bands at the beat), `qxa.latency_fader_mono` (the fader's
  width-1 pull).
- **Not built here:** the live lane's keys and sends (47 D9 and 55 T9/Q1
  stand: a live lane feeds no send, an armed source's returns are silent);
  an instrument's note feed and `ctx.position` (M4's limit stands); a
  latency change applied while the transport runs (M8).
- **Sabotage** (each arm alone, rebuilt, restored from saved bytes):

  | arm | caught by |
  |---|---|
  | fader page render at P, not P - Lin | `latency_send_lane` (B, B'), `latency_return_aux` (B) |
  | fader width-1 pull at P | `latency_fader_mono` |
  | a moved fader Lin not reported (no bump) | `latency_send_lane` (B') |
  | the key not on the insert's path (M4's insert) | `latency_key_duck` (every section, seam and audio) |
  | the main input's offset read off | `latency_key_duck` (A, A', A'') |
  | the key's offset read off | `latency_key_duck` (B) |
  | `planPage` not aligned | `latency_key_duck` (`maxMissPages="0"`, every aligned render) |
  | a moved port align not reported (no bump) | `latency_key_duck` (A') |
  | a bypassed slot drops its key from the walk | `latency_key_duck` (A''), by the seam only: an offline render cannot hear it, because the root read-ahead absorbs a whole track's shift |
  | the pre-roll window not moved by mainAlign | NOTHING: it needs a LATENT keyed effect, and no fixture is both |
  | `latencyInputs()` without the key | NOTHING: only the describe seam's `align` search reads it, and no case asks it about a key lane |

**Correction from the build, M6 (QBX-411, 2026-12-11).** #524 merged M4
without M6, so main briefly played the whole aligned mix `path(root)` late;
M6 closes that. As built:

- **One offset, at the engine's boundary.** `AudioEngine` keeps every
  position it owns -- `currentPos_`, the page cursor, the readahead frontier,
  the loop bounds, an adopted seek -- in the ROOT-READ domain (timeline +
  `readAhead()`), and every position that crosses its API in TIMELINE:
  `seekTo()`, `requestSeek()` and `setLoopBoundaries()` take timeline,
  `currentPosition()` answers timeline. The RT read, the readahead, the loop
  wrap and the re-root's own seek therefore needed no change at all; they
  were already consistent among themselves. (`docs/contracts/
  POSITION_DOMAINS.md` names the domain.)
- **The read-ahead is adopted by a seek, never in the middle of one.**
  `setReadAhead()` records a target; `seekTo()` (start) and the RT's adoption
  of a `requestSeek()` (locate, re-root) take it together with the position,
  so `currentPosition()` never mixes an old internal position with a new
  offset. Loop bounds are kept in timeline and re-derived at adoption.
- **twSpeaker publishes before it seeks**: `twComponent::publishPathLatency()`
  of the root the engine is about to play (the root below the master in a
  closure, which lacks the master lane's inserts) at `startOutput()`, at every
  `requestSeek()`, and at both directions of a re-root. The re-root warm-up and
  its warm/cold probe name the page the re-root's seek will READ (timeline +
  the pending read-ahead), as does `warmFrozenLane()` for a count-in.
- **Meters follow**: `twLevelProbe` measures its tap at `pos + path(tap)`, so
  a track meter and the master meter show what is heard at the playhead (a
  latent track's own output carries its material `path` later). Not a new
  conversion: D6's heard-position term (device latency + D) is still M11's.
- **What the positions mean now.** The transport position, the published and
  drawn playhead, the locator, the loop bounds, the live lane's gate position
  and the record anchor are all TIMELINE, as before PDC; the device plays the
  timeline's own frame at that position (the drawn playhead still leads what
  is heard by the device output latency, shell inv. 6 unchanged). A take
  recorded over a latent mix is placed exactly as before #524
  (`latency_record_over_latent_mix`: record_punch's numbers, and the same
  input position code at the take's start).
- **The live lane is untouched (M10).** In LinearSplit the RT adds the ring at
  the TIMELINE block start to a root that is now read on time, so a performer
  hears the backing on time and the monitored input late by its live chain's
  latency, as before PDC (the constrain-off backing delay D is M10's). In
  Closure the pump sums its frozen inputs unaligned at its own position, as
  before.
- **A latency change while playing** is picked up at the next start, locate
  or re-root (each republishes); in between the mix stays coherent and is
  heard early or late by the change. The immediate crossfaded jump is M8's.
  *(Built by M8, QBX-413.)*
- **Gates:** `qxa.latency_playback_aligned` (dry-L / latent-R at Latency 4800
  on the capture backend: from 0, the left onset in the dry control's band
  6618 +- 16, lag 0 and R == L over the capture; from a locate and across a
  live locate, lag 0 and R == L; `maxMissPages="0"`) and
  `qxa.latency_record_over_latent_mix` (a regression guard: it passes on
  #524's head too), and `playback_test` "proposal 60 M6" (a position-naming
  root: start, live locate and cycle wrap read the root at P + read-ahead,
  `currentPosition()` stays timeline). Sabotaged arm by arm:
  - `seekTo()` without the read-ahead: the playback case, the record case
    and `playback_test` all fail.
  - The RT's seek adoption without it: `playback_test` fails.
  - `currentPosition()` leaking the root-read position: `playback_test`
    fails. The record case did NOT bite here; the punch's placement comes
    from the input stream, not from the published playhead.
  - Loop bounds not offset: the record case and `playback_test` fail.
  - twSpeaker not publishing: the playback case fails.
  - The probe not shifted: the meter check fails. This took a fix to the
    verb first: assert-meter now freezes every page the probe may read,
    because a miss reads as silence.
  - NOT gated: the re-root warm-up/probe naming the root-read page. It needs
    a closure plus latency; every reroot case stayed green with it reverted.
    Also not gated: the count-in warm-up's offset, and a locate republishing
    after a latency change.

**Correction from the build, M7 (QBX-412, 2026-12-11).** As built:

- **Measured first, on main after M6 (`ac422abe`).** An arrangement placed
  as an asset over two latent inserts (2000 frames), against a dry lane:
  the right channel rendered 2000 frames LATE, and a sampler layer linked to
  a latent arrangement (1000) played 1000 late. The measurement also found
  a hazard the plan did not name. The latency walk reached the placement
  through twView's position-independent `getComponentFn`, i.e.
  `SCut::getRootComponent()`, which answers the built READER (path 0) once
  one exists and the CONTENT's root (path = the inner latency) before. So
  `assert-path-latency` on the asset's lane said `path=2000` and the dry
  lane `align=2000` until something built the reader, and the render (reader
  built by then) saw 0. With an aligned capture that fallback compensates
  the inner latency TWICE (measured by the sabotage arm that removes the fix
  below: the outer root read ahead for the inner latency, and the dry
  channel came out 2000 frames EARLY).
- **The capture (`SCut::buildCapture_`)** freezes its content's resolved
  component from `readBase + path(component)`, the value the main thread
  PUBLISHED (an atomic load; the capture is built on a revalidator worker,
  where the walk may not run). Capture index i is the content's material
  for position i. With every latency 0 the read is the old one (inv. 7).
- **The placement is a latency SOURCE.** `SObject::isLatencySource()` (true
  for `SCut` and `STakeStack`) is handed to `twTrackMix::insertClip`, which
  marks the clip's twView (`setLatencySource`): no latency inputs, path 0,
  whatever `getComponentFn` answers. A folder's child track is not a source;
  its path is real graph latency the clip sum aligns (M4).
- **A path change moves no content epoch**, so the capture's epoch stamp
  cannot see one. `SProject::publishLatency()` now ends with
  `latencyPublished()`, and `SCut::onLatencyPublished()` compares the
  read-ahead its placements last HEARD (`heardReadComp_`/`heardReadAhead_`,
  set when a capture is published, deliberately NOT reset by
  `invalidateCapture()`) with the path just published. On a difference it
  drops the capture AND stales its own render path. Both halves are needed:
  the outer lane's pages frozen from the old capture are current by every
  epoch, and a render whose pages are all cached never pulls the capture
  (measured: 4 ms). A stamp that `invalidateCapture()` reset (the first
  version) missed exactly that case, because an unrelated action drops the
  capture through `arrangementChanged` and stales no page.
- **The sampler bounce** freezes from `base + readAhead`, `readAhead` being
  the content component's published path, read on the main thread into the
  bounce KEY; `sameAs` compares it, so a path that moved re-bounces the layer
  although the content's epoch did not move. The bounce line names it
  (", read N frames ahead (proposal 60 D8)", only when N > 0).
- **An offline render publishes every root first**
  (`SApplication::startRender()`, before the sampler settle). The render
  session publishes only its own root; an arrangement's path is published
  by `SProject::publishLatency()`. A latency change with no edit since (M3's
  cache moves and invalidates nothing) would otherwise leave a capture, or
  the settle's bounce key, at the old read-ahead.
- **Gates.** Both new cases fail on main as a whole (measured, above):
  `qxa.latency_asset_capture` (the author's gate. A: the inner latency
  alone, lag 0, R == L, exact onsets 54618 on both channels; B: a second
  latent insert OUTSIDE on the asset's lane, path 1000 and not 3000, lag 0,
  R == L; C: the inner Latency changed at runtime, the next render
  recaptures at 1480, lag 0, R == L; D: a save and a load, lag 0, R == L)
  and `qxa.latency_sampler_bounce` (A: two NassauDigital tracks, one linked
  to a dry arrangement and one to a latent one, lag 0, exact onsets 54619,
  R == L, a two-sided energy band; B: a runtime change re-bounces by the
  read-ahead alone, generation 3, lag 0, R == L).
- **Sabotage** (each arm alone, rebuilt, restored from saved bytes; the
  harness is on QBX-412):

  | arm | caught by |
  |---|---|
  | the capture read at `readBase` (no read-ahead) | `latency_asset_capture` (A, B: lag 2000; C, D: lag 1480) |
  | twView ignores the latency-source mark | `latency_asset_capture` (the seam: lane path 2000, dry align 2000; audio: the dry channel 2000 EARLY, the double compensation) |
  | `SCut::isLatencySource()` false | `latency_asset_capture` (the same as the arm above) |
  | `latencyPublished()` never emitted | `latency_asset_capture` (C: 520 early) |
  | `SCut::onLatencyPublished()` returns at once | `latency_asset_capture` (C) |
  | the hook drops the capture but does not stale the render path | `latency_asset_capture` (C) |
  | the hook stales the render path but keeps the capture | `latency_asset_capture` (C) |
  | the heard stamp reset by `invalidateCapture()` (the first version) | `latency_asset_capture` (C) |
  | `startRender()` does not publish first | `latency_asset_capture` (C) and `latency_sampler_bounce` (B: 520 early) |
  | the bounce frozen from `base` (no read-ahead) | `latency_sampler_bounce` (A: lag 1000; B: 480) |
  | the bounce key ignores the read-ahead | `latency_sampler_bounce` (B: no generation 3, 520 early) |

  Every arm was caught; after the last one the harness rebuilt the restored
  tree and both cases passed.

- **Not built or not gated here:**
  - A FIRST capture whose build is in flight during the publication that
    moves its path has no heard stamp yet, so the hook cannot see it; it
    stays at the old offset until the next publication (every edit requests
    one, every offline render runs one). Not reproducible on demand.
    *(Corrected 2026-12-12, QBX-422: covered since M8. M8's walk counts an
    insert's own latency moving as a move of its output
    (`twPluginInsert::walkedOwn_`), so a path move bumps the content root's
    epoch -- the walk stores the path, then bumps -- and `buildCapture_`
    stamps the epoch BEFORE it reads the read-ahead: a build that read the
    old path carries a stale stamp and the next `ensureReader()` rebuilds it
    at the new offset; any applied action drops it too (`arrangementChanged`).
    "A path change moves no content epoch" above held for M7 alone.
    Measured on main `c82ca51f` with a test-only seam (not kept) that held
    the asset's FIRST build on its worker after it had read 2000 ahead, while
    the second fixture went to 480 (path 1480): (A) released before
    observing -- playback and the next render both lag 0, R == L; (B) held
    6 s across the render's own start publication -- the render found the
    stale stamp ("STALE, rebuild 1 of 2 (stamp 10, content 13)") and rebuilt
    at 1480. Both renders lag 0, R == L, onsets 54618/54618. The window left
    is a consumer's FIRST `ensureReader()`, which checks no stamp, between a
    stale publish and the next action or publication: the general
    stale-capture class of QBX-258, not observable here and not filed.
    `onLatencyPublished()` stays as the second line, and is still the only
    one for outer pages frozen from an old capture.)*
  - Playback of an aligned capture is not a case: the capture is a source
    and playback reads the outer root exactly as M6 gates. Checked by hand
    (the hand check in the PR).
  - A runtime latency change while the transport RUNS (M8): the hook fires
    on the next publication, which today is the next edit, render start or
    `assert-path-latency`; twSpeaker's own publication (its root only) emits
    nothing.
  - A latent SEND or key INSIDE an arrangement is covered by M5's sums and
    this read-ahead together; no case combines them.
  - The feel-flow bounce is a `RenderSession`, already read ahead by M4.

**Correction from the build, M8 (QBX-413, 2026-12-11).** As built:

- **A real change re-aligns at once.** `SPluginSlot::applyLatencyRead()`, on
  a change (never on a re-report of the cached value, trap T1), calls
  `realignForLatency_()`: `SProject::publishLatency()` now, not at the next
  render start or edit (M4's limit), and, queued to the next event-loop turn,
  `SAppContext::pluginLatencyChanged()`, which `SLiveMonitor::
  pluginLatencyChanged()` answers with `refresh()`: the live plan is
  republished (counted as `latencyRepublishes=` in `describePlan()`). Until
  M10 the plan holds no latency, so that republish carries nothing yet; it is
  the trigger M10 builds on.
- **"Exactly the pages that moved."** The latency walk now counts an
  insert's OWN latency moving as a move of its output (`twPluginInsert::
  walkedOwn_`, graph CONTRACT L1): the insert, everything after it on the
  walk and every sum whose align moved are staled; a sibling whose output did
  not move keeps its pages. Without it a project whose only path is the
  latent one moves no align, the root's epoch does not move, and the running
  flip below would take the OLD pages at the new offset.
- **A host edit is settled before it renders** (M3's and M4's "first render
  520 frames early", closed for CLAP). `SPluginSlot::notifyPluginEdited()`
  first runs `twPluginSlotProcessor::settleAfterHostEdit()`: the instances
  get their queued edits now (`twPlugin::flushParamEdits()`, QBX-332's flush)
  and the request that raises is answered as the poll answers it -- the
  processor try-locked, an in-flight render (one page) waited for only when
  an instance actually asked (`twPlugin::restartRequestPending()`), so an
  edit that moves no latency never blocks the main thread. Only then are the
  param epoch bumped and the path above staled. So no page is frozen with the
  new value under the old alignment, and `set-plugin-param` has moved the
  cache and the alignment by the time it returns. VST3 has no flush: its
  edit, and the `kLatencyChanged` it raises, still arrive inside the next
  `process()`, so for VST3 the first render after a host edit made while
  stopped is aligned for the OLD value (the M3/M4 limit stands there).
- **A running transport follows every publication, at once, under the flip
  crossfade (D12).** `SProject::publishLatency()` ends with
  `SAppContext::pathLatencyPublished()`; `SApplication` calls
  `twSpeaker::followPathLatency()`, which re-publishes the root the engine
  plays and calls `AudioEngine::setReadAhead(path, flipEpoch)`, the epoch
  being the root's content epoch right after the publication. So an inserted
  latent plugin, an edit, or a real change all reach a running engine. The
  RT, once per pull: HOLDS the old offset on old pages (it never adopts a
  page of epoch >= flipEpoch there); FLIPS when every page the pull will
  read at the new root-read position is of the new alignment and the
  frontier is past it -- read-ahead and root-read position move together,
  the timeline does not, nothing is a seek, nothing is dropped; and
  CROSSFADES the first N frames (the live lane's 2.5 ms, in engine frames)
  as `o + (d/N)(n - o)`. A shrink widens the readahead's window back to the
  new position's page. M6's sites set their target with `kAdoptAtSeek`,
  which a running flip never takes.
- **What "moves the capture by exactly the difference" turned out to mean.**
  The read-ahead moves by exactly the difference in one flip with one
  crossfade (`assert-playback-readahead`: `readAhead=2400|...|flips=1|
  fade=120|`). What is HEARD does not move at all: the old pages at the old
  offset and the new pages at the new one carry the same material at the
  same timeline frame, which is D11 ("playback starts on time, only D is
  heard") holding across the change. D12's "the backing repeats or skips the
  difference once" is true of a change of D (M10), where the backing is
  meant to be heard later; for a change of path(root) it would be the
  symptom of a flip taken without the re-aligned pages, which is exactly what
  the epoch gate (T4's rule, applied to the root read) prevents. The blend is
  written `o + t(n - o)` so that equal streams blend to exactly the stream,
  and the playback gate is byte identity with a dry control. The shape of the
  blend between DIFFERENT streams is gated per sample in `playback_test`.
- **Gates:** `qxa.latency_fixture_render` (B) flipped: the first render
  after `set-plugin-param` is at lag 0, R == L, `realigns=1`.
  `qxa.latency_runtime_change_playback` (capture backend): a dry control;
  4800 -> 2400 and 2400 -> 7200 while playing, each one flip of 120 frames,
  the capture BYTE-IDENTICAL to the control over 96000 frames that span the
  change (a stall, a jump or a misalignment each break it); fifty same-value
  resets while playing, 0 changes, no realign, no flip, still identical (the
  livelock shape with alignment armed); the latent track alone (the dry one
  muted) 7200 -> 2400, identical to its own control.
  `qxa.latency_change_republishes_live_plan`: one republish for a real
  change, none for a same-value edit or fifty same-value resets.
  `playback_test` "proposal 60 M8": every pulled sample is old@old, the
  linear blend, or new@new, across a shrink of more than a page, a grow
  inside one and a grow across one with slow pages; the timeline advances by
  exactly the frames pulled; no short pull; a `kAdoptAtSeek` target is never
  flipped to. `plugins_test` "proposal 60 M8": a real change stales the
  latent insert and what follows it, not its source, and a re-publication
  moves nothing. The playback case's (F) runs the VST3 twin, whose change is
  found by the slot's POLL: the realign's publication is the only one, the
  read-ahead flips, R == L from 1.25 s on. New verb: `assert-playback-readahead`; new fields:
  `realigns=` (assert-plugin-latency), `latencyRepublishes=`
  (assert-live-plan).
- **Merged with M7 (#528) after it.** `SProject::publishLatency()` raises
  both: M7's `latencyPublished()` (the captures compare their read-ahead)
  and then M8's `pathLatencyPublished()` (the engine follows). M7's
  `qxa.latency_sampler_bounce` (B) asserted M3's limit, so it failed on the
  combination (generation 2, not 3, with every audio check passing). It now
  asserts the stronger result: the FIRST render after `set-plugin-param` is
  already aligned (generation 2, lag 0, onsets 54619, R == L), and after the
  poll the next render bounces nothing (still generation 2). M7's sabotage
  arm "the bounce key ignores the read-ahead" was caught by (B)'s
  generation 3; on the combination the edit's own content epoch re-bounces
  the layer, so that arm is not re-measured here. M7's "not built" item on a
  change while the transport runs is answered by this milestone: the
  realign publishes at once, so the hook fires then.
- **Sabotaged arm by arm** (each alone, rebuilt, restored from the harness's
  own bytes):
  - All of M8 off at once (no settle, no realign publish, no engine follow,
    no flip, no live republish -- main plus the seams): all four new gates
    fail (`latency_fixture_render` (B) 520 frames early again;
    `latency_runtime_change_playback` no flip, the capture differs;
    `latency_change_republishes_live_plan`; `playback_test`, no flip in
    any scenario).
  - No settle after a host edit: `latency_fixture_render` (B) (520 early)
    and the playback case (the flip and the identity).
  - The realign does not publish: the playback case, through (F) only. On
    the CLAP route the edit's own coalesced publication, one event-loop turn
    later, re-aligns too; the realign's publication is the only one on the
    POLL route (VST3, a plugin's own GUI or preset).
  - The engine not told (`pathLatencyPublished` empty): the playback case
    (no flip; the read-ahead stays, the material jumps by the difference).
  - No epoch gate on the flip: `playback_test` (grow scenarios: old pages
    played at the new offset). The qxa case does NOT bite: on its light
    graph the re-aligned page is in before the RT's next pull.
  - No hold: `playback_test` scenario (3), the slow pages (8312 samples of
    the new alignment at the old offset).
  - No readahead window back to a shrink's page: `playback_test` scenario
    (1): no flip within 20 blocks AND a short pull -- without it the hold
    left the old offset with no page, i.e. a stall.
  - No crossfade (a hard cut): `playback_test`.
  - The crossfade written `(1-t)o + t n`: the playback case (identity
    broken by rounding) and `playback_test`.
  - The walk not counting an insert's OWN latency: `plugins_test` "proposal
    60 M8" only. No qxa bites (the edit's own invalidation follows within
    microseconds, and on the light graph the pages re-freeze before the RT
    looks).
  - The live plan not republished: `latency_change_republishes_live_plan`.
  - THE T1 SHAPE, the rejected design: every honoured restart invalidates
    and re-aligns: `latency_cache_follows`, `plugin_restart_no_livelock`,
    `latency_fixture_render`, `latency_change_republishes_live_plan` and the
    playback case's (D), through the exact counters. The capture itself
    stayed identical: the stale-page fallback serves the same audio while
    the pages churn, so the livelock is a counter, not a sound.
- **Not gated:** the cycle path of the readahead's widened window (a shrink
  pending across a page while cycling); a flip whose old page ends inside
  the fade (the fade is then shortened; no case lands there); the resample
  path of the flip (device rate != project rate: the blend is applied at the
  engine rate, before the resampler, but no case runs it); a change found by
  the poll on the CLAP route (a plugin's own GUI or preset load; no headless
  driver -- the VST3 route stands in for it); the live plan carrying
  anything latency-related (M10); Windows and macOS. VST3's first render
  after a host edit made while stopped is still aligned for the OLD value
  (no flush in VST3), and a VST3 change while playing plays the new latency
  under the old alignment until the poll (about 100 ms).

**Correction from the build, M10 (QBX-414, 2026-12-12).** As built:

- **Measured first, on main (`c82ca51f`, capture backend, file input
  `test_gapsaw.wav`).** Two armed tracks on one input, dry left and through
  `tw.test.clap.latency` at 4800 right: the onset difference was 4800. Two
  `tw.test.clap.sine` tracks played by one live note, one through a 4800
  effect: 4800. A backing clip with a latent (9600) track armed while playing:
  the read-ahead stayed 9600 with no flip and the backing's first onset after
  the arm was the clip's own frame (143921), while the monitored input was
  heard 9600 late -- nothing delayed the backing.
- **The plan's latency (§3.4).** `twLivePlan::computeLatency(constrain)` on
  the main thread, from the PUBLISHED values (each insert's cached latency;
  each frozen root's `pathLatencyFrames()`): per track `ownLatency` (its
  inserts in series, a bypassed one included, D13), `linLatency` (its latest
  live child), `livePath`, `alignDelay` (`parent.linLatency - livePath`, the
  real delay line at the parent's sum), and the READ OFFSETS of its frozen
  inputs and of a positional source. D is `livePath(output)` (`liveLatency`),
  `backingDelay` = D, or 0 with constrain on. The read offset of a frozen
  input at sum t is `path(input) + S(t) - D`, S(t) being the latency between
  t's sum and the plan's output (t's inserts, its own alignment line and
  everything above): with constrain off that is `path(input) -
  t.linLatency`, so a frozen input lands on the live children's alignment at
  every live sum, folders included, not only at "the folder and master sums"
  with a single D; with constrain on it reads AHEAD by what the live sums
  after it add, so the backing leaves the plan undelayed.
- **The metronome is a POSITIONAL source** (`twLiveTrackPlan::positional`):
  aligned by where it is pulled (`inputOffset = S - D`, so `pos - D` at a
  plain live sum), never by a delay line, and it does not raise its parent's
  `linLatency`. It is pulled at that offset while STOPPED too, so a count-in
  runs into the take with no gap of D between its last click and the first
  bar's (a count-in click closer than D to the count-in's end is cut; at
  120 BPM that needs D > 480 ms).
- **The RT read is SIGNED.** The root is read at `P + path(root) - D`, which
  over a dry mix is BEHIND the timeline. The engine keeps `currentPos_ >= 0`
  and owes a LEAD-IN of silence for a root-read position below 0
  (`leadInFrames()`), served first and counted as produced; a seek, a flip and
  a cycle wrap may land in it (`setRootReadPos_`, `takeLeadIn_`). Arming at
  timeline T < D therefore plays `D - T` frames of silence and then the
  backing from its start: the backing "repeats the difference once" (D12).
  `assert-playback-readahead` prints the signed values and appends
  `backingDelay=` and `leadIn=`.
- **When D reaches the RT** (`twSpeaker::setLiveBackingDelay(D,
  alignEpoch)`): in `SLiveMonitor::publishPlan()`, before the pump adopts the
  plan and before a closure re-root. Which pages the flip waits for was the
  open question (T4): a change of D ALONE moves no page, so the flip takes
  epoch 0 and the next pull flips with no hold (holding the CURRENT epoch,
  the first version, refuses the page the old offset is playing); an arm or
  disarm re-wires the master, so the flip waits for the newer of the walk's
  epoch and the plan's ring gate when that is newer than the page the RT
  serves, and the ring gate is raised to the epoch after the publication, so
  ring and root flip together.
- **A defect M8 left, found here.** `twSpeaker::setLiveMasterClosure()` runs
  on EVERY plan publication and re-synced the read-ahead with `kAdoptAtSeek`
  each time, which replaced a pending RUNNING flip with one that waits for a
  seek. Measured: constrain toggled while playing published D = 0 and the
  read-ahead stayed at -9600 for the next five seconds. It re-syncs only when
  its root moves now. (On main it could cancel an M8 path-latency flip the
  same way if a live plan republished while one was pending.)
- **The delay lines** are `twLivePlan::DelayLine`s, allocated by
  `finalize(previous)` (no allocation on the pump), one per delayed track and
  one per LATENT insert for the D13 bypass copy (the processor's own bypass
  copies undelayed, so the pump feeds the line every block and outputs its
  delayed copy while bypassed). They are STATEFUL across plans: at adoption the
  pump carries each line's history to the new plan's line with the same
  (track key, slot) (`carryDelayLine`), the new line is sized to hold the old
  tap too (a line whose delay drops to 0 is kept at 0), and a moved tap is
  crossfaded from the old one over `fadeFrames` (the RT's 2.5 ms). A line with
  no history (a delay inserted into a running stream) fades out of the
  undelayed stream, is silent for the delay and fades in. A frozen input whose
  read offset moved is read at both offsets for the same crossfade. Plan
  tracks carry a `key` (the STrack's address, a fixed tag per synthetic node).
  *Correction (QBX-452, 2026-12-18):* the carried history was capped at the
  old line's frames run since ITS adoption, so a plan adopted and replaced
  with no block between dropped it and the line read silence for its delay.
  A line now counts its history itself (carried, grown per written block,
  capped at its capacity); playback CONTRACT item 7's QBX-452 amendment.
- **Constrain** is `SOpt::ConstrainDelayCompensation` =
  `transport/constrainDelayCompensation`, default off, a `Group::Recording`
  row in `sprefgroups.cpp` and in shell inv. 81's table; an Options -> Audio
  checkbox and a palette toggle (`Cd`) read and write it. The plan signature
  asks it, so any writer republishes the plan.
- **Seams:** `assert-live-plan` appends `backingDelay= liveLatency=
  constrain= lat=<name>:<own>/<livePath>/<align>/[<offsets>]/<inputOffset>`;
  `assert-audio-onset afterInputFrame` maps an input frame to a capture frame
  through the file input's own pacing anchor (`AudioInput::
  streamStartHostNs()`) and CaptureBackend's host-time block log;
  `assert-project-surfaces` appends `|constrain=`, and
  `project-surface-trigger item="constrain"` clicks the toggle.
- **Prose flipped:** shell inv. 36 (and new inv. 97, 98), the transport
  readout's tooltip, the badge and chain-footer tooltips, the pluginui and
  track CONTRACTs' mounts paragraphs, playback CONTRACT item 7,
  `PROJECT_OVERVIEW` §5.
- **Gates.** All four new cases fail on main as a whole (the measurement
  above; their sections by the arms below):
  `qxa.live_backing_delay` (the control's backing onset 143921 +- 16 and the
  monitored lag of the lane alone, 3674 measured; armed while playing: one
  flip to -9600 with a 120-frame fade and the backing's next onset at exactly
  153521, i.e. +D once, while the monitored lag is 13307 = the chain + the
  lane: ALIGNED within the lane's own one-block jitter, which the control
  shows; constrain on through the transport toggle: a second flip, the next
  backing onset at 335921, undelayed, the input still 13306 late; constrain
  off through `set-option` reaches the plan), `qxa.live_lanes_aligned` (2400
  and 7200 on one input: onset difference exactly 0 with constrain off, with
  the 2400 insert bypassed and with constrain on; two sines on one live note,
  one through 4800: 0 with constrain off and on), `qxa.live_backing_delay_pump`
  (a live folder's unarmed child and, under a Closure, an unarmed top-level
  track, read by the pump at +9600), `qxa.live_metronome_backing_delay` (the
  click at +9600 on its grid, back with constrain on), `playback_test`
  "proposal 60 M10", `check_pref_groups`.
- **Sabotage** (each arm alone, rebuilt, restored from the harness's own
  bytes; the four cases, plus `playback_test` where named):

  | arm | caught by |
  |---|---|
  | the RT ignores D (`setLiveBackingDelay` stores 0) -- main's behaviour | `live_backing_delay` (no flip, backing at 143921 after the arm), `live_backing_delay_pump` (the top-level backing, read by the RT) |
  | no alignment lines (`alignDelay` 0) | `live_lanes_aligned` (every section, audio and instruments, and the seam) |
  | THE REJECTED DESIGN: constrain drops the live alignment | `live_lanes_aligned` (C) and the instruments with constrain on |
  | THE REJECTED ALTERNATIVE (Cubase/Logic): constrain bypasses the latent plugins | `live_backing_delay` (the monitored input no longer late by the chain), `live_lanes_aligned` (C, D) |
  | constrain ignored (D always the live latency) | `live_backing_delay` (C: no second flip, backing still delayed), `live_lanes_aligned` (seam), `live_metronome_backing_delay` (C) |
  | the metronome pulled at pos | `live_metronome_backing_delay` (B) |
  | frozen inputs read at pos in the pump | `live_backing_delay_pump` (B's folder child, every onset of C) |
  | no lead-in (a negative root-read clamped to 0) | `playback_test` "M10" only: every qxa arm lands at a positive root-read |
  | the pump's bypass copy undelayed (no D13 line) | `live_lanes_aligned` (B) |
  | no history carried into a rebuilt plan's line | `live_lanes_aligned` (A': a 4800-frame hole) |
  | `setLiveMasterClosure` re-syncs on every publication (main's code) | `live_backing_delay` (C: the constrain flip cancelled) |
  | `check_pref_groups`: the row missing from `sprefgroups.cpp`, in the wrong group, or missing from inv. 81's table | the checker, all three |
  | the ring gate not raised to the publication's epoch (T4; `twlive::ringGateEpoch` returns the plan's) | `playback_test` "M10 T4" (the gate open on 12 of 15 pulls before the root flipped). No qxa: on the cases' graphs the walk's bump and the wiring's land microseconds apart |
  | a D-only change holding the CURRENT epoch (the first version; `twlive::backingFlipEpoch` returns `after`) | `playback_test` "M10 D-only" (8 short pulls while the flip waits: the old offset refused its own pages). No qxa: there the next pull flips before the old offset leaves its held page |
  | the pump's frozen-offset crossfade off (a hard cut) | `playback_test` "M10" pump crossfade. No qxa measures the blend |

  The first harness run also failed `live_metronome_backing_delay` under
  arms that cannot touch it: with the click on before Play its lane opened
  the device and the capture's start wandered against the transport (25
  stripped blocks, then 1). The click is now switched on after Play (the
  frozen lane opens the device), stable over five runs, and those arms were
  re-run.
- **"Exactly", and where it is not.** The backing's delay, the live paths'
  alignment with each other and the click are exact (an offset read, the same
  pump block, a positional pull). The monitored input against the backing is
  measured through the input's host time, which carries the lane's own
  latency (the ring, the pump's lead, the RT block), jittering by about a
  device block; the case bounds it as the chain plus a lane of 1024..8192 and
  shows the control's lane beside it. The chain's own delay is exact by the
  fixture (M1).
- **KNOWN LIMIT, ACCEPTED BY THE AUTHOR (2026-12-12): M10 merges alone,
  ahead of M11.** (REMOVED by M11, QBX-415: see its correction below.) With constrain OFF, a take recorded while monitoring through
  a latent chain lands D frames LATE until M11 (QBX-415) subtracts D inside
  `SRecordPlacement`: the performer plays against the backing delayed by D,
  and the placement still assumes the undelayed one. No guard is added for
  it. With constrain on, or with no latent live chain, D is 0 and placement
  is unchanged.
- **Not built here:** the heard playhead and meters (M11; built by QBX-415); D10 in the live lane (automation and the note feed at the
  material's position; the pump still passes 0; automation built by
  QBX-426, the note feed not); the metronome crossfaded
  across a D change (it jumps). *(The metronome: built by QBX-428, 2026-12-13,
  as a once-and-whole rule rather than a crossfade; shell inv. 97 item 5.)*

**Correction from the build, M11 (QBX-415, 2026-12-12).** As built:

- **Measured first, on main (`ac044d44`, capture backend).** A 10240-frame
  instrument chain (`tw.test.clap.sine` then `tw.test.clap.latency`) armed
  for MIDI and monitored, so D = 10240 (the plan said so). An audio take
  (record_punch's, punched 48000..192000) beside it was placed with
  `comp=-5824` with constrain off, on, and toggled: D frames late, M10's
  accepted limit. The MIDI half of the same press put its first note at
  45725 with D on and 45375 with constrain on: D in neither. MIDI out, the
  same chain armed while playing, sent notes due at 48000 and 96000 at about
  48268 and 96877 in the capture's engine frames: D EARLY against the backing
  it is heard with. Main has no seam for the meters or the playhead; its code
  is the sabotage arms' "main" rows below (meterLag=1024, drawnLag=0).
- **The one function** is `SApplication::heardLatency()` = `{output,
  backingDelay}`: the output term is M9's `outputLatencyFramesProject()`, D
  is `twSpeaker::liveBackingDelay()` (the value the last plan PUBLISHED and
  the RT reads the root with; 0 under constrain and with no lane).
  `heardLatencyFramesProject()` is their sum; `heardLatencyFrames()` is its
  transport-gated form and replaces `meterLatencyFrames()` (renamed; it was
  the device latency alone). `outputLatencyFramesProject()` stays, as the
  readout's number (shell inv. 36) and as the term.
- **Placement (D4).** `SRecordPlacement::backingDelayProj`, in the one formula
  (`placementFrame = P0 + k + compensationFrames()`, compensation `-in - out
  - D + user`), with the derivation's D line in `srecordplacement.h`. D is
  read WITH THE ANCHOR, beside the output term (shell inv. 22: the transport
  edge that publishes the take's plan comes after `start()`), and is constant
  for the take. `describe()` appends ` backingDelay=`, and
  `assert-recorded-clip backingDelayFrames=` asserts it.
- **The MIDI clock (inv. 25).** `SPlayheadClock` takes the heard latency.
  The MIDI-OUT pump passes `heardLatencyFrames()` fresh on every publication,
  so MIDI out follows a change of D at once, like the backing (D12). The MIDI
  RECORDER passes the value it read with the take's FIRST anchor and holds it
  for the take (`takeHeard_`): its messages are mapped at the stop through
  the LAST anchor, so a clock that followed D would have mapped the notes
  played before a change at the new D, and an audio and a MIDI take of one
  press would disagree. This was not in the plan; it is inv. 22's rule
  carried over. `describe()` appends ` heard= backingDelay=`.
- **The meters and the drawn playhead (inv. 6, rewritten).** Both are
  `heardPositionOf( published locator )` = the locator less
  `heardLatencyFrames()`, floored at 0: the metering pump's `pos`, the
  playhead poll's emission (and a locate's), and `drawnPlayheadPos()`, which
  the arranger's cursor (`SMVActualView::localPlayhead()`, so its
  arrangement-tab derivation and the follow too), the transport readout and
  the recording overlay read. Each meter's probe still reads its tap at pos +
  path(tap) (M6), the author's decision. What did NOT move: the raw locator
  stays the transport's (engine, recorders, seeks, the MIDI pumps' wrap
  counting), and an EDIT at the playhead (`localLocatorPos()`: split, the
  head's automation write tick) still acts at the raw locator, as the mixer
  strip's write and the verbs do. Moving edits onto the heard position would
  be automation-write latency compensation, which is not M11's.
  Consequences, stated in inv. 6 as built: the cursor stepped back by out + D
  at a play start (the first material heard is the locator's minus D) and
  forward by out + D at a stop, where the gate drops to 0. **Superseded by
  the author's hold-and-settle rule, QBX-424: see the correction after this
  one.**
- **Seams:** `assert-heard-position` (new): `describeHeardPosition()`'s
  `out= backingDelay= heard= meterLag= drawnLag= playing=` (the lags are what
  the two pumps EMITTED, each against the raw locator it converted) plus
  `viewLag=` (the master arranger's cursor between two raw reads) and
  `readoutLag=`.
- **Gates.** Both new cases fail on main as a whole (the measurement above),
  their sections by the arms below. `qxa.record_heard_backing_delay` (A:
  constrain off, comp -16064, backingDelayFrames=10240, MIDI heard=11264 and
  notes at about 35400/71400 against main's 45725/81725; B: constrain on,
  comp -5824, heard=1024, notes at about 45400/81400; C: D read with the
  anchor, constrain switched on after the performance and before the take
  ends, both takes keep A's D). `qxa.heard_position_backing_delay` (A: every
  lag 11264 while playing, a locate draws its heard position at once, MIDI
  out at 58240/106240 +- 4096 against main's ~48268/96877; B: stopped, every
  lag 0; C: constrain on, every lag 1024, MIDI out on time).
- **Sabotage** (each arm alone, rebuilt, restored from the harness's own
  bytes; the two cases):

  | arm | caught by |
  |---|---|
  | D ignored by the heard conversion (`heardLatency()` returns D = 0) -- main's behaviour, every consumer | `record_heard_backing_delay` (A and C: comp, backingDelayFrames, MIDI heard= and notes), `heard_position_backing_delay` (A: every lag 1024; MIDI out at 48000/96000) |
  | THE REJECTED ALTERNATIVE: the placement ignores D (the recorder stores 0) | `record_heard_backing_delay` (A, C: the audio take only; the MIDI half stays right) |
  | THE REJECTED DESIGN: D subtracted even with constrain on (the plan's live latency instead of its backing delay) | `record_heard_backing_delay` (B: comp -16064, heard=11264), `heard_position_backing_delay` (C: lags 11264, MIDI out late) |
  | the MIDI recorder follows D (re-read on every anchor, not held from the first) | `record_heard_backing_delay` (C: the notes at B's positions) |
  | the playhead poll emits the raw locator | `heard_position_backing_delay` (A, C: drawnLag=0, readoutLag=0) |
  | the arranger's cursor reads the raw locator | `heard_position_backing_delay` (A, C: viewLag=0) |
  | the transport readout shows the raw locator | `heard_position_backing_delay` (A, C: readoutLag=0) |
  | the meters on the device latency alone -- main's meter | `heard_position_backing_delay` (A: meterLag=1024) |
  | MIDI out on the device latency alone -- main's pump | `heard_position_backing_delay` (A: MIDI out at 48000/96000) |
  | the MIDI recorder on the device latency alone -- main's recorder | `record_heard_backing_delay` (A, C: heard=1024, notes at B's positions) |
  | the heard latency not gated by the transport (applied while stopped) | `heard_position_backing_delay` (B: lags 11264 while stopped) |
  | a locate while playing emits the raw locator | `heard_position_backing_delay` (A: drawnLag=0 right after `set-locator`) |
- **The late take is gone**: M10's KNOWN LIMIT (above, and shell inv. 97)
  is rewritten as history.
- **Not gated:** the drawn cursor in an ARRANGEMENT tab (its derivation takes the
  heard master frame; only the master view's lag is asserted); the
  recording overlay's end and the follow-playhead page flips on the heard
  position (no seam reads either under playback); the cursor's step back at
  a play start and forward at a stop as pixels (the stopped lags are
  asserted, 0); an audio take's PHYSICAL position (the position code at a
  take's start is no closed form once a run's input stays open between
  takes, and is coarser than P0's jitter: the exact gate is the recorder's
  terms, and the MIDI half is the physical one); a looped or punched MIDI
  take under D (the cases punch the audio half only through the region; the
  MIDI recorder's loop arithmetic is unchanged); real devices, Windows and
  macOS. Deliberately unchanged: the feel-flow panel's compliance label
  reads the raw locator (a readout of the performance analysis, not a
  meter), and automation written from a control while playing lands at the
  raw locator (see above).
- **A flake found and fixed in the new case itself:** the first version of
  `heard_position_backing_delay` located at raw 110000 to gate the locate,
  about 35 ms after key 67's note-on was due; a locate drops the MIDI-out
  queue, and once in 13 runs (the S7 arm's run, whose sabotage cannot touch
  MIDI) the note was dropped unsent. The locate is at 135000 now, after the
  last note-off, and the S12 arm (a locate emitting the raw locator) still
  fails it. Over 12 further runs (8 before the move, 4 after) the MIDI-out
  offsets stayed within 1000 frames of the expected 58240/106240 and
  48000/96000 (tolerance 4096),
  and the MIDI take's first note at 35275..35475 (D on) against 45650..45875
  (constrain on), the difference 10240 within the clock's band.

**Correction from the build, M11 follow-up: HOLD AT PLAY, SETTLE AT STOP
(QBX-424, 2026-12-12).** M11 merged (#535) with the drawn playhead stepping
back by out + D at Play and forward by out + D at Stop. The author's rule
(convention heard-playhead-hold-and-settle, stated): the cursor holds at
Play and the locator settles at Stop. As built:

- **Measured first, on main (`ec097d27`, M11 alone; D 10240, out 1024).**
  Played from 48000, the arranger's cursor read 36736 right after Play (the
  step back, -11264); at Stop the locator, and the cursor with it, went to
  120704 where the last drawn position had been 109440 (the step forward,
  +11264).
- **The hold.** `heardPositionOf()` never returns less than a hold floor
  while the transport runs: the locator Play started from
  (`setPlaying(true)`), the position of a LOCATE while playing
  (`setGlobalLocatorPos()`), and the cycle's start after a CYCLE WRAP (the
  playhead poll sees the locator move back into the cycle region with a span
  across the jump under one second). The meters, the arranger cursor, the
  readout and the overlay read that one function, so all of them wait. The
  Play edge polls the playhead at once, so the run's first drawn position is
  the start. Decision on the two the author left open: a locate HOLDS at the
  new position (M11 drew its heard position, out + D before it, so it
  stepped back too) and a wrap HOLDS at the cycle's start (the end of the
  cycle is in fact still heard for out + D after the wrap; the cursor waits
  rather than show it).
- **The settle.** `setPlaying(false)`: every caller stops the speaker first,
  so the locator is final; one last poll while still playing draws the heard
  position and the locator is set to it. Checked, and how each still holds:
  record-stop ends both takes BEFORE it stops the transport, so a take's end
  and content never see the settle; `locatorAfterRecord=return` and a
  MIDI-only take's return to the record start move the locator AFTER the stop,
  so they win (`stay` now leaves the heard position, `record_locator_stay`
  unchanged); a transport stopped while a take still runs does NOT settle (a
  running MIDI take reads the locator for its stop frame); the automation
  write pass ends at the RAW stop position, as before; the MIDI-out pump's
  all-notes-off goes out at the same edge, and its next run starts from the
  settled locator; a count-in runs with the transport stopped (nothing to
  settle), and a stop during a pre-roll settles and cancels the preamble as
  before.
- **Seam:** `assert-heard-position` appends `describeHeardHold()`:
  `holdFloor= drawn= playStartStep= stopStep= settled= wrapHolds=`.
- **Gate:** `qxa.heard_playhead_hold_settle` (RUN_SERIAL): (A) D 10240, Play
  from 96000: holdFloor=96000, playStartStep=0; a locate to 300000 drawn at
  300000 at once; Stop: stopStep=0, settled=1, every lag 0. (B) Constrain on
  (out alone): playStartStep=0, stopStep=0. (C) A cycle 96000..144000 played
  from 120000: the floor moves to 96000 at the wrap. (D) The transport
  stopped during a MIDI take: settled=0, stopStep=11264, and record-stop
  returns the locator to 96000. `heard_position_backing_delay`'s locate
  assertion now reads the hold (holdFloor=200000|drawn=200000).
- **Sabotage** (each arm alone, rebuilt, restored from the harness's own
  bytes):

  | arm | caught by |
  |---|---|
  | no hold at Play (the floor left at 0) | `heard_playhead_hold_settle` (A, B: playStartStep=-11264 / -1024, holdFloor) |
  | the floor ignored altogether (M11's code) | `heard_playhead_hold_settle` (A, B, the locate), `heard_position_backing_delay` (the locate) |
  | no hold at a locate | `heard_playhead_hold_settle` (A), `heard_position_backing_delay` |
  | no hold at a cycle wrap | `heard_playhead_hold_settle` (C) |
  | THE REJECTED DESIGN: no settle (M11's forward step) | `heard_playhead_hold_settle` (A, B: stopStep=11264 / 1024) |
  | a settle even while a take runs | `heard_playhead_hold_settle` (D). The existing record cases (live_input_device_after_take, midi_record_cycle_offset, live_recording_delete_refused, track_head_monitor_lit, record_heard_backing_delay, record_locator_stay, midi_record_placement, record_punch) all PASSED under it: none asserts where a take ends after a transport stopped mid-take, so (D) was added |
  | the automation pass ends at the settled locator, not the raw stop | nothing (`mixer_write_pass` passed): NOT GATED |

- **Not gated:** the automation pass's end at a Stop (above); the Play-edge
  poll on its own (removing it changes nothing observable, because the hold
  already keeps the first poll at the start; it is what lets the seam read
  the Play edge exactly); the cursor at a wrap as pixels (the floor is
  asserted, the drawing is the same function); a stop during a pre-roll;
  real devices, Windows and macOS.

**Correction from the build, M12 (QBX-416, 2026-12-13).** As built:

- **Measured first, on main (`2b6d5cd2`, M1-M11 and QBX-424).** The
  milestones had flipped almost every §7 row in their own commits: shell inv.
  36 and 81, the transport readout's tooltip, the badge and chain-footer
  tooltips and `PROJECT_OVERVIEW` §5 in M10; shell inv. 6 in M11; the track
  and pluginui CONTRACTs in M4 and M10; `ACTIONS.md`, `sstdmixer.h` and
  `send_lane_shape.qxa` in M5. §7 now names the milestone and ticket on each
  row. What was LEFT STALE was text that a milestone had already flipped once
  to "... until M10" or "not yet: ... (M7), ... (M10)" and the later
  milestone did not revisit: the plugins CONTRACT's "Not yet: captures and
  bounces (M7), the live lane (M10)", `spluginslot.h`/`.cpp` ("the live lane
  is not until M10", "Reported, not yet compensated"), the
  `plugin_ui_strip_and_editor.qxa` comment ("the live lane does not (M10)"),
  `POSITION_DOMAINS.md` ("The live pump (M10) does not read ahead yet"), the
  mix CONTRACT A4, `twgainstage.h`, `twpluginslotproc.h` and
  `slivemonitor.h` ("until M10 gives it live path latencies"). Each now says
  what is true: M10 built live path latencies, delay lines and D, and did NOT
  build D10 in the live lane.
- **The user-facing strings needed no change.** Each was checked against the
  code it describes (`smainwindow.cpp` `showLatencyReading()`,
  `splugineffectstrip.cpp`'s badge and footer, the Options dialog's
  constrain checkbox) and is true. No `.qxa` or unit test asserts any of
  them (searched: no seam returns a latency tooltip; `describeSlot()` carries
  `latency=`, `describeTransportRow()` widths only), so there was nothing to
  update and no failing-on-main case to write.
- **`twliveclock.h:51` re-read again:** still true (the clock is the
  device's; the heard conversion is the app's).
- **§7.3** is done (dated corrections in 49, 56, 21, 21_ORCHESTRATION,
  `plan/todo/08`, `plan/STATE.md`, and `37_ORCHESTRATION.md`, which the list
  missed), and the 2026-12-09 corrections in 33, 37 and 48 that still read
  "until 60 lands" carry a one-line "built" note.
- **STILL NOT COMPENSATED** (each verified against the code or a CONTRACT,
  and each said so where it is documented):
  - ~~**D10 in the live lane.** The live pump renders a plugin with
    `automationLag` 0 (`twlivepump.cc`, the slot `render()` call) and applies
    the fader Envelope at the block's position (`applyGain(..., pos, ...)`),
    so automation in a monitored chain is not moved onto its material
    (M10's "not built"; plugins CONTRACT D10 item, mix CONTRACT A4).~~
    *(QBX-426, 2026-12-13: **built.** Measured first on main (`15148a37`):
    two tracks on one input, dry and behind a 4800 insert, with a gain-lane
    step and a fader step -- the latent channel's gain opened 4800 frames
    early and its fader dropped 4800 early, where the frozen render of the
    same chain had the channels equal. `computeLatency()` now gives each
    plan track `insertLin[k]` (the live path in front of slot k) and
    `faderLin` (its live path); the pump passes the first as
    `render(..., automationLag)` and evaluates the fader Envelope at
    `pos - faderLin`. THE CONSTRAIN RULE: constrain moves the backing and
    nothing in the live lane's processing, so the lags are the same with it
    on (shell inv. 98 item 5). A bypassed latent insert keeps its latency in
    the lags (D13). A live lane feeds no send, so there is no send curve to
    move. Gates: `qxa.live_automation_follows`, `playback_test` "QBX-426".
    Merged together with QBX-425, whose instrument branch of `render()`
    runs entirely at `startPos - automationLag`, the live lag reaches a
    live instrument's note feed too (a live folder instrument over latent
    live lanes); that combination is NOT gated.)*
  - ~~**An instrument's note feed and `ctx.position`** in the frozen graph:
    only parameter lanes are at `P - Lin` (`buildAutomationForChunk_nolock`);
    the transport context is `startPos + off`. An instrument after a latent
    insert, or on a folder over latent lanes, plays early by Lin (M4's limit;
    plugins CONTRACT D10 item).~~ *(Built, QBX-425, 2026-12-13: the M4
    correction's note.)*
  - ~~**Automation written from a control while playing** lands at the RAW
    locator, not the heard position (`localLocatorPos()`; shell inv. 6; M11's
    "deliberately unchanged"). Moving it would be automation-write latency
    compensation, which no milestone took on.~~ *(QBX-427, 2026-12-13:
    **done**, by the author's rule at-the-playhead-means-heard-position.
    Every edit at the playhead asks `SApplication::playheadEditPos()`, the
    heard position: a control's write tick, split at the playhead, the head's
    tick, a Read lane's point, and the write pass's end at Stop. Shell inv. 6;
    gate `playhead_edit_heard`.)*
  - ~~**The metronome across a D change** jumps, uncrossfaded (shell inv. 97's
    NOT GATED list; M10's "not built").~~ *(Built 2026-12-13, QBX-428: not a
    crossfade but a rule, shell inv. 97 item 5 -- every beat sounds once and
    whole, at the new read only when its onset is at or after the flip under
    both reads, else at the old one. Main doubled the beat in the repeated
    stretch and dropped the one in the skipped stretch, measured; a crossfade
    would have kept both faults. Gates: `live_metronome_d_change`,
    `playback_test` "QBX-428".)*
  - **AU**: the latency is read at prepare and after a state only; no
    notification is watched (plugins CONTRACT, under M3). AU has no
    state-dirty callback either (plugins CONTRACT, the dirty-mark item),
    which is not a PDC matter.
  - **VST3**: no parameter flush, so the first render after a host edit made
    while stopped is aligned for the OLD latency, and a change while playing
    plays under the old alignment until the 100 ms poll (M8's limit; plugins
    CONTRACT, under M3/M8).
  - **By design, not a gap:** the transport readout shows the devices' round
    trip, not the plugins' latency (shell inv. 36); the feel-flow compliance
    label reads the raw locator (M11); a live lane feeds no send and an armed
    source's returns are silent (47 D9, 55 T9/Q1); the effect pre-roll is not
    compensation (plugins inv. 40).
- **The final grep** (`git grep -i "not compensated\|delay compensation is"`,
  plus "no PDC", "PDC is out of scope", "NOTHING COMPENSATES", "no delay
  line") lists, outside this plan: sentences that say what IS compensated
  (the tooltips, shell inv. 36, the effect strip's comment), the true
  "not latency-compensated" of `twliveclock.h`, the still-not-compensated
  list in `PROJECT_OVERVIEW` §5 and the plugins CONTRACT, and historical plan
  text (37 P9, 33, 45, 47 D8, 55 D10, 21_ORCHESTRATION L5, `plan/STATE.md`)
  each with its dated correction beside it, kept by the rule that a plan's
  corrections stay visible. The PR (QBX-416) lists every hit with its reason.
- **The plan stays in `plan/proposed/`.** `plan/done/` was last used in June
  2026; every plan since, executed or not, stays in `plan/proposed/` carrying
  its corrections (CLAUDE.md, "Code map"), so this one does too.
- **Gates:** documentation and comments only; no behaviour changed. The full
  `./ci/gates.sh` passed on Linux (the build, every checker, and the suite:
  843 of 843).

## 9. Questions raised by the first draft, and the author's answers (2026-12-09)

The first draft of this plan left five questions open. The author answered all
five the same day, and the answers are decisions in §2:

1. **Is the root's own latency removed where the root is read, or heard?**
   Removed: the render, the playback readahead and RT, and captures read the
   root ahead by its path latency. Playback starts on time and only D is heard
   (**D11**, §3.3).
2. **What is heard when D or `path(root)` changes while the transport runs?**
   It jumps at once under the existing flip crossfade; the backing repeats or
   skips the difference once (**D12**, §3.4, §3.6).
3. **Does a bypassed plugin keep its latency?** Yes. The bypass path delays by
   it, so toggling re-aligns nothing (**D13**, §3.1).
4. **Under constrain, are two live paths still aligned with each other?** Yes.
   The shorter one is delayed in the pump; only the backing delay is dropped
   (**D14**, §3.4).
5. **Which roaming group holds the constrain key?** RECORDING, not
   mixer/sampler (**D15**, §3.4, M10).

## 10. Relation to other work

- **QBX-400** (#510) is M2, executed, and its fix is D9.
- **QBX-401** (#511) made two-audio-track live gates valid (T7).
- **37 P9, 45, 47 D8, 55 D10** are reversed by D1 and D5. Their corrections
  point here (§7.3).
- **Plan 59 V6** (roaming preferences): the constrain key is a new roaming
  key, classified in `sprefgroups.cpp` and shell inv. 81 in the commit that
  adds it.
- **Presets (59 D11)** are not touched. A preset that changes a plugin's
  latency is just a real change (D7).
