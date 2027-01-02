#!/usr/bin/env python3
"""The live pump asks ONE question about ownership: mayRender().

Plan 61 M2 (QBX-500, playback inv. 43, O2): on the pump, a render, a
reposition, a pre-roll, a carry or a transport application of a track or an
insert happens only when the owner table says the pump may
(`LiveGraphPump::mayRender()`). Before M2 that answer was assembled at each
call site from four predicates with their own lifetimes - `twLivePlan::masked()`
(the tail's tracks), the pump's `jm()` (the join's), `rechaseHeld()` and
`joinHolds()` (the join's processors), and `joinPumpOwns()` (which part of a
job the pump still plays) - and every new path had to remember all of them:
inv. 22's skip list grew to six paths in prose and nine in code.

M2 removed those predicates. What stayed is MEMBERSHIP - which tracks belong
to a job, plan data the job was built from - under names that say so:
`twLivePlan::isTailMember()`, `LiveGraphPump::isJobMember()`. A membership
read answers "is this track part of that job", never "may the pump render it
now". This checker keeps it that way:

  1. THE OLD PREDICATES STAY GONE. `masked(`, `jm(`, `rechaseHeld(`,
     `joinHolds(` and `joinPumpOwns(` may not appear in the code (comments
     are stripped) of the live lane's sources or their tests.
  2. A NEW MEMBERSHIP READ ON THE PUMP IS A DECISION, NOT A DRIVE-BY. The
     number of `isTailMember(` / `isJobMember(` / `isJobProcessor_(` reads
     in `twlivepump.cc` is pinned below. A read added there is either an ownership question -
     then it is `mayRender()` - or a membership one (which buffer to sum,
     which job's lines to carry back, how a job maps onto a new plan): then
     raise the pin here, in the same commit, with the site named.

Run from the repo root:  python tools/check_live_ownership.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

SCAN = [
    os.path.join("smaragd", "tw303a", "playback"),
    os.path.join("smaragd", "main", "shell"),
]
EXTS = (".h", ".hpp", ".cc", ".cpp")

FORBIDDEN = [
    ("masked(", re.compile(r"(?:\.|->|\b)masked\s*\(")),
    ("jm(", re.compile(r"\bjm\s*\(")),
    ("rechaseHeld(", re.compile(r"\brechaseHeld\s*\(")),
    ("joinHolds(", re.compile(r"\bjoinHolds\s*\(")),
    ("joinPumpOwns(", re.compile(r"\bjoinPumpOwns\s*\(")),
]

PUMP = os.path.join("smaragd", "tw303a", "playback", "src", "twlivepump.cc")
MEMBERSHIP = re.compile(r"\b(isTailMember|isJobMember|isJobProcessor_)\s*\(")
# The membership reads twlivepump.cc makes (QBX-500), by kind. See the module
# docstring for when to raise a pin.
PINNED = {
    # 17: the kept-mapping map (adoptedMap_: the mappings the pump renders
    # under a plan; a departing member's never comes back to it); the masked
    # output and the flux (the tail's block stands in for its members);
    # workerOwnsLine() (it judges a SOURCE plan the table does not index);
    # decideTail()'s overlap scan (which tracks depart); restartTailOnPump()
    # (the tail's own members, which the pump took with the Dekker pair);
    # adoptJoin()'s mapping of a running job onto the new plan (3: it runs
    # before the table is remapped onto that plan); jobPartOnPump_()'s skip
    # of a part the tail plays; the hand-back's post-fade of a new child; the
    # owner mirror and the shadow check, which derive the table FROM
    # membership (6). 19 since QBX-501 (plan 61 M3): maskCancelled_()'s two
    # skips of a departing track (2: a cancelled member's tracks are masked,
    # and its re-chases substituted, only where the pump would render them -
    # a departing one is the tail's). 20 since QBX-546: cancelledOnPumpTrack_()'s
    # skip of a departing track (membership: the tail's hand-off waits for
    # the join worker itself, so such a track never makes an adoption wait).
    "isTailMember": 20,
    # 6: the flux's job block; the hand-back's line carry and post-fade (3);
    # the owner mirror and the shadow check (2).
    "isJobMember": 6,
    # 2: its definition; the shadow check's conflict counter. (QBX-501, plan
    # 61 M3, lowered from 3: the moved-mapping scan's skip of a job
    # cancelled at the adoption is gone - that state is explicit now, the
    # cancelled member's tracks masked by maskCancelled_() and Job-owned in
    # the table until its worker lets go.) 1 since QBX-546: the shadow
    # check's conflict counter asks jobMayRender_() (a member whose worker may
    # still render the processor), so only the definition is left.
    "isJobProcessor_": 1,
}


def strip_comments(text):
    # Block comments, then line comments; string literals in these files hold
    # no comment markers worth preserving for this check.
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def main():
    errors = []
    scanned = 0
    for top in SCAN:
        base = os.path.join(ROOT, top)
        for dirpath, _dirs, files in os.walk(base):
            for f in sorted(files):
                if not f.endswith(EXTS):
                    continue
                path = os.path.join(dirpath, f)
                rel = os.path.relpath(path, ROOT)
                with open(path, encoding="utf-8", errors="replace") as fh:
                    code = strip_comments(fh.read())
                scanned += 1
                for n, line in enumerate(code.split("\n"), 1):
                    for name, rx in FORBIDDEN:
                        if rx.search(line):
                            errors.append("%s:%d: %s is gone since plan 61 M2 (QBX-500): ask "
                                          "mayRender() for ownership, or isTailMember()/"
                                          "isJobMember() for membership" % (rel, n, name))
    if scanned == 0:
        errors.append("scanned no file under %s: the checker would be vacuous" % ", ".join(SCAN))

    path = os.path.join(ROOT, PUMP)
    if not os.path.exists(path):
        errors.append("%s is missing: the membership pin has nothing to count" % PUMP)
    else:
        with open(path, encoding="utf-8", errors="replace") as fh:
            code = strip_comments(fh.read())
        counts = {k: 0 for k in PINNED}
        for m in MEMBERSHIP.finditer(code):
            counts[m.group(1)] += 1
        if "mayRender(" not in code:
            errors.append("%s never asks mayRender(): the pump has no ownership read" % PUMP)
        for k, want in PINNED.items():
            if counts[k] != want:
                errors.append("%s: %d %s() read(s), pinned %d. A read added on the pump is "
                              "either ownership (use mayRender()) or membership (raise the "
                              "pin in tools/check_live_ownership.py with the site named)"
                              % (PUMP, counts[k], k, want))

    if errors:
        for e in errors:
            print(e)
        print("check_live_ownership: FAIL (%d)" % len(errors))
        return 1
    print("check_live_ownership: OK (%d files; pump membership reads %s)"
          % (scanned, ", ".join("%s=%d" % kv for kv in sorted(PINNED.items()))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
