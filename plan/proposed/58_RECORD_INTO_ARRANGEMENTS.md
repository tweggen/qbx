# Proposal 58 — Recording into an arrangement

**Tickets:** QBX-330 (the report), QBX-247 (the defect class); this plan closes
both. **Status:** PROPOSED (2026-11-30); §9 answered by the author the same day
(all five as proposed, logged on QBX-247). Nothing built. Written against
`origin/main` `3c3ae78e`, which already contains QBX-189 (#424). Line numbers
below are from that commit.

**Why.** The author: *"I am unable to record MIDI into a sub-arrangement. The
track is using a virtual instrument and played back loop-wise in the main
arrangement."* This reproduces headless on main, from the master and from the
arrangement's own tab:

```
[WRN] shell [REC] start refused: no armed tracks
[WRN] qt    record-start: refused — "no armed tracks"
```

The app shows "Cannot Record — Recording could not start: no armed tracks".

The fixture: an arrangement `Arr` holds an instrument track `Arr:0` with the
test sine CLAP and input `midi:capture:any`. An asset covers `Arr:` 0..96000
and sits on master lane 0, loop-extended to 768000 with the real upper-half
edge drag. `Arr:0` is armed, followed by `record-start`, `midi-in-replay` and
`record-stop`. The loop placement and the active tab play no part: an
unplaced arrangement fails the same way.

**The cause** (QBX-247). The two halves of the gesture disagree:
- `arm-track` resolves its root (`smaragd/main/objects/track/src/sliveinputactions.cpp:21`,
  `splacements::rootNamed( project, pathRoot_ )`), so a track inside an
  arrangement can be armed;
- both recorders collect armed tracks from the master alone:
  - `SMidiRecorder::collectArmed_` (`smaragd/main/shell/src/smidirecorder.cpp:113`, the walk at `:121`);
  - `SAudioRecorder::collectArmed_` (`smaragd/main/shell/src/saudiorecorder.cpp:141`, the walk at `:148`).

The arrangement track is never found, and `start()` refuses. Those two sites
and the five placement sites behind them are all seven of the remaining
`check_root_resolution: suspect` markers (`python3 tools/check_root_resolution.py`:
"QBX-247: 7 site(s)").

**The author's answers (2026-11-30)**, recorded on QBX-247 with a convention:
1. **Recording into an arrangement works**, for MIDI and for audio (QBX-247
   option 1). Armed tracks are collected from every root. Each one carries
   its root, and its take is placed in that root.
2. **Time mapping (a): through the placement.** The mapping is the walk that
   drives the arrangement tab's cursor (`splayhead::derivedPos`, first
   placement wins).
   - A **looping placement behaves like cycle recording**: one pass per cycle,
     each landing as a take on one column.
   - **Input while the locator is outside every placement** of the
     arrangement is **dropped**.
3. **Two placements that do not overlap:** each visit is a pass, landing as a
   take on one column, like a loop cycle.
4. **The master's cycle range together with a looping arrangement:** a pass is
   **every traversal of the arrangement's region, whatever caused it**.
5. **An arrangement placed on a master take column:** a comp boundary that cuts
   the mapping is a pass boundary. Each stretch the comp map gives the
   arrangement is its own pass.
6. **One piece.** MIDI and audio ship together. There is no MIDI-only interim,
   and this plan comes before any code.

**The author's answers to §9 (2026-11-30)**, all as proposed:
7. **a.** An audio lane whose visit is stretched or warped is **skipped with a
   reason**; MIDI lanes of the same press still record.
8. **c.** The growing clip **grows on the arrangement's lane**, in arrangement
   frames, and **overwrites itself at each wrap**. If growing it would make the
   master re-render mid-take, arrangement lanes grow **nothing** instead.
9. **e.** A take that starts before the first placement starts where the
   arrangement starts being heard: **the punch-in rule**.
10. **g.** An armed track of an arrangement no placement reaches is **skipped
    with `'<Arr>' is not placed in the master`**; the press is refused if
    nothing else is armed.
11. **h.** **QBX-283's hold stays**: the master hears the new take only after
    the disarm, and the **status line says so**.

---

## 0. Reading list

