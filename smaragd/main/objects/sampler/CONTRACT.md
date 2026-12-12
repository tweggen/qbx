# app/objects/sampler — CONTRACT

Purpose: NassauDigital's MODEL in the app (proposal 56 §4.4, §4.5, milestone
Q1; nassau-digital `docs/DESIGN.md` §2, §2.1, §9.2, §9.3, §12).
`SSamplerProgram` (one instance's program, an `SObject` child of its plugin
slot), the resolver hook a verb finds it through (`ssamplerslots.h`), and the
program verbs: `add-zone`, `remove-zone`, `add-layer`, `remove-layer`,
`set-zone`, `set-layer`, `set-sampler-program`, `select-zones`, and the three
inverse forms `reinsert-zone`, `reinsert-layer`, `restore-sampler-values`.

Since Q2 (QBX-263) it also owns each layer's GENERATIONS (proposal 56 §4.6,
DESIGN §6.1): the jobs that decode a `file:` layer, their install, and the
bounded settle the offline render's barrier makes (invariants 12–16).

Since Q3 (QBX-266) a layer may LINK a qbx asset (proposal 56 §4.7, DESIGN
§6.2): the program holds the link (an `SLink` to the asset body), bounces the
asset into a generation when the asset's own content epoch moves, and refuses
a link that would be a render cycle (invariants 17–21). Since QBX-267 the
same walk refuses a LATER edit that would close such a cycle (invariant 22).

Since Q4 (QBX-268) a layer of a tempo-mode zone whose method is `stretch`
plays its source STRETCHED to the project tempo by qbx's phase vocoder, as a
generation, re-rendered on a tempo change and once more when the source's onset
analysis completes (proposal 56 §4.8, DESIGN §5, §13; invariants 23–27).

Since Q6 (QBX-272) a recording lands IN the instrument: `place-sampler-recording`
(DESIGN §7's landing rule), the instance state the rule reads — the VIEW, the
SELECTED PAD and its bank (`set-sampler-view`), the instance's own RECORD
INPUT (`set-sampler-record-input`), and the LAST KEY PLAYED, which the shell's
key tap writes (proposal 56 §4.10, §11 "Q6 as built"; the invariants headed
"Q6" below).

Since QBX-274 a bounce over content that holds a LIVE-OWNED (armed) track
WAITS for the disarm instead of installing the guard's silence (invariant
32).

Since Q5 (QBX-271) an armed sampler track is PLAYED LIVE through the live
lane (proposal 56 §4.9, DESIGN §9.4). No line of this slice, of tw/sampler or
of the live lane changed for it: the sampler is a generator in slot 0 and
takes the path every instrument takes (invariant 28).

Since QBX-351 (stage 1) a DRUM KIT FROM A FOLDER: `map-drum-folder` scans a
folder of the user's one-shots, plans General MIDI drum zones from the file
names (`sdrumkitmap.h`, a pure planner over generic drum vocabulary) and
replaces the program with them in one undo step (invariant 36). Since stage 2
a file whose name settles no role takes the role its SOUND says
(`sdrumaudio.h`, a pure analysis over samples; invariant 37).

Since QBX-393 the editor's Pad and Key views EXCHANGE two sounds' keys, or
move a sound to an empty key, through `exchange-zone-keys`
(`ssamplerexchange.h`; invariant 48).

