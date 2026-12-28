# tools/rt_lib.sh -- what tools/rt_runner.sh and tools/rt_bisect.sh share
# (QBX-510). Sourced, not run. The caller sets MAIN_REPO, LOAD, JOBS,
# PASS_TIMEOUT and an XDG dir (RT_XDG), and may define rt_step() to hear about
# progress.

SPIN=()
stop_spinners() { [ ${#SPIN[@]} -gt 0 ] && kill "${SPIN[@]}" 2>/dev/null; wait "${SPIN[@]}" 2>/dev/null; SPIN=(); }

type rt_step >/dev/null 2>&1 || rt_step() { :; }

pr_of() {   # the PR a first-parent main commit merged, or its subject
    local s; s="$(git -C "$MAIN_REPO" log -1 --format=%s "$1" 2>/dev/null)"
    if [[ "$s" =~ ^Merge\ pull\ request\ \#([0-9]+) ]]; then echo "#${BASH_REMATCH[1]}"; else echo "${s:0:60}" | tr '\t' ' '; fi
}

# checkout_and_build <worktree> <sha> <logfile> -- shared with rt_bisect.sh.
checkout_and_build() {
    local wt="$1" sha="$2" log="$3"
    if [ ! -e "$wt/.git" ]; then
        git -C "$MAIN_REPO" worktree add --detach "$wt" "$sha" >>"$log" 2>&1 || return 1
    else
        git -C "$wt" checkout -q --detach "$sha" >>"$log" 2>&1 || return 1
    fi
    git -C "$wt" submodule update --init -q >>"$log" 2>&1 || return 1
    if [ -n "${RT_LOCK:-}" ]; then
        ( cd "$wt" && flock "$RT_LOCK" ./ci/build.sh ) >>"$log" 2>&1 9>&-
    else
        ( cd "$wt" && ./ci/build.sh ) >>"$log" 2>&1 9>&-
    fi
}

# run_passes <worktree> <rdir> <n> <ctest-selection...> -- N passes under load,
# junit per pass. Never under the lock.
run_passes() {
    local wt="$1" rdir="$2" n="$3"; shift 3
    local i
    for i in $(seq 1 "$LOAD"); do
        setsid bash -c 'while :; do :; done' >/dev/null 2>&1 9>&- &
        SPIN+=($!)
    done
    for i in $(seq 1 "$n"); do
        rt_step "pass $i/$n"
        XDG_CONFIG_HOME="$RT_XDG" SMARAGD_LOG_CONSOLE=1 \
            timeout "$PASS_TIMEOUT" ctest --test-dir "$wt/smaragd/build" -j"$JOBS" \
                --output-on-failure --output-junit "$rdir/pass$i.xml" "$@" \
                >"$rdir/pass$i.log" 2>&1 9>&-
        echo "  pass $i/$n: ctest exit $? ($(grep -E 'tests passed' "$rdir/pass$i.log" | tail -1))"
    done
    stop_spinners
}

