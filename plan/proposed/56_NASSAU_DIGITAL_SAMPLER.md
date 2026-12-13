# Proposal 56 — NassauDigital: the sampler as a native instrument (track Q)

Status: proposed. Owner: unassigned. Ticket: QBX-240.
Touches: a new engine module `tw303a/sampler/`, a locator for the core
(`smaragd/cmake/NassauDigital.cmake`, no submodule), a new app slice `main/objects/sampler/`,
a new UI slice `main/samplerui/`, and small seams in `tw303a/plugins/`
(registry, slot processor), `main/objects/track/` (SPluginSlot),
`main/shell/` (run barrier, recorder), `main/pluginui/` (editor routing),
`tw303a/render/` (a memory writer), `tools/check_layering.py`, `ci/`,
`_env.sh` and `docs/ACTIONS.md`.

Prior art: proposal 37 (instruments, the event feed, the generator rows, the
run barrier, §5.4 multi-output), proposal 21 (the live lane), proposal 27 (the
vocoder and the onsets aspect), proposal 05/09 (live assets, arrangements),
proposal 53 (the record planner), proposal 08 (plugin hosting, the slot
processor, `setFactory`).

Depends on, outside this repository: **tweggen/nassau-digital**, whose
`docs/DESIGN.md` is the specification of the instrument and whose
`docs/GATES.md` is the schedule. Track Q of that schedule (Q0–Q8) is this
proposal's milestone list, one to one. Its `docs/REVIEW.md` is an independent
review whose file:line references into this tree date from 2026-10-26; every
one this proposal relies on was re-checked, and §10 lists the ones that turned
out wrong.

---

## Reading list, before any milestone

1. nassau-digital `docs/DESIGN.md`, all of it; §6.1, §6.2, §7, §9 above all.
   Where this proposal and DESIGN.md disagree about the INSTRUMENT, DESIGN.md
   wins. Where they disagree about QBX, this proposal is the one that read the
   code, and §10 says where.
2. nassau-digital `docs/GATES.md`, track Q, and the house rules R1–R11.
3. `smaragd/tw303a/plugins/CONTRACT.md` invariants 1, 15, 16 (the generator
   rows), 34, 38, 40, 42, 45, 46; `include/tw/plugins/twplugin.h`;
   `include/tw/plugins/twpluginslotproc.h`.
4. `docs/contracts/FREEZE_PROTOCOL.md`, "The run barrier".
5. `smaragd/main/objects/recplan/CONTRACT.md` (why `place-sampler-recording`
   is NOT a `PassVerbs` implementation, §4.10).
6. `smaragd/tw303a/playback/CONTRACT.md` invariants 11, 15, 16, 18 (the live
   lane and its rate refusal).
7. `smaragd/tw303a/sources/CONTRACT.md` (the vocoder's streaming mode,
   `viewAtRate`, the growing source) and `include/tw/sources/twpagedvocoder.h`.
8. `tools/check_layering.py`, `DEPS`, `APP_DEPS`, `APP_ENG`.

---

## 1. Problem

NassauDigital is the Nassau family's sampler: a dependency-free core (program
model, its XML format, the voice DSP; no Qt, no IPlug2, no SDK) in
tweggen/nassau-digital, whose **first front end is native in Smaragd**, as an
instrument of qbx's own `tw` format (DESIGN.md, "Where it lives",
**decided** 2026-10-26). Everything around a sampler already exists in qbx —
assets, recording, the stretch vocoder, undoable actions, `.qxa` scripts and
headless tests — and none of it can reach an instrument today:

* **The plugin ABI cannot carry a program or PCM.** `twPlugin` is
  prepare / process / reset / parameters / an opaque state blob
  (`smaragd/tw303a/plugins/include/tw/plugins/twplugin.h:44-69`), and it has
  no generic extension query; its only promise is that "format-specific
  behavior … lives behind capability-queried extension interfaces"
  (`twplugin.h:38-39`). Pushing samples through `loadState()` would put them
  into the project file: the slot keeps the blob verbatim
  (`smaragd/main/objects/track/include/app/objects/track/spluginslot.h:283`)
  and base64-writes it into the `.qxp` on every save
  (`smaragd/main/objects/track/src/spluginslot.cpp:385-389`).
* **A built-in instrument is minted by uid, by `tw_plugins` itself, with no
  handle to anything** (`smaragd/tw303a/plugins/src/twpluginregistry.cc:704-709`),
  and discovery is symbol-referenced by contract
  (`smaragd/tw303a/plugins/CONTRACT.md:62-65`). A sampler module that subclasses
  `twPlugin` must depend on `tw_plugins`, so `tw_plugins` cannot name it back.
* **Renders must stay byte-identical** while new audio for a layer arrives
  (a tempo change, an edited asset, finished onset analysis). Every instrument
  page is a pure function of position and feed
  (`docs/contracts/FREEZE_PROTOCOL.md:116-119`); a sample that changes under a
  render would make a render of two generations.
* **qbx has no sibling-repository dependency.** It has git submodules, but
  only third-party header SDKs (`.gitmodules`: `third_party/clap`,
  `third_party/vst3_pluginterfaces`). A Nassau core qbx compiles is new, for
  the build, for CI and for nassau-suite's release pinning; §4.1 takes it the
  way the plugin repos take nassau-plugin-sdk, by a locator, not a submodule.

This proposal designs the qbx side so that track Q can be built gate by gate,
each gate one qbx PR held to `./ci/gates.sh` as well as to its ACs.

---

## 2. What exists, re-verified on 2026-10-26

| Fact | Where |
|---|---|
| The built-in 303 is a `twPlugin` subclass linked into `tw_plugins`, mono out | `smaragd/tw303a/plugins/src/twnativeinstrument.cc:111-116` |
| Its state blob is parameters only, never the voice | `twnativeinstrument.cc:222-238` |
| The registry appends the built-ins and mints them by uid | `twpluginregistry.cc:292-332`, `:704-709` |
| Aux output buses are discovered, not routed | `twplugin.h:113-130`; `plugins/CONTRACT.md:511-517` (inv. 34) |
| The slot processor hands a generator **one** output bus, whatever the plugin reports | `smaragd/tw303a/plugins/src/twpluginslotproc.cc:968` |
| `render()` holds the processor's `mutex_` for the whole call | `twpluginslotproc.cc:1027`; `twpluginslotproc.h:392` |
| A rebuild re-instantiates every instance from the factory | `twpluginslotproc.cc:392-430`; `setFactory`, `twpluginslotproc.h:154` |
| The app reaches the live instance(s) only by raw pointer, outside `mutex_` | `twpluginslotproc.h:262-263` |
| The slot builds its factory from the registry, one fresh instance per call | `spluginslot.cpp:112-119`; `spluginslot.h:271` |
| "Stale this slot and everything above it" is one call | `spluginslot.h:170` (`notifyPluginEdited`) |
| A slot already serializes `SLink` children (none today) | `spluginslot.cpp:391-395` |
| The generator rows: 0→2 is `DirectGen` on 2 channels, `GenFold` on 1, **Unsupported** on more than 2 | `plugins/CONTRACT.md:255-262` |
| A non-contiguous generator page is reset + chase + pre-roll | `plugins/CONTRACT.md:570-594` (inv. 40) |
| The tempo reaches a plugin per chunk in `twProcessContext` | `twpluginslotproc.cc:955-962` |
| The run barrier: forget continuity, then invalidate to the end, main thread | `docs/contracts/FREEZE_PROTOCOL.md:129-137`; `smaragd/main/shell/src/sapplication.cpp:1139-1161` |
| An offline render starts the barrier before the session thread | `sapplication.cpp:1194-1206` |
| The `render` verb waits for a render by **sleeping on the main thread** | `smaragd/main/actions/src/srenderaction.cpp:143-151` |
| `arrangementChanged` fires after every applied action | `smaragd/main/model/include/app/model/sproject.h:280-284` |
| Per-component content epoch, lock-free | `smaragd/tw303a/graph/include/tw/graph/twcomponent.h:483-492` |
| An asset is a registered body; placements link the body itself | `sproject.h:230-247` |
| Object ids are pointer values, rewritten on every save; links resolve by id within one file | `smaragd/main/model/src/sobject.cpp:133`; `smaragd/main/persistence/src/sprojectloader.cpp:154-164` |
| There is no verb that renames an asset | `docs/ACTIONS.md` (no `rename-asset`; asset verbs at :229, :288, :299) |
| The cycle guard for placements | `smaragd/main/model/include/app/model/sarrangements.h:62-77` |
| A freeze cycle answers silence | `docs/contracts/FREEZE_PROTOCOL.md:38-40` |
| A track has ONE input: audio, MIDI or keyboard | `docs/ACTIONS.md:360` (`set-track-input`); `smaragd/main/shell/src/saudiorecorder.cpp:65-70` |
| The recorder submits `place-recording` per armed lane at stop | `saudiorecorder.cpp:893-933` |
| The record planner is a LANE planner behind `PassVerbs` | `smaragd/main/objects/recplan/CONTRACT.md:1-7`, `:46-60` |
| A growing take is not reproducible; stop hands over with one copy | `smaragd/tw303a/sources/CONTRACT.md:159-162`, `:168-172` |
| The live lane: device block, fallback 1024 | `smaragd/main/shell/src/slivemonitor.cpp:705-706` |
| A lane exists iff armed ∪ monitor ∪ metronome | `smaragd/main/shell/CONTRACT.md:812-813` |
| The live lane refuses device rate ≠ project rate | `smaragd/tw303a/playback/CONTRACT.md:245-252` |
| The live event source has exactly one reader | `smaragd/tw303a/devices/include/tw/devices/twliveeventsource.h:72-77`; `plugins/CONTRACT.md:977-979` |
| …and the MIDI input already fans out to up to 8 private sinks | `smaragd/tw303a/devices/include/tw/devices/midi_in_fanout.h:39-66` |
| The vocoder takes onset keyframes; it is bit-exact under partition | `smaragd/tw303a/sources/include/tw/sources/twpagedvocoder.h:110-112`, `:115-121` |
| The vocoder is never on the RT path | `sources/CONTRACT.md:23-31`, `:80-83` |
| `tw_plugins` may depend on core, graph, events only | `tools/check_layering.py:48` |
| `objects/midi`'s rank and edges | `tools/check_layering.py:142`; `smaragd/main/objects/midi/CONTRACT.md:13-17` |
| The CLAP submodule's optional build, and the sentinel `ensure_submodules` checks | `smaragd/tw303a/CMakeLists.txt:239-294`; `_env.sh:426-427` |
| CI checks out submodules recursively in the build job | `.github/workflows/ci.yml:37-43` |

---

## 3. Decisions

### 3.1 Already decided by the author (DESIGN.md, 2026-10-26)

These are inputs. This proposal does not reopen them; where qbx makes one
costlier than DESIGN.md says, §10 and §9 say so.

