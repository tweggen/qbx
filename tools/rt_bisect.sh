#!/usr/bin/env bash
#
# tools/rt_bisect.sh <case> <good> <bad> [N] -- find the first-parent commit
# that made a real-time case worse (QBX-510).
#
#   <case>  the ctest name, e.g. qxa.live_handback_phase (matched exactly)
#   <good>  a commit where the case was fine (the runner's last unflagged sha)
#   <bad>   a commit where it was flagged (the runner's flagged sha)
#   N       runs per step (default 10, RT_BISECT_RUNS)
#
# It walks the FIRST-PARENT history of <bad> after <good> -- on main that is
# one merge commit per PR -- and binary-searches it, building each step in its
# own worktree (<repo>/.claude/worktrees/rt-bisect, RT_BISECT_WORKTREE) and
# running the case N times under the runner's load (RT_LOAD spinners at RT_DUTY%, fd 9
# closed). Each step is judged by tools/rt_stats.py's test, the SAME one the
# runner flags by, against the case's BASELINE: its rows in rt-history.tsv at
# <good> and <good>'s first-parent ancestors, plus N runs measured at <good>
# itself when the history holds fewer than 2N. A step whose "good" verdict is
# weak (p < RT_BISECT_RECHECK, default 0.2) is measured N more times and judged
# on the pooled count, because a bisect step misjudged as good sends the search
# the wrong way for the rest of the walk.
#
# It first confirms the drop at <bad>; if <bad> does not judge bad against the
# baseline there is nothing to find, and it stops (exit 2). It prints every
# step, then the first bad commit and the PR that introduced it
# ("Merge pull request #NNN"). Exit 0 = found, 2 = not reproduced, 3 = usage.
#
# Nothing is reverted (the author's decision, 2026-12-28): the answer is the
# PR to fix forward with a follow-up. The build takes RT_LOCK (as the runner);
# the runs never do. Logs: $RT_STATE_DIR/bisect/<utc>-<case>/.
set -uo pipefail

