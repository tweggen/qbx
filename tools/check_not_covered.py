#!/usr/bin/env python3
"""Every NOT COVERED item of the live lane's invariants is accounted for.

Plan 61 M8 (QBX-507): a NOT COVERED item in `smaragd/tw303a/playback/
CONTRACT.md` invs. 22-46 names exactly one of four labels, in the CONTRACT's
NOT COVERED register (the section after inv. 46):

  cell <id>               a sweep cell pinned PASSING in live_sweep_baseline.inc
  failing <id> QBX-<n>    a sweep cell pinned FAILING, with its ticket
  qxa live_<name>         a monitor-side item gated by that qxa case
  s7 <anchor>             an entry of plan 61 §7, resolved by its `s7:<anchor>`

There is no fifth label: a playback_test unit case or a ticket without a
cell is not one (the author, 2027-01-01). A gap owed a gate is a §7 entry
whose anchor starts `gate-owed-` and which names its QBX ticket.

What is checked:
  1. THE TEXT. Inside invs. 22-46 each `NOT COVERED:` opens a list whose
     items carry `[NC-<inv>.<n>]` tags, the inv being the one it stands in;
     at least one tag follows each opener before the next opener or the end
     of the invariant. Any other `NOT COVERED` (a cross-reference) must cite
     an `NC-` id within its sentence. Every tag appears once.
  2. THE REGISTER. Each tag has exactly one row, each row exactly one tag in
     the text, and each row exactly one well-formed label.
  3. THE LABELS RESOLVE. A cell id is built from the sweep's own names
     (live_sweep.cc's kCtxName / kPhaseName / kEvName, plus `.timeout`) and
     pinned in live_sweep_baseline.inc - passing for `cell`, failing for
     `failing`; a qxa exists as smaragd/tests/cases/live_<name>.qxa; an s7
     anchor exists in plan 61 §7 exactly once, and a gate-owed one names a
     QBX ticket.

It prints the count per label, so the growth of §7 is visible.

Run from the repo root:  python tools/check_not_covered.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONTRACT = os.path.join("smaragd", "tw303a", "playback", "CONTRACT.md")
SWEEP = os.path.join("smaragd", "tw303a", "playback", "tests", "live_sweep.cc")
BASELINE = os.path.join("smaragd", "tw303a", "playback", "tests",
                        "live_sweep_baseline.inc")
CASES = os.path.join("smaragd", "tests", "cases")
PLAN = os.path.join("plan", "proposed", "61_LIVE_LANE_OWNERSHIP.md")

FIRST_INV, LAST_INV = 22, 46
REGISTER_HEADING = "### The NOT COVERED register"
PASS_SIGNATURE = "P1=0 P2=0/0/0 P3=0 P4=0 lock=0 to=0"

TAG = re.compile(r"\[NC-(\d+)\.(\d+)\]")
NC_ID = re.compile(r"\bNC-\d+\.\d+\b")
INV_START = re.compile(r"^(\d+)\. ")
ROW = re.compile(r"^\s{4}(NC-(\d+)\.(\d+))\s+(\S+)\s+(.*?)\s+-\s+\S.*$")


def read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def invariant_spans(lines):
    """(inv number, first line index, end index) for invs FIRST..LAST, the
    last ending at the register heading (or the next unindented text)."""
    starts = []
    for i, ln in enumerate(lines):
        m = INV_START.match(ln)
        if m:
            starts.append((int(m.group(1)), i))
    spans = []
    for k, (n, i) in enumerate(starts):
        if not FIRST_INV <= n <= LAST_INV:
            continue
        j = i + 1
        stop = starts[k + 1][1] if k + 1 < len(starts) else len(lines)
        while j < stop:
            ln = lines[j]
            if ln.strip() and not ln.startswith(" "):
                break          # unindented text ends an item of the list
            j += 1
        spans.append((n, i, j))
    return spans


def sweep_names(src):
    def arr(name):
        m = re.search(r"%s\[[^\]]*\]\s*=\s*\{([^}]*)\}" % name, src)
        if not m:
            return None
        return re.findall(r'"([^"]+)"', m.group(1))
    return arr("kCtxName"), arr("kPhaseName"), arr("kEvName")


def main():
    errors = []
    text = read(CONTRACT)
    lines = text.split("\n")

    # ---- 1. the text
    spans = invariant_spans(lines)
    found = {n for n, _, _ in spans}
    for n in range(FIRST_INV, LAST_INV + 1):
        if n not in found and n != 26:      # inv. 26 was never assigned
            errors.append("inv. %d not found in %s" % (n, CONTRACT))
    tags = {}            # "NC-a.b" -> line number
    for n, i, j in spans:
        body = "\n".join(lines[i:j])
        base = sum(len(l) + 1 for l in lines[:i])
        for m in TAG.finditer(body):
            tid = "NC-%s.%s" % (m.group(1), m.group(2))
            ln = text.count("\n", 0, base + m.start()) + 1
            if int(m.group(1)) != n:
                errors.append("%s:%d: %s stands in inv. %d" % (CONTRACT, ln, tid, n))
            if tid in tags:
                errors.append("%s:%d: %s tagged twice (also line %d)"
                              % (CONTRACT, ln, tid, tags[tid]))
            tags[tid] = ln
        openers = [m.start() for m in re.finditer(r"NOT COVERED", body)]
        for k, pos in enumerate(openers):
            ln = text.count("\n", 0, base + pos) + 1
            after = body[pos + len("NOT COVERED"):]
            if after.startswith(":"):
                end = openers[k + 1] if k + 1 < len(openers) else len(body)
                if not TAG.search(body[pos:end]):
                    errors.append("%s:%d: a NOT COVERED list with no [NC-%d.n] tag"
                                  % (CONTRACT, ln, n))
            else:
                window = body[max(0, pos - 120):pos + 140]
                if not NC_ID.search(window):
                    errors.append("%s:%d: 'NOT COVERED' is neither a list opener"
                                  " ('NOT COVERED:') nor a cross-reference citing"
                                  " an NC- id" % (CONTRACT, ln))

    # ---- 2. the register
    if text.count(REGISTER_HEADING) != 1:
        errors.append("%s: the register heading %r must appear once"
                      % (CONTRACT, REGISTER_HEADING))
        reg_lines = []
    else:
        start = text.index(REGISTER_HEADING)
        rest = text[start:]
        nxt = re.search(r"\n(?:#|How to test:)", rest[len(REGISTER_HEADING):])
        reg = rest[:len(REGISTER_HEADING) + nxt.start()] if nxt else rest
        reg_lines = reg.split("\n")
        reg_first = text.count("\n", 0, start) + 1

    rows = {}
    for k, ln in enumerate(reg_lines):
        if not ln.startswith("    NC-"):
            continue
        lno = reg_first + k
        m = ROW.match(ln)
        if not m:
            errors.append("%s:%d: a register row is malformed: %r"
                          % (CONTRACT, lno, ln.strip()))
            continue
        tid, kind, label = m.group(1), m.group(4), m.group(5).split()
        if tid in rows:
            errors.append("%s:%d: %s has two register rows" % (CONTRACT, lno, tid))
        rows[tid] = (kind, label, lno)

    for tid, ln in sorted(tags.items()):
        if tid not in rows:
            errors.append("%s:%d: %s has no register row" % (CONTRACT, ln, tid))
    for tid, (_, _, lno) in sorted(rows.items()):
        if tid not in tags:
            errors.append("%s:%d: register row %s is tagged nowhere in invs. %d-%d"
                          % (CONTRACT, lno, tid, FIRST_INV, LAST_INV))

    # ---- 3. the labels resolve
    src = read(SWEEP)
    ctx, ph, ev = sweep_names(src)
    if not (ctx and ph and ev):
        errors.append("%s: kCtxName/kPhaseName/kEvName not found" % SWEEP)
        ctx, ph, ev = [], [], []
    pinned = dict(re.findall(r'\{\s*"([^"]+)",\s*"([^"]+)"\s*\}', read(BASELINE)))

    plan = read(PLAN)
    m7 = re.search(r"\n## 7\. .*?(?=\n## 8\. )", plan, re.S)
    s7 = m7.group(0) if m7 else ""
    if not s7:
        errors.append("%s: section 7 not found" % PLAN)
    bullets = re.split(r"\n(?=- \*\*)", s7)
    anchors = {}
    for b in bullets:
        for a in re.findall(r"`s7:([a-z0-9-]+)`", b):
            anchors.setdefault(a, []).append(b)

    def cell_ok(cid, lno):
        parts = cid.split(".")
        if parts[-1] == "timeout" and len(parts) == 4:
            parts = parts[:3]
        if len(parts) != 3 or parts[0] not in ctx or parts[1] not in ph \
                or parts[2] not in ev:
            errors.append("%s:%d: %s is not a cell the sweep (%s) can generate"
                          % (CONTRACT, lno, cid, SWEEP))
            return None
        if cid not in pinned:
            errors.append("%s:%d: cell %s is not pinned in %s"
                          % (CONTRACT, lno, cid, BASELINE))
            return None
        return pinned[cid] == PASS_SIGNATURE

    counts = {"cell": 0, "failing": 0, "qxa": 0, "s7": 0}
    gate_owed = 0
    for tid, (kind, label, lno) in sorted(rows.items()):
        if kind not in counts:
            errors.append("%s:%d: %s: label %r is none of cell/failing/qxa/s7"
                          % (CONTRACT, lno, tid, kind))
            continue
        want = {"cell": 1, "failing": 2, "qxa": 1, "s7": 1}[kind]
        if len(label) != want:
            errors.append("%s:%d: %s: '%s' takes %d argument(s), got %r"
                          % (CONTRACT, lno, tid, kind, want, label))
            continue
        counts[kind] += 1
        if kind == "cell":
            ok = cell_ok(label[0], lno)
            if ok is False:
                errors.append("%s:%d: %s: cell %s is pinned FAILING (%s), not passing"
                              % (CONTRACT, lno, tid, label[0], pinned[label[0]]))
        elif kind == "failing":
            ok = cell_ok(label[0], lno)
            if ok is True:
                errors.append("%s:%d: %s: cell %s is pinned PASSING; label it 'cell'"
                              % (CONTRACT, lno, tid, label[0]))
            if not re.fullmatch(r"QBX-\d+", label[1]):
                errors.append("%s:%d: %s: %r is not a QBX ticket"
                              % (CONTRACT, lno, tid, label[1]))
        elif kind == "qxa":
            name = label[0]
            path = os.path.join(CASES, name + ".qxa")
            if not re.fullmatch(r"live_[a-z0-9_]+", name):
                errors.append("%s:%d: %s: %r is not a live_<name> case"
                              % (CONTRACT, lno, tid, name))
            elif not os.path.isfile(os.path.join(ROOT, path)):
                errors.append("%s:%d: %s: %s does not exist"
                              % (CONTRACT, lno, tid, path))
        else:
            a = label[0]
            hits = anchors.get(a, [])
            if len(hits) != 1:
                errors.append("%s:%d: %s: anchor `s7:%s` appears %d times in %s §7"
                              % (CONTRACT, lno, tid, a, len(hits), PLAN))
            elif a.startswith("gate-owed-"):
                gate_owed += 1
                if not re.search(r"QBX-\d+", hits[0]):
                    errors.append("%s:%d: %s: §7 `s7:%s` owes a gate but names no"
                                  " ticket" % (CONTRACT, lno, tid, a))
    for a, hits in sorted(anchors.items()):
        if len(hits) > 1:
            errors.append("%s: anchor `s7:%s` is given to %d §7 entries"
                          % (PLAN, a, len(hits)))

    summary = ("%d NOT COVERED items in invs. %d-%d: cell %d, failing %d, qxa %d,"
               " s7 %d (gate owed %d); plan 61 §7 has %d anchored entries"
               % (len(rows), FIRST_INV, LAST_INV, counts["cell"], counts["failing"],
                  counts["qxa"], counts["s7"], gate_owed, len(anchors)))
    if errors:
        for e in errors:
            print(e)
        print("check_not_covered: FAIL (%d problem(s)); %s" % (len(errors), summary))
        return 1
    print("check_not_covered: PASS - " + summary)
    return 0


if __name__ == "__main__":
    sys.exit(main())
