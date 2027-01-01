#!/usr/bin/env bash
#
# ci/gates.sh — the gate from CLAUDE.md's "Gates before every PR", in one
# command, so that the checklist cannot drift from what CI runs.
#
#     ./ci/gates.sh --static   # the static checkers only (seconds, no deps)
#     ./ci/gates.sh            # build + the checkers + ctest
#     ./ci/gates.sh --fast [--also <regex>]
#                              # build + the checkers + ctest WITHOUT the
#                              # `realtime` tier, plus the realtime cases the
#                              # regex names (QBX-510)
#
# THE TWO TIERS (QBX-510, the author's decision of 2026-12-28: real-time cases
# run continuously after merge, a breakage is bisected and fixed forward; the
# metric is time to delivery). A case labelled `realtime` (the qxa marker
# `<!-- ctest-label: realtime -->`, or the five engine tests tw303a labels) asserts
# something wall-clock scheduling can change. Those are most of the suite's
# time and nearly all of its load flakes. `--fast` is the pre-PR tier: it
# leaves them out, except the ones `--also` names (the cases your change
# touches), and tools/rt_runner.sh runs the whole tier on every new main.
# Plain gates.sh -- what CI runs -- is unchanged and still runs everything.
#
# The logic lives here and not in a workflow file (plan 50, D6): a move off
# GitHub should rewrite the YAML that CALLS this, not re-implement the gate.
# And it is the same command a developer runs, so "it passed on my machine" and
# "it passed in CI" mean the same thing — which is the whole point, given that
# until now this checklist was something a human had to remember.
#
# --static needs nothing but python3 and bash: no Qt, no compiler, no submodules. That
# makes it the cheap job that can be required on every push, while the full
# gate costs a Qt build.
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO_DIR"

usage() { echo "usage: ci/gates.sh [--static | --fast [--also <ctest-regex>]]" >&2; exit 2; }
STATIC_ONLY=""
FAST=""
ALSO=""
while [ $# -gt 0 ]; do
    case "$1" in
        --static) STATIC_ONLY=1 ;;
        --fast)   FAST=1 ;;
        --also)   [ $# -ge 2 ] && [ -n "$2" ] || usage; ALSO="$2"; shift ;;
        *)        usage ;;
    esac
    shift
done
[ -n "$STATIC_ONLY" ] && { [ -n "$FAST" ] || [ -n "$ALSO" ]; } && usage
[ -n "$ALSO" ] && [ -z "$FAST" ] && usage

say() { printf '\n=== %s ===\n' "$*"; }

# EACH RUN KEEPS ITS CHECKER LOGS TO ITSELF (QBX-348). They went to a fixed
# /tmp/<checker>.log, so two gate runs on one machine -- two worktrees, two
# agents -- wrote the same files, and a run that failed could print the other
# run's log instead of its own. (QBX-173's run printed "check_product_name
# FAIL" over an empty log while another worktree's gates ran; what it could
# not have done is CAUSE the FAIL, see below.) A directory of our own, removed
# on exit, cannot be shared.
LOG_DIR="$(mktemp -d "${TMPDIR:-/tmp}/qbx-gates.XXXXXX")"
trap 'rm -rf "$LOG_DIR"' EXIT

# The static checkers, in CLAUDE.md's order. Stdlib-only python, so this runs
# anywhere python3 does.
#
# check_product_name is FULLY fatal from stage 3 on (QBX-137, plan 51). It ran
# --warn-only through stage 2, because its job 1 could not pass over the
# fourteen display literals that were still there; the stage-3 sweep emptied
# them, so the flag is gone and a new "Smaragd" in a string literal now fails
# the gate like any other checker violation.
#
# THE LIST IS THE GATE, AND IT WAS SHORT BY ONE FOR TWO MONTHS (QBX-242).
# tools/check_pathroot.py was committed on 2026-08-20 by fbeb4b86, whose message
# reads "...and add a gate so the class cannot return" -- and it was never added
# here, so it never ran, locally or in CI. The class returned seven times while
# that commit stood in the history looking like it had been closed: run on the
# day QBX-242 wired it in, the checker failed with eight violations in seven
# files, every one of them introduced ON OR AFTER the commit that was supposed
# to have gated them, the most recent twelve days old.
#
# check_build_generator is the one entry that is not a static checker: it RUNS
# ci/build.sh and _env.sh in a throwaway fake checkout under a hand-built PATH
# (stub cmake/uname/ninja/make/g++), so the Windows "no ninja -> stop before
# configuring" rule is gated on Linux too (QBX-150). It needs bash and coreutils
# but no Qt or compiler, so it belongs with the cheap checkers.
#
# A checker in tools/ is not a gate until this loop names it. When you add one,
# add it here IN THE SAME COMMIT and run ci/gates.sh to see it in the output.
#
# A FAIL NAMES ITS EXIT STATUS, AND AN EMPTY LOG SAYS SO (QBX-348). Every
# checker prints something on success and on failure, so a FAIL with no output
# is never the checker's verdict. It is python failing to write that output
# (exit 120: the log's filesystem is full -- a tmpfs /tmp shared with build
# trees -- or unwritable), or the shell failing to open the log (exit 1, with
# bash's own message above). Saying which is the difference between a rerun and
# a guess.
run_static() {
    say "Static checkers"
    local t rc
    for t in check_layering check_logging check_includes check_tempo_authority \
             check_product_name check_pathroot check_root_resolution \
             check_pref_groups check_realtime_labels check_live_ownership \
             check_not_covered check_build_generator; do
        printf '  %-24s' "$t"
        rc=0
        python3 "tools/$t.py" >"$LOG_DIR/$t.log" 2>&1 || rc=$?
        if [ "$rc" -eq 0 ]; then
            echo "PASS"
            # QBX-507: the register's counts per label, so a growing plan 61
            # §7 shows in every gate run, not only when the checker fails.
            if [ "$t" = check_not_covered ]; then
                sed 's/^check_not_covered: PASS - /      /' "$LOG_DIR/$t.log"
            fi
        else
            echo "FAIL (exit $rc)"
            if [ -s "$LOG_DIR/$t.log" ]; then
                sed 's/^/      /' "$LOG_DIR/$t.log"
            else
                echo "      (no output, so not the checker's verdict: exit 120 is"
                echo "       python unable to write $LOG_DIR -- is that filesystem"
                echo "       full? -- and exit 1 is the shell unable to open it)"
            fi
            return 1
        fi
    done
}

