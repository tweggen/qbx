# Smaragd (qbx)

A Qt6 / C++17 DAW: the audio engine lives in `smaragd/tw303a/`, the app in
`smaragd/main/`. It runs on Windows (WASAPI, ASIO), Linux (ALSA) and macOS
(CoreAudio).

## Where the knowledge is

The design decisions, the gotchas and the rules this file used to spell out now
live in the thinktank notebook **qbx2** (QBX-113). The code shows *what*;
thinktank shows *why*.

- **At session start** a hook writes `.claude/thinktank-briefing.md` for the
  directory you work in: the rules in scope (notebook-wide first, then the
  repository's, then the components covering that path), ranked, with an
  overflow line for what didn't fit. It reaches the session through the
  `@.claude/thinktank-briefing.md` import in your personal `CLAUDE.local.md`,
  which the Crew installer (`--claude-hooks`) sets up. Without that import you
  only get a truncated preview. Neither the hook configuration nor
  `CLAUDE.local.md` exists inside `.claude/worktrees/*`, so start Claude Code
  in the main checkout and work in the worktree from there.
- **For more**, ask before you grep: `cru_briefing` (or `cru_briefing
  issue_id=QBX-nnn`) and `thinktank_hybrid_search`; `wild_search`,
  `wild_facts` and `wild_timeline` for the why and the who. A narrower path
  briefing shows a component's rules and decisions in full.
- **Write the why back** with `cru_log` (and `conventions=[...]` for a standing
  rule), not into this file.
- **The old long CLAUDE.md is in git history:** `git show 075afbfa:CLAUDE.md`.
  The imported facts point into that commit's line ranges.

## Code map

Start at `docs/ARCHITECTURE.md`. Every module has a `CONTRACT.md` beside its
sources; cross-module protocols are in `docs/contracts/`; every action verb (the
`.qxa` scripting API) is in `docs/ACTIONS.md`; the plans are in
`plan/proposed/`, each carrying its own corrections from the build.

For **what has been implemented and when**, read YouTrack project QBX and the
thinktank notebook — not `plan/STATE.md`, which records the period up to
2026-08-22 and explains at the top what it is now (QBX-198). Appending a dated
correction inside one of its entries, when a later change disproves it, is
still right.

## Build

```bash
./ci/build.sh   [QT_PATH]          # incremental; configures if smaragd/build/ is missing
./ci/build.sh   [QT_PATH] --clean  # clean
./ci/clean.sh                      # drop smaragd/build/, keep the checkout
./ci/install.sh                    # install the dev build into ~/Applications
./ci/uninstall.sh                  # ...and take it back out
```

Every repo in the suite answers to those four verbs; the root `build.sh` and
`rebuild.sh` they replace are gone. `_env.sh` stays at the root, because
nassau-suite sources it from here for the one Qt detection in the product.

`QT_PATH` is the Qt prefix; omit it to auto-detect. Platform details and
prerequisites: `docs/BUILD.md`. With `AUTO_DEPLOY_QT=OFF`, copy
`<QtPrefix>/plugins/platforms/qoffscreen.*` into `smaragd/build/bin/platforms/`
or headless tests hang until they time out.

## Gates before every PR

`./ci/gates.sh` runs all of it in one command, and CI runs that same script, so
the checklist below and what gets enforced cannot drift apart.
`./ci/gates.sh --static` is just the twelve checkers (seconds, needs only
python3 and bash). The commands below are what the script does, kept here because
knowing them matters when one of them fails.

```bash
./ci/build.sh                               # the re-configure registers new .qxa cases
python3 tools/check_layering.py
python3 tools/check_logging.py
python3 tools/check_includes.py
python3 tools/check_tempo_authority.py
python3 tools/check_product_name.py
python3 tools/check_pathroot.py
python3 tools/check_root_resolution.py
python3 tools/check_pref_groups.py
python3 tools/check_realtime_labels.py
python3 tools/check_live_ownership.py
python3 tools/check_not_covered.py
python3 tools/check_build_generator.py      # runs ci/build.sh in a fake checkout
ctest --test-dir smaragd/build -j4 --output-on-failure   # scale -j to the machine
```

`check_product_name` is two checks in one (QBX-137, plan 51). Its **job 2**
pins the frozen identity keys — the `QSettings` quadruple, `com.smaragd.*`,
`dev.tweggen.smaragd`, the MIDI client and port names. Those are not names:
they are where the user's settings, saved passwords and MIDI routing live, and
moving one is a data migration, silently. Its **job 1** forbids new
`"Smaragd"` string literals in app or engine code; read the name instead, from
`QGuiApplication::applicationDisplayName()` in the app or
`SMARAGD_PRODUCT_NAME` in the engine. A literal that is deliberate carries a
`// check_product_name: allow — <why>` marker, as in the two older checkers.

`check_pathroot` and `check_root_resolution` are the two halves of one
question — **which root does this mean?** The first catches a root-qualified
path parsed with `stringToPath()`, which splits on commas and so silently
yields a MASTER-rooted path; the second catches code that resolves the master
outright. `check_pathroot` is itself two jobs, as `check_product_name` is: its
**job 2** (QBX-249) refuses an `SAction` subclass that keeps its root anywhere
but the base's `pathRoot_` — `applyPropagatingRoot()` and `setPathRoot()` read
that one member, so a root held beside it is dropped by both, which is how one
undo of an arrangement-side `add-track` came to delete a MASTER lane. Both carry marker idioms (`check_root_resolution: master — <why>`,
and `suspect <TICKET>` for a known defect that is counted and printed, not
silenced). The rule and the history are in `smaragd/main/model/CONTRACT.md`.
`check_pathroot` existed from 2026-08-20 and was not in this list until
QBX-242, so it never ran and the class it guards returned seven times: **a
checker in `tools/` is not a gate until `ci/gates.sh` names it.**

`check_pref_groups` (QBX-358, plan 59 V6) is the every-key-is-classified
test: each settings key the product spells must match a row of
`smaragd/main/shell/src/sprefgroups.cpp` (a roaming group, which follows the
user vault, or a machine fact, which stays in the INI), and the table in the
shell CONTRACT's inv. 81 must equal that one. A new key is classified in both
in the commit that adds it.

`check_not_covered` (QBX-507, plan 61 M8) holds the playback CONTRACT's
NOT COVERED register: every item of invs. 22-46 carries an `[NC-<inv>.<n>]`
tag and one of exactly four labels - a sweep cell pinned passing, a cell
pinned failing with its ticket, a `live_<name>.qxa` that gates it, or an
anchored plan 61 §7 entry (`s7:<anchor>`; a `gate-owed-*` one names its
ticket). It prints the count per label in every gate run, so §7's growth is
visible.

`check_build_generator` (QBX-150) is not a static checker: it runs
`ci/build.sh` in a throwaway fake checkout with stub `cmake`/`uname`/`ninja`,
so the rule that Windows without ninja stops before configuring (never CMake's
default, Visual Studio) is gated on Linux. A change to `_env.sh`'s toolchain or
generator logic adds a scenario there.

**Two tiers (QBX-510).** A case whose result depends on wall-clock scheduling
carries the CTest label `realtime` (a qxa says `<!-- ctest-label: realtime -->`
after its prolog; five engine tests are labelled in `tw303a/CMakeLists.txt`).
Before a PR, run `./ci/gates.sh --fast --also '<regex>'`: everything except
that tier, plus the realtime cases your change adds or touches, a few times.
The tier itself runs continuously after merge on the latest main
(`tools/rt_runner.sh`); a case it flags is bisected first-parent
(`tools/rt_bisect.sh <case> <good> <bad>`) and fixed forward by a follow-up
PR, never reverted. The author's metric is time to delivery. Plain
`./ci/gates.sh` (CI) still runs both tiers. `check_realtime_labels` makes every
case that drives the clock (transport, record, arm, live input) declare
`realtime` or `not-realtime: <reason>`, so a new case cannot slip into the
fast tier unnoticed. The details are in `docs/LINUX_GATE.md`.

To pin a flake, run `smaragd/tests/repeat_test.sh <bin> <case.qxa> [N] [workers]`
from `smaragd/tests/cases/`. For record and live cases, loop `ctest -R` instead.

**On macOS the suite is not green**, and `docs/MACOS_GATE.md` names every
standing failure with a ticket beside it so you can tell your breakage from the
standing breakage. Build that comparison **serially** — two `-j4` runs of
identical code differed by 18 tests on the Mac that measured it, so a `-j4` set
difference proves nothing. Linux has the same kind of note — measured by CI
rather than by hand — in `docs/LINUX_GATE.md` (398/400 at the first run: one
SEGFAULT awaiting triage, and one keyring test a headless runner cannot host).
Windows has no suite baseline in the tree: `docs/ASIO_WINDOWS_GATE.md` is the
runbook and record of manual ASIO driver checks, not a list of standing
failures.

## Workflow

- A PR is the only route to `main`. An agent opens the PR and stops there; the
  author merges.
- One worktree per branch:
  `git worktree add .claude/worktrees/<slug> -b fix/<slug> main`
- Branch prefixes are `feat/`, `fix/` and `docs/`, plus the YouTrack key when
  there is one (https://nassau.youtrack.cloud, project QBX).
- The PR body says what was gated and what was not.
