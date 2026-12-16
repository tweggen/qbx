# Proposal 21 (v3.3 — EXECUTED L0–L5): Real-time data flows in the demand-driven dataflow

> **Status: EXECUTED (2026-08-18) — every executable phase L0–L5 has landed** on
> `main` (PR #58: L0, L1a, L3a, L1b, L3b; PR #59: L2, L4, L5). L6 (multi-device
> duplex + drift, loopback wizard, ASIO validation) stays an outline gated on
> proposal 35; PDC on the live path is proposal 37 P9 *(correction, QBX-416,
> 2026-12-13: PDC on the live path is built, by proposal 60 M10 (QBX-414): the
> live lane aligns its live paths with real delay lines and delays the backing
> by its latest live path D, unless constrain is on; see
> `60_PLUGIN_DELAY_COMPENSATION.md`)*. §13.3 records the five
> execution findings (E1–E5) that amended D1/D2/D3/D5, and `21_ORCHESTRATION.md`
> §6 is the closed tracker with the measured gates per phase.
>
> v3.2 (2026-08-17) applied the reviewer's verification
> pass (§13.2: the processor holds TWO event sources — the feed and the live
> source — so the stopped-transport feed mask and the live member never
> contradict; the position atomic is ENGINE-owned; the epoch gate names the root
> rewire's counter and has a disarm side; `recordStart` from a stopped transport
> is mapped retrospectively). v3.1 applies an adversarial review of v3
> (§13: 3 blockers, 13 majors, ~20 minors — each answered inline). The blockers
> were real: v3 had no transport model for the pump (what position a block is
> rendered at while stopped vs playing, and how the sequenced feed is masked
> while stopped); MIDI-thru would have made the pump a second producer on the
> single-producer scheduler ring; and "live-only output state" was a rewrite of
> `twSpeaker`'s lifecycle disguised as a flag. v3 (2026-08-17) superseded v2
> (2026-07-19), which predates proposals 36 and 37 — v2's central mechanism
> ("run the same instances block-wise via `calcOutputTo`") is dead: mono,
> deprecated, and holding component mutexes across recursion. What survives, one
> level lower, is the plugin *processor's* block renderer plus two pure functions
> (gain, channel map), and that is enough. Written from three concept studies
> (engine, app, industry) and the review. Execution companion:
> `21_ORCHESTRATION.md`.
>
> Prerequisite reading: `19_ASYNC_FREEZE_MODEL.md` ("Phase 2 REVISED", execution
> classes), `20_DATAFLOW_FOLLOWUPS.md`, `36_MULTICHANNEL_SIGNAL_FLOW.md` §4,
> `37_MIDI_INSTRUMENTS_AUTOMATION.md` D4/D6/§3.2.1/§4.3/§4.4, `docs/contracts/
> {THREADING,FREEZE_PROTOCOL}.md`, `tw303a/{playback,schedule,plugins,devices,
> record}/CONTRACT.md`, `35_ASIO_BACKEND.md` (the hardware prerequisite for
> low-latency numbers — §4).

---

## 0. Scope

| # | Capability | Industry anchor |
|---|---|---|
| A | **Live audio input** heard through the armed track's inserts → its parent folders → the master, on the same plugin instances playback uses, while the rest of the arrangement keeps playing from frozen pages | Cubase ASIO-Guard: "record-enabled/monitored channels and all dependent channels switch to real time" with a crossfade; REAPER anticipative FX disabled per armed track |
| B | **Live MIDI input** (hardware port or the computer keyboard) into the armed track's instrument, merged with its sequenced notes when playing, MIDI-thru to the track's port | every reference DAW; Cubase VSTi record-enable → real-time path |
| C | **Audio recording** through one input pump: monitor ring + wide capture pages (waveform grows while recording) + WAV, placed at stop with proposal 17's takes; per-device recording offset; punch/loop | REAPER/Cubase/Logic/S1 |
| D | **MIDI recording** to a new/overdub/replace `SMidiCut` with takes per loop pass, timestamps → ticks, input quantise at commit; retrospective capture later | Cubase Retrospective Record, REAPER retroactive record |
| E | Transport support: monitor modes Off/On/Auto, count-in, metronome click on the live path, latency readout | universal |

Not in scope: sub-block / hardware direct monitoring; cross-device clock drift
(L6 outline); live time-stretch of input; input FX chains ("record wet");
sends/sub-busses (do not exist yet — when they do, they join the closure by the
same rule); a master insert chain (would move D2 to its option (b) — named, not
built); the ASIO backend itself (proposal 35); hearing an armed audio track's
OWN clips live (needs proposal 20 §2; §10.1).

---

## 1. What is true today (facts that shape the design)

**Engine**
- F1. **The block pull is mono, deprecated, and locks across recursion.**
  `twStreamingLatch::copyData` clamps to the latch index (graph inv. 12);
  `calcOutputTo` is on proposal 20 §3's deletion list; a plugin's legacy pull
  feeds channel 0 only and holds `pluginsMutex_`/`mutex()` across whole pulls;
  an instrument's legacy pull renders silence (plugins inv. 42).
- F2. **What survives block-wise, wide:** `twPluginSlotProcessor::render(in, out,
  len, startPos, positional=true, sr)` — any block length (chunked to 4096, short
  last chunk legal), state-continuous when `startPos == lastEnd_`, otherwise a
  REPOSITION (reset + chase + pre-roll ≥ 4096 frames of discarded DSP,
  `twpluginslotproc.cc:955-964`), the sequenced FEED collected at `[startPos,
  +len)` and automation applied per chunk; `twProcessContext.playing` is
  hard-wired `true`. `twGainStage::applyGain(src, dst, n, pos, envelope)` and
  `twRewire::channelMap()` are pure in position. `Transparent`/`Missing` slots
  already pass through inside `runChunked_nolock`.
- F3. **`renderPageWide(page, frames < FRAME_CAPACITY)` is accepted, but its input
  side is page-shaped** (`fetchInputPage(plug, page.startPosition)` freezes a
  FULL page at an unaligned start on a miss); small pages per lane are not
  viable (`FRAME_CAPACITY` in 99 places / 28 files; alignment baked into
  `copyData`, the RT cursor, the readahead, the scheduler, `planPage`, cache
  keys, `previousPage`, meter probes).
- F4. **The master is a unity sum plus an identity map**: `SStdMixer` builds one
  `twMixer` and an identity `twRewire` root, no master chain, no sends. A track
  is `twTrackMix → twPluginChain → twGainStage → twRewire`, all wide.
  `SStdMixer::reconnectTracksToMixer` nulls the input plug of an inaudible
  top-level track; a nested lane's audibility is `twTrackMix::setClipMuted`
  (`applyChildTrackAudibility`); `planPage` skips a nulled plug. Stale root
  pages are REPLACED, not re-rendered in place, and the RT adopts a fresh page
  by epoch (`updateFrozenPage`).