1. `smaragd/main/model/include/app/model/splayheadmap.h` (the whole file,
   140 lines) and `smaragd/main/model/CONTRACT.md` §"`splayheadmap.h` — where
   an arrangement is being heard" (:603). It records three decisions: first
   hit wins, not-sounding is an answer, and the cycle guard is per path.
2. `smaragd/main/objects/cut/CONTRACT.md`:
   - §"`windowStep()` is the NON-BLOCKING forward map" (:680);
   - §"A capture over a LIVE-OWNED track keeps the previous one (QBX-283)" (:1884).
3. `smaragd/main/shell/CONTRACT.md`:
   - inv. 71 (:2574): a track armed inside an arrangement goes live and is
     heard straight out (QBX-286);
   - the recorder invariants of plan 53 (§3.1 column extent, §3.4 edit
     groups, §5.4 one undo step per press).
4. `smaragd/main/model/CONTRACT.md` §"The gate" (:214, check_root_resolution)
   and the "which root" thinktank rules:
   - a widget derives its address with `specOf()`;
   - a rule scoped to one container is asked about the container that holds
     the object;
   - a verb's root lives in `SAction::pathRoot_`.
5. `plan/proposed/53_TAKE_RECORDING_MODES.md`: takes, columns, the group extent
   `C_g`, and the cycle pass rule ("every take spans the whole cycle region").
6. The cases: `midi_record_placement`, `midi_record_loop_takes`,
   `record_loop_takes`, `record_loop_late_start`, `record_punch`,
   `live_arrangement_placed`, `asset_capture_armed_holds`,
   `follow_playhead_arrangement_tab`.

## 1. What exists

**The verbs already take a root.** Neither verb needs a change:
- `place-recording` resolves `splacements::rootNamed( project, pathRoot_ )`
  (`objects/cut/src/splacerecordingaction.cpp:45`) and round-trips the
  qualified `trackPath` (:160, :195);
- `place-midi-recording` does the same (`objects/midi/src/smidirecordactions.cpp:426`).

A recorder sets the root on what it submits (`setPathRoot`), and the verb, its
inverse and the undo follow (QBX-249: the root lives in `pathRoot_`).

**The walk exists, but answers too little.** `splayhead::derivedPos`
(`splayheadmap.h:119`) walks the master position down through placements and
windows (`detail::findRec`, :68) and returns `{ sounding, pos }`. A recorder
needs three things more:
- **which pass** a frame belongs to, i.e. where the mapping is discontinuous;
- **the region** a pass traverses, so a loop pass spans the whole loop as a
  cycle pass spans the cycle;
- **whether the mapping is unit-rate**, because an audio take can only be
  placed linearly through a placement that does not stretch.

**A window knows its own mapping, and only it does.**
- `SObject::SWindowStep` (`model/include/app/model/sobject.h:309`) carries
  `{ content, pos }` and nothing else.
- `SCut::windowStep` (`objects/cut/src/scut.cpp:1281`) folds the loop
  (`twLoopMap`) and inverts the warp (`twWarpMap`), then drops what it knew.
- `STakeStack::windowStep` (`objects/cut/src/stakestack.cpp:723`) steps into
  the **active** take only. It does not follow the comp map, although since
  QBX-189 the column *sounds* through the comp map for events as well as audio
  (`resolveEventClip`, :741; `resolvesThroughComp()`). So today the
  arrangement tab's cursor follows the active take, while the ear follows the
  comp.

**The recorders.** Each has one `armed_` list of `{ track, path, … }`, with no
root (`shell/include/app/shell/smidirecorder.h:223`,
`saudiorecorder.h:181`). Every placement site resolves the master and indexes
it with `path`:

