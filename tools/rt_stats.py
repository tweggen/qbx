#!/usr/bin/env python3
"""rt_stats.py -- the one statistic tools/rt_runner.sh and tools/rt_bisect.sh
decide by (QBX-510). Stdlib only.

THE QUESTION. A real-time case passed k of n runs at a commit. Did its pass rate
drop below its BASELINE, or is k/n what the case does anyway on this machine?

THE BASELINE of a case is its pooled pass count over the most recent
BASE_ROUNDS rounds of rt-history.tsv at OTHER (earlier) commits, shrunk
towards a prior of PRIOR_P with the weight of PRIOR_N runs:

    p0 = (passes_base + PRIOR_P * PRIOR_N) / (runs_base + PRIOR_N)

The prior keeps a case with little or no history (a new case) from being
judged against 0/0, and keeps a case that has never failed from having a
baseline of exactly 1.0, against which a single failure would be "impossible".
A FLAGGED round never enters a baseline: it is the drop being reported, and
pooling it would teach the baseline the new, worse rate, so a breakage left
unfixed would stop being flagged after a few rounds.

THE TEST is one-sided and exact: the case is FLAGGED when

    P(X <= k | X ~ Binomial(n, p0)) < ALPHA

With the defaults (ALPHA 0.01, prior 0.95 x 10): a case that passed 30 of 30
before has p0 = 0.9875, so 1 failure in 3 runs is p = 0.037 (not flagged, it is
a known kind of noise) and 2 in 3 is p = 0.0005 (flagged); 3 failures in 10
runs are flagged against a baseline above ~0.955, 5 in 10 against one above
~0.85. A case whose baseline is already 0.6 needs a far bigger drop -- which
is the point: the runner's job is to say "this got WORSE at this commit", and a case that was
always bad is a ticket, not a bisect.

Subcommands
  record   --history TSV --sha SHA --pr PR --round R JUNIT...
           aggregate the junit files of one round, judge every case against
           its baseline, append one row per case to TSV, print the flagged
           ones; exit 1 when any case is flagged.
  judge    --history TSV --case CASE --passes K --runs N [--baseline-shas FILE]
           one verdict, for the bisect: prints "bad p=... p0=..." or
           "good p=... p0=...", exit 1 for bad, 0 for good.
  counts   JUNIT...   print "case<TAB>passes<TAB>runs" (no judgement).
"""
import argparse
import math
import os
import sys
import time
import xml.etree.ElementTree as ET

ALPHA = float(os.environ.get("RT_ALPHA", "0.01"))
PRIOR_P = float(os.environ.get("RT_PRIOR_P", "0.95"))
PRIOR_N = float(os.environ.get("RT_PRIOR_N", "10"))
BASE_ROUNDS = int(os.environ.get("RT_BASE_ROUNDS", "10"))

HEADER = ["utc", "round", "sha", "pr", "case", "runs", "passes", "p0", "pvalue", "flag"]


def binom_cdf(k, n, p):
    """P(X <= k), X ~ Binomial(n, p), exact."""
    if k >= n:
        return 1.0
    if k < 0:
        return 0.0
    return sum(math.comb(n, i) * p ** i * (1 - p) ** (n - i) for i in range(k + 1))


def junit_counts(paths):
    """{case: [passes, runs]} over ctest --output-junit files. A test that did
    not run (notrun, disabled, skipped) is not a run."""
    out = {}
    for p in paths:
        try:
            root = ET.parse(p).getroot()
        except (ET.ParseError, OSError):
            continue   # a run killed mid-write is no evidence either way
        for tc in root.iter("testcase"):
            name = tc.get("name")
            status = (tc.get("status") or "").lower()
            kids = {c.tag for c in tc}
            if status in ("notrun", "disabled") or "skipped" in kids:
                continue
            failed = status in ("fail", "failed") or "failure" in kids or "error" in kids
            c = out.setdefault(name, [0, 0])
            c[1] += 1
            if not failed:
                c[0] += 1
    return out


