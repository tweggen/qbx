# The Linux gate

**What this file is for.** `ctest` is the safety net (CLAUDE.md), and on each
platform that net has holes. This is the list for Linux, so anyone gating a
change there can tell their own breakage from the standing breakage. Its
siblings are `docs/MACOS_GATE.md` and `docs/ASIO_WINDOWS_GATE.md`.

Unlike those two, this list was not built by hand: **it is what the first CI run
measured.** Before CI existed nobody had a Linux baseline at all, which is why
this file is new and short.

## Two tiers: the fast gate and the post-merge real-time runner (QBX-510)

**The decision (the author, 2026-12-28):** the cases whose result depends on
wall-clock scheduling run *continuously after merge*, on the latest `main`,
not as a gate in front of every PR. A breakage there is bisected over the
first-parent history and fixed forward by a follow-up PR; nothing is reverted.
The metric is time to delivery. Before this, those cases were most of the
suite's time and nearly every flake an agent had to tell from its own
breakage, and they ran serially (`RUN_SERIAL`), so they set the wall clock.

**The label.** A `realtime` case asserts something load can change: it plays
or records through the paced capture backend, monitors a live lane, or bounds
a wall-clock window. A qxa says so on the line after its prolog,
`<!-- ctest-label: realtime -->`, which `smaragd/CMakeLists.txt` turns into
the CTest label (its `qxa.poisoned_heap.*` variants inherit it). The five
engine tests with wall-clock assertions -- `twlog_test`, `devices_midi_test`,
`devices_input_test`, `record_bridge_test`, `playback_test` -- are labelled in
`smaragd/tw303a/CMakeLists.txt`. A case that drives the clock but whose
assertions hold under any load says `<!-- ctest-label: not-realtime: <reason>
-->` instead, and `tools/check_realtime_labels.py` (a static gate) refuses a
clock-driving case (transport, record, arm, live-input verbs, or a live/record
family name) that says neither. The label was assigned by what each case
asserts; the borderline calls are listed in the QBX-510 PR.

| | cases | summed test time | |
|---|---|---|---|
| everything | 898 | ~1860 s | `ci/gates.sh` (CI) |
| `realtime` | 215 | ~1440 s (77 %) | `tools/rt_runner.sh`, after merge |
| the rest | 683 | ~430 s | `ci/gates.sh --fast` |

Wall clock on the 12-core shared Linux box at `-j4`: full `ctest` 1562 s (26 min; the realtime cases are mostly `RUN_SERIAL`, so they set it),
`--fast` 163 s. One `ctest -L realtime` pass under the runner's former 4 unthrottled spinners: ~1460-1500 s.

**Before a PR:** `ci/gates.sh --fast --also '<regex>'` runs everything outside
the tier plus the realtime cases the regex names (a regex naming none is an
error). Name the cases your change adds or touches, and run those a few times;
long 20-50x flake loops under load are no longer a pre-PR requirement.

**After merge:** `tools/rt_runner.sh --loop` builds every new `main` in its own
worktree (`.claude/worktrees/rt-runner`), runs `ctest -L realtime` N times
under extra CPU load, and appends per-case pass counts to
`~/.local/state/qbx-rt/rt-history.tsv`. A case is flagged when its pass count
at that commit is improbable under its baseline rate (an exact one-sided
binomial test, `tools/rt_stats.py`, alpha 0.01). The shared build lock is held
for the build only, never during the passes, so the runner measures a machine
other agents are also using; the baseline is measured the same way, and the
bisect re-measures every step. The extra load is stated, not open-ended:
`RT_LOAD` spinners (default 4), each busy for `RT_DUTY` percent (default 50) of
every 100 ms by wall clock, so about 2 of the 12 cores; a spinner gets less on
a busier machine, never more. Until 2026-12-31 the spinners were unthrottled
loops (4 full cores, whatever the scheduler gave them), so history rows before
that were measured under heavier and more variable load; the test is
one-sided, so the lighter load cannot raise a false flag. `tools/rt_bisect.sh <case> <good> <bad> [N]`
then names the PR that introduced the drop.

**What this leaves ungated before merge:** a PR that breaks a realtime case it
did not name in `--also` merges, and the runner reports it one round later. CI
still runs both tiers on every PR, so a deterministic breakage still shows red
there; what moves after merge is the *local* wait and the load-flake
judgement.

## Baseline

Measured **2026-10-03** on the first-ever run of `.github/workflows/ci.yml`
(`ubuntu-latest`, GitHub-hosted, Qt 6 from `qt6-base-dev`,
`QT_QPA_PLATFORM=offscreen`, `ctest -j4`), at the tip of `feat/ci`:

```
99% tests passed, 2 tests failed out of 400
Total Test time (real) = 367.51 s
```

With both exclusions below applied, the same tree is **green at 398/398** in
367 s.

Also **5 disabled** and not counted: `qxa.au_effect_audible`,
`qxa.au_missing_placeholder`, `qxa.au_slot_roundtrip` (AU is macOS-only) and
`qxa.media_options_page`, `qxa.media_secret_redaction`.

### Re-measured on the pinned image, 2026-11-23 (QBX-309)

The 2026-10-03 baseline above was taken on **`ubuntu-24.04`** with Qt
`6.4.2+dfsg-21.1build5`, which is what `ubuntu-latest` meant then. The label
moved to **`ubuntu-26.04`** between 2026-11-05 15:27Z (run `42055149990`, the
last on 24.04) and 2026-11-06 18:29Z (run `42271202494`), bringing Qt
`6.10.2+dfsg-7`. Nothing in any diff announced it, and every run since has
been green. `ci.yml` now pins `ubuntu-26.04` on both jobs, so the next image
change is a commit.