| Site | File:line | What it does with the master |
|---|---|---|
| `SMidiRecorder::collectArmed_` | `smidirecorder.cpp:121` | walks it for armed MIDI tracks |
| `SMidiRecorder::commit_` | `smidirecorder.cpp:661` | `mixer` for `laneAt`, `resolveMode`, `seditgroups::membersOf` (:757), and the submit (:800, :831) |
| `SAudioRecorder::collectArmed_` | `saudiorecorder.cpp:148` | walks it for armed audio tracks |
| `SAudioRecorder::placeGrowingClips_` | `saudiorecorder.cpp:310` | seats the growing clip at `recordStart_` (a master frame) |
| `SAudioRecorder::snapPassWide_` | `saudiorecorder.cpp:604` | the plain pass's snap against the lane |
| `SAudioRecorder::commitPlacement_` | `saudiorecorder.cpp:841` | `segs` (:753–:818) computed ONCE in master frames for every armed track; then groups and submits (:1007, :1053) |
| `SAudioRecorder::applyLandingFeedback_` | `saudiorecorder.cpp:1149` | expands the lanes that landed (plan 53 Q11) |

The MIDI recorder already maps every event to a master frame at one point
(`clock_.frameAtHostNs`, `smidirecorder.cpp:571`) and assigns the pass by
arithmetic (`passOf`, :469). The audio recorder plans segments at one point
(`commitPlacement_`, :743–:818). **These are the only two places the new
mapping enters.**

**The refusal message.** `SMainWindow::onRecordTriggered`
(`shell/src/smainwindow.cpp:1991`) shows `audioRecorder()->errorMessage()`
(:1997, :2005) whatever was armed. A MIDI-only refusal therefore says "no
armed tracks" (the audio recorder's words), never the MIDI recorder's.
`SApplication::recordingError()` (`sapplication.cpp:1935`) is gated on
`audioInTake_`/`midiInTake_`, which are both false after a refusal, so it
cannot be used as it stands.

**What an arrangement already does while armed:**
- **Monitoring works** (QBX-286, inv. 71): the pump renders the live input
  through the arrangement's chain and its master lane, whether or not the
  arrangement is placed.
- **Every placement keeps the last good capture** until the disarm
  (QBX-283). That is the author's decision, and it has a consequence here:
  see §2.7.

## 2. Design

### 2.1 Collection: every root, in a fixed order

`collectArmed_` (both recorders) enumerates the master first, then
`project->arrangements()` **sorted by name**. The dictionary is a `QHash`
(`sproject.h:330`), whose order is unspecified, and the collection order is
the contract between capture and placement (`smidirecorder.cpp:35`). Each
`Armed` entry gains `QString root` ("" = the master) and `SObject *rootObj`.
The marker becomes the existing every-root idiom:

```cpp
// check_root_resolution: master -- enumerates EVERY root -- the master here, then project->arrangements() below
```

That is the wording already used at `model/src/srecordingfiles.cpp:47`,
`sautofade.cpp:166`, `sobject.cpp:1236` and `cut/src/stakehelpers.cpp:144`.

**Static refusal per lane, at start.** An arrangement lane whose root is
reached by **no** placement from the master cannot hear anything. The walk
answers this statically (§2.2, `reachable()`). Such a lane is **skipped with a
reason** in the recorder's skip report (`skipped_`, the plan 53 Q11 channel):
"'Arr' is not placed in the master, so nothing can be recorded into it". If
every armed lane is skipped, `start()` refuses with that reason. This is
answer 10 (§9 g).

### 2.2 The walk: `splayhead::derivedRun`, beside `derivedPos`

**Recommendation: grow `SWindowStep`, and add the run walk to
`splayheadmap.h`, with `derivedPos` becoming a projection of it.** Only a
window can say where its mapping breaks: SCut knows its loop and its warp,
and STakeStack knows its comp map. A walk in `splayheadmap.h` that tried to
recover that from outside would have to re-derive the loop fold and the comp
map, a second copy of each, which is what the thinktank seam rule forbids
("the seam must report the SAME function the product calls"). Conversely, the
walk itself (placements, spans, first hit) is already in `splayheadmap.h`,
and the tab's cursor and the recorder must not be able to disagree about
where the arrangement is heard. So there is **one** walk, with two read-outs.

**`SWindowStep` grows, with defaults that mean "as today":**

