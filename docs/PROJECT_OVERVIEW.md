# Smaragd — Project Overview

**Smaragd** is a Qt 6 / C++17 digital audio workstation. The audio engine is a
static library tree under `smaragd/tw303a/`; the application — the document
model, the arrangement UI, the mixer, plugin hosting and the scripting runtime
— is under `smaragd/main/`. It builds with CMake and runs on Windows (WASAPI,
ASIO), Linux (ALSA) and macOS (CoreAudio).

> **This page is an orientation, not a record.** For the module map read
> [`docs/ARCHITECTURE.md`](ARCHITECTURE.md); for designs, `plan/proposed/`,
> each plan carrying its own corrections from the build. For what has been
> implemented and when, read **YouTrack project QBX** and the thinktank
> notebook `qbx2` — [`plan/STATE.md`](../plan/STATE.md) is an archive of the
> period up to 2026-08-22 and says so at the top (QBX-198). Where this page
> and any of those disagree, they win. Facts that rot — line counts,
> dependency versions, what is "next" — are deliberately not kept here.

## What is where

| | |
|---|---|
| `smaragd/tw303a/` | the engine: one `tw_<module>` static library per directory, a build-enforced DAG |
| `smaragd/main/` | the app: 17 modules in four layered OBJECT libraries, `app_model < app_core < app_objects < app_ui` |
| `smaragd/tests/` | the `.qxa` case suite, fixtures and goldens |
| `plan/` | proposals (`proposed/`), and `STATE.md` — the implementation record up to 2026-08-22, still the place for dated corrections to those entries |
| `docs/contracts/` | the cross-module protocols — read before touching an audio path |
| `docs/archive/` | superseded design notes, each with a banner |

Every module has a `CONTRACT.md` beside its sources, and that contract — not
this page — is the authority on the module's invariants.

## Audio architecture

### The device boundary

Platform `#ifdef` sprawl was replaced by a single interface,
`tw/devices/audio_backend.h`, with one concrete implementation per backend:

- **Callback-pull model** — the backend owns the timing and calls a
  `RenderCallback` to pull frames from the engine.
- **`AudioConfig`** reports the rate, channel count, buffer and period sizes,
  and the device's native binary `sampleType` (float32 / int16 / int32).
- **Rate negotiation** — `supportedRates()` advertises what the device can open
  without host resampling, `openDevice(device, preferredRate)` asks for one, and
  `getConfig()` reports what was actually opened.
- **Device enumeration** — `enumerateDevices()` returns `{id, name}` endpoints
  for the picker.
- `createAudioBackend()` selects the backend compiled in for the platform, and
  an always-available `NullBackend` lets the app run silently when no real
  backend is enabled — which is what makes a headless test run possible.

Backends in the tree, with their CMake switches
(`ENABLE_ALSA`, `ENABLE_WASAPI`, `ENABLE_COREAUDIO` and `ENABLE_ASIO` default ON
on their own platform):

| Platform | Backends |
|---|---|
| Windows | WASAPI (shared mode) and **ASIO**, dispatched by `WinMultiBackend`; input on both |
| Linux | ALSA, output and input; the ALSA sequencer also carries MIDI |
| macOS | CoreAudio output (AudioUnit), input via an `AVAudioEngine` tap |
| any | `NullBackend` / `NullInput`, and `FileAudioInput` for scripted capture |
| — | PipeWire, PulseAudio and JACK have CMake switches (`OFF`) and **no implementation** — the wiring is not evidence that they work |

ASIO's Windows gate run is recorded in
[`docs/ASIO_WINDOWS_GATE.md`](ASIO_WINDOWS_GATE.md), including the driver facts
it bought — most usefully that ASIO latency is rate-dependent and must be read
after `setSampleRate` rather than cached from open.

### Sample format and rate

Data format is a property of every wire, not an engine-wide constant.