- F5. **The RT callback** reads root pages by position with the stale fallback
  (proposal 16), fills N planar buffers (`pullBlock`), `twSpeaker` maps them
  stereo onto the device (playback inv. 9). `twSpeaker::startOutput()` returns
  if already playing, mints a NEW `AudioEngine` per start, registers the
  callback, defers the device start until the readahead has primed ~3 s
  (`minBufferFrames_` = 144000), and the callback zero-fills unless the engine
  is PLAYING; `stopOutput()` closes the device. `CaptureBackend::startOutput()`
  clears its recording + block log ("frame 0 = the current playback session",
  testkit rule 1). The RT publishes the position only while PLAYING; the MIDI-out
  pump's host-time anchor is taken on that publication.
- F6. **Latency numbers.** WASAPI shared: `kRequestedDurationHns` = 100 ms,
  variable callback block, `outputLatencyFrames` from `GetStreamLatency`; the
  capture backend is a fixed 1024-frame block. v2 §4's "8 ms" is not reachable
  here; the honest budget is ~100 ms out + input until proposal 35 (ASIO).
- F7. **Input side.** `AudioInput::read` is a non-blocking poll (`RecordingSession`
  spins with a 1 ms sleep); `WASAPIInput` is NOT event-driven and its `read`
  releases a whole packet after copying only `framesToCopy` (drops the tail of
  a packet larger than the caller's buffer). `createAudioInput()` is a compile-
  time platform pick — no env selection, no file input. `MidiInput` (37 P7a)
  delivers on a device thread with host-time stamps; `CaptureMidiInput` exists,
  has `inject()`, and `SMARAGD_MIDI_BACKEND=capture` already selects it (and is
  defaulted under `--test-case`). `MidiOutScheduler::enqueue()` is SINGLE-
  producer, main thread only (devices inv. 11).
- F8. **Instruments (37)**: `forgetContinuity()`; the render barrier `beginRun`
  walks instrument tracks at render/play start; every generator page is a pure
  function of position + feed (plugins inv. 40); `STrack::syncInstrumentSlot()`
  calls `setEventSource(eventFeed())` from adopt/insert/remove, and
  `setEventSource` clears continuity AND bumps the param epoch; `twEventMerge`
  namespaces note ids per source (16 sources).
- F9. **Meters** read pages by position (34); `pumpMeters` ticks only while
  `isPlaying_ || isRecordingActive()`. `startRecording` sets `isPlaying_`
  directly (bypassing `setPlaying()`).
- F10. **Threading**: `twRtThreadGuard` is a per-thread "never render" marker
  (an `assert()` in `freezePage`); `CaptureRevalidator` has `pause()/resume()`
  (drains ALL in-flight jobs incl. import-time analysis) and `retireObject`
  (IRevalidatable only); nodes are dependency-counted and deduped in
  `graphNodes_`; asset captures / previews on the reval lane are NOT graph
  nodes; the readahead holds a single demand handle. Teardown:
  `smaragdOrderlyShutdown` (immortal `TwLog`, `stopScan()`), `MidiOutScheduler`
  joins Qt-free.
- F11. **The position-code decoder resolves 4096-frame blocks**
  (`decodePositionAt`, `position_code.h`); latency below that is invisible to
  `assert-source-position`.

**App**
- A1. Recording today: `startRecording` starts the record worker FIRST so
  `locatorHeldElsewhere()` makes it the playhead authority; "monitoring" is
  frozen playback; a modal dialog; `onRecordingCompleted` shifts the clip by
  `outputLatency − inputLatency` in DEVICE frames (no rate conversion);
  `place-recording` (takes for covered columns, one composite). No count-in
  (metronome is a stub), no punch, no loop record.
- A2. `SAutomationRecorder` (37 P6) = transport-bounded recorder, ONE action at
  stop; `SVirtualKeyboardDock` submits `add-note` at the locator (no release;
  `virtual-key` has only `durationTicks`); `SAddTakeAction` is audio-only.
- A3. Per-track attributes so far: `midiOutPort/Channel/OffsetMs`,
  `midiRouting`, `ArmedForRecording` (serialized). Options: audio input combo is
  a "System default" TODO; the MIDI page lists inputs but they are inactive.

---

## 2. The nine decisions

### D1 — The live lane is a *live executor* over processors, not a second component graph
A `LiveGraphPump` (one std::thread per active live lane) executes a **live plan**
— an immutable, main-thread-built snapshot of the live-owned subgraph — once
per device block: for each armed track, `input ring (or instrument events)` →
`processor->render(…, positional=true)` for every slot in slot order → `applyGain`
→ `channelMap`; for a folder parent in the closure, sum its live children with
its unarmed children's frozen root pages read **by position** (`getPageIfExists`
try-lock; miss = silence for that input this block, keep the previous page like
`twLevelProbe`) → the parent's own processors/gain/map; the top of the closure is
pushed into the SPSC `liveMixRing_` — **position-stamped** entries `{startPos,
flipEpoch, planar N × block}`, 3–4 deep. Steady state: no allocation after the
first blocks (the processor's event vectors are pre-sized; the plan carries
scratch for the widest track × device block). Rejected: (a) a wide block-pull
virtual on every component — the B1–B4 sweep again plus the lock recursion that
made the pull unsuitable for a near-RT thread; (b) small pages per lane (F3);
(d) v2's degraded strip — unnecessary, `runChunked_nolock` already passes
`Transparent`/`Missing` slots through (F2); RT-fitness metadata is future ABI
work.

### D2 — The live clock and transport model *(new in v3.1 — the blocker)*
The pump renders every block at a **position** and with a **feed policy** that
depend on the transport:

| Transport | Block position | Sequenced feed | Automation | Continuity |
|---|---|---|---|---|
| PLAYING | `livePos = engineDelivered(seq, pos, hostNs) + leadFrames` (lead = ring depth); source: an **engine-owned** atomic `{seq, deliveredFrame, hostNs}` stamped by `twSpeaker`'s callback beside `publishPosition` (the DELIVERED frame — publish lag already removed — the same one `SPlayheadClock` reads later); never `SApplication`, never `PlaybackContext` (that interface is app-implemented services, UI-thread `locatorPosition()`) | ON: `events_` (the track feed) + `liveEvents_` | evaluated at `livePos` | contiguous by construction; a seek / loop wrap / play start is ONE explicit reposition (the plan tells the processor: `resetContinuity` + chase from the feed at the new position) |
| STOPPED (armed && monitoring) | a **virtual counter** `vpos = locator + blocks·n` (monotone, so `render` stays contiguous) | **MASKED** — `events_` (the sequenced feed) is not collected; only `liveEvents_` is (no DAW plays sequenced notes while stopped; chase happens on PLAY) | **held** at the locator's value: the per-chunk automation build takes its chase at `holdAutomationAt` and emits nothing else (`buildAutomationChunk_nolock(holdAt, 1)` — no `setParamCurves` change) | contiguous; the STOP↔PLAY transition is one reposition |

