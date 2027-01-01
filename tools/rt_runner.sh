#!/usr/bin/env bash
#
# tools/rt_runner.sh -- the continuous post-merge runner of the real-time tier
# (QBX-510).
#
# The author's decision (2026-12-28): real-time cases run continuously after
# merge, on the latest main; a breakage is bisected first-parent and fixed
# forward, never reverted; the metric is time to delivery. `ci/gates.sh --fast`
# is the pre-PR tier that leaves the `realtime` label out; this is where it runs.
#
#   tools/rt_runner.sh --once       one round on the current origin/main, then exit
#   tools/rt_runner.sh --loop       rounds until stopped (start it in the background)
#   tools/rt_runner.sh --status     print the status file and the last flags
#   tools/rt_runner.sh --stop       stop a running --loop (its whole process group)
#
# Options (or the RT_* variables of the same meaning):
#   --runs N      ctest -L realtime passes per round          RT_RUNS  (3)
#   --jobs J      ctest -j inside each pass                   RT_JOBS  (4)
#   --load S      CPU spinner processes during the passes     RT_LOAD  (4)
#   --duty P      percent of each 100 ms a spinner is busy    RT_DUTY  (50)
#   --poll SEC    wait between fetches when main has not moved RT_POLL (300)
#   --resample    test the same tip again when main has not moved (more runs
#                 per commit, sharper baselines) instead of waiting
#   --regex R     restrict the round to realtime cases matching R (ctest -R)
#   --ref REF     test REF instead of origin/main (a branch, before it merges;
#                 its rows are history like any other)          RT_REF
#
# ONE ROUND: fetch origin/main; check the tip out, detached, in the runner's
# own worktree (<repo>/.claude/worktrees/rt-runner, created on first use, never
# under /tmp); build it; run `ctest -L realtime` N times under extra CPU load
# (setsid spinners with fd 9 closed, the loadloop2 pattern); append per-case
# pass counts for that commit to rt-history.tsv; flag a case whose pass rate fell
# below its baseline (tools/rt_stats.py: an exact one-sided binomial test,
# documented there).
#
# THE LOCK. The shared heavy lock (RT_LOCK, a flock path; unset = no lock) is
# taken for the BUILD only, never while the tests run. A round's passes take
# tens of minutes; holding the lock through them would starve every agent's
# build and gates. The price: other agents' builds and suites run alongside the
# passes, so the runner measures a busier machine than its own spinners make.
# That is accepted -- a pass rate is compared against a baseline measured the
# same way, and the bisect re-measures every step -- but it means an absolute
# rate here is not a quiet-machine rate.
#
# WHERE THINGS ARE. RT_STATE_DIR, default ${XDG_STATE_HOME:-~/.local/state}/qbx-rt:
#   status            key=value, rewritten atomically at every step (below)
#   rt-history.tsv    one row per case per round: utc round sha pr case runs
#                     passes p0 pvalue flag
#   flags.tsv         one row per flagged case: utc round sha pr case passes/runs
#   runner.log        the --loop's own output (when started as the runbook says)
#   rounds/<round>-<sha7>/   build.log, pass<i>.log, pass<i>.xml (junit), summary
#   xdg/              the runner's own XDG_CONFIG_HOME (never the user's INI)
#
# THE STATUS FILE (what the parent loop reads):
#   state=idle|fetching|building|testing|sleeping|stopped|error
#   pid=  round=  sha=  pr=  step=  updated=
#   last_round=  last_sha=  last_pr=  last_result=ok|flag|build-failed|error
#   last_flagged=<comma-separated cases>  last_finished=
# --once exits 0 (ok), 1 (a case flagged), 2 (the build failed), 3 (usage or
# infrastructure: no git, no fetch).
set -uo pipefail

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(git -C "$SELF_DIR" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)" || {
    echo "rt_runner: not inside a git checkout" >&2; exit 3; }