1. **`twFormat`** (rate, binary sample type, channels, layout) is attached to
   each producing latch and queried by its consumer. **This is the WIRE format
   and says nothing about page width**: since proposal 36 a frozen
   `twOutputPage` carries `SProject::channels()` planar channels, and a plug
   pull takes channel `min(latchIndex, page->channels()-1)`. Nothing negotiates
   channels — `twFormatCaps` carries rate and sample type only, and
   `twComponent::getOutputChannels()` is the sole authority for width.
2. **Per-project sample rate.** `SProject` stores a rate and a candidate-rate
   set, both persisted in the project XML and pushed into the engine via
   `tw303aEnvironment::setSRate`. A fresh project defaults to **48 kHz**;
   a legacy file with no rate attribute loads as **44.1 kHz**, so an old project
   is not silently reinterpreted.
3. **Rate-aware engine.** Oscillators, the delay line, the Moog filter, tempo
   math and the WAV writer all derive their constants from `env.getSRate()`.
4. **Resampling at the device boundary.** `twSpeaker` holds a `twResampler`
   that converts the graph rate to the rate the device actually opened at, and
   is a passthrough when they match. This is what removed the long-standing
   ~8.8 % pitch error on 48 kHz devices. The resampler is **linear** — adequate
   to fix pitch and speed, not mastering-grade.
5. **Format conversion.** A shared `twConvertFrames` handles type and channel
   conversion at the device boundary and in the WAV writer.
6. **Negotiation is advisory.** `twNegotiator` resolves a single rate per wire
   across the graph (an arc-consistency fixpoint over a finite candidate-rate
   domain) and runs before playback, but the speaker's resampler guarantees
   correct output regardless. Do not treat a negotiated rate as binding; live
   insertion of in-graph resampler nodes is deferred.

## Configuration

`SSettings` is a `QSettings`-based per-user INI
(`%APPDATA%/Smaragd/smaragd.ini`, `~/.config/Smaragd/smaragd.ini`) holding what
does not belong in a project file: the selected devices, window layout, plugin
search paths and the last-used directories. Secrets never go in it — they go
through `SSecretStore` (DPAPI, Keychain, libsecret, or none), and a stored
credential is never re-displayed.

## Known limitations

These are the ones that shape decisions rather than the ones that shape a
backlog; the YouTrack backlog and the proposals carry the rest. Each one names
where it was checked (last: 2026-12-02, QBX-175), so re-check it there rather
than trust it. None of them depends on whose desk a build ran on; where one
depends on where it was *measured*, it names the gate document.

