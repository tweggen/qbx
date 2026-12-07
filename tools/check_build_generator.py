#!/usr/bin/env python3
"""ci/build.sh picks its CMake generator out loud, and never falls back on Windows.

QBX-150. `_env.sh`'s pick_generator() used `-G Ninja` only when `ninja` was on
PATH, and otherwise printed a note and let CMake choose its default -- which on
Windows is the Visual Studio generator whenever VS is installed. That cannot
build this tree (Qt's MinGW kit plus vcpkg's x64-mingw-dynamic triplet), so the
configure or the build failed far from the cause, or produced a tree that every
later incremental build kept using.

This is not a static checker: it RUNS ci/build.sh and _env.sh, copied into a
throwaway fake checkout, under a PATH built by hand. The PATH holds symlinks to
the few real tools the scripts use (bash, sed, ls, ...) and stubs for the rest:

  uname   reports Linux or MINGW64_NT, so the Windows branch runs on any host
  cmake   records its arguments and creates build/, instead of configuring
  ninja / make / g++   present only in the scenarios that want them

so every scenario can say exactly which tools exist, and "cmake was never
called" means the script stopped BEFORE configuring. It needs bash and the
usual coreutils, nothing else -- no Qt, no compiler, no network -- which is
why ci/gates.sh runs it with the static checkers.

Run from the repo root:  python3 tools/check_build_generator.py
"""
import os
import shutil
import stat
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# The real tools ci/build.sh and _env.sh call on the paths exercised here.
# ninja, make, g++, cmake and uname are deliberately NOT in this list.
REAL_TOOLS = ["bash", "sh", "sed", "dirname", "basename", "ls", "sort", "tail",
              "head", "rm", "mkdir", "cat", "touch"]

QT_VERSION = "6.11.1"


def write_exe(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)


def stub(name):
    return "#!/bin/sh\n# stub %s for tools/check_build_generator.py\nexit 0\n" % name


CMAKE_STUB = """#!/bin/sh
# Records the call; for a configure (-B <dir>) creates the dir, as cmake would.
echo "$*" >> "$CMAKE_LOG"
if [ "$1" = "-B" ]; then mkdir -p "$2"; fi
exit 0
"""


def make_sandbox(top, sc):
    """Build the fake checkout, Qt tree and PATH for one scenario."""
    repo = os.path.join(top, "repo")
    shutil.copy(os.path.join(ROOT, "ci", "build.sh"), os.path.join(top, "build.sh.tmp"))
    os.makedirs(os.path.join(repo, "ci"))
    shutil.move(os.path.join(top, "build.sh.tmp"), os.path.join(repo, "ci", "build.sh"))
    shutil.copy(os.path.join(ROOT, "_env.sh"), os.path.join(repo, "_env.sh"))
    # ensure_submodules looks for this sentinel and returns early when present.
    write(os.path.join(repo, "smaragd", "third_party", "clap", "include", "clap", "clap.h"), "")
    write(os.path.join(repo, ".git"), "gitdir: nowhere\n")

    # A Qt online-installer-shaped tree: <top>/Qt/<ver>/<kit> and <top>/Qt/Tools.
    kit = "mingw_64" if sc["platform"] == "windows" else "gcc_64"
    qt_root = os.path.join(top, "Qt")
    qt_prefix = os.path.join(qt_root, QT_VERSION, kit)
    write(os.path.join(qt_prefix, "lib", "cmake", "Qt6", "Qt6Config.cmake"), "")
    write(os.path.join(qt_prefix, "include", "QtCore", "qtcoreversion.h"),
          '#define QTCORE_VERSION_STR "%s"\n' % QT_VERSION)
    qt_tools = sc.get("qt_tools", ())
    if qt_tools is not None and "dir" in qt_tools:
        os.makedirs(os.path.join(qt_root, "Tools"))
    if qt_tools and "mingw" in qt_tools:
        write_exe(os.path.join(qt_root, "Tools", "mingw1310_64", "bin", "g++"), stub("g++"))
    if qt_tools and "ninja" in qt_tools:
        write_exe(os.path.join(qt_root, "Tools", "Ninja", "ninja"), stub("ninja"))

    # An existing build tree, when the scenario has one.
    tree = sc.get("tree")
    if tree:
        build = os.path.join(repo, "smaragd", "build")
        write(os.path.join(build, "CMakeCache.txt"),
              "# stub cache\nCMAKE_GENERATOR:INTERNAL=%s\n" % tree["generator"])
        write(os.path.join(build, ".qt-version"), tree.get("stamp", QT_VERSION) + "\n")

    # PATH: real tools by symlink, then stubs.
    bindir = os.path.join(top, "bin")
    os.makedirs(bindir)
    for t in REAL_TOOLS:
        real = shutil.which(t)
        if not real:
            raise RuntimeError("host lacks '%s', which this harness needs" % t)
        os.symlink(real, os.path.join(bindir, t))
    uname = "MINGW64_NT-10.0-26100" if sc["platform"] == "windows" else "Linux"
    write_exe(os.path.join(bindir, "uname"), "#!/bin/sh\necho %s\n" % uname)
    write_exe(os.path.join(bindir, "cmake"), CMAKE_STUB)
    for t in sc.get("path_tools", ()):
        write_exe(os.path.join(bindir, t), stub(t))

    home = os.path.join(top, "home")
    os.makedirs(home)
    return repo, qt_prefix, bindir, home