```cpp
struct SWindowStep {
    SObject *content = nullptr;
    offset_t pos     = 0;
    // NEW (proposal 58). Defaults describe an unbounded identity step.
    length_t run       = -1;    // frames, in the CALLER's domain, for which
                                // pos advances 1:1 with no discontinuity;
                                // -1 = unbounded (to the window's own end)
    bool     unitRate  = true;  // false: stretched or warped here
    offset_t regionA   = 0;     // the content span this traversal covers
    offset_t regionB   = -1;    // (loop: the loop span; else the window);
                                // regionB < 0 = unknown
};
```

- **`SCut::windowStep`** (`scut.cpp:1281`):
  - looping: `run` = frames to the loop's end, and `region` = the loop span
    `[startOffset, startOffset + loopLength)`;
  - not looping: `run` = frames to the cut's end, and `region` = the window;
  - `unitRate` = the warp map is the identity (stretch 1, no anchors).
- **`STakeStack::windowStep`** (`stakestack.cpp:723`) **follows the comp map**
  when `resolvesThroughComp()` (`stakestack.h:314`). It steps into
  `takeIndexAt( clipRel )` (`stakestack.h:157`), with `run` = frames to
  `nextCompEdgeAfter( clipRel )` (:260). With no map and every take full, it
  is today's active-take step, byte for byte. This is answer 5, and it also
  makes the tab's cursor follow what is heard on a comped column. That is a
  behaviour change of `derivedPos`, measured and gated in R0.
- No other override exists (`grep '::windowStep'`: exactly these two).

**`splayhead::derivedRun( project, rootName, masterPos ) -> Run`:**

```cpp
struct Run {
    bool     sounding = false;   // as Position
    offset_t pos      = 0;       // arrangement frame (only when sounding)
    length_t run      = 0;       // master frames until the mapping breaks
    bool     unitRate = true;    // every step on the path is 1:1
    offset_t regionA = 0, regionB = -1;  // the innermost window that holds
                                         // the root directly; else unknown
};
```

It is `detail::findRec` with the step's `run`, `unitRate` and `region` folded
in along the path:
- the **minimum** of the remaining span over every placement on the path;
- every window's `run`;
- the **AND** of the unit rates.

`derivedPos` returns `{ run.sounding, run.pos }` and is unchanged for every
existing caller (`sstdmixerview.cpp:402`, the testkit). The three decisions
of model CONTRACT §splayheadmap hold unchanged: first hit wins,
not-sounding is an answer, and the guard is per path.

**Visits (passes).** `splayhead::visits( project, rootName, m0, m1 )`
returns the ordered list of maximal master intervals `[a, b)` over which the
arrangement is sounding and the mapping is continuous. It chains
`derivedRun` from `m0`, jumping `run` at a time; a not-sounding position
jumps to the next placement start, found by the same walk. Each element
carries `pos(a)`, `unitRate` and the region. **A visit boundary is any
discontinuity**, whatever caused it:
- a loop wrap;
- the end of one placement and the start of another (answer 3);
- the master's own cycle wrap: the recorder hands the walk unwrapped
  intervals per master cycle pass (answer 4);
- a comp edge (answer 5).

So one rule implements all four answers, and that is the rule's gate (§5,
G-pass).

**`reachable( project, rootName )`** says whether any placement reaches the
root at all, for the static refusal in §2.1. It reuses the placement-cycle
walk (`sarrangements::reaches`).

Non-blocking and main-thread-only, as now. Both recorders call it at the stop,
on the main thread.

### 2.3 Where a pass lands, and how long it is

For each visit `v` of an arrangement lane:

- **The take lands at** `v.regionA` when the visit is bounded by a loop wrap
  of a window holding the root directly, with **extent** `regionB - regionA`.
  This is the cycle rule of plan 53 §3.1 step 5: "every take spans the whole
  cycle region", so a pass that began or ended mid-loop still covers the
  loop's bars, with leading or trailing silence.
- **Otherwise** it lands at `pos(v.a)`, the arrangement frame where the visit
  began, and its extent is what it traversed. That is a plain pass, as on the
  master.

Takes from different visits that cover the same arrangement span become takes
on one column **by the verb's own rules** (plan 53: `place-recording` and
`place-midi-recording` plan each pass against the lane they land on). The
recorder does not build columns itself; it submits one pass per visit, as it
submits one pass per cycle today.