[ $# -ge 3 ] || { sed -n '3,8p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 3; }
CASE="$1"; GOOD_REF="$2"; BAD_REF="$3"; N="${4:-${RT_BISECT_RUNS:-10}}"

SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(git -C "$SELF_DIR" rev-parse --path-format=absolute --git-common-dir)" || exit 3
MAIN_REPO="$(dirname "$COMMON_DIR")"
WT="${RT_BISECT_WORKTREE:-$MAIN_REPO/.claude/worktrees/rt-bisect}"
STATE="${RT_STATE_DIR:-${XDG_STATE_HOME:-$HOME/.local/state}/qbx-rt}"
HIST="$STATE/rt-history.tsv"
LOAD="${RT_LOAD:-4}"; JOBS=1; PASS_TIMEOUT="${RT_PASS_TIMEOUT:-1800}"
RECHECK="${RT_BISECT_RECHECK:-0.2}"
OUT="$STATE/bisect/$(date -u +%Y%m%dT%H%M%SZ)-$CASE"
RT_XDG="$OUT/xdg"
mkdir -p "$OUT" "$RT_XDG"

# shellcheck source=tools/rt_lib.sh
. "$SELF_DIR/rt_lib.sh"
trap 'stop_spinners' EXIT
trap 'exit 143' TERM INT

GOOD="$(git -C "$MAIN_REPO" rev-parse --verify "$GOOD_REF^{commit}")" || exit 3
BAD="$(git -C "$MAIN_REPO" rev-parse --verify "$BAD_REF^{commit}")" || exit 3
git -C "$MAIN_REPO" merge-base --is-ancestor "$GOOD" "$BAD" || {
    echo "rt_bisect: $GOOD_REF is not an ancestor of $BAD_REF" >&2; exit 3; }
mapfile -t COMMITS < <(git -C "$MAIN_REPO" rev-list --first-parent --reverse "$GOOD..$BAD")
[ ${#COMMITS[@]} -gt 0 ] || { echo "rt_bisect: no commits between them" >&2; exit 3; }

# The baseline commits: <good> and its first-parent ancestors.
git -C "$MAIN_REPO" rev-list --first-parent --max-count=2000 "$GOOD" > "$OUT/baseline-shas"
CASE_RE="^$(printf '%s' "$CASE" | sed 's/[][\.*^$+?(){}|]/\\&/g')\$"

EXTRA_P=0; EXTRA_N=0
measure() {   # measure <sha> <tag> -> sets M_PASS M_RUNS
    local sha="$1" tag="$2"
    local d="$OUT/$tag-${sha:0:7}"
    mkdir -p "$d"
    if ! checkout_and_build "$WT" "$sha" "$d/build.log"; then
        echo "rt_bisect: build of ${sha:0:10} failed, see $d/build.log" >&2; exit 3
    fi
    if [ "$(ctest --test-dir "$WT/smaragd/build" -N -R "$CASE_RE" | sed -n 's/^Total Tests: *//p')" != 1 ]; then
        echo "rt_bisect: ${sha:0:10} has no ctest case $CASE" >&2; M_PASS=0; M_RUNS=0; return
    fi
    run_passes "$WT" "$d" "$N" -R "$CASE_RE" > "$d/passes.log"
    read -r M_PASS M_RUNS < <(python3 "$SELF_DIR/rt_stats.py" counts "$d"/pass*.xml | awk -F'\t' '{p+=$2; n+=$3} END {print p+0, n+0}')
}
judge() {   # judge <passes> <runs> -> prints the verdict line, returns 1 for bad
    python3 "$SELF_DIR/rt_stats.py" judge --history "$HIST" --case "$CASE" \
        --passes "$1" --runs "$2" --baseline-shas "$OUT/baseline-shas" \
        --extra-passes "$EXTRA_P" --extra-runs "$EXTRA_N"
}
step() {      # step <sha> <tag> -> returns 1 for bad, 0 for good; logs a line
    local sha="$1" tag="$2" v rc
    measure "$sha" "$tag"
    v="$(judge "$M_PASS" "$M_RUNS")"; rc=$?
    if [ "$rc" -eq 0 ] && [ "$M_RUNS" -gt 0 ]; then
        local pv; pv="$(sed -n 's/.* p=//p' <<<"$v")"
        if python3 -c "import sys; sys.exit(0 if float('$pv') < float('$RECHECK') else 1)"; then
            local p1="$M_PASS" n1="$M_RUNS"
            measure "$sha" "$tag-recheck"
            M_PASS=$(( M_PASS + p1 )); M_RUNS=$(( M_RUNS + n1 ))
            v="$(judge "$M_PASS" "$M_RUNS") (rechecked)"; rc=$?
            [[ "$v" == bad* ]] && rc=1
        fi
    fi
    printf '%-8s %s %-8s %s\n' "$tag" "${sha:0:10}" "$(pr_of "$sha")" "$v" | tee -a "$OUT/steps"
    return "$rc"
}

echo "rt_bisect: $CASE over ${#COMMITS[@]} first-parent commits after ${GOOD:0:10}, $N runs per step"
echo "  logs: $OUT"
read -r BP BN < <(awk -F'\t' -v c="$CASE" 'NR==FNR {s[$1]=1; next} $5==c && ($3 in s) {p+=$7; n+=$6} END {print p+0, n+0}' "$OUT/baseline-shas" "$HIST" 2>/dev/null || echo "0 0")
if [ "${BN:-0}" -lt $(( 2 * N )) ]; then
    echo "  history holds $BN run(s) of $CASE at or before good: measuring good itself"
    measure "$GOOD" good
    EXTRA_P="$M_PASS"; EXTRA_N="$M_RUNS"
    printf '%-8s %s %-8s %d/%d (baseline)\n' good "${GOOD:0:10}" "$(pr_of "$GOOD")" "$M_PASS" "$M_RUNS" | tee -a "$OUT/steps"
fi
if step "$BAD" bad; then
    echo "rt_bisect: the drop does not reproduce at ${BAD:0:10} against the baseline; nothing to bisect"
    exit 2
fi

lo=-1; hi=$(( ${#COMMITS[@]} - 1 ))   # lo: known good (-1 = <good>), hi: known bad
while [ $(( hi - lo )) -gt 1 ]; do
    mid=$(( (lo + hi) / 2 ))
    if step "${COMMITS[$mid]}" "step"; then lo=$mid; else hi=$mid; fi
done
FIRST="${COMMITS[$hi]}"
echo
echo "rt_bisect: first bad first-parent commit: ${FIRST:0:10} $(pr_of "$FIRST")"
echo "  $(git -C "$MAIN_REPO" log -1 --format='%s' "$FIRST")"
echo "$FIRST $(pr_of "$FIRST")" > "$OUT/result"
exit 0