Both need two small, flag-gated additions to the processor, both in L1a and
both inert unless `liveOwned`: (1) a **second event source, `liveEvents_`**
(`setLiveEventSource`), collected alongside `events_` and merged per chunk with
note ids namespaced — `STrack::syncInstrumentSlot()` keeps re-applying `events_`
and never touches it, `SMidiOutPump`/`assert-midi-events` read the feed and never
see it (a ring-draining `collect` has exactly one reader: the pump); (2) a
**`twLiveTransport {playing, feedEnabled, holdAutomationAt}`** consulted per
chunk (feed collection of `events_` skipped when disabled — the live source is
always collected; automation chase taken at `holdAutomationAt`; `ctx.playing`
reports the truth). For a folder whose instrument consumes a MIDI-armed child's
events, the live source attaches to the CONSUMING processor (the folder's slot 0). The RT sums a ring entry only when (a) its `startPos` matches
the frame the RT is delivering (mismatch = drop-old / silence-on-miss +
counter) and (b) the served root page's `contentEpoch >= flipEpoch` — the
**epoch-gated flip**, because a stale root page still CONTAINS the newly armed
track's audio until the re-summed page lands (F4). `flipEpoch` is the **root
rewire's `contentEpochNow()`** read on the main thread right after the exclusion
wiring's `SStdMixer::bumpRenderChainEpoch` (the counter the RT already compares
root pages against, and the one root pages are stamped with — graph inv. 5;
the mixer's own bump via `setInput` is not it). **Disarm is the mirror**: the
plan's last block carries `flipEpoch' = root epoch after re-wiring`, the RT keeps
summing the ring while `rootPage.contentEpoch < flipEpoch'` (the stale root
still LACKS the track) and stops the moment the re-summed page lands. A 2–3 ms
crossfade smooths both flips. While STOPPED there is no root page: `out = ring`.