| # | Decision | DESIGN.md |
|---|---|---|
| A1 | A dependency-free core in nassau-digital; the first front end native in qbx, as a `tw`-format instrument | "Where it lives" |
| A2 | ~~The core is a git submodule of qbx~~ — **superseded 2026-10-26 by the author (Q-3, answered):** the core is pinned **once, as a top-level nassau-suite submodule**, like nassau-plugin-sdk; qbx finds it through a locator (explicit `NASSAU_DIGITAL_DIR`, sibling `../nassau-digital`, pinned fetch) and carries **no** nested submodule | §9.2, as amended; §11 |
| A3 | Programs are model data, not a state blob: the slot's state holds a **reference**, the program lives in the model | §9.1, §9.2 |
| A4 | **One XML grammar, owned by the core**; qbx hands it the element subtree as text | §9.2, §12 |
| A5 | `.qxa` verbs with the same syntax; the command field takes the XML itself, no shorthand | §9.3 |
| A6 | Addressing by `trackPath` + slot, as the plugin verbs do, and a zone or layer by its stable id; `zone="all"` for the ALL scope | §9.3, §13 "settled" |
| A7 | Generations: installing one is a state change; renders pin them at the run barrier and an offline render waits there; "next note" is the live lane's rule only | §6.1 |
| A8 | Live asset links **from the start**, re-rendered only when that asset's own content epoch moved, debounced; self-reference refused | §6, §6.2 |
| A9 | Tempo modes by **stretch** (qbx's `twPagedVocoder`) **and** resample, both from the start; stretch is rendered ahead into a new generation, again on a tempo change and on onset-analysis completion | §5 |
| A10 | Recording goes through qbx's recording; `place-sampler-recording` lands the take in the instrument; playable at stop; Pad/Key landing rules | §7 |
| A11 | Views Key (default), Pad, Map, Zone; a per-user default; the instance's view is saved with it | §7 |
| A12 | Hand selection reads its own tap of the device input, not the engine's event feed | §7 |
| A13 | The live lane is the live path, under its conditions (armed or monitoring, device rate = project rate, device block) | §9.4 |
| A14 | Main + 8 stereo aux outputs; an unrouted aux falls back to main; return tracks and sidechain inputs are **a qbx proposal of their own, built first** — proposal 55 | §3.1 |
| A15 | Round-robin by note position, stateless; a strict cycle only if that does not satisfy | §2.2 |
| A16 | Polyphony 8…256 in powers of two, default 32, allocated at prepare | §4.5 |
| A17 | Stereo out, deterministic like the 303 | §9.3 |

### 3.2 Proposed here

| # | Proposal | Why |
|---|---|---|
| B1 | The core is **required**: when the locator finds it nowhere (no explicit dir, no sibling, fetch off or failing), configure fails with the command that fixes it, instead of degrading like CLAP | A sampler that silently vanishes from a build would take its `.qxa` cases with it and pass CI testing less than it claims, which is exactly what `ci.yml:39-42` warns about for CLAP |
| B2 | `tw/sampler` registers the instrument through a **new explicit registration call** into `twPluginRegistry`, made by the composition root (`SApplication`) and by tests; never a static initializer | The registry cannot name a module that depends on it (§1); inv. 1 forbids static-init self-registration, not an explicit call |
| B3 | Every mutation of a live sampler instance goes through **one new processor entry point that runs under `mutex_`** and bumps the param epoch, plus an **instance initializer** the slot applies to every instance its factory makes | The only reach the app has today is a raw pointer outside the lock (`twpluginslotproc.h:262-263`), and a rebuild discards every instance (`twpluginslotproc.cc:392-394`), so a snapshot pushed once would be lost on the next channel-count change |
| B4 | The program model object is an `SObject` child of the `SPluginSlot`, serialized through the slot's existing `SLink`-children loop; an asset-backed layer is an `SLink` to the asset body | A3 and DESIGN §9.2's "an ordinary link to the asset"; the loader resolves `SLink` by object id within the file, so a link survives a rename where a name would not |
| B5 | ~~`objects/sampler` depends on `objects/track` (for `SPluginSlot`)~~ — **superseded 2026-10-27 by the author (Q-6, answered):** `objects/sampler` keeps the rank of `objects/midi` and has **no** edge to `objects/track`; the **shell** installs the slot's instance initializer as a hook (see *Layering* below). Nothing below the UI depends on `objects/sampler`; a new UI slice `samplerui` holds the editor | §4.4; DESIGN's "rank of objects/midi" cannot hold as stated, see Q-6 |
| B6 | The verbs take `slotIndex`, the attribute `set-plugin-param` already uses (`docs/ACTIONS.md:353`), not DESIGN's `slot` — **confirmed 2026-10-27 (Q-5, answered)**; DESIGN §9.3 and GATES Q1.1 now say `slotIndex` (nassau-digital#15) | A6 says "the way the plugin verbs already do"; see Q-5 |
| B7 | The sampler reports **one** output bus until Q8, and its aux buses only once proposal 55's host passes every bus | The host hands a generator one bus (`twpluginslotproc.cc:968`); a plugin that reports nine and writes `outBuses[1]` reads past the array |
| B8 | The offline-render wait at the barrier is a **synchronous settle on the main thread**, bounded and logged: wait for each outstanding generation job, install its result, then start | The `render` verb sleeps on the main thread (`srenderaction.cpp:143-151`), so a wait that needed the event loop to install a generation would deadlock every scripted render |
| B9 | An asset is rendered to a sample by a bounce of its root component on a worker, through the page scheduler, into memory — the `SFeelFlowTrackBounce` precedent (`smaragd/main/objects/track/src/sfeelflowbounce.cpp:200`) with a memory writer that lives in `tw/render` | The app may not include `tw/sinks` (`smaragd/tw303a/render/include/tw/render/render_session.h:31-36`), so the writer cannot live in the app |
| B10 | The round-robin "same page" of DESIGN §2.2 is the qbx page grid, `twOutputPage::FRAME_CAPACITY` frames from frame 0, read from `twProcessContext::position` | The core sees 4096-frame chunks (`twpluginslotproc.h` `kChunkFrames`), never a page; the cell has to be a constant both sides agree on |

---

## 4. Design

### 4.1 Finding the core, the build and CI

**One pin, in nassau-suite (A2, the author's decision of 2026-10-26).** A
Nassau repo that other Nassau repos consume is pinned **once**, as a top-level
submodule of nassau-suite, exactly as nassau-plugin-sdk is, and never as a
nested submodule of a consumer: a second pin is a second answer to "which core
shipped?", and nassau-suite's `ci/release.sh` reads only its own `.gitmodules`,
so a nested pin would also go untagged. nassau-digital and the shared
`nassau-dsp` it uses from core gate C5 on are therefore both suite submodules
(nassau-dsp joins in nassau-suite#33; nassau-digital joins with Q0). qbx has
**no** `.gitmodules` entry for either.

**The locator.** `smaragd/cmake/NassauDigital.cmake` is a verbatim copy of a
canonical locator kept in nassau-digital (`cmake/bootstrap/`, as nassau-dsp
keeps `cmake/bootstrap/NassauDSP.cmake` and nassau-plugin-sdk keeps
`NassauSDK.cmake`). It resolves, in one order:

1. an explicit `-DNASSAU_DIGITAL_DIR=` — what the nassau-suite superbuild
   passes, so a release builds exactly the pinned core;
2. a sibling checkout `../nassau-digital` beside the qbx checkout (the
   workspace layout, and what an IDE opened on the workspace sees);
   *(Q0: "beside the checkout" needed a variable — §11.1.)*
3. a FetchContent of `NASSAU_DIGITAL_GIT_REF`, a **commit or tag, never a
   branch**, pinned in `smaragd/tw303a/CMakeLists.txt`, so a bare clone of qbx
   and qbx's own CI still build. The repo is public; no token.

Every configure logs the route taken and the commit built ("report the
outcome, not the option"). Inside the core, nassau-dsp is found the same way
by the core's own `cmake/NassauDSP.cmake`; the suite passes
`-DNASSAU_DSP_DIR` to qbx as well, so the core and nassau-analogue are built
against the one pinned nassau-dsp.

**CMake.** The core builds as a plain static library from its own
`CMakeLists.txt`, added from `smaragd/tw303a/CMakeLists.txt` with
`add_subdirectory(${NASSAU_DIGITAL_DIR} nassau-digital EXCLUDE_FROM_ALL)` once
the locator has resolved it. The core's own test and CI targets are not built
inside qbx (the core adds them only as the top-level project). If the locator
finds nothing, configure stops with `FATAL_ERROR` naming the clone command
(B1) — the opposite of the CLAP block's `WARNING`
(`tw303a/CMakeLists.txt:294`), on purpose.

The core target is linked **PRIVATE** into `tw_sampler` only, the discipline
the CLAP block states for its headers (`tw303a/CMakeLists.txt:234-237`): no
other module, and no app module, may see a core header. Two consequences:
`check_layering.py` needs no rule for the core's include paths, because only
`tw/sampler` can compile them; and the app talks to the core only through
`tw/sampler`'s public headers.

Compile flags: the core is built with qbx's flags, and R7 forbids
`-ffast-math` and `-march=native`; qbx sets neither (checked:
`smaragd/CMakeLists.txt`, `tw303a/CMakeLists.txt`, `main/CMakeLists.txt`).
A future qbx flag change that adds either would break R7 silently for the core,
so `tw_sampler`'s block asserts their absence at configure time.

**`_env.sh` and CI.** Nothing changes in `ensure_submodules`
(`_env.sh:426-427`): there is no new submodule. qbx's CI takes route 3, the
pinned fetch, so the build job needs network access to github.com, which it
already has for its checkout; nassau-digital and nassau-dsp are public. The
static job is unaffected: `check_layering.py` walks only
`smaragd/tw303a/<module>` and `smaragd/main/<module>`.

**A core bump is its own qbx PR**, `chore`-sized: it moves
`NASSAU_DIGITAL_GIT_REF`, and is gated by the full suite. A bump that changes
sound changes the sampler's goldens, and the PR says which and why; a bump that
changes no sampler golden is evidence it changed no sound. For a release, the
**suite's** pin is the authority, and a suite pin bump of nassau-digital is the
release-side counterpart.

**nassau-suite.** The suite adds `nassau-digital` to its `.gitmodules` with
Q0 and passes `-DNASSAU_DIGITAL_DIR` and `-DNASSAU_DSP_DIR` to qbx's
ExternalProject. `ci/release.sh` then tags nassau-digital and nassau-dsp at the
commits the suite pins, with no change to the script (Q-3, answered). One
honest consequence: qbx's own `NASSAU_DIGITAL_GIT_REF` (what a bare clone
builds) and the suite's pin are two different numbers, as qbx's and the
suite's SDK refs are today; the suite build never uses qbx's, and the
configure log says which commit was built.

### 4.2 `tw/sampler` — the engine module

```
tw/sampler   deps: core, graph, events, plugins, sources   (+ the core, PRIVATE)
```

* **`plugins`**: `twSamplerInstrument` is a `twPlugin`. **`sources`**: the
  stretch renderer runs `twPagedVocoder` (§4.8). **`events`**: arrives anyway
  through `plugins`, named for clarity. No `pages`, no `mix`, no `playback`.
  Nothing depends on `tw/sampler` except the app layer and its tests, so the DAG
  stays acyclic.
* `check_layering.py`: `DEPS['sampler'] = ['core', 'graph', 'events',
  'plugins', 'sources']`, with a comment in the house style naming this
  proposal. The `TW_INCLUDE` pattern (`check_layering.py:92`) already matches
  `tw/sampler/…`.
* `tw303a/CMakeLists.txt`: `tw_module(sampler …)`, the core linked PRIVATE,
  `tw_sampler` added to the umbrella `tw303a` target (`:1042-1043`), and a
  `tw_module_test(sampler_test …)`.

**Public headers** (`tw/sampler/…`), all Qt-free (THREADING.md rule 1):

* `twsamplerhost.h` — the extension interface of DESIGN §9.1, reached by
  `dynamic_cast<twSamplerHost *>( twPlugin * )`. There is no generic query in
  `twPlugin`, and adding one for a single consumer would widen the narrow
  interface for nothing; a cast is the honest spelling of "capability-queried"
  until a second extension exists.

  ```cpp
  class twSamplerHost {
  public:
      virtual void setProgram( std::shared_ptr<const twSamplerProgram> ) = 0;
      virtual void setSample( std::uint32_t layerId,
                              std::shared_ptr<const twSamplerSample> ) = 0;
      virtual void setRoutedOutputs( std::uint32_t mask ) = 0;   // bit k = aux k+1
      virtual void collectRetired() = 0;   // drop retired snapshots; NOT the audio thread
      // (Q0: returns int, and a fifth, stats(), was added — §11.3.)
  protected:
      ~twSamplerHost() = default;
  };
  ```

  All four are called only from inside the processor's new locked entry point
  (§4.3), so `process()` reads the snapshots without a lock of its own (R3).
  `twSamplerSample` is DESIGN §2's immutable PCM: planar float, 1 or 2
  channels, its own sample rate, frames, and its **generation**.
* `twsamplerregistry.h` — `void registerNassauDigital( twPluginRegistry & )`,
  the B2 entry point.
* `twsamplerstretch.h` — `renderStretched( const twSamplerSample &src, double
  stretch, const uint64_t *onsets, size_t n ) → shared_ptr<const
  twSamplerSample>`, worker threads only.

**The descriptor.** `format="tw"`, `uid="tw.native.nassaudigital"` (GATES Q0.1),
`io = {0, 2}`, `isInstrument`, `acceptsNotes`, one event port in, no event out,
`nOutBuses = 1`, `outBusChannels = {2}` until Q8 (B7). The display name is a
product string and comes from the core or a constant in `tw/sampler`, never a
`"Smaragd"` literal (`tools/check_product_name.py` job 1).

**The registration seam (B2).** `twPluginRegistry` gains
`registerBuiltin( const twPluginDescriptor &, std::function<std::unique_ptr<twPlugin>()> )`.
The pair is kept in a list of its own; `appendBuiltins_nolock()`
(`twpluginregistry.cc:292`) appends those descriptors after the 303 on every
seed and every rescan, and `instantiate()` consults the list before the format
branches (`:704-709`). `SApplication` calls `audio::registerNassauDigital(
audio::pluginRegistry() )` beside its existing registry configuration
(`sapplication.cpp:693`), before the first scan; `sampler_test` calls it
itself. It is symbol-referenced (inv. 1 holds, and `plugins/CONTRACT.md`
records the new seam under it). The probe executable needs nothing: built-ins
are never scanned.

**The state blob (A3).** `saveState()` writes an 8-byte header (`'TWND'`, u16
version, u16 reserved, as the CLAP frame does, inv. 3) and the program-level
parameters (§4.5); never the program, never PCM. *(Q0: no program-level
parameter exists until Q-2 is answered, so the blob is the header alone —
§11.5.)* `loadState()` refuses a newer
version (inv. 3). The program comes from the model through `setProgram`.

**Buses and width.** The instrument always renders stereo (A17). On a
2-channel project the slot takes `DirectGen`, on a 1-channel one `GenFold`
(`plugins/CONTRACT.md:255-258`). On a project wider than 2 channels it is
**Unsupported and transparent**, like every stereo instrument
(`plugins/CONTRACT.md:262`, gated by `qxa.instrument_stereo_render`'s refused
row). DESIGN §9.3 says qbx "spreads them on a wider one"; it does not (Q-7).

**Round-robin (A15, B10).** The core receives the absolute project frame of
each chunk in `twProcessContext::position` (set with `twCtxPosition` on every
freeze, `twpluginslotproc.cc:947-953`). The "same page" of DESIGN §2.2 is the
cell `floor(position / twOutputPage::FRAME_CAPACITY)`; `tw/sampler` passes the
cell size to the core at prepare, so the core never names a qbx type. *(Wrong
against the core as built — it takes no cell size; `tw/sampler` calls
`nd::Instrument::startPage()` on every cell change instead. §11.2.)* Because a
page render always starts at a cell boundary and the pre-roll replays the notes
before it (inv. 40), a page rendered alone and the same page rendered after its
predecessor see the same notes of their cell — the property C3.4 tests in the
core and Q2 re-tests through qbx's real page renders.

**Buffers are never released on the audio path (R3).** A voice keeps the
generation it started with (A7). When `setSample` replaces a buffer a voice
still reads, the instance moves the old `shared_ptr` to a fixed-size retire
list instead of dropping it; `collectRetired()` releases what no voice uses.
*(Q0: the core already parks replaced buffers itself, so `tw/sampler` keeps no
retire list of its own — §11.4.)*
The app calls it from the main thread after every install and from a slow
timer while the slot exists. `process()` never holds the last reference.

### 4.3 The slot seam (`tw/plugins` + `objects/track`)

Two additions, both generic — neither names the sampler:

* `twPluginSlotProcessor::applyToInstances( const std::function<void( twPlugin & )> & )`:
  takes `mutex_`, calls the function on every instance (dual-mono has N,
  `twpluginslotproc.h:262-263`), and calls `bumpParamEpoch_nolock()`. Because
  `render()` holds the same mutex for the whole call (`twpluginslotproc.cc:1027`),
  an install lands **between** two `process()` calls, never inside one, both on
  the frozen path and on the live pump. This is DESIGN §9.1's "swapped under
  the slot processor's mutex".
* `SPluginSlot::setInstanceInitializer( std::function<void( audio::twPlugin & )> )`:
  `makeFactory()` (`spluginslot.cpp:112-119`) wraps the registry call so every
  fresh instance is passed through the initializer before the processor sees
  it. That is what keeps the current program and every current generation
  across `setChannelCount()`, `reloadPlugin()` and a rescan, which all rebuild
  (`twpluginslotproc.cc:392-394`).

An install is then: `applyToInstances(install)` → `notifyPluginEdited()`
(`spluginslot.h:170`), which stales the slot's pages **and** the track's
render path through `audioInvalidated()`; the slot cannot do the second half
itself (`spluginslot.h:240-250`).

### 4.4 `objects/sampler` — the app slice

**Model.** `SSamplerProgram : SObject` wraps one core program, Qt-free inside
(A3: one model). It holds the core's program as the truth and hands
`shared_ptr<const twSamplerProgram>` snapshots to the instance; it owns undo,
links and signals. It is an `SObject` child of the `SPluginSlot` (B4), created
when a NassauDigital slot is inserted and when one is loaded, and installed as
the slot's instance initializer. *(Q1: created by the first edit that succeeds,
not at insert — §11 Q1 item 2.)*

**Persistence (A4).** `SSamplerProgram::serialize` writes its own element with
the core's program element **nested verbatim** inside it, followed by one
`SLink` child per asset-backed layer, each naming the layer id it serves. On
load the loader hands the element over; qbx serializes the nested
`<NassauDigitalProgram>` subtree back to text and gives the core that string.
*(Wrong as built: QDom reorders attributes, so the core's element is stored as
CDATA text — §11 Q1 item 3.)*
qbx never reads a program attribute itself, so unknown attributes and elements
survive by the core's rule (R4, C1.2). It self-registers with `SProjectLoader`
from a static initializer, as `SPluginSlot` does
(`smaragd/main/objects/track/CONTRACT.md:193-195`) — legal in an OBJECT
library (`docs/ARCHITECTURE.md`, "OBJECT is load-bearing").

**Layer sources (DESIGN §6).** A layer's `src` in the core grammar is an opaque
string the core never interprets. qbx writes:

| Source | `src` | Resolution |
|---|---|---|
| A file | `file:<portable path>` | the project's extern-file machinery (`app/model/sfilepathref.h`), so relocation and "collect files" treat it like any sample |
| A recording made in the instrument | `file:<path under the project's recordings folder>` | as a file; see Q-4 |
| A qbx asset | `link:<layer id>` | the `SLink` child carrying that layer id, targeting the asset body (B4) *(as built: `link:<link id>`, an id of the program's own, never reused — §11 Q3 item 1)* |

**Layering (B5) — superseded by the Q-6 answer, 2026-10-27.** The author
kept DESIGN §9.2's rank: `objects/sampler` sits at the rank of
`objects/midi` and does **not** depend on `objects/track`. The block below is
the shape this proposal first argued for and is kept for its reasoning; the
built shape differs in one edge:

* `APP_DEPS['objects/sampler']` drops `objects/track`. The engine edges stay
  (`plugins` still names `twPlugin &` in the initializer the slice provides).
* The **shell**, which may already see both slices, wires the hook: it hands
  the slot an instance initializer that `objects/sampler` provides, so the
  slot calls it on every instance it creates without either slice naming the
  other. Q1 records the exact seam as built, here and in the three CONTRACTs.
  *(Built in Q1: two hooks and a generic slot seam — §11 Q1 item 1.)*

As first proposed:

```
APP_DEPS['objects/sampler'] = {'actions', 'model', 'objects/track', 'persistence'}
APP_ENG ['objects/sampler'] = _ENG_BASE | {'events', 'pages', 'plugins',
                                           'render', 'sampler', 'schedule',
                                           'sidecar', 'sources'}
```

`objects/track` because the slot it configures lives there; `plugins` for
`twPlugin &` in the initializer; `sampler` for `twSamplerHost`; `sources` to
read a file layer through `SObject::getRandomSource()`; `render` + `schedule`
+ `pages` for the asset bounce (B9); `sidecar` to read a source's `onsets`
aspect (§4.8); `events` for the tempo map (beats → frames). It is **not**
added to `objects/track`'s, `objects/midi`'s or `objects/mixer`'s edges: the
track keeps knowing nothing of the sampler, which is the property DESIGN §9.2's
"rank of objects/midi" exists to protect. It is added to `shell` (the run
barrier, the recorder), `samplerui` and `testkit`.

`main/CMakeLists.txt` lists sources explicitly — a new `.cpp` not listed there
is silently not compiled and the build still succeeds — so every milestone adds
its files there in the same change; `app_objects` gains `tw_sampler` beside
`tw_mix tw_plugins tw_sidecar` (`main/CMakeLists.txt:685`).

**`samplerui`** (app_ui, rank of `eventui`/`pluginui`):
`APP_DEPS = {'actions', 'model', 'objects/sampler', 'objects/track',
'pluginui', 'servicesui', 'shell'}`, `APP_ENG = _ENG_BASE | {'devices',
'events', 'plugins'}` — `devices` for its `MidiInFanout` tap (A12),
`servicesui` for the per-user default view's key name in `SOpt` (the reason
`eventui` and `mediabrowser` have that edge). How the FX strip opens it is in
§4.11.

### 4.5 The verbs

Addressed by `trackPath` + `slotIndex` (B6) + a stable `zone` / `layer` id
(A6). `zone="all"` is the ALL scope; `zones="3;7;12"` the selected set. A
leading `+` / `-` on a numeric value is a relative edit (DESIGN §2.1); on an
enum it is **refused**. Every inverse restores **absolute** previous values,
per zone (C1.5). Every refusal is announced with a `TW_LOG` line and mutates
nothing.

| Verb | Milestone | Attributes (beyond the address) | Inverse |
|---|---|---|---|
| `add-zone` | Q1 | the zone's attributes; `id` is assigned from `nextId`, or named explicitly when free and `>= nextId` (QBX-265, the author's answer of 2026-11-01) | `remove-zone` with the full zone |
| `remove-zone` | Q1 | `zone` | `add-zone` restoring the id and every layer |
| `set-zone` | Q1 | `zone` \| `zones` \| `zone="all"`, any zone attribute | `set-zone` per zone, absolute |
| `add-layer` / `remove-layer` | Q1 | `zone`, layer attributes / `layer` | each other |
| `set-layer` | Q1 | `layer`, any layer attribute, `src` (§4.4) | absolute |
| `set-sampler-program` | Q1 | `polyphony`, `level`, `tune`, `busDrive`, … | absolute |
| `select-zones` | Q1 | `zones`, `mode` = `replace`\|`add`\|`toggle` | the previous selection |
| `set-sampler-view` | ~~Q7~~ **Q6** *(moved 2026-11-02, the author: a real undoable verb from Q6 on, which the Q7 editor drives; QBX-272)* | `view` = `key`\|`pad`\|`map`\|`zone`, `padBank`, **`pad`** *(added in Q6: the selected pad)* | absolute |
| `set-sampler-record-input` | Q6 *(added 2026-11-02, QBX-272)* | `input` = `audio:<device>:<mask>` \| `""` (Q-1's record input) | absolute |
| ~~`set-sampler-routing`~~ | ~~Q8~~ | ~~`mask` (DESIGN §3.1)~~ | ~~absolute~~ — **struck 2026-11-03**, see below |
| `place-sampler-recording` | Q6 | `filePath`, `srcOffset`, `length`, `target` = `pad`\|`key` (resolved by the recorder from the view, §4.10), `key` *(as built, QBX-272: both optional; the VERB resolves them from the model at its first apply and remembers them, and the recorder passes neither)* | `remove-layer` / `remove-zone`, whichever it created, or the replaced layer 1 *(as built: one composite with the asset's `remove-asset`, Q-4 — §11 "Q6 as built")* |

`select-zones` is an action because GATES Q1.1 asks that it be undone by one
undo; it changes no sound and bumps nothing.

*Correction (2026-11-03, the author's answer on qbx#340, QBX-273):*
`set-sampler-routing` is **struck**. The return tracks (proposal 55) are the
ONLY writer of the routed mask: the mixer pass derives it from the returns that
name the slot and hands it to the instrument through
`twPlugin::setRoutedOutBuses`. A verb setting the mask explicitly would be a
second writer of the same state with no rule for which one wins.
`twSamplerHost::setRoutedOutputs()` stays as an internal hook (tests, the host
interface), never a verb: called directly it can only NARROW what is heard,
because an aux bit the host gave no bus for has no buffer and the core plays
that zone on main. §11 "Q8 as built" item 1.

Test verbs (testkit): `assert-sampler-program` (structural equality against a
program file or inline XML, and named fields), `assert-sampler-layer`
(`generation`, `rendering` mark, `renders` counter for Q3.2),
`set-sampler-render-gate` (holds a layer's next generation job, the
`set-render-gate` pattern, `smaragd/main/testkit/src/ssidecartestactions.cpp:299`),
and `sampler-hold-keys` (injects held keys into the editor's tap, Q7.2).

Every one gets a row in `docs/ACTIONS.md` in the milestone that adds it, and
the round-trip table in `smaragd/main/testkit/src/action_roundtrip_test.cpp`
(as `place-recording` has, `:352-353`).

### 4.6 Generations, and what a render hears (DESIGN §6.1)

**Install.** Each layer has a generation counter in `SSamplerProgram`. A new
buffer — from a file load, a recording, an asset bounce, a stretch — is
computed on a worker (never Qt), posted to the main thread, and installed by
§4.3's sequence. Installing is a state change (A7): the param epoch moves, the
slot and the track's render path are staled, every page is re-rendered against
one generation.

**The barrier, offline (B8).** `SApplication::beginRun()` already walks every
instrument track on the main thread before any demand
(`sapplication.cpp:1139-1161`). For each NassauDigital slot it now first calls
`ssampler::settleBeforeRun( slot )`, which — **only for an offline render** —
waits on each outstanding generation job of that program (bounded, by default
30 s, overridable like `SMARAGD_RENDER_TIMEOUT_MS`), installs the results
synchronously, and logs

    run barrier: waited <ms> ms for <n> sampler generation(s) on track <path>

which is the line GATES Q2.3 asserts. *(Built: `startRender()` calls
`ssamplerwiring::settleBeforeRender()` just before `beginRun()`, which cannot
refuse — §11 Q2 item 1.)* Then the existing
`forgetContinuity()` + `invalidateRenderPathRange()` runs, in that order. The
walk-not-registry rule of the barrier (`objects/track/CONTRACT.md` inv. 14)
holds: the settle finds its slots through the same walk.

A job that cannot finish inside the bound fails the render with a reason
(`startRender`'s `error`, QBX-145's discipline), never a render of the older
generation pretending to be current.

**Pinned during a render.** While `SAppContext::isRenderingActive()`, an
arriving generation is **queued**, not installed, and the queue is flushed on
the main thread when the render completes. An install mid-render would stale
pages under a running render and give it two generations. *(Built, and not
gated: no scripted render can meet an arrival — §11 Q2 item 7.)*

**Playback start** runs the barrier without the settle: a playback run renders
whatever generation is installed, and a later install invalidates as any edit
does. DESIGN §6.1 asks byte-identity of renders, not of playback.

**Live (rule 4).** On the live lane a voice reads the generation current at its
note-on and keeps it (A7); with §4.3 an install lands between two pump blocks,
so "current at note-on" is well defined.

### 4.7 Live asset links (DESIGN §6.2)

* **Trigger.** `SSamplerProgram` listens to `arrangementChanged`
  (`sproject.h:280-284`) and, for each asset-backed layer, compares the asset
  root component's `contentEpochNow()` (`twcomponent.h:490`) with the epoch its
  current generation was bounced from. Only a moved epoch schedules a bounce,
  debounced (the interval is a measured choice, recorded in the CONTRACT), so
  an unrelated edit costs one integer compare per linked layer. *(Built:
  the compare is of a key — component, epoch, window, rate — and the
  interval is 150 ms; §11 Q3 item 3.)*
* **The bounce (B9).** A worker bounces the asset body's root component over
  its extent through the page scheduler, as `SFeelFlowTrackBounce` bounces a
  track (`sfeelflowbounce.cpp:200`): a `RenderSession` with a scheduler, a
  prune scope limited to the asset's components (`render_session.h:102`), no
  `onPosition` (a bounce must not move the locator), and a memory writer from
  `tw/render` via `setWriterFactory` (`render_session.h:112`). The result is a
  `twSamplerSample` at the project rate with the next generation number. A
  render counter per layer (`assert-sampler-layer renders=`) is what Q3.2 reads.
  *(Built without a RenderSession: the generation job's worker freezes the
  content component's pages, as `SCut::buildCapture_` does — §11 Q3 item 2.)*
* **While it runs**, the layer is marked rendering (DESIGN §6.2) and the old
  generation keeps playing.
* **Self-reference is refused when the link is made.** `set-layer
  src="link:…"` refuses when the asset body reaches the sampler's own track,
  `sarrangements::reaches( body, track )` (`sarrangements.h:62-67`). That walk
  follows `childLinks()` and a plugin chain is deliberately not a child link,
  so it cannot see a cycle that runs **through another sampler** (A's layer
  links asset X, X contains track B, B's sampler links asset Y, Y contains A).
  The refusal therefore also walks sampler links: for every NassauDigital slot
  on a track reached from the body, its asset links are followed too. The
  freeze-cycle silence (`FREEZE_PROTOCOL.md:38-40`) remains the backstop, not
  the guard.
* **Rename.** The link is an `SLink` to the body, resolved by object id inside
  the file (B4), so a rename changes nothing the link holds. But there is no
  rename verb today (§2), and GATES Q3.4 needs one; Q3 adds `rename-asset`
  (`assetName`, `newName`; refuses a name in use; inverse is itself) as a
  generic verb in `objects/mixer`, beside `create-asset`. *(Built as written;
  a reload also needed `load-project` to drop the asset names — §11 Q3 item
  6.)*

### 4.8 Tempo modes (DESIGN §5)

* **resample** is a pitch ratio in the voice (C7): qbx's only part is the tempo
  in `twProcessContext`, which already arrives per chunk
  (`twpluginslotproc.cc:955-962`). No Q gate of its own; Q4's cases cover it in
  passing.
* **stretch** is rendered ahead. For a layer in a tempo mode, the stretch
  factor is `(beats · 60 / bpm) / (frames / rate)`. A worker runs
  `twsamplerstretch` (the vocoder, `twpagedvocoder.h:110-112`, bit-exact under
  partition, `:115-121`) and the result is installed as a new generation (§4.6).
  A new generation is rendered when (a) `set-tempo` changes the tempo — the
  slot already receives the tempo map and bumps on a change
  (`twpluginslotproc.cc:218-226`) — and (b) the source's `onsets` aspect lands.
  The onsets are read from the sidecar store by the source's content hash; with
  none yet, the first generation uses the vocoder's fixed keyframe grid, and the
  analysis completion produces the second (A9). For a file layer the analysis
  is the one `SPlainWave` already enqueues; for a bounced asset or a recording
  `objects/sampler` enqueues the same analyzer on the bounced buffer.
  *(Corrected by the build, §11 "Q4 as built" item 2: a sampler file layer
  has no `SPlainWave`, so `objects/sampler` runs the analysis itself for
  every stretch layer, file or asset, on its own worker, and stores the
  result in the sidecar store.)*
* Both renders feed §4.6, so an offline render after a tempo change waits for
  the stretch at the barrier.

### 4.9 Live play (DESIGN §9.4)

Nothing new in the live lane. The sampler is a generator in slot 0, so it takes
the path every instrument takes: the track armed or monitoring
(`shell/CONTRACT.md:812-813`), the live event source on the pump
(`plugins/CONTRACT.md` inv. 46), the device's block size
(`slivemonitor.cpp:705-706`), and the rate refusal
(`playback/CONTRACT.md:245-252`) when device and project rates differ. The
sampler's own obligations are R3 and a per-block cost small enough not to raise
the latency, which C2.6 budgets. Q5 measures it, headless against the live
lane's bound (as `live_instrument_play.qxa` does, with `midi-in-event` and
`assert-audio-onset afterMidiIn="1"`), and by hand against nassau-analogue.

### 4.10 Recording into the instrument (DESIGN §7)

**Not a `PassVerbs` implementation.** `PassVerbs` is the seam a LANE planner
emits through (`recplan/CONTRACT.md:46-60`); a planner reads a lane snapshot
and lands material among a lane's children. A take that lands in an instrument
has no lane to plan against, so `place-sampler-recording` is a sibling of
`place-recording`, submitted by the recorder at stop, not a planner.

**The flow.** The capture is qbx's: input monitoring, latency compensation and
the capture file are the recorder's. At stop the recorder, for an armed track
whose recording targets a NassauDigital instance, submits
`place-sampler-recording` instead of `place-recording`, inside the same commit
scope (`saudiorecorder.cpp:930`). The verb reads the capture file (the growing
source is not reproducible, `sources/CONTRACT.md:159-162`, so the sample exists
only from stop), creates or replaces the zone / layer by DESIGN §7's rule, and
installs the first generation. The landing rule needs the view and the last key
played; both are model state of `SSamplerProgram` (the last key from the
editor's tap, §4.11), so the verb is deterministic given its attributes.

*Correction, 2026-11-02 (the author's answers to QBX-272; QBX-272 as built,
§11 "Q6 as built"):* the view, the selected pad and its bank, and the record
input are model state of `SSamplerProgram`, saved in its own element and never
in the program. `set-sampler-view` (`view`, `padBank`, `pad`) MOVED FROM Q7
INTO Q6 as a real undoable verb, and `set-sampler-record-input` sets the
record input. The last key played does not come from the editor: it is the
last note-on seen by the instance's own DEVICE MIDI INPUT TAP (the tap Q7.2
uses; the shell's `SSamplerKeyTaps`, which exists without the editor). It is
live and not saved. The verb resolves the landing from that state at its
first apply and keeps its children for the redo.

**Which input.** *(Answered by Q-1, option (a); built in QBX-272: an armed
track whose instance has a record input records into it from that input,
whatever the track's own input is, so the track keeps its MIDI input.)* A track has one input: audio, MIDI or keyboard
(`docs/ACTIONS.md:360`; the audio recorder skips a MIDI-input track,
`saudiorecorder.cpp:65-70`). Playing a sampler live needs a MIDI input on its
track; recording into it needs an audio input. How one instrument gets both is
not something DESIGN.md says (Q-1); until it is answered the milestone can be
built and gated with the recording made on the instrument's own track (audio
input) and played from a sequenced clip.

**Threshold start** (recording begins at the first sound) does not exist in the
recorder (no threshold in `saudiorecorder.cpp` or `tw303a/record`); GATES has
no Q gate for it, so it is out of scope here (§8).

### 4.11 The editor (DESIGN §7, §9.3)

* **Window, not dock.** One editor window per instance, opened from the FX
  strip's edit action. `pluginui` gains a small registry, keyed by uid, of
  "this instrument has an app-side editor"; `samplerui` registers into it from a
  static initializer, and the strip consults it before falling back to the
  native or generic editor. The slot's existing `editorOpen` flag
  (`spluginslot.h:156-157`) persists it, as for native editors.
* **Views** Key (default), Pad, Map, Zone at fixed sizes. The per-user default
  is an `SOpt` key; a switch is `set-sampler-view`, so it is saved with the
  instance (A11).
* **Hand selection (A12)** reads its own `MidiInFanout` sink
  (`midi_in_fanout.h:65`), acquired for the track's MIDI input port while the
  editor is open — a second private ring, so the engine's single-reader live
  source is untouched. Held keys become `select-zones`.
* **The XML command pane (A5)** is an editor with completion of verb and
  attribute names, fed from the verbs' declared attributes; applying is one
  submit, so one undo step. The `trackPath`/`slotIndex` pair is implied inside
  the instance's editor and may be left out.
* **Drag and drop** takes the existing `application/x-smaragd-resource`
  payload (`asset:`, `file:`, `media:`) onto a key, a pad or a zone.
* **Look**: Qt, Smaragd's style (`app/theme`); user-visible text says neither
  Smaragd nor qbx (the product-name rule).

### 4.12 Multiple outputs (DESIGN §3.1)

Q8, after proposal 55 ("return tracks and sidechain inputs") is built. This
proposal designs only the sampler's side: from Q8 the instrument reports nine
output buses (main + 8 stereo aux, B7), the routed mask comes from whatever
proposal 55 makes the model say about which `(track, slot, output)` taps exist,
and `setRoutedOutputs` is called with it through §4.3, as a state change.
~~`set-sampler-routing` is the verb when the mask is set explicitly.~~ *(Struck
2026-11-03: the return tracks are the only writer of the mask — §4.5.)* Everything
about return tracks, their caches, their UI and sidechain inputs is proposal
55's.

---

## 5. Invariants

New, each to be written into the CONTRACT.md of the module it belongs to.

1. **THE CORE IS SEEN BY `tw/sampler` ONLY.** Linked PRIVATE; no other engine
   module and no app module includes a core header.
2. **THE INSTRUMENT IS REGISTERED BY CALL, NEVER BY STATIC INITIALIZER.**
   `registerNassauDigital()` from the composition root and from tests
   (`plugins` inv. 1 extended).
3. **EVERY MUTATION OF A LIVE INSTANCE IS `applyToInstances`**, under the
   processor's mutex, with a param-epoch bump, followed by `notifyPluginEdited()`
   on the main thread. No `twSamplerHost` method is ever called through the bare
   `plugin()` pointer.
4. **A FRESH INSTANCE IS BORN CURRENT.** The slot's instance initializer
   installs the current program and every current generation before the
   processor sees the instance.
5. **`process()` NEVER RELEASES A BUFFER.** Retired snapshots are released by
   `collectRetired()` on the main thread.
6. **INSTALLING A GENERATION IS A STATE CHANGE, AND NONE IS INSTALLED DURING
   AN OFFLINE RENDER.** Arrivals during a render are queued and flushed after it.
7. **AN OFFLINE RENDER STARTS ONLY WHEN NO GENERATION IS OUTSTANDING**, by a
   bounded, logged, synchronous settle at the barrier — or it does not start,
   with a reason.
8. **QBX NEVER PARSES THE PROGRAM.** The core's grammar is stored and handed
   over verbatim; qbx reads and writes the program only through the core.
9. **AN ASSET LINK IS AN `SLink` TO THE BODY, AND THE CYCLE REFUSAL WALKS
   SAMPLER LINKS TOO.**
10. **THE INSTRUMENT REPORTS ONLY THE BUSES THE HOST PASSES.** One until Q8.
11. **THE ROUND-ROBIN CELL IS THE PAGE GRID** (`FRAME_CAPACITY` from frame 0),
    given to the core at prepare.
12. **`objects/track` NEVER DEPENDS ON `objects/sampler`.**

---

## 6. Milestones

One milestone per GATES.md Q gate, each one qbx PR with its own ticket, held to
`./ci/gates.sh` (R1) plus the ACs below. **Qn.k** are GATES.md's ACs, carried in
substance; **Qn.qk** are qbx's own. Every milestone also: keeps
`check_layering.py` clean with the new entries commented; updates the CONTRACT.md
of every module it touches; adds every new verb to `docs/ACTIONS.md` and the
round-trip test; watches each new case fail once against a sabotage before
trusting it; and marks the gate DONE in nassau-digital `docs/GATES.md` with the
measured numbers (R10), in a nassau-digital PR of its own.

### Q0 — Engine module and seam
**Depends on:** core gate **C2** merged in nassau-digital (one voice: pitch,
rate fold, play modes, pan law, determinism, per-voice cost), and C0/C1 before
it. Scope: §4.1, §4.2, §4.3.

* **Q0.1** The core is found by the locator (§4.1; never a submodule of qbx); `tw/sampler` builds it and registers
  `tw.native.nassaudigital` through `registerBuiltin`; `check_layering.py` is
  clean.
* **Q0.2** `twSamplerHost` is reached by capability; `setProgram`, `setSample`
  and `setRoutedOutputs` installed from a test through `applyToInstances` are
  read without a lock in `process()` (`sampler_test`, a direct processor test
  in the style of `plugins_test`).
* **Q0.3** A `.qxa` case inserts the instrument with `insert-plugin format="tw"
  uid="tw.native.nassaudigital"`, plays a note at frame 1000, and the render is
  silent before it and carries the sample's RMS after, matching a golden
  (`assert-file-identical`).
* **Q0.4** The slot's saved state holds the reference only: the project file
  grows by less than 1 KB when a 10 MB sample is added.
* **Q0.q1** Each locator route is exercised at configure: an explicit
  `NASSAU_DIGITAL_DIR`, a sibling checkout, and the pinned fetch each log their
  route and commit; with no checkout and the fetch off, configure stops with
  the clone command in the message; an explicit directory holding no core stops
  rather than falling back.
* **Q0.q2** A `setChannelCount` change (a 2 → 1 channel project) keeps the
  program and samples: the render after it is the `GenFold` of the render
  before it (invariant 4).
* **Q0.q3** New `tw/sampler/CONTRACT.md`; `plugins/CONTRACT.md` records
  `registerBuiltin` under inv. 1 and `applyToInstances` beside inv. 15;
  `objects/track/CONTRACT.md` records the instance initializer.
* **Q0.q4** `assert-instrument-slot mode="DirectGen"` on a stereo project and
  `mode="GenFold"` on a mono one.

### Q1 — Model and verbs
**Depends on:** Q0; core C1 (model, XML, ids, ALL scope, absolute inverses).
Scope: §4.4, §4.5 (the Q1 rows).

* **Q1.1** `objects/sampler` wraps the core's program; `add-zone`, `set-zone`,
  `set-layer` and `select-zones` are actions addressed by `trackPath` +
  `slotIndex` + zone id, each undone exactly by one undo (asserted on the
  program with `assert-sampler-program`).
* **Q1.2** The program is saved in the project and reloads identically
  (structural equality); a program element written by a newer version keeps its
  unknown attributes and elements.
* **Q1.q1** A relative edit on ALL clamps per zone and its undo restores each
  zone's previous absolute value; a relative edit on an enum is refused,
  announced, and mutates nothing.
* **Q1.q2** An id is never reused across an undo of `add-zone` followed by a
  new `add-zone`.
* **Q1.q3** New `objects/sampler/CONTRACT.md`; `APP_DEPS`/`APP_ENG` entries;
  the verbs in `docs/ACTIONS.md` and the round-trip test.

### Q2 — Generations and determinism
**Depends on:** Q1. Scope: §4.6, the round-robin cell (§4.2).

* **Q2.1** Installing a generation stales the track's pages: a render after
  swapping a layer's sample hears the new sample from the first frame.
* **Q2.2** Two renders of one session, with a swap between them, are each
  internally made of one generation (no page of the old sample after a page of
  the new).
* **Q2.3** An offline render started while a layer's render is outstanding
  (`set-sampler-render-gate`) waits at the run barrier — its log line is
  asserted — and its bytes equal a render started after the layer was ready.
* **Q2.q1** A generation that arrives during a render is installed after it:
  the render's bytes equal a render with no arrival.
* **Q2.q2** With round-robin in use, a page rendered alone equals the same page
  rendered after its predecessor (C3.4, through qbx's real page renders; needs
  core C3).
* **Q2.q3** A settle that exceeds its bound refuses the render with a reason a
  case can `assert-log`.

### Q3 — Live asset links (decided: from the start)
**Depends on:** Q2. Scope: §4.7.

* **Q3.1** A layer linked to an asset: an edit of that asset produces a new
  generation, and the next render hears the edit.
* **Q3.2** An action that does not touch the asset produces no re-render of it
  (render counter unchanged).
* **Q3.3** Linking an asset that contains the sampler's own track is refused.
* **Q3.4** Renaming the asset leaves the link intact, across a save and a
  reload (with the new `rename-asset` verb).
* **Q3.q1** A cycle through a second sampler (§4.7) is refused.
* **Q3.q2** `rename-asset` has its own case (refuses a name in use; undo
  restores the name and every placement still plays).

### Q4 — Tempo modes by stretching
**Depends on:** Q2, and **the vocoder**: `twPagedVocoder` in `tw/sources`,
which exists; the dependency is the `tw/sampler → sources` edge, and the
onsets aspect from proposal 27 M1. Scope: §4.8.

* **Q4.1** A 2-beat loop at 120 BPM played at 100 BPM by stretch measures a
  period of 2·60/100 s ± 1 ms with its pitch unchanged ± 5 cents.
* **Q4.2** A tempo change produces a new generation, and so does completion of
  the source's onset analysis (`wait-analysis`); renders after each are
  byte-identical across two runs.
* **Q4.q1** An offline render issued straight after `set-tempo` waits for the
  stretch at the barrier (Q2.3's mechanism).

### Q5 — Live play
**Depends on:** Q0 (and the live lane, which exists). Scope: §4.9.

* **Q5.1** Headless: an armed track, an injected live NoteOn (`midi-in-event`);
  the onset lies within the live lane's block-plus-lead bound
  (`assert-audio-onset afterMidiIn="1"`), and the lane reports no ownership
  refusal (`assert-render-policy liveOwnedRefusals="0"`). `RUN_SERIAL`, like
  `live_instrument_play`.
* **Q5.2** **Hand check by the author**, on the Windows 11 machine with the USB
  keyboard: the sampler's live onset, measured the same way as
  nassau-analogue's on the same device and buffer size, is within one device
  block of it. Recorded in GATES.md with both numbers. Not an agent's to
  perform or to claim.
* **Q5.q1** A generation installed while a live voice sounds does not change
  that voice; the next note plays the new one (DESIGN §6.1 rule 4).
* *As built (§11 "Q5 as built"): the bound is 7168 frames (the author's
  answer of 2026-11-03); the
  sampler is also measured against a reference instrument from the same
  note; the ownership half is asserted with the transport running, where it
  can fail. The Q5.2 procedure is item 6 there.*

### Q6 — Recording into the instrument
**Depends on:** Q1, Q2; and an answer to Q-1 for the dual-input case. Scope:
§4.10.

* **Q6.1** `record-start` → stop → `place-sampler-recording`: the next note
  plays the recording at its RMS ± 2 %; one undo removes it.
* **Q6.2** Where it lands: Pad view → the selected pad's key; Key view on an
  empty program → a zone over the whole keyboard; Key view on a program with
  zones → a one-key zone on the last key played. One case each.
* **Q6.q1** The recorder submits `place-sampler-recording` in the same commit
  scope as any `place-recording` of the same press (one undo for the press).
* *Built in QBX-272, 2026-11-02 (§11 "Q6 as built"); `set-sampler-view` moved
  here from Q7.*

### Q7 — Editor
**Depends on:** Q1 (Q6 for the recording affordances). Scope: §4.11.

* **Q7.1** Key, Pad, Map and Zone views open at their fixed sizes; the view of
  an instance survives a save and reload; a new instance starts in the per-user
  default view.
* **Q7.2** Holding a key selects its zone, holding two selects both, through a
  tap of the device input (not the engine's event feed); asserted with injected
  MIDI.
* **Q7.3** The XML command pane applies a verb as one undoable action and
  completes verb and attribute names.
* **Q7.4** **Hand check by the author**: every label and value readable in
  every view; a velocity gap shows in the Map view.
* **Q7.q1** New `samplerui/CONTRACT.md`; the editor registry in `pluginui`
  recorded in its CONTRACT; widgets gated off screen through describe/trigger
  seams (the arranger-menu precedent), since no headless gate can look at them.

### Q8 — Multiple outputs in qbx
**Depends on:** **proposal 55 ("return tracks and sidechain inputs") built**,
and core C6. Scope: §4.12.

* **Q8.1** A kick zone on aux 1, aux 1 routed to a return track: the return
  track carries the kick, main does not (goldens of each).
* **Q8.2** A compressor on a bass track keyed from that return track ducks the
  bass while the kick sounds (measured RMS).
* **Q8.3** Unrouting aux 1 sends the kick back to main, and the change is a
  state change: the next render hears it from the first frame.
* **Q8.q1** The descriptor reports nine buses only from this milestone, and the
  host passes all of them (invariant 10).

---

## 7. Risks

* **The core's API does not exist yet.** C1 and C2 are not merged. §4.2 names
  what qbx needs from the core: an immutable program snapshot, edit operations
  returning absolute inverses, parse/write by string, a sample type carrying
  rate and generation, a voice engine taking chunk events, absolute position,
  tempo, routed mask and a round-robin cell size. A mismatch is fixed in
  nassau-digital first, never adapted around in qbx.
* **A bare clone of qbx now needs the network once** to fetch the core at its
  pinned ref (or a sibling checkout). Offline, with neither, configure stops
  with the fix (B1), loudly rather than silently.
* **The settle blocks the main thread** for as long as a stretch or a bounce
  takes. It is bounded and logged; a long asset under a fresh tempo can still
  make an interactive render feel slow to start.
* **Asset bounces cost a full render of the asset** per moved epoch. The
  debounce and the epoch compare bound the frequency, not the size.
* **Memory**: a tempo layer holds a stretched copy per generation in flight;
  retired copies live until `collectRetired()`.
* **The pre-roll.** A sampler voice held across a page start re-renders up to
  4 s of pre-roll per page (inv. 40); long one-shots on a dense map make page
  renders dearer than the 303's.
* **A sibling checkout wins over the pinned ref** for a developer, by design
  (route 2 before 3), so a stale sibling builds stale core code; the configure
  log names the route and commit in use.

---

## 8. Out of scope

* Return tracks, their cache sizing and UI, and sidechain inputs: proposal 55.
* The plugin player and export (DESIGN §10): track P, after Q8.
* Threshold-start recording (DESIGN §7): new recorder work, no Q gate.
* Resonant band-pass and high-pass filters, and a strict round-robin cycle
  (GATES "Later").
* Libraries — base program plus overlay (DESIGN §8): core gate C8; qbx's side
  (a read-only base on disk, greyed orphan edits in the editor) has no Q gate
  and gets one when the author schedules it.
* Programs wider than stereo, or a sampler on a project wider than 2 channels
  (Q-7).
* Plugin delay compensation (37 P9). *(Correction, QBX-416, 2026-12-13: built
  by proposal 60 (`60_PLUGIN_DELAY_COMPENSATION.md`), which reversed 37 P9.
  For the sampler: a bounce of latent content reads its content ahead and
  stores aligned pages (60 M7, D8, gate `latency_sampler_bounce`), and latent
  effects after an instance are aligned like any track's. An instrument's
  note feed is not shifted (60 D10 covers parameter lanes only).)*
  *(Built, QBX-425, 2026-12-13: in the frozen graph a sampler's note feed and
  transport position follow the material, so a folder sampler over latent
  lanes plays with them, round-robin hashed at the material's position (gate
  `latency_note_feed_follows`).)*

---

## 9. Open questions (for the author)

* **Q-1 — Recording and playing one instance. ANSWERED by the author,
  2026-11-01: option (a)**, the instance carries its own record input
  (`audio:<device>:<mask>` on the program), and an armed sampler track with a
  MIDI input records audio into the instrument from it. The question as asked: A track has one input, audio
  or MIDI (`docs/ACTIONS.md:360`). "Speak into the mic, play it on the
  keyboard" needs both on one instrument. Options: (a) the instance carries its
  own record input (an `audio:<device>:<mask>` spelling on the program), and an
  armed sampler track with a MIDI input records audio into the instrument from
  it; (b) a second, audio-input track whose recording is aimed at the sampler
  on another track (`place-sampler-recording` taking a target); (c) a track
  input that may be both. Q6 can be built with the recording on the
  instrument's own audio-input track either way.
* **Q-2 — What is automatable. ANSWERED by the author, 2026-11-01:
  program-level quantities only** (level, tune, bus drives, LFO …) as host
  parameters with fixed, append-only ids; zones are edited with verbs, not
  automated. The question as asked: qbx automates plugin parameters by id
  (`param:` lanes). GATES C5.4 speaks of "automating its drive above 0
  mid-note", which implies zone parameters are automatable — but zones come and
  go, and parameter ids must be append-only (R4). Are only program-level
  quantities (level, tune, bus drives) parameters, or are zone parameters
  exposed under ids derived from the stable zone id?
* **Q-3 — Release tags on nested pins. ANSWERED by the author, 2026-10-26:**
  no nested pins at all. nassau-digital and nassau-dsp become top-level
  nassau-suite submodules, like nassau-plugin-sdk; the suite passes their paths
  to the components; consumers find them by explicit dir, sibling, pinned
  fetch. `ci/release.sh` then tags them unchanged. Applied in A2, B1 and §4.1.
* **Q-4 — "Stored as a project asset". ANSWERED by the author, 2026-11-01:
  both** — the recording is written as a WAV under the project's recordings
  folder AND registered as a qbx asset, so it can also be placed on a lane.
  The question as asked: DESIGN §6 item 2 stores a recording
  "as a project asset". In qbx an asset is a registered body windowing a
  container (`sproject.h:230-236`). This proposal stores the recording as a
  WAV under the project's recordings folder, referenced as an extern file. Is
  that what was meant, or should a recording also be registered as a qbx asset
  (and so be placeable on a lane)?
* **Q-5 — `slot` or `slotIndex`. ANSWERED by the author, 2026-10-27:
  `slotIndex`** (B6 as written; DESIGN and GATES corrected in
  nassau-digital#15). The question as asked: DESIGN §9.3's example and GATES Q1.1 write
  `slot`; the plugin verbs DESIGN cites as the model write `slotIndex`. B6
  takes `slotIndex`; say if `slot` is wanted (accepted as an alias, or
  instead).
* **Q-6 — The slice's rank. ANSWERED by the author, 2026-10-27: keep the
  midi rank**; the shell installs the instance initializer as a hook (B5
  superseded, *Layering* rewritten). The question as asked: DESIGN §9.2 puts `objects/sampler` "at the rank
  of objects/midi" (no edge to `objects/track`). The slot it configures lives in
  `objects/track`, so B5 gives it that one edge and keeps the property that
  matters (the track never depends on the sampler). The alternative — keep the
  midi rank and have the shell install the instance initializer as a hook — is
  possible and costs indirection. Which?
* **Q-7 — Wider than stereo. ANSWERED by the author, 2026-11-01: accepted
  for now**, as for every stereo instrument; out of scope here. The question
  as asked: DESIGN §9.3 says qbx "spreads them on a wider
  one". It does not: 0→2 on more than 2 channels is Unsupported
  (`plugins/CONTRACT.md:262`), for every stereo instrument. Accept that for the
  sampler (out of scope here), or ask for a stereo-to-N spread as qbx work of
  its own?

---

## 10. REVIEW.md, re-verified

Every file:line of nassau-digital `docs/REVIEW.md` this proposal relies on was
checked against this tree on 2026-10-26. They hold, with lines at most a
line or two off. These do not:

| REVIEW.md says | What is true |
|---|---|
| Finding 8c: a 2-output sampler takes "`GenFold` on a mono project, `WideGen` on 6" | `WideGen` is 0→M with **M > C**. Two outputs on six channels is **1 < M < C: Unsupported**, transparent and silent (`plugins/CONTRACT.md:259-262`), gated by `instrument_stereo_render`'s refused row (`:271`). DESIGN §9.3 inherited the error ("spreads them on a wider one") — Q-7 |
| Finding 3: "qbx has no precedent for an external source dependency"; `tw303a/CMakeLists.txt` has no fetch of a sibling repo, "only vcpkg packages" | No sibling-repo dependency, true — but qbx already builds two git submodules from source, `third_party/clap` and `third_party/vst3_pluginterfaces` (`.gitmodules`; `tw303a/CMakeLists.txt:239-251`, `:316`), with CI checking them out recursively (`ci.yml:37-43`) and `_env.sh` fetching them (`:426-449`). §4.1 first followed that precedent; after the author's Q-3 answer it follows the nassau-plugin-sdk one instead (a locator, the suite holds the only pin), and keeps "required, not optional" |
| Finding 4 / G5: the fix is "a `PassVerbs` implementation for the sampler (`place-sampler-recording`)" | `PassVerbs` is the seam a LANE planner emits through, reading a lane snapshot (`recplan/CONTRACT.md:30-60`). A take landing in an instrument has no lane to plan against; `place-sampler-recording` is a sibling verb of `place-recording` submitted by the recorder, not a `PassVerbs` (§4.10) |
| Finding 2: `twSamplerHost` swapped "under the processor mutex", reachable by `dynamic_cast` from the app | True that the app may include `tw/plugins` from `objects/track` (`check_layering.py:383`), but the app has **no way to take that mutex**: `mutex_` is private and `plugin()`/`plugins()` hand out bare pointers (`twpluginslotproc.h:262-263`, `:392`). A new locked entry point is needed (§4.3), and so is an instance initializer, because a rebuild re-instantiates every instance and would drop a pushed snapshot (`twpluginslotproc.cc:392-394`) |
| Finding 9: hand selection "needs a UI tap on the device side" — implying new device work | The tap exists: `MidiInFanout` hands out up to 8 private sinks per port (`midi_in_fanout.h:39-66`). The editor acquires one (§4.11) |
| Not a REVIEW claim but next to it: the ABI's aux buses "reported now so that P9 needs no ABI change" (`plugins` inv. 34) | Reported, yes; but the generator path passes exactly one bus array (`twpluginslotproc.cc:968`), so a plugin reporting more must not write them until the host changes (B7, invariant 10) |

Checked and holding (lines as REVIEW gave them, or within two): `twplugin.h:44-70`
and `:38-39`; `twpluginregistry.cc:707-708`; `twnativeinstrument.cc:116`,
`:222-238`; `spluginslot.h:283`; `spluginslot.cpp:308-312`, `:387-388`;
`check_layering.py:48`, `:142`, `:383`; `plugins/CONTRACT.md:611-619`,
`:921-969`, `:978-979`, `:217-241`, `:255-262`; `shell/CONTRACT.md:812-813`;
`playback/CONTRACT.md:90-109`, `:183-191`, `:192-202`, `:245-253`, `:342-347`; `slivemonitor.cpp:705-706`;
`twliveeventsource.h:72-78`; `recplan/CONTRACT.md:1-7`, `:49-59`;
`wave/CONTRACT.md:105-113`; `sources/CONTRACT.md:18-19`, `:23-31`, `:81-84`,
`:159-163`, `:169-173`, `:231-232`; `twpluginslotproc.cc:954-962`;
`twpagedvocoder.h:110-112`; `sproject.h:280-285`; `FREEZE_PROTOCOL.md:36-39`,
`:116-119`, `:129-140`. The threshold-start absence holds too: neither
`saudiorecorder.cpp` nor `tw303a/record` has a recording threshold.

---

## 11. Corrections from the build

Recorded as the build disproved or refined the text above; the reasoning above
is kept and points here.

### Q0 (QBX-250, 2026-10-27)

1. **"A sibling beside the qbx checkout" needs to be told where the checkout
   is** (§4.1). The canonical locator, like nassau-dsp's, looks for the
   sibling relative to `CMAKE_CURRENT_SOURCE_DIR`, and qbx includes it from
   `smaragd/tw303a/`, two levels below its root, where `../nassau-digital`
   would point INTO qbx. nassau-digital's `cmake/bootstrap/NassauDigital.cmake`
   therefore takes an optional `NASSAU_DIGITAL_SIBLING_ROOT`, which
   `tw303a/CMakeLists.txt` sets to the checkout's root. Consequence worth
   knowing: a qbx worktree under `.claude/worktrees/<slug>` has no sibling at
   that depth and takes the FETCH route; the configure log says so. The
   locator also keeps only an EXPLICIT directory in the cache, unlike
   NassauDSP.cmake, which caches a sibling path and then reports it as
   "explicit" on every later configure.
2. **The round-robin cell is not handed to the core** (§4.2 "Round-robin",
   B10). The core as merged (C3) has no cell size; it has
   `nd::Instrument::startPage()`, "called before the first block of a page".
   `tw/sampler` computes the cell from `twProcessContext::position` exactly as
   B10 says and calls `startPage()` whenever it changes (and after
   `reset()`/`prepare()`), splitting a chunk that straddles a boundary into two
   core blocks. B10's property (a page's choices depend on that page alone)
   holds; invariant 11's "given to the core at prepare" does not describe the
   mechanism. No core change was needed.
3. **`twSamplerHost` has a fifth method, `stats()`, and `collectRetired()`
   returns how many it freed** (§4.2). Q0.2 asks that the installs be "read
   without a lock in `process()`", and a stored value is not evidence of a read:
   `stats()` reports what `process()` itself last ran on (program serial,
   routed mask, installed sample count, active voices), written by `process()`
   as relaxed atomics. It is the one method callable outside
   `applyToInstances`. `twSamplerProgram` and `twSamplerSample` are opaque
   wrappers (a pimpl over `nd::Program` / `nd::Sample`): with the core linked
   PRIVATE (invariant 1), a public header may not name a core type.
4. **The retire list is the core's** (§4.2 "Buffers are never released on the
   audio path"). `nd::Instrument::setSample()` parks a replaced buffer and
   `collectGarbage()` frees it once its use count is 1; `collectRetired()`
   forwards to it. Invariant 5 holds as stated.
5. **No program-level parameters in Q0** (§4.2 "The state blob"). Which
   program quantities become host parameters is Q-2, open; the instrument
   declares none and its blob is the 8-byte header. A saved project with a
   10 MiB sample installed grows by 0 bytes (measured, `sampler_slot_test`).
6. **The render is the sample only to the interpolator's ripple.** The core
   reads every layer through a Kaiser-windowed sinc (cutoff 0.45 fs) even at
   the root pitch, so "the render after the note is the sample" holds for
   band-limited material within the passband ripple (measured 7.8e-4 on a
   0.5-amplitude 440 Hz sine; 1.2e-3 peak on `test_stereo.wav`), and not at all
   near Nyquist. Q0.3 asks for the sample's RMS, which holds (0.49997 / 0.24998
   against the file's 0.49999 / 0.24999); the gates compare renders with
   renders, never "sample for sample".
7. **Q0 needs a test verb §4.5 does not list.** Q0.3 asks a `.qxa` case for
   "the sample's RMS" before the model and its verbs exist (Q1). The test verb
   `sampler-test-install` (testkit) installs a program and one WAV through
   exactly the two §4.3 seams — the slot's instance initializer and
   `applyToInstances` — and writes nothing into the project. It is not undoable
   and not a user verb; Q1's model replaces it as the owner of the program.
8. **`-ffp-contract=off` on the core and on `tw_sampler`** (§4.1 "Compile
   flags"). R7 forbids two flags; byte-identical goldens across x86-64 and
   aarch64 also need FMA contraction off (clang contracts by default), the
   reason `tw_sources` already carries it. The R7 configure assert covers
   `-ffast-math`, `-Ofast`, `/fp:fast`, `-march=native` and `-mcpu=native`.
9. **`tailFrames()`** was not specified: it is the longest amp release in the
   program, extended to the longest installed sample when a zone is one-shot,
   so the pre-roll (capped at 4 s by the processor) reaches back far enough.
10. **`check_layering.py` grants `sources` now; CMake links it in Q4.** §4.2's
    DEPS row is taken as written; the link waits for the first include.
11. **`SPluginSlot::applyToInstances()`** wraps §4.3's two steps
    (`applyToInstances(install)` → `notifyPluginEdited()`) into one call,
    without the second epoch bump `notifyPluginEdited()` would add.


### Q1 (QBX-253, 2026-10-27)

Built: `objects/sampler` (`SSamplerProgram`, the verbs), `tw/sampler`'s
`twSamplerProgramModel`, two shell hooks (`ssamplerwiring.cpp`) and one generic
seam in `SPluginSlot` (model children + a child-adopted hook). The seams as
built, and where the text above did not survive the build:

1. **The seam the Q-6 answer asked for, as built** (§4.4 *Layering*).
   `objects/sampler` has `APP_DEPS = {actions, model, persistence}` (the rank
   of `objects/midi`) and `APP_ENG = base + {plugins, sampler}` — none of the
   asset-bounce, stretch and sidecar edges, which arrive with Q2–Q4. Two
   hooks, both installed by `ssamplerwiring::install()` beside
   `registerNassauDigital()`: `ssampler::setResolver` (trackPath + pathRoot +
   slotIndex → the slot's program, created on first edit) and
   `SPluginSlot::setChildAdoptedHook` (every program that arrives under a
   NassauDigital slot, at run time or from a file, is BOUND: initializer, then
   `applyToInstances`). `objects/track` gained `adoptChild()` and the hook,
   and its loader now attaches the `<SLink>` children it always wrote and
   never read back. Recorded in the three CONTRACTs.
2. **The program is NOT created when the slot is inserted** (§4.4 "created
   when a NassauDigital slot is inserted and when one is loaded"). It is
   created by the first edit that SUCCEEDS (a refused `add-zone` creates
   nothing). A slot without one plays nothing — as one with an empty program
   does — and every Q0 file and golden stays byte-identical. Easily changed if
   the author wants the object from the insert on.
3. **The core's element is nested as CHARACTER DATA, not as elements** (§4.4
   *Persistence*: "nested verbatim … qbx serializes the nested subtree back to
   text"). Measured: QDom writes attributes SORTED BY NAME, so a subtree
   handed back to the core through QDom has its unknown attributes reordered,
   and the core's structural equality (Extras in document order) then calls
   it a different program. Stored as `<program><![CDATA[…]]></program>`, the
   core reads exactly what it wrote. The sabotage that implements §4.4's
   design (nested elements, read back with `QDomElement::save`) fails
   `qxa.sampler_q1_newer_program` at the equality after the reload.
4. **`SPluginSlot` became a CONTAINER element kind.** With a model child, a
   slot has an `<SLink>` that can dangle (a lost or unloadable program); as a
   PLAIN kind the loader would then drop the whole slot and its state chunk.
5. **A program the core refuses on load is kept verbatim** (not in §4.4):
   written back unchanged on save, played as the empty program, every edit
   refused and announced.
6. **Inverses are verbs of their own**: `reinsert-zone`, `reinsert-layer`
   (§4.5's "add-zone restoring the id and every layer", as the core's zone
   XML in CDATA, validated: ids free and `< nextId`) and
   `restore-sampler-values` (§4.5's "set-zone per zone, absolute", one element
   carrying every replaced value). qbx's history RE-APPLIES THE FORWARD action
   on redo, so `add-zone` / `add-layer` remember what they made and re-insert
   it with the same ids; a fresh add on redo would mint new ids and break the
   redo of every later verb that names them.
7. **`nextId` is not restored by an undo** (Q1.1 vs Q1.q2). "Undone exactly"
   and "an id is never reused across an undo" cannot both hold for `nextId`;
   DESIGN §2 decides it. The gates assert the undone `add-zone` equal to the
   program before it in everything but `nextId` (`ignoreNextId="1"`) and
   `nextId` itself explicitly.
8. **A test verb §4.5 lists by another name**: `assert-sampler-program`
   checks structural equality against a file or a CAPTURED program
   (`capture` / `equalsCaptured` / `differsFromCaptured`), named fields, the
   selection, and `installed="1"`, which reads a new
   `twSamplerHostStats::installedSerial` (written by `setProgram()`): what the
   instance HOLDS, so an edit reaching the instrument is asserted without a
   render.
9. **Assumptions awaiting the author** (each easily changed):
   (a) **the selection** (`select-zones`) is model state of the
   `SSamplerProgram`, undoable, changes no sound, and is NOT saved; it holds
   zone ids, and a removed zone drops out of it and comes back with its undo.
   (b) **A negative absolute value** is written with a leading `=`
   (`pan="=-0.5"`): DESIGN §2.1 makes every signed value relative and gives no
   absolute spelling. Text parameters (`src`, `name`) are always literal.
   (c) **Zone ids** come from the core's `nextId` (DESIGN §2) — an `id` on
   `add-zone` is refused; `add-zone` takes its layers as `<layer>` children.
   *(Changed by the author 2026-11-01, see below; built in QBX-265.)*
   (d) **How an edit reaches the engine**: every committed edit publishes one
   new snapshot (initializer, then `applyToInstances`, §4.3), synchronously
   on the main thread.
10. **Not done in Q1, recorded**: `remove-plugin` + undo loses the program (the
    inverse rebuilds a NEW slot from descriptor and blob; a model child is in
    neither). *Correction (QBX-254, 2026-11-01): fixed generically in
    objects/track — the inverse carries the slot's model children by object,
    pinned, and re-adopts them into the new slot before its instances exist;
    gated by `qxa.sampler_remove_plugin_undo`.* `sampler-test-install` (Q0's test verb) bypasses the model; the
    next model edit on the same slot replaces its initializer.


### The author's answers to the Q1 assumptions (2026-11-01)

Q1 item 9 above: (a) the selection as built, (b) `=` for a negative absolute
value, (d) one full snapshot per edit, synchronously, and §11 Q1 item 2 (the
program object made by the first edit) are **accepted as built**. (c) is
**changed**: `add-zone` MAY name an explicit `id`, accepted when it is free and
has never been used (`>= nextId`, which then moves past it), refused otherwise;
without one the core assigns `nextId` as now. Layers stay `<layer>` children of
`add-zone`.

*Built (QBX-265, 2026-11-01):* the check lives in tw/sampler's
`twSamplerProgramModel::addZone()` (no core change: it sets `nextId` to the
id before the core's `addZone()` assigns it, so the layers follow it). A
layer's `id` is still refused. The two refusals write `zone id N is in use`
and `zone id N was handed out before (nextId M); ids are never reused`; an id
that is a LAYER's counts as in use. Gated by `qxa.sampler_q1_zone_id`;
`sampler_q1_verbs`' refused-id line now uses `id="0"`.

### Core bump to nassau-digital 5adc61a (2026-10-27)

`NASSAU_DIGITAL_GIT_REF` moved from 041456a to 5adc61a (nassau-digital main,
nassau-digital#17). The core now carries gates C5 (drive, filter, kit bus, on
nassau-dsp's filters) and C6 (main + 8 aux outputs); C7 and C8 were already in
at 041456a. The canonical locator `cmake/bootstrap/NassauDigital.cmake` did not
change between the two refs, so qbx's verbatim copy stands.

1. **nassau-dsp is found by the core, not by qbx** (§4.1). The core includes
   its own verbatim `cmake/NassauDSP.cmake` with `NASSAU_DSP_GIT_REF` 76e38fb
   and resolves an explicit `NASSAU_DSP_DIR`, then `../nassau-dsp` beside the
   CORE's checkout, then a fetch. A bare qbx clone (and qbx's CI) fetches both
   (`nassau-dsp: fetched 76e38fb…`, `nassau-digital: fetched 5adc61a…`); the
   sibling workspace finds both as siblings. qbx needs no line of its own for
   nassau-dsp. §7's "a stale sibling builds stale core code" now holds for
   nassau-dsp as well.
2. **The zone filter defaults to `off`** (nassau-digital#17, the author's
   decision of 2026-10-27), a true bypass, so a program that names no filter
   renders exactly as before C5. Measured: `sampler_test` D stays at
   7.8e-4 (L 0.000782686, R 0.000391343) and `sampler_q0_note.wav` is still
   byte-identical; no golden or bound moved. An interim build against d464b79,
   where C5's default was a 24 dB low-pass at 20 kHz, moved D to 1.74e-2 and
   broke the Q0 golden; that ref was never pinned.
3. **B7 holds with no change.** `tw/sampler` calls the core's main-only
   `process(…, outL, outR, n)` overload, under which every zone plays on main
   (an aux output with no buffer counts as unrouted). The routed mask is not
   forwarded to the core yet; when Q8 forwards it, note that the core's mask
   is `twSamplerHost::setRoutedOutputs`'s layout (bit k = aux k + 1), which is
   the slot processor's `setRoutedOutBuses` mask (main = bit 0) shifted right
   by one.

### Core bump to nassau-digital 793f4ce (2026-11-01)

`NASSAU_DIGITAL_GIT_REF` moved from 5adc61a to 793f4ce (nassau-digital main,
the merge of nassau-digital#24). The core gained the author's decisions of
2026-11-01 (its DESIGN §13, GATES C5–C8): an asymmetric tube and a 10 Hz DC
blocker on driven voices, oversampling as a zone attribute, drive / cutoff /
resonance following a sounding voice (C5); each aux output's own bus drive
and level, and a sounding voice keeping its route (C6); `beats` spanning the
loop and tempo modes ignoring the key (C7); `libraryVersion`, overlay
set-program / add / hide, and the overlay id range (C8). The canonical
`cmake/bootstrap/NassauDigital.cmake` did not change, so qbx's verbatim copy
stands; the core's `NASSAU_DSP_GIT_REF` stays 76e38fb.

1. **No golden or bound moved.** `sampler_q0_note.wav` and
   `goldens/sampler_q2_b.wav` are byte-identical (`qxa.sampler_q0_engine_seam`,
   `qxa.sampler_q2_generations`), and `sampler_test` D still reads
   L 0.000782686, R 0.000391343. Expected: every qbx program is undriven with
   the filter `off` (the default since 5adc61a), and the C5 changes act only on
   a driven voice or a moving parameter; C7 touches only tempo modes; C6 only
   aux outputs, which qbx does not feed (item 3 of the 5adc61a entry, B7).
2. **The API qbx must not call** lost nothing it used: `setOversampling()` /
   `oversampling()` are gone (tw/sampler never called them) and
   `kRouteFadeFrames` is deprecated (never named).
3. **Programs qbx writes carry 17 more attributes**: the core's writer writes
   every attribute with its default, so the program gains `busDrive1..8` and
   `outputLevel1..8` (between `masterTune` and `nextId`) and each zone
   `oversample="4"` (after `pad`); `libraryVersion` only when set. Unknown
   attributes still follow every known one, in document order. One gate's
   byte-level expectation moved for that reason:
   `qxa.sampler_q1_newer_program`'s zone check now reads `pad="-1"
   oversample="4" yCurve="exp" bWeight="0.5">` (was `pad="-1" yCurve=…`), and
   the case now also asserts `masterTune="0" busDrive1="0"` and
   `outputLevel8="0" nextId="3" zeta="z" alpha="a">`. The refused (version 2,
   polyphony 12) program is kept verbatim, so its byte checks did not move.
   The new attributes are in the core's tables, so `set-sampler-program` and
   `set-zone` reach them with no qbx change.
4. **The explicit-id add-zone (QBX-265) meets the overlay range.** Ids from
   1,000,000 belong to what a library overlay adds; the core's `addZone()` /
   `addLayer()` refuse to hand one out (returning 0, no reason) and its reader
   refuses a program `nextId` above 1,000,000. Under 5adc61a qbx accepted
   `add-zone id="1000000"`; now `twSamplerProgramModel::addZone()` refuses,
   before the core, when the last id the zone and its layers would take
   reaches the range (`zone id N with K layer(s) reaches the ids reserved for
   library overlays (from 1000000)`), and `addZone()` without an id and
   `addLayer()` refuse once `nextId` has reached it (`no ids left below the
   ids reserved for library overlays (nextId M, overlays from 1000000)`).
   Gated in `qxa.sampler_q1_zone_id`: 1000000 refused, 999999 with a layer
   refused, 999999 alone accepted (`nextId` 1000000), then a plain add-zone
   and an add-layer refused with nothing changed, and the used-up program
   saved and loaded back equal. Watched failing: with qbx's two checks
   removed the core still refuses all four adds, but with "the core refused
   the zone / layer", and the four `assert-log` lines fail. A project saved
   between QBX-265 and this bump with an explicit id of 1000000 or more has a
   `nextId` above the range, which the core's reader now refuses: it should load as
   an unreadable program, kept verbatim and silent (Q1's newer-program path),
   not lost (the same reader refusal as that case's; not gated). QBX-265 was
   never released, so no migration is built.
5. **Not gated here**: the aux bus drives and levels (B7: qbx renders main
   only until Q8), per-zone `oversample` 2 vs 4 on a driven zone, the C5
   follow-glide, C7's loop-spanning `beats` (Q4) and the overlay verbs (no
   qbx verb applies a library overlay yet). The core gates them itself.


### Q2 (QBX-263, 2026-11-01)

Built: per-layer generations in `SSamplerProgram` (jobs, install, poll,
settle), the offline render's settle in the shell
(`ssamplerwiring::settleBeforeRender`, called from `startRender`), three test
verbs, two cases. Gated: Q2.1, Q2.2, Q2.3 and Q2.q3. Not gated: Q2.q1;
not built: Q2.q2. Where the text above did not survive the build:

1. **The settle is in `startRender()`, not in `beginRun()`** (§4.6 "The
   barrier, offline": "`beginRun()` … first calls
   `ssampler::settleBeforeRun( slot )` — only for an offline render").
   `beginRun()` is shared by the render and the three play-start paths and
   returns nothing, while the settle must REFUSE a render; so
   `startRender()` calls `ssamplerwiring::settleBeforeRender( project, &why )`
   right before `beginRun()`, which keeps §4.6's order (settle, then
   `forgetContinuity()` + `invalidateRenderPathRange()`) and its walk (the
   barrier's own `collectInstrumentTracks` under the master). The log line is
   §4.6's, with `<path>` = `splacements::specOf()` ("0", "Drums:0"), and it is
   written only for a track that HAD an outstanding generation — so a case can
   assert it absent from a render that waited for nothing. ONE bound covers
   the whole render, not one per job or per track.
2. **A file layer's job is a `std::thread` per job, and the main thread
   polls** (§4.6 "computed on a worker (never Qt), posted to the main
   thread"). A worker may not post (THREADING rule 1: no queued call from a
   raw thread), so it stores its result, sets an atomic and notifies a
   condition variable; a 10 ms `QTimer` on the program (alive only while a
   job exists) installs finished ones, and the settle waits on the condition
   variable — the only wait that works while the `render` verb sleeps on the
   main thread. Not the revalidator's analysis lane: a render's
   `pauseBackground()` pauses that lane, and a settle queued behind unrelated
   analysis would wait for it.
3. **The installer takes two initializers** (§4.3's "an install is then:
   `applyToInstances(install)`"). `future` (program + every current
   generation) becomes the slot's instance initializer; `now` carries only
   what changed — the program after an edit (Q1's behaviour, unchanged), or
   `setSample` for each changed layer after a generation. All finished jobs
   go in ONE install (one epoch bump).
4. **`collectRetired()` runs inside every generation install**, under the
   processor's mutex (§4.2 "the app calls it from the main thread after every
   install and from a slow timer"). There is no slow timer: a buffer the
   install just replaced is still parked and is freed by the NEXT install,
   so at most one retired buffer per swap waits. A slow timer would have to
   go through `applyToInstances`, which bumps the param epoch — re-rendering
   the track to free memory.
5. **The install's stale is redundant for offline renders, so it is gated
   on the epoch** (Q2.1). The run barrier invalidates every instrument
   track from the render's start, so a render after an install that staled
   nothing still hears the new sample (measured: the sabotage that installs
   through the bare instances, skipping `applyToInstances`, passes every
   render assertion). The stale matters for PLAYBACK, which a case cannot
   pin. `qxa.sampler_q2_generations` therefore asserts it directly: the
   job is held across the edit (whose own program publish stales too), the
   track's content epoch is captured, and it must have advanced once the
   generation is installed (`assert-sampler-layer
   trackEpochAdvancedSince=`). That sabotage fails there.
6. **Q2.1 and Q2.2 are asserted as byte identity with single-generation
   goldens.** A's golden is `sampler_q0_note.wav` itself — the model's file
   layer renders Q0's `sampler-test-install` byte for byte (measured) — and
   B's is `goldens/sampler_q2_b.wav`, the first render of a session that
   never had another generation. Every render of either sample after a swap,
   an undo, a redo or a 2 → 1 → 2 rebuild equals its golden; each render
   spans 17 pages with the one-shot sounding from the first.
7. **Rule 3's pin is built and NOT GATED** (Q2.q1). The poll installs only
   when `SAppContext::isRenderingActive()` is false (a static
   `SAppContext::hasInstance()` was added so a unit test without an
   application is not tripped by it). No scripted case can make a job finish
   DURING a render: the settle leaves nothing outstanding when a render
   starts, and the `render` verb sleeps on the main thread, so no action and
   no poll runs until it ends. Removing the check passes every gate
   (measured). Only a GUI render, whose event loop keeps running, can reach it.
8. **Test verbs, as built** (§4.5). `set-sampler-render-gate` takes
   `layer`, `ready`, `holdMs` (< 0: until released) and `settleBoundMs`
   (the test override of `SMARAGD_SAMPLER_SETTLE_MS`, which Q2.q3 needs).
   `assert-sampler-layer` reads `generation` (installed), `rendering`,
   `pending`, `installs` and `src` — the Q3.2 `renders` counter arrives with
   the bounce — plus `captureTrackEpoch` / `trackEpochAdvancedSince` (item 5).
   **`wait-sampler-generations`** is new: the settle without a render, so a
   case can install a swap before rendering and keep the barrier's line out
   of renders that should not wait.
9. **Assumptions awaiting the author** (each easily changed):
   (a) a layer's `src` is resolved, not re-encoded: `file:<path>` resolves
   as the MIDI-file verbs resolve an input (absolute; next to the action
   script; next to the project file through `SFilePathRef`; the cwd), and
   the stored text is what the verb was given — relocation and "collect
   files" for sampler layers are not Q2;
   (b) a generation number is per layer and never goes back, so an UNDO
   that writes the old `src` back is a NEW generation (DESIGN §6.1 rule 1:
   "grows with each new buffer"), and a job superseded before it finished
   leaves its number unused;
   (c) a decode that FAILS (missing file, > 2 channels) is not outstanding:
   the layer keeps its previous generation, announced, and the render runs —
   the settle refuses only a job that is still running at the bound;
   (d) a `src` that is not `file:` (`test:…`, empty) REMOVES the layer's
   buffer, installed as a change like any generation.


### Q3 as built (QBX-266, 2026-11-01)

Built: asset links in `SSamplerProgram` (the link records, the key compare on
`arrangementChanged`, the debounce, the bounce as a generation job, the
persistence), the cycle walk (`ssampler::assetReachesTrack` + a shell hook),
`set-layer src="asset:<name>"`, the verb `rename-asset`, two
`assert-sampler-layer` checks (`renders`, `asset`), three cases. Gated: Q3.1,
Q3.2, Q3.3, Q3.4, Q3.q1, Q3.q2. Where the text above did not survive the
build:

1. **`link:<n>` names a LINK, not a layer** (§4.4's table: `link:<layer
   id>`, "the SLink child carrying that layer id"). A layer re-linked from X
   to Y keeps the same layer id, so `link:<layer id>` is the same TEXT before
   and after, and the text-based inverses (`restore-sampler-values`, the
   core's layer XML in `reinsert-layer`) could not tell X from Y: the undo
   would leave the layer on Y. So `<n>` is an id of the program's own, minted
   from `nextLinkId` and never reused, whose record is the `SLink` to the
   body; the src text alone then says which body a layer plays and every
   inverse carries a link exactly as it carries a file. The redo of a
   `set-layer` names the link its first apply minted (the add verbs' rule,
   §11 Q1 item 6). The file: `<SSamplerProgram assetLinks='<n>=<objectId>;…'
   nextLinkId='…'>` with one `<SLink>` child per link a layer names; neither
   is written when no layer names a link, so every Q1/Q2 file is
   byte-unchanged. Invariant 9 holds as stated.
2. **The bounce is not a `RenderSession`** (§4.7 "The bounce (B9)"). It is
   Q2's generation job with a different body: the worker freezes the asset
   CONTENT's root component (`windowStep(0)` on the body gives the content and
   the window's start; `getDurationBlocking()` its length) page by page —
   exactly `SCut::buildCapture_`, which does this on a revalidator worker —
   into a `twSamplerSample` at the project rate (the first two channels). No
   scheduler, prune scope, writer factory or position callback is needed for
   a bounce whose result stays in memory, and install, pin, cancel and settle
   are Q2's unchanged. It renders the content rather than the body's own
   reader, which plays a capture rebuilt asynchronously that may be stale.
   `objects/sampler` gained `pages`, not `render`/`schedule`. Measured: a
   1 s asset bounces in 1–11 ms on the dev box.
3. **The compare is a KEY, and the debounce is 150 ms** (§4.7 "Trigger"). The
   key is the content component (identity), its `contentEpochNow()`, the
   window (start, length) and the rate: a window edit moves no epoch. It is
   compared with the key of the layer's newest generation, installed or on its
   way, so a bounce in flight is superseded (cancelled between pages) only by
   a further move. 150 ms, trailing (`SMARAGD_SAMPLER_BOUNCE_DEBOUNCE_MS`
   overrides it): a gesture's burst costs one bounce. A NEW link bounces at
   once, without it; a link read from a file is DUE at bind, because a load
   keeps invalidating after it binds (measured: two bounces per load
   otherwise). `rendering` is a job outstanding OR a bounce due.
4. **The offline render starts a due bounce itself** (§4.6's settle, extended):
   `settle()` and `settleBeforeRender()` first call `flushDueBounces()`, so a
   render right after an asset edit waits for that edit's bounce and logs the
   barrier's line; the debounce never starts a bounce while a render runs.
5. **A link no layer names is held WEAKLY** (not in §4.7). The first build
   kept every link pinned so that an undo could name it again; a link a layer
   had let go of then kept a refcount cycle alive (asset → arrangement →
   track → chain → slot → program → asset), and `~SProject`'s survivor pass,
   which cannot order a cycle, freed objects with live references: a teardown
   SEGFAULT after a passing case (measured, `sampler_q3_link_cycle`). Only a
   link a layer names is pinned (an `SLink` child, saved); the rest keep a
   `QPointer` to the body and are re-pinned when an undo names them again.
   A render cycle built AFTER the link is a refcount cycle too, and is not
   refused (DESIGN §6.2 refuses at link time) — recorded in the CONTRACT.
   *Corrected by QBX-267 (below): on the author's ruling of 2026-11-01 such
   an edit IS refused, by the same walk.*
6. **`load-project` had to drop the asset names** (not in §4.7; Q3.4's
   reload). `SLoadProjectAction` loads INTO the live project and dropped the
   arrangements (proposal 09 M1) but not the asset names, and `SCut`
   re-registers a loaded asset body only under a FREE name, so the reloaded
   body came back UNNAMED while the old one still held the name: the link
   read back fine and named no asset. `SProject::clearAssets()` now runs
   beside `clearArrangements()`. The GUI's open builds a fresh project and
   never met it.
7. **Assumptions awaiting the author** (each easily changed):
   (a) `asset:` is accepted by `set-layer` only; `add-zone` / `add-layer`
   refuse it (link the layer once it exists), and every forward verb refuses
   a literal `link:`;
   (b) a link names the asset at the moment it is made and then follows the
   BODY: `remove-asset` + undo brings back a new body, which an old link
   does not name (the layer plays nothing, announced);
   (c) a stretched, warped or looped asset window is bounced as start +
   length of its content, unstretched (no qbx verb makes such an asset
   window today);
   (d) the bounce is the asset's own output, before any placement's clip
   gain or fade — what the asset IS, not how one placement plays it.
8. **Gates and the sabotages that bite** (each watched failing, the harness
   restoring every file from its own saved bytes and touching it):
   `qxa.sampler_q3_asset_link` (Q3.1, Q3.2, Q3.4, a superseded bounce),
   `qxa.sampler_q3_link_cycle` (Q3.3, Q3.q1), `qxa.rename_asset` (Q3.q2).
   Bounce on every action, ignoring the key (Q3.2's `renders`); the
   `arrangementChanged` trigger dropped (the debounce leg); the render
   barrier not starting a due bounce (Q3.1's immediate render: its barrier
   line, generation, level); a key without the epoch (no bounce on an edit);
   no cycle refusal (and a teardown SEGFAULT: the accepted cycle is a refcount
   cycle); the cycle walk not following sampler links (Q3.q1 only); asset
   links not saved, and `load-project` keeping the old asset names (Q3.4
   after the reload); unnamed links kept pinned (teardown SEGFAULT); a link
   read from a file bounced at bind (two bounces per load); a redo minting a
   new link (`link:2` after the redo); a bounce in flight never superseded
   (the held generation 3 is never replaced); `rename-asset` not checking
   the name in use; `rename-asset` dropping the old pin before taking the new
   one (bites only through `SObject::event`'s "resurrected" warning, which
   the case asserts absent: that guard makes the order otherwise harmless).
9. **Not gated**: a cycle built after the link (item 5; refused and gated
   since QBX-267, below); a bounce during
   playback (it stales the track, invariant 14, but no case plays); the
   cancellation of a superseded bounce BETWEEN PAGES (a held bounce is
   superseded before its first page; no case can land an edit inside a
   1–11 ms bounce deterministically).

### QBX-267: a cycle closed AFTER the link is refused, by the same walk (2026-11-02)

The author's ruling (2026-11-01, on QBX-266): an edit that would close a
sampler asset-link cycle after the link exists is REFUSED, with a reason,
using the same check as at link time. Standing rule: any qbx verb that
changes containment or placement refuses such an edit.

1. **One walk, installed into model.** `sarrangements::reaches` — the
   whole-graph guard every containment and placement verb asks — takes a
   hook (`sarrangements::setReachWalk`), and the shell installs
   `ssampler::assetReachesTrack` as it (`ssamplerwiring::install`, beside
   QBX-266's lane-programs hook). The link-time check and the late-edit check
   are therefore one function. It gained two arguments: `via` comes back
   EMPTY when the path took no sampler hop (a plain reference cycle, worded
   differently), and `pending` lists edges the edit is about to add.
2. **The question is the same for every verb**: attaching X under Y closes a
   cycle exactly when Y is reachable from X, asked before anything mutates.
   A cycle has to use the new edge, and the graph had none before.
3. **The verbs that ask** (each refusal writes a line only it writes,
   "…would close a sampler asset-link cycle (<hops>)" or "…would close a
   reference cycle"):
   - `place-asset` — always asked `placementWouldCycle`; now sees sampler
     hops (and through a SECOND sampler, both hops named). `duplicate-asset-
     here` places through it.
   - `reparent-track` — asked only `isSelfOrDescendant` (the tree): it now
     asks the walk, which also refuses a PLAIN cycle it never saw (a track
     holding a placement of an asset over the destination folder).
   - `move-clip` (to another lane), `duplicate-clip`, `link-clip` — asked
     nothing; the plain cycle (an asset placement moved or copied into its
     own container) was a hole of its own, closed by the same check.
   - `dissolve-arrangement` — asked nothing, and is the one verb that moves
     SEVERAL objects: an unplaced arrangement's tracks are reachable from
     nothing in the master, so a sampler on one may link an asset over the
     master, and its dissolve then closes the cycle; and two moves can close
     one together that neither closes alone. So it asks about the graph it
     LEAVES (every move a pending edge), and it decides each landing BEFORE
     the teardown, by replaying the plan on virtual child lists: a plan path
     means the tree as it is at that track's turn (the placement's lane gone,
     the earlier tracks back), which today's tree does not answer. The move
     loop uses the replayed landings, so the guard and the move cannot
     disagree.
4. **The verbs that cannot close one, and why.**
   - New empty containers (`add-track`, `create-arrangement`,
     `add-return-track`, `add-send-lane`) and new content that is a file, a
     recording or a sequence (`add-sample`, `place-clip`, `add-take`,
     `place-recording`, `place-midi-recording`, `insert-midi-clip`,
     `add-midi-take`, `import-midi-file`): nothing reaches back out of them.
   - `create-asset`: a new body over an existing container, which nothing
     places or links yet. `rename-asset`: no edge at all.
   - Moves that keep every old reachability: `move-track` (a reorder within
     one parent), `merge-columns`/`unmerge-columns`, `split-clip`,
     `resize-clip` and the other one-lane edits, `pack-clips` /
     `pack-selection` (a fragment per lane, placed on that lane — they
     interpose a container), `unpack-clips` (the children land on the lane
     that held the fragment), `extract-arrangement` (the tracks leave the
     master for a root placed once ON the master: the master reaches what it
     reached, everything else reaches less). `pack-clips` keeps its own
     `reaches` check, which now follows sampler links too.
   - Every `remove-*` verb: removes edges only.
   - Undo and redo: an undo returns the project to a state it was in, which
     had no cycle because every forward edit was asked; a redo re-runs the
     forward verb's `apply()`, which asks again. The inverse-only verbs
     (`restore-*`, `reinsert-*`, `remove-asset-placement`, `unplace-clip`,
     `restore-sampler-values` writing a `link:` back) write a past state.
     `insert-plugin` of a fresh NassauDigital holds no link; one carrying a
     state that names links is `remove-plugin`'s inverse.
   - `set-layer` is the link-time check itself (QBX-266, Q3.3).
5. **Gates** (each refusal: the verb refused, its line, the tree unchanged;
   a positive control where the same edit closes nothing, with undo and
   redo; the refused edit accepted once the sampler lets go):
   `qxa.sampler_late_cycle_place_asset` (also through a second sampler),
   `qxa.sampler_late_cycle_move_clip`, `qxa.sampler_late_cycle_duplicate_clip`
   (both verbs), `qxa.sampler_late_cycle_reparent_track` (the ticket's own
   example), `qxa.sampler_late_cycle_dissolve` (an unplaced arrangement over
   the master; its plain form; two moves that close a cycle together),
   `qxa.sampler_late_cycle_dissolve_replay` (a recorded plan that names the
   right folder only after the teardown and the earlier move). The move-clip,
   duplicate/link and reparent cases carry the plain cycle too, and the
   place-asset and reparent cases end on the link-time refusal of the same
   cycle from the other side.
6. **Sabotages** — **Sabotages that bite** (each watched failing; the harness writes every
   file from its own saved bytes, touches every file it writes, rebuilds,
   runs the six cases plus `sampler_q3_link_cycle`, `sampler_q3_asset_link`,
   `extract_arrangement_undo` and `extract_arrangement_roundtrip`, restores
   and touches again; the clean rebuild after the last passes all ten):
   (S0) all of QBX-267's source reverted to main — all six fail, five of them
   by SEGFAULT (the accepted cycle), place-asset by its refusal and line
   assertions: this is the "watched failing on main" for every case;
   (S1) the shell not installing the walk — place-asset, move-clip and
   duplicate-clip fail on their sampler refusals (their plain ones still
   pass), reparent and both dissolve cases SEGFAULT; (S2) reparent-track's
   check off — only its case (SEGFAULT); (S3) move-clip's — only its case;
   (S4) duplicate-clip's, (S5) link-clip's — only their case; (S6)
   dissolve's guard off — both dissolve cases; (S7) the walk ignoring
   pending edges — only `…_dissolve` (the two-move cycle); (S8) the landing
   replay ignoring the teardown's lane removal, and (S9) not replaying the
   earlier moves — only `…_dissolve_replay` (accepted, and the tracks land
   elsewhere); (S10) place-asset wording a sampler cycle as a plain one —
   only its line assertions. The four bystander cases passed under every
   sabotage.
7. **Not gated / not covered**: a project FILE that already holds such a
   cycle (hand-edited, or saved before QBX-267) loads as it is; the walk
   follows containment, content and sampler links but not ROUTING (a return
   or a sidechain tapping a lane), which is the link-time check's limit too.
   *Corrected by QBX-269 (below): it follows routing edges now, and the
   routing verbs that would close such a cycle refuse it.*
   Found on the way and not fixed: `dissolve-arrangement` of an arrangement
   made by `create-arrangement` (no asset named after it) hands back an
   extraction over an empty window, which is refused, so its undo fails.

### Q4 as built (QBX-268, 2026-11-02)

Built: the core's sample time scale (nassau-digital#27, the author's answer
of 2026-11-02, option A: a host-supplied sample carries stretched ÷ source
length and the core scales a `stretch` zone's start, end, loop points and
velToStart skip by it at note-on; DESIGN §13), the pin moved to it;
`twSamplerStretch` / `twSamplerStretchFactor` in tw/sampler (the
`tw/sampler → sources` edge §4.8 named); in `SSamplerProgram` the stretch want,
the kept source, the re-stretch on a tempo change or an edit, the onset
analysis and its re-stretch; the test seams (`set-sampler-render-gate
analysis=`, `wait-sampler-generations analysis=`, five `assert-sampler-layer`
checks) and a new verb `assert-audio-period`; two cases, a fixture and two
goldens. Gated: Q4.1, Q4.2, Q4.q1. Where the text above did not survive the
build:

1. **The positions question was the author's to answer** (not in §4.8 or
   DESIGN §5): the core reads a layer's positions as frames of whatever
   buffer it is handed, and a stretched buffer is s times as long. Answered
   2026-11-02, option A (above); option B (qbx publishing rescaled positions)
   was not taken, so invariant 8 still holds — qbx writes no program
   attribute. It does now READ the zone's mode and method and the layer's
   beats and positions (what to render ahead is the host's decision), with
   `QString::toDouble`: `strtod` read "1.5" as 1 under this box's German
   LC_NUMERIC (measured, a factor of 0.8 for 1.2).
2. **The analysis is objects/sampler's own** (§4.8: "for a file layer the
   analysis is the one SPlainWave already enqueues"). A sampler's file layer
   is not an `SPlainWave` and nothing enqueues one for it, so the program
   runs `twDetectOnsets` (SPlainWave's parameters) itself on the kept source,
   on a `std::thread` like a generation job (not the revalidator's analysis
   lane, which a render pauses — Q2 item 2's reason), and stores the result
   in the sidecar store by the source's content hash. The job's worker first
   asks the sidecar store (params-agnostic, as twGrainSource does): a warm
   store gives the first generation its onsets and no analysis runs.
3. **The source is kept** (not in §4.8): a stretch layer's generation keeps
   its unstretched planar source beside it, so a tempo change re-stretches
   without decoding or bouncing again. It doubles the layer's memory.
4. **The barrier waits for generations, never for an analysis** (§4.8: "both
   renders feed §4.6"). An analysis that has FINISHED is acted on by the
   settle (its re-stretch is then waited for); one still running is not, so
   a render before the completion hears the fixed keyframe grid, as DESIGN §5
   orders the two generations. Q4.2's "renders after each" is placed by
   holding the analysis (`set-sampler-render-gate analysis="true"`) and by
   `wait-sampler-generations analysis="1"`, not by `wait-analysis` (which
   knows SPlainWave and the revalidator, not this program).
5. **At a factor of exactly 1 the source plays as it is** (not in §4.8): at
   the loop's own tempo no vocoder runs (timeScale 1), and `beats` = 0 plays
   the source too. An analysis that finds no onsets makes no generation (an
   empty list IS the fixed grid).
6. **The trigger is `SProject::bpmTempoChanged`** (§4.8: "the slot already
   receives the tempo map and bumps on a change"): the model's own signal,
   emitted by `set-tempo`, its undo and the loader; the slot's per-chunk
   tempo still drives the resample method in the core.
7. **The whole source is stretched uniformly**, lead-in and tail included
   (DESIGN §5), by s = (beats · 60 / bpm) / (loop seconds), the loop clamped
   as the core clamps it.
8. **Measured** (`sampler_q4_stretch`, `sampler_q4_generations`; fixture
   `tests/sampler_q4_loop.wav`, 2 beats at 120 BPM, a 1 kHz carrier under four
   hits): Q4.1 at 100 BPM a period of 57600.0000 frames = **1200.0000 ms**
   (± 1 ms; autocorrelation over 1150–1250 ms), carrier **999.772 Hz and
   1000.39 Hz** in two windows (**−0.39 and +0.67 cent**; ± 5 cent), the
   measurement's control at 120 BPM 1000.0000 ms and 999.974 Hz; loop points
   in source frames ([12000, 48000), beats 1.5) 900.0000 ms. Q4.2: the tempo
   change's generation (fixed grid) and the analysis's (4 onsets) each render
   byte-identically to goldens an earlier run made (cold sidecar store every
   run), and differ from each other (79 % of the bytes); 80 BPM and its undo
   are new generations and the undo renders generation 4's bytes. Q4.q1: a
   stretch held 1500 ms makes the render after `set-tempo` log
   `run barrier: waited 1536 ms for 1 sampler generation(s) on track 0` once (one run).
9. **Sabotages that bite** (each watched failing; the harness restores every
   file from its saved bytes and touches it): the `bpmTempoChanged` trigger
   dropped (both cases); the analysis's completion not re-stretching
   (Q4.2: generation, golden, the differs check); the onsets never reaching
   the vocoder (Q4.2's onsets golden and differs check); the time scale not
   handed to the core (the loop-points period 900 ms, and every
   `timeScale=`); the factor inverted (both periods, the golden); the factor
   over `[start, end)` instead of the loop (the loop-points period, the
   one-shot's energy); the want ignoring the method (Q4.2's resample start);
   the onset compare dropped from `checkStretch_` (Q4.2); the analysis not
   storing the sidecar (`assert-sidecar`); the vocoder run at factor 1
   (`stretched="0"` at 120 BPM). In the core (nassau-digital#27): positions
   unscaled, loop points only, start only, end only, the skip, and the scale
   applied to every zone.
10. **Not gated**: a stretch during playback (it installs and stales the
    track like any generation; no case plays); an analysis racing a render;
    the loop's seam (stretched as part of the whole buffer, not circularly —
    a small discontinuity at the wrap is possible and was not measured);
    `tune` and LFO pitch in tempo modes (DESIGN §13: they still move the
    read rate, accepted for now).

### Q8 as built (QBX-273, 2026-11-02)

Built: the sampler's side of §4.12 and nothing else, because proposal 55
already routes any plugin's aux buses. The instrument reports nine stereo
output buses (descriptor and instance: main, then "Aux 1".."Aux 8"),
overrides `twPlugin::setRoutedOutBuses` to hand the core `busMask >> 1`, and
renders through the core's bus-aware `process()` whenever a bus is routed.
`add-return-track`, the routed mask (`SPluginSlot::routedOutBuses()`, the
processor's `setRoutedOutBuses()`), the side page, the tap, the reset on a
mask change (QBX-264) and the sidechain are proposal 55's, unchanged. One
defect of proposal 55's found on the way is fixed (item 4). Gated: Q8.1,
Q8.2, Q8.3, Q8.q1. Three cases (`sampler_q8_reference`,
`sampler_q8_outputs`, `sampler_q8_duck`), three goldens, `sampler_test`
part H. Where the text above did not survive the build:

1. **No `set-sampler-routing` verb** (§4.5 lists it for Q8; §4.12 "when the
   mask is set explicitly"). The mask is derived from the return tracks that
   name the slot, so an explicit verb would be a second writer of the same
   state, and which one wins is a design question nobody has answered; the
   GATES ACs do not need it. `twSamplerHost::setRoutedOutputs()` stays in the
   host interface and sets the same core mask; called directly it can only
   NARROW what is heard (an aux bit the host gave no bus for has no buffer,
   which the core treats as unrouted), and the next host mask replaces it.
   *Answered 2026-11-03 by the author (qbx#340): struck.* The return tracks
   are the only writer of the mask, and `setRoutedOutputs()` stays an
   internal hook that can only narrow what is heard; §4.5 carries the dated
   correction.
2. **The host's mask is the only thing that says which `outBuses[b]` may be
   read** (plugins inv. 61), not `setRoutedOutputs()`. An unrouted bus is
   handed to the core as null, and the legacy three-argument `process()`
   hands the event-aware one a full nine-entry array. With nothing routed
   the instrument makes exactly the pre-Q8 main-only core call, so every
   existing render is byte-identical by construction (the committed goldens
   are, and the suite agrees).
3. **A routed bus with no buffer renders into scratch** (not in §4.12). The
   processor's pre-roll and a bypass render with the side page absent, so a
   routed aux bus gets a null `outBuses[b]`. The core decides a voice's output
   AT ITS NOTE-ON and treats a missing buffer as "not routed" (C6, accepted as
   built), so a kick whose note-on fell in a pre-roll would have sounded on
   MAIN for its whole life, in the very page it was rolled for. The
   instrument substitutes its own scratch (allocated in the constructor,
   16 KiB per bus channel; segments capped at 4096 frames) for a routed bus
   without a buffer. Measured in `sampler_test` H: a cold page 1 whose
   note-on lies 1000 frames before it, main peak **0**, aux 1 peak
   **0.499982**; without the scratch, main carries the kick.
4. **Proposal 55: an UNROUTED return did not stale what it keys** (mixer
   CONTRACT inv. 31). `clear-return-source` re-wires the former return to its
   own `twTrackMix` (re-stamping its own chain) but did not
   `invalidateRenderPath()` on it, so the walk never followed its KEY edge:
   the bass keyed from it kept ducking from its cached pages, **0.124997**
   (0.25 × dry) on the render after the unroute, and the same through
   `tw.test.clap.split`, so not the sampler's. The pass now invalidates an
   unwired return as it does a re-pointed one.
5. **A routing change resets the instrument** (QBX-264's reset on a mask
   change), so DESIGN §13's "a sounding voice keeps the route it started on"
   is never exercised by an offline render in qbx: a mask change stales every
   page and the next render re-renders from its pre-roll, where the voice is
   started again under the new mask. The rule matters for the live path,
   which Q8 does not touch (proposal 55 Q1 (a): an armed source's returns are
   silent).
6. **The kit for the cases** (not in §6): kick zone on aux 1 (`level` −15 dB,
   `test_clipsaw.wav`), hat zone on main (−12 dB, `test_autosaw.wav`); kicks
   at frames 0 and 60000 (the second crosses the 65536 page boundary), hats at
   30000 and 90000. The levels keep the mix below full scale: at unity two
   overlapping kicks clipped the 16-bit render (peak 1.0) and the mixed golden
   was not the sum of the other two; at these levels it is, to 1 LSB (peak
   0.580).
7. **Measured.** Q8.1 (`sampler_q8_outputs`): the return soloed is
   byte-identical to `sampler_q8_kick.wav` (768044 bytes), the kick alone on
   main of a slot with no return; the return muted, the file (Drums alone) is
   byte-identical to `sampler_q8_hat.wav`, and frames [0, 24000), where only
   the kick plays, measure RMS **0**. Q8.2 (`sampler_q8_duck`): the bass
   inside the kick `[28000, 116000)` **0.124997 / 0.062499** (ch 0 / ch 1)
   against a dry **0.499987 / 0.24999** before and after: out/dry **0.25000**
   on both channels, band ±1 %; the Drums track is NOT muted, so any kick left
   on main would be in the file. Unrouted (`clear-return-source`, Drums muted
   because the kick is back on its main): **0.499987 / 0.24999**, dry; undo:
   ducked again. Q8.3: the render right after `clear-return-source` is
   byte-identical to `sampler_q8_mixed.wav` from frame 0 (RMS 0.101313 over
   the first 1024 frames, the first kick), and again after removing the
   return track; the Drums track's content epoch advanced across each unroute
   (**17 → 18**, **21 → 22**). Q8.q1: `sampler_test` A, nine stereo buses.
   `sampler_test` H: routed, main exactly silent and the aux 1 tap page
   memcmp-equal to the zone's unrouted main render (C6.1 through the host);
   the core saw mask 0x1 for the host's 0x2; unrouted again, main
   memcmp-equal to a never-routed slot from the page's first frame.
   `sampler_q8_reference` renders the three goldens with nothing routed and
   pins that they differ pairwise.
8. **Sabotages that bite** (each watched failing; the harness restores every
   file from its saved bytes and touches it): the core mask never set from
   the host mask (outputs, duck, H); the mask not shifted, bus 1 → aux 2
   (outputs, duck, H); one bus reported by descriptor and instance (both
   cases: `add-return-track` refused; H); no scratch for a routed bus without
   a buffer (H only, see item 9); the unwired return not invalidated (duck's
   unrouted window); the mask change made no state change — the processor's
   epoch bump and the pass's track invalidation both removed (outputs' two
   epoch assertions, H's re-render); host aux buffers ignored on the bus path
   (outputs, duck, H).
9. **Not gated**: the pre-roll scratch through the app — the qxa renders run
   their pages contiguously, so no case pre-rolls across an aux note-on, and
   only `sampler_test` H bites that sabotage. The state-change sabotage moves
   no qxa render either, because the run barrier invalidates every instrument
   track from the render's start (Q2's note); the epoch assertions are what
   bite. Per-output `busDrive<k>` / `outputLevel<k>` heard through qbx (the
   core's C6.3 gates them; no qbx case drives an aux bus). The live path
   (proposal 55 Q1 (a)). More than one aux bus routed at once (proposal 55's
   gates route one bus of the split; the sampler's mask path is generic).

### Q6 as built (QBX-272, 2026-11-02)

*Correction (2026-11-03, QBX-277):* two readings below are SUPERSEDED by the
author's pad answers (nassau-digital DESIGN §13, "Settled on 2026-11-03,
pads"): a pad is no longer "key 36 + 16·bank + pad" (item 1) but the key the
program's `<Pads>` table gives it, default 36 + n; and the pad's zone is no
longer "the first zone with keyLo = keyHi = the pad's key" (items 5 and 10)
but the zone COVERING the key, refused when more than one does. Banks stay
0..5, and pads 92..95 now exist with a table row. Item 9's "pad reassignment … not built" and its open question are
answered and built. See "QBX-277 pads" below.

The author answered the four questions DESIGN.md left open about §7 before
the build (nassau-digital DESIGN §13, "Settled on 2026-11-02",
nassau-digital#29). The answers are applied in §4.5 and §4.10 above.

1. **The instance state is the model's, not the program's.** `SSamplerProgram`
   holds `view` (Key by default), `padBank` (0..5), `pad` (0..15) and
   `recordInput` (`audio:<device>:<mask>`). They are saved as attributes of
   `<SSamplerProgram>`, each only when not the default, so every earlier file is
   byte-unchanged and no golden moves. They never go into the program text and
   so are never exported. A pad is key 36 + 16·bank + pad (DESIGN §7). A pad
   whose key would pass 127 does not exist: bank 5 holds pads 0..11.
2. **Two state verbs**: `set-sampler-view` (moved from Q7) and
   `set-sampler-record-input`. Both are undoable with absolute inverses, change
   no sound and publish nothing, and both create the program object as
   add-zone does (a refused one creates none).
3. **The last key played** comes from the shell's `SSamplerKeyTaps`. Every
   NassauDigital program on a track whose input is MIDI gets its own sink of
   that port (`SMidiInputHub`'s fan-out). The set is recomputed after every
   action, and a 10 ms poll hands each note-on with velocity > 0 to
   `setLastKey`. It is live and not saved. A headless case sets it with
   `midi-in-event` on the `capture` port.
4. **The recorder** (`SAudioRecorder`) collects an armed track whose instance
   has a record input even when the track's input is MIDI (Q-1 (a)). The
   capture uses the instance's mask and device. The track gets no growing clip,
   no snap and no edit-group plan. At stop the recorder submits
   `place-sampler-recording` with the whole kept capture, inside the press's
   commit scope, so the press is one undo step (Q6.q1).
5. **`place-sampler-recording`** resolves the target (from `target`, else the
   view: Pad → pad, any other view → key) and the key at its first apply. It
   pre-flights the file, then applies ONE HELD composite: the program child
   (add-zone, add-layer or set-layer) and `create-file-asset`, built through
   the registry because objects/cut owns it. The redo re-applies the same
   children (same ids, same asset name), and one undo removes both. The
   landing rules:
   - Pad: replaces layer 1 of the first zone with keyLo = keyHi = the pad's
     key (src, start and end; loop points reset, beats 0, everything else
     kept), else adds a one-key zone rooted there.
   - Key on an empty program: a whole-keyboard zone at the core's default
     root, 60.
   - Key with zones: a one-key zone rooted on the last key played, refused
     when none has been played.
6. **Q-4: the asset.** `create-file-asset` (objects/cut) registers an SCut over
   the file's extern-file object. `remove-asset` gained the inverse for such a
   body: it used to refuse, because the container walk finds no path to a file.
   The layer plays `file:<capture path>` and is fed by generations like every
   file layer. The asset is a separate body the layer does not link.
7. **Measured** (fixture `tests/test_stereo.wav` through the file input: a
   looping 480 Hz sine at RMS 0.5 left, 0.25 right; the instance's record input
   `audio:qxa-record-input:3`; the track's input `midi:capture:any`):
   - **Q6.1** (`sampler_q6_record`): the next note plays the recording at
     **0.999967 (left) and 0.999945 (right)** of the recording's own RMS over
     the frames it plays. The band is ± 2 %, and absolute levels are 0.49997 /
     0.24998. ONE undo restores the program captured before the press, removes
     the asset and renders silence. The redo renders the same bytes.
   - **Q6.2**, one case each:
     - `sampler_q6_land_pad`: bank 1 pad 5 lands on key 57 as a new one-key
       zone. A second take replaces its layer 1 (same ids, nextId unmoved).
       Each undo is exact.
     - `sampler_q6_land_key_empty`: a zone over 0..127, root 60, played
       chromatically at **480 / 960 / 240 Hz**.
     - `sampler_q6_land_key_zones`: the LAST of two injected keys (67, not
       64), the drum map untouched, and the refusal before any key is played.
   - Every landing renders at a ratio of 0.99997 / 0.99995.
   - `sampler_q6_view_verbs`: undo, redo, refusals and save/reload of the
     state verbs; the last key ignores velocity-0 note-ons, note-offs and
     channels the input does not take, and does not survive a reload.
8. **Sabotages that bite** (each watched failing; the harness restores every
   file from its saved bytes and touches it): fourteen, every one biting:
   - the recorder ignores the record target, so the take goes nowhere (all
     four recording cases);
   - the recording placed 0.5 dB down (every level gate: the four recording
     cases);
   - `place-sampler-recording` not undoable (`record`, `land_pad`);
   - no asset (the four recording cases);
   - the pad key ignores the bank (`land_pad`, `view_verbs`);
   - the pad's zone never found, so take 2 adds a zone (`land_pad`);
   - an empty program not special (`land_key_empty`, `record`);
   - the first key wins instead of the last (`land_key_zones`, `view_verbs`);
   - a velocity-0 note-on counted as a key (`view_verbs`);
   - the view not saved (`view_verbs`);
   - `set-sampler-view`'s inverse restoring the new state (`view_verbs`);
   - `remove-asset` unable to invert a file asset (`record`, `land_pad`);
   - the whole-keyboard zone rooted on 72 (`land_key_empty`);
   - the key tap never polled (`land_key_zones`, `view_verbs`).
   An earlier spelling of the level sabotage (`=-0.5`) refused every landing,
   because add-zone values are absolute; it was replaced by `-0.5`.
9. **Not gated / not built**:
   - The cycle and punch regions do not apply to a take into the instrument.
     The whole kept capture is one recording.
   - Input monitoring of the instance's record input is not built.
   - A press records every armed track from the first armed track's device,
     as for lanes.
   - The layer src is the capture's absolute path; relocation is not Q6's.
   - Pad reassignment to another key, and the core's zone `pad` attribute, are
     not built.
   - A new instance starts in the Key view, not the per-user default (Q7.1).
   - Still open (not yet asked): what the core's zone `pad` attribute means,
     and how a pad reassigned to another key is stored.
10. **Accepted by the author 2026-11-03** (built as the simplest reading of a
    point DESIGN.md did not state, then put to the author):
    - Map and Zone views land a take as the Key view does.
    - The pad's zone is the first one-key zone on the pad's key; a new take
      replaces its layer 1.
    - The whole-keyboard zone is rooted on key 60.
    - A Key-view take onto a key that already has a one-key zone adds a second
      zone there rather than replacing it.

### Q5 as built (QBX-271, 2026-11-02)

Built: no product code. Three cases, one testkit attribute
(`assert-audio-onset refChannel`), the CMake registration (RUN_SERIAL at
`SMARAGD_CAPTURE_SPEED=1`, with the `live_instrument_*` six) and the docs.
§4.9's "nothing new in the live lane" held: an armed NassauDigital track
plays through the LiveGraphPump exactly as the test CLAP sine does, with the
first build. Gated: Q5.1, and Q5.q1. Not an agent's: Q5.2 (the procedure is
item 6). Where the text above did not survive the build, or needed reading:

1. **"The live lane's block-plus-lead bound" is 7168 frames** (§6 Q5.1,
   GATES Q5.1; the author's answer of 2026-11-03, on #342). Neither GATES nor
   this proposal gave the number, and
   the literal reading (one block plus the two-block lead, 3072 frames at the
   headless block) is a bound NO instrument meets: the test sine measures
   4025–5008 frames here and 4544 in live_instrument_play's first run, the
   sampler 4002–5039. The lane's own worst case, as live_instrument_play
   derives it, is ring depth + lead + one device block = 4 + 2 + 1 = 7 blocks
   = 7168 frames (proposal 21 L2 AC1: the pump covers `lead` past the frame
   the RT pulls next, which is one device block past the one being
   delivered, and the ring is four blocks deep). live_instrument_play asserts
   12288 for headroom; Q5.1 asserts 7168, because the sabotage that holds the
   sampler's notes back three blocks measures 7991–8003 and would pass
   12288. The build proposed this reading as an open question; the author
   answered it on 2026-11-03: the bound is 7168 frames (4 ring + 2 lead + 1
   device block).
2. **The sampler is measured against a reference from the SAME note**
   (not in §4.9, which measures it against nassau-analogue by hand only).
   The sampler (panned hard left) and the test sine (hard right), both armed
   on one MIDI input, play one injected note-on; both are rendered by the same
   pump blocks, so the difference of their onsets carries none of the box's
   scheduling jitter that each absolute lag does. Measured: the sampler 1
   frame EARLIER than the sine in every run (−1; the sinc reader's first
   samples cross the onset threshold a frame before the sine's ramp), asserted
   as |difference| <= 64 frames (the onset scan's window). A sampler that cost
   ONE device block more (1024 frames) passes the absolute bound and fails
   this one (sabotage S2b). It is Q5.2's comparison made headless, with an
   instrument whose cost is nil in place of nassau-analogue. The testkit
   gained `assert-audio-onset refChannel="N"` for it (docs/ACTIONS.md).
3. **The ownership half of Q5.1 needs the transport RUNNING to mean
   anything.** With the transport stopped nothing demands a freeze of the
   armed track, so `liveOwnedRefusals="0"` holds even on a live lane that does
   not exclude the track from the frozen sum: that sabotage passes
   `sampler_q5_live_play` and `live_instrument_play` alike (measured). With
   the transport running the readahead freezes root pages, and without the
   exclusion one of them runs the sampler's live-owned processor and is
   refused: `sampler_q5_live_playing` counts 8 there (2 with the install
   taken out: the install's stale is re-frozen by the readahead). That case plays
   along to a running transport (Monitor ON, armed after Play, as
   live_instrument_merge does) and installs a generation while the chain is
   live-owned. Its onset lag is shorter (2324–2774 frames): a playing pump
   paces on the clock (playback inv. 16).
4. **Q5.q1 is gated live** (`sampler_q5_live_generation`): a swap waited for
   300 ms into a one-shot note leaves that voice on the old buffer (0.499971
   / 0.249976, the sine's balance, measured a second after the onset), and
   the next note plays the new one (0.230373 / 0.230373, the saw's). The
   mechanism is the core's (A7: a voice keeps its generation; the replaced
   buffer is parked) behind `applyToInstances`, whose mutex the pump's render
   holds, so the install lands between two live blocks. objects/sampler
   invariant 28 states it.
5. **Measured** (the dev box, 12 cores, other agents' gates running; the
   final form of each case 20 times in a row at load average 5–15, plus the
   sabotage harness's unaffected runs):
   - `sampler_q5_live_play` (stopped): the sampler's onset lag 4646–4936
     frames (96.8–102.8 ms, 25 runs) against 7168; the sine's, same note,
     one frame later in every run (difference −1); channel levels 0.499971
     (the sample's left channel at unity) and 0.707205 (the sine at velocity
     127). The single-track form during development: 4002–5039 frames at
     load average 11–40, live_instrument_play alternating with it 4025–5008.
   - `sampler_q5_live_playing` (running): 2324–2774 frames (48.4–57.8 ms).
   - `sampler_q5_live_generation`: 0.499971 / 0.249976 then 0.230373 /
     0.230373 in every run.
   - `liveOwnedRefusals` 0 and `liveThreadRefusals` 0 in every run of all
     three.
6. **Q5.2, the author's procedure** (Windows 11, the USB keyboard; never an
   agent's to perform or claim). It measures both instruments from ONE key
   press, in ONE take, by ONE clock, so the comparison does not depend on how
   exact any latency compensation is:
   1. *Build.* qbx at a commit with this section (`./ci/build.sh`, or the
      suite's build that pins it), and nassau-analogue's VST3 from the same
      suite build the author played it from before. Note qbx's
      `git rev-parse HEAD` and nassau-analogue's version.
   2. *Device.* The interface and driver nassau-analogue was judged on (ASIO
      if that is what it was), at **48000 Hz** in the driver panel and in the
      project (the live lane refuses a device rate that differs, playback
      inv. 18), buffer **256 frames**. Note the driver name, the buffer the
      panel shows and the output latency qbx's latency readout shows.
   3. *Loopback.* A cable from output 1 to input 1 and output 2 to input 2
      (or the interface's own loopback channel). Input gain so a note peaks
      near −12 dBFS.
   4. *Project.* Run `smaragd --run-actions q5_2_setup.qxa` with the script
      below (track 1: NassauDigital, one one-shot zone over every key, root
      60, layer `smaragd/tests/test_stereo.wav` by absolute path, panned hard
      left; the editor arrives with Q7, so a script is the way to make a
      zone today). Check the project rate is 48000 Hz. Add track 2 by hand: nassau-analogue in slot 0, VCA attack
      at its minimum (1 ms), sustain full, filter open, chorus Off; pan hard
      right. Both tracks: input = the keyboard's MIDI port, any channel;
      Monitor Auto; ARMED. Track 3: an audio track, input = interface inputs
      1+2 (stereo), Monitor **Off** (or it feeds back), armed. Before the
      take, play a key with the transport stopped: both instruments sound,
      one per side (one MIDI input feeding two armed tracks, hard-panned, is
      what `sampler_q5_live_play` does headless).

      ```xml
      <?xml version="1.0" encoding="UTF-8"?>
      <SActionScript version="1" name="q5_2_setup">
        <setup project="new"/>
        <actions>
          <add-track index="-1"/>
          <insert-plugin trackPath="0" slotIndex="0"
                         format="tw" uid="tw.native.nassaudigital"
                         name="NassauDigital" vendor="Nassau"
                         path="" nIn="0" nOut="2"/>
          <add-zone trackPath="0" slotIndex="0" keyLo="0" keyHi="127"
                    rootKey="60" mode="oneshot">
            <layer src="file:C:/path/to/qbx/smaragd/tests/test_stereo.wav"/>
          </add-zone>
          <wait-sampler-generations trackPath="0" slotIndex="0" timeoutMs="15000"/>
          <set-track-pan trackPath="0" pan="-1"/>
        </actions>
      </SActionScript>
      ```
   5. *Take.* Record; after two seconds play C4 ten times, about a second
      apart, short notes; stop. Tracks 1 and 2 now hold the same ten MIDI
      notes, and track 3 a stereo take with the sampler on the left and
      nassau-analogue on the right.
   6. *Read.* Open the take's WAV (the project's recordings folder) in an
      audio editor. For each press i, read Lᵢ and Rᵢ: the first sample at
      which that channel reaches 10 % of its own peak for that note. The
      press is the note's start in track 1's clip: at 120 BPM and 960 ppq a
      tick is exactly 25 frames at 48 kHz, so its frame is 25 × tick, and
      the take's frame 0 is its clip's start on the timeline. Then
      Sᵢ = takeStart + Lᵢ − 25·tickᵢ (the sampler's onset) and
      Aᵢ = takeStart + Rᵢ − 25·tickᵢ (nassau-analogue's), in frames.
      Sᵢ − Aᵢ = Lᵢ − Rᵢ needs no MIDI at all, and is the number the criterion
      is about.
   7. *Record in GATES Q5.2:* the two numbers, median S and median A, in
      frames and ms; beside them the largest |Sᵢ − Aᵢ| of the ten, the buffer
      size, the driver and both commits. Q5.2 holds when |median S −
      median A| ≤ the buffer size (one device block, 256 frames = 5.3 ms).
      Expected from the headless measurement: S slightly EARLIER than A by
      nassau-analogue's 1 ms attack and its 32-frame control block (its
      DESIGN: an event lands in [s, s + 31]), i.e. well under a block. A
      difference near a whole block or more means the sampler is a block
      late, which no headless case has seen.
7. **Sabotages that bite** (each watched failing; the harness writes every
   file from its own saved bytes, touches each file it writes, rebuilds, runs
   the three cases plus `live_instrument_play`, restores and touches again;
   the clean rebuild after the last passes all four; `live_instrument_play`
   passed under every one):
   (S1) the instrument translating no events while the transport is stopped
   — `…_live_play` (no onset on channel 0) and `…_live_generation`;
   (S2) a block's events held back three process() calls — `…_live_play`
   (7991 > 7168; it would pass live_instrument_play's 12288);
   (S2b) held back ONE call — `…_live_play` only by the reference
   comparison (1023 > 64; the absolute lag 5865 passes 7168);
   (S3) `setSample` resetting the core — `…_live_generation` and
   `…_live_playing` (the sounding voice cut: window rms 0);
   (S4) `setSample` dropped while a voice sounds — `…_live_generation` only
   (the next note reads A's 0.499971);
   (S5) the live lane not excluding the arriving track from the frozen sum
   — `…_live_playing` only (`liveOwnedRefusals` 8).
   **Did not bite**: (S6) the live lane not retiring the arriving track's
   queued freeze nodes. Nothing was queued for it in any of the cases; the
   race it closes is not reproduced here.
   S2 and S2b do not bite `…_live_playing`, whose only bound is the
   absolute 7168 (5519 and 3612 under them): the latency claim lives in the
   stopped case, where the reference is.
8. **Not gated**: Q5.2 itself; a block other than the capture backend's
   fixed 1024 frames (ASIO's 256 or 128 are seen only by the author's hand
   check); the rate refusal with a sampler (the capture backend has only the
   project rate; the refusal is the lane's and is gated for every
   instrument); an install on a playing track that is NOT armed (its pages
   are re-frozen by the readahead); live play of a TEMPO-mode zone (its
   stretch generations install like any other; no case plays one); the
   sampler's per-block cost at a large polyphony (C2.6 budgets it in the
   core; the headless notes are single voices). **Untested risk, filed as
   QBX-274**: a sampler asset bounce (Q3) freezes the asset's content
   directly, so if that content holds an ARMED instrument track the freeze
   reaches a live-owned processor, is refused and counted, and the bounce is
   silent for that span. No case builds it. *(Built and gated by QBX-274: the bounce waits for
   the disarm — §11 "QBX-274 as built".)*

### QBX-277 pads (2026-11-03)

The author's pad answers (nassau-digital DESIGN §13, "Settled on 2026-11-03,
pads", nassau-digital#29), built in two PRs: the core grammar first
(nassau-digital#32), then qbx on it. `NASSAU_DIGITAL_GIT_REF` points at
nassau-digital main `eba2961` (#32 merged as `9d55932`; #33 on top is docs only).

1. **The core's `<Pads>` table.** One `<Pad n key/>` row per pad off its
   default key 36 + n, n = 16·(bank − 1) + (pad − 1) counting banks and
   pads from 1. It is written after the zones and only when it has a row,
   so no earlier program, and no golden, moves. The core validates it: n
   and key 0..127, no duplicate n, one table. It also owns the rules a host
   and the later player share: `padKey`, `setPadKey`, `padsOnKey`,
   `padSelectedByKey`, `zonesCoveringKey`. `tw/sampler`'s
   `twSamplerProgramModel` forwards each, so qbx reads no program attribute
   itself (invariant 8). The zone attribute `pad` is still read and written
   and means nothing.
2. **`set-pad-key`** (`n`, `key`) sits beside `set-sampler-view` and edits
   the PROGRAM through `SSamplerProgram::edit`, as the program verbs do:
   - the table travels into an export, unlike the view state;
   - the default key removes the pad's row;
   - its inverse is `set-pad-key` with the previous key.
3. **A pad exists when it has a key.** Six banks, pads 0..95 (the author,
   2026-11-03): `n` above 95 is refused by the core and so by `set-pad-key`.
   Without a row, bank 5 holds pads 0..11. Pads 12..15 of bank 5 (n 92..95)
   have no default key, and once a row gives one a key `set-sampler-view`
   accepts it.
   `set-sampler-view` checks only a pad being chosen, so a view switch is
   never refused over the pad already selected.
4. **Pad landing** (`place-sampler-recording`, target pad):
   - The pad's zone is the zone covering its key, at any velocity.
   - Exactly one zone: its layer 1 is replaced, so every pad on that zone
     hears the take.
   - None: a new one-key zone.
   - More than one: REFUSED with a reason naming the key and the zones.
   - A pad with no key: REFUSED.
5. **A device note selects the pad on its key.** `SSamplerKeyTaps`, which
   sets the last key played, also calls `SSamplerProgram::selectPadByKey`:
   - it switches bank when the pad is in another;
   - on a shared key, the selected pad stays when it is one of them,
     otherwise the lowest-numbered pad is selected;
   - a key no pad plays changes nothing.
   It works in every view. The change is live, not an undo step, and the
   selection it leaves is saved (the author, 2026-11-03). `sampler_q6_view_verbs` injected notes and then landed on the
   selected pad, so it now re-selects that pad after the notes.
6. **Gates**, one .qxa each, all landing through the verb (the recorder's
   half stays gated by `sampler_q6_record`):
   - `sampler_pads_toms`: three pads on one tom zone (45..50, root 48, a
     480 Hz sine), each at its own key, measured at **538.8 / 480 / 403.6 Hz**
     (bands 533–545, 475–485, 399–408).
   - `sampler_pads_record_shared`: a take on pad 5 replaces the shared zone's
     layer 1. No zone is added and no id is spent. All three pads then play
     it at those pitches, the root at the take's level (± 2 %). A take on
     pad 6 replaces it again, and undo and redo are exact.
   - `sampler_pads_refuse_layers`:
     - two velocity zones on key 38 refuse a take, also on a reassigned pad
       and with an explicit `key`, changing nothing and registering no asset;
     - a pad with no covering zone lands a new one-key zone;
     - a wide zone makes the keys covered twice and three times, and both
       are refused.
   - `sampler_pads_reassign`:
     - undo, redo and back-to-default;
     - eight refusals, n 96 and 100 among them, none creating a program
       object;
     - pad 93 (bank 5 pad 13) exists only with a row, and bank 6 is refused;
     - save and reload carry the table and the selection.
   - `sampler_pads_program`: a loaded program carries the table, with rows
     out of order and an unknown row attribute. It is equal to its file
     after the load, through an edit, and after a save and a reload.
   - `sampler_pads_select_key`: the shared-key rule, the bank switch, keys
     no pad plays, velocity 0 and note-off, and the selection saved.
7. **Sabotages that bite**: nine, each watched failing. The harness restores
   every file from its saved bytes and touches it; the cases run each time are
   the six above plus `sampler_q6_view_verbs`.
   - `set-pad-key`'s inverse restores the new key: `reassign`.
   - `padKey()` ignores the table and uses 36 + n: all six pads cases.
   - The pad's zone is the first one-key zone (the Q6 rule):
     `record_shared`, `refuse_layers`.
   - Several covering zones take the first, with no refusal:
     `refuse_layers`.
   - The key tap selects no pad: `select_key`, `q6_view_verbs`.
   - A shared key always selects the lowest pad: `select_key`.
   - The key tap selects only inside the visible bank: `select_key`,
     `q6_view_verbs`.
   - `set-sampler-view` accepts only pads on their default key: `reassign`.
   - The saved program loses its table: `reassign`, `program`.
   - *(Six banks, 2026-11-03)* the core's `setPadKey` taking n up to 127,
     built through qbx: `reassign`.
   Raising qbx's own `kPadBanks` back to 8 bites nothing, and cannot: the
   core has 96 pads, so a pad of bank 6 or 7 never has a key and is refused
   either way. The bound lives in the core.
   The core's own sabotages (ten) are in nassau-digital GATES C1.
8. **Not gated / not built**:
   - No qbx verb exports a program yet. The cases read the program text an
     export writes.
   - The device-note pad selection does not mark the project modified.
   - A library overlay cannot reassign a pad: the core has no overlay verb
     for the table. That is the follow-up QBX-278. *(Built 2026-11-04:
     "QBX-278 as built", below.)*
   - A row on its default key, read from a file, is kept, not normalised
     away (the author's answer). Reassigning such a pad and undoing it removes the row rather than
     restoring it. The pad plays the same key either way, but the program is
     not structurally equal to before.
9. **The author's answers (2026-11-03)** to the four readings this build put
   to them, applied above and in nassau-digital DESIGN §13 (#32):
   - six banks, pads 0..95; the core refuses a larger `n`;
   - device-note selection works in every view and is not undoable, as built;
   - a row already on its default key is kept, as built;
   - pads in a library overlay are the follow-up QBX-278.

### Q7 as built (QBX-279, 2026-11-03)

The author answered four questions about the editor before the build
(nassau-digital DESIGN §13, "Settled on 2026-11-03, editor"): hand selection
is not an undo step; the selection persists after the keys are released until
another key is held, and several held keys select all their zones; the zone
selection is not saved; Key, Map and Pad display and select only, edits go
through the Zone view's knobs, the XML pane and drag and drop (Map edge
dragging is QBX-280). No core change; the core pin stays at `eba2961`.
Contract: `smaragd/main/samplerui/CONTRACT.md`; pluginui's registry is in its
CONTRACT, "The app-editor registry"; objects/sampler gained invariants 29–31.

1. **The registry (§4.11 "pluginui gains a small registry").** As written:
   `spluginappeditors.h`, keyed by descriptor uid, three functions per entry.
   `openParamEditor()`, `editorKindFor()` (a new answer `app`) and
   `restoreOpenEditors()` consult it first. The window, not the registry,
   keeps the `editorOpen` flag, by the native editor's rule.
2. **Layering differs from §4.4 in one edge.** `samplerui` has APP_DEPS
   `{actions, model, objects/sampler, objects/track, pluginui, shell}` and
   APP_ENG base + `{devices, events, plugins, sampler}`. No `servicesui`:
   the default view's SOpt key (`sampler/defaultView`) is read ONCE, in
   `ssamplerwiring::newInstanceView()` (shell), which both the resolver and the
   editor call. `sampler` because the views draw from
   `twSamplerProgramModel` and the knobs span its ranges: tw/sampler gained
   `paramRange()` and `paramIsInteger()`, forwarding the core's table
   (qbx code; no core change). `testkit -> samplerui` for the three verbs.
3. **"A new instance starts in the per-user default view"**, read for a
   program object that exists only from its first edit (§11 Q1 item 2): the
   resolver gives a program object it CREATES the default view, and an editor
   on an instance with no program object shows it. `set-sampler-view`
   naming no view used to restore Key on a fresh object; it now keeps (and its
   inverse restores) the created view. A file without a `view` attribute still
   reads as Key. There is no Options-dialog control for the key yet (see 9).
4. **Hand selection's tap (§4.11)** as written: the window's own
   `MidiInFanout` sink of the track's MIDI input port, with the input's channel
   mask, held only while the window is open, polled every 10 ms. The selection
   is every zone covering a key of the current chord (the core's
   `zonesCoveringKey`), set with `setSelection` directly (§4.11 said "Held keys
   become `select-zones`"; the author's answer 1 replaces that). A key no zone
   covers starts a chord that selects nothing (an empty selection);
   accepted by the author 2026-11-03.
5. **The XML pane** takes ONE element of one of the twelve forward sampler
   verbs (`reinsert-*` and `restore-sampler-values` are left out), refuses an
   undeclared attribute before submitting, fills `trackPath`/`slotIndex` when
   absent and keeps them when written, and submits once. Completion is one
   routine over `knownAttributes()`; `gesture` is left out of it like the
   address.
6. **The knobs and the merge.** The Zone view edits EVERY selected zone
   (DESIGN §2.1's "selected zones" scope; the view shows the first;
   accepted by the author 2026-11-03) and layers
   1..4 of the shown zone, always absolute. A knob is a 1000-step `QDial` over
   the core's range (cutoff log). One drag is one undo step through a new
   merge on `set-zone`/`set-layer`/`set-sampler-program`: same targets, same
   parameter names, same gesture (QBX-206); never for a relative value or an
   asset link. The set verbs now read a script's `gesture="n"`, so the merge is
   gated without the widget too.
7. **Drops**, mirroring §7's pad landing (accepted by the author
   2026-11-03, DESIGN §13): a zone's layer 1 takes the source; a key's one
   covering zone is the target; no zone → a new one-key zone rooted on the key;
   several → refused with the zones named. `asset:` needs `set-layer` to link,
   so a new zone or layer for an asset is ONE composite (the add with an
   explicit id from `nextId`, QBX-265, then `set-layer`). `media:` is refused
   (the media cache's fetch hook is not reachable from samplerui).
8. **Gates**, seven cases, each read through `describe()`/trigger seams over
   the real widgets, sizes as constraints:
   - `sampler_q7_views` (Q7.1): the strip's Edit opens this window, editor
     kind `app`, no slider editor; Key 896×144, Pad 392×432, Map 808×416,
     Zone 760×400, each fixed, the stack pinned to the view shown; a switch is
     one undo step; view and `editorOpen` survive a save and reload; close
     clears the flag.
   - `sampler_q7_default_view` (Q7.1): default `map`, then `pad` for a second
     instance made by a pad-only `set-sampler-view`, an unknown value reads as
     Key; each kept across a reload whatever the setting.
   - `sampler_q7_hand_select` (Q7.2): one key → its zone, two keys → both
     (each zone once, in key order), the chord growing while a key is held,
     persistence after release, replacement by the next key, velocity 0 as a
     release, an uncovered key; one undo takes back a view switch made before
     every key (no undo step added); the tap follows the input and its
     channel, exists only while the window is open and starts empty; a
     sequenced note selects nothing; not saved.
   - `sampler_q7_xml_pane` (Q7.3): one apply = one undo step (`undoIndex`), the
     address implied on a second instance on track 1 or written; five
     refusals add no step; verb and attribute completion.
   - `sampler_q7_knobs`, `sampler_q7_select_views`, `sampler_q7_drop`: the
     knobs and the merge; what the views are handed (gaps included) and their
     presses; the drop rule.
   **Sabotages**: 38, each watched failing, the harness restoring every file
   from its own saved bytes and touching it; 37 bite:
   registry not consulted (all seven); no `app` kind; flag not set; flag not
   cleared; stack not pinned; Map view not fixed; view button without the verb;
   resolver ignoring the default; `set-sampler-view` keeping Key on a fresh
   object; editor showing Key without a program; no chord union; selection
   cleared on release; hand selection as `select-zones`; a closed window still
   refreshing; tap ignoring the channel; velocity 0 as a key; address not
   implied; any verb taken; undeclared attributes taken; completion offering
   the address; offering written attributes; completing inside a value; model
   not filled; no gesture on press; no merge; merge key without the gesture;
   relative values merging; a zone knob setting only the shown zone;
   `paramRange` returning nothing; gaps against 0..127; a bank switch keeping a
   missing pad; two covering zones taking the first; a Map rectangle resolved
   to its key; a drop on a hidden view; a closed window left in the registry;
   `media:` taken; a Key press selecting only the first zone.
   The one that cannot bite: an asset drop without the explicit zone id
   (`add-zone` takes `nextId` anyway, the id the composite's `set-layer`
   names). Two bit only after the cases were sharpened: the implied address
   (the verbs' own `trackPath` default is "0") and completion inside a value
   (a value holding a blank).
   Found by the gates: a window closed with `WA_DeleteOnClose` stays alive in a
   `--test-case` run (no DeferredDelete), so it re-acquired its tap on the next
   `arrangementChanged` and went on selecting zones; it now closes dead
   (`closed_`, signals dropped, registry left at once).
9. **Not gated / not built**:
   - Q7.4 (labels readable, the velocity gap visible) is the author's hand
     check; the cases gate only that the Map view is handed the gaps.
   - Nothing is painted in a gate; the completer popup is never shown.
   - The reopen of an editor saved open (`restoreOpenEditors`) returns under
     `--test-case`; the flag's round trip is gated.
   - `media:` drops and OS file drops; no Options-dialog control for
     `sampler/defaultView` (settable only in the INI, or by `set-option`).
   - A mouse click selecting zones (Key, Map) is an undo step, a held key is
     not; accepted by the author 2026-11-03, as are the empty selection for a
     key no zone covers, zone knobs setting every selected zone, and the drop
     rule.

### QBX-278 as built (2026-11-04): a pad reassignment on a library program is an overlay edit

The author's decision of 2026-11-04 (thinktank; nassau-digital DESIGN §8):
a pad reassignment on a library program is an overlay edit `set-pad` (`n`,
`key`, `key.was`) with `set-program`'s semantics. If the base's key for the
pad is no longer `key.was`, the overlay's key still plays and the edit is
reported drifted. Rebase updates `key.was`. A pad edit is never orphaned.
Flatten writes the resulting `<Pads>` table. `key.was` for a pad with no
base row is its default 36 + n. Undo removes the edit and writes the
previous value back.

1. **Core first** (nassau-digital #35, branch commits `58454e1`, then
   `5a6e895` with hide-pad): the
   overlay verb `set-pad`, `recordPadEdit()`, and `RecordedKind::SetPad`
   (appended). A pad 92..95 with no row has no key, so its `key.was` is
   written `none`. Undo restores the table exactly, rows and order. Doing it
   with `setPadKey(prior)` would drop a base row that sits on its default
   key: QBX-277's known limit, fixed for overlays here.
   `NASSAU_DIGITAL_GIT_REF` is pinned to the BRANCH commit `5a6e895` and
   must be re-pinned to the merge commit once #35 merges.
2. **qbx had no library support at all** before this ticket (§11 "Core
   bump to 793f4ce", item 5: "no qbx verb applies a library overlay yet").
   The ticket needs an instance whose program comes from a library, so the
   smallest one was built (objects/sampler CONTRACT inv. 32):
   - `set-sampler-library path=` makes the instance base + overlay. If the
     instance is already a library, the overlay is kept and only the base is
     replaced: a newer version of the library is reported, and an edit whose
     base value moved is drifted.
   - `rebase-sampler-library` runs the core's `rebaseOverlay`.
   - `restore-sampler-state` puts the whole program state back as text. It
     is the inverse of the two verbs above, of `set-pad-key` on a library,
     and of itself. For an overlay edit, restoring the overlay as it was
     before is exactly "remove the edit and write the previous value back".
   - tw/sampler gained `twSamplerLibrary`, a forwarder over `nd::Program` +
     `nd::Overlay`. Only tw/sampler sees the core, as invariant 1 requires.
   - `assert-sampler-program` gained `library`, `libraryReport` (the drift
     report, exactly), `overlayContains` / `overlayAbsent`, `overlayEdits`
     and `baseVersion`.
3. **`set-pad-key` on a library instance** records `set-pad` through
   `SSamplerProgram::editLibrary()`. The base is not written: the saved base
   keeps its `<Pad n="5" key="36"/>` while the overlay plays 40.
4. **Every other program verb is refused on a library instance**: `edit()`
   refuses, announcing `only a pad reassignment (set-pad-key) is an overlay
   edit so far`. A write into `model()` would be recomputed away by the next
   overlay edit and could never be what the user meant. Routing
   set-zone / set-layer / set-sampler-program / add / remove / recording /
   asset links into the core's overlay verbs is not this ticket.
4a. **`hide-pad n=`** (the author's answer of 2026-11-04 to question 3
   below; the core's `<hide-pad n/>`, hide-zone's mechanics). Pad n's BASE
   `<Pads>` row is left out of what plays: the pad goes back to its default
   key, or a pad 92..95 ceases to exist. The base keeps the row; undo puts it
   back where it was; core flatten drops it; a base without the row orphans
   the hide (`#i hide-pad orphaned n` in the report) and rebase leaves the
   orphan alone. Only on a library instance. Refused with a reason: a pad
   with no base row, including one only an overlay `set-pad` gave a row, and
   a row that does not play now (already hidden, or `set-pad` put it on its
   default). Interactions follow the simplest reversible reading: a set-pad
   after the hide records the default as `key.was`; a hide after a set-pad
   of a base row removes the row the set-pad changed.
5. **Persistence.** `<library><base>CDATA</base><overlay>CDATA</overlay>
   </library>` is written after `<program>`, and `<program>` keeps the
   applied program for a reader that does not know `<library>`. The element
   is written only for a library instance, so every other file is
   byte-unchanged. On load the truth is base + overlay. A `<library>` the
   core refuses makes the program unreadable (invariant 10) and is written
   back verbatim (not gated). The library FILE is read once, when the verb
   runs, and remembered for the redo. It is never written and never re-read
   on load.
6. **Gate**: `qxa.sampler_library_pads`, which checks:
   - an unreadable library is refused and creates no program object;
   - the instance becomes a library (pads `5:36`, report `""`);
   - `set-pad-key n=5 key=40` writes `<set-pad n="5" key="40" key.was="36"/>`,
     the overlay names its base path, and `baseVersion` 3 is stamped with the
     first edit;
   - a second edit of the same pad gets `key.was="40"`, the overlay's value
     and not the base's;
   - `n=1` gets `key.was="37"`, the default;
   - undo and redo of each are exact (the program equals its capture, the
     verb leaves and returns, `baseVersion` leaves with the first edit);
   - refusals (n 96, key 128) change nothing;
   - `set-zone` is refused on the library instance;
   - save and reload: the file carries `<library>`, the base row 36 and the
     overlay verb, and the reloaded program equals its capture and is
     installed;
   - `set-sampler-library` onto version 4 (pad 5 moved to 42) reports
     `libraryVersion 3->4; #0 set-pad drifted key 36->42` while pad 5 still
     plays 40, with undo and redo;
   - `rebase-sampler-library` clears the report, writes `key.was="42"` and
     `baseVersion` 4, and changes nothing that plays, with undo and redo;
   - a second save and reload keeps the rebased state;
   - rebase on an instance that is not a library is refused.

   `qxa.sampler_library_hide_pad` (hide-pad):
   - hide 93 (key 70 then plays only pad 34's default) and 5 (back on 41);
   - pad 93 can no longer be selected;
   - undo and redo, exact;
   - a set-pad after the hide gets `key.was="41"`;
   - the refusals: off a library, no program, no base row, already hidden,
     n 96, no n;
   - save and reload carry the hide and the base row;
   - version 2 (no row 93) reports `libraryVersion 1->2; #0 hide-pad orphaned
     93`, and rebase keeps `#0 hide-pad orphaned 93`.

   `action_roundtrip_test` covers the four new verbs.
7. **Sabotages**: 14, run through a harness that restores every file from its
   saved bytes and touches it. The cases run each time are
   `sampler_library_pads`, `sampler_pads_reassign`, `sampler_pads_program` and
   `action_roundtrip_test`. Thirteen bite, each only `sampler_library_pads`:
   - `set-pad-key` skipping the overlay branch, with `edit()` letting it
     through (writes the base), and again with `edit()` refusing;
   - `recordPad` reading the bare base instead of base + overlay;
   - the inverse being `set-pad-key` with the prior key, a second overlay edit
     instead of a removal;
   - `edit()` not refusing on a library;
   - save writing no `<library>`;
   - load ignoring `<library>`;
   - a new base dropping the overlay;
   - the report leaving out drift;
   - rebase not rebasing;
   - `restore-sampler-state` ignoring the overlay;
   - `editLibrary` keeping the old applied program;
   - the overlay naming no base path.

   The one that cannot bite: `set-sampler-library` re-reading the file on a
   redo instead of the text its first apply read. The file does not change
   during a case, and no `.qxa` verb writes one.

   hide-pad: six more, all bite in `sampler_library_hide_pad`:
   - not refused off a library;
   - the base-row check made against what plays;
   - the inverse restoring the state after the hide;
   - hide-pad recording nothing;
   - the report leaving out orphans;
   - `readXml` ignoring `n`.

   Two of them (the off-a-library refusal and the base-row check) bite only
   on the refusal's reason text. They are redundant defences:
   `editLibrary()` refuses off a library, and the core refuses a row that
   does not play.

   The core's own sabotages (12 set-pad, 9 hide-pad) are in nassau-digital
   GATES C8.
8. **Not gated / not built**:
   - The other program verbs as overlay edits on a library instance:
     QBX-282.
   - No flatten verb in qbx, and no greyed orphan display in the editor. The
     editor's Pad view shows the applied table; nothing marks a drifted pad.
   - An orphaned or refused overlay edit cannot be made from qbx: only
     set-pad, which is never orphaned.
   - The library is never re-read on load. A newer file on disk is seen only
     when `set-sampler-library` runs again (question 2 below).
   - An unreadable `<library>` kept verbatim is built but not gated.
9. **The author's answers (2026-11-04)** to the four questions this build
   put:
   1. `key.was="none"` for a pad 92..95 with no base row: accepted as built.
   2. Keep the saved library copy and never re-read the file on load:
      accepted as built.
   3. `hide-pad`: build it (item 4a).
   4. The other verbs as overlay edits: filed as QBX-282.
10. **Question left by hide-pad** (the simplest reversible reading was
   built): a hide after a `set-pad` of the same base row removes the row the
   set-pad changed, so both edits stay in the overlay, the later one winning.
   A set-pad after the hide records the default as `key.was`.
11. **The `-j4` flakes seen in the gate run**: `sampler_q7_hand_select`,
   `_select_views` and `_views` race on the per-user `sampler/defaultView`
   that `sampler_q7_default_view` writes (QBX-281). They pass serially.

### QBX-274 as built: a bounce over an armed track waits (2026-11-04)

Found by Q5 (§11 "Q5 as built", item 8): a Q3 bounce freezes the asset's
content on a worker, and when that content holds a track the live lane OWNS
(armed, proposal 21 D4) the processor refuses the freeze and answers silence;
that silent bounce was installed as a generation. The author's answer
(2026-11-04): DEFER the bounce until the track is disarmed; the layer keeps
its previous generation and is marked waiting; the bounce runs by itself on
the disarm; a first bounce with no previous generation stays silent until the
disarm, and is reported. For an offline render meanwhile the first answer
("it hears the previous generation and logs it") was replaced by the author's
decision on #346 (item 5): the render bounces fresh. objects/sampler
invariant 33 states it.

1. **Measured on main 8b891a9a** (`sampler_armed_bounce_waits`' fixture: an
   asset windowing a master instrument track; the sampler on another master
   track). Arming the track MOVES its content epoch (the live exclusion
   stales it), so the arm alone makes the asset due: generation 2 was
   installed and the sampler's page read rms **0**, `liveOwnedRefusals` **2**;
   after an edit while armed, generation 3, rms 0, refusals **4**. The race
   (`sampler_armed_bounce_race`, a held first bounce released after the arm):
   generation 1 installed, rms 0.
2. **Two checks, one hook.** `ssampler::liveOwnerOf(body)` (installed by the
   shell over `SLiveMonitor::liveOwnedTracks()` and the plain child/content
   walk — never the sampler hops: a second sampler in the content plays its
   own installed generation) is asked BEFORE a bounce starts (no job, no
   `renders` count) and AFTER it finished, on the main thread (owned by then:
   the result is discarded). The second exists for an arm that lands while a
   bounce runs.
3. **Why not count the worker's own refusals.** The first build did: a
   per-thread twin of `liveOwnedRefusals` read around the bounce. The race
   case measured it blind — the asset body's own capture (`SCut`, what a
   placement plays) froze the armed track first, on its own thread; the
   silent page landed in the track's page cache at the current epoch, and the
   bounce read it from there. Zero refusals on the bounce's worker, a silent
   generation installed. The engine change was dropped; ownership is asked
   again instead.
4. **The disarm.** `SApplication::liveLanesMayHaveChanged` (arm-track is its
   only writer; a superset signal) calls `ssampler::liveOwnersMayHaveChanged()`,
   which re-asks the hook for every waiting layer of every program (a
   main-thread registry of the program objects, kept by their constructor and
   destructor) and bounces the freed ones AT ONCE — gated by `renders` being 2
   before any time has passed after the disarm. A waiting layer is not made
   due by edits meanwhile (the debounce would re-ask and flap `rendering`); a
   START (settle, the debounce, the disarm) re-asks through the before-check.
   The ownership is released when the disarm is ASKED for (refresh's disarm
   half, before its tail), so the signal raised right after it already sees
   the track free.
5. **What a render hears: it bounces fresh** (the author's decision of
   2026-11-04, on #346). On main the render was already correct:
   `startRender()` suspends the live lane BEFORE the settle, so nothing is
   live-owned during it, and the suspension moves the content epoch, so the
   settle re-bounced the asset as it is (main: the render heard the edit,
   0.279253). The first build followed the first answer literally — a
   render's suspended tracks counted as owned, the render heard the previous
   generation (0.558505) and the barrier logged "the render hears the PREVIOUS
   generation" — which cost DESIGN §6.1's byte identity against a render in a
   fresh process. Decided: during an offline render nothing counts as
   live-owned (`liveOwnedTracks()` is the closure only, never `suspended_`),
   the render's settle bounces the waiting layer like any due one (the
   barrier's `waited … for <n> sampler generation(s)` line counts it), the
   render hears the edit and the wait is over; renders are byte-identical
   armed, disarmed and from the project loaded back (gated). Live playback
   while armed still keeps the previous generation and waits. **Reading
   taken** (simplest, listed for the author): the generation the render
   bounced is a correct bounce and STAYS installed for live playback after
   the render; the resume is a fresh arm that moves the epoch again, so the
   next action makes the layer wait again, still playing that generation (the
   disarm then re-bounces the same material). The "PREVIOUS generation" /
   "NO generation" barrier lines and the re-check after a render's resume are
   gone; the one wait line left is the program's own `bounce WAITS`, which
   only a real wait writes.
6. **Not saved.** The wait is live state; a loaded project has nothing
   live-owned (D9), so a reloaded link bounces as before.
7. **Gates** (each watched failing on main, item 1):
   `qxa.sampler_armed_bounce_waits` — the before-check, the previous
   generation kept and audible (meter page 0.549807; main 0), the edit while
   armed waiting (a settle without a render re-asks silently), the render
   while armed bouncing fresh (0.279253) and its generation kept for playback
   (meter 0.274904), the disarm bouncing at once (`renders` before any time
   passes), a first bounce while armed (no generation, reported, undo/redo of
   its `set-layer`, its zone removed and restored, then bounced fresh by a
   render), and the same bytes: the armed render equals the disarmed one and
   a render of the saved project loaded back. `qxa.sampler_armed_bounce_race`
   — the after-check (DISCARDED, waiting, no generation, the meter 0;
   `minLiveOwnedRefusals="1"`: the guard did fire), the disarm as the ONLY
   trigger (the case runs at `SMARAGD_SAMPLER_BOUNCE_DEBOUNCE_MS=60000`,
   because the arm makes the layer due and the default debounce would
   supersede the held bounce before its release), and a waiting layer that a
   settle without a render leaves waiting and the render's settle bounces
   fresh. `liveOwnedRefusals` is not bounded at 0 in either: the asset body's
   own `SCut` capture is refused while armed whatever the sampler does
   (QBX-283). The testkit gained `assert-sampler-layer waiting= waitingFor=`
   (appended to the reported line).
8. **Sabotages** (the harness writes each file from its own saved bytes,
   touches it, rebuilds, runs both cases, restores and touches; the clean
   rebuild after the last passes both). **All bite**, re-run after the
   render decision: (S1) no before-check — both (the after-check still saves
   the sound in `…_waits`, but `renders` and the "(before the job)" line
   fail); (S2) no after-check — `…_race` only; (S4) the disarm signal not
   connected — both; (S6i, the inverse of the first build's S6) a render that
   still counts suspended tracks as owned — both (the render hears the
   previous generation, and `…_waits`' byte identity fails); (S7) a waiting
   layer made due by edits — both (`rendering` 1); (S8) the wait announced
   every time — `…_waits`; (S9) a wait keeping the layer due — `…_race`;
   (S10) a layer re-pointed to a non-link keeping its wait (the undo) —
   `…_waits`; (S11) a removed layer keeping its wait — `…_waits`; (S13) the
   re-check freeing nothing — both; (S14) the hook's walk finding nothing —
   both. (The first build's S5, the re-check after a render's resume, and
   S12, the barrier's wait lines, went with the code they sabotaged.)
9. **Not gated / not covered**: an arm and its disarm both inside one bounce
   (1–11 ms) — the after-check sees nothing, the disarm's epoch move
   re-bounces within the debounce; a bounce during playback. Found and NOT
   fixed: the asset body's own capture (`SCut`) of an armed track is refused
   and counted, so a PLACEMENT of such an asset plays silence while the track
   is armed — filed as QBX-283.

### QBX-269 as built: the cycle walk follows routing edges (2026-11-05)

The question (QBX-267 item 7, filed 2026-11-02): can a routing edge — a
return's aux source, a sidechain key, a send — make a sampler's linked asset
depend on the sampler's own track output? **Yes**, and it is a live loop, so
the walk now follows those edges, at link time and in the late check, and the
routing verbs that would close one refuse it.

1. **Why it can.** A bounce freezes the asset CONTENT's root component (§11
   Q3 item 2). For an asset over an arrangement root every routing edge stays
   inside the root (`add-send` resolves its send lane in the source's mixer;
   `set-return-source` and `set-plugin-sidechain` refuse "another
   arrangement"; the mixer's pass leaves a source outside its tree unwired), so
   the containment walk already reaches every lane the root's sum can hear.
   But an asset may be over a TRACK or a FOLDER (`create-asset container="1"`),
   and a return or a keyed slot inside it may tap a lane OUTSIDE it — in
   particular the sampler's own track: a return of its aux output (Q8), or a
   duck keyed from it. A send lane is in no folder, so it enters an asset only
   as the source of such a return or key, and then its senders are heard too.
2. **Measured, before the fix** (scratch case, now section A of
   `sampler_routing_cycle_link`): a probe sampler linking an asset over a
   return of Drums' aux 1 plays Drums' kick in its bounce (RMS 0.5471 in the
   kick window, `test_clipsaw.wav` is 0.5485; 0 before it) — the bounce hears
   the routing edge. Drums' OWN layer linking that asset was ACCEPTED, and the
   layer then re-bounced itself for ever: generations 1, 2, 3 … one per 2 s
   of idle and one more per render, `rendering` never 0 (the install stales
   Drums, the D7 walk carries that over the aux edge into the return, the
   return's epoch moves the key, and the next bounce is due). So this is not
   a render-time recursion (`FreezeContext` would break that) but a
   generation feedback with no fixed point, and the audio a render hears
   depends on how many generations ran: refused, as every other sampler cycle
   is (the author's ruling of 2026-11-01).
3. **What counts as an edge** (`ssampler::setLaneRoutingSourcesHook`, the
   shell's, beside the lane-programs hook — which lanes feed a lane is
   objects/track's and objects/mixer's knowledge): for a lane, its aux source
   if it is a return; the key lane of each keyed slot; and for a SEND lane,
   every lane of its arrangement holding a tap that names it. The model's
   edges, not today's wiring: a DISABLED tap counts (`set-send enabled="true"`
   enables it without a cycle walk), and so does a source the pass leaves
   unwired for being outside the arrangement (a move can bring it home). A
   send FROM a lane is NOT an edge into it: the send feeds the send lane, and
   the bounce hears only the lane's own output (gated, section D). This
   answers the ticket's "does a send from inside an asset count" from the
   code, not as a product choice.
4. **The wording.** The hops go into the reason in path order: `the return
   "R" taps "S"`, `"K" is keyed from "S"`, `"S" sends to "L"`, beside QBX-266's
   `the sampler on "T" links "A"`. model's `via` keeps its meaning — empty
   when the path took no SAMPLER hop — so a cycle through routing edges and
   placements alone is worded as a plain reference cycle (the shell's reach
   walk clears it; `assetReachesTrack` gained a `samplerHop` out-parameter).
5. **The routing verbs that ask** (after their own routing-graph check, which
   keeps its wording for the cycles it sees; the new check is the one for the
   cycles it cannot: through a sampler link or a placement). Adding the edge
   X ← S closes a cycle exactly when S already reaches X, asked as
   `sarrangements::reaches(S, X)` before anything mutates:
   - `set-return-source` (X the return, S its source) — "set-return-source :
     refused, routing S into the return R would close a sampler asset-link
     cycle (<hops>)" / "…a reference cycle";
   - `set-plugin-sidechain` (X the keyed track, S the key lane) — "…keying K
     from S would close …";
   - `add-send` (X the send lane, S the sending lane), disabled taps
     included — "…sending S to L would close …".
6. **The routing verbs that cannot close one, and why.** `add-return-track`
   puts the return into its source's own parent (a send lane's: the root), so
   whatever reaches the new return already reached the source by containment;
   `add-send-lane` makes a lane with no edge; `set-send` never changes a tap's
   destination, and the tap it edits was asked when it was added;
   `clear-return-source`, `clear-plugin-sidechain`, `remove-send` and every
   inverse-only `restore-*` remove edges or write a past state.
7. **The containment and placement verbs see routing edges with no change of
   their own**: they ask the same walk (QBX-267 item 1). Gated for
   `reparent-track` (a keyed track moved into the folder a sampler on its key
   lane links) and `place-asset` (a plain cycle through a key: the asset over
   a track keyed from the lane it is placed on — the routing graph has no
   placement edges and did not see it). By the same walk a move now also
   refuses the same-arrangement shapes proposal 55 D7 already calls cycles —
   a return moved into its own source folder, a keyed track moved into its
   own key source — which the routing verbs refuse to build but a move used
   to build, leaving the pass to drop the edge and the route silent. That
   behaviour change was **accepted by the author 2026-11-05** (keep the
   refusal; the rejected design is "accept and let the mixer pass unwire
   it") and is gated by `qxa.sampler_routing_cycle_d7_move`.
8. **Gates** (each refusal: the verb refused, its line, the state unchanged; a
   positive control on a lane no asset holds, with undo and redo; the
   refused edit accepted once the sampler lets go):
   `qxa.sampler_routing_cycle_link` (set-layer: A aux, B key, C key from a
   send lane, E through a disabled tap; D a send from inside the asset,
   accepted; the probe's audio as the premise; after the unroute Drums links
   the return's asset and bounces exactly once),
   `qxa.sampler_routing_cycle_return`, `…_sidechain`, `…_send` (each with
   the sampler cycle, the plain one through a placement, the control and the
   release), `qxa.sampler_routing_cycle_late` (reparent-track, place-asset),
   `qxa.sampler_routing_cycle_d7_move` (item 7's D7 shapes refused at a
   reparent-track with their "reference cycle" line, the route still wired
   and no `[ROUTE] cycle` drop; a move into a folder that is not the source,
   with undo and redo; the release once unrouted). place-asset cannot build a
   D7 shape without a placement, and its routing cycle is `…_late`'s.
9. **Sabotages that bite** (each watched failing; the harness writes every
   file from its own saved bytes, touches every file it writes, rebuilds,
   runs the five cases plus eight bystanders — `sampler_q3_link_cycle`,
   `sampler_q3_asset_link`, `sampler_late_cycle_place_asset`,
   `…_reparent_track`, `…_dissolve`, `return_track_refusals`,
   `sidechain_refusals`, `send_tap_model` — restores and touches again; the
   clean rebuild after the last passes all thirteen):
   (S0) the six source files as on main — all five fail, `…_return` and
   `…_sidechain` by hanging until the 300 s timeout (the accepted cycle): the
   "watched failing on main" for every case; (S1) the shell not installing
   the routing hook — `…_link`, `…_send` (its cycle runs through a key edge)
   and `…_late`, while `…_return` and `…_sidechain` pass, their cycles needing
   no routing hop beyond the edge being added; (S2) set-return-source's check
   off — only `…_return` (timeout); (S3) set-plugin-sidechain's — only
   `…_sidechain` (timeout); (S4) add-send's — only `…_send`; (S5) the aux
   edge not followed — only `…_link`; (S6) key edges not followed — `…_link`,
   `…_send`, `…_late`; (S7) a send lane's senders not followed — only
   `…_link`; (S8) the rejected alternative "today's wiring": enabled taps only
   — only `…_link` (section E); (S9) a routing-only path worded as a sampler
   cycle — `…_send` and `…_late` (the plain sections of `…_return` and
   `…_sidechain` take no routing hop, so their `via` is empty either way);
   (S10) the rejected alternative "a send FROM a lane is an edge" —
   `…_link` (section D refused) and the bystander `send_tap_model`. The other
   bystanders passed under every sabotage. Added for the D7 case: (S0) on
   main `…_d7_move` fails (both moves accepted); (S11) the rejected design,
   reparent-track refusing a routing-only cycle no longer (accept, and let
   the pass unwire it) — only `…_d7_move`.
10. **Not gated / not covered.** A project FILE that already holds such a
    cycle loads as it is (as QBX-267's). Found and NOT fixed here (filed as
    QBX-285, fixed there: see "QBX-285 as built" below): the QBX-274
    live-owner check (`ssampler::liveOwnerOf`) walks child and content links
    only, so a bounce of an asset holding a return (or a keyed track) whose
    SOURCE is armed is not deferred — it freezes a live-owned source and
    hears silence there.

### QBX-285 as built: a bounce over a tapped armed source waits (2026-11-06)

QBX-269's item 10 found that QBX-274's live-owner check walked child and
content links only, while a bounce also hears what the asset's returns and
keyed slots tap.

1. **Measured on main a7251f4c** (`sampler_armed_routing_waits` there):
   arming "Src", the source a return and two keyed slots inside three linked
   assets tap, made the three layers due (the arm stales Src, and proposal
   55's D7 walk carries that into the return and the keyed tracks) and each
   bounced at once, with no wait: generation 2, and the meter page of the
   return's layer read rms 0, the silence an armed source answers a freeze
   with. The race (`sampler_armed_routing_race`) installed both held first
   bounces after the arm.
2. **The fix.** `ssampler::assetHears(body, track)` is the walk a freeze
   hears through: child and content links plus, for every lane passed, the
   lanes the QBX-269 hook (`setLaneRoutingSourcesHook`) names — a return's
   aux source, each key lane, a send lane's senders. No sampler hops (a
   second sampler plays its own installed generation) and no outgoing sends
   (a send feeds the send lane, not the lane's output). The shell's
   live-owner hook asks it instead of the plain walk, so both QBX-274 checks
   — before the job (`startBounce_`) and after it (`installFinished_`) — and
   the re-ask on `liveLanesMayHaveChanged` (`recheckWaiting`) see a tapped
   armed source with no change of their own.
3. **The re-ask.** A re-ask that wrongly freed a layer whose tapped source is
   still armed would do little harm: `checkLinks_` bounces it, the
   before-check defers it again at once. What shows it is the "no longer
   live-owned" line, which the case asserts ABSENT after arming and
   disarming another live instrument (assert-log reads the records of the
   action just before it, so each `arm-track` is followed by one).
4. **Gates.** `qxa.sampler_armed_routing_waits` (RUN_SERIAL, capture speed
   1): an aux edge (layer 2, with the meter: the previous generation plays,
   rms 0.4296), a key edge (layer 4) and a key from a send lane Src sends to
   (layer 6) each wait with `waitingFor="1"`; another live instrument armed
   and disarmed leaves them waiting; an asset over a track that only SENDS
   to that lane bounces under the arm (layer 8); the disarm frees the three
   and each re-bounces (generation 2). `qxa.sampler_armed_routing_race`
   (debounce 60000, as `sampler_armed_bounce_race`): both first bounces held,
   Src armed, released — both DISCARDED and waiting; the disarm alone bounces
   them.
5. **Sabotages that bite** (the harness writes every file from its own saved
   bytes, touches every file it writes, rebuilds, runs both cases plus
   `sampler_armed_bounce_waits`, `sampler_armed_bounce_race`,
   `sampler_routing_cycle_link`, `…_late`, `…_send` and
   `sampler_q3_asset_link`, restores and touches; the clean rebuild after
   the last passes all eight): (S0) the three source files as on main — both
   cases; (S1) the aux edge not followed by `assetHears` — both; (S2) key
   edges not followed — both; (S3) a send lane's senders not followed —
   `…_waits` (layer 6); (S4) the rejected design, outgoing sends followed —
   `…_waits` (layer 8 held); (S5) the before-check off — `…_waits` and both
   QBX-274 cases; (S6) the after-check off — `…_race` and
   `sampler_armed_bounce_race`; (S7) the re-ask answering "not owned" —
   `…_waits` (the "no longer live-owned" line after the other arm). The
   QBX-269 cases passed under every sabotage: the cycle walk is untouched.
6. **Not gated / found.** The sibling for a PLACEMENT of the asset (its
   `SCut` capture of an armed track) is QBX-283, unchanged. Found while
   writing the gates: `assert-log`'s window is the action just before it, so
   the "would close" absence checks of QBX-269's `sampler_routing_cycle_*`
   releases (each placed after an `assert-*`, not after the verb) check
   nothing; the refusals themselves are gated as stated.

### QBX-282 as built (2026-11-07): every program verb on a library instance is an overlay edit

QBX-278 made a library instance accept only two overlay edits, `set-pad` and
`hide-pad`. Every other program verb was refused there, and so were
recordings and asset links. This ticket routes all of them into the user's
overlay. It uses the core verbs that already exist (`set-zone`,
`set-layer`, `set-program`, `add-zone`, `add-layer`, `hide-zone`,
`hide-layer`) and adds a flatten verb.

The phase-1 analysis put nine questions to the author, recorded in
nassau-digital DESIGN §8 under "Settled on 2026-11-07 (the author, QBX-282)",
#36. The answers to questions 1–8 took the recommended option; question 9
went the other way (add flatten now):

1. An asset link is qbx's own `src="link:N"` in an overlay `set-layer`, with
   `src.was` the base's src. The link table stays qbx's. A link stays held
   and saved while ANY overlay verb names it, orphaned ones included.
2. A recording lands as DESIGN §7 says, written as overlay ops.
3. Removing a zone or layer the overlay itself added records a hide of its id.
4. One gesture leaves one verb per target, with the `.was` from before the
   gesture. Separate edits still append.
5. An explicit `add-zone id=` is accepted on a library only when it is the
   overlay's next id. The editor's drop predicts its ids from it.
6. Ids are never reused: an undo keeps the overlay's `nextId` advanced, and
   the redo restores the same ids.
7. One qbx verb is one undo step.
8. A newer base that took an overlay id is accepted. The colliding add is
   refused and reported, and later verbs naming the id apply to the base's
   zone, drifted.
9. **Flatten, built now**: `flatten-sampler-library`.

**No core change.** The core pin stays at `c3cf9e6`, and nassau-digital #36
is docs only. Contract: objects/sampler invariant 35. Verbs: docs/ACTIONS.md.

1. **tw/sampler.** `twSamplerLibrary` gained these methods, each a forwarder
   to the core's record*() on what plays now (base + overlay):
   - `recordSet()`;
   - `recordAddZone()`, from attribute text like `addZone()`. An explicit
     `id` is accepted only when it equals `nextOverlayId()`;
   - `recordAddLayer()`;
   - `recordHideZone()` and `recordHideLayer()`;
   - `nextOverlayId()`, the core's own choice made by a dry-run
     `recordAddZone` on copies, so there is no second rule;
   - `overlayNextId()` and `raiseOverlayNextId()`;
   - `overlaySrcs()`;
   - `flattened()`, the core's `flatten()`, which also names the dropped
     edits.

   `twSamplerProgramModel::reinsertZone` / `reinsertLayer` now accept an
   overlay-range id above `nextId`. A flattened program carries such ids, and
   undoing their removal must work.
2. **The verbs** (`ssampleractions.cpp`). On a library instance each verb
   records through `editLibrary()`, and its inverse is
   `restore-sampler-state` with the state before:
   - `set-zone` / `set-layer` / `set-sampler-program` record set-zone /
     set-layer / set-program;
   - `add-zone` / `add-layer` record adds, and cache the state after for the
     redo;
   - `remove-zone` / `remove-layer` record hides;
   - `reinsert-*` and `restore-sampler-values` stay refused (`edit()` refuses
     on a library, with a new reason).
   `place-sampler-recording` and the editor's drop needed nothing beyond
   their children, except that the drop now predicts from `nextOverlayId()`.
3. **The gesture.** The undo stack merges a gesture after each step has
   applied, so each step appended its own verbs. Sabotage S2 below shows the
   rejected design leaving 1000, 2000 and 3000 in the overlay. Now a set verb
   on a library notes the gesture's start in
   `SSamplerProgram::libraryGesture()`, which is live state and not saved. A
   later step with the same `mergeKey()` that finds the instance exactly as
   the previous step left it records again from that start.
4. **Ids.** `restoreProgramState()` from one library state to another keeps
   the overlay's `nextId` at least where it was. That is the core's
   `undoRecordedEdit` rule, applied to qbx's whole-state inverse.
5. **Links.** `namedLinks_()`, which decides what is pinned and saved, also
   reads every overlay verb's `src`. This is the one deliberate exception to
   "a link held only while in use", made because an orphan may apply again.
   `heldLinks()` exposes it to the testkit.
6. **Flatten.** The instance becomes `{library=false, program=flattened}`
   through `restoreProgramState()`. Orphaned, refused and unknown edits are
   dropped and announced. A link only such an edit named is unpinned, and
   its body is kept weak, so the undo can name it again. DESIGN §8 settles
   this: flatten drops orphans, and nothing in the result names the link.
   The undo restores the library, base and overlay byte for byte (the
   current state is not a library, so no `nextId` floor applies).
7. **Gates**: six new cases on a library instance. Each covers undo/redo,
   save/reload and a newer library plus rebase:
   - `sampler_library_set_values`: one zone, a list, ALL, relative values,
     set-layer, set-program, the refusals, ONE gesture leaving ONE verb per
     target; v2 drifts three edits and orphans one; rebase.
   - `sampler_library_structure`: add-zone and add-layer in the overlay
     range; the explicit-id rule; no reuse after an undo and the same ids on
     redo; hides of base and overlay objects; the plain inverses refused; v2
     orphans; v3's colliding 1000000 (add refused, the later set-zone
     drifted 0->5); rebase; reload.
   - `sampler_library_link`: `link:1` in the overlay; the cycle refusal;
     held across an orphaning v2, two reloads and a rebase; played again
     under v1.
   - `sampler_library_recording`: a key-view take as an overlay add-zone; a
     pad-view take replacing base layer 2 by an overlay set-layer; v2 drift;
     rebase.
   - `sampler_library_drop`: the editor's composite drop on overlay ids, no
     reuse after undo; a base layer linked; v2 drift; rebase.
   - `sampler_library_flatten`: the flatten itself, with ids and links kept
     and undo byte-exact; plain verbs afterwards, including the removal of
     1000000 and its undo; save and reload as a plain program; an orphaned
     link dropped.

   `sampler_library_pads` now checks the refusal of a plain inverse instead
   of a `set-zone`. `assert-sampler-program` gained `captureLibrary` /
   `libraryEqualsCaptured` (with `ignoreNextId`), `overlayNextId`,
   `nextOverlayId`, `libraryBaseContains` / `libraryBaseAbsent` and
   `heldLinks`. `action_roundtrip_test` covers the new verb.
8. **Sabotages.** 23, run through a harness that restores every file from
   its own saved bytes and touches it. The cases run each time are
   `sampler_library_*`, `sampler_q7_drop`, `sampler_q1_verbs`,
   `sampler_q1_zone_id` and `action_roundtrip_test`. **All 23 bite**; the
   case(s) each one breaks are in brackets:
   - S1, set verbs skipping the overlay path: every new case.
   - S2, the rejected 4(b), every gesture step appending its own verbs:
     [`…_set_values`].
   - S3, the rejected 6(b), restore letting `nextId` fall back:
     [`…_structure`, `…_recording`, `…_drop`].
   - S4 / S5, an add's redo recording again: [`…_structure`, plus
     `…_recording` and `…_drop` for add-zone].
   - S6, the explicit id not checked: [`…_structure`].
   - S7–S10, remove-zone / remove-layer / add-layer / add-zone going through
     `edit()`: [`…_structure`, plus `…_flatten`, `…_drop` and
     `…_recording` where they use it].
   - S11, the rejected T4, links held only for what plays: [`…_link`,
     `…_flatten`].
   - S12, the drop predicting from the base's nextId: [`…_drop`].
   - S13, `recordSet` on the bare base: [four cases].
   - S14 / S15 / S16, flatten ignoring the overlay / keeping
     `libraryVersion` / its undo restoring the flattened state:
     [`…_flatten`].
   - S17, the overlay-range reinsert refused: [`…_flatten`].
   - S18 / S22, an edit's inverse being the state AFTER it: [three cases
     each].
   - S19, remove-zone hiding a layer: [`…_structure`, `…_flatten`].
   - S20, `nextOverlayId` reading the stored `nextId` (a second rule):
     [`…_structure`].
   - S21, the gesture's start being the step before: [`…_set_values`].
   - S23, `edit()` not refusing on a library: [`…_pads`, `…_structure`].
9. **Not gated / not built / known.**
   - The editor's greyed display of orphaned and drifted edits, and an edits
     list: out of scope (the author, 2026-11-07).
   - The recording case drives `place-sampler-recording` directly with the
     take's file and key. The capture itself is the Q6 cases'.
   - The pad landing's `set-layer` is built through `makeByName`, whose
     attribute order is QDom's hash order. So the ORDER of the
     parameter/`.was` pairs in that overlay verb can differ between
     processes. What it means and what it plays do not change, and the saved
     text is kept as written; the case asserts each pair on its own.
   - The gesture rule's "exactly as the previous step left it" check has no
     case of its own. Gesture tokens are unique, so a different edit between
     two steps of one gesture cannot be reached from a script.
