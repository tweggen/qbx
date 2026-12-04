#!/usr/bin/env python3
"""Every settings key is classified: roaming group or machine fact.

Plan 59 V6 (QBX-358, shell CONTRACT inv. 80). A work-style preference roams
with the user vault in `<vault>/.prefs/<group>.json`; a machine fact (audio
device, MIDI ports, paths, the plugin scan, layout, accounts) stays in this
machine's smaragd.ini. Which is which is ONE table,
smaragd/main/shell/src/sprefgroups.cpp, mirrored in the shell CONTRACT. A key
nobody classified is treated as a machine fact at run time -- so a new
work-style key that nobody put in the table would silently never roam, and a
new machine fact put in a group would follow the user to a device where it
means nothing. This checker makes "nobody classified it" a gate failure.

It enforces three things:

  1. EVERY KEY IN THE SOURCES MATCHES A ROW. The keys are found where they are
     spelled: every `SOpt::` constant in soptions.h, and the first argument of
     every value/setValue/contains/remove call in a product source that
     mentions SSettings, when that argument is a string literal, an `SOpt::`
     name or a file-local `k...` constant. An argument followed by `+` is a
     FAMILY (`"paths/" + context`) and must fall under a Prefix row.
  2. THE TABLE IS WELL-FORMED: every `SOpt::` name in it exists, no pattern is
     listed twice, and every roaming row is Exact (a group's keys are listed).
  3. THE CONTRACT'S TABLE IS THE SAME TABLE: the rows between
     `<!-- pref-groups:begin -->` and `<!-- pref-groups:end -->` in
     smaragd/main/shell/CONTRACT.md, as (key, match, group), equal the C++ ones.

A literal that is not a settings key (a QJsonObject field, a project
property) on a scanned line is excused with a
`// check_pref_groups: not-a-setting -- <why>` marker on that line.

Run from the repo root:  python3 tools/check_pref_groups.py
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOPTIONS = os.path.join(ROOT, "smaragd", "main", "servicesui", "include",
                        "app", "servicesui", "soptions.h")
TABLE = os.path.join(ROOT, "smaragd", "main", "shell", "src", "sprefgroups.cpp")
CONTRACT = os.path.join(ROOT, "smaragd", "main", "shell", "CONTRACT.md")
SCAN = os.path.join(ROOT, "smaragd", "main")
# Test code writes keys of its own on purpose ("unrelated/marker"); the gate
# is about the PRODUCT's keys.
SKIP_DIRS = {"tests", "testkit"}
MARKER = "check_pref_groups: not-a-setting"

GROUPS = {
    "Machine": "machine",
    "Recording": "recording",
    "MixerSampler": "mixer-sampler",
    "LookAndFeel": "look-and-feel",
    "MediaBrowser": "media-browser",
}

SOPT_DEF = re.compile(
    r'inline\s+constexpr\s+const\s+char\s*\*\s*(\w+)\s*=\s*"([^"]*)"')
ROW = re.compile(
    r'\{\s*(SOpt::\w+|"[^"]*")\s*,\s*(Exact|Prefix)\s*,\s*Group::(\w+)\s*\}')
CALL = re.compile(
    r'\b(?:value|setValue|contains|remove)\(\s*'
    r'(?:QStringLiteral\(\s*|QLatin1String\(\s*|QString::fromLatin1\(\s*|QString\(\s*)?'
    r'(SOpt::\w+|"[^"]*"|k[A-Z]\w*)\s*\)?\s*(\+)?')
LOCAL_CONST = re.compile(
    r'\bconst\s+char\s*\*\s*(?:const\s+)?(k[A-Z]\w*)\s*=\s*"([^"]*)"')
CONTRACT_ROW = re.compile(
    r'^\|\s*`([^`]+)`\s*\|\s*(exact|prefix)\s*\|\s*([a-z-]+)\s*\|')


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def sopt_keys():
    return {m.group(1): m.group(2) for m in SOPT_DEF.finditer(read(SOPTIONS))}


def resolve(token, sopt, local, where, problems):
    if token.startswith('"'):
        return token[1:-1]
    if token.startswith("SOpt::"):
        name = token[len("SOpt::"):]
        if name not in sopt:
            problems.append(f"{where}: {token} is not an SOpt key in soptions.h")
            return None
        return sopt[name]
    if token in local:
        return local[token]
    return None  # an identifier this checker cannot see through


def table_rows(sopt, problems):
    rows = []
    text = read(TABLE)
    for lineno, line in enumerate(text.splitlines(), 1):
        m = ROW.search(line)
        if not m:
            continue
        where = f"sprefgroups.cpp:{lineno}"
        key = resolve(m.group(1), sopt, {}, where, problems)
        group = m.group(3)
        if group not in GROUPS:
            problems.append(f"{where}: unknown group {group}")
            continue
        if key is None:
            continue
        rows.append((key, m.group(2).lower(), GROUPS[group], where))
    if not rows:
        problems.append("sprefgroups.cpp: no table rows found (the shape changed?)")
    seen = {}
    for key, match, group, where in rows:
        if key in seen:
            problems.append(f"{where}: '{key}' is listed twice (also {seen[key]})")
        seen[key] = where
        if group != "machine" and match != "exact":
            problems.append(f"{where}: roaming row '{key}' must be Exact")
    return rows


def classify(key, family, rows):
    """The group of `key`, or None. A FAMILY must fall under a Prefix row."""
    if not family:
        for k, match, group, _ in rows:
            if match == "exact" and k == key:
                return group
    best = None
    for k, match, group, _ in rows:
        if match != "prefix":
            continue
        base = k.rstrip("/")
        hit = (key.rstrip("/") == base and not family) \
            or key.startswith(base + "/") \
            or (family and key == base)
        if hit and (best is None or len(base) > len(best[0])):
            best = (base, group)
    return best[1] if best else None


def source_keys(sopt, problems):
    found = []  # (key, family, where)
    for name, key in sopt.items():
        found.append((key, False, f"soptions.h SOpt::{name}"))
    for dirpath, dirnames, filenames in os.walk(SCAN):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        for fn in filenames:
            if not fn.endswith((".cpp", ".h", ".mm")):
                continue
            path = os.path.join(dirpath, fn)
            text = read(path)
            if "SSettings" not in text:
                continue
            rel = os.path.relpath(path, ROOT)
            local = {m.group(1): m.group(2) for m in LOCAL_CONST.finditer(text)}
            for lineno, line in enumerate(text.splitlines(), 1):
                if MARKER in line:
                    continue
                for m in CALL.finditer(line):
                    token = m.group(1)
                    where = f"{rel}:{lineno}"
                    key = resolve(token, sopt, local, where, problems)
                    if key is None:
                        continue
                    # Only something shaped like an INI key: `group/name`.
                    if "/" not in key or key.startswith("/") or " " in key:
                        continue
                    found.append((key, bool(m.group(2)), where))
    return found


def contract_rows(problems):
    text = read(CONTRACT)
    begin = text.find("<!-- pref-groups:begin -->")
    end = text.find("<!-- pref-groups:end -->")
    if begin < 0 or end < 0 or end < begin:
        problems.append("CONTRACT.md: no <!-- pref-groups:begin/end --> table")
        return set()
    rows = set()
    for line in text[begin:end].splitlines():
        m = CONTRACT_ROW.match(line.strip())
        if m:
            rows.add((m.group(1), m.group(2), m.group(3)))
    return rows


def main():
    problems = []
    sopt = sopt_keys()
    rows = table_rows(sopt, problems)

    unclassified = []
    for key, family, where in source_keys(sopt, problems):
        if classify(key, family, rows) is None:
            kind = "family" if family else "key"
            unclassified.append(f"{where}: {kind} '{key}' is in no preference "
                                f"group and is not a machine fact")
    problems.extend(sorted(set(unclassified)))

    cpp = {(k, m, g) for k, m, g, _ in rows}
    doc = contract_rows(problems)
    for r in sorted(cpp - doc):
        problems.append(f"CONTRACT.md inv. 80 lacks the row `{r[0]}` | {r[1]} | {r[2]}")
    for r in sorted(doc - cpp):
        problems.append(f"CONTRACT.md inv. 80 has a row sprefgroups.cpp lacks: "
                        f"`{r[0]}` | {r[1]} | {r[2]}")

    if problems:
        print("check_pref_groups: FAIL")
        for p in problems:
            print("  " + p)
        print("Classify the key in smaragd/main/shell/src/sprefgroups.cpp AND "
              "in the table of smaragd/main/shell/CONTRACT.md inv. 80.")
        return 1
    print(f"check_pref_groups: OK ({len(rows)} rows; every key in the sources "
          f"is classified; the CONTRACT table matches)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