### D3 — Exclusion by the existing wiring rule; the closure ends at the output; the RT never mixes except where addition commutes
**The general rule first.** The live closure is every component downstream of a
live-owned track up to the OUTPUT — the master included whenever it is anything
but a pure linear sum with an identity map (an insert, a fader curve, a
non-linear or stateful stage). The pump renders the whole closure; frozen
inputs of the closure are read by position; **the RT pops the ring only** and
never mixes two sources. That is the model, and it is what a master chain will
run on the day one exists (v2's shape, "option (b)" below).

**Today's labelled optimization, with its precondition.** The master IS a unity
sum with an identity map (F4), so the closure's master part commutes with
addition: `master(unarmed ∪ live) == master(unarmed) + master(live)` sample for
sample. That lets the frozen lane keep producing the root page for the unarmed
tracks and the RT ADD the ring to it — keeping every existing page, fallback and
meter path untouched. The precondition is checked, not assumed: the plan builder
asserts the master path is `twMixer(unity) → twRewire(identity)` and falls back
to rendering the master in the pump otherwise; a CONTRACT invariant (mix) says
the split is legal only under that shape. "root(unarmed) + ring" below always
means this optimization.

The **topmost closure member** (the armed track itself, or the highest folder in
its closure) is made inaudible to the frozen sum by exactly the rule solo uses at
the mixer (`reconnectTracksToMixer` nulls its plug); **nested members** of the
closure are `setClipMuted` in their parent's `twTrackMix`; the mixer/root epoch
bumps; the master re-sums the remaining roots (milliseconds per page); `planPage`
skips the nulled plug — **no node is planned for the live-owned chain**, so
exclusive ownership of its processors is by construction for new demands. Every
UNARMED sibling under the excluded folder is then rendered by the pump from its
frozen root pages by position — which is why the readahead **re-roots demands**
at every "frozen input of the live plan" (`requestGraphPages(siblingRoot, pos, n,
prio 9)` — one demand handle per root; supersession per handle); the pump never
demands. The RT keeps reading root pages exactly as today and adds the ring:
`root(unarmed) + live(closure) == root(all)` sample-for-sample because the
master is a unity sum with an identity map (F4). The excluded folder's OWN clips
are silent while a child is live (stated; §10). `isLiveOwned` is a separate
predicate applied at the mixer/track-mix wiring only — never folded into
`ssolo::isLaneAudible` (that would drop a live child's EVENTS from a folder
instrument's feed and darken meters). Not chosen today: the pump rendering the
whole master from N frozen roots (v2's shape, "option (b)") — zero invalidation
on arm but it duplicates the RT's stale-fallback logic and darkens the master
meter. It is not rejected: it is the GENERAL rule above, and it becomes the
active path the moment the master is not a linear identity — the plan builder's
precondition check is what selects between the two.

### D4 — Instrument live mode is P3b's processor driven contiguously; ownership is a protocol
No `twLiveInstrument`. Arm (main thread): build the plan → apply the exclusion
wiring → **drain** in-flight nodes holding the chain's processors
(`CaptureRevalidator::retireComponentNodes`, §5) → `slot->forgetContinuity()` →
`proc->setLiveOwned(true)` (assert-first: a freeze-path `render` arriving while
live-owned answers silence and counts, so a missed drain — or a preview/asset
demand on the reval lane, which is not a graph node — is measurable, never a
corrupted voice) → `proc->setLiveEventSource(live)` (the SECOND source of D2 —
never a `setEventSource` swap: `STrack::syncInstrumentSlot()` re-applies the
feed from adopt/insert/remove and `setEventSource` clears continuity and bumps
the epoch — F8; and never a member of `eventFeed()`, which `SMidiOutPump` and
`assert-midi-events` also read). The first live block is one reposition; every later block is contiguous.
`twLiveEventSource::collect` drains the MIDI ring, maps host time → project
frame with the live clock (D2; minus input latency), rebases, **clamps late
events to offset 0 (never drops)**, and keeps its own held-note table for the one
chase at live start. Disarm: last block flushed with all-notes-off → `setLiveEventSource(nullptr)`
→ `forgetContinuity()` → re-wire into the frozen sum →
`invalidateRenderPathRange(armPos, ∞)`. **Offline render while armed**: the
render suspends every live lane for its duration (`startRender` disarms
monitoring, instruments return to the frozen lane with the barrier, the lanes
resume after) — export ignores the split, as in Cubase; `beginRun` therefore
never meets a live-owned track.

### D5 — Latency honesty; the speaker gains a two-lane lifecycle; the input gets a real capture thread
WASAPI shared gives ~100 ms out; **proposal 35 (ASIO) is the hardware
prerequisite for software-monitoring quality** — 21 is correct at any block size,
only slow. `twSpeaker` becomes an explicit machine **device {CLOSED, OPEN} ×
frozen lane {IDLE, BUFFERING, PLAYING} × live lane {OFF, ON}**: `out = (frozen ==
PLAYING ? root : 0) + (live == ON ? ring : 0)`; arming while stopped OPENS the
device (live ON, frozen IDLE, callback running); Play attaches the frozen lane
without re-opening (a new engine may be minted under the running callback —
handle swap under the leaf `engineMutex_`, snapshot per callback as today; the
readahead priming gates the frozen lane's PLAYING, never the ring); Stop
returns the frozen lane to IDLE and leaves the device open while live is ON;
disarm-all closes it. `CaptureBackend` clears its recording at DEVICE start (not
play start); testkit rule 1 becomes "frame 0 = the current DEVICE session; cases
map through `frameAtHostTime`". `playback_test` gains a block per transition.
The input side gets an **event-driven capture thread per device** writing an
SPSC ring (WASAPI re-initialised with its own capture event; fixes F7's packet
drop); the pump pops. Round trip = input period + ring hop + pump lookahead
(1–2 blocks) + output buffer + reported latencies.

### D6 — One named placement conversion, anchored on the published position
`recordStart` is NOT "the locator at press": capture frame 0's host time is
mapped through the live clock's anchor (published position + publish-lag
correction, `SMidiOutPump`'s discipline) to a project frame `P0`, and capture
frame k lands at `P0 + k − inputLatencyProj − outputLatencyProj + userOffsetProj`
(all in PROJECT frames through the same scaling as `meterLatencyFrames()`).
**Recording from a STOPPED transport:** capture frame 0's host time precedes the
first publication (the readahead primes ~3 s before the RT publishes), so the
bridge STORES host-time stamps per block and maps them **retrospectively** once
the anchor exists — backward extrapolation on the same clock is exact; frames
captured before the transport start are trimmed (or kept as a catch range,
Cubase-style, as an option). Derivation, so the sign is not re-argued: the performer plays to what they HEAR,
which is the engine position emitted `outputLatency` earlier; the microphone's
sample reaches the ADC `inputLatency` before it is delivered; so the musical
moment of capture frame k is `positionDelivered(t_arrival(k)) − outLat − inLat`
— what REAPER's "use audio driver reported latency" (round trip) does; the
manual `recordingOffsetMs` per input device (`SSettings`) absorbs what the
driver misreports. Shared ANCHOR with 37 P7's MIDI-out, independent knobs.

### D7 — One input pump, three sinks; recording is a consumer of the bridge
Per active input: (1) the live-lane ring, (2) **wide** capture pages published
into a **`twGrowingCaptureSource`** (chunked planar storage, atomic frontier —
`twCapturingSource` is fixed-size and stays for containers) behind an
**`SRecordingContent`** (an SObject content whose duration grows; the recording
cut is an ordinary `SCut` over it; the arranger draws the frontier; preview
peaks are extended incrementally from the frontier, never recomputed; growth
emits `durationChanged` at ~10 Hz — and the recording cut's `updateClip` must NOT
run `invalidateRenderPathRange` up to the root while its track is live-owned, or
the root re-sums ten times a second: the track's clip-sync suppresses the walk
for a live-owned track and issues one at disarm), (3) the WAV writer, with backpressure that never stalls
the ring (a WAV falling behind drops to a "late" counter and the file is
finalised from the pages). `RecordingSession` becomes a ring consumer (no 1 ms
poll; non-modal — the dialog polls). At stop `place-recording` replaces the
temporary object with the final WAV-backed cut INSIDE the one macro (takes for
covered columns; loop record = one take per pass via the pump's wrap detection +
`add-take startOffset=` — proposal 17's "phase 5" falls out).
`locatorHeldElsewhere()` retires: the OUTPUT publication is the playhead
authority in every mode; `startRecording` goes through `setPlaying()`.

### D8 — MIDI: the recorder is a main-thread consumer of a tee; thru has its own immediate path
The MIDI input device thread writes ONE ring per consumer (a fan-out at the
callback: live-lane ring, recorder ring, thru) — SPSC stays SPSC. `SMidiRecorder`
mirrors `SAutomationRecorder`: bounded by the transport (`transportStarted/
Stopped`, which now includes record start), stamps host time → project frame
(shared `SPlayheadClock` extracted from `SMidiOutPump`) → ticks (tempo map,
once), and at stop commits **`place-midi-recording`** (planner shape of
`place-recording`: `add-midi-take` where a MIDI clip covers the column — new
verb, `add-take` is audio-only — else `insert-midi-clip` with events); modes
**new take / overdub / replace** (global setting); loop = one take per pass in
one macro; input quantise = a `quantize-notes` inside the macro; retrospective
capture later (`place-retro-midi`). All-notes-off + CC/sustain chase on stop/
locate. **MIDI-thru**: the device thread hands bytes to `MidiOutput` through a
second, dedicated **immediate SPSC ring on `MidiOutScheduler`** (device-thread
producer, scheduler-thread consumer, wakes the sender immediately) — never
`enqueue()` (main-thread single producer, devices inv. 11); budget = one sender
wake ≈ ≤ 2 ms measured, stated honestly.

### D9 — One per-track input selector; monitor Off/On/Auto; the computer keyboard is a real port; testable headlessly
`STrack::trackInput = none | audio:<device>:<channelMask> | midi:<port>:<channel|any>
| keyboard` (portable NAMES via `SSettings`, like `midiOutPort`; the head's arm
right-click menu; default derived from `instrumentSlot()`), `monitorMode = auto |
on | off` — **Auto = tape-machine style** (Cubase "Tapemachine", REAPER "auto"):
input while stopped or recording, playback while playing (so under Auto, pressing Play without Record STOPS the input and the live lane may go OFF; the exclusion is undone by the same rebuild); **On** replaces the
track's playback with the input (Cubase semantics, not REAPER's sum) — serialized
when non-default; arm reuses `ArmedForRecording` (never starts monitoring on
load). Live set = closure of `{armed && monitorEffective} ∪ {monitor == on}` up to
the master. **Correction, 2026-11-01 (QBX-260):** the second term is now
conditional on the per-user `SOpt::MonitorArming` (`mixer/monitorArming`), and
its default `armed-only` DROPS it. The reason is the one this sentence does not
weigh: taking a lane live has audible consequences -- its chain goes
live-owned, it leaves the frozen sum, a pump starts -- and a monitor mode is a
preference, not a gesture that asks for any of them. `any` restores this
sentence exactly. Nothing about an ARMED lane differs between the two, because
`monitorEffective` already answers true for mode On. Gate:
`monitor_needs_arm`. **Correction, 2026-12-06 (QBX-382):** "never starts
monitoring on load" no longer holds as one rule. The author's decision: an
armed track whose input is MIDI (an instrument track) monitors as soon as the
project is loaded, with no re-arm; an armed track whose input is AUDIO has its
arm flag CLEARED by the load (a live microphone can feed back), so its R button
shows off. The inert loaded arm (QBX-291's re-arm cure included) is gone. See
shell CONTRACT 11b. **Correction, 2026-12-14 (QBX-431):** "Auto =
tape-machine style" now holds for an AUDIO input only. The author's decision:
under Auto (and a Default track resolving to it), an armed track whose input
is MIDI (`midi:` / `keyboard`, the input spec, not the presence of an
instrument) is monitored live while stopped, playing AND recording, its live
notes on top of its sequenced ones (the slot merge of D2, which On already
used); an explicit Off still silences it, On stays On, and a latent live MIDI
lane delays the backing like any live lane (proposal 60 inv. 97) with no
special case. Rationale: Cubase, Logic, Pro Tools, Live and Studio One all keep
armed MIDI or instrument tracks live and apply auto monitoring to audio only.
The pressing-Play-stops-the-input sentence above therefore describes an audio
input. See shell CONTRACT inv. 100. `SVirtualKeyboardDock` becomes an in-process `MidiInput` port
("Computer keyboard") so live play and recording treat it like hardware; step-
input at the locator stays the stopped-transport behaviour. Meters: the pre-FX
input meter is a lock-free peak pair from the bridge; a live track's post-FX
meter is published position-keyed by the pump; `pumpMeters` ticks while a live
lane is ON. Solo/mute of a live-owned track: mute silences its ring
contribution (structural mute stays), solo behaves as for any track. Testkit:
`SMARAGD_AUDIO_INPUT_BACKEND = file:<wav> | null | default` (`null` is the
`--test-case` default; `FileAudioInput` replays a WAV in 1024-frame blocks
**paced on the shared steady clock** `MidiOutScheduler::hostNowNs()`, with a
configurable reported input latency), the existing capture MIDI input fed by
`midi-in-event` / `midi-in-replay`; latency measured by **cross-correlation of
the known input file against the capture** (`assert-monitor-latency`, sub-block,
independent of the position decoder — F11); `assert-audio-continuity`,
`assert-render-policy`, `assert-recorded-clip`, `virtual-key hold/release`.
**Goldens byte-identical whenever no live lane is active** holds by construction
(the pump exists iff a live lane is ON — armed∪monitor∪metronome — and renders
suspend it).

---

## 3. The live horizon, precisely (post-36 graph)

| Case | Live-owned (rendered by the pump) | Frozen inputs read by position | Exclusion wiring | Notes |
|---|---|---|---|---|
| (i) armed AUDIO track, top level | its slot processors, gain, map; source = input ring | none | plug nulled at the mixer | its own clips silent while armed (§10.1) |
| (ii) armed INSTRUMENT track | slot-0 processor with `events = merge{feed (gated by transport), live}`, later slots, gain, map | none | plug nulled | sequenced notes sound only while PLAYING (D2) |
| (iii) folder with a live child | the folder's SUM (live children + unarmed children's frozen roots) + its processors + gain + map; the live child as (i)/(ii) | every unarmed child ROOT (re-rooted demands) | the FOLDER's plug nulled at the mixer; the live child `setClipMuted` in the folder's trackmix | the folder's own clips silent; child MIDI bubbling to a folder instrument makes the folder the live instrument and the child a MIDI source |
| (iv) sends / sub-busses | — | — | — | do not exist; closure by the same rule when they do |
| root (TODAY: unity sum + identity) | not live: `root(unarmed) + ring` in the RT, epoch-gated — the LINEAR SPLIT, valid only under the checked precondition | the root page | — | a master chain / non-linear master ⇒ the master joins the closure, the pump renders it from frozen track roots, the RT pops the ring only (D3 general rule) |

Plan rebuild triggers: arm/disarm, `trackInput`/`monitorMode` change, transport
state change (feed policy), reparent/insert/remove of a track in the closure,
device change; the plan is swapped atomically, the old one released after the
pump's next block.

---

## 4. Threading contract

| Thread | New/changed | May | Must not |
|---|---|---|---|
| Input capture (per device) | NEW, event-driven | write its SPSC ring | touch Qt, block |
| MIDI input (device) | existing (P7a) | write its per-consumer rings; push the thru ring | touch Qt |
| **`LiveGraphPump`** | NEW std::thread, MMCSS "Pro Audio", `markLiveThread` | take a live-owned processor's `mutex_` (bounded), `getPageIfExists` try-lock, push the live ring, publish levels, read the engine position atomic | `freezePage`/`requestPage`/`fetchInputPage`/`copyData`, `requestGraphPages`, any blocking component `mutex()`, `queueLock_`, steady-state allocation, Qt |
| Readahead | existing | additionally issue the re-rooted horizon demands (one handle per root) | (unchanged) |
| RT callback | existing | pop the ring by position + epoch gate, crossfade, add to the root page | render (guard) |
| `MidiOutScheduler` | existing | drain the immediate thru ring first | — |
| Main | existing | build/swap plans, arm/disarm, recorders, place-* actions, meters | — |

`twRtThreadGuard` generalises to a per-thread `RenderPolicy {Any, Never}` with
`markRtThread` / `markLiveThread` behind the one `freezePage` check (the RT's
`assert()` behaviour is preserved; the live marker counts and returns silence).
Shutdown, each step order-independent: disarm all (pump stop + join; processors
handed back; recording finalised) → `MidiInput::setCallback(nullptr)` + close →
`stopOutput()` → recording join → existing `stopScan()` + `TwLog::shutdown()`.

## 5. `retireComponentNodes(set)` — semantics
Queued/ready nodes whose component ∈ set are dropped: their demands complete as
"not produced" (a consumer treats it like a miss: stale/silence); Running ones
are waited for (bounded by one page render); dedup entries removed so a later
demand plans fresh. Because the exclusion wiring precedes the drain, no NEW plan
contains the set; in-flight dependents of old plans see a miss. Non-graph
demanders (asset captures on the reval lane, previews) are not retired — the
`liveOwned` guard makes their arrival silent + counted (gated ≈ 0). `pause()` is
NOT a stand-in (it drains import-time analysis and hangs the UI).

## 6. Model, verbs, settings
- `STrack`: `trackInput`, `monitorMode`; `ArmedForRecording` inert on load.
  **Correction, 2026-12-06 (QBX-382):** live on load for a MIDI input, cleared
  on load for an audio input (D9's correction).
- `SSettings`: `audio/recordingOffsetMs/<deviceName>`, `midi/inputOffsetMs/<port>`,
  `midi/inputPortId/<name>`; `SOpt`: record mode, count-in bars, punch, input
  quantise, retro buffer.
- Verbs: `set-track-input`, `set-monitor-mode`, `arm-track` (absolute, undoable);
  `record-start` / `record-stop` (transport-level); `place-midi-recording`,
  `add-midi-take`, `place-retro-midi` (later); `set-record-mode`, `set-count-in`.
- Testkit: `midi-in-event`, `midi-in-replay`, `assert-monitor-latency`
  (`inputFile`, `channel`, `maxFrames`; cross-correlation lag), `assert-audio-
  continuity` (`filename`, `startFrame`, `frameCount`, `maxGapFrames`,
  `maxStep`), `assert-render-policy` (`liveThreadRefusals`, `liveOwnedRefusals`
  bounds at exit), `assert-recorded-clip`, `assert-input-meter`, `virtual-key`
  `hold`/`release`/`durationMs`.

## 7. Invariants (new or amended) — as v3 §7 plus
playback: the two-lane machine and `out = frozen + ring`, ring entries stamped
and epoch-gated, capture cleared at device start; plugins: `twLiveTransport`
consulted only while `liveOwned`; mix: `isLiveOwned` is a wiring predicate, not
audibility; devices: immediate thru ring (second producer path), capture threads;
model: the placement conversion + `recordStart` definition; testkit: rule 1
amended, `--test-case` audio input default `null`.

## 8. Phases (summary — briefs with ACs in `21_ORCHESTRATION.md`)

| Phase | Deliverable | Depends on | Headline gates |
|---|---|---|---|
| **L0** input device layer + seams | capture threads + rings (WASAPI event-driven), `SMARAGD_AUDIO_INPUT_BACKEND=file/null`, paced `FileAudioInput`, `midi-in-event`/`-replay` over the existing capture input, `retireComponentNodes` (§5), `RenderPolicy` markers, settings keys | — | `devices_input_test`, `schedule_test`, guard test, goldens |
| **L1a** live lane engine | pump + stamped/epoch-gated ring + live clock (`twLiveTransport`) + speaker two-lane lifecycle + `setLiveOwned` guard + `playback_test` per transition + a synthetic-plan harness | L0 | `playback_test` transitions; harness renders a plan block-wise and matches the frozen render sample-exact where the identity holds |
| **L1b** live lane app: audio monitoring | plan builder + closure, exclusion wiring, re-rooted demands, `trackInput`/`monitorMode`/`arm-track`, meters, UI, render-suspends-live | L1a | `monitor_through_chain`, `monitor_latency` (cross-corr), `monitor_folder_closure`, `arm_during_playback` (continuity), goldens, sweeps |
| **L2** live instruments (37 P8a) | keyboard port, MIDI rings fan-out, `twLiveEventSource` as a feed member, ownership protocol, thru ring, `virtual-key hold/release`, Options MIDI inputs active | L1b | `live_instrument_play`, `live_instrument_merge`, `live_instrument_disarm_playback` (continuation after disarm ≡ no-arm capture), ownership counter, thru ≤ 2 ms |
| **L3a** capture bridge engine | `twGrowingCaptureSource`, `SRecordingContent`, three sinks + backpressure, wave writer consumer, `RecordingSession` refactor | L1a (parallel with L1b) | `record_bridge_test` (sink identity vs pages) |
| **L3b** audio recording app | placement conversion + `recordStart`, non-modal, punch, loop takes, `locatorHeldElsewhere` retired, `startRecording` via `setPlaying`, offsets in Options | L1b, L3a | `record_offset_zero`, `record_loop_takes`, `record_punch`, existing take/placement cases |
| **L4** MIDI recording (37 P8b) | `SMidiRecorder`, `place-midi-recording`, `add-midi-take`, modes, loop takes, quantise, retro (opt.) | L2, L3b | `midi_record_placement`, `midi_record_modes`, `midi_record_loop_takes` |
| **L5** transport polish | metronome click source in the plan (pump exists iff a live lane is ON), count-in, pre-roll, latency readout, live-path plugin latency badge | L1b (L3b for count-in placement) | click at the grid; render byte-identical; count-in placement |
| **L6** *(outline)* multi-device duplex + drift, loopback wizard, ASIO validation (35) | 35 | own briefs |

Critical path: L0 → L1a → L1b → L2 → L4 (L3a runs from L1a in parallel with L1b; L3b after L1b + L3a) → L5.

## 9. Risks
| Risk | Mitigation |
|---|---|
| WASAPI shared latency makes monitoring feel bad | say so; ASIO (35) is the prerequisite; the design is correct at any block |
| Arm/disarm during playback clicks | epoch-gated flip + crossfade; gated by continuity assertions |
| A worker/preview touches a live processor | `setLiveOwned` guard + counter gated ≈ 0 |
| Live folder's unarmed siblings never frozen | re-rooted demands, one handle per root — a folder gate |
| Master becomes non-linear (insert, curve, state) | D3's general rule takes over automatically (precondition check in the plan builder); the linear split is an optimization, not the model |
| Placement sign/anchor error | D6's derivation + the zero-offset gate |
| Two clocks drift | L6; single-device duplex first |
| Sequenced material sounding while stopped | D2's feed gate, gated |

## 10. Decisions taken in v3/v3.1 (requester may veto before L1)
1. Input-only monitoring for an armed audio track (its own clips silent while
   armed; hearing them needs proposal 20 §2) — the excluded folder's own clips too.
2. Monitor Off/On/Auto per track; Auto = tape-machine style; On replaces.
3. Record modes new-take (default) / overdub / replace as a global setting.
4. The computer keyboard is a real input port, selectable per track.
5. Note-on chase ON at PLAY start for sequenced material; nothing sequenced
   sounds while stopped.
6. MIDI-thru follows `midiOutPort` when set, via the immediate ring.
7. Renders suspend live lanes (export ignores the split).

## 11. Deliberately not in scope
Direct/hardware monitoring; input FX; sends/sub-busses; a master chain; live
time-stretch; ASIO itself (35); cross-device drift (L6); MPE live routing
(works if the ABI passes it, not gated); hearing armed tracks' own clips (20 §2).

## 12. Glossary
| Smaragd | Cubase | REAPER | Logic | Studio One |
|---|---|---|---|---|
| live horizon / live-owned set | ASIO-Guard real-time + dependent channels | armed tracks (anticipative FX off) + receivers | live tracks (I/O buffer) | native low-latency monitor path |
| frozen lane | ASIO-Guard pre-processed | anticipative FX / media buffering | Process Buffer Range | Dropout Protection block |
| monitor Off/On/Auto | Manual / (On) / Tapemachine | off / on / auto | Software Monitoring + Auto Input | monitor button + tape-style |
| recording offset | Record Shift | manual offset + driver latency | Recording Delay | Record Offset |
| capture bridge | — | — | — | — |
| retrospective capture | Retrospective Record | retroactive record | Capture Recording | Retrospective Record |

## 13. Adversarial review (v3 → v3.1)

| # | Sev | Finding | Resolution |
|---|---|---|---|
| 1 | BLOCKER | No transport model: position/continuity/feed undefined; anchor exists only while playing; `ctx.playing` always true | **D2** (live clock: engine-published position + lead while playing, virtual counter + masked feed + held automation while stopped; `twLiveTransport` flag-gated in `render`; stamped ring; explicit repositions) |
| 2 | BLOCKER | MIDI-thru = second producer on the single-producer scheduler ring / 20 ms via the shell | D8: dedicated immediate SPSC ring on the scheduler, device-thread producer; ≤ 2 ms measured |
| 3 | BLOCKER | "Live-only output state" is a speaker lifecycle rewrite (new engine per start, zero-fill unless PLAYING, capture cleared per start) | D5: explicit device × frozen × live machine; `out = frozen + ring`; capture cleared at device start; testkit rule 1 amended; L1a phase with `playback_test` per transition |
| 4 | MAJOR | Case (iii) double-counts siblings; crossfade cannot know when the root stopped containing the track | D3: topmost member nulled, nested clip-muted, folder's own clips silent; epoch-gated flip (D2) |
| 5 | MAJOR | `syncInstrumentSlot` overwrites a processor-level live source; `setEventSource` bumps epoch | D4: live source is a MEMBER of `eventFeed()` while live-owned |
| 6 | MAJOR | Render while armed hits the guard → silent track | D4: renders suspend live lanes; L2 AC4 → concurrent non-root demand |
| 7 | MAJOR | Growing recording cut does not exist | D7: `twGrowingCaptureSource` + `SRecordingContent`, preview policy, macro replacement |
| 8 | MAJOR | Latency ACs below the position decoder's resolution | D9: cross-correlation `assert-monitor-latency`; budgets in frames measured sub-block |
| 9 | MAJOR | Verbs missing from deliverables | §6 + briefs list them |
| 10 | MAJOR | `retireComponentNodes` under-specified; `pause()` stand-in hangs | §5; stand-in deleted |
| 11 | MAJOR | L2 AC3 vacuous (render already barriers) | L2 gate: playback continuation after disarm ≡ no-arm capture |
| 12 | MAJOR | `recordStart` undefined; sign argument | D6 derivation + published-anchor definition |
| 13 | MAJOR | L1/L3 too big for one agent | L1a/L1b, L3a/L3b |
| 14 | MAJOR | `isLiveOwned` folded into `isLaneAudible` breaks feeds/meters | D3: separate wiring predicate |
| 15 | MAJOR | meters do not tick while stopped-and-armed | D9 |
| 16 | MAJOR | plan lifetime unlisted; `startRecording` bypasses `setPlaying` | §3 triggers; D7 |
| — | MINOR | existing capture MIDI input + env; not allocation-free; degraded fallback redundant; test-case input default; WASAPI not event-driven; RT assert vs marker; per-root demand handles; monitor Auto semantics; metronome vs "pump exists only when armed"; `kCacheEntries` text; RT vector allocs; L3 AC1 render; L5 count-in placement | all folded in (D1, D5, D9, L0/L5 briefs) |

### 13.2 Verification pass (v3.1 → v3.2)

| Item | Status → change |
|---|---|
| #1 partial — feed mask vs live member contradicted; `PlaybackContext` is the wrong direction | D2/D4: TWO processor sources (`events_` feed, `liveEvents_`); `feedEnabled` skips the feed only; automation hold via the per-chunk chase build; engine-owned atomic `{seq, deliveredFrame, hostNs}` stamped by the callback |
| #4 arm side only; counter unnamed | D2: `flipEpoch` = root rewire's `contentEpochNow()` after the wiring bump; disarm mirror `flipEpoch'` |
| #5 partial → new hazard (feed member read by the MIDI-out pump / testkit) | live source is never a feed member (D2/D4) |
| #12 partial — recording from stopped has no anchor yet | D6: stamps stored, mapped retrospectively; pre-start frames trimmed or catch range |
| N3 L1b AC1 self-contradictory | Auto semantics stated in D9; the AC split into Auto (input stops on Play) and On (continues) |
| N4 graph vs table | L3a depends on L1a, parallel with L1b |
| N5 harness identity | L1a AC2 restricted: synchronous harness, linear partition-invariant insert (`tw.test.clap.gain`), no curve; the sine fixture only for presence |
| N6 10 Hz root re-sum | D7: no root walk while live-owned |
| N7 thru 2 ms vs the scheduler's own 5 ms gate | L2 AC5 = 5 ms, measured value recorded |
| N8 `midi-in-event atFrame` while stopped | valid only while playing; `now` otherwise |
| N9 testkit in L1a's module list | added |
| N10 no qxa case records audio today | `null` default breaks nothing — stated |
| N11 monitoring "resumes" after a render | a fresh arm (plan rebuilt), never a resumed plan |

### 13.3 Findings during execution (L1a review, 2026-08-17) — v3.3 amendments to D1/D2/D5

Recorded here because the phase agents may not edit the design; the code and
`tw303a/playback/CONTRACT.md` inv. 13-18 are the authority for the details.

| # | Finding | Amendment |
|---|---|---|
| E1 | D1's "position-stamped entries … the RT sums an entry only when its `startPos` matches the frame being delivered" was implemented as **block equality**, but F6 already states that WASAPI's callback block is VARIABLE (`bufferFrames − padding`), so a fixed pump block can never align with the RT grid on real hardware; and a pump that fills the ring to depth against a 2-block drift tolerance repositions in a burst on every start. | The ring is a **position-stamped STREAM consumed by frame range**: the RT keeps a cursor into the head entry (`twLiveMixReader`), drops entries wholly behind its want position (counted), keeps entries in the future (silence for the gap, `notYet`, never popped), sums overlaps and pops only exhausted entries; the epoch gate is per entry, the crossfade carries across entries and callbacks. Without a root page (STOPPED) the stream is its own authority and is consumed **sequentially** — the entry in hand IS the want. Entries carry a **run id** the pump bumps on every reposition, so an abandoned timeline can never jam the ring. |
| E2 | "lead = ring depth" left the pump filling the ring rather than pacing. | `twEnginePosition` gains **`nextFrame`** (the project frame the RT pulls next = the published position; `deliveredFrame` stays what is HEARD, for MIDI-out and metering). The pump keeps `[nextFrame, nextFrame + lead)` covered (default lead = 2 device blocks) and idles otherwise; it repositions when `nextPos < nextFrame`, when `nextPos > nextFrame + lead + block`, or on `LiveGraphPump::requestReposition()` — which the APP calls for D2's one explicit reposition per start/stop/seek/wrap. Ring depth ≥ ⌈lead/block⌉ + 2. |
| E3 | The live lane's frames are project frames summed into device-rate buffers, which the design never scoped. | `twSpeaker::openLive()` **refuses a device whose rate is not the project rate** (`liveRateRefusals()`, one log naming both rates); the app surfaces it. Resolution path: a device-frame-stamped ring, or opening the device at the project rate (ASIO, proposal 35). Recorded as known debt in `playback/CONTRACT.md`. |
| E4 | (L1b) D3's Closure master mode is REFUSED, not run: the plan builder can express it, but the RT still adds the frozen root page whenever the frozen lane is PLAYING and nothing reads `twLivePlan::masterLinear`. Unreachable today — the master is a unity `twMixer` + identity `twRewire` by construction. | Whoever adds a master insert chain lands on the log line; the fix is a `twSpeaker` flag that pulls-and-discards the root while a Closure plan is live. |
| E5 | (L1b) The disarm releases processor ownership BEFORE the re-wire (else the first re-summed page freezes as silence and the epoch gate flips the RT onto it), so during the hand-back tail the pump and the freeze path both render the departing processors. | Bounded to the tail (~256 ms), mutex-serialised; a stateful insert can carry a small artefact across it. Recorded in `main/shell/CONTRACT.md`. |

Gates added for these: T1 (irregular RT grid, sample-exact stream), T2
(threaded pump vs a variable-block RT, 500 blocks, 0 spurious repositions,
occupancy = ⌈lead/block⌉+1), T3 (end to end through the real callback, both
lanes summed, no holes), T4 (rate refusal, both branches).

### 13.4 QBX-283 (2026-11-07): an asset's capture over a live-owned track

D4 names "a preview/asset demand on the reval lane" as the freeze that meets a
live-owned processor and is answered with counted silence; it did not say what
a PLACEMENT of that asset then plays. The answer was: silence, for as long as
the track was armed.

1. **Measured on main fe250a00**:
   - The fixture is a master instrument track (the test sine, one 1 s note, muted), an asset over it, and that asset placed on another master lane at 3 s.
   - Armed under monitor On while playing, the placement's window read rms 0, and `liveOwnedRefusals` rose.
   - Under monitor Auto it was heard on Play, because the track is released then. It was also heard in an offline render, because the render suspends the live lane.
   - A track inside an arrangement never goes live (`SLiveMonitor::rootMixer` is master-only), so the exposure is a master track or folder that is captured into an asset placed elsewhere in the master. That arrangement limit is QBX-286.
2. **The author's answer (option A)**: while the content hears a live-owned
   track, its stale capture is not rebuilt; the placements keep the last good
   capture until the disarm, edits made meanwhile included; a capture built
   while owned is dropped at publish; the disarm recaptures. The rejected
   options were B (keep only the armed track's own pre-arm pages, an engine
   change), C (feed the live performance into the placement) and D (keep the
   silence and announce it). The mechanism is in objects/cut's CONTRACT,
   "A capture over a LIVE-OWNED track keeps the previous one".
3. **Found while building it**:
   - **An arm's own invalidation starts a capture build an instant before the hold.** Measured: the build passed its before-check, then froze the sine after the flip, and one refusal was counted on every arm. So the arm asks the cuts BEFORE flipping the processors, and a newly held cut DRAINS a running build, at most 250 ms. A longer build is the after-check's. A build that finishes during the drain is discarded as well, so an edit made just before the arm stays stale until the disarm; that is the author's decision of 2026-11-07, not an open choice.
   - **Playback capture frame 0 is the DEVICE start.** Under monitor On the device opens at the arm, so a case that arms before Play measures a window shifted by the time between them. The case arms after the transport starts, as `live_instrument_disarm_playback` does.
4. **Gates**:
   - `qxa.asset_capture_armed_holds`:
     - the placement plays the previous capture (0.5568, two-sided against the closed form of the disarmed level), and no refusal is counted;
     - the stale edit (velocity 100 → 50, still 0.55 while armed, 0.278 after the disarm);
     - a first capture made while armed is silent until the disarm.
   - `qxa.asset_capture_armed_race`:
     - a build held at the gate across the arm is discarded, and the previous capture is kept;
     - the disarm alone recaptures;
     - a build held only 150 ms is drained before the flip, with no further refusal.
5. **Sabotages that bite.** The harness writes every file from its own saved bytes, touches it, rebuilds and runs both cases plus seven bystanders: `sampler_armed_bounce_waits`, `…_race`, `sampler_armed_routing_waits`, `…_race`, `live_instrument_disarm_playback`, `sampler_q3_asset_link` and `extract_arrangement_roundtrip`. The clean rebuild after the last passes all nine.

   | Sabotage | Cases that fail |
   |---|---|
   | S0: on main | both: silence, refusals |
   | S1: both before-checks off | both, by their refusal counts (the after-check still keeps the audio) |
   | S2: the after-check off | `…_race` |
   | S3: the re-ask's release off | both: no recapture |
   | S4: the rejected design, rebuild anyway (never hold) | both |
   | S5: the drain off | both, by refusal counts |
   | S6: the hold asked after the flip (the first build's order) | `…_race`'s drain section |

   The bystanders passed under every sabotage. B and D were not built as sabotages: S4 is D minus its log line, and B would need the engine change.
6. **Not gated**:
   - The drain's 250 ms bound on a real long asset. A build that long is still discarded and counted.
   - Recording in Auto (live-owned while recording) takes the same path, but no case records.

### 13.5 QBX-437 / QBX-436 (2026-12-15): corrections to D2's flip

D2's text above stands as written; three of its claims were not what the code
did, and one assumption was wrong. Measured on main 620cee6f with the ring's
counters (now in `SLiveMonitor::describe()`, `ring=`) and capture cases; the
protocol as built is shell inv. 97 item 3.

1. **"The plan's last block carries flipEpoch'" did not cover the blocks
   before it.** Entries queued before the pump adopted the tail plan carried
   the arm's `flipEpoch` and no `flipEpoch'`; a re-summed page landing inside
   the lead had them summed on top - the departing track DOUBLED for 1024 -
   2048 frames, a disarm 1.0 - 2.0 s after the arm. Now the disarm publishes a
   cut (epoch, plan generation) to the ring before its re-wire, and the queued
   entries are gated like tail entries.
2. **"The RT keeps summing the ring while rootPage.contentEpoch < flipEpoch'"
   was not true.** The RT faded the ring out on the first entry carrying
   `flipEpoch'`, whatever page it served, and the tail ended after a fixed
   250 ms: with the re-summed page 800 ms late the track was silent for 765 ms.
   The fade now follows the gate's verdict, and the tail ends when the RT has
   served a page of the disarm epoch (capped at 4 s).
3. **"A 2-3 ms crossfade smooths both flips"**: it does, as a 2.5 ms level
   rise (disarm) or dip (arm) of the flipping track. The root page switches
   hard.
4. **The gate assumed the flipping track enters or leaves the ROOT page.** A
   child of a folder that is already live does neither; its flip now gates
   nothing. The holes of QBX-436 were NOT this gate (it refused nothing in
   any run) but D2's "one explicit reposition", which opened a new ring run
   and dropped the queued timeline: a new plan while playing now keeps the
   queued run and repositions at its end, unless a top-level member joins
   (then the queued blocks lack it, and it still starts over at the clock).
5. **Not fixed, recorded**: one ring entry carries every live member, so a
   flip of one top-level member while another stays live cannot be gated
   per member; and the tail's render of the departing instrument, alongside
   the freeze path's, can step the phase of a note held past the 4 s
   pre-roll at a later page boundary (shell inv. 97 item 3, LIMITS).

### 13.6 QBX-438 (2026-12-15): one entry, several members - the flux and the page hold

Item 5 above was fixed. Measured on main a97fb16c with two top-level sines
on the two channels, one staying live while the other is armed and
disarmed while playing (`live_flip_staying_member`):

1. **The arm's hole was not the gate.** The staying track was silent for
   exactly 1024 frames at every arm, but the ring counters read right after
   it said gated:0, dropped:3, starved:1: §13.5 item 4 had kept D2's "one
   explicit reposition" for a TOP-LEVEL arrival, whose new run made the RT
   drop the queued blocks and starve one while the pump pre-rolled. The
   disarm's hole (905 frames) was the cut refusing entries that held the
   staying track too; with the arm's re-summed page 800 ms late the
   staying track was silent 810 ms.
2. **The ticket's design, a flux layer plus a TWO-PHASE flip, was half
   built.** The flux layer is: the flipping members' share of each entry,
   which the gate takes alone (shell inv. 97 item 3 (g)). The two-phase flip
   (un-wire only once the RT plays entries of the split plan) cannot serve
   the arm: the pump may render the arriving track only once it owns it, and
   owning it before the un-wire makes the root's freezes refuse it. What
   serves both is the dual of the gate: the RT HOLDS the root page the
   queued entries were made for until it reaches the flip's first entry
   (item 3 (h), `AudioEngine::setLiveHoldEpoch`), so the page switches where
   the ring does - and an arm can keep its queued run.
3. **Costs**, none needing a choice: a second ring layer (one block per
   slot: 32 KB at 2 x 1024 x 4); the pump sums the flipping members' output
   once more per block, only while a plan carries a flux; the RT scans the
   few queued entries before each pull; around a flip the frozen lane adopts
   a new page up to a lead plus a block later than it could (an unrelated
   edit landing then is heard that much later). No second render, no added
   monitoring latency.
4. **Not fixed, filed**: the departing track when members stay is not
   rendered as a tail, so a late re-summed page leaves it silent (QBX-440;
   keeping the tail was built and measured, and its overlap with the freeze
   path made the pump late, dropping the STAYING track); and two proposal 60
   M10 holes found on the way (QBX-441, QBX-442).