**Snapping** (`snapPassWide_`, plan 53 §3.5 rule 3) applies only to a plain
pass, as now. For an arrangement lane it snaps in arrangement frames, against
that root's lane.

**Punch.** The punch markers are the master's
(`SProjectProps::RangeStart/RangeEnd`), so they cut in master time before the
mapping: the recorder intersects the capture's master interval with the punch
region first, then maps.

### 2.4 MIDI (`SMidiRecorder::commit_`)

- Master entries are unchanged.
- For an entry whose `root` is not empty, each event's master frame `f`
  (already computed at :571) goes through the visit list of that root:
  - **outside every visit: dropped**, and counted (`dropped=` appended to
    `describe()`, never inserted: assert-* match substrings);
  - **inside visit `v`:** the pass is `v`'s index, and the arrangement frame
    is `pos(v.a) + (f − v.a)`.
- Stretched placements are fine for MIDI: an event is a point, so it maps
  through `derivedRun( f ).pos`, and the ticks are taken in the arrangement's
  frames through the one project tempo map (`sproject.h:160`), as for any
  clip in an arrangement.
- The pass window, extent and placement follow §2.3.
- **The catch range** (QBX-213) clamps to the visit's start, as it clamps to
  the take start now.
- Edit groups resolve in the entry's own root (`seditgroups::membersOf(
  rootObj, … )`, `laneAt( rootObj, … )`, `srecmode::resolveMode( rootObj,
  … )`).
- The submit sets `setPathRoot( root )` on each `SPlaceMidiRecordingAction`.

### 2.5 Audio (`SAudioRecorder`)

- **Segments are planned per root, not once.** Master entries keep today's
  `segs` (:753–:818). Each arrangement root gets its own list from the visit
  list over the capture's master interval
  `[firstPlace, firstPlace + placeable)`, with
  `srcOffset = trimmed_ + (v.a − firstPlace)`.
  - A looping visit is extended to the region, with a negative `srcOffset`
    for a mid-loop start (legal since proposal 23), exactly as
    `record_loop_late_start` pins for the master.
  - Entries of one root share their root's list, as master entries share
    theirs. The edit-group extent and member calls (:870ff) run per root.
- **A non-unit-rate visit cannot be placed linearly**, so that lane is skipped
  with a reason (answer 7).
- **The growing clip** grows on the arrangement lane, in arrangement frames,
  seated at the current visit's landing frame and overwriting itself at each
  wrap (answer 8). R3 first measures that the master's placements stay on
  their held capture while it grows (`assert-capture-hold held=1`); if they do
  not, arrangement lanes grow nothing.
- **`applyLandingFeedback_`** resolves each landed lane in its own root.
- Submits carry `setPathRoot( root )`.
- `sampler` entries (proposal 56 Q6) are unchanged: they land in the
  instrument whatever root the track is in.

### 2.6 The refusal the user sees

A new `SApplication::recordRefusal()` returns the reason of the recorder that
had **something armed**. It returns the MIDI recorder's when only MIDI lanes
were armed or skipped, the audio recorder's when only audio lanes were, and
both joined when both were. `SMainWindow::onRecordTriggered` (:1991–:2008)
shows that instead of `audioRecorder()->errorMessage()`. The headless branch
logs the same string, so a case can read it (`assert-log`).

### 2.7 What the master plays after the take (an existing rule, stated)

The recorder leaves the arm as it was (item e; `smidirecorder.cpp:854`). While
`Arr:0` stays armed, QBX-283 keeps every placement of `Arr` on its last good
capture. So the new take **sounds inside the arrangement immediately**
(monitoring, the tab), but **the master hears it only after the disarm**
recaptures. That is the author's decision of 2026-11-07, applied, not a new
one. It also keeps a growing clip (§2.5, c) from re-rendering the master
mid-take. The plan states it (§9 h) because a user will meet it, and gates it
in G-held so it cannot change silently.

**The status line (answer 11).** When a press placed a take into an
arrangement whose track is still armed, the recording status line says
`recorded into '<Arr>'; disarm to hear it in the master`. The same string
is appended to the recorder's `describe()` so a case can read it.

## 3. Invariants

**shell CONTRACT, new inv. 76: recording into an arrangement (QBX-247,
QBX-330).**
1. Both recorders collect armed tracks from every root (master first, then
   arrangements by name). Each entry carries its root, and every site that
   indexes an entry's path resolves that root. No recorder site resolves the
   master for an entry it did not collect from the master.
2. An arrangement entry's material is mapped through
   `splayhead::visits`. That is the same walk `derivedPos` is, so the tab's
   cursor and the take cannot disagree. Input outside every visit is dropped
   and counted.
3. A pass is a visit. A loop-bounded visit lands at the loop start and spans
   the loop; any other visit lands where it began.
4. An arrangement lane no placement reaches, or (audio) one whose visit is not
   unit-rate, is skipped with a reason. A press that skips every lane is
   refused with it, and the window shows the refusing recorder's reason.
5. One press is still one undo step (plan 53 §5.4), across roots.

**model CONTRACT §splayheadmap, amended.** `derivedRun` and `visits`, and
`derivedPos` as their projection. The three decisions are restated as
unchanged. `SWindowStep`'s new fields have defaults meaning "unbounded
identity", so an object that does not override `windowStep` answers honestly.

**cut CONTRACT §windowStep (:680), amended.** `STakeStack` steps through the
**comp map** when `resolvesThroughComp()`, and into the active take only in
the degenerate case. The sentence "steps into the ACTIVE take only" is
replaced, and QBX-189's resolution rule is cited as the reason the two now
agree.

## 4. What does not change

- `arm-track`, `place-recording` and `place-midi-recording`: no change.
- Master-only takes: byte for byte. The master's own segment plan, snap and
  groups are untouched; every existing record case stays green, which is
  gated by the suite.
- `STakeStack::resolveEventClip` and the QBX-189 comp synthesis: not touched
  (§7).
- Monitoring of an armed arrangement track (QBX-286) and the capture hold
  (QBX-283).

## 5. Gates

Every case is RUN_SERIAL with `SMARAGD_CAPTURE_SPEED=1`, like
`midi_record_placement` (`smaragd/CMakeLists.txt:1052`). The audio ones use
`SMARAGD_AUDIO_INPUT_BACKEND=file:../test_sawtooth.wav`: each second of that
file has a distinct RMS (`loop_asset_extend.qxa`), so where a take landed is
measurable. R3 confirms that by measurement before relying on it.

**The base fixture:**
- `Arr:0` holds the test sine CLAP;
- an asset covers `Arr:` 0..96000 (one bar at 120 BPM);
- it is placed on master lane 0 **at 96000, not at 0**, so mapping (b),
  master frames used as arrangement frames, lands every note outside the
  region and fails;
- it is loop-extended with the real upper-half edge drag.

| Gate | Claim | Fails on main because | Sabotage arms that must bite |
|---|---|---|---|
| `arr_record_midi_master` | From the master tab, notes in cycle 1 and cycle 2 land as **two takes on one column at `Arr:0` frame 0**, at their derived positions (±4096, the `midi_record_placement` band); master lane 0 still holds one clip. | refused, "no armed MIDI tracks" | S1 master-only collection; S2 mapping (b); S3 no pass split at the wrap (one take); S5 wrong root on the submit (lands on master lane 0: assert the master lane's clip count) |
| `arr_record_midi_tab` | The same, from the `Arr` tab (`open-arrangement-tab` + `activate-tab`). | as above | S1 |
| `arr_record_midi_dropped` | The locator starts at 48000, before the placement. Notes played before 96000 are **dropped** (`dropped=` counted). The take starts at the region start (e, as proposed). | refused | S4 no drop (the early notes clamp onto frame 0, so count=) |
| `arr_record_midi_two_placements` | Two non-overlapping, non-looping placements of `Arr` give one take per visit, on one column (answer 3). | refused | S3 |
| `arr_record_midi_master_cycle` | Master cycle on, over a single non-looping placement: every master cycle pass is a take (answer 4). | refused | S3 |
| `arr_record_midi_comp` | `Arr` sits on a master **take column** whose comp map switches takes mid-placement: each stretch is its own pass (answer 5). | refused | S6 windowStep follows the active take (one pass, wrong positions) |
| `arr_record_midi_unplaced` | An unplaced `Arr`: refused with "not placed in the master", and that reason reaches the window's message (`assert-log`, headless branch). | message says "no armed tracks" | S7 no static refusal (records nothing silently, so assert the reason); S8 window shows the audio recorder's message |
| `arr_record_audio_loop` | Audio, base fixture: two takes on one column at `Arr:0` 0, each the loop's length, holding the input seconds the cycle played (`assert-file-identical` byte ranges against the input, by offset). | refused, "no armed tracks" | S1; S2; S3; S5; S9 audio planned once in master frames for every root |
| `arr_record_audio_late` | Audio from 48000: the first pass carries leading silence up to the derived start; nothing before 96000 is in any take. | refused | S4; S10 a loop pass spans only what it traversed (extent ≠ loop) |
| `arr_record_audio_stretched` | A stretched placement: the audio lane is skipped with its reason (a, as proposed), and a MIDI lane in the same arrangement in the same press records. | refused | S11 no unit-rate check (an audio take is placed) |
| `arr_record_undo` | One undo removes every take of a mixed master + `Arr` press; `verify-undo` compares every root (QBX-246). | refused | S12 a second commit scope per root (two undos) |
| `arr_record_held` | After the stop with `Arr:0` still armed, the master plays the previous capture and the status says "disarm to hear it in the master"; after the disarm it plays the take (§2.7, answer 11). | refused | S14 no status note (assert the string, both directions: absent after a master-only take) |
| `arr_record_audio_growing` | Mid-take, the growing clip sits on `Arr:0` (not on a master lane) at the visit's landing frame and its duration resets at the wrap; the master placement stays held (`assert-capture-hold held=1`) (answer 8). | refused | S15 growing clip seated on the master lane / at the master frame |
| `arr_cursor_comp` (R0) | `assert-view-playhead root="Arr"` over a comped master column follows the **comp's** take, not the active one. | the cursor follows the active take | S6 |
| `arr_visits_seam` (R0) | A describe seam, `assert-arrangement-visits root= from= to= contains=`, prints the visit list the recorders use: the same function, not a recomputation (the thinktank seam rule). It covers a loop, a gap, a second placement and a stretch. | the verb does not exist | S13 seam builds its own walk (must fail: the seam reads `splayhead::visits`) |

**The rejected designs are sabotage arms too:**
- **S2**, mapping (b);
- **S1**, master-only collection, which is today's behaviour;
- **S6**, active-take stepping, which is today's `windowStep`.

Each must turn its gates red.

**Not gated, said in advance:** the growing clip's look in the arrangement
tab (c) can only be gated by its model state (link start and duration on the
arrangement lane), not its paint. A headless run never shows a window
(thinktank: gate layout by constraints or model state, never geometry).

## 6. Milestones

Each milestone ships green: `./ci/gates.sh`, the full suite, and every gate
of the milestone watched failing on main and under its sabotage arms.

- **R0 — the walk.** `SWindowStep` fields; `SCut::windowStep` and
  `STakeStack::windowStep` (the comp map); `derivedRun`, `visits` and
  `reachable` in `splayheadmap.h`, with `derivedPos` as the projection; the
  describe seam. Gates: `arr_visits_seam`, `arr_cursor_comp`, and every
  existing `follow_playhead_*` and `arrangement_*` case unchanged. No
  recording behaviour changes, so R0 may merge alone: it gives the user
  nothing half-done.
- **R1 + R2 + R3 — one PR (answer 6: one piece).**
  - **R1** collection from every root, the per-entry root, the static
    refusal, and `recordRefusal()` in the window. The seven QBX-247 markers
    are removed.
  - **R2** MIDI through the visits.
  - **R3** audio through the visits (per-root segments, growing clip, snap,
    groups, landing feedback).

  Separate commits in one branch; the PR is opened only when R3 is green, so
  no build of `main` can record MIDI into an arrangement and refuse audio.
- **R4 — contracts and docs.** shell inv. 76; model and cut CONTRACT
  amendments; `docs/ACTIONS.md` for the new seam and the appended
  `describe()` fields; the thinktank convention. This can ride in the R1–R3
  PR.

## 7. Coordination with QBX-189 (STakeStack)

QBX-189 merged as `3c3ae78e` (#424). It changed `STakeStack`'s **event**
resolution (`resolveEventClip`, `stakestack.cpp:741`, a synthesised sequence
along the comp map) and its invalidation (`invalidateEventComp_`). This plan
touches **only** `STakeStack::windowStep` (`stakestack.cpp:723–739`) and
`SWindowStep`, and it **reads** `takeIndexAt` / `nextCompEdgeAfter` /
`resolvesThroughComp`. It does not modify them. R0 is based on a `main` that
already contains #424, so there is no ordering left to manage. If a QBX-189
follow-up reopens `stakestack.cpp`, R0 merges `main` in before it is
reviewed, and the two changes meet only at the declaration list of
`stakestack.h`.

## 8. Cost

Measured from the sites above:
- R0: about 150 lines in `splayheadmap.h`, `scut.cpp` and `stakestack.cpp`,
  plus one testkit verb.
- R1: about 80.
- R2: about 120.
- R3: about 250, mostly `commitPlacement_` and the growing clip.

Sixteen cases, fifteen sabotage arms. Wall-clock cases at about 6 s each,
RUN_SERIAL: about 90 s added to the suite.

## 9. The author's answers (2026-11-30)

All five were answered as proposed below (answers 7–11 at the top, logged on
QBX-247). The text is kept with its reasoning so a later reader can see why.

- **a. Audio into a stretched or warped placement.** *Answered as proposed: refuse that
  lane with a reason* ("'Arr' is stretched where it is placed; audio cannot be
  recorded through a stretch"), while MIDI lanes of the same press record.
  - *Why:* a placement that stretches by `s` plays the arrangement's frame `x`
    at master time `x·s`. A linearly placed recording would play back at the
    wrong speed and pitch.
  - *The alternative* is to give the take a compensating clip stretch `1/s`.
    That works only for a uniform stretch (anchors make it non-linear), it
    needs `place-recording` to carry a stretch, and the take would sound
    grain-stretched inside the arrangement. That is a feature, not a fix.
- **c. What the growing clip shows during an audio take on an arrangement
  track.** *Answered as proposed: it grows on the arrangement's lane, in arrangement
  frames, seated at the current visit's landing frame (§2.3). A loop visit
  overwrites itself at each wrap, exactly as the master's cycle preview does
  (`saudiorecorder.cpp:468–:493`).*
  - *Why:* the user records while looking at one of two things. One is the
    arrangement's tab, which then shows the take where it will land. The
    other is the master, whose placement keeps showing the held capture
    (§2.7).
  - It cannot disturb the master: QBX-283 holds every placement's capture
    while the track is armed. R3 measures that, and if it does not hold, the
    fallback is to grow nothing for arrangement lanes.
- **e. A take that starts before the first placement.** *Answered as proposed: yes, it
  starts where the arrangement starts being heard,* `pos(v.a)` of the first
  visit. For an unslipped, non-looping placement that is the window's start;
  for a loop it is the loop start (§2.3).
  - *Why:* this is the punch-in rule already in the recorders (`punchA =
    max( recordStart, punchIn )`, `smidirecorder.cpp:480`). Input before the
    in point is not the take's, and the take begins at the in point. Answer
    2 already drops the input; this only says where the take's left edge is.
- **g. (new) An armed arrangement track that no placement reaches.**
  *Answered as proposed: skip that lane with "'Arr' is not placed in the master"* (§2.1),
  and refuse the press if nothing else is armed.
  - *Why:* answer 2 drops every input for it, so recording would silently
    produce nothing. A refusal says so where the user pressed. The
    alternative, recording in arrangement time = master time, is mapping
    (b), which the author rejected.
- **h. (new, a consequence) The master hears the new take only after the
  disarm** (§2.7, QBX-283). *Answered as proposed: keep it,* and say it in the recording
  status line ("recorded into 'Arr'; disarm to hear it in the master").
  - The alternative is to recapture at the stop while still armed. That
    re-opens QBX-283's decision, which is the author's.