def run_scenario(sc):
    top = tempfile.mkdtemp(prefix="qbx-genchk.")
    try:
        repo, qt_prefix, bindir, home = make_sandbox(top, sc)
        cmake_log = os.path.join(top, "cmake.log")
        env = {"PATH": bindir, "HOME": home, "CMAKE_LOG": cmake_log, "LC_ALL": "C"}
        args = [os.path.join(bindir, "bash"), os.path.join(repo, "ci", "build.sh"),
                qt_prefix] + sc.get("args", [])
        p = subprocess.run(args, cwd=repo, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, universal_newlines=True, timeout=60)
        out = p.stdout
        calls = []
        if os.path.exists(cmake_log):
            with open(cmake_log) as f:
                calls = [l.rstrip("\n") for l in f]
        cache_kept = os.path.exists(os.path.join(repo, "smaragd", "build", "CMakeCache.txt"))

        problems = []
        if sc["ok"] and p.returncode != 0:
            problems.append("expected exit 0, got %d" % p.returncode)
        if not sc["ok"] and p.returncode == 0:
            problems.append("expected a non-zero exit, got 0")
        for s in sc.get("out", ()):
            if s not in out:
                problems.append("output lacks %r" % s)
        configure = [c for c in calls if c.startswith("-B ")]
        want = sc.get("configure")
        if want is None:
            if calls:
                problems.append("cmake was called, expected the script to stop before "
                                "configuring: %r" % calls)
        elif want == "none":
            if configure:
                problems.append("expected no configure, got %r" % configure)
            if not calls:
                problems.append("expected an incremental cmake --build, cmake not called")
        else:
            if len(configure) != 1 or want not in configure[0]:
                problems.append("expected one configure containing %r, got %r"
                                % (want, configure))
        if sc.get("tree") and not sc["ok"] and not cache_kept:
            problems.append("the existing build tree was removed by a run that refused")
        return problems, p.returncode, out, calls
    finally:
        shutil.rmtree(top, ignore_errors=True)