MAIN_REPO="$(dirname "$COMMON_DIR")"
WT="${RT_WORKTREE:-$MAIN_REPO/.claude/worktrees/rt-runner}"
STATE="${RT_STATE_DIR:-${XDG_STATE_HOME:-$HOME/.local/state}/qbx-rt}"
HIST="$STATE/rt-history.tsv"
RUNS="${RT_RUNS:-3}"; JOBS="${RT_JOBS:-4}"; LOAD="${RT_LOAD:-4}"; POLL="${RT_POLL:-300}"
RESAMPLE="${RT_RESAMPLE:-}"; REGEX="${RT_REGEX:-}"; REF="${RT_REF:-origin/main}"
PASS_TIMEOUT="${RT_PASS_TIMEOUT:-5400}"
MODE=""

usage() { sed -n '2,/^set -uo/p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//;/^set -uo/d' >&2; exit 3; }
while [ $# -gt 0 ]; do
    case "$1" in
        --once|--loop|--status|--stop) MODE="${1#--}" ;;
        --runs) RUNS="$2"; shift ;;
        --jobs) JOBS="$2"; shift ;;
        --load) LOAD="$2"; shift ;;
        --duty) export RT_DUTY="$2"; shift ;;
        --poll) POLL="$2"; shift ;;
        --regex) REGEX="$2"; shift ;;
        --ref) REF="$2"; shift ;;
        --resample) RESAMPLE=1 ;;
        -h|--help) usage ;;
        *) echo "rt_runner: unknown argument $1" >&2; usage ;;
    esac
    shift
done
[ -n "$MODE" ] || usage
mkdir -p "$STATE/rounds" "$STATE/xdg"
RT_XDG="$STATE/xdg"

# --- status ------------------------------------------------------------------
declare -A ST=()
load_status() { [ -f "$STATE/status" ] && while IFS='=' read -r k v; do [ -n "$k" ] && ST[$k]="$v"; done < "$STATE/status"; }
set_status() {   # set_status k=v ...
    local kv
    for kv in "$@"; do ST[${kv%%=*}]="${kv#*=}"; done
    ST[updated]="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    local tmp="$STATE/.status.$$" k
    : > "$tmp"
    for k in state pid round sha pr step updated last_round last_sha last_pr last_result last_flagged last_finished; do
        printf '%s=%s\n' "$k" "${ST[$k]:-}" >> "$tmp"
    done
    mv -f "$tmp" "$STATE/status"
}
load_status

if [ "$MODE" = status ]; then
    [ -f "$STATE/status" ] && cat "$STATE/status" || echo "state=never-run"
    if [ -n "${ST[pid]:-}" ] && ! kill -0 "${ST[pid]}" 2>/dev/null && \
       [ "${ST[state]:-}" != stopped ] && [ "${ST[state]:-}" != idle ]; then
        echo "# pid ${ST[pid]} is not running: the runner died in state ${ST[state]:-?}"
    fi
    [ -f "$STATE/flags.tsv" ] && { echo "# last flags:"; tail -5 "$STATE/flags.tsv"; }
    exit 0
fi
if [ "$MODE" = stop ]; then
    pid="${ST[pid]:-}"
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        # The runner is its own process-group leader when started with setsid
        # (the runbook); then the group takes ctest, the spinners and a build
        # with it. Otherwise only the runner, whose trap reaps its spinners.
        if [ "$(ps -o pgid= -p "$pid" | tr -d ' ')" = "$pid" ]; then kill -TERM -- "-$pid"; else kill -TERM "$pid"; fi
        for _ in $(seq 1 30); do kill -0 "$pid" 2>/dev/null || break; sleep 1; done
        kill -0 "$pid" 2>/dev/null && { echo "rt_runner: $pid did not stop" >&2; exit 1; }
        echo "rt_runner: stopped $pid"
    else
        echo "rt_runner: not running"
    fi
    load_status; set_status state=stopped pid=
    exit 0
fi