1. **CI measures Linux only.** `.github/workflows/ci.yml` has run
   `ci/gates.sh` — the same script a developer runs — since 2026-10-03 (#216),
   on a pinned Ubuntu image, with two exclusions
   (`secret_store_test`, `qxa.asset_clip_preview`) explained in
   [`docs/LINUX_GATE.md`](LINUX_GATE.md), which also holds the measured
   baseline. Nothing runs on macOS or Windows automatically.
   [`docs/MACOS_GATE.md`](MACOS_GATE.md) is a hand-measured macOS baseline
   whose standing failures each carry a ticket. Windows has **no** suite
   baseline in the tree: [`docs/ASIO_WINDOWS_GATE.md`](ASIO_WINDOWS_GATE.md)
   is the runbook and record of manual checks against a real ASIO driver, not
   a list of standing `ctest` failures.
2. **The ALSA backend is compiled by CI and run by nothing.** CI installs
   `libasound2-dev`, so the `ENABLE_ALSA` block in
   `smaragd/tw303a/CMakeLists.txt` is built on every push; but every
   `--test-case` run selects the in-memory capture backend
   (`smaragd/main/shell/src/main.cpp` sets `SMARAGD_AUDIO_BACKEND=capture`),
   so no gate drives a real ALSA device. By the git log, ALSA **output** was
   last checked by hand on 2026-08-20, after the module refactor (`ab0a3396`:
   PipeWire's `default` and raw `hw:` devices, a captured tone with no
   discontinuities). ALSA **input** was not: its last rewrite (`d1e27833`)
   records it as written and reviewed but run nowhere, and no commit has
   touched `alsa_input.cc` since. **Xrun recovery** on both sides
   (`alsa_backend.cc`'s `-EPIPE` → `snd_pcm_prepare`, `alsa_input.cc`'s
   `snd_pcm_recover`) is reached by no test and no record shows it firing.
   A timing figure in `plan/STATE.md` or a plan is a measurement on whatever
   machine made it; the Linux figures with a stated provenance are CI's, in
   `docs/LINUX_GATE.md`.
3. **The credential store is not tested by CI on any platform.**
   `secret_store_test` is one of CI's two Linux exclusions — a hosted runner
   has no session bus or keyring — so the libsecret backend is compiled there
   but exercised only by hand (`docs/LINUX_GATE.md` §1). The macOS Keychain
   backend (`ssecretstore_mac.mm`) is compiled on every macOS build
   (`smaragd/main/CMakeLists.txt`, the `SMARAGD_MACOS` block), and
   `secret_store_test` round-trips through it as the platform backend; it is on
   no version of `docs/MACOS_GATE.md`'s failure list, so it passed in that
   hand-measured baseline and has not been re-checked automatically since.
   Windows (DPAPI) has no suite baseline (item 1).
4. **WASAPI is shared mode only** — no exclusive, bit-perfect path. Both
   `wasapi_backend.cc` and `wasapi_input.cc` initialise with
   `AUDCLNT_SHAREMODE_SHARED` and nothing else: output opens at the endpoint's
   mix rate and the speaker's resampler bridges a different project rate;
   input asks Windows to convert (`AUTOCONVERTPCM`). **ASIO is the built
   alternative**, not future work: proposal 35 closed all five phases on
   2026-08-18 — output, input and full duplex on one driver, dispatched beside
   WASAPI by `WinMultiBackend`, with native rate selection, so one driver and
   one clock serve both directions and the split-clock capture-rate failure
   class does not arise. Its coverage is manual and narrow: one vendor driver,
   no wrapper driver (`docs/ASIO_WINDOWS_GATE.md`, "Still not proven"). A
   Windows user without an ASIO driver gets WASAPI shared mode.
5. **Plugin delay compensation, and what it does not cover yet.** Proposal 60
   (`plan/proposed/60_PLUGIN_DELAY_COMPENSATION.md`) reversed 37 P9: a plugin's
   reported latency (`SPluginSlot::reportedLatencyFrames`) is compensated in
   the render, playback, sends, returns, keys and captures (M4-M8), and, since
   M10, in the live lane by delaying the backing, so a track monitored through
   a latent chain is heard with what it is played against. "Constrain delay
   compensation" (a per-user option and a transport toggle) stops delaying the
   backing and lets the monitored track play late instead; no plugin is ever
   bypassed. Since M11 a take recorded while monitoring through a latent
   chain is placed where the backing was heard (D subtracted), and the meters,
   the drawn playhead and MIDI out follow the heard position (device latency
   plus D); the drawn playhead holds at Play and settles at Stop (QBX-424).
   Plugin and fader automation follow the material in the live lane too
   (QBX-426), with constrain on or off. Still NOT compensated: inside the
   live lane, an instrument's sequenced notes behind latency are evaluated
   at the block's position, not the material's; in the frozen graph,
   an instrument's note feed and the transport position a plugin is handed
   are not shifted either (an instrument after a latent insert, or on a folder
   over latent lanes, plays early by that latency); automation written from a
   control while playing lands at the raw locator, not the heard position;
   an Audio Unit's latency is
   read only when it is prepared or loads a state, and a VST3 latency change
   is picked up by a 100 ms poll (60 §8, the M3, M8 and M12 corrections).
   Across a change of D the click keeps every beat once and whole (QBX-428,
   shell inv. 97 item 5).

## Build

See [`docs/BUILD.md`](BUILD.md). From the repository root:

```bash
./ci/build.sh [QT_PATH]           # incremental; configures if smaragd/build/ is missing
./ci/build.sh [QT_PATH] --clean   # clean
./ci/install.sh                   # install locally; ci/uninstall.sh removes it
```

`QT_PATH` is the Qt prefix; omit it to auto-detect.