# ok: expected success. configure: None = cmake must never run; "none" = an
# incremental build (cmake --build only); otherwise a substring of the one
# configure call. out: substrings the combined output must contain.
SCENARIOS = [
    # --- Windows -------------------------------------------------------------
    dict(name="windows: Qt Tools without Ninja, no ninja on PATH -> fatal",
         platform="windows", qt_tools=("dir", "mingw"), path_tools=(),
         ok=False, configure=None,
         out=("Error: 'ninja' not found", "/Qt/Tools/Ninja", "Qt Maintenance Tool")),
    dict(name="windows: no Tools dir, MinGW g++ on PATH, no ninja -> fatal (the AC case)",
         platform="windows", qt_tools=None, path_tools=("g++",),
         ok=False, configure=None,
         out=("Error: 'ninja' not found", "no Qt 'Tools' dir was found")),
    dict(name="windows: no Tools dir, no g++, no ninja -> fatal in setup_toolchain",
         platform="windows", qt_tools=None, path_tools=(),
         ok=False, configure=None,
         out=("Error: could not locate a Qt 'Tools' dir", "nor 'ninja'")),
    dict(name="windows: no Tools dir, no g++, ninja on PATH -> still fatal (no compiler)",
         platform="windows", qt_tools=None, path_tools=("ninja",),
         ok=False, configure=None,
         out=("Error: could not locate a Qt 'Tools' dir", "no MinGW 'g++'")),
    dict(name="windows: normal Qt install (Tools/mingw + Tools/Ninja) -> -G Ninja",
         platform="windows", qt_tools=("dir", "mingw", "ninja"), path_tools=(),
         ok=True, configure="-G Ninja", out=("Generator:   Ninja (",)),
    dict(name="windows: incremental over a Visual Studio tree -> refused, names --clean",
         platform="windows", qt_tools=("dir", "mingw", "ninja"), path_tools=(),
         tree=dict(generator="Visual Studio 17 2022"),
         ok=False, configure=None,
         out=("'Visual Studio 17 2022'", "./ci/build.sh --clean")),
    dict(name="windows: --clean over a Visual Studio tree -> Ninja, switch announced",
         platform="windows", qt_tools=("dir", "mingw", "ninja"), path_tools=(),
         tree=dict(generator="Visual Studio 17 2022"), args=["--clean"],
         ok=True, configure="-G Ninja",
         out=("switches the build tree from 'Visual Studio 17 2022' to 'Ninja'",)),
    # --- Linux (macOS takes the same branch) ---------------------------------
    dict(name="linux: ninja on PATH -> -G Ninja",
         platform="linux", path_tools=("ninja", "make", "g++"),
         ok=True, configure="-G Ninja", out=("Generator:   Ninja (",)),
    dict(name="linux: no ninja, make present -> -G Unix Makefiles, said out loud",
         platform="linux", path_tools=("make", "g++"),
         ok=True, configure="-G Unix Makefiles",
         out=("Generator:   Unix Makefiles", "sudo apt install ninja-build")),
    dict(name="linux: neither ninja nor make -> fatal before configuring",
         platform="linux", path_tools=("g++",),
         ok=False, configure=None,
         out=("Error: neither 'ninja' nor 'make'", "sudo apt install ninja-build")),
    dict(name="linux: Qt changed under a Ninja tree, ninja gone -> refused, tree kept",
         platform="linux", path_tools=("make", "g++"),
         tree=dict(generator="Ninja", stamp="6.10.2"),
         ok=False, configure=None,
         out=("Not switching a build tree's generator silently", "--clean")),
    dict(name="linux: --clean over a Ninja tree, ninja gone -> Makefiles, switch announced",
         platform="linux", path_tools=("make", "g++"),
         tree=dict(generator="Ninja"), args=["--clean"],
         ok=True, configure="-G Unix Makefiles",
         out=("switches the build tree from 'Ninja' to 'Unix Makefiles'",)),
    dict(name="linux: incremental Ninja tree -> builds, names the tree's generator",
         platform="linux", path_tools=("ninja", "make", "g++"),
         tree=dict(generator="Ninja"),
         ok=True, configure="none",
         out=("Generator:   Ninja (the existing build tree's)",)),
]


def main():
    failed = 0
    for sc in SCENARIOS:
        problems, rc, out, calls = run_scenario(sc)
        if problems:
            failed += 1
            print("FAIL  %s" % sc["name"])
            for pr in problems:
                print("      - %s" % pr)
            print("      exit %d; cmake calls: %r; output:" % (rc, calls))
            for line in out.splitlines():
                print("      | %s" % line)
        else:
            print("ok    %s" % sc["name"])
    if failed:
        print("\ncheck_build_generator: %d of %d scenarios FAILED" % (failed, len(SCENARIOS)))
        return 1
    print("\ncheck_build_generator: all %d scenarios pass" % len(SCENARIOS))
    return 0


if __name__ == "__main__":
    sys.exit(main())