# A second runner on the same state would interleave history rows.
if [ -n "${ST[pid]:-}" ] && [ "${ST[pid]}" != "$$" ] && kill -0 "${ST[pid]}" 2>/dev/null; then
    echo "rt_runner: already running as pid ${ST[pid]} (state ${ST[state]:-?})" >&2; exit 3
fi

# shellcheck source=tools/rt_lib.sh
. "$SELF_DIR/rt_lib.sh"
rt_step() { set_status step="$1"; }
on_exit() { stop_spinners; set_status state=stopped pid= step=; }
on_term() { exit 143; }
trap on_exit EXIT
trap on_term TERM INT

round() {   # one round; returns the --once exit code
    local n=$(( ${ST[last_round]:-0} + 1 ))
    set_status state=fetching pid=$$ round="$n" step=
    if ! git -C "$MAIN_REPO" fetch -q origin main 2>"$STATE/fetch.err"; then
        echo "rt_runner: fetch failed: $(cat "$STATE/fetch.err")"
        set_status state=error last_result=error; return 3
    fi
    local sha pr rdir
    sha="$(git -C "$MAIN_REPO" rev-parse --verify "$REF^{commit}" 2>/dev/null)" || {
        echo "rt_runner: $REF does not name a commit"; set_status state=error last_result=error; return 3; }
    pr="$(pr_of "$sha")"
    rdir="$STATE/rounds/$n-${sha:0:7}"; mkdir -p "$rdir"
    echo "rt_runner: round $n on ${sha:0:10} ($pr)"
    set_status state=building sha="$sha" pr="$pr" step="build"
    local t0=$SECONDS
    if ! checkout_and_build "$WT" "$sha" "$rdir/build.log"; then
        echo "  build FAILED, see $rdir/build.log"
        set_status state=idle last_round="$n" last_sha="$sha" last_pr="$pr" \
                   last_result=build-failed last_flagged= last_finished="$(date -u +%FT%TZ)"
        return 2
    fi
    echo "  built in $(( SECONDS - t0 )) s"
    local sel=( -L realtime ); [ -n "$REGEX" ] && sel+=( -R "$REGEX" )
    set_status state=testing
    t0=$SECONDS
    run_passes "$WT" "$rdir" "$RUNS" "${sel[@]}"
    echo "  $RUNS passes in $(( SECONDS - t0 )) s"
    local rc=0
    python3 "$SELF_DIR/rt_stats.py" record --history "$HIST" --sha "$sha" --pr "$pr" \
        --round "$n" --flags-out "$rdir/flagged" "$rdir"/pass*.xml | tee "$rdir/summary" || rc=$?
    local flagged=""; [ -s "$rdir/flagged" ] && flagged="$(paste -sd, "$rdir/flagged")"
    if [ "$rc" -eq 1 ]; then
        while read -r c; do
            printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$(date -u +%FT%TZ)" "$n" "$sha" "$pr" "$c" \
                "$(awk -F'\t' -v s="$sha" -v c="$c" -v r="$n" '$2==r && $3==s && $5==c {print $7"/"$6}' "$HIST" | tail -1)"
        done < "$rdir/flagged" >> "$STATE/flags.tsv"
    fi
    local res=ok; [ "$rc" -eq 1 ] && res=flag; [ "$rc" -gt 1 ] && res=error
    set_status state=idle last_round="$n" last_sha="$sha" last_pr="$pr" last_result="$res" \
               last_flagged="$flagged" last_finished="$(date -u +%FT%TZ)" step=
    return "$rc"
}

if [ "$MODE" = once ]; then
    round; exit $?
fi

# --loop
while :; do
    round || true
    if [ -z "$RESAMPLE" ]; then
        while :; do
            set_status state=sleeping step="until origin/main moves (poll ${POLL}s)"
            sleep "$POLL" & wait $!
            git -C "$MAIN_REPO" fetch -q origin main 2>/dev/null || continue
            [ "$(git -C "$MAIN_REPO" rev-parse "$REF^{commit}")" != "${ST[last_sha]:-}" ] && break
        done
    fi
done