def read_history(path):
    rows = []
    if not os.path.exists(path):
        return rows
    with open(path, encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if not parts or parts[0] == "utc" or len(parts) < 7:
                continue
            rows.append(dict(zip(HEADER, parts)))
    return rows


def baseline(rows, case, exclude_sha=None, only_shas=None):
    """(passes, runs) pooled over the case's latest BASE_ROUNDS rounds at other
    commits (or, for the bisect, only at the given commits)."""
    picked = []
    for r in reversed(rows):
        if r["case"] != case:
            continue
        if exclude_sha and r["sha"] == exclude_sha:
            continue
        if only_shas is not None and r["sha"] not in only_shas:
            continue
        if r.get("flag") == "FLAG":
            continue   # a flagged round is the drop, not the baseline
        picked.append(r)
        if len(picked) >= BASE_ROUNDS:
            break
    return (sum(int(r["passes"]) for r in picked), sum(int(r["runs"]) for r in picked))


def verdict(passes, runs, base_passes, base_runs):
    p0 = (base_passes + PRIOR_P * PRIOR_N) / (base_runs + PRIOR_N)
    pv = binom_cdf(passes, runs, p0) if runs > 0 else 1.0
    return p0, pv, (runs > 0 and passes < runs and pv < ALPHA)


def cmd_record(a):
    counts = junit_counts(a.junit)
    rows = read_history(a.history)
    new = not os.path.exists(a.history)
    flagged = []
    utc = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    with open(a.history, "a", encoding="utf-8") as f:
        if new:
            f.write("\t".join(HEADER) + "\n")
        for case in sorted(counts):
            k, n = counts[case]
            bp, bn = baseline(rows, case, exclude_sha=a.sha)
            p0, pv, flag = verdict(k, n, bp, bn)
            f.write("\t".join([utc, str(a.round), a.sha, a.pr, case, str(n), str(k),
                               "%.4f" % p0, "%.3g" % pv, "FLAG" if flag else ""]) + "\n")
            if flag:
                flagged.append((case, k, n, p0, pv, bp, bn))
    total = sum(n for _, n in counts.values())
    fails = sum(n - k for k, n in counts.values())
    print("rt_stats: %d cases, %d runs, %d failed runs, %d flagged"
          % (len(counts), total, fails, len(flagged)))
    for case, k, n, p0, pv, bp, bn in flagged:
        print("FLAG\t%s\t%d/%d\tbaseline %d/%d -> p0=%.3f\tp=%.3g"
              % (case, k, n, bp, bn, p0, pv))
    if a.flags_out:
        with open(a.flags_out, "w", encoding="utf-8") as f:
            for case, *_ in flagged:
                f.write(case + "\n")
    return 1 if flagged else 0


def cmd_judge(a):
    rows = read_history(a.history)
    only = None
    if a.baseline_shas:
        only = set(open(a.baseline_shas).read().split())
    bp, bn = baseline(rows, a.case, only_shas=only)
    bp += a.extra_passes
    bn += a.extra_runs
    p0, pv, flag = verdict(a.passes, a.runs, bp, bn)
    print("%s %d/%d baseline %d/%d p0=%.3f p=%.3g"
          % ("bad" if flag else "good", a.passes, a.runs, bp, bn, p0, pv))
    return 1 if flag else 0


def cmd_counts(a):
    for case, (k, n) in sorted(junit_counts(a.junit).items()):
        print("%s\t%d\t%d" % (case, k, n))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("record")
    r.add_argument("--history", required=True)
    r.add_argument("--sha", required=True)
    r.add_argument("--pr", default="")
    r.add_argument("--round", default="0")
    r.add_argument("--flags-out")
    r.add_argument("junit", nargs="+")
    j = sub.add_parser("judge")
    j.add_argument("--history", required=True)
    j.add_argument("--case", required=True)
    j.add_argument("--passes", type=int, required=True)
    j.add_argument("--runs", type=int, required=True)
    j.add_argument("--baseline-shas")
    j.add_argument("--extra-passes", type=int, default=0)
    j.add_argument("--extra-runs", type=int, default=0)
    c = sub.add_parser("counts")
    c.add_argument("junit", nargs="+")
    a = ap.parse_args()
    return {"record": cmd_record, "judge": cmd_judge, "counts": cmd_counts}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