Run `45236914217` (PR #382, the pin itself), same exclusions:

```
100% tests passed out of 637
Total Test time (real) = 517.31 s
```

The same 5 disabled. The rise from 398 is the suite's growth, not the image:
`main`'s last unpinned run at `c9b7a256` (`45005733166`, already 26.04) also
passed 637/637. Neither exclusion was revisited on the new image.

## The two failures

### 1. `secret_store_test` — no keyring on a headless runner

**Not a code defect. Excluded, because it cannot be configured around.**

The test reports `platform default backend on this build: libsecret`, and a
GitHub-hosted runner has no D-Bus session or keyring daemon for libsecret to
talk to.

The first attempt here was to set `SMARAGD_SECRET_BACKEND=memory`, on the
strength of the test's own opening section proving that `resolveBackend()`
honours it. **That did not work, and the reason is worth recording:** the test
does not only ask `resolveBackend()` what it would pick — it goes on to
exercise *the platform default backend* deliberately, resolved independently of
the override ("platform backend under test: libsecret"). Overriding the
environment cannot rescue a test whose subject is what the environment would
otherwise have chosen.

So it is excluded, in the same category as the three macOS-only AU cases: an
environment this runner cannot provide, not a defect.

Two consequences to be honest about. The libsecret backend is **not covered on
Linux by CI** — exercising it needs a session bus and a keyring, i.e. a
desktop, so it stays a manual check. But `libsecret-1-dev` is still installed
deliberately, so the backend is still **compiled**; dropping the dependency
would have turned the test green by removing the code it tests, which is worse
than an exclusion that says what it is.

### 2. `qxa.asset_clip_preview` — SEGFAULT, needs triage

**Excluded from CI, and this is a real open question, not an environment
quirk.** It segfaults in ~3.6 s. Three possibilities, in the order I would
check them:

- the offscreen platform plugin — a preview path that assumes a real window or
  screen would crash under `QT_QPA_PLATFORM=offscreen` and nowhere else;
- a genuine Linux-only bug in the asset preview path;
- a `-j4` interaction, though the other 399 cases tolerate it.

Nothing here distinguishes them: the diagnosis needs a Linux box with a
debugger, which the run that found it does not have. The exclusion lives in
`.github/workflows/ci.yml` as `CTEST_EXCLUDE`, in one place, with a pointer to
this section — **this list is meant to shrink.**

## Flakes seen once in CI and NOT excluded (QBX-200)

**Three tests failed together in run `38911317466` attempt 1** on
`feat/QBX-186-isolate-take`, and **attempt 2 of the same run, on the same
commit with no changes, was green** in 12m46s. So all three are
non-deterministic, none is excluded, and none of them is a reason to read your
own run as broken — but equally, a failure in one of them is not automatically
"the known flake" either. Check the numbers in the log before concluding.

```
 49 - qxa.collect_external_media_missing (Failed)
354 - qxa.sample_missing_survives (Failed)
440 - twlog_test (Failed)
```

### `twlog_test` — FIXED, not excluded (QBX-193)

The assertion was `worst single logf < 2000us` for an RT thread under five-way
contention, i.e. a wall-clock worst case, which is dominated by OS scheduling
rather than by the lock it meant to measure. On a saturated runner it broke with
the design working perfectly; the same run reported 211,295 records dropped to
contention, which is exactly the condition such a ceiling is least able to
survive. It is now gated deterministically by HOLDING the sink's mutex, so
`try_lock` cannot succeed and the drop is a fact rather than a probability. See
`tw/core/CONTRACT.md` invariant 5. **Nothing about it is load-sensitive any
more, so a failure there is a real defect.**

### The two `.qxa` cases — MECHANISM NOT ESTABLISHED

Both load `smaragd/tests/sample_missing_survives.qxp`, and both turn on one
reference being unreachable **on this machine**. That is a claim about the
environment in two ways, and either one would produce the exact failure
signature seen (wrong counts, nothing else):

1. the stored spelling is `~/__smaragd_no_such_dir_missing__/__missing_sample__.wav`
   and the `~` is expanded against **`$HOME`**;
2. if resolution fails, the loader's last-resort recovery adopts any file with
   the **same basename sitting next to the project file**
   (`splainwave.cpp`, `instantiateFromDomElement`) — by design, for projects
   carried as a unit.

A THIRD case, `qxa.load_missing_sample_placed_survives`, loads a different
fixture carrying the SAME `~` path and did not flake. That neither confirms nor
refutes the above: before QBX-200 its only assertion over the miss was
`assert-log contains="__missing_sample__.wav"`, and a line about a file that
RESOLVED carries the basename too ("Name of extern file is …"), so it would have
passed either way. It now carries the same precondition assertion as the other
two, which closed that hole.

**The HOME half is demonstrable on demand**, which is as close to a mechanism as
this got. Running the two cases with `HOME` pointed at a directory that DOES
contain `__smaragd_no_such_dir_missing__/__missing_sample__.wav` reproduces
CI's failure signature closely: `assert-extern-files FAILED: missing is 0
expected 1`, three times in `collect_external_media_missing`, plus
`collect-external-media FAILED: copied 2 expected 1`. CI reported four rejected
actions against this one's four-to-five, so the shapes agree without matching
exactly. What is NOT explained is what could have supplied such a path on a
GitHub runner for one attempt and not the next — attempt 2 was green on the same
commit, so whatever it was, it was transient. **This is a hypothesis with a
matching signature, not a diagnosis.**

**Not reproduced locally in any configuration tried**: 5/5 serially, 490/490 at
`-j4` and 490/490 at `-j24` on a 12-core box (oversubscribed well past CI's
`-j4` on 4 cores), and, after QBX-200, 30 runs of each of the three cases at
`SMARAGD_REVAL_WORKERS` 1, 4, 8 and 16 under a parallel `ctest -j8` of the rest
of the suite — **360/360**. A GitHub runner differs enough in per-core speed and
memory bandwidth that a load-shaped failure may simply be unreachable here,
which is itself worth knowing.

What QBX-200 changed, since the mechanism could not be found: **both cases now
state that precondition as their first assertion** rather than assuming it, so a
machine that supplies either path fails on a named line instead of on an opaque
count, and the loader **announces a placeholder** (`sample NOT FOUND, keeping a
silent placeholder: <stored> -> looked in <resolved>`) where it used to create
one silently. The resolved path is in the message, so a surprising `$HOME`
appears in the run itself.

**And the run now carries the diagnosis.** `ci/gates.sh` exports
`SMARAGD_LOG_CONSOLE=1`, so `ctest --output-on-failure` prints the failing
case's own log. Before that, a failed `.qxa` in CI left only the runner's
summary — "4 actions rejected" and the verb names — while every warning the
actions emitted, including `assert-extern-files FAILED: missing is N expected 1`
and the paths it looked for, was discarded. That is why these two could not be
diagnosed from the run and had to be guessed at. A green run is as quiet as
before, because `--output-on-failure` prints nothing for a test that passed.

## `qxa.master_closure_linear_ring` — MECHANISM ESTABLISHED, and it was never CI-only (QBX-228)

**Not excluded, and no longer expected to flake.** This case went red in CI on
two unrelated PRs — #296, a docs-only change, and #302 — and the per-platform
record previously had it filed with `devices_input_test` as a load-sensitive
timing flake. That attribution was wrong in both halves.

**What it was.** The measurement window was ABSOLUTE
(`startFrame="168000"`), and captured frame 0 is the **device start**, not the
locator position. The leading silence in front of it is a wall-clock quantity of
the machine, which `sdumpplaybackcaptureaction.h` states at length and ends by
requiring that "anything measured over this file … bound the start with
`assert-audio-onset`, and begin the measurement window one device block in".
This case did not. Over the RAMPING material it measures, a displaced window
reads as an amplitude difference.

**The numbers, all measured:**

| | |
|---|---|
| this box, in the usual mode | `0.0820714` |
| CI's failing value, **identically on both PRs** | `0.0845199` (+2.98 %) |
| the same window displaced by **2048 frames** locally | `0.0845219` |
| frames of slip the ±3 % band admits | **−2028 .. +2008** |

So the band was a **positional tolerance in disguise**, CI missed it by sixteen
frames' worth, and widening it would have been the one wrong remedy: at 3 % it
already tolerated two capture blocks.

**It is NOT CI-only.** While this was being fixed, the sibling case
`master_closure_heard_ring` switched modes between two `ctest` rounds on the dev
box: `0.164143` → `0.169044`, exactly the −2048 value, then bit-stable in the new
mode for four consecutive runs. Its ceiling is `0.1691`, so it passed by
`0.00006`. "Bit-stable locally" was true of each MODE and said nothing about
which mode a run would get. CI is not special; it lands in the mode that misses
the band.

**TWO of the four are anchored, and that split is a measurement rather than an
oversight.** `master_closure_linear_ring` and `master_closure_heard_ring` vary
by a pure capture-head displacement — `heard_ring`'s displaced reading of
`0.169044` is exactly what sweeping its clean capture to −2048 frames predicts —
so an onset anchor removes it, measured 2.98 % → 0.32 %. Both are now anchored
with `assert-audio-energy anchorOnset="1"`, and `linear_ring` gates the
mechanism with injected displacements (`leadSilenceFrames` at 4096 for a usable
RMS margin and at 48000 for a mode-independent proof that the injection is
real), so the failure reproduces locally and deterministically instead of
waiting for a runner.

**The two ROOT cases were deliberately NOT anchored**, because anchoring one of
them made it worse. `master_closure_heard_root` had two modes over six measured
runs — onset 2056 reading `0.204219`, and onset ~4075 reading `0.201039` — and
shifting the window by the ~2019 frames the onset moved read `0.197326`,
further away. Filed as **QBX-239**, which measured what it is.

**QBX-239: the root cases' variation is the RELATIVE ALIGNMENT of their two
sources, not a displacement.** Each capture decomposes exactly (residual
`0.000018`, gains `0.50000` / `0.50238`) into the ring, `test_sawtooth.wav`,
which the file input LOOPS every 192000 frames, and the root,
`test_autosaw.wav`:

| mode | root audible from | ring file frame 0 at | old window | one-loop window |
|---|---|---|---|---|
| A (1 of 14 runs) | ~2148 | 6144 | `0.204219` | `0.175791` |
| B (13 of 14 runs) | ~4148 | 4096 | `0.201039` | `0.176901` |

Between the modes the two sources move about two blocks in OPPOSITE directions.
A whole-capture sweep of B against A over ±8192 frames finds no offset that
matches the captures (best residual `0.065` against a signal of `0.17`). The
onset follows the root, which is loud from its first frame, while the 1 s
window's reading was decided by the ring: a monitored input has no defined
phase against the arrangement, and one second of a ramping, looping input
measures that phase. Modelled over every phase of the loop, that window reads
anywhere from `0.1205` to `0.2342`. Not a product defect.

**The fix is a window of exactly one input loop**, `[64000, 256000)`. It is a
multiple of the root's 100-frame period too, so neither source's start moves the
reading. What is left is a small cross term: 440 Hz's 12th harmonic and 480 Hz's
11th are both 5280 Hz. Computed from the fixtures over every relative offset, it
spans `0.175744`..`0.177672` around the closed form `0.176741` (raised:
`0.265836`..`0.268381` around `0.267151`, a factor of 1.5115). The bands add at
least 1.2 % to each side of those ranges. The cases now wait 6600 ms instead of
5200 ms, which captures about 322560 frames.

**Sabotaged, all on one commit:** with the root absent (the pump's frozen-input
sum skipped), both cases read `0.133322`, the ring alone, and fail. The raised
case at −12 dB reads `0.176901` and fails, and the root case at −6 dB reads
`0.267362` and fails. The rejected design was checked as well: the file input's
cursor was started a quarter loop in (48000, then 48050 so that the cross term
moves too). The new cases stay green (`0.176138` / `0.267932`). The OLD cases,
run from saved copies, fail at `0.128151` / `0.237583`.

**If it returns**, the assertion now names where it measured and what it
anchored on — `over [ 169826 , 217826 ) "anchored on onset 19304 + 150522"` —
so one failing log line is enough to tell a displacement from a level change.

## `qxa.midi_rec_union_r2` — SEGFAULT, MECHANISM ESTABLISHED and FIXED by QBX-276, not excluded (QBX-308)

**Not excluded, and not expected to crash again.** A failure here now is a new
defect, not this flake.

**The sightings.** Each one SEGFAULTed after the case's last assertion, and each
went green when the identical tree was re-run:

| when | PR / branch | commit | run / job | time to crash |
|---|---|---|---|---|
| 2026-10-31 | #326 | `eb2840e6` | `41230648835` / `124623977120` | 1.99 s |
| 2026-11-01 | #327 | `aded0a91` | `41294517642` / `124812441412` | 1.62 s |
| 2026-11-02 | `main` (QBX-276's report) | `aec8f613` | `41392830211` / `125153732045` | — |

A passing run takes 0.07–0.10 s. Both crash logs end on the same line, the first
`twTrackMix: removed 0 clip(s)` of `verify-undo`'s first undo, after the case's
own `<redo/>`.

**The mechanism is QBX-276's, established there under ASan**, where it was a
heap-use-after-free on every run. `place-midi-recording` holds its plan and
rebuilds it on every apply, so a redo deleted the first plan. But
`SActionUndoCommand` kept the FIRST inverse, so the next undo's
`unmerge-columns` read its operands out of a freed `SMergeColumnsAction`. A
normal build usually hands the freed block straight back to the re-plan's own
merge, which is why the case passed nearly always. Fixed by `0dc8d084` (PR #358,
merged as `5175f19e` on 2026-11-08): `SActionHistory::reapply()` returns the
redo's inverse and `SActionUndoCommand::redo()` adopts it (actions `CONTRACT.md`
inv. 7). It is gated by `qxa.undo_redo_adopts_inverse`. QBX-308 was filed later
from the two older sightings, without that link.

**Measured at `main` `3670ccab`, 2026-11-27, on a 12-core box.** The loop ran
the binary with ctest's ENVIRONMENT and a private `XDG_CONFIG_HOME`, and
recorded the exit code. `repeat_test.sh` was not used, because it cannot tell a
SEGFAULT from a failed assertion.

| regime | `SMARAGD_REVAL_WORKERS` | runs | crashes |
|---|---|---|---|
| idle | default, 1, 4, 16 | 200 + 100 + 100 + 100 | 0 |
| idle, poisoned heap (`glibc.malloc.perturb=65:tcache_count=0`) | default | 200 | 0 |
| 36 spinners on 12 cores, load 36–39 | default, 1, 16 | 200 + 100 + 100 | 0 |
| the same load, poisoned heap | default | 100 | 0 |

**And the fix is what the zero rests on, measured by restoring the pre-fix
behaviour in `SActionUndoCommand::redo()`** (keep the first inverse, delete the
redo's; restored from saved bytes afterwards):

| sabotaged build | runs | result |
|---|---|---|
| `midi_rec_union_r2`, ordinary heap | 100 | 0 crashes, as in the CI history |
| `midi_rec_union_r2`, poisoned heap | 100 | **52 SEGFAULT** |
| `undo_redo_adopts_inverse` | 5 | **5 FAIL**, `want stale= 0 … got stale= 2` |

So the poisoned heap turns this use-after-free from rare into about one run in
two, and the dedicated case catches it on every run. **No CI job has failed
this case since the fix.** All 79 completed ctest jobs from 2026-11-08 to
2026-11-27 were checked, re-run attempts included.

## `qxa.rec_union_cycle_inside` — MECHANISM ESTABLISHED and FIXED by QBX-418; not excluded (QBX-220)

**Not excluded, and fixed.** It was first recorded here (QBX-220) as a local
suite flake that did not reproduce; QBX-418 is its first CI sighting and the
mechanism. The verify-at-publish retry in
`CaptureRevalidator::processGraphNode` published a page built from a
mid-edit input as CURRENT. Fixed by re-observing the node's epoch BEFORE the
retry fetches its fresh deps (tw/schedule CONTRACT inv. 8), gated
deterministically by `schedule_test`'s QBX-418 pair.

### The sightings

| when | where | failing assertion | numbers |
|---|---|---|---|
| QBX-209's gate run | dev box | `assert-recorded-clip` | `minPasses="2"` not met |
| QBX-213's gate run | dev box | `assert-audio-energy` | rms `0.111858` against [0.15, 0.21] |
| 2026-12-09, PR #516 | CI run `48300472972`, job `148291115532` | `assert-audio-energy` | rms `0.111858`; `[SCHED] graph stats: nodesExecuted=141 nodeRetries=13 missPages=5 selfStale=14` |

A re-run of the CI job on the identical commit passed. The CI failure's
uploaded artifact (`failed-cases-48300472972-1`) settled the decoding the
section below asks for: `ru_ci.wav` is silent over exactly `[40740, 131072)`.
`[40740, 96000)` is the deliberate silence of the last, short pass; the rest,
`[96000, 131072)`, is the old clip's own second **missing for exactly the rest
of render page 65536** and present again from page 131072. `0.111858` is the
window with its first `35072 = 131072 - 96000` frames zeroed, to eight digits.
The position-slip reading the old note allowed (`27602` frames early) is not
page-aligned and was ruled out by the file.

### The mechanism

The take placement (`[REC] placed …`) runs while the speaker is still playing
the cycle (`stopOutput` is logged after it), so the readahead keeps demanding
pages 0 and 65536 of the master while the lane goes through its intermediate
states: plain pass clip beside the column, both removed, merged column
inserted. Each edit's root walk bumps every component on the path, bottom-up,
and the scheduler's verify-at-publish catches a node whose dep went stale with
ONE retry that re-fetches the deps through the legacy pull.

That retry fetched first and re-observed the node's own epoch afterwards. The
fetch is a recursive render of everything upstream; when the placement's edit
landed DURING it, the fetched pages held the lane mid-edit (in the captured run
they were stamped 14 and 15 while their components were already at 27 and 28),
and the walk had bumped the retrying node too — so the late observation
swallowed the bump, the self-stale half compared equal, and the page was
published as current. Nothing re-stales a current page; downstream nodes
cache-hit it, and the render that follows `record-stop` serves it. The cycle
readahead never plays page 131072, which is why that page was always right.

Measured with a per-page diagnostic (every freeze and node at pages 0 and
65536: stamp, epoch now, and the RMS of the page's head and tail), in the run
that failed at `0.111858`: the bus `twMixer@65536` node retried
(`staleDep=1 attempts=1`), its fetch rendered the track gain stage and rewire
with stale stamps and a silent tail, and it published stamp 28 at epoch 28;
the master gain stage and rewire then built page 65536 from it, and
`RenderSession` read that page at a current stamp.

### Measured rates

All loops ran the whole `-R rec_union` set (13 cases), the case under
`RUN_SERIAL` as in CI, recording the asserted energies, not only pass/fail.

| build | regime | loops | `rec_union_cycle_inside` failures | window rms (96000) | runs with `nodeRetries > 0` |
|---|---|---|---|---|---|
| main (QBX-220, `77f648d6`) | five regimes up to 36 spinners on 12 cores | 32 | 0 | `0.176362` every run | not recorded |
| main + diagnostics | ctest pinned to ONE cpu (`taskset -c 0`) | 82 | **3** (3.7 %) | `0.176362` ×81, **`0.111858`** ×1 | 40 |
| QBX-418 fix + diagnostics | ctest pinned to ONE cpu | 99 | **0** | `0.176362` every run | 46 |

The other two failures under one CPU were the same mechanism on page 0 (the
track `twRewire@0` retry), which zeroes the FIRST window instead
(`got 0 over [4000, 44000)`). Spinners on twelve free cores do not reach the
window: the placement and the readahead's retry have to be interleaved on a
starved CPU, which is what a 4-vCPU runner in the middle of a suite is and
what twelve cores with spinners are not.

On the fixed build the same regime logged 49 edits landing inside a retry's
fetch, in 21 of the 99 loops (`[Q418] RETRY-OVERLAP`, a diagnostic not merged): each
one is a page the old order would have published as current, now re-staled by
the self-stale half instead.

### How to triage it if it returns

`smaragd/tests/test_sawtooth.wav` is a per-second LEVEL STAIRCASE — rms
`0.066650 / 0.176362 / 0.290568 / 0.405489` for seconds 0..3 — and the band
`[0.15, 0.21]` brackets second 1 exactly. So that assertion does not ask "is
there energy", it asks **which source second am I reading**, and a failure
value decodes to a position. Decode it before reading the failure as level
drift, and read the uploaded `ru_ci.wav` (`ci/collect_failed.py`) for its
silent runs: a run that starts or ends on a multiple of 65536 is a PAGE, and a
page that is wrong but served is a cache that thought it was current.

A healthy `ru_ci.wav` reads `[0.3257, 0.0, 0.1764]` per second — the silent
middle second is correct and deliberate, a documented plan 53 deviation in
`srecordplanner.cpp` (a cycle pass that stopped mid-cycle answers for its whole
extent, "silence included — which is what a tape machine does").

`assert-audio-energy` **cannot** detect a short render: `audio_analysis.cc`
divides by the frames actually read, not the requested `frameCount`, so a
truncated file reports its content at full level.

It is not the QBX-222 capture-head slip: the window is 48000 frames, where one
1024-frame device block costs 1.1 %; the failure is a 37 % shortfall. That
family is real and has its own member, `qxa.metronome_click_while_recording`
(QBX-227), which anchors its grid on a first click the capture start truncates.

</content>
</invoke>
## `qxa.master_insert_while_monitoring` — MECHANISM ESTABLISHED; B FIXED by QBX-320, C anchored away by QBX-321; NOT excluded (QBX-318)

**Not excluded.** It went red on three unrelated PRs on 2026-11-24, and on two
`main` pushes on 2026-11-10 that were found later by scanning every CI job
since 2026-11-08. Each time the value was the **bit-identical** `0.17129`
against `[0.1592, 0.1691]`. Every PR failure passed when the job was re-run on
the same commit:

| PR | run | job | result |
|---|---|---|---|
| #387 | `45373093378` | `138372083387` | `0.17129` |
| #388 | `45375039041` | `138378872970` | `0.17129` |
| #389 | `45376223988` | `138383120939` | `0.17129` |
| `main` push, `c44f135b` | `42863616969` | `129995989812` | `0.17129` |
| `main` push, `231514a9` | `42863723087` | `129996365577` | `0.17129` |

All five dumped 256000 frames, all five had `[SCHED] graph stats:
nodesExecuted=757 nodeRetries=0 missPages=0 selfStale=0` and no render-policy
refusals. Those lines say nothing about this failure; the answer is in the
audio.

### Decoding the value

The window `[168000, 216000)` is ABSOLUTE, and it lies on a ramp of
`test_sawtooth.wav` (the per-second level staircase described under QBX-220),
so every reading decodes to **how far the ring's material sits from where this
box puts it**. Measured on local captures, with `audio_analysis.cc`'s
arithmetic:

| ring displaced by | reads |
|---|---|
| 0 | `0.1641429` (the expected `0.164142`) |
| +1024 | `0.1665854` |
| +2048 | `0.169044` (passes by `0.00006`) |
| +3072 | `0.1712965` |

### Two mechanisms, independent, both measured

**C — the capture head (the QBX-228 family).** The whole capture's ring starts
about **2049 frames late** (onset 8872 instead of 6823). It reads `0.1690398`,
which the log prints as `0.16904`. Seen in **2 of 37** idle runs, with no frozen
miss. This is the displacement the onset anchor was built for, and this case
does not use one.

**B — a clock stall at the flip, a product glitch.** The master insert re-roots
the frozen lane below the master chain (`[READAHEAD] Frozen root changed:
restarting chain at page 65536`). The callback that follows can find **no page
of the new root**, so `AudioEngine::pullBlock` comes up short by a whole block
at engine position **129024**, and the **playhead stalls for that block**. Under
Closure the frozen lane's audio is discarded, but it still owns the clock. Then:

- the RT plays a **1024-frame silent gap in the monitored signal**:
  `mixStream`'s `notYet`, because the next ring entry is now in the future;
- every frame after the gap is **one block later, for the rest of the arm**:
  the input FIFO kept filling while the pump, pacing on the stalled clock,
  idled.

Confirmed by a temporary counter in `twSpeaker::renderCallbackBody` (since
reverted). Over 22 instrumented runs it read `frozenShort=1 frames=1024
first=129024` in exactly the 5 runs that had the gap, and 0 in the other 17.

| regime | runs | none | B ×1 | B ×2 | C | other |
|---|---|---|---|---|---|---|
| idle, load < 3.6 (`ctest -R` loops, and the binary run with ctest's ENVIRONMENT) | 37 | 25 | 10 | 0 | 2 | 0 |
| load decaying 13 → 6 after the spinners | 10 | 8 | 2 | 0 | 0 | 0 |
| 36 spinners on 12 cores, load 13–33 | 16 | 4 | 9 | 1 | 0 | 2 (onset +1025, no gap, `0.166582`) |

**CI's `0.17129` is C and B×1 together.** A C capture with its post-flip window
moved one block reads `0.1712904`, which `qDebug` prints (6 significant digits,
trailing zero dropped) as exactly CI's `0.17129`. A three-block stall alone would
read `0.1712965` and print as `0.171297`, so the printed digits favour the
composition. CI's `[READAHEAD] … playhead=` samples, 3072 behind this box after
the flip, are **not** evidence either way: they are readahead-tick samples, and
locally they move by ±2048 from run to run.

### Confirmed from CI's own captures (QBX-320)

Since QBX-322, CI uploads the capture of a failing playback-capture case. Two
red runs on 2026-11-28 (`46118704137` and `46120153235`, both `0.17129`) decode
identically: **onset 8872** (C), a **1024-frame silent block at capture frame
132096** (B's gap), and the monitored lag **6144 at frame 48000 against 7168 at
168000** (B's permanent block of latency). So CI's value is C + B×1, read off the
audio rather than from the printed digits.

### B is fixed (QBX-320)

The author picked all three remedies on 2026-11-28, and all three are in.
Each one is in `smaragd/tw303a/playback/CONTRACT.md`: inv. 16b, inv. 21's
amendment, and re-root property 7.

1. **The live input is resynced after any clock stall.** The RT notes each
   short frozen pull on the live clock. The pump then drops exactly that many
   of the input's oldest frames, so a stall costs its block once and never
   becomes latency.
2. **A re-root below the master is published warm.** The probe showed that the
   cause was the readahead's frontier, not a missing page lookup. At the
   re-root, the new root's page under the playhead was stale in 14 of 15
   runs. The restart then set the frontier back to the page start and
   underran. Now the speaker demands that page and the next one, and waits
   for them (2.5 ms measured, bounded at 250 ms) before it publishes. The
   restart also probes before it stores the frontier.
3. **Under a Closure, a short frozen pull advances the clock** rather than
   stalling it, because its audio is discarded anyway.

Measured with the binary run under ctest's ENVIRONMENT, and every capture
decoded. B shows as a 1024-frame silent block near 132096 plus a lag drift of
+1024 between windows at 48000 and 168000:

| build | case | regime | runs | B (gap + drift) |
|---|---|---|---|---|
| `main` (`10b338c0`) | this case | load decaying 20 → 4 | 20 | **17** (plus one C) |
| `main` | this case | 36 spinners on 12 cores, load 15–36 | 20 | **9** |
| fix | this case | idle, load ≤ 4 | 20 | 0 |
| fix | this case | 36 spinners, load 39–40 | 20 | 0 |
| fix | `master_insert_monitor_clock` (new) | idle / 36 spinners | 20 / 20 | 0 / 0 |

This case still passes on `main` whenever C is absent, because its band
tolerates up to two blocks of B. That is why B is gated by its own case,
`master_insert_monitor_clock`, which asserts the drift and the gap directly.
On a build with all three remedies reverted that case failed 9 of 10 idle and
7 of 10 under 36 spinners. In the 3 passing runs B did not fire at all.

C was untouched by QBX-320: its onset of 8872 still appeared, 1 in 20 on
`main` idle. It is removed by QBX-321, below.

One run in 40 of this case on the fixed build failed `assert-log` rather than
the audio. The Closure line was logged 4 ms before the `wait-ms` that opens
the assertion's window. That happened in none of the 40 `main` runs, and it is
not explained.

### C is anchored (QBX-321)

The energy window is now measured from the capture's onset:
`anchorOnset="1" startFrame="137320"`, so the window is `[onset + 137320,
+48000)`. On this box the onset is 30680, so the window is still `[168000,
216000)`. The band `[0.1592, 0.1691]` is **not** widened.

The onset numbers in this section come from the shared `findOnsetFrame` at
its default threshold (0.02, 64-frame window), which the anchor uses, so they
are not comparable with the 6823 and 8872 quoted above.

**The displacement is a pure shift.** Checked before anchoring, by matching
4096-frame blocks against a clean local capture. CI's two red captures
(`46118704137` and `46120153235`) are that clean capture moved by exactly
**+2048 up to the flip** (C), with a max-abs residual under 0.0005, and by
+3072 after it (C plus B's one block). A local run displaced by +1024
throughout, with no residual, reads `0.1665854` absolute and `0.1641429`
anchored. Shifting the window back by the measured onset recovers the
reference exactly.

**The onset is a slightly imprecise ruler for this fixture.** The capture
rises slowly out of silence (test_sawtooth's head through the 0.25 gain), so
the 0.02 crossing lies on a gentle ramp. The −60 dB root track does not always
move with the ring, and it nudges the crossing. The onset came out up to
**327 frames short** of the material's own displacement, and never past it.
CI's C captures put the onset at 32507, +1827 against a material shift of
+2048. A lower threshold would not help: on a linear ramp the error is the
root's level divided by the ramp's slope. Over every local capture, anchored
readings spanned `0.1641429` to `0.1649340`, which is +0.48 % at worst. An
unanchored C reads +2.98 %.

**Anchoring alone would hide B, so the case now asserts the anchor's
precondition.** The onset lies before the flip, and a stall at the flip moves
only what comes after it. Anchored, CI's own C+B captures read `0.1671120`,
**inside** the band. Narrowing the band to catch B was measured and rejected.
An anchored B reads about `0.16659`, and clean anchored readings go up to
`0.16493`, so a band between them would keep about half a per cent on either
side. Instead, the case asserts `master_insert_monitor_clock`'s two B checks,
with the same windows and bounds, before the energy window:

- no silent run longer than 256 frames over `[100000, 190000)`;
- a monitored-lag drift of at most 64 frames between 48000 and 168000.

A capture-head displacement moves both windows alike, so neither check sees C.

Measured with the binary run under ctest's ENVIRONMENT, holding the shared
heavy-work lock. Every capture was decoded:

| build | regime | runs | result | C seen | B seen |
|---|---|---|---|---|---|
| fix (`6d5b40fa` + this case) | idle, load 0.5–1.8 | 40 | **40 PASS** | 0 | 0 |
| fix | 36 spinners on 12 cores, load 22–63 (0.6 at the first run) | 40 | **40 PASS** | 1 (onset 32507, `0.1690398` absolute → `0.1646661` anchored) | 0 |
| remedies reverted (sabotage) | idle, load 1.9–10.7 | 20 | **18 FAIL**, 2 PASS | 2 | 18 |
| remedies reverted + `set-reroot-stale` (scratch copy of the case) | idle, load 2.1–3.0 | 10 | **10 FAIL** | 0 | 10 |
| remedies reverted | 36 spinners on 12 cores, load 2.3–43 | 20 | **10 FAIL**, 10 PASS | 0 | 10 |

The old unanchored case also ran 80 times on the fixed build before the edit
(40 idle, 40 under 36 spinners), decoded the same way: no C, no B, 4 runs
under the spinners with the ring moved +1024 throughout, and drift 0 in every
run.

**The sabotage** reverts all three QBX-320 remedies in the source: no warm-up
before the re-root, the frontier restarting at the page start, and a short
pull that neither advances the clock nor notes a stall. Every run in which B
fired, failed on **both** `assert-audio-continuity` (the 1024-frame gap at
132096) and `assert-monitor-latency` (drift 1024). In **every one of them**,
the anchored energy window **passed**, reading `0.1665854`, or `0.1671120` for
C+B, which is CI's state. That is the measurement showing that the two
assertions, not the band, are what keep B visible to this case. The 2
passing idle runs were ones where B did not fire: one clean, and one C alone
(anchored `0.1646661`).
The 10 passing runs under the spinners had no gap and drift 0, so B did not
fire in them either. One failing spinner run also failed `assert-log`. That is
the Closure-line timing QBX-320 reported and did not explain.

**If it returns:** the failure message names the resolved window and the
onset. A failure in continuity or drift is B and belongs to QBX-320's
mechanism, so read `assert-frozen-lane`'s counters in
`master_insert_monitor_clock`. An energy failure with both of those green is
neither B nor C.

### Why it was not fixed in QBX-318

C is the case's fault, and anchoring on the onset would remove it. B is not the
case's fault. A master edit while monitoring costs the monitored input a dropout
of a block or more and adds that much monitor latency until disarm. The case only
notices this because the window reads position. Anchoring alone would make CI's
failing state pass at `0.166585` and leave B tolerated up to two blocks. That is
relaxing the case around a live glitch, so it was not done.

Every remedy for B needed a decision (taken 2026-11-28; see above):

- keep the clock running when a Closure-suppressed frozen pull misses;
- warm the new root's current page before publishing the re-root, as the
  arm/disarm epoch gate does for content;
- resync the input FIFO after any clock stall, since any frozen underrun while
  monitoring adds latency this way.

**If it returns**, decode the value against the table above. Then look for a
silent block near frame 132096 in
`test-output/master_insert_while_monitoring/master_insert_while_monitoring.wav`
(that is B), and for an onset later than ~6823 (that is C).

## `playback_test` L1a T2 — exact counts moved off the clock; three LOOSE bounds remain (QBX-204)

**Never seen in CI, and not excluded.** Before QBX-214 the threaded T2 asserted
`repositions == 0` over 500 blocks of a pump thread racing a 1 ms sleep, and
it failed one run in six under 24 spinners on the 12-core dev box (and once in
a full `./ci/gates.sh`): a pump the OS did not wake in time fell behind and
repositioned with the design working. At `2406c2b9` that no longer
reproduced — **30/30** under 24 spinners and **6/6** with the test pinned to
two cores beside four spinners, every steady run reading `repositions=0
catchUps=0` — but it was still a claim about the scheduler.

**The counts are now asserted EXACTLY on a stepped clock (T2s)**: the same
plan, ring and consumer, with each RT block being "stamp, let the pump render
until it idles, consume", no sleep. Zero repositions and zero catch-ups over
500 stamps, every frame delivered and right, one reposition per seek, none
for a static clock, one per `requestReposition()`. Nothing there depends on
timing, so **a failure in T2s is a real defect.** A pump that repositions on
every stamp fails it with 500 of 500.

**What the threaded T2 still asserts, and which of it is load-sensitive:**

| assertion | load-sensitive? |
|---|---|
| `bad == 0` — every delivered frame is the right frame (steady, torn window, late commit, and after each seek) | no |
| entries the RT can still play `<= DEPTH - 1` — never further ahead than the lead (steady, torn window, late commit; QBX-447) | no |
| each run committed in position order (QBX-447) | no |
| torn window: the forced torn reads reached the pump (witness, `>= 1`) | no |
| late commit: it landed wholly behind the RT and was dropped (witness) | no |
| the pump thread joins | no |
| **starvation** under 5% of frames | **yes** |
| **late blocks** (repositions + catch-ups) under 5% of the 500 | **yes** |
| **dead entries** seen in under 5% of the 500 (QBX-447) | **yes** |
| **loop passes** at most 4 per ms of the steady window (QBX-447) | no: load only lowers it |
| **after each seek** the 30 realtime blocks deliver at least one frame | **yes**, very weakly |

The three load-sensitive ones are kept on purpose: they are the only gate on
the pump's THREAD (`loop()`'s idle wait), which the stepped run bypasses. A
sabotage that made the 1 ms nap 30 ms passed T2s untouched and failed T2's
starvation bound (313,592 of 387,320 frames silent). Measured margins:
in **60 runs under 24 spinners on 12 cores** (the final binary, 60/60 green),
T2s read exactly 0/0 every time, while the threaded steady run was clean in 56,
took 1–2 catch-ups in 3, and **one reposition in 1** — the run the old exact
zero would have failed. Worst threaded starvation was 4,498 of ~387,000 frames
(1.2%, against the 5% bound) and the worst lateness 2 of 500 blocks (against
25); every post-seek window delivered 23,240 frames.

**If one of the three fails:** read T2's `steady:` and `seek …:` lines. Zero
`bad`, with silent frames or catch-ups climbing, is a pump that was not
scheduled — compare with T2s in the same run, which must be clean. A non-zero
`bad`, or any T2s failure, is a defect.

**QBX-446 — the occupancy bound failed once on main's CI, and it was a
defect, not load.** Run 49756263438 at be52a6ce read `maxPending=6,
repositions=1, catchUps=1` with 480 frames (one RT block) silent. A late pump
cannot produce that: a forward fall-behind becomes a reposition only past 4096
frames, which would leave at least 4096 silent. The RT had been preempted
inside `stamp()`, `read()` returned "no reading" after its four torn attempts,
and the pump took it for an invalid clock and rendered one block with no pace —
past its lead — which the next real reading saw as the clock moving back. The
fix (playback inv. 14, 16) skips the wake on a torn reading; T2s now forces
one and six torn reads through `forceTornReadsForTest()` and asserts the exact
bound, and a D2 control keeps an invalidated clock on the virtual counter. The
occupancy bound stays exact in both halves. **If it fails again:** a non-zero
`repositions` with fewer than 4096 silent frames is the same class — a block
rendered without the pace — not the scheduler.

**QBX-447: the threaded consumer modelled the STOPPED RT, so one late commit
shifted the stream for good.** QBX-446's load loop (24 spinners, 12 cores)
failed 1 run in 20 with the line `0 summed frames, 0 silent, maxPending=6,
repositions=0, catchUps=0`, failing three checks: `bad`, occupancy and
starvation. The pump had been descheduled between deciding a block and
committing it, for longer than the RT took to play past the block. The entry
was therefore DEAD when it landed. T2's consumer read with `haveRoot =
false`, which is the stopped rule: it reads in order, so it played the dead
entry, and every later frame was one block off.

The product's RT does not do that. Measured through the real callback
(`QBX-447: a late commit through the real callback`): with a root page in
hand the RT drops the dead entry and keeps its offset. Without one (a FULL
frozen miss in that very block) it plays the dead entry for that one block
and realigns on the next. That residual is QBX-448, an open design question.

So T2 and T2s now read with a root, as the playing RT does, and the exact
occupancy bound counts the entries the RT can still play. Those are the
entries not wholly behind its next pull, counted whatever their run. A dead
entry is reported beside the count (`dead`, `dead seen in`, `dropped`), and
the raw `maxPending` is printed too.

Two new threaded windows force both events: a torn window, six torn reads
each placed on an idle wake, and one late commit held by
`forceLateCommitForTest()`. T2s gates the late commit exactly: one drop, the
silence exactly the frames passed, and one catch-up iff the RT got past the
entry. `loopPasses()` now bounds the idle wait by wall time. Before this, a
wait that returned at once was caught only by an artifact of the in-order
consumer.

Sabotage, a rebuild per arm, each restored from saved bytes:

| arm | caught by |
|---|---|
| the consumer reads in order again | T2s and T2 late windows, 3/3 |
| QBX-446's torn read taken as invalid | T2s torn, T2 torn window |
| ...the same, but still counted (isolates the occupancy check) | T2 torn window `ahead 6`, 3/3, and T2s |
| the pump ignores its lead (`lead + 2 blocks`) | 37 checks |
| the idle wait returns at once | loop passes (about 33 million in 540 ms) |
| the idle wait is 30 ms | starvation |
| twSpeaker's gate reads in order while playing | the callback case, and QBX-439 seam |
| QBX-446's `warmlate` (one 8 ms late commit in T2's warm-up) | passes, as the ticket requires |

Load, final binary, 12-core dev box:

- **Unpinned, 24 spinners: 35 of 35 green.** The threaded steady run was
  clean in 33. Two runs took one reposition or one catch-up. The worst
  starvation was 4,330 of 387,320 frames (1.1 %, against the 5 % bound).
- **Pinned, test and 4 spinners on two cores: 35 of 35 green**, and every
  steady run read 0/0.

In all 70 runs, `ahead` never exceeded 5 and the forced late commit was
always dropped with `bad == 0`. The RT was between 199 and 992 frames past
the entry when it landed, and every time the pump came back with one
catch-up and no reposition. The callback case never saw a frame off its
offset. No natural dead entry was seen in the steady window. The event is
rare, and the forced windows are what gate it.

**If T2 fails now:** a line with `dead` > 0 and `bad == 0` is a late commit
the RT dropped, which is fine. Any `bad`, an `ahead` above 5, or a
`misordered` failure is a defect, whatever the load.

## `qxa.sampler_routing_cycle_link` — SEGFAULT, three mechanisms FIXED (QBX-463, QBX-470); not excluded

**The sighting.** PR #564 (a strings-only change), run `50475811120`, job
`155746828521`, 2026-12-19: `SegFault 2.55 sec`, 867 of 868 others passed. The
console log is written synchronously (TwLog tees and flushes every record), so
it is complete: the last record is section E's routing pass after
`insert-plugin` on `Gate2`, two revalidator workers rebuilding the `GateA`
capture, then **2.26 s with no record at all** and the SEGV. A passing run takes
1.95 s and logs about 170 more lines after that point. No other CI job in the
last 100 runs failed this case.

**The mechanism (QBX-463).** `SCut::getSnapshot()`'s try-lock fallback copied
`lastGoodSnapshot_` with no lock while a worker holding the cut's `mutex()`
assigned it in `buildSnapshot_nolock()`. The sampler's `checkLinks_()` calls
`windowStep()` (a fallback reader) on every linked asset cut after every action,
and this case keeps three asset captures rebuilding. A torn vector copy runs
until it meets an unmapped page, which is what 2.26 s of silence before a SEGV
looks like. ThreadSanitizer reported the pair on its first run; the fix and its
gate (`scut_snapshot_race_test`, 10 of 10 aborts unfixed) are in
`smaragd/main/objects/cut/CONTRACT.md`, section "The try-lock fallback is
guarded too".

**Measured** on a 12-core box at `main` `62a9f730`, exit code recorded
(139 SEGV, 134 abort), private config dirs per run:

| regime | runs | crashes |
|---|---|---|
| `QT_HASH_SEED` 1..200, 6 at a time | 200 | 0 |
| 12 at a time + 24 spinners | 200 | 0 |
| poisoned heap (`perturb=65:tcache_count=0`) + the same load | 200 | 0 |
| 4 at a time alongside `ctest -R sampler -j6` x8 (704 tests) | 200 | 0 |
| `taskset` 2 CPUs, 4 at a time, with and without 4 spinners | 400 | 0 |
| ASan build, 8 at a time + 12 spinners | 200 | 0 |
| `ulimit -s 1024`, 8-10 at a time (incl. 800 with a backtrace preload, 300 under gdb), plus 40 at `ulimit -s 256` | 1,780 | **2**, both in the first 240 (one glibc "smallbin double linked list corrupted", one SEGV) |

So the case alone almost never shows it; the unit gate is what reproduces it.

**The other two, same window (QBX-470).** The same TSan run, with the QBX-463
fix in place, still reported `twComponent::setInput()` assigning a plug with
no lock (`STrack::wireAsReturnTrack()`, every routing pass) while a capture
worker dereferenced it in `twRewire::seekTo_nolock()` and
`seekInputStreams()` (one report shows the old plug FREED under that reader),
and a worker/worker race on a capture page's payload in
`CaptureRevalidator::dispatchRecomputation`, where two jobs for one object
shared one `nextPage`. Both are fixed: the slot is published under the
component's `mutex()` (`smaragd/tw303a/graph/CONTRACT.md` invariant 14,
gate in `graph_test`) and the revalidator runs one job per object at a time
(`smaragd/tw303a/schedule/CONTRACT.md` invariant 14, gate in
`schedule_test`). A TSan run of the case after QBX-470 reports neither. A SEGV
here now is a new mechanism: read where the log stops before blaming any of
the three.

## Running the comparison yourself

```bash
./ci/gates.sh                  # build + the twelve checkers + ctest, excluding nothing
CTEST_EXCLUDE='^(qxa\.asset_clip_preview|secret_store_test)$' ./ci/gates.sh   # what CI runs
```

A local run excludes nothing by default, on purpose: the exclusion is a
statement about CI's environment, not about the test.
