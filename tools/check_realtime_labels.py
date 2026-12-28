#!/usr/bin/env python3
"""check_realtime_labels.py -- every qxa case that drives the clock says which
test tier it belongs to (QBX-510).

The suite has two tiers. A case whose result depends on wall-clock scheduling
(it runs the transport or the live pump on the headless device and asserts what
came out) carries the CTest label `realtime`; `ci/gates.sh --fast` leaves those
out, and tools/rt_runner.sh runs them continuously on the latest main. Plain
`ci/gates.sh` and CI still run everything.

A case declares its tier on a line of its own, normally straight after the XML
prolog:

    <!-- ctest-label: realtime -->
    <!-- ctest-label: realtime: <why, when it is not obvious> -->
    <!-- ctest-label: not-realtime: <why its assertions hold under any load> -->

smaragd/CMakeLists.txt reads the same line (file(STRINGS ... REGEX)) and sets
the label, so the marker is the label: there is no second list to keep in step.

WHAT THIS GATES. Without it the split decays: a new live case added without a
marker silently lands in the fast tier, where a loaded machine makes it flake,
or a case is mislabelled and nobody decides. So a case in the FAMILY below must
carry a marker, one way or the other, and every marker must be well formed:

  * the family is decided by what the case DOES, not only by its name: a case
    whose actions (comments stripped) use a verb that starts the transport,
    records, arms a track or feeds the live input is in it, and so is any case
    named like the live and record families (live_*, record_*, arr_record_*,
    monitor_*, rec_*). That is how a case added after this checker was written
    (another branch, a later milestone) is caught: it needs no list.
  * `not-realtime` needs a reason (at least a few words): the decision is the
    point, and "not-realtime" alone records none.
  * at most one marker per case, and no line that mentions ctest-label without
    matching the grammar (a typo would otherwise drop the label silently).

It also checks that smaragd/CMakeLists.txt still holds the regex that turns the
marker into the label, so the two cannot drift apart.

Stdlib only, like the other checkers. Exit 0 = pass, 1 = violations.
"""
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CASES = os.path.join(REPO, "smaragd", "tests", "cases")
CMAKE = os.path.join(REPO, "smaragd", "CMakeLists.txt")

# The CMake side: file(STRINGS ${_case} _rt_marker REGEX "<this>").
CMAKE_REGEX = '^<!-- ctest-label: realtime( |:)'

MARKER = re.compile(r'^<!-- ctest-label: (?P<body>.*) -->$')
BODY = re.compile(r'^(?:realtime|realtime: (?P<why>\S.*)|not-realtime: (?P<reason>\S.*))$')

# Verbs that make the clock part of the case: the transport, recording, an armed
# (live) track and the live input. A case that only renders offline, or calls
# a placement seam directly, needs no marker.
CLOCK_VERBS = {
    "toggle-playback", "press-play", "press-stop", "press-record",
    "record-start", "wait-playhead", "arm-track", "set-monitor-mode",
    "midi-in-event", "midi-in-replay", "wait-live-handback",
    "click-monitor-speaker",
}
FAMILY_PREFIXES = ("live_", "record_", "arr_record_", "monitor_", "rec_")
MIN_REASON_WORDS = 3

COMMENT = re.compile(r"<!--.*?-->", re.S)
VERB = re.compile(r"<([a-z][a-z0-9-]*)")


def classify(name, text):
    """Return (marker_kind or None, list of errors)."""
    errs = []
    kinds = []
    for i, raw in enumerate(text.split("\n"), 1):
        line = raw.rstrip("\r")
        if "ctest-label" not in line:
            continue
        m = MARKER.match(line)
        b = BODY.match(m.group("body")) if m else None
        if not b:
            errs.append("line %d: malformed tier marker %r (expected "
                        "'<!-- ctest-label: realtime -->' or "
                        "'<!-- ctest-label: not-realtime: <reason> -->')" % (i, line.strip()))
            continue
        if b.group("reason") is not None:
            if len(b.group("reason").split()) < MIN_REASON_WORDS:
                errs.append("line %d: not-realtime needs a reason of at least %d words"
                            % (i, MIN_REASON_WORDS))
            kinds.append("not-realtime")
        else:
            kinds.append("realtime")
    if len(kinds) > 1:
        errs.append("%d tier markers; a case has exactly one" % len(kinds))
    return (kinds[0] if kinds else None), errs


def in_family(name, text):
    if name.startswith(FAMILY_PREFIXES):
        return "its name (%s*)" % next(p for p in FAMILY_PREFIXES if name.startswith(p))
    verbs = set(VERB.findall(COMMENT.sub("", text))) & CLOCK_VERBS
    if verbs:
        return "it uses %s" % ", ".join("<%s>" % v for v in sorted(verbs))
    return None


def main():
    violations = []
    counts = {"realtime": 0, "not-realtime": 0, None: 0}

    try:
        cm = open(CMAKE, encoding="utf-8").read()
    except OSError as e:
        print("check_realtime_labels: cannot read %s: %s" % (CMAKE, e))
        return 1
    if 'REGEX "%s"' % CMAKE_REGEX not in cm:
        violations.append("smaragd/CMakeLists.txt: the marker regex %r is gone, so no "
                          "case would get the `realtime` label; keep it and this "
                          "checker's CMAKE_REGEX the same" % CMAKE_REGEX)

    names = sorted(f for f in os.listdir(CASES) if f.endswith(".qxa"))
    for f in names:
        name = f[:-4]
        text = open(os.path.join(CASES, f), encoding="utf-8", errors="replace").read()
        kind, errs = classify(name, text)
        counts[kind] += 1
        for e in errs:
            violations.append("smaragd/tests/cases/%s: %s" % (f, e))
        if kind is None:
            why = in_family(name, text)
            if why:
                violations.append(
                    "smaragd/tests/cases/%s: drives the clock (%s) but declares no "
                    "test tier. Add, after the XML prolog, either\n"
                    "        <!-- ctest-label: realtime -->\n"
                    "    if what it asserts depends on wall-clock scheduling (it then "
                    "runs post-merge, not in gates --fast), or\n"
                    "        <!-- ctest-label: not-realtime: <why load cannot change "
                    "the result> -->" % (f, why))

    if violations:
        for v in violations:
            print("  " + v)
        print("check_realtime_labels: %d violation(s)" % len(violations))
        return 1
    print("check_realtime_labels: %d cases, %d realtime, %d not-realtime by "
          "declaration, %d outside the clock-driving family"
          % (len(names), counts["realtime"], counts["not-realtime"], counts[None]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