if [ -n "$STATIC_ONLY" ]; then
    run_static
    say "Pass (static only)"
    exit 0
fi

# ci/build.sh resolves Qt itself (_env.sh: a ~/Qt tree, a Homebrew keg, or a
# qmake6/qtpaths6 on PATH, which is how a distro Qt is found). Nothing here
# second-guesses it — one Qt-detection implementation in the product.
say "Build"
./ci/build.sh

run_static

# CLAUDE.md: "scale -j to the machine". 406 cases, ~475 s serially on an
# Apple-silicon box, ~368 s at -j4 on a GitHub runner.
#
# CTEST_EXCLUDE is a ctest -E regex, and it is EMPTY BY DEFAULT on purpose: a
# local run should exclude nothing. CI sets it for the cases its environment
# cannot host, and every such case has an entry in the platform gate doc
# (docs/LINUX_GATE.md, docs/MACOS_GATE.md, docs/ASIO_WINDOWS_GATE.md) saying
# why. An exclusion with no entry there is a bug, not a configuration.
# A FAILED CASE MUST CARRY ITS OWN DIAGNOSIS (QBX-200). Console logging is off
# by default in a Release build, so a .qxa that failed in CI left only the
# runner's one-line summary -- "4 actions rejected" and their verb names, with
# every warning the actions themselves emitted (the counts that were wrong, the
# paths that were looked for) discarded. Three tests flaked in CI run
# 38911317466 and two of them still have no established mechanism, because
# there was nothing to read. With this set, `--output-on-failure` prints the
# failing case's own log and nothing else changes: ctest shows the output of
# FAILED tests only, so a green run is as quiet as it ever was.
export SMARAGD_LOG_CONSOLE="${SMARAGD_LOG_CONSOLE:-1}"

say "ctest"
CTEST_ARGS=( --test-dir smaragd/build -j"${CTEST_JOBS:-4}" --output-on-failure )
if [ -n "${CTEST_EXCLUDE:-}" ]; then
    CTEST_ARGS+=( -E "$CTEST_EXCLUDE" )
    echo "  excluding: $CTEST_EXCLUDE   (see the platform gate doc for why)"
fi
# A FAILED CASE MUST LEAVE ITS EVIDENCE, NOT ONLY ITS LOG (QBX-322). QBX-318's
# failing value could only be decoded from the six digits qDebug printed,
# because the capture .wav it was measured on died with the runner. So when
# ctest fails, ci/collect_failed.py copies each failed test's --test-output-dir
# (captures, renders, screenshots) and its own run.log into FAILED_CASES_DIR,
# and CI uploads that directory -- only on failure, so a green run uploads
# nothing. Cleared first, so a green run never leaves an earlier run's there.
FAILED_CASES_DIR="${FAILED_CASES_DIR:-smaragd/build/failed-cases}"
rm -rf "$FAILED_CASES_DIR"
collect_and_fail() {
    say "Collecting failed cases into $FAILED_CASES_DIR"
    python3 ci/collect_failed.py smaragd/build "$FAILED_CASES_DIR" || true
    exit 1
}
# An --also regex that names no realtime case is an error, and it is found
# before the long run, not after it: a typo would otherwise gate nothing and
# say nothing.
if [ -n "$ALSO" ]; then
    ALSO_N=$(ctest --test-dir smaragd/build -N -L realtime -R "$ALSO" | sed -n 's/^Total Tests: *//p')
    if [ "${ALSO_N:-0}" -eq 0 ]; then
        echo "  --also '$ALSO' names no realtime case (ctest -N -L realtime -R '$ALSO')"; exit 1
    fi
fi
if [ -z "$FAST" ]; then
    ctest "${CTEST_ARGS[@]}" || collect_and_fail
else
    # Everything but the real-time tier...
    echo "  fast tier: leaving out the \`realtime\` label (tools/rt_runner.sh runs it after merge)"
    rc=0
    ctest "${CTEST_ARGS[@]}" -LE realtime || rc=$?
    # ...plus the real-time cases the change touches. A second ctest, because a
    # label exclusion and a name selection do not OR in one invocation; -L
    # realtime keeps it from re-running a fast-tier case the regex also names.
    if [ -n "$ALSO" ]; then
        say "ctest --also '$ALSO' ($ALSO_N realtime case(s))"
        ctest "${CTEST_ARGS[@]}" -L realtime -R "$ALSO" || rc=$?
    fi
    [ "$rc" -eq 0 ] || collect_and_fail
fi

if [ -n "$FAST" ]; then say "Pass (fast tier: the realtime label was not run${ALSO:+ except --also '$ALSO'})"; else say "Pass"; fi