Public headers: app/objects/sampler/*.h

Depends on (engine): tw/core, tw/graph, **tw/sampler** (the editable program
`twSamplerProgramModel` and the snapshot it hands the instrument), **tw/plugins**
(the `twPlugin &` the instance initializer takes, reached as a `twSamplerHost`
by capability), **tw/sources** (since Q2: `twSampleSource`, the decoder every
sample in the app goes through, on a generation job's worker), **tw/pages**
(since Q3: the asset bounce freezes the content component's pages,
`twOutputPage`), **tw/sidecar** (since Q4: the onset analysis,
`twDetectOnsets`, and the `onsets` aspect it stores and looks up by the
source's content hash). The vocoder is reached through tw/sampler
(`twSamplerStretch`), not named here. App edges: {actions, model, persistence} — **the RANK of
`objects/midi`** (DESIGN §9.2; proposal 56 Q-6, answered by the author
2026-10-27). It does NOT depend on `objects/track`, although the slot it
configures lives there, and `objects/track` never depends on it (proposal 56
invariant 12). The SHELL joins the two (`main/shell/src/ssamplerwiring.cpp`).

Design: `plan/proposed/56_NASSAU_DIGITAL_SAMPLER.md` §4.4, §4.5, §11 (Q1).

## Invariants

1. **ONE MODEL, AND IT IS THE CORE'S** (A3, proposal 56 invariant 8). The
   truth is a `twSamplerProgramModel` — tw/sampler's pimpl over `nd::Program`.
   qbx never reads or writes a program attribute itself: every parameter, its
   range, the ALL scope, the clamp, the refusals and the XML are the core's.
   `SSamplerProgram` adds undo (through the verbs), persistence, signals and
   the hand-over to the instrument, nothing more.

2. **EVERY CHANGE GOES THROUGH `SSamplerProgram::edit()`**, which edits a COPY
   and commits it only when the edit succeeded: a refusal leaves the program
   bit-identical, however many core calls the edit made before refusing. A
   commit publishes ONE snapshot and emits `programChanged()`.

3. **AN EDIT REACHES EVERY INSTANCE, AND A REBUILT ONE IS BORN CURRENT**
   (proposal 56 invariants 3, 4). Each commit makes a new immutable
   `twSamplerProgram` snapshot and hands an initializer that installs it to
   the bound installer. The shell's installer sets it as the slot's instance
   initializer (future instances: a `setChannelCount()`, a `reloadPlugin()`, a
   rescan) and THEN applies it to the instances that exist through
   `SPluginSlot::applyToInstances()` (under the processor's mutex, then the
   path above the slot is staled). Never through the bare `plugin()` pointer.
   `publishedSerial()` is what every instance's
   `twSamplerHostStats::installedSerial` must equal.

4. **THE PROGRAM OBJECT EXISTS ONLY ONCE AN EDIT SUCCEEDED.** A NassauDigital
   slot has no `SSamplerProgram` until the first verb that changes it (the
   resolver creates it, `create == true`), and a refused `add-zone` creates
   none — the verb validates on a scratch copy first. A slot without one plays
   nothing, exactly as a slot with an empty program does, and saves nothing
   extra: every Q0 file and golden is unchanged. (Proposal 56 §4.4 said
   "created when a NassauDigital slot is inserted"; see §11 Q1.)

5. **UNDO IS ONE STEP PER VERB AND EXACT** (GATES Q1.1, C1.5). Every inverse
   restores ABSOLUTE values and is itself a registered verb, so it
   round-trips through XML:

   | forward | inverse | redo |
   |---|---|---|
   | `add-zone` / `add-layer` | `remove-zone` / `remove-layer` | RE-INSERTS the object the first apply made, same ids — a fresh add is never re-run |
   | `remove-zone` / `remove-layer` | `reinsert-zone` / `reinsert-layer` (the core's XML, at its index) | removes again |
   | `set-zone` / `set-layer` / `set-sampler-program` | `restore-sampler-values` (every replaced value of every target) | re-applies the edit, relative ones from the restored values |
   | `select-zones` | `select-zones mode="replace"` (the previous selection) | re-applies |

   qbx's history re-applies the FORWARD action on redo and re-uses one
   inverse instance for every undo (`SActionUndoCommand`), which is why the
   add verbs remember what they made: a redo that added afresh would mint new
   ids, and the redo of a later `set-zone zone="17"` would then refuse.

6. **IDS ARE NEVER REUSED** (DESIGN §2, Q1.q2). An undone `add-zone` leaves
   `nextId` where the add put it, so a new `add-zone` gets a new id. The undo
   is therefore exact in every zone, layer and parameter, and `nextId` is the
   one field that does not go back — which is what the gates assert
   (`equalsCaptured … ignoreNextId="1"` together with an explicit `nextId=`).
   `add-zone` MAY name an explicit zone `id` (QBX-265): accepted only when
   it is free and `>= nextId`, and `nextId` then moves past the zone and its
   layers, so an id is still never handed out twice; refused when in use or
   below `nextId` (the check is tw/sampler's `addZone()`). Its redo re-inserts
   the same ids like any add.

7. **EVERY REFUSAL IS ANNOUNCED AND MUTATES NOTHING**: `qWarning`,
   `<verb>: track T slot S: REFUSED: <why>`, the core's own reason where it is
   the core that refused.

8. **THE ROOT LIVES IN `SAction::pathRoot_`** (actions/CONTRACT.md inv. 6).
   A verb's `trackPath` may be root-qualified ("Drums:0"); a bare one resolves
   against `pathRoot()`. No class here keeps a root of its own; every inverse
   gets it from `applyPropagatingRoot()`.

9. **THE PROGRAM IS STORED VERBATIM, AS TEXT** (A4, GATES Q1.2):
   `<SSamplerProgram …><program><![CDATA[<NassauDigitalProgram …>…
   </NassauDigitalProgram>]]></program></SSamplerProgram>`. Character data,
   not nested elements, because the project file is read with QDom and QDom
   writes attributes SORTED BY NAME (measured): a program handed back through
   QDom would come back with its unknown attributes reordered, which the
   core's structural equality calls a different program. The core escapes
   `>` in everything it writes, so `]]>` cannot occur; the writer splits the
   section anyway if a kept text ever carries one.

10. **A PROGRAM THE CORE REFUSES ON LOAD IS KEPT, NOT LOST.** A value this
    core rejects (a newer build's polyphony, say) leaves the object
    `!isReadable()`: the text is written back on save character for character,
    the instrument plays the empty program, every edit is refused with the
    reason, and the load says so once. Discarding it would destroy the user's
    program on the next save.

11. **THE SELECTION IS MODEL STATE OF THE OBJECT, NOT OF THE PROGRAM**:
    `select-zones` is undoable (GATES Q1.1), changes no sound, publishes
    nothing, and is NOT saved. `selectedZones()` reports only ids that exist,
    in selection order, so a removed zone drops out and comes back with its
    undo. ASSUMPTION awaiting the author (proposal 56 §11 Q1). *Answered
    2026-11-03 (the author, QBX-279): not saved, as built; a selection made by
    holding keys is not an undo step (invariant 31).*

12. **A `file:` LAYER IS FED BY GENERATIONS** (DESIGN §6.1 rule 1). After
    every committed edit and at bind time, `reconcileSamples_()` compares each
    layer's `src` with what is installed and what is on its way: a new
    `file:<path>` starts a JOB with the layer's next generation number (a
    per-layer counter that never goes back, so an undo that writes the old
    `src` back is a NEW generation); a `link:<n>` is fed by bounces
    (invariants 17–20); any other `src` (`test:…`, empty) REMOVES the layer's buffer (installed as a
    change too); a removed layer takes its buffer and its job with it; a job
    whose `src` was edited again before it finished is CANCELLED and its
    result never installed. The path resolves as the MIDI-file verbs resolve
    an input: absolute; next to the action script (`sampleBaseDir`); next to
    the project file (`SFilePathRef`); the cwd. ASSUMPTION (Q2): the stored
    `src` is the text the verb was given, not re-encoded relative to the
    project on save (relocation and "collect files" are not Q2).

13. **A JOB TOUCHES NO QOBJECT AND NEVER CALLS BACK** (THREADING rule 1: no
    signal, no queued call, no event from the worker; `twSampleSource` itself
    takes a `QString` and logs through `qWarning`, exactly as it does on the
    revalidator pool's `std::thread`s for the feel-flow bounce). One
    `std::thread` per job decodes with `twSampleSource` into an immutable
    `twSamplerSample` (`fromPlanar`, stamped with the generation), stores it,
    sets an atomic `done` and notifies a condition variable. The MAIN thread
    finds it, by POLLING (a 10 ms `QTimer`, running only while a job exists —
    the pumpLocator pattern) or by WAITING on the condition variable
    (`settle()`). Every worker is joined on the main thread: at install, at
    the poll after a cancel, and in the destructor (which releases a held
    one). A decode that fails leaves the layer on its previous generation,
    announced (`generation N FAILED (…); the layer keeps generation M`).

14. **INSTALLING IS A STATE CHANGE, AND ONE INSTALL CARRIES EVERY FINISHED
    JOB** (DESIGN §6.1 rule 2, proposal 56 invariant 6). An install is ONE
    installer call: `future` = program + every current generation (the slot's
    next instance initializer: a rebuilt instance is born with them,
    invariant 3) and `now` = `setSample` for each changed layer, then
    `collectRetired()` — under the processor's mutex, never in `process()`
    (proposal 56 invariant 5; a buffer replaced by THIS install is still
    parked and is freed by the next one). Through the slot's
    `applyToInstances()`, so the param epoch moves and the path above the
    slot is staled. Gated by `assert-sampler-layer trackEpochAdvancedSince=`
    across an install with no edit in between (`qxa.sampler_q2_generations`).

15. **NOTHING IS INSTALLED WHILE AN OFFLINE RENDER RUNS** (DESIGN §6.1 rule
    3). The poll installs only when `SAppContext::isRenderingActive()` is
    false; a job that finishes during a render stays queued and is installed
    by the first poll after it. NOT GATED: a scripted render sleeps on the
    main thread, so no poll can run during one, and the barrier's settle
    leaves nothing outstanding when a render starts (proposal 56 §11 Q2).

16. **`settle()` IS THE BARRIER'S WAIT** (B8, proposal 56 invariant 7):
    synchronous on the calling (main) thread, bounded, waiting on the jobs'
    condition variables rather than the event loop, installing what
    finished (`force`, ignoring rule 15 — the render has not started) and
    reporting how many were outstanding, how long it took, and which job is
    late. The shell calls it from `startRender()` and logs the line GATES
    Q2.3 asserts (`shell/CONTRACT.md`); `wait-sampler-generations` calls it
    without a render.

17. **AN ASSET LINK IS AN `SLink` TO THE BODY, NAMED BY A LINK ID** (proposal
    56 invariant 9). `set-layer src="asset:<name>"` resolves the name once and
    hands the core `link:<n>`, `<n>` an id of THIS program object (minted from
    `nextLinkId`, never reused) whose record is an `SLink` child targeting the
    asset BODY. The src text alone therefore says which body a layer plays,
    and every text-carrying inverse (restore-sampler-values, the core's zone
    and layer XML in reinsert-zone / reinsert-layer) carries a link exactly as
    it carries a file — no inverse names an asset. A rename moves only the
    registry's name; the link holds the body (GATES Q3.4). A link is PINNED
    (the `SLink` exists, and is saved) only while a layer names it; one no
    layer names keeps a WEAK pointer to its body, so an undo can name it again
    but it holds nothing — a pin nobody uses kept a refcount cycle (asset →
    track → slot → program → asset) alive and `~SProject` cannot order a cycle
    (measured: a teardown SEGFAULT). The redo of a `set-layer` names the link
    its first apply minted. A literal `link:` src is refused on every forward
    verb, and `asset:` on `add-zone` / `add-layer` (ASSUMPTION: link with
    `set-layer` once the layer exists).

18. **ONLY THE ASSET'S OWN CONTENT EPOCH TRIGGERS A BOUNCE, DEBOUNCED**
    (DESIGN §6.2, GATES Q3.2). The program listens to
    `SProject::arrangementChanged` (after every action) and, per linked layer,
    compares a KEY — the asset content's root component (identity), its
    `contentEpochNow()`, the window (start, length), the rate and, since
    proposal 60 M7, the read-ahead (its published path latency, invariant
    19) — with the key
    its newest generation (installed or on its way) was bounced from. Equal: no
    work beyond the compare. Different: the layer is marked DUE and a trailing
    debounce (re)starts; when it fires, every due layer is bounced. The
    interval is 150 ms (`SMARAGD_SAMPLER_BOUNCE_DEBOUNCE_MS` overrides it): a
    gesture's burst of actions (16–60 ms apart) costs one bounce, and a 1 s
    asset bounces in 1–11 ms on the dev box (measured, `sampler_q3_asset_link`),
    so the debounce, not the bounce, is the latency a player hears. A NEW link
    (or one an undo writes back) bounces at once, without the debounce; a link
    read from a file is DUE at bind, because a load keeps invalidating after it
    binds (measured: two bounces per load otherwise).

19. **THE BOUNCE IS A GENERATION JOB** (DESIGN §6.1). It runs on the job's
    `std::thread` like a decode and installs exactly as one (invariants
    13–16): the worker freezes the content component's pages over the window
    — the `SCut::buildCapture_` pattern, `freezePage` positions the component
    itself under its own cursor mutex, nothing else is touched — into an
    immutable `twSamplerSample` at the project rate (the first two channels).
    It renders the asset's CONTENT over the asset's window (`windowStep(0)`,
    `getDurationBlocking()`), never the body's own reader, which plays a
    capture rebuilt asynchronously that may be stale. A bounce is cancelled
    between pages when superseded. `rendering` (DESIGN §6.2's mark) is a job
    outstanding OR a bounce due; the previous generation plays meanwhile.
    **The bounce stores ALIGNED material** (proposal 60 D8, M7, QBX-412): it
    freezes the content's component from `base + readAhead`, where readAhead
    is that component's PUBLISHED path latency (`pathLatencyFrames()`, read
    on the main thread into the key), so the sample starts on its material
    and not `latency` frames of silence before it. The readAhead is part of
    the KEY (invariant 18): a path that moved re-bounces the layer although
    the content's epoch did not move. A render's settle sees the current
    path because `SApplication::startRender()` publishes every root first.
    The bounce line names it (", read N frames ahead (proposal 60 D8)",
    only when N > 0). Gate: `latency_sampler_bounce`.

20. **AN OFFLINE RENDER HEARS THE ASSET AS IT IS** (GATES Q3.1). `settle()`
    and the shell's `settleBeforeRender()` first call `flushDueBounces()`,
    which starts every due bounce at once (the debounce cut short), and then
    wait for it like any outstanding generation; the barrier's line names it.
    The debounce never starts a bounce while an offline render runs.

21. **A LINK THAT WOULD BE A RENDER CYCLE IS REFUSED WHEN IT IS MADE**
    (DESIGN §6.2, GATES Q3.3, Q3.q1). `set-layer` refuses an asset from
    which the sampler's own track is reachable, by
    `ssampler::assetReachesTrack`: child and content links (what
    `sarrangements::reaches` walks) PLUS, for every lane passed, the asset
    links of the NassauDigital programs on its slots — a plugin chain is not a
    child link, so without that hop a cycle through a second sampler is
    invisible. Which programs a lane holds is objects/track's knowledge: the
    shell installs `ssampler::setLaneProgramsHook`. A cycle built AFTER the
    link is invariant 22's.
22. **AN EDIT THAT WOULD CLOSE A CYCLE AFTER THE LINK IS REFUSED, BY THE SAME
    WALK** (QBX-267; the author's ruling of 2026-11-01). The shell installs
    `ssampler::assetReachesTrack` as model's whole-graph walk
    (`sarrangements::setReachWalk`), so `sarrangements::reaches` — which
    every containment and placement verb asks — follows sampler asset links
    too: the check a link is made under and the check a later move is made
    under are ONE function. A verb that attaches X under Y asks "is Y
    reachable from X" before it mutates and refuses with the hops in its
    reason: `place-asset`, `reparent-track`, `move-clip`, `duplicate-clip`,
    `link-clip`, `dissolve-arrangement` (which asks about the graph it LEAVES:
    its several moves are pending edges, `sarrangements::PendingEdges`, that
    the walk follows as child links). Proposal 56 §11 "QBX-267" lists the
    verbs that cannot close one, and why. Without the shell's hook (a unit
    test) the walk is the plain child-link one.

23. **A STRETCH LAYER'S GENERATION IS ITS SOURCE STRETCHED TO THE PROJECT
    TEMPO** (DESIGN §5, §13; proposal 56 §4.8). A layer WANTS a stretch when
    its zone's `mode` is `tempo-loop` or `tempo-oneshot`, its `tempoMethod` is
    `stretch`, its `beats` > 0 and the project has a tempo
    (`SProject::getBPMTempo()`). Then its generation job decodes (or bounces)
    the source and stretches it through `twSamplerStretch` by
    s = (beats · 60 / bpm) / (loop frames / source rate), the loop being
    `[loopStart, loopEnd)` clamped into `[start, end)` as the core clamps it
    (without loop points `[start, end)`): uniform, so a lead-in and a tail are
    stretched alike. The buffer carries s as its time scale; the CORE scales
    the layer's positions by it (DESIGN §13, settled 2026-11-02), so the model
    keeps source frames and qbx writes no program attribute. At s == 1 exactly
    (the loop's own tempo) and with beats = 0 the source plays as it is. This
    is the one place qbx READS program attributes beyond `src` (the zone's mode
    and method, the layer's beats and positions): what to render ahead is the
    host's decision. Numbers are parsed with `QString::toDouble` (C locale;
    `strtod` reads "1.5" as 1 under a German LC_NUMERIC, measured).

24. **THE SOURCE IS KEPT, AND EVERY CHANGE OF THE WANT IS A NEW GENERATION**.
    A stretch layer's generation keeps its unstretched source (planar, with its
    content hash) beside it. `checkStretch_()` compares each layer's want (the
    mode / method / beats / positions / tempo above) with the want of its
    newest generation (on its way, else installed) after every committed edit,
    on `SProject::bpmTempoChanged` (set-tempo and its undo, the loader), and
    when an onset analysis finishes; a difference starts a RE-STRETCH from the
    kept source (no decode, no bounce; a linked layer keeps the key its source
    was bounced from), superseding a job on its way. A want that turns OFF is a
    generation too (the source, unstretched). A layer with no kept source
    (it did not want a stretch before) starts from its `src`.

25. **ONSETS: FROM THE SIDECAR STORE, ELSE AN ANALYSIS THIS OBJECT STARTS**
    (DESIGN §5: the vocoder places its transient keyframes from the source's
    onsets). The job's worker asks the sidecar store for the source's `onsets`
    aspect by content hash (params-agnostic, as twGrainSource does). With none,
    the generation is stretched on the vocoder's fixed keyframe grid and, once
    installed, `maybeAnalyze_()` starts an ANALYSIS job on the kept source: a
    `std::thread` (not the revalidator's analysis lane, which a render pauses
    and which queues behind unrelated work — Q2's reason for its jobs) that
    runs `twDetectOnsets` with SPlainWave's parameters and STORES the result in
    the sidecar store (when enabled), so the next decode finds it. Its
    completion (polled, like a job) records the onsets by content hash and runs
    `checkStretch_()`: a stretch layer whose generation used other keyframes
    (the fixed grid) is re-stretched with them — a new generation. An analysis
    that finds no onsets changes nothing (the fixed grid is what an empty list
    means) and makes no generation.

26. **THE BARRIER WAITS FOR GENERATIONS, NOT FOR ANALYSES.** `settle()` first
    acts on analyses that have FINISHED (their re-stretch is then outstanding
    and waited for), never on one still running: a render after a tempo change
    hears the stretch (Q4.q1, Q2.3's mechanism), and a render before the
    analysis completes hears the fixed grid. Every render is still one
    generation; which one depends on whether the analysis finished, exactly as
    DESIGN §5 orders it ("rendered again when the tempo changes and once more
    when the analysis finishes"). `waitAnalyses()` (and
    `wait-sampler-generations analysis="1"`) is the bounded wait that a case
    uses to place itself after the completion.

27. **THE STRETCH IS DETERMINISTIC.** `twSamplerStretch` runs
    `twPagedVocoder::warpOffline` (single-threaded, double math, fft 2048, hop
    512, pitch ratio 1 — the twGrainSource configuration) over the whole
    source into exactly llround(frames · s) frames; the same source, factor and
    onsets give the same bytes in every process (gated against goldens). No
    stretch runs on the audio thread: the worker renders, the main thread
    installs (invariants 13–15).

28. **LIVE PLAY IS THE LIVE LANE'S, AND AN INSTALL NEVER TOUCHES A SOUNDING
    VOICE** (proposal 56 §4.9, Q5; DESIGN §6.1 rule 4, §9.4). An armed (or
    monitoring) NassauDigital track is played by the LiveGraphPump like any
    instrument: the live event source is collected inside the slot
    processor's render (plugins inv. 46), the block is the device's, and the
    rate refusal is the lane's (playback inv. 18). Nothing here or in
    tw/sampler knows whether a block is live or frozen, and nothing may start
    to: a sampler-specific live path would be a second latency to keep equal
    to nassau-analogue's. While the chain is live-owned a generation install
    still goes through `applyToInstances` (under the mutex the pump's render
    holds, so it lands between two live blocks) and stales the track as
    always (invariant 14); the live lane's exclusion keeps that stale from
    becoming a freeze of the live-owned processor. A voice already sounding
    keeps the buffer it started on (the core parks the replaced one, invariant
    5 of proposal 56); the next note plays the new generation. Neither the
    install nor `setSample` may reset the instance or drop a swap while a
    voice sounds.

### Q6 (QBX-272): recording into the instrument

Unnumbered here, because the Q5 and Q8 changes add invariants
in parallel; they are renumbered when those land.

- **THE VIEW, THE SELECTED PAD AND THE RECORD INPUT ARE STATE OF THIS OBJECT,
  NOT OF THE PROGRAM** (the author's answer of 2026-11-02, nassau-digital
  DESIGN §13). `view` (Key by default), `padBank` (0..5), `pad` (0..15) and
  `recordInput` (`audio:<device>:<mask>` or empty) are saved as attributes of
  `<SSamplerProgram>`, each only when not the default — every earlier file is
  byte-unchanged — and never in the program text, so an exported program never
  carries them. *Since QBX-277:* pad n = 16·bank + pad plays the key the
  PROGRAM gives it (below); six banks (the author, 2026-11-03), and a pad
  exists when it has a key, so pads 92..95 exist only with a table row. A bank or pad out
  of range is never stored. A value this build cannot take on load
  is announced and the default kept. Changed only by `set-sampler-view` and
  `set-sampler-record-input`: undoable, absolute inverses, no sound, nothing
  published; both create the program object (as add-zone does), a refused one
  creates none. The one exception (QBX-277): a note from the device tap
  selects the pad on its key (next item but one), live and not an undo step.
- **A PAD NAMES A KEY, AND THE KEY IS THE PROGRAM'S** (QBX-277; nassau-digital
  DESIGN §13, "Settled on 2026-11-03, pads"). The core's `<Pads>` table, one
  `<Pad n key/>` row per pad off its default 36 + n, lives IN the program
  text, so it travels into an export and a library; qbx never reads it
  itself, only through `twSamplerProgramModel::padKey` / `padRows` /
  `padsOnKey` / `padSelectedByKey` / `zonesCoveringKey`, each the core's own.
  The pad's zone is the zone covering its key, so several pads share one
  zone. `set-pad-key` (n, key) changes only the pad's key, through `edit()`
  like every program verb (it publishes); the default key removes the row;
  its inverse is `set-pad-key` with the previous key. The zone attribute
  `pad` is kept by the core and means nothing to qbx.
- **A DEVICE NOTE SELECTS THE PAD ON ITS KEY** (DESIGN §13, 2026-11-03): the
  key tap that sets `lastKey()` also calls `selectPadByKey()`, which switches
  bank when the pad is in another; on a key several pads share, the selected
  pad stays if it is one of them, otherwise the lowest-numbered one is
  selected (the core's `padSelectedByKey`). A key no pad plays changes
  nothing. It works in every view. The selection it leaves is saved like any
  other; the change is not an undo step (the author, 2026-11-03) and does not
  mark the project modified.
- **THE LAST KEY PLAYED IS LIVE AND COMES FROM THE DEVICE TAP**: `lastKey()`
  is the last note-on (velocity > 0) the instance's own sink of its track's MIDI
  input port delivered — the shell's `SSamplerKeyTaps`, the tap Q7.2 reads too,
  never the engine's event feed, so a sequenced note does not move it. -1 until
  a key is played; not saved, not undoable.
- **WHERE A RECORDING LANDS IS DECIDED ONCE** (DESIGN §7). `place-sampler-
  recording` resolves the target (`target`, else the view: Pad → pad, any other
  view → key) and the key at its first apply, builds its children — add-zone,
  add-layer or set-layer for the program, `create-file-asset` (through the
  registry) for the asset — and HOLDS them, so the redo re-applies the same
  children: the same zone and layer ids, the same asset name. Pad (QBX-277;
  Q6 took the first zone with keyLo = keyHi = the key): the pad's zone is THE
  zone covering the pad's key — when exactly one covers it its first layer is
  replaced (src, start, end, loop points reset, beats 0; every other setting
  kept) and every pad on that zone hears it; when none does, a one-key zone
  rooted there; when MORE THAN ONE does (velocity layers, round-robin zones),
  REFUSED with a reason naming the key and the zones. A pad with no key is
  refused too. Key on an empty
  program: a zone over the whole keyboard at the core's default root (60). Key
  on a program with zones: a one-key zone rooted on the last key played;
  REFUSED when none has been played. A refusal changes nothing: the file is
  pre-flighted before any child applies.
- **THE RECORDING IS A FILE LAYER AND AN ASSET** (Q-4). The layer's src is
  `file:<path>` (the capture's absolute path; fed by generations as every file
  layer, invariant 12), start/end = the kept span. The asset is a separate
  registered body (an `SCut` over the file), not a link the layer plays: the
  layer never bounces it. One undo removes both.

### Q7 (QBX-279): the editor's half

The editor itself is `app/samplerui` (its CONTRACT); three rules of this slice
changed for it.

29. **A PROGRAM OBJECT MADE BY A VERB STARTS IN THE PER-USER DEFAULT VIEW**
    (DESIGN §7: "a new instance starts in the view a per-user setting names";
    proposal 56 Q7.1). The shell's resolver sets the view of a program it
    CREATES from `ssamplerwiring::newInstanceView()` (`SOpt::SamplerDefaultView`,
    default `key`) before adopting it; a program read from a file keeps the view
    it was saved with (the attribute, or Key when absent). `set-sampler-view`
    naming no view on an instance with no program object keeps that default
    view, and its inverse restores it (it read Key before QBX-279).

30. **ONE GESTURE OF `set-zone` / `set-layer` / `set-sampler-program` IS ONE
    UNDO STEP.** `SSetSamplerValuesAction::mergeKey()` is the verb, the root,
    the address, the selector, the parameter NAMES and the gesture
    (`gestureKeySuffix`); `mergeWith()` takes a later edit of the same targets
    and parameters within the same gesture (`sameGesture`), replacing the values
    and keeping the inverse the first apply captured. Never merged: an asset
    link (`src="asset:…"`: the first apply minted a link) and a RELATIVE value
    (two `+1` applied +2; a merged forward of the later `+1` would redo half).
    A script says "one gesture" with `gesture="n"` (QBX-206's script range); an
    action nobody stamped is unique and merges with nothing, so every scripted
    or pane edit stays its own step. The editor's knobs stamp a drag.

31. **HAND SELECTION SETS THE SELECTION DIRECTLY** (the author, 2026-11-03):
    keys held on the instance's device input while its editor is open call
    `setSelection()` — not `select-zones` — so no undo step; the selection stays
    model state of this object and is NOT saved (invariant 11, now the author's
    answer, not an assumption). `select-zones` stays undoable.

### QBX-278: a library program, and the pad reassignment as an overlay edit

32. **A LIBRARY INSTANCE IS BASE + OVERLAY, AND ONLY THE OVERLAY IS EDITED**
    (nassau-digital DESIGN §8; the author's decision of 2026-11-04).
    `set-sampler-library` gives the instance a read-only BASE (the library
    program's text, read once and kept) and an OVERLAY
    (`audio::twSamplerLibrary`, tw/sampler's forwarder to the core's
    nd_overlay); `model()` is always `library()->applied()`, the base with the
    overlay applied, and is replaced only through `editLibrary()` or
    `restoreProgramState()`, which publish like `edit()`. `edit()` REFUSES on
    a library instance, so no program verb can write into what the next
    overlay edit would recompute away (since QBX-282 every forward program
    verb records its overlay edit instead: invariant 35); `set-pad-key`
    there records the core's
    `set-pad` (`n`, `key`, `key.was`), and `hide-pad n=` the core's
    `hide-pad` (a base `<Pads>` row left out of what plays; refused off a
    library, and for a pad with no base row or a row that does not play). A newer base under the overlay
    (`set-sampler-library` again) keeps the overlay; an edit whose base value
    moved still applies and is reported drifted (`twSamplerLibrary::report()`);
    `rebase-sampler-library` accepts the base. Every inverse of these is
    `restore-sampler-state` with the instance's whole state before, which for
    an overlay edit is exactly "remove the edit and write the previous value
    back". Saved as `<library><base>CDATA</base><overlay>CDATA</overlay>
    </library>` after `<program>` (which holds the applied program, for a
    reader that does not know `<library>`), only for a library instance, so
    every other file is byte-unchanged; a `<library>` the core refuses on load
    makes the program unreadable (invariant 10) and is written back verbatim.

### QBX-274: a bounce over an armed track waits

33. **A BOUNCE OVER A LIVE-OWNED TRACK IS DEFERRED UNTIL THE DISARM, AND
    NEVER INSTALLED SILENT** (the author's answer of 2026-11-04; proposal 21
    D4). A track the live lane owns refuses every freeze but the pump's and
    answers silence, so a bounce of content that holds one would be silence
    there. `ssampler::liveOwnerOf(body)` — a hook the shell installs over
    `SLiveMonitor::liveOwnedTracks()` (the closure only) and the PLAIN child/content walk from the body,
    never the sampler hops — since QBX-285 that walk (`ssampler::assetHears`)
    also follows the ROUTING edges a bounce hears through (invariant 34: a
    return's aux source, each key lane, a send lane's senders; never a lane's
    outgoing sends), so an armed source that a return or a keyed slot inside
    the asset taps holds the bounce too — is asked twice: BEFORE a bounce starts
    (`startBounce_`: owned → no job, no `renders` count) and AFTER it finished
    (`installFinished_`: owned now → the result is DISCARDED, because a track
    armed while the job ran may have given it silence, frozen by the worker or
    read from a page another thread froze while the track was owned). Either
    way the layer keeps playing what it played — its previous generation, or
    nothing when it had none — and is marked WAITING (`LayerState::waiting` =
    "track armed", `waitingFor` = the track's spec; `assert-sampler-layer
    waiting= waitingFor=`), announced once per wait. A waiting layer is not
    made due by later edits; `ssampler::liveOwnersMayHaveChanged()` (the shell
    calls it on `SApplication::liveLanesMayHaveChanged`) re-asks the hook for every waiting layer of every program and
    bounces the freed ones at once (marked due for the debounce while a render
    runs). **AN OFFLINE RENDER BOUNCES FRESH** (the author, 2026-11-04, on
    #346): `startRender()` suspends the live lane before its settle, so during
    the settle nothing is live-owned (a suspended track is NOT in
    `liveOwnedTracks()`), the waiting layer is bounced as the asset is, the
    render hears it — the same bytes as a render with the track disarmed or of
    the project loaded fresh — and the wait is over; that generation stays
    installed for live playback after the render. The resume is a fresh arm
    that moves the content epoch again, so the next action makes the layer due
    and it waits again, still playing the render's (correct) generation. The wait is not saved: a loaded
    project arrives with nothing live-owned (proposal 21 D9), so a reloaded link
    bounces as before. A layer that stops naming a link, or is removed, drops its
    wait (and an undo brings it back with the link).

### QBX-269: routing edges are edges

34. **THE CYCLE WALK FOLLOWS ROUTING EDGES** (QBX-269; proposal 56 §11
    "QBX-269 as built"). An asset over a track or a folder may hold a return
    or a keyed slot that taps a lane OUTSIDE it, and its bounce hears that lane
    (measured): a sampler linking such an asset over a return of its own aux
    output re-bounced itself for ever. So `ssampler::assetReachesTrack` also
    follows, for every lane it passes, the lanes that lane's output is ROUTED
    from — a return's aux source, each keyed slot's key lane, a send lane's
    senders — which the shell supplies (`ssampler::setLaneRoutingSourcesHook`,
    beside the lane-programs hook). The MODEL's edges, not today's wiring: a
    disabled tap and a source the pass leaves unwired count. A send FROM a
    lane is not an edge into it. Link time (invariant 21) and the late check
    (invariant 22) see it through the same function, and the routing verbs ask
    it too: `set-return-source`, `set-plugin-sidechain` and `add-send` refuse
    an edge X ← S when S already reaches X (`sarrangements::reaches(S, X)`),
    worded "…would close a sampler asset-link cycle (<hops>)" or, with no
    sampler hop on the path, "…would close a reference cycle". The hops name
    routing edges too (`the return "R" taps "S"`, `"K" is keyed from "S"`,
    `"S" sends to "L"`); `samplerHop` says whether the path took a sampler
    hop, and the shell's reach walk keeps model's `via` empty when it did not.
    `add-return-track`, `add-send-lane` and `set-send` cannot close one
    (proposal 56 §11 "QBX-269" item 6). Through the same walk a MOVE that
    would build one of proposal 55 D7's same-arrangement shapes (a return
    into its own source folder, a keyed track into its own key source) is
    refused as a reference cycle rather than built and left for the mixer
    pass to unwire (the author, 2026-11-05). The live-owner check
    (invariant 33) follows the same edges through the same hook (QBX-285).
    Gates: `sampler_routing_cycle_link`, `…_return`, `…_sidechain`,
    `…_send`, `…_late`, `…_d7_move`; for the live-owner half
    `sampler_armed_routing_waits` and `sampler_armed_routing_race`.

### QBX-282: every program verb on a library instance is an overlay edit

35. **ON A LIBRARY INSTANCE EVERY PROGRAM VERB RECORDS AN OVERLAY EDIT**
    (nassau-digital DESIGN §8, "Settled on 2026-11-07"; proposal 56 §11
    "QBX-282 as built"). Each verb goes through `editLibrary()` with the
    matching `twSamplerLibrary::record*()` (the core's `recordZoneEdit`,
    `recordLayerEdit`, `recordProgramEdit`, `recordAddZone`, `recordAddLayer`,
    `recordHideZone` and `recordHideLayer`, run on what plays now). The
    inverse of each is `restore-sampler-state` with the whole state before,
    so one qbx verb is one undo step however many overlay verbs it writes.
    - **Parameters.** `set-zone` / `set-layer` / `set-sampler-program`
      record one `set-zone` / `set-layer` / `set-program` per target. A list
      or ALL is expanded over what plays now, and a relative value is stored
      as its absolute result with its `.was`.
    - **Gestures.** ONE GESTURE IS ONE VERB PER TARGET. A later step of the
      same gesture (the same `mergeKey()`) that finds the instance exactly as
      the previous step left it (`SSamplerProgram::libraryGesture()`, live
      state, not saved) records from the state the gesture STARTED from. So a
      drag leaves the final value with the `.was` from before the drag, and
      the live overlay equals its redo and its reload. Separate edits append.
    - **Adds.** `add-zone` / `add-layer` record `add-zone` (+ one `add-layer`
      per layer) / `add-layer` with ids from the overlay range (1,000,000
      on). An explicit `add-zone id=` is accepted only when it is
      `twSamplerLibrary::nextOverlayId()` (the core's own choice, by a dry
      run); the editor's drop predicts its ids from it.
    - **Ids are never reused.** `restoreProgramState()` from one library
      state to another keeps the overlay's `nextId` at least where it was, so
      an undo of an add is exact but for `nextId`. The add's redo restores
      the state its first apply left (`libDone_`), with the same ids.
    - **Removal.** `remove-zone` / `remove-layer` record `hide-zone` /
      `hide-layer`, of a base object and of one the overlay added alike (the
      `add-*` verbs stay).
    - **Asset links.** `set-layer src="asset:"` stores this object's
      `link:<n>` with `src.was` the base's src. `heldLinks()` (what is pinned
      and saved) is every link a layer of what plays names PLUS every one an
      overlay verb's `src` names, orphaned verbs included, so a base that
      brings the layer back plays the asset again.
    - **Recording.** `place-sampler-recording` needs nothing of its own: its
      program child (add-zone, add-layer, or set-layer replacing layer 1, a
      base zone's included) is one of the above.
    - **Refused on a library.** `reinsert-zone`, `reinsert-layer` and
      `restore-sampler-values` are a program of its own's inverses, and
      `edit()` refuses them there.
    - **Flatten.** `flatten-sampler-library` (the core's `flatten()`) makes
      the instance a program of its own that plays what the library played.
      The overlay's ids are kept (`reinsertZone` / `reinsertLayer` accept an
      overlay-range id above `nextId`, so a removed one can be undone after
      the flatten). Orphaned, refused and unknown edits are dropped, as is a
      link only such an edit named. Its inverse is the library, base and
      overlay byte for byte.

    Gates: `sampler_library_set_values`, `…_structure`, `…_link`,
    `…_recording`, `…_drop`, `…_flatten`.

### QBX-351: a drum kit from a folder (stage 1)

36. **A FOLDER IS ONE KIT, AND MAPPING IT REPLACES THE PROGRAM IN ONE STEP**
    (the author's decisions of 2026-12-03: one folder = one kit, no append
    mode; qbx ships no sound and no knowledge of any sample source).
    - **The planner is pure** (`sdrumkitmap.h`): relative paths and lengths
      in, zones, layers and a report out; no file is opened there, so every
      rule is unit-tested over invented names (`drumkitmap_test`). Its
      vocabulary is GENERIC drum words only: no table, spelling or special
      case keyed to a pack, vendor, machine or download, in code, docs or
      tests.
    - **Classification is by name** (the file's own, then the folders above
      it, nearest first, the file's modifiers still applying) and AMBIGUITY
      IS REPORTED, NEVER GUESSED: two instruments in one name, a modifier pair
      that contradicts itself, `bell` / `cymbal` alone, and an abbreviation
      (`ch`, `oh`, `bd`, `sd`, `cp`, …) in a folder that also holds a longer
      non-drum word it could stand for (`ch` beside `chord`). An ambiguous or
      unclassified file is never dropped: it goes on a free key above the GM
      range (82..127, then 34..0), in path order, after every leftover of
      pass 2 below, marked in the report.
    - **Variants**: velocity tags split the range into equal windows
      (softest lowest; a tag shared by several files is a round robin inside
      its window), an explicit round-robin marker and its number (`rr 2`,
      `alt1`, `var 3`) makes one round-robin group, at most four layers a
      zone. **A PLAIN number is a different sound, not a variant** (QBX-381,
      the author's decision of 2026-12-06): `Kick 1` and `Kick 2`, like
      `Kick Deep` and `BD Punch`, are two kicks on two keys. Several sounds
      of one role are ordered by their name without the number, then by the
      number's VALUE (`Kick 2` before `Kick 10`), then by path. A `loop` name
      or a file longer than `maxSeconds` is `not-one-shot` and not mapped.
    - **Glued words are read** (QBX-389, 2026-12-06). A name is often one
      word with no case or digit edge to split it (`Bongoh`, `Timbalell`, `Ohhs`,
      `BassDruml`, `Cowbe`), and before QBX-389 such a word was not read at
      all, so the audio fallback decided.
      **A variant suffix**: a STEM of at least three letters that names a
      role on its own (a role word or abbreviation, `tom`, a hat word; a
      compound's second word carries it for the compound, `BassDrumh`),
      followed by NOTHING BUT one variant letter, one to three times. On a
      hat or cymbal `s` is short (after an abbreviation only: after a full
      word an `s` is a plural, `Hats`, `Rides`) and `l` long; on every other
      role `l` is lower and `h` higher: lll < ll < l < plain < h < hh < hhh
      (`Classification::variant`, -3..3). The narrow shape is what keeps
      ordinary words whole: `hall`, `shell`, `dull`, `toll` have no stem, a
      two-letter stem is none (`hhl`), and `Snareme`-shaped words, whose rest
      is not variant letters, say nothing more than their sound.
      **A short form**: a word of at least four letters that is the start of
      vocabulary words all naming ONE role (or the hat, tom or cymbal word)
      is that word, read as an ABBREVIATION (confidence 0.8, the folder rule
      applies: `shak` beside `shakuhachi` is ambiguous): `cowbe` cowbell,
      `shak` shaker, `caba` cabasa, `snar` snare. A start shared with a
      modifier or another role is none (`clos`: closed hat and `closed`).
      The side stick gained `sst` and `sstk` (`ss` alone is too short to be
      safe). **An abbreviation never collides with its own variants**: a
      word of the folder that is a glued variant or a short form is drum
      vocabulary, and so is the abbreviation followed by nothing but one
      variant letter (`ohh` beside `ohhl` and `ohhs`, `ch` beside `chl`).
      A name that says nothing (a pack, vendor or machine word) stays with
      the audio fallback; no such word is ever added to the vocabulary.
      **A glued variant is a different sound** (its own group, like a plain
      number). The plain one is the PRIMARY, on the role's first key (plain
      snare on 38); the others follow nearest to it first, the lower of two
      equally near (plain, l, h, ll, hh, …; on a hat plain, s, l), through
      the two passes below. **The toms are packed by it**, lowest first
      (`Rack Tomll` .. `Rack Tomhh` on 41 43 45 47 48), after their word and name and
      before their plain number. ~~A lower variant of a low-pair instrument
      is its LOW one, on the pair's low key (`Bongol` on 61).~~ **Retired by
      QBX-391** (2026-12-07): the pair's low key lies ABOVE its high one
      (bongo 61 over 60, conga 64 over 63), so that rule put `Bongol` above
      the plain bongo. A lower variant is now a variant of the instrument
      like any other; only a WORD (`Bongo Low`) makes the low one.
    - **The keys: TWO PASSES** (QBX-381, the author's decisions of
      2026-12-06).
      **Pass 1** gives every sound its role's standard key: each role's
      first sound its first key, then the role's other standard keys to the
      next sounds (a second kick on 35, a second snare on 40, a low bongo on
      61 before a second high one may take it), a group's first zone before
      its further ones (more than four layers). **In pitch order** (QBX-391,
      the author's decision of 2026-12-07, "only in pitch order"): such a
      further key goes to a sound with a glued variant only when the key
      lies on the variant's side of the role's first key: above it to `h`,
      `hh`, … (a hat's or cymbal's `l`, long), below it to `l`, `ll`, … (`s`,
      short), the nearest to plain first. A key no such variant takes stays
      free for the next sounds and for pass 2. The other key of a low/high
      pair is such a key: `Snareh` takes 40, `Bongoh` the low bongo's 61,
      `Congah` the low conga's 64 and `Congal` the mute's 62, while `Snarel`
      and `Kickh` take none (40 lies above 38, 35 below 36). The reference is
      the role's first key whether or not a plain sound holds it; with none,
      the variant nearest to plain takes that key (`Snarel` on 38, `Snarell`
      below it on 37). A sound with no mark (a plain number, a name without a
      variant) still takes the next free other key (`Snare 2` on 40). **The toms are PACKED** on
      the white keys F..C, 41 43 45 47 48, lowest on 41, in the order floor
      < high floor < low < tom < mid < high; toms of one word follow their
      plain number the drummer's way, **Tom 1 the HIGHEST** (`Tom 1..5` on 48
      47 45 43 41, `Tom 1..3` on 45 43 41), and by their glued variant
      lowest first (QBX-389); toms placed by their sound (role
      `tom`) come after the named plain toms, by measured pitch. So a lone tom
      of any word plays on 41, floor/low/mid/high on 41/43/45/47, and a fifth
      named one puts the high tom on 48. `roleKeys()` gives a tom its place in
      a full five-tom kit; the packing decides. **The tom keys are the
      toms'** (QBX-392, the author's decision of 2026-12-07): no other sound
      takes 41 43 45 47 48 in either pass, even one the kit leaves empty. No
      other role has one among its standard keys (`roleKeys()`, gated), so
      pass 1 never offers one, and every search of pass 2 steps over them.
      **Pass 2** places the LEFTOVERS (a role's sounds beyond its standard
      keys, a sixth tom, a group's further zones) on a key the kit leaves
      empty after pass 1, NEAR the role's standard keys: **at most 6
      semitones** away (`kNearby`, a tritone), the nearest first, the lower of
      two equally near; **kicks only downward** from 36 (`Kick 1..4` on 36
      35 34 33, at most down to 30), **toms only upward** from 48 (the
      leftovers are the highest toms: 49, or 50 beside a crash). **A glued
      variant goes its own way** (QBX-390, the author's decision of
      2026-12-06): from its role's first key (the plain sound's), one marked ABOVE the plain
      sound (variant > 0: `h`, `hh`, …; on a hat or cymbal `l`, long) takes
      the nearest free key UPWARD, one marked BELOW (`l`, `ll`, …; on a hat
      or cymbal `s`, short) DOWNWARD, within the same 6; only when its own
      way has none, the other way. **QBX-391**: its own way starts BEYOND
      the key of its series' variants nearer to plain on that side (the same
      role and name without the variant), still within 6 of the first key:
      pass 1 may give `Snareh` 40 and leave 39 free, and `Snarehh` going up
      from 38 would land below it; it lands on 42 (41 is a tom key).
      **QBX-392**: a search that reaches a tom key skips it and goes on the
      same way, still within 6 of the first key, then the other way, then
      the top; a hat's or cymbal's `s` stays below and `l` above where the
      kit leaves room (`Ohhs Ohh Ohhl` on 44 46 49, `Phhs Phh Phhl` on 42
      44 46, `Crshs Crsh Crshl` on 46 49 57, a numbered second closed hat
      on 40), whatever the number of toms. Where the non-tom keys on a
      variant's side run out (a kit with every hat series), it takes the
      other way or the top, and that series is out of order. Leftovers are taken nearest-to-plain
      first, each going outward, so a series `lll` .. `hh` of a one-key role
      lands in ascending keys (`Shakerlll` .. `Shakerhh` on 67..72), and with
      QBX-391's pass 1 so does a series of a role with more standard keys
      (`Snarelll` .. `Snarehh` on 35 36 37 38 40 42, `Congalll` ..
      `Congahh` on 60..65, `Bongolll` .. `Bongohh` on 57..62). This
      holds for a kick's variant too (`Kickh` on 37); a plain-numbered kick
      still goes only down, and a sound with no mark (a plain number, a name
      without a variant, a file placed by its sound) keeps the nearest key
      either way. Nothing free
      that near: **on top**, the free keys 82..127, then 34..0. "Nearby" is a
      bounded distance rather than "anywhere in the GM range 27..81" so a
      leftover snare never lands an octave away among the percussion.
      Leftovers are placed in group order, all of them before the
      unclassified and ambiguous files take their free keys.
      **`overflow`** still marks every zone off its role's first standard key
      (for a tom: off its packed key, i.e. a sixth tom or a further zone);
      the report grammar is unchanged. Gates: `drumkitmap_test` (each rule
      over invented names), `sampler_drum_map`, `sampler_drum_kit_editor`,
      `sampler_drum_map_audio`, `sampler_drum_map_hat_split`.
    - **The zones**: one key each (`keyLo` = `keyHi` = `rootKey`), `keyTrack`
      0, `mode` oneshot; the three hats share CHOKE GROUP 1 (the core's
      groups, DESIGN §2), so a closed or pedal hat cuts an open one. The
      editor's choke control and the render gate of the cut are QBX-352.
    - **What is replaced**: every zone, and the program's `name` (the
      folder's own name). KEPT: polyphony, the bus drives and output levels,
      master tune and the `<Pads>` table — how the instance is played, not
      the kit; a pad names a key (36 + n by default, QBX-277), so pad 0 plays
      the kick without a pad edit.
    - **ONE replacement, not a composite**: the plan goes in through ONE
      `edit()` (all or nothing, one snapshot), the inverse is
      `restore-sampler-state` with the program before, BYTE FOR BYTE,
      `nextId` included — the whole-program verbs' rule
      (`set-sampler-library`, `flatten-sampler-library`), not invariant 6's
      add-verb rule: the mapping's ids exist only in the state the undo
      leaves, and the redo puts that very state back (same ids, no new scan).
      A composite of `remove-zone` / `add-zone` would publish one snapshot per
      zone and could stop half-built.
    - **On a library instance** (invariant 35) the same replacement is
      recorded in the overlay: a `hide-zone` per zone that plays, `add-zone`
      + `add-layer` per planned zone (overlay-range ids), `set-program name`;
      the base is untouched, the undo exact but for the overlay's `nextId`.
    - **The report** (one line per file; the grammar heads `sdrumkitmap.cpp`)
      is logged and kept on the object, `drumMapReport()`: live state, not
      saved, not undone, read by `assert-drum-map`.
    - **The folder is scanned on the main thread**: every audio-named file is
      decoded by `twSampleSource` to learn whether it decodes and how long it
      is. Fine for a kit; a folder of long files makes the verb slow (stage 3's
      UI may want a worker).
    - **A folder inside the vault is mapped as vault items** (plan 59 V4,
      QBX-361; §3.9: "the drum auto-mapper can then map from there, writing
      `vaultref` layers"): each file `svaultref::itemAt()` names as a vault
      item gets `src="vault:<hash>"` (invariant 38), never a `file:` path
      into the vault (plan 59 D6); any other file was `file:` + `path` until
      QBX-371 (invariant 41: copied into the project, or used in place). Gate: `vault_zip_import` (a generated zip imported into the
      vault, then mapped).

### QBX-351: the audio fallback (stage 2)

37. **A NAME THAT CLASSIFIES IS NEVER OVERRIDDEN BY ITS SOUND** (with one
    refinement, QBX-366: a name that says only HAT is split closed/open by
    its decay, below).
    - **The analysis is pure** (`sdrumaudio.h`): mono samples and a rate in;
      spectral centroid, the shares below 150 Hz (`low`), below 400 Hz
      (`body`) and above 5 kHz (`high`), spectral flatness, the decay to
      -30 dB (extrapolated from the slope when the file stops first) and the
      body's pitch out; then one rule per family: METAL (high share, no body;
      closed hat / open hat / cymbal by decay), DRUM (a tonal body; kick
      below 76 Hz, tom above), SNARE (a body under noise). A sound that does
      not decay (8 s or more to -30 dB) is no hit. The cymbal family is placed
      as a crash (49).
    - **The scan analyses** every decoded file no longer than `maxSeconds`
      (main thread, the same `twSampleSource` decode stage 1 already did;
      the channels averaged). **The planner uses it** only for a name whose
      confidence is below `Options::audioBelow` (0.5; every name that
      classifies scores at least 0.525, so: unclassified or ambiguous), and
      for an ambiguous name only when the sound's role is one of the name's
      own candidates. Not-one-shot is decided before, and stays.
    - A file placed by its sound is its OWN group (no variants are read from
      a name that said nothing); toms placed by sound keep the role `tom` and
      are packed with the kit's other toms on 41 43 45 47 48 by their
      measured pitch, lowest first (invariant 36's keys, QBX-381; until then
      they were spread over 41 43 45 47 48 50 and renamed by rung).
    - **The report** APPENDS `|by-audio|features=…` (and
      `|name-ambiguous=a/b`) to such a line and `|by-audio=N` to the summary;
      no stage-1 field moves. `audio="0"` on the verb turns the fallback off.
    - **The accuracy** is MEASURED, not claimed: `drumaudio_test` prints the
      confusion matrix of a held-out set of synthesised hits (`drumsynth.h`,
      six families, every parameter varied); the PR states the number.
    - **A NAME THAT SAYS ONLY HAT IS SPLIT BY ITS DECAY** (QBX-366, the
      author's decision of 2026-12-05). A name that classifies as a hi-hat
      but says neither open, closed nor pedal (`Hat 01`, `HH 2`, a numbered
      file in a `Hats` folder: `Classification::hatOnly`) is a hat BY NAME,
      and its decay decides: closed (42) below `kClosedHatMaxDecay` (0.25 s,
      the METAL rule's own boundary, shared), open (46) from there up,
      however long (`hatByDecay`; the name said hat, so a long one is no
      cymbal). It is the decay alone, not the family: a hat name whose
      spectrum the METAL rule would not call metal is still split. A name
      that says open, closed or pedal (or an abbreviation that does: `ch`,
      `oh`, `phh`) keeps its own word. The split keeps the name's role
      family, so it is not a by-audio placement: the line keeps `by=` and
      APPENDS `|split-by-sound|features=…`, the summary `|split-by-sound=N`
      (after `by-audio`). Grouping is by the split role, so two generic hats
      of one round-robin set (`Hat rr1`, `Hat rr2`) that both sound closed
      stay one group; `Hat 01` and `Hat 02` are two sounds since QBX-381
      (invariant 36), the second near 42. Not analysed, or
      `audio="0"`: the name alone (closed). Ride vs crash stays unsplit, and
      cymbals found by sound stay on 49 (the author's decision).

### QBX-359: a layer that plays a VAULT item (plan 59 V2)

38. **`src="vault:sha256:<hex>"` IS A FILE LAYER WHOSE FILE IS FOUND BY
    HASH** (plan 59 §3.6, §3.7; shell inv. 82).
    - **The core is not changed and never resolves it**: `src` is text to the
      core (DESIGN §6, `nd_program.h`: "the core never reads it"), and the
      vault src round-trips unchanged through a plain program AND a library's
      overlay snapshot (`set-layer … src.was`), measured by
      `vault_ref_roundtrip` (`assert-sampler-program equalsCaptured` across a
      save and a load).
    - **Resolved when the layer's job starts** (`layerPath_`), through
      `svaultref::resolve` (the shell's index), by the hash ONLY; the job
      decodes a LOCAL path (plan 59 inv. 4). The name and hint kept for the
      item are handed along for the report, never used to find it.
    - **The reference's other fields** (size, name, hint, vault) are qbx's,
      not the program's: one `<vaultref …/>` child of `<SSamplerProgram>` per
      hash the program (or the library's base or overlay) names, sorted by
      hash, after `<program>`/`<library>` and before the asset `<SLink>`s. A
      program that names none writes none, so every earlier file is
      byte-unchanged. Read back verbatim; the hint is updated where the item
      was found.
    - **Missing** (no vault, not in the index, or a size match with other
      bytes): the layer plays NOTHING (never the buffer of the src it had
      before), its src stays in the program verbatim, and it is announced
      once per layer and hash (`NassauDigital: layer <id>: vault item NOT
      FOUND, the layer plays nothing and keeps its src: <name> (hint: …,
      sha256:…) -- <why>`) and listed in `SProject::missingVaultRefs()`.
      `vaultMissing( layerId )` says why. It resolves again at the next
      reconcile (a bind, an edit) or load, and LIVE when "Find missing"
      finds it (QBX-368, shell inv. 85): `relinkVaultItem( hash, path )`
      resolves it again through the vault, else at the found file (kept for
      this document only, never saved), and the layer decodes; its src stays
      `vault:<hash>`.
    - **A `file:` layer whose file is not there** (QBX-368) is announced once
      per layer and src (`NassauDigital: layer <id>: sample file NOT FOUND,
      the layer plays nothing and keeps its src: file:… -- looked for …`) and
      listed in `SProject::missingFiles()` with `where` = "sampler layer", so
      the load's one dialog names it. Its job still runs and fails as before.
    - **Writing one**: `place-vault-item … slotIndex= layer=` (shell) submits
      `set-layer src="vault:<hash>"` for an item that resolves now; the sampler
      verbs refuse a `vault:` src that is not `vault:sha256:<64 lowercase
      hex>`, but take any well-formed one (an undo must be able to put back a
      src whose item is gone).
    - **Not gated**: the sampler editor's display of a vault layer (it shows
      the src text); a library BASE whose own file names a `vault:` src (the
      core carries it as text either way; only the overlay path is measured).

### QBX-360: the media a program references (plan 59 V3)

39. **A LAYER THAT PLAYS A FILE IS A MEDIA REFERENCE OF THE PROJECT** (plan 59
    §3.8, inv. 7; shell inv. 83). Before V3 a layer's `file:` source was
    outside the self-contained check and outside collect.
    - **`fileSources()`** lists every layer that PLAYS (the applied program
      of a library instance: a hidden base layer or an orphaned overlay verb
      plays nothing) whose src is `file:` or `vault:`, resolved as the job
      would (a `vault:` src through svaultref, by hash), reporting nothing.
    - **The self-contained check**: this slice registers an
      `SProject::ExternalSourceProvider` that adds to
      `externalMediaPaths()` every `vault:` source (as `vault:<hash>`) and
      every `file:` source outside the project folder (absolute; one that does
      not resolve is outside by definition, as a missing extern file is).
    - **`withSources( srcs, … )`** is the program with its sources replaced,
      computed ON A COPY and changing nothing: on a program of its own a
      set-layer per layer; on a LIBRARY instance a recorded overlay set-layer
      (`src` with its `src.was`), never a write into the base -- invariant 35
      holds for the shell's passes as for every verb. `make-self-contained`
      and `bundle-media-into-vault` apply the result with
      `restoreProgramState()`, and their undo restores the state before, byte
      for byte; `serialize()` writes it instead of the live program while an
      export's `SProject::MediaRewrite` is set, so an export changes nothing.
    - **The Unused files scan** (QBX-374, shell inv. 90): this slice also
      registers a `sunusedfiles::ReferenceProvider` that reports the local
      file (`fileSources()`' `path`) of every layer that plays on a program
      whose LANE a root places (`ssampler::programsOnLane()`, through the
      shell's lane-programs hook), so a kit's copies in `media/` are listed
      only while nothing plays them. Never every program alive: one on a
      track an undo removed is pinned by the inverse and references nothing.
      The RECORDING scan asks the same provider (QBX-375,
      `sunusedfiles::providedFiles()`), so a recording made in the sampler
      is never offered to `cleanup-takes files="1"` while a layer plays it,
      even after its asset was removed.
    - **A `<vaultref>` stays while the text names its hash**: an overlay
      verb's `src.was` or a library base that names a `vault:` item keeps its
      reference element after a pass that replaced what PLAYS. That is
      history, not a reference: the check reads what plays.
    - **Not gated**: an unreadable program (kept verbatim) is skipped by every
      pass and written as it is.

### QBX-351: the drum kit's UI entry points (stage 3)

40. **"BUILD DRUM KIT FROM FOLDER…" IS ONE FLOW WITH TWO ENTRY POINTS, AND
    THE REPORT IS THE PROGRAM'S** (QBX-351 stage 3; the flow is the shell's,
    `shell/sdrumkitui.h`, the report dialog `shell/sdrumkitreportdialog.h`).
    - **The entry points**: the sampler editor's top-bar button (samplerui,
      `SSamplerEditor::buildDrumKitFromFolder`: a folder chooser, then THIS
      instance) and the media browser's row menu on a LOCAL FOLDER row (a
      provider on the dock's row-menu seam, QBX-370; one item per target:
      "… on “<track>”", the selected track's NassauDigital instance, greyed
      with the reason when the selected track of the active root has none or
      none is selected, and "… on a new track"). Both call
      `sdrumkitui::buildOnInstance` / `buildOnNewTrack`, so they cannot ask
      different questions or show different reports. The browser offers the
      item only where the row's path is THIS file system's (the source names
      no payload of its own and needs no fetch: mimeForItem's `file:` rule),
      so a vault or WebDAV folder gets none: the mapper takes a LOCAL path
      (proposal 38). The chooser's and the browser's path is made absolute
      before it reaches the verb. *Amended by QBX-388 (invariant 47)*: a VAULT
      folder row gets the items too (`sdrumkitui::kitFolderOf` resolves its
      `vaultitem:` payload against the open vault, so the verb still takes a
      local, absolute path and maps the vault's files as `vault:` references,
      invariant 41); a WebDAV folder and the vault's trash still get none. A
      third entry point exists since QBX-388: a FOLDER dropped on the editor
      (invariant 47).
    - **The question**: the mapping REPLACES the program (invariant 36), so
      an instance whose program PLAYS a zone (`model().zoneCount()`, what
      plays: on a library instance the base with the overlay) is asked first
      (`replaceQuestion`), naming the track, the zone count and the folder;
      NO submits nothing (no undo step, the status says the program was
      kept). A program that plays no zone, and a new track, are not asked.
    - **One submit, one undo step**: on an instance, `map-drum-folder`; on a
      new track ONE `SCompositeAction` of `add-track` (the end of the active
      root), `set-track-name` (the folder's name), `insert-plugin`
      (NassauDigital, from the registry's descriptor, slot 0) and
      `map-drum-folder`, so one undo takes the kit AND the track back, and a
      mapping the verb refuses rolls the new track back with it.
    - **A refusal is told in words**: a refused action reaches its submitter
      only as a count, so the verb keeps its last refusal
      (`SMapDrumFolderAction::lastRefusal()`, cleared by the UI before its
      submit): "it is not a folder", "nothing in it is a one-shot the sampler
      can play (…)", else the logged reason. The flow shows it (a warning box
      outside a test run; the editor's status line).
    - **The report** is the program's `drumMapReport()` (the seam
      `assert-drum-map` reads), put in words by `SDrumKitReportDialog::rowsOf`
      (key and note, sound, file, layer/velocity/round robin/choke) under a
      headline (`summaryOf`: sounds, keys, what needs a look, what was
      skipped). The rows a user must look at are MARKED (bold, with a remark):
      `unclassified`, `ambiguous`, `by-audio`, `split-by-sound`, `overflow`,
      `not-one-shot`, `no-free-key` (the first that applies, the unmapped
      ones first). One report at a time, not modal, never shown under
      `--test-case`; `describe()` reads the TABLE's items back.
    - **UI text is generic** (the legal rule of 2026-12-03): "drum kit from
      folder", the program and the new track named after the user's folder.
    - **Headless**: the two modal answers are QUEUED (`drum-kit-queue`); a
      `--test-case` run with nothing queued cancels the chooser and answers
      the question NO, and says so in the log, so no modal can hang a case.
      In the browser the seam's `answer` (`scriptedAnswer()`) is the
      question's answer.
      `lastQuestion()` keeps the question PUT, so a gate tells "asked and
      refused" from "never asked".
    - **The scan still runs on the main thread** (invariant 36's limit): the
      flow shows a wait cursor; a worker is not built.

### QBX-371: a drum kit's samples come INTO the project

41. **A KIT FROM A FOLDER NEVER LEAVES A LAYER POINTING OUTSIDE THE PROJECT
    BY PATH** (the author's decision of 2026-12-05; plan 59's rule that path
    references are never newly written). `map-drum-folder` decides, per
    planned file, where its sample comes from, the first that applies:
    - **inside the project's folder** (the project file's directory or below
      it, symbolic links resolved): USED IN PLACE, `file:` + its spelling
      relative to the project file (`SFilePathRef::toStored`), so a project
      folder that moves keeps its kit;
    - **a vault item** (`svaultref::itemAt()`, invariant 36's V4 rule):
      `vault:<hash>`;
    - **anywhere else**: COPIED into `<project>/media/<folder name>/`, the
      file's subfolders below the kit kept (each name sanitised), by the
      media browser's copy rules (`smediadrop::materialiseIntoDir`, plan 38
      §B.6): "name (2).ext" on a clash, NEVER an overwrite, and a file whose
      bytes are already there REUSED, so mapping one folder twice copies
      nothing the second time. The layer names the copy, project-relative.
    - **An untitled project** has no folder to copy into: a folder that needs
      a copy is REFUSED with the reason ("the project has never been saved:
      save it first, …", the UI's words through `lastRefusal()`), as
      `make-self-contained` refuses; nothing is created. The UI does not
      offer to save: the user saves and builds again. A vault folder, which
      needs no copy, maps in an untitled project as before.
    - **The order is decided before anything is written**: the scan, the
      plan, the untitled refusal and (on a program of its own) the core's
      validation on a scratch copy all come first, so a refused plan copies
      nothing. A refusal AFTER the copies (a copy that fails, a slot that
      hosts no NassauDigital, an overlay edit the core refuses) leaves the
      copies made.
    - **Undo** puts the previous program back and LEAVES the copies, as
      `make-self-contained`'s undo does (QBX-360); the redo puts the mapped
      state back on them, without copying again. What an undo leaves is
      listed in Unused files (QBX-374, shell inv. 90).
    - **The report says where they went**: its LAST line is
      `samples|copied=N|reused=R|vault=V|in-place=P|into=<media/<folder>, or ->`
      (appended after the per-file lines, so no stage-1/2 line moved), the log
      `<n> sample(s) copied into "media/<folder>", <r> already there`, and the
      report dialog a sentence under its headline
      (`SDrumKitReportDialog::samplesOf`, `describe()`'s appended
      `|samples=`).
    - **Gates**: `sampler_drum_map_copy` (untitled refused in the log and in
      the editor's words; copies under `media/My Kit/`, byte-identical,
      `externalMediaPaths()` empty, the saved file naming no outside path;
      undo keeps the copies; a second mapping reuses them, the media tree
      byte-identical; the same kit inside the project used in place, nothing
      copied, its render byte-identical to the copied kit's and not silent);
      `vault_zip_import` (`vault=3`); every other drum-map case now saves its
      project beside its kit and so maps IN PLACE (`in-place=15` in
      `sampler_drum_map`).
    - **Not gated**: a copy that fails (a full or read-only volume); symbolic
      links inside the project (resolved by `canonicalFilePath`, measured
      nowhere); a project inside the vault (in place wins, so a kit there is
      used in place, never a vault reference).

### QBX-351: a drum kit from a ZIP (stage 4)

42. **A ZIP GOES WHERE THE USER IMPORTS IT TO, AND THE KIT IS MAPPED FROM
    WHAT IT BROUGHT** (the author's decision of 2026-12-05: miniz, shared
    with vault V4; the destination follows where the user imports to).
    - **Into the project** (the verb): `map-drum-folder path="….zip"` resolves
      the archive as a file, refuses an untitled project ("save the project
      first", nothing extracted), and extracts it with the ONE decompressor
      (`smediaarchive::extractZip`, media CONTRACT) into
      `<project>/media/<archive name>/` (the name sanitised, never hidden):
      plan 38's copy rules, so the same archive again REUSES every file and
      writes no "(2)". The folder's ONE spelling is
      `smediadrop::archiveFolderInProject` (QBX-373), shared with
      `import-into-project`, the zip dropped on the asset store (shell inv.
      89): a kit built from a zip already dropped there reuses its files. The kit is then planned from the files THIS extraction
      wrote (`written`), never from whatever else the folder holds, and they
      are inside the project, so invariant 41 maps them in place.
    - **Into the vault** (the UI only: the vault is the shell's): the archive
      becomes a NEW vault folder through `import-into-vault` (not undoable:
      the vault keeps it, as every import), then `map-drum-folder` over that
      folder writes `vault:<hash>` layers (invariant 41's vault rule).
    - **The choice** is asked only when a vault is open, as Import Bundle asks
      ("Into my vault" / "Keep with the project" / Cancel; shell
      `sdrumkitui`); without a vault it is the project. A `--test-case` run
      takes the queued answer (`drum-kit-queue destination=`) and with none
      CANCELS. The replace question comes first, the destination second, so a
      NO imports nothing.
    - **The entry points**: the sampler editor's "Build drum kit from folder…"
      asks first "From a folder…" / "From a zip archive…" (no file dialog
      picks either) -- and since QBX-388 "From the vault…" (invariant 47);
      the media browser offers "Build drum kit from zip on …" on a LOCAL zip
      file row (mediabrowser item 13).
    - **The report**: each entry the decompressor refused (Deflate64,
      encrypted, a symbolic link, a path leaving the folder, a damaged entry)
      is a line `key=-|role=-|file=<entry>|not-extracted=<why>` (the dialog
      marks it), then `archive|files=|refused=|skipped=|reused=|into=` (before
      invariant 41's `samples` line); the summary's `skipped` adds the
      archive's skipped entries (hidden files, `__MACOSX/`). The dialog's
      sentence says what the archive brought into the project and how many
      entries it could not. Into the vault, the entries `import-into-vault`
      refused are added to the DIALOG's rows the same way (the shell's; the
      program's report holds only what the verb saw, the vault folder).
    - **What stays**: the extracted files stay on undo and after a refusal
      that comes after the extraction (nothing to map, a slot without
      NassauDigital), as copies do (invariant 41), and Unused files lists
      each one nothing plays (QBX-374, shell inv. 90;
      `unused_files_drum_zip`).
    - **A single top folder is KEPT** ("My Kit.zip" holding "My Kit/…" lands
      as `media/My Kit/My Kit/…`, V4's behaviour for the vault too), pinned by
      `sampler_drum_map_zip`; whether to strip it is the author's open
      question.
    - **Gates**: `sampler_drum_map_zip` (untitled refused; extracted into
      `media/My Kit/`, refusals as report lines, the archive line, in place,
      `externalMediaPaths()` empty, the kit plays; undo keeps the files; the
      same zip again reuses them; a top folder kept; a file that is no zip
      refused; the editor with no vault not asked; with a vault: cancel,
      "vault" (vault references), "project"; the browser's zip row builds a
      new track).
    - **Not gated**: the GUI's folder-or-zip menu and file dialogs (the seam
      bypasses them); the destination message box itself (its answers are
      queued); a zip row under the default audio filter (it is hidden there).

### QBX-376: a zip dropped in the sampler editor

43. **A ZIP DROPPED ANYWHERE IN THE SAMPLER EDITOR BUILDS A DRUM KIT ON THAT
    INSTANCE, THROUGH THE ONE FLOW** (the author's decision of 2026-12-06).
    - **What counts as a zip drop**: `sarchivedrop::zipsOf()` (shell inv. 89,
      the asset store's own reading): an OS drop's local `.zip` file URLs and
      the product's own `file:` payload of a zip (a zip row of the media
      browser), so a zip from outside and one picked in the browser are one
      thing.
    - **Anywhere**: each of the four views (Key, Pad, Map, Zone) and the
      editor's own body take it at ANY point, without the view's hit test, so
      a pad with no key, a Map point outside every zone and the space beside
      the views take it too. The key, pad or zone it lands on is IGNORED.
      Qt delivers a drag's moves and its drop to the widget that ACCEPTED its
      enter (measured), so: a zip from OUTSIDE is the body's
      (`SSamplerEditor`, which accepts drops) -- a view ignores its enter, Qt
      hands that up -- wherever it is over; a zip ROW of the media browser is
      a resource, so the view under it accepts the enter and then takes its
      moves anywhere (`dragMoveEvent`) and routes its drop to the kit before
      anything else (`dropEvent`).
    - **The one flow**: `SSamplerEditor::buildDrumKitFrom(zip)` is what the
      top bar's "Build drum kit from folder…" runs after its chooser:
      `sdrumkitui::buildOnInstance` on THIS instance (invariant 40), so the
      replace question comes first on a program that plays a zone (NO keeps
      it, no step), then the destination question when a vault is open
      (invariant 42), then ONE `map-drum-folder path="….zip"` (extracted into
      `<project>/media/<archive name>/`, `smediadrop::archiveFolderInProject`;
      refused on an untitled project, nothing extracted), then the report.
      One undo restores the program. No second extractor and no second kit
      flow exist.
    - **Never a layer naming the zip**: a zip never reaches
      `SSamplerEditor::dropOn` (samplerui item 14), so QBX-373's measured
      one-key zone whose layer named the zip is gone.
    - **One zip per drop**: a drop carrying two or more zips is REFUSED,
      nothing asked, with the reason on the status line ("Drop one zip: a
      drum kit is built from one archive, …"); the drop is not accepted.
      Other NON-AUDIO files beside the one zip are left alone (the kit is the
      zip's); a zip WITH AUDIO files is refused (invariant 44, QBX-378).
    - **Decided since** (QBX-378, invariant 44): the editor takes dropped
      outside AUDIO files too. A `vaultitem:` row is still refused as before.
    - **Gate**: `zip_drops` (untitled refused; on a key with an empty program
      nothing asked, the files byte for byte, no layer names the zip, undo;
      on a pad with no key NO keeps the program; on the Map view YES replaces
      it, undo restores it; a browser zip row on the Zone view and on a key;
      the editor's body; a zip and a wav; two zips refused; a wav alone not
      taken).
    - **Not gated**: a drag from a real file manager (the seam sends the same
      three events with `QMimeData::setUrls`); the XML pane, a text edit that
      takes a dropped zip as text, as before.

### QBX-378: audio dropped from outside in the sampler editor

44. **AN AUDIO FILE DROPPED FROM OUTSIDE GOES WHERE IT LANDS, COPIED INTO THE
    PROJECT; A DROP'S NEW ZONE SPANS THE FREE KEYS OF ITS OCTAVE** (the
    author's decisions of 2026-12-06).
    - **What counts**: an OS drop's local files with an audio suffix
      (`smedia::kAudio`; `SSamplerEditor::outsideAudioOf`), never a product
      resource drag's payload. With a zip in the same drop it is not an audio
      drop: the zip path refuses the pair (below).
    - **Where it lands** (samplerui items 14 and 19): the view's own hit test,
      then the editor's ONE drop rule, as a media-browser row: on a PAD the
      pad's key (the pad-recording rule: the one covering zone's layer 1;
      no covering zone, a new zone; two or more, refused with the zones
      named); on a KEY or empty Map grid the key, by the same rule; on a ZONE
      (a Map rectangle, the Zone view) that zone's layer 1 (`set-layer src`),
      a layerless zone gets one (`add-layer`). One undo step each.
    - **THE NEW-ZONE RANGE**, for outside files and browser rows alike
      (`SSamplerEditor::dropZoneRange`): a drop on a key no zone covers makes
      `add-zone keyLo..keyHi rootKey=<the key>` over the run of FREE keys
      around that key inside its octave (C..B, MIDI octave = key / 12; the top
      octave ends at 127), stopping before any key another zone covers (at any
      velocity), so it may be one key and is never wider than the octave.
      Velocity is `add-zone`'s default, 1..127. This replaced the one-key
      zone. On a library instance the program read is the effective one, so a
      base zone stops the run as an overlay zone does.
    - **The copy** (plan 38's rules, "a file dropped from disk is copied into
      the project"): `smediadrop::materialiseIntoDir` into
      `<project>/media/` -- "name (2).ext" on a clash, never an overwrite,
      the same bytes reused -- AFTER the target is resolved, so a refused
      drop (a key two zones cover, a pad with no key) copies nothing; the
      layer's src is `file:` + the copy relative to the project file
      (`SFilePathRef::toStored`). Undo leaves the copy (plan 38, as invariant
      41's); Unused files lists it (shell inv. 90). A copy that fails refuses
      the drop with the reason.
    - **An untitled project**: plan 38's fallback (`materialiseIntoProject`
      references the source when there is no project folder), so the layer
      names the file where it lies, absolute, and the status line says it was
      not copied and to save and drop again. Not refused (unlike invariant
      41's kit, which needs a folder to copy a whole kit into).
    - **One audio file per drop**: several are REFUSED with the files named
      ("Drop one audio file: one drop lands on one key, pad or zone, …"),
      nothing changed (QBX-378's choice: taking the first would drop the rest
      silently). A ZIP WITH AUDIO FILES is refused by the zip path with all
      their names ("A zip and audio files in one drop (…)"), nothing asked
      (invariant 43). A drop with no audio file and no zip is not taken.
    - **The arranger is unchanged**: an outside audio file dropped on a lane
      becomes a clip (`SAddSampleAction` over the file as it lies), asserted
      in `sampler_audio_drops`. *(QBX-380: the arranger now brings it into
      the project first, shell inv. 92; the clip is still asserted there.)*
    - **Gate**: `sampler_audio_drops` (every branch above, with undo/redo and
      the copy byte for byte); `sampler_q7_drop` and `sampler_library_drop`
      (the range for browser rows, on a program of its own and on a library
      instance, where base zone 6 stops the run); `zip_drops` (a zip and a
      wav refused).
    - **Not gated**: a drag from a real file manager and the cursor over a
      view (the seam sends the same three events with
      `QMimeData::setUrls`); a copy that fails; a file already inside the
      project folder dropped from outside is copied into `media/` too (no
      in-place rule here, unlike invariant 41). *(Superseded by invariant
      46: such a file is used in place.)*

45. **A ZONE EDGE DRAG IS ONE `set-zone`; THE INVERSION RULE IS THE EDITOR'S,
    THE ROOT IS FREE** (the author's decision of 2026-12-06; QBX-379,
    absorbing QBX-280; samplerui item 20).
    - **One verb, one step**: the Key view's low/high edge and root-key
      marker and the Map view's key and velocity edges each submit ONE
      `<set-zone zone="<id>" keyLo|keyHi|rootKey|velLo|velHi="=<v>"/>` on
      release, absolute and without a gesture token, so it is one undo step
      by QBX-206's default. Nothing is submitted while the pointer moves.
    - **On a library instance** it is the verb's overlay path (invariant
      35): one overlay `set-zone` with `<attr>.was`, the base untouched; no
      editor code knows the instance is a library.
    - **The verb does not refuse an inverted range** (the core does not
      either: `keyLo > keyHi` is a zone that covers no key). The refusal of
      an inverting drag is the EDITOR's (`ssampleredges::refusal`), made
      before anything is submitted; an XML-pane or script `set-zone` that
      inverts a range is applied as written.
    - **`rootKey` is tied to no range** (nassau-digital `nd_program.cpp`'s
      table: an Int 0..127): a root outside `keyLo..keyHi` is legal and plays
      every key transposed from it, so neither the drag nor the verb refuses
      it, and an edge drag never moves the root.
    - **Overlap is allowed** (the author): an edge may be dragged over a
      neighbour; zones covering the same key play together, as for any
      overlap New zone makes (samplerui item 17).
    - **Velocities stay 1..127** in a drag: an editor never writes a velocity
      0 (the notebook-wide velocity rule); a script may still write
      `velLo="0"`, which the core's table allows.
    - **Gate**: `sampler_zone_edge_drag`.

### QBX-380: every file dropped in the sampler editor comes into the project

46. **A `file:` SOURCE DROPPED IN THE SAMPLER EDITOR COMES INTO THE PROJECT,
    WHATEVER CARRIED IT** (the author's rules: "a file dropped from disk is
    copied into the project"; a path outside the project is never newly
    written). Invariant 44 copied an OS drop's file only; a media-browser
    `file:` row (the local source's payload, `drop-resource`'s) kept its path
    as written. Now `SSamplerEditor::dropOn` brings EVERY `file:` source in,
    after the target is resolved (a refused drop copies nothing), by the one
    rule shell CONTRACT inv. 92 states (`smediadrop::bringIntoProject`), the
    first that applies:
    - **untitled** project: the layer names the file WHERE IT LIES, absolute
      (no longer the spelling the payload carried), and the status line says
      it was not copied and to save and drop again; not refused;
    - **inside the project's folder** (symbolic links resolved, invariant
      41's reading): USED IN PLACE, src `file:` + its path relative to the
      project file, nothing copied, the status line "“<name>” is in the
      project folder already: the layer uses it in place as <path>.";
    - **anywhere else**: COPIED into `<project>/media/` by
      `smediadrop::materialiseIntoDir` (invariant 44's copy rules), src
      `file:media/<name>`; a copy that fails refuses the drop with the reason.
    - **Undo** removes the zone or puts the layer back and LEAVES the copy;
      Unused files (shell inv. 90) and the project's file list (inv. 91) list
      it, the redo takes it off both.
    - An `asset:` source is linked as before; `media:` is still refused.
    - **Gates**: `sampler_drops_copy` (a browser row and an OS drop: untitled,
      copied, the reference project-relative, nothing outside, undo listed,
      redo used, in place); `sampler_audio_drops` (invariant 44's, unchanged);
      `sampler_q7_drop`, `sampler_library_drop`, `sampler_q9_empty_layer_gap`
      (untitled browser rows: the src is now the file's absolute path).
    - **Not gated**: a drag out of the real browser panel (the seam sends the
      row's payload in the same three events); a copy that fails.

### QBX-388: a drum kit from a dropped folder, and from the vault

47. **A FOLDER DROPPED ANYWHERE IN THE SAMPLER EDITOR BUILDS A DRUM KIT ON
    THAT INSTANCE, FROM EVERY SOURCE A FOLDER COMES FROM; THE CHOOSER OFFERS
    THE VAULT** (the author's request of 2026-12-06: the vault's drum folder
    dragged "just as any other folder", and "import from vault" as a third
    option beside a folder and a zip).
    - **What counts as a folder drop**: `sarchivedrop::foldersOf()` (shell):
      an OS drop's local DIRECTORY URLs; a media-browser folder row's own
      drag (`SMediaBrowserPanel::folderMime()`, mediabrowser item 15) -- a
      local row's `file:<path>`, a VAULT row's `vaultitem:<folder>` resolved
      by `sdrumkitui::vaultFolder` (inside the open vault, not the vault
      itself, not hidden: its trash, `.vault`, `.prefs`). Measured on main
      (36c2a2c4): a folder row was not draggable at all and a folder from
      outside was ignored by the editor.
    - **Anywhere, the key ignored**, as a zip (invariant 43): every view and
      the editor's body take it without a hit test; it never reaches
      `SSamplerEditor::dropOn`.
    - **The one flow**: `buildDrumKitFrom(<absolute folder>)` =
      `sdrumkitui::buildOnInstance` (invariant 40): the replace question on a
      program that plays a zone (NO: nothing submitted), ONE `map-drum-folder`
      (one undo step), the report. Where the samples come from is invariant
      41's rule per file: a local folder outside the project is COPIED into
      `<project>/media/<folder>/` (an untitled project refuses it); a vault
      folder is mapped as `vault:<hash>` references, never a `file:` path
      into the vault, and needs no saved project.
    - **One kit source per drop**: two or more folders, or a folder with any
      FILE beside it (audio, a zip, anything else), are REFUSED with the names
      on the status line, nothing asked, the drop not accepted. (A zip keeps
      invariant 43's rule: other non-audio files beside it are left alone.)
    - **"From the vault…"** (`sdrumkitui::chooserEntries()`, the chooser's
      third entry): with no vault set up it asks for the vault's location
      first (`SVaultDialog::request`, the first-use rule; a `--test-case` run
      declines and the flow says "no vault is set up"); then a folder dialog
      rooted at the vault (where the last vault pick was); a pick that
      `vaultFolder()` refuses (outside the vault, the vault itself, a hidden
      folder, not a folder) is told with the reason and the dialog asked
      again. The pick goes to the same `buildOnInstance`. The entry is GREYED,
      its reason in the label, only where no vault can be opened: the vault
      turned off for the run (`SMARAGD_VAULT_DIR=off`) or named by the
      environment and unavailable. Headless, `drum-kit-queue vaultFolder=`
      answers the dialog (relative to the vault's root, or absolute) and the
      entry's checks still run.
    - **A folder row is no clip**: the arranger, the asset store and the
      browser tree do not accept the folder MIME type (only a target that
      asks for folders does), so a folder dragged anywhere else is refused at
      the enter and creates nothing.
    - **Gate**: `sampler_drum_kit_folders` (its vault lies OUTSIDE the
      project folder, so the kit is `vault:` references);
      `media_browser_drum_kit` (a vault folder row's menu item, flipped from
      "absent" by QBX-388; that case's vault lies INSIDE its project folder,
      so invariant 41's in-place rule wins there, measured).
    - **Not gated**: a drag from a real file manager (the seam sends the same
      three events with `QMimeData::setUrls`); the chooser's menu and the
      vault folder dialog (the seam answers after them); the greyed entry
      under `SMARAGD_VAULT_DIR=off` (read at startup; no cross-process case).

### QBX-393: exchanging the sounds on two keys

48. **A PAD DRAGGED ONTO A PAD, OR A KEY ONTO A KEY, EXCHANGES THE SOUNDS; ONTO
    AN EMPTY KEY IT MOVES THE SOUND** (the author's decision of 2026-12-07).
    The verb is `exchange-zone-keys fromKey toKey` (`ssamplerexchange.h`);
    the editor's Pad and Key views submit it (samplerui item 22).
    - **A sound is the zones covering a key** (the core's `zonesCoveringKey`,
      at any velocity), so stacked velocity zones move together, keeping
      their layout. Only `keyLo`, `keyHi` and `rootKey` change; the zones
      keep their ids, layers and every other value, so the pads (which name
      KEYS), the keyboard and incoming notes all follow. No pad is
      re-pointed: `set-pad-key` stays the pad-only edit, and a pad past the
      defaults or with a `<Pads>` row acts through its key like any other.
    - **The rule is ONE function**, `ssamplerexchange::plan(model, from, to)`,
      which the verb applies and the drag previews (live refusal on the
      status line), so the two never disagree. With A the zones on `from`
      and B those on `to`: B empty, or B the same set as A (a sound dragged
      by one of its own keys), is a MOVE of A by `to - from`; A and B
      disjoint is an EXCHANGE of their key SPANS (lowest keyLo .. highest
      keyHi): A moves by `spanB.lo - spanA.lo`, B by the opposite, only when
      the spans hold the same number of keys (one-key drum zones always do;
      two 12-key melodic zones swap ranges).
    - **`rootKey` moves with its range, by the same offset, always** -- a
      root outside the range too. So every key of the sound keeps its
      distance to the root and the sound plays on its new keys exactly as on
      its old ones: the pitch (the core's `key - rootKey` when `keyTrack` is
      on and the zone is not in tempo mode) and the filter key tracking
      (`filterKeyTrack * (key - rootKey)`) alike. A stretched (tempo-mode)
      zone or one with `keyTrack` off has no key pitch to keep; its root
      moves anyway, which keeps its filter key tracking unchanged.
    - **Refused, nothing changed**: a key outside 0..127; `from == to`; no
      zone on `from` (no sound to move); A and B sharing some zones but not
      all (which sound moves is ambiguous); an exchange of spans of
      different widths; a moved `keyLo`, `keyHi` or `rootKey` outside
      0..127; a moved zone overlapping, at any velocity, a zone that does
      not move (the drop rule's reading of "a key a zone covers").
    - **One undo step, exact.** A program of its own: one core `set-zone`
      per moved zone on `edit()`'s copy, the inverse `restore-sampler-values`
      with every replaced value (invariant 5's table). A LIBRARY instance
      (invariant 35): one overlay `set-zone` per moved zone with
      `keyLo.was`, `keyHi.was`, `rootKey.was`, the base untouched, the
      inverse `restore-sampler-state`. The redo re-applies the forward from
      the restored state, so it recomputes the same plan.
    - **The selection follows the sounds**: it holds zone ids, and no id
      changes; the verb does not touch it. The drag that submits it makes no
      selection step (samplerui item 22).
    - **Gates**: `sampler_exchange_sounds` (the Pad and Key views' drags,
      exchange, move, the multi-key swap, a move by a sound's own key, undo
      and redo, click vs drag, Escape, a live refusal, every verb refusal,
      the selection kept, a library instance's overlay with `.was` and its
      undo), `sampler_exchange_render` (rendered: after the Pad view's drag
      a note on each key plays the other sound; undo puts them back; two-sided
      bands), `sampler_exchange_drop_regression` (a file dropped on a pad or
      a key lands exactly as before; it passes on main).
    - **Not gated**: a real mouse (the seams send the real events to the
      view); the painted target outline and the closed-hand cursor (nothing
      paints in a gate); the root-out-of-range refusal for a root outside the
      range (gated only through a range leaving 0..127).

## Value syntax (the front end's, DESIGN §2.1)

On a numeric parameter a leading `+`/`-` is a RELATIVE edit; on an enum or a
bool the core refuses it. A negative ABSOLUTE value is written with a leading
`=` (`pan="=-0.5"`) — ASSUMPTION awaiting the author, since DESIGN makes every
signed value relative and names no absolute spelling. A text parameter
(`src`, `name`) is always literal. `add-zone` / `add-layer` values are always
absolute (there is nothing to be relative to).

## Persistence and binding, step by step

- **Save**: the slot writes an `<SLink>` per model child (its existing loop);
  the program, a QObject child of the project like every `SObject`, writes its
  own top-level element.
- **Asset links** (Q3): `<SSamplerProgram … assetLinks='<n>=<objectId>;…'
  nextLinkId='…'>` and one `<SLink objectId=…>` child per link a layer names,
  after `<program>`. Both attributes are written only when a layer names a
  link, so every Q1/Q2 file is byte-unchanged. The element kind is CONTAINER:
  a body the file lost costs its link (the layer then plays nothing,
  announced), never the program. The loader builds the asset body first (the
  `<SLink>` children order it); a track references its slots by attribute,
  not by `<SLink>`, so a program's links cannot close a loader cycle.
- **Load**: the loader builds `<SSamplerProgram>` first (it has no links), then
  the slot, whose `instantiateFromDomElement` now attaches its `<SLink>`
  children and hands each to `SPluginSlot`'s child-adopted hook. The shell's
  hook binds an `SSamplerProgram` under a NassauDigital slot: the initializer
  is set before the track declares its width, so the instance is born with
  the program. A child the file lost costs only its link: `SPluginSlot` is a
  CONTAINER element kind since Q1.

## Gates

- `qxa.sampler_q1_zone_id` (QBX-265) — an explicit zone id: accepted on an
  empty program (`nextId` past zone and layer), undo leaves `nextId`, the
  undone id is then refused as used-before, redo restores the same ids; a
  plain add after it gets `nextId`; refusals of a taken zone id, a taken
  LAYER id, a skipped-over id, a non-positive id and a layer `id`, each with
  the line only that refusal writes and the program unchanged; `id == nextId`
  and a jump. Sabotages that bite: no used-before check; no in-use check
  (the log assertions alone see it: the id then falls to the used-before
  refusal); `nextId` not moved past; a redo that adds afresh.

- `qxa.sampler_q1_verbs` — Q1.1 (each verb, one undo, the core's equality, a
  `differsFromCaptured` before every undo so the equality is not vacuous),
  Q1.q1 (ALL clamps per zone, undo restores each absolute value; relative edit
  on an enum and a bool refused), Q1.q2 (new id after an undone add), the
  refusals, the reinsert validation, and `installed="1"` before and after a
  2 -> 1 channel rebuild.
- `qxa.sampler_q1_persist` — Q1.2 first half: save, reload, structurally equal
  with no exception, a second save/reload a fixed point, bound after the
  reload, selection not saved, edit + undo after the reload.
- `qxa.sampler_q1_newer_program` — Q1.2 second half: a `version="2"` program
  with unknown attributes (in reverse alphabetical order) and elements at all
  three levels keeps them, in order, through a load, an edit, a save and a
  reload; a program this core refuses is kept verbatim; a lost program costs
  only its link.
- `action_roundtrip_test` — every verb and inverse, children included.
- `qxa.sampler_q2_generations` — Q2.1 (a swap's install advances the track's
  content epoch with no edit in between; the render after it is the new
  sample's single-generation golden byte for byte, and B's level from the
  onset), Q2.2 (each of two renders with a swap between them equals its own
  sample's single-generation golden), undo and redo as new generations, a
  2 -> 1 -> 2 rebuild born with the generation, a non-file `src` removing
  the buffer. A's golden IS `sampler_q0_note.wav`: the model's file layer
  renders Q0's test install byte for byte.
- `qxa.sampler_q2_barrier` — Q2.3 (a held job; the render waits, logs the
  line once, and equals the render made once the layer was ready), Q2.q3
  (a job held past a 300 ms bound refuses the render with the reason).
- `qxa.sampler_remove_plugin_undo` (QBX-254) — `remove-plugin` + undo, and
  remove + undo + redo + undo, bring the slot back with THE SAME program
  object: equal to the program before the removal, `installed="1"`, the layer
  still on generation 1 with one install (the same buffer, not decoded
  again), and a render byte-identical to the one before the removal. The
  mechanism is generic and lives in objects/track (its CONTRACT, model
  children): the inverse carries the slot's children pinned and re-adopts
  them, so the shell's child-adopted hook binds the program to the new slot
  before its instances are built. Sabotages that bite: no re-adopt; no pin
  (with `drain-pending-deletes` after each removal); a pin the first undo
  releases (bites the redo leg only); adopting after the link is parented
  (bites the render identity only: the instances are born without the
  sample buffers).
- Sabotages that bite (QBX-263): an install that does not reach the live
  instances; one that bypasses `applyToInstances` (no stale); a barrier that
  does not settle; a settle that does not install; a bound that does not
  refuse; the barrier line written when nothing was outstanding.

- `qxa.sampler_q3_asset_link` (QBX-266) — Q3.1: an edit inside the linked
  arrangement is a new generation, heard by the next render (rms 0.5 -> 0.25
  -> 0.5, two-sided bands), both by the debounce (`rendering="1"` right after
  the edit, `renders` up after a wait with no settle) and by an immediate
  render (the barrier starts the due bounce: its line, generation 3); Q3.2:
  three actions that miss the asset (a master lane, a note on the sampler's
  own clip, a clip trim in ANOTHER arrangement) leave `renders` and the
  generation unchanged, after the debounce and after a settle; Q3.4:
  `rename-asset` changes `asset=` and nothing else (no bounce), and after a
  save and a reload the link names the renamed asset, bounces it, and an edit
  of it after the reload is heard; and a bounce held by the render gate is
  SUPERSEDED by a second edit (cancelled, never installed: installs 2 -> 3
  with generation 4, the render hears the second edit).
- `qxa.sampler_q3_link_cycle` — Q3.3: refused for an asset over the master
  root and for one over an arrangement holding the sampler's track, each with
  its line, the src and the generation state unchanged; Q3.q1: refused through
  a second sampler (the message names the hop), accepted once that sampler
  lets go; positive controls (an unknown asset refused as unknown, a link that
  is no cycle accepted), the link's undo (buffer gone) and redo (same
  `link:1`, a new generation), and a literal `link:` refused.
- Sabotages that bite (QBX-266): see proposal 56 §11 Q3.
- `qxa.sampler_late_cycle_place_asset`, `…_move_clip`, `…_duplicate_clip`
  (duplicate-clip and link-clip), `…_reparent_track`, `…_dissolve`,
  `…_dissolve_replay` (QBX-267, invariant 22) — each verb refused for the
  cycle it would close after the link, with the line only that refusal
  writes and the tree unchanged; a positive control where the same edit
  closes nothing, with undo and redo; the refused edit accepted once the
  sampler lets go of the asset; `place-asset` also through a SECOND sampler
  (both hops named); `dissolve-arrangement` also for two moves that close a
  cycle only together, and for a plan that names the right folder only once
  the teardown and the earlier moves have run. Sabotages: proposal 56 §11
  "QBX-267".
- `qxa.sampler_routing_cycle_link`, `…_return`, `…_sidechain`, `…_send`,
  `…_late` (QBX-269, invariant 34) — set-layer refused through an aux edge, a
  key edge, a key from a send lane and a DISABLED tap into it (the hops
  named), and accepted for an asset over a track that only SENDS; the premise
  measured (a probe linking an asset over a return of the sampler's aux 1
  plays the kick, RMS 0.547); after the unroute the sampler links that asset
  and bounces exactly once. `set-return-source`, `set-plugin-sidechain` and
  `add-send` each refused for the sampler cycle and for a plain one through a
  placement, with a control (undo, redo) and the release; `reparent-track`
  and `place-asset` refused through a key edge; `…_d7_move` refuses a
  reparent-track that would build a D7 same-arrangement shape. Sabotages:
  proposal 56 §11 "QBX-269".
- `qxa.sampler_armed_routing_waits`, `qxa.sampler_armed_routing_race`
  (QBX-285, invariants 33 and 34) — a bounce over an asset whose return, keyed
  slot, or slot keyed from a send lane taps an ARMED source waits
  (`waiting="track armed" waitingFor=` the source) and keeps its previous
  generation; a re-ask after another arm leaves it waiting; an asset that only
  sends is not held; the disarm re-bounces; a bounce running when the source
  is armed is discarded. Sabotages: proposal 56 §11 "QBX-285".

- `qxa.sampler_q4_stretch` (QBX-268) — Q4.1: tests/sampler_q4_loop.wav (2
  beats at 120 BPM, a 1 kHz carrier under four hits, the first accented), zone
  tempo-loop by stretch, beats 2. At 120 BPM (factor 1, unstretched) the period
  is 1000.0000 ms (the measurement's positive control); `set-tempo 100` is a
  new generation (`timeScale="1.2"`), whose render measures a period of
  1200.0000 ms (± 1 ms; autocorrelation over 1150–1250 ms) and a carrier of
  999.772 / 1000.39 Hz (−0.39 / +0.67 cent; the band is ± 5 cent). Loop points
  in source frames ([12000, 48000), beats 1.5) are a new generation of the same
  factor, period 900.0000 ms: the core scales them. `tempo-oneshot` plays the
  stretched buffer once (1.2 s, then silence).
- `qxa.sampler_q4_generations` — Q4.2: from a cold sidecar store, with the
  analysis HELD, `set-tempo 100` is generation 3 on the fixed grid
  (`onsets="-1"`) and its render equals `goldens/sampler_q4_tempo.wav`; the
  released analysis (4 onsets) is generation 4 and its render equals
  `goldens/sampler_q4_onsets.wav` and differs from the fixed grid's; both
  goldens are an earlier run's renders, so each run compares across processes.
  Q4.q1: the stretch job held 1500 ms makes the render issued straight after
  `set-tempo` log the barrier's line once. Also: the analysis stored the
  sidecar (4 records); 80 BPM and its undo are generations 5 and 6 with the
  onsets at once, and the undo's render equals generation 4's bytes; back at
  120 BPM generation 7 is unstretched.
- Sabotages that bite (QBX-268): see proposal 56 §11 "Q4 as built".

- `qxa.sampler_q6_record` (QBX-272) — GATES Q6.1: record-start, stop, and
  the take lands as a whole-keyboard zone; the next note plays it at
  0.999967 / 0.999945 of the recording's RMS (left / right; the band is
  ± 2 %), 0.49997 / 0.24998 absolute; ONE undo restores the program captured
  before the press and removes the asset, the render is silent; the redo puts
  the same zone and asset back and renders the same bytes; the asset places on
  a lane.
- `qxa.sampler_q6_land_pad`, `…_land_key_empty`, `…_land_key_zones` — GATES
  Q6.2, one case each: the selected pad's key (bank 1 pad 5 = key 57, a new
  one-key zone; a second take REPLACES its layer 1, same ids, nextId unmoved;
  the undo of each); the whole keyboard on an empty program, played
  chromatically (480 / 960 / 240 Hz at the root and an octave either side);
  the LAST of two injected keys (67, not 64) on a program with zones, the drum
  map untouched, and the refusal when no key has been played.
- `qxa.sampler_q6_view_verbs` — the state verbs' undo, redo and refusals, the
  last key from injected MIDI (velocity 0 and note-offs ignored, a channel the
  input does not take ignored), place-sampler-recording driven directly
  (refusals, the view's pad, an explicit key target), save and reload (the
  state survives, the last key does not, the program text holds none of it).
- Sabotages that bite (QBX-272): proposal 56 §11 "Q6 as built".
- QBX-277, the pads (proposal 56 §11 "QBX-277 pads"):
  `qxa.sampler_pads_toms` (three pads on one tom zone, each at its own key:
  538.8 / 480 / 403.6 Hz measured), `…_record_shared` (a take on pad 5
  replaces the shared zone's layer 1 and all three pads play it at their
  pitches; a take on pad 6 replaces it again; undo and redo exact),
  `…_refuse_layers` (two velocity zones on a key refuse the take, also
  through a reassigned pad and an explicit key; a pad with no covering zone
  lands a new one-key zone; three covering zones refused), `…_reassign`
  (set-pad-key's undo, redo, back-to-default, eight refusals including n 96
  and 100, pad 93 existing only with a row, save and reload), `…_program` (a loaded program carrying the
  table, rows out of order and an unknown row attribute, equal to its file
  and through an edit, a save and a reload), `…_select_key` (a device note
  selects the pad, shared-key rule, bank switch, keys no pad plays).

- `qxa.sampler_armed_bounce_waits` (QBX-274) — invariant 33's before-check:
  the bounce the arm asks for waits (generation 1 kept, `waiting="track
  armed" waitingFor="1"`, the meter page 0.549807 where main read 0), an edit
  while armed waits too, an offline render while armed bounces FRESH and hears
  the edit (0.279253), the render's generation stays for playback, the disarm
  bounces at once (`renders` before any time passes); a FIRST bounce while
  armed (a new link) plays nothing, is reported, follows its `set-layer`'s
  undo/redo and its zone's removal and undo, and a render bounces it fresh;
  the armed render is byte-identical to the disarmed one and to a render of
  the saved project loaded back.
- `qxa.sampler_armed_bounce_race` (QBX-274) — the after-check: the first
  bounce HELD by the render gate, the track armed under it, then released:
  DISCARDED (main installed it, silent), waiting, no generation; the disarm
  alone (debounce 60 s) bounces it; a settle without a render leaves a layer
  waiting, the render's settle bounces it fresh.
  Sabotages that bite: proposal 56 §11 "QBX-274 as built".

- Q7 (QBX-279), the editor's cases, listed with what each claims in
  `samplerui/CONTRACT.md`: `qxa.sampler_q7_views`, `…_default_view` (invariant
  29), `…_hand_select` (31), `…_xml_pane`, `…_knobs` (30: the knob drag and the
  verbs' own `gesture=` merge, and what never merges), `…_select_views`,
  `…_drop`.

- QBX-278: `qxa.sampler_library_pads` (invariant 32): a library instance,
  set-pad-key writing the overlay (`key.was` the row's key or the default),
  undo/redo, the other verbs refused, save/reload, a newer base drifting the
  edit while the overlay's key plays, rebase clearing it, undo/redo of each.
  `qxa.sampler_library_hide_pad`: hide-pad (pad back on its default, a pad
  92..95 gone), undo/redo, set-pad after the hide, the refusals, save/reload,
  a base without the row orphaning the hide, rebase keeping the orphan.
- QBX-282 (invariant 35), each on a library instance with undo/redo, save
  and reload, and a newer library (drift or orphan) plus rebase:
  `qxa.sampler_library_set_values` (set-zone one / list / ALL / relative,
  set-layer, set-sampler-program, the refusals, ONE gesture one verb per
  target), `…_structure` (add-zone and add-layer in the overlay range, the
  explicit-id rule, ids never reused, the redo the same ids, remove-zone /
  remove-layer as hides of base and overlay objects, the plain inverses
  refused, version 2 orphans, version 3's colliding id refused and the later
  set-zone drifted), `…_link` (`link:<n>` in the overlay, held while an
  orphaned verb names it, across two reloads, played again when the base
  brings the layer back), `…_recording` (place-sampler-recording: key view
  an overlay zone, pad view an overlay set-layer replacing base layer 1),
  `…_drop` (the editor's composite drop predicting overlay ids) and
  `…_flatten` (a program of its own, ids and links kept, undo byte-exact, an
  orphaned link dropped).

- `qxa.sampler_drum_map` (QBX-351) — a GENERATED folder (write-test-sample)
  mapped over a one-zone program: kick / snare / hats on their GM keys, the
  toms packed (41 43 45, QBX-381), a second kick on 35 (overflow), a velocity
  set as three windows, an `rr` set as one round-robin group, a plain-numbered
  clap pair as two sounds (the second near 39, on 40), the hats in choke group 1, an ambiguous and an
  unclassified file on 82 / 83, a loop and a long file not-one-shot, three
  skipped files counted, the name replaced and the pads kept, the files
  decoding where the layers say; undo EXACT (no ignoreNextId), redo the same
  ids; three refusals that change nothing. `qxa.sampler_drum_map_library` —
  the same on a library instance as overlay verbs, undo exact but for the
  overlay's nextId. `drumkitmap_test` — every role the vocabulary claims, the
  ambiguity rules, each variant rule, overflow, the free-key order and
  exhaustion, not-one-shot and the report line for line; since QBX-381
  plain numbers as separate sounds, kicks downward, snares 38/40 then near,
  the tom packing (numbered, named, by pitch, a sixth tom), the two passes
  (a leftover never takes a later role's key) and a crowded kit on top;
  since QBX-390 a variant series of a one-key role in ascending keys in an
  empty and a partly filled kit, the other way and the top when its own way
  is full, and a kick's variants around 36.
- `qxa.sampler_drum_map_audio` (QBX-351 stage 2) — a GENERATED folder of
  unnamed hits mapped by their sound (kick 36, closed hat 42, tom 41 since
  QBX-381, crash 49), an ambiguous name resolved within its candidates (snare 38,
  `name-ambiguous`), a CLAP NAME on a kick's sound kept a clap (the name
  wins), steady noise left unclassified, a long kick left not-one-shot; then
  the same folder with `audio="0"`. `drumaudio_test` — the held-out accuracy
  and confusion matrix with a floor per family, the features on known
  signals (pitch, decay reached and extrapolated, silence, steady noise), and
  the planner's threshold: names at every confidence heard as something else
  are kept, unclassified and ambiguous ones are not.
- `qxa.sampler_drum_map_hat_split` (QBX-366) — a GENERATED folder `Hat 01`
  (long, open-hat synth) and `Hat 02` (short) lands on 46 and 42 with
  `split-by-sound`; the same folder with `audio="0"` is two closed hats, 42
  and 41 (QBX-381: plain numbers are two sounds); `Open Hat` (short) and `Closed Hat` (long) keep
  their names' keys, 46 and 42, and no line says `split-by-sound`.
  `drumaudio_test`'s `hatSplit()` — the boundary, `HH 2` and a `Hats/01`
  folder name, two closed-sounding `rr` hats as one round-robin zone (two
  plain-numbered ones as two, QBX-381), explicit
  open/closed/pedal names kept, audio off and not analysed by name.

## Not gated / known limits

- Q6: the CYCLE and PUNCH regions do not apply to a take into the instrument:
  the whole kept capture lands as one recording. Input MONITORING of the
  instance's record input is not built (the live monitor monitors track
  inputs). The capture opens the device the FIRST armed track names; a press
  arming tracks on different input devices records them all from that one, as
  for lanes. A layer src is the capture's absolute path (relocation is not
  Q6's, as in Q2). A new instance starts in the Key view, not the per-user
  default (Q7.1). *(Pad reassignment, missing here at Q6, is built by
  QBX-277.)*
- QBX-277: no qbx verb EXPORTS a program yet; the cases read the program text
  an export would write. The device-note pad selection changes saved state
  without marking the project modified. A library overlay cannot reassign a
  pad (the core has no overlay verb for the table); that is QBX-278.
  *(Built by QBX-278: invariant 32.)*
- QBX-351 stage 1: *(the AUDIO classification is stage 2, invariant 37)* a
  name that says nothing goes unclassified and unhinted numbered toms ("Tom 1",
  "Tom 2") become one round-robin group by the numbering rule rather than
  separate toms by pitch. No UI entry point (stage 3) and no zip input
  (stage 4: extract into the project, the author's decision). The 16-bit
  synthesised fixtures stand in for real kits: a real folder played from the
  pads is a hand check.
- QBX-351 stage 2: the audio rules were set on SYNTHESISED hits and measured
  on synthesised hits; recordings are messier (room, layering, processing),
  so the measured accuracy is an upper bound and a real kit is a hand check.
  The audio knows six families only: a clap, rim, cowbell or shaker with an
  uninformative name may be heard as one of them (a clap as a snare or an open
  hat). Ride vs crash is not told apart (every cymbal is placed as a crash).
  Unhinted numbered toms by NAME are still one round-robin group: the audio
  is not asked about a name that classifies.
- QBX-278: on a library instance only the pad reassignment and hide-pad are
  overlay edits (the rest is QBX-282); set-zone / set-layer / set-sampler-program, add / remove, recording
  and asset links are REFUSED there, not routed into the overlay (the core
  has the verbs; qbx does not make them yet). There is no flatten verb and no
  greyed orphan display in the editor. *(Built by QBX-282, flatten included:
  invariant 35. Still not built: the greyed orphan display and an edits list
  in the editor, out of scope by the author's answer of 2026-11-07.)* The library is read when
  `set-sampler-library` runs, never re-read on load: a newer library file on
  disk is seen only when the verb is run again (the author accepted both,
  2026-11-04).

- `qxa.sampler_q5_live_play` (QBX-271) — Q5.1, transport stopped: the
  sampler (panned left) and the test sine (panned right) armed on one MIDI
  input, one injected note-on. The sampler's onset lag 4646–4936 frames over
  25 runs against the live lane's bound of 7168 (4 ring + 2 lead + 1 device
  block; the author's answer of 2026-11-03 to what GATES Q5.1's
  "block-plus-lead bound" is); the sine's, from the same note, one frame later in every run,
  asserted as `refChannel` difference <= 64; each channel its own instrument
  at its closed-form level; `liveOwnedRefusals` 0.
- `qxa.sampler_q5_live_playing` — Q5.1 with the transport running (Monitor
  ON, armed after Play): onset lag 2324–2774 frames; a generation installed
  while the chain is live-owned and the transport runs; the sounding voice
  keeps its buffer; `liveOwnedRefusals` 0 — the case in which that bound can
  fail (a live lane without the exclusion counts 8 here, 2 without the
  install, and 0 in the stopped cases).
- `qxa.sampler_q5_live_generation` — Q5.q1: a generation installed under a
  sounding live voice leaves that voice on the old buffer (0.499971 /
  0.249976, the sine's balance) and the next note plays the new one
  (0.230373 / 0.230373, the saw's).
- Sabotages that bite (QBX-271): see proposal 56 §11 "Q5 as built".

## Not gated / known limits

- Q5.2 (the sampler's live onset against nassau-analogue's on the author's
  Windows 11 machine and USB keyboard) is a hand check by the author, never a
  gate; the procedure is in proposal 56 §11 "Q5 as built". Headless, the
  device block is the capture backend's fixed 1024 frames, so no case shows
  the latency at ASIO's 256 or 128; and the capture backend has no device
  rate other than the project's, so the lane's rate refusal is not exercised
  with a sampler (it is the lane's, gated for every instrument).

- Q4: a stretch DURING PLAYBACK (a tempo change while playing) installs like
  any generation and stales the track; no case plays. An analysis during a
  render is not waited for (invariant 26) and no case races one. The loop's
  SEAM is stretched as part of the whole buffer, not circularly: the vocoder
  sees no material across the wrap, so a seam can carry a small discontinuity
  the source did not have (not measured as a click; the period and pitch gates
  are unaffected). `tune`, master tune and LFO pitch still move the read rate
  in tempo modes (DESIGN §13, accepted for now), so a stretch zone with
  tune ≠ 0 drifts off the tempo. A kept source doubles a stretch layer's
  memory (the source beside its generation).

- A render cycle made AFTER the link is refused since QBX-267 (invariant
  22), by the verbs that can build one. What still is not: a project FILE
  that already holds such a cycle (hand-edited, or saved by a build before
  QBX-267) loads as it is; and the walk follows containment, content and
  sampler links but not ROUTING (a return or sidechain tapping a lane), the
  link-time check's limit too.
- A link no layer names holds its body weakly: `remove-asset`, an undo of
  the unlink and an undo of the removal bring back a NEW body, which the old
  link does not name; the layer then plays nothing, announced.
- The bounce reads the asset's window as start + length in the content: a
  stretched, warped or looped asset window is bounced unstretched and
  unlooped (no qbx verb makes one today).
- *(Fixed by QBX-274, invariant 33: a bounce over an armed track waits for
  the disarm.)* What invariant 33 does NOT cover: an arm AND its disarm both
  landing inside one bounce (1–11 ms) leave the after-check nothing to see;
  the disarm moves the content epoch, so the next arrangementChanged re-bounces
  within the debounce, but the silent generation plays until then. A
  live-owned processor the walk cannot reach from the body (none is known: the
  live lane owns tracks, and a bounce freezes what the body reaches) would go
  unseen. The asset body's OWN capture (`SCut`, what a placement of the asset
  plays) is refused and counted while the track is armed, whatever the sampler
  does: a placement of such an asset plays silence while armed (QBX-283, not
  this slice's).
- A bounce during PLAYBACK stales the sampler's track (invariant 14) but no
  case plays.

- Rule 15 (no install during a render) — see the invariant: no scripted case
  can make a job finish during a render, so removing the check passes every
  gate (measured, QBX-263). Q2.q1 is therefore not gated.
- Q2.q2 (round-robin page independence through qbx's page renders) is not
  part of QBX-263.
- An install during PLAYBACK stales the track (rule 14). Gated only for a
  LIVE-OWNED track (`sampler_q5_live_playing`, QBX-271); an install on a
  playing track that is not armed, whose pages the readahead re-freezes, is
  still not played by any case.

- `sampler-test-install` (testkit, Q0) bypasses the model: it sets its own
  instance initializer, and the next model edit on the same slot replaces it.
  Do not mix the two in one case.
- `SSamplerProgram::edit()`'s copy is defensive: every core edit is already
  all-or-nothing, so no sabotage of the copy can show in a gate.
- An older build (Q0 or earlier) opening a Q1 project does not know
  `<SSamplerProgram>`, so the slot's link to it dangles — and in that build
  `SPluginSlot` is still a PLAIN element kind, so it drops the slot too. A Q1
  or later build in the same position (a child it cannot load) keeps the
  slot.
