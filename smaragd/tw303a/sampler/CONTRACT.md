# tw/sampler — CONTRACT

Purpose: NassauDigital, the Nassau family's sampler, as a native instrument of
qbx's own `tw` format (proposal 56; nassau-digital `docs/DESIGN.md` §9). This
module owns the `twPlugin` subclass (`twSamplerInstrument`, format `tw`, uid
`tw.native.nassaudigital`), the extension interface the app reaches it through
(`twSamplerHost`), the two immutable snapshots it is handed
(`twSamplerProgram`, `twSamplerSample`), the EDITABLE program the app's model
wraps (`twSamplerProgramModel`, since Q1), and its registration with the plugin
registry. The voice engine itself is the NassauDigital CORE
(tweggen/nassau-digital `Source/Core`, `nd::Instrument`); this module is the
translation between qbx's plugin ABI and the core's API and nothing else.

Built in milestone Q0 (QBX-250); Q1 (QBX-253) added `twSamplerProgramModel`
and `twSamplerHostStats::installedSerial`. The program MODEL object
(`objects/sampler`'s `SSamplerProgram`, with undo, persistence and signals) and
its verbs are Q1's, in the app; generations, live asset links, stretch, live
play, recording, the editor and the aux outputs are Q2–Q8. Q8 (QBX-273) made
the aux outputs real: nine stereo buses, routed by proposal 55's return tracks
(invariant 7).

Public headers: twsamplerhost.h, twsamplertypes.h, twsamplerregistry.h,
twsamplerprogrammodel.h. All Qt-free (THREADING.md rule 1), and none names a
core type.

Depends on: tw/core, tw/graph, tw/events, tw/plugins (and tw/pages through
graph, for one constant: `twOutputPage::FRAME_CAPACITY`), and tw/sources
since Q4 (QBX-268): the stretch renderer `twSamplerStretch`
(`twsamplerstretch.h`) runs `twPagedVocoder`. Plus the NassauDigital core, linked PRIVATE.
Forbidden: app headers, mix, pages beyond the one constant, playback, devices,
sinks. Nothing below the app layer depends on this module.

## Where the core comes from

Not vendored and not a submodule (proposal 56 A2, the author's decision of
2026-10-26): nassau-digital is pinned ONCE for a release, as a top-level
nassau-suite submodule. `smaragd/cmake/NassauDigital.cmake` is a VERBATIM copy
of nassau-digital's `cmake/bootstrap/NassauDigital.cmake` and resolves, in one
order: `-DNASSAU_DIGITAL_DIR` (what the suite passes), a sibling
`../nassau-digital` beside the qbx checkout's ROOT
(`NASSAU_DIGITAL_SIBLING_ROOT`, set in `tw303a/CMakeLists.txt` because that
file sits two levels down), then a FetchContent of `NASSAU_DIGITAL_GIT_REF`, a
commit on nassau-digital's main. Every configure logs
`nassau-digital: <route>, <dir> at <commit>`. Finding nothing is FATAL with
the clone command (B1): the instrument is required, not optional. A qbx
worktree under `.claude/worktrees/` has no sibling at that depth and takes the
fetch route, which the log says.

From core gate C5 on the core also links nassau-dsp, and finds it itself
through its own verbatim `cmake/NassauDSP.cmake`: `-DNASSAU_DSP_DIR`, then
`../nassau-dsp` beside the CORE's checkout, then a fetch of the core's own
`NASSAU_DSP_GIT_REF`; it logs `nassau-dsp: <route>, <dir> at <commit>`. qbx
carries nothing for it. A bare clone fetches both.

**The pin, as of 2026-11-02: nassau-digital a82a698** (the merge of
nassau-digital#27 on main, the sample's time scale for Q4; its code is
identical to the PR branch's 4167ab5, which it replaced). What it adds: `nd::Sample::
timeScale()` (a trailing default argument on its factories), which
`twSamplerSample::fromPlanar( …, timeScale )` passes through; nothing else in
the API moved, and no program is written differently.

**The pin before, 2026-11-01: nassau-digital 793f4ce** (main after
nassau-digital#24; nassau-dsp 76e38fb, unchanged). What the core's API lost
since 5adc61a and qbx therefore must not call: `Instrument::setOversampling()`
/ `oversampling()` (the factor is now the zone attribute `oversample`, 2 or 4,
default 4; tw/sampler never called them). `Instrument::kRouteFadeFrames` is
deprecated and unused (a sounding voice now keeps the output it started on);
tw/sampler never named it. What the core's WRITER now adds to every program
qbx saves: `busDrive1..8` and `outputLevel1..8` on the program (aux k's
bus drive and level, 0 and 0 dB by default) and `oversample="4"` on each zone,
all defaults written as every attribute is; `libraryVersion` only when set.
They are table attributes, so the Q1 verbs (`set-sampler-program`,
`set-zone`) reach them through the core's own tables with no qbx change. Until
Q8 tw/sampler called the main-only `process()` overload, so the aux attributes
were stored and not heard; since Q8 (QBX-273) a routed aux bus is rendered
with its own `busDrive<k>` and `outputLevel<k>` (invariant 7).

## Invariants

1. **THE CORE IS SEEN BY `tw/sampler` ONLY** (proposal 56 invariant 1). It is
   linked PRIVATE (`target_link_libraries(tw_sampler PRIVATE
   nassau::digital)`), the one header that includes it
   (`src/twsamplerimpl.h`) lives in `src/`, and the public snapshots are
   OPAQUE (`Impl` is completed in `src/` only). An app module or another
   engine module that tried to include a core header would not find it; the
   build is the gate, as for the CLAP headers (tw/plugins inv. 4).
2. **REGISTERED BY CALL, NEVER BY STATIC INITIALIZER** (invariant 2).
   `registerNassauDigital(twPluginRegistry &)` hands the registry the
   descriptor and a factory through `registerBuiltin` (tw/plugins inv. 1). The
   composition root calls it (`SApplication::initPluginRegistry`, before the
   first scan) and so does every test that wants the instrument. Idempotent.
3. **EVERY `twSamplerHost` CALL GOES THROUGH `applyToInstances`** (invariant
   3), under the slot processor's mutex (tw/plugins inv. 15a), so an install
   lands between two `process()` calls and `process()` reads the program, the
   samples and the routed mask with NO LOCK of its own — which is also the
   core's own rule ("a setter never runs concurrently with process()"). No
   `twSamplerHost` method is called through the bare `plugin()` pointer. The
   one exception is `stats()`, which reads atomics.
4. **`process()` ALLOCATES NOTHING AND NEVER RELEASES A BUFFER** (R3, invariant
   5). The event buffer is sized in the constructor, the voice pool in
   `prepare()` (by the core, for the largest polyphony). A replaced buffer is
   parked BY THE CORE (`nd::Instrument::setSample`) and freed by
   `collectRetired()` → `nd::Instrument::collectGarbage()` on the host thread
   once no voice and no other owner holds it.
5. **A VOICE KEEPS ITS GENERATION** (DESIGN §6.1 rule 4): a sample installed
   while a note sounds reaches the NEXT note-on, not the sounding one (the
   core latches the buffer at note-on). Gated by `sampler_test` part E: two
   contiguous renders with an install between them equal one uninterrupted
   render, bit for bit.
6. **THE STATE BLOB IS A REFERENCE, NEVER THE PROGRAM** (A3, Q0.4). An 8-byte
   header — `'TWND'`, u16 version (1), u16 reserved, the CLAP frame's shape
   (tw/plugins inv. 3) — and the program-level parameters once proposal 56 Q-2
   names any; a newer version is refused. Until Q-2 is answered the instrument
   declares NO host parameters and the blob is the header alone. The program
   and every sample live in the model, so a 10 MiB sample adds 0 bytes to the
   saved project (`sampler_slot_test`).
7. **NINE STEREO BUSES, ROUTED BY THE HOST'S MASK** (Q8, QBX-273; B7 and
   proposal 56 invariant 10 until then). `io = {0, 2}` (the MAIN bus), and
   the descriptor and the instance both report `nOutBuses = 9`, every one
   two channels: bus 0 main, bus k aux k — exactly the core's `outBuses`
   layout. The routing is proposal 55's, generic, and nothing here names a
   return track:
   - **The host's mask is the authority.** `twPlugin::setRoutedOutBuses(
     busMask )`, which the slot processor calls under its mutex with the set
     the slot renders (plugins inv. 60) whenever a return track starts or
     stops naming the slot, sets the core's routed mask to `busMask >> 1`
     (bit k = aux k+1) and is the ONLY thing that says which `outBuses[b]`
     this instance may read (plugins inv. 61); an unrouted bus is handed to
     the core as null, so its zones fall back to main (DESIGN §3.1). The
     slot processor follows the call with `prepare()` and `reset()` (QBX-264),
     so a routing change is a reconfiguration and the next render hears it
     from its first frame (GATES Q8.3). `twSamplerHost::setRoutedOutputs()`
     sets the same core mask and is kept for the host interface; called
     directly it can only NARROW what is heard (an aux bit with no host bus
     has no buffer), and the next host mask replaces it.
   - **A routed bus with no buffer renders into scratch.** The processor's
     pre-roll and a bypassed slot hand the routed aux buses null (the side
     page is absent). The core decides a voice's output AT ITS NOTE-ON and
     treats a missing buffer as "not routed", so a voice started in a
     pre-roll would sound on main for its whole life, in the page it was
     rolled for. The instrument therefore substitutes its own scratch
     (allocated in the constructor, 16 KiB per bus channel, a segment never
     longer than 4096 frames) for a routed bus the host handed no buffer, and
     the voice takes the aux output it will sound on (`sampler_test` H).
   - **Nothing routed is the pre-Q8 call.** With the host mask empty,
     `process()` calls the core's main-only overload exactly as before Q8, so
     every render without a return track is byte-identical (the committed
     goldens are). The legacy three-argument `process()` hands the
     event-aware one a full nine-entry array (plugins inv. 61).
   The generator rows are the processor's: DirectGen on 2 channels, GenFold on
   1, Transparent + Unsupported wider than 2 (proposal 56 Q-7); every row but
   those two refusals routes (proposal 55 D9).
8. **THE ROUND-ROBIN CELL IS THE PAGE GRID** (B10, invariant 11), from frame 0:
   `floor(twProcessContext::position / twOutputPage::FRAME_CAPACITY)`. The
   core has no cell size; it has `startPage()`, and this module calls it
   whenever the cell of the frame about to be rendered differs from the last
   one (and after `reset()`/`prepare()`). A chunk that straddles a cell
   boundary is rendered as two core blocks split at the boundary. A call with
   no position (the legacy positionless pull) never starts a page.
9. **DETERMINISTIC** (R8, A17): reset, the same notes, the same bytes. No
   clock, no random, and the core's control grid counts from each note-on, so
   the bytes do not depend on the 4096-frame chunking. The core and this module
   compile with `-ffp-contract=off` (GNU/Clang), so the bytes do not depend on
   whether the CPU fuses a multiply-add; the render golden
   `tests/goldens/sampler_q0_note.wav` assumes it.
10. **NO `-ffast-math`, NO `-march=native`** (nassau-digital R7). The
    configure STOPS if the global flags, the directory's compile options or
    either target's options contain `-ffast-math`, `-Ofast`, `/fp:fast`,
    `-march=native` or `-mcpu=native` (`tw303a/CMakeLists.txt`, logged as
    `tw_sampler: R7 flag check passed`).

## The editable program (Q1)

`twSamplerProgramModel` is a pimpl over one `nd::Program` and a THIN
FORWARDER to the core's edits (`nd_edit.h`) and grammar (`nd_program_xml.h`):
the parameter tables, the ALL scope, the per-target clamp of a relative edit
and its refusal on an enum or a bool, "every edit returns the absolute values
it replaced", ids from `nextId` never reused, and unknown attributes kept in
document order are all the core's, re-stated nowhere here (proposal 56
invariant 8). What it adds, because a host needs it and the core's API does not
spell it out:

- **add from attribute TEXT**, REFUSING an attribute the table does not know
  and a LAYER's `id` (assigned, never taken) — the core's `addZone()` takes a
  built `Zone`, and a script's typo must be refused rather than kept as an
  "unknown attribute". A ZONE may name an explicit `id` (QBX-265, the
  author's answer of 2026-11-01): accepted when it is free and never handed
  out (`>= nextId`), by setting `nextId` to it before the core's `addZone()`
  assigns it, so `nextId` moves past the zone and its layers; refused when
  in use (`zone id N is in use`) or below `nextId` (`zone id N was handed out
  before (nextId M); ids are never reused`). The ids a jump skips are below
  `nextId` from then on and are never handed out;
- **the overlay range, refused with a reason** (core bump to nassau-digital
  793f4ce, 2026-11-01; the core's C8, DESIGN §8): ids from
  `nd::kOverlayIdFirst` (1,000,000) on belong to what a library overlay adds,
  and the core's `addZone()` / `addLayer()` refuse an add that would hand one
  out, returning 0 with no reason. `addZone()` refuses first when the LAST id
  the zone and its layers would take reaches the range: `zone id N with K
  layer(s) reaches the ids reserved for library overlays (from 1000000)` for
  an explicit id, `no ids left below the ids reserved for library overlays
  (nextId M, overlays from 1000000)` without one; `addLayer()` the latter when
  `nextId` has reached the range. So the explicit-id rule above accepts at
  most 999999 (a zone with no layers), which leaves `nextId` at 1000000: a
  program that has used up its ids, which the core's reader still accepts (it
  refuses a `nextId` ABOVE 1000000). A program may still CARRY ids in the
  range (a flattened overlay keeps them); `idInUse()` sees them like any id;
- **a removed zone / layer as the core's own XML** plus where it was, and its
  reinsertion VALIDATED: every id free AND already handed out (`< nextId`).
  The core's `reinsertZone()` checks only the zone id and the index;
- **`equalsIgnoringNextId()`**: an undone add-zone leaves `nextId` where the
  add put it, so that is the equality "undone exactly" means for it;
- **`snapshot()`**: a COPY as an immutable `twSamplerProgram`, with a serial
  from the same counter `fromXml()` uses.

`twSamplerHostStats::installedSerial` is the serial of the program the
instance most recently got through `setProgram()`, written there as a relaxed
atomic. `programSerial` says what `process()` READ; `installedSerial` says what
the instance HOLDS, which is what the app asserts its edits on without a
render (`assert-sampler-program installed="1"`).

## The ABI translation

| qbx (`twEvent`, ABI domain) | core (`nd::Event`) |
|---|---|
| `NoteOn` key k, value v in [0,1] | `NoteOn` k, velocity round(127 v), at least 1 |
| `NoteOff` key k | `NoteOff` k |
| `NoteChoke` key k | `Choke` k: the key's voices CUT with the choke fade (QBX-355; see below) |
| `NoteOff` key -1 | `NoteOff` for every key this instance holds |
| `NoteChoke` key -1 | `Choke` `nd::Event::kEveryKey`: every voice the instance holds, held or released |
| `ControlChange` paramId 1, value v | `ModWheel` round(127 v) |
| anything else | dropped (no mapping in the core yet) |

**Two things called "choke", not to be confused (QBX-352).**
- The **`NoteChoke` EVENT** is a per-key, per-note message (CLAP's
  `CLAP_EVENT_NOTE_CHOKE`: "stop this note now, no release"). It reaches the
  slot only from a stored `notechoke` event in a MIDI sequence or from an
  upstream CLAP plugin's output. It CUTS (the author's decision of
  2026-12-03, QBX-355): the translation above makes it the core's
  `nd::Event::Choke` (nassau-digital DESIGN §2, core gate C3.7), which fades
  every voice playing the key — held, released or one-shot — over the same
  5 ms choke fade a choke group uses, never through the zone's amp release.
  Key -1 is the core's `kEveryKey`. A `NoteOff` still RELEASES. Gated through
  an app render in `qxa.sampler_note_choke_render`: a stored `notechoke` takes
  a 2 s-release tail to exactly 0 within 240 frames, where a stored `noteoff`
  at the same tick rings on through the release. (Until QBX-355 the core had
  no such event and a `NoteChoke` was translated to `NoteOff`.)
- **Choke GROUPS** are a zone attribute of the program, `choke` (0..127,
  0 = none; nassau-digital DESIGN §2, §4.5, core gate C3.5). A note-on in
  group g fades every voice sounding in group g over
  `nd::Instrument::kCutFadeSeconds` (5 ms), before stealing; a note never
  chokes the voices it starts itself. The CORE does this inside
  `Instrument::noteOn`; qbx carries the attribute through `add-zone` /
  `set-zone` (any zone attribute of the core's table), shows and edits it as
  the zone view's "Choke" knob (0 shown as "Off"), and gates the cut through
  an app render in `qxa.sampler_choke_render`. This is how a closed hat cuts
  an open one.

`twProcessContext::position` is the core's timeline frame; `tempoBpm` (when
`twCtxTempo` is set) goes to `nd::Instrument::setTempo` per chunk, for the
resample tempo modes.

**Stretch (Q4).** `twSamplerSample::timeScale()` is the buffer's length over
the length of the source the layer's positions were set on; the core scales a
`stretch` zone's start, end, loop points and velToStart skip by it at note-on
(nassau-digital DESIGN §13, settled 2026-11-02, option A). `twSamplerStretch`
makes such a buffer: the whole source through `twPagedVocoder::warpOffline`
(fft 2048, hop 512, pitch ratio 1, onsets as keyframes) into llround(frames ·
s) frames with timeScale s; `twSamplerStretchFactor` computes s from the song
tempo, `beats` and the loop clamped as the core clamps it. Both run on the
app's generation worker, never in `process()`.

`tailFrames()` is the longest amp release in the program, extended to the
longest installed sample when the program has a one-shot zone (which plays to
the sample's end whatever the note-off says); it sizes the processor's
pre-roll, capped at 4 s by the processor.

## Gates

- `sampler_test` (tw303a/sampler/tests): registration by call (A), the
  capability (B), the generator rows (C), installs through applyToInstances
  read by `process()` (D: silent before frame 1000, the sample after it within
  the interpolator's passband ripple — measured 7.8e-4 on a 0.5-amplitude
  440 Hz sine — and `twSamplerHostStats` reporting the program serial, the
  routed mask and the sample count `process()` ran on), a voice keeping its
  generation (E), installs racing renders (F), and the blob (G).
- `sampler_slot_test` (main/testkit): Q0.4 and Q0.q2 on a real slot.
- `qxa.sampler_q0_engine_seam`: Q0.3, Q0.q2 and Q0.q4 through the app.
- `qxa.sampler_q1_verbs`, `qxa.sampler_q1_persist`,
  `qxa.sampler_q1_newer_program`, `qxa.sampler_q1_zone_id`:
  `twSamplerProgramModel` through the Q1 verbs and the project file (see
  `main/objects/sampler/CONTRACT.md`); `sampler_q1_zone_id` also gates the
  overlay-range refusals and the save and reload of a program at
  `nextId` 1000000.
- `sampler_test` H (Q8): nine stereo buses reported; a zone on aux 1 routed
  is exactly silent on main and its tap page is memcmp-equal to the zone's
  unrouted main render; a voice whose note-on lies in the pre-roll sounds on
  aux 1, not main; unrouted again it is back on main from the page's first
  frame.
- `qxa.sampler_q8_reference`, `qxa.sampler_q8_outputs`, `qxa.sampler_q8_duck`
  (QBX-273): GATES Q8.1–Q8.3 through return tracks and a keyed duck — see
  proposal 56 §11, "Q8 as built".
- `qxa.sampler_q4_stretch`, `qxa.sampler_q4_generations` (QBX-268):
  `twSamplerStretch` and the time scale through the app (period 1200.0000 ms
  at 100 BPM, pitch within 0.7 cent; loop points scaled: 900.0000 ms;
  goldens across processes) — see `main/objects/sampler/CONTRACT.md`.
- `qxa.sampler_choke_render` (QBX-352): choke GROUPS through the app — the
  zone view's Choke knob puts two zones in one group and the closed hat cuts
  the open one.
- `qxa.sampler_note_choke_render` (QBX-355): the `NoteChoke` EVENT through
  the app — a stored `notechoke` on key 60 cuts a 2 s-release tail within
  the 240-frame choke fade (the fade window at 0.136, about A/sqrt(3); exact
  zeros from frame 48240), a stored `noteoff` at the same tick rings through
  the release (0.975 A, then 0.499 A, then exactly 0 after it), and a
  `notechoke` on key -1 cuts two keys at once.

## Known limits (recorded, not hidden)

- The core reads every layer through a band-limiting interpolator (a
  Kaiser-windowed sinc, cutoff 0.45 fs) even at the root pitch, so a render is
  the sample only to the filter's passband ripple, and material near Nyquist
  comes out filtered. The gates compare against renders or within a measured
  tolerance for that reason, never "sample for sample".
- A `NoteChoke` EVENT cuts over the core's fixed choke fade
  (`nd::Instrument::kCutFadeSeconds`, 5 ms); its length is not a parameter.
  Like `NoteOff`, it reaches the core as a key only (an `nd::Event` has no
  channel), so it cuts every voice of that key the instance holds. (Until
  QBX-355 a `NoteChoke` released instead of cutting; that is no longer so.)
