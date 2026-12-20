# Building smaragd

The build system is **CMake** (>= 3.16).

All CMake commands below should be run from the `smaragd/` subdirectory of the
repository (the directory that contains `CMakeLists.txt`).

## Quick start (recommended): the build scripts

`ci/` wraps the CMake invocation and works on macOS, Linux, and Windows (Git
Bash / MSYS). The scripts detect the platform and locate the toolchain for you:

```bash
./ci/build.sh [QT_PATH]           # incremental (configures first if build/ is missing)
./ci/build.sh [QT_PATH] --clean   # clean rebuild (wipes build/, configures, builds)
./ci/build.sh --test              # ...and run ctest afterwards
./ci/clean.sh                     # drop smaragd/build/ without touching the checkout
./ci/install.sh                   # install the result for this user
./ci/uninstall.sh                 # remove it again
```

`ci/install.sh` installs the out-of-process plugin probe, `smaragd_pluginprobe`,
beside the app on every platform: inside the `.app` on macOS, in
`lib/smaragd/` next to the binary on Linux, and next to `smaragd.exe` on
Windows. The app looks for it in its own directory and scans plugins
in-process without it, so the script refuses a build that has no probe and
checks the installed copy afterwards (QBX-404). `ci/uninstall.sh` removes it
with the rest. On Linux, ctest's `install.ships_plugin_probe` installs into a
scratch `HOME` and checks that the installed app scans out of process.

**The C++ unit tests that need the app layers are inside `smaragd` itself**
(QBX-471): run one as `smaragd --unit-test <name>` (from `build/bin/`; on
macOS `smaragd.app/Contents/MacOS/smaragd`), list them with
`smaragd --unit-test --list`. ctest runs each in its own process under the
name it always had (`ctest -R fragment_test`). They used to be separate
executables, each a full copy of the app (~320 MB on Linux RelWithDebInfo,
~450 MB on Windows, 34 of them); release builds contain them too, on purpose.
A new such test is added with `smaragd_unit_test()` in
`smaragd/main/CMakeLists.txt`, never as its own `add_executable`. Engine-only
tests (everything in `tw303a/`, and `utf8_audio_path_test`) stay separate
executables, since they do not copy the app.

These replace the `./build.sh` and `./rebuild.sh` that used to sit at the repo
root; `--clean` is what `rebuild.sh` was. Every repo in the Nassau suite now
answers to the same verbs, which is the reason for the move. `_env.sh` stays at
the repo root — it is a sourced library, and nassau-suite's own `ci/build.sh`
reaches into this checkout for it so the product has exactly one Qt-detection
implementation.

`QT_PATH` is the Qt prefix (e.g. `/c/Qt/6.11.1/mingw_64`,
`$HOME/Qt/6.11.1/macos`, `$HOME/Qt/6.11.1/gcc_64`, or `/usr` for a distro Qt).
If omitted it is detected, in this order: the Qt installer's layout
(`~/Qt/6.x/<kit>`, `C:/Qt/...`, Homebrew's keg), then `qmake6`/`qtpaths6`/
`qmake` on PATH, then a system `Qt6Config.cmake` under `/usr`, `/usr/local` or
`/opt/qt6*`. You can also point at any kit explicitly.

What the scripts handle automatically (logic lives in `_env.sh`, which
`ci/build.sh` sources):

- **Platform detection** via `uname`.
- **Windows toolchain on PATH:** Qt's MinGW compiler and Ninja live in a
  *separate* `<QtRoot>/Tools` install, **not** inside the Qt prefix. The script
  derives `<QtRoot>` from `QT_PATH` and prepends `Tools/mingw*/bin`,
  `Tools/Ninja`, and `Tools/CMake*/bin` to `PATH`, so CMake/Ninja find
  `gcc`/`g++`/`ninja` without you naming the compiler.
- **The generator, named:** every configure prints `Generator:   ...`. Ninja
  when it is on PATH; on Linux/macOS without it, Unix Makefiles. **On Windows
  a missing ninja stops the script before configuring** (QBX-150): CMake's own
  default there is Visual Studio, which cannot drive the MinGW toolchain, so
  falling back to it only moved the failure somewhere unrelated. A missing
  `<QtRoot>/Tools` with no MinGW `g++` on PATH stops it the same way. Install
  MinGW and Ninja with the Qt Maintenance Tool (they land in `<QtRoot>/Tools`).
- **A build tree keeps its generator:** an incremental build names the tree's
  generator, a Windows tree that is not Ninja is refused, and a reconfigure
  that would change a tree's generator (a Qt upgrade with ninja gone from
  PATH, say) is refused too. `./ci/build.sh --clean` is the explicit way to
  switch, and it says that it does.
- **vcpkg wiring (Windows):** auto-detects a vcpkg install (`$VCPKG_ROOT`,
  a `vcpkg` beside the qbx checkout, `~/vcpkg`, `/c/vcpkg`, …) and passes `-DCMAKE_TOOLCHAIN_FILE` +
  `-DVCPKG_TARGET_TRIPLET=x64-mingw-dynamic` so the render deps
  (libsndfile/libvorbis) are found.

The manual CMake commands below remain valid if you prefer to drive CMake
directly or need a generator the scripts don't use (e.g. MSVC, Xcode).

### After a Qt upgrade, rebuild clean — ninja cannot see one

**A distro Qt upgrade under an existing `build/` silently produces a
miscompiled binary.** Packaged headers keep their UPSTREAM mtime — Ubuntu's Qt
6.11.2 headers are stamped 2026-05-11 — so after an upgrade the new headers are
*older* than the object files compiled against the previous version. Ninja
compares mtimes, finds nothing newer, and rebuilds nothing. The link then mixes
objects that assume the old Qt's inline layouts with the new Qt runtime.

It does not fail loudly. `ninja` reports the tree fully built, `cmake --build`
exits 0, and the compile flags are identical. What you get is a binary whose
inlined `QList::append` writes through a null pointer, so **every qxa case
SEGFAULTs in `SApplication`'s constructor** — measured on 2026-09-21 after
6.10.2 → 6.11.2, where 4/4 sampled cases crashed 100% on the incremental build
and passed 100% on a clean one (QBX-103).

`./ci/build.sh` guards this: a configure records the Qt version in
`smaragd/build/.qt-version`, and an incremental build whose resolved Qt no
longer matches announces the change and configures afresh instead. The guard is
best-effort — a Qt whose version cannot be queried gets no stamp and no check —
so the rule still stands on its own:

> If the Qt package changed, `./ci/build.sh --clean`. If a binary crashes
> somewhere it has no business crashing — inside Qt's own inlined container
> code, in a constructor, identically every time — suspect the build tree
> before the source.

`./ci/clean.sh`, or simply deleting `smaragd/build`, has the same effect for
this purpose.

## Requirements

| Tool          | Version  | Notes                                                                  |
|---------------|----------|------------------------------------------------------------------------|
| CMake         | >= 3.16  | The build system. Verified with 4.3.3.                                 |
| Qt            | Qt6 (Qt5 nominally) | `Core`, `Gui`, `Widgets`, `Xml`, `Network`, `Concurrent`. CMake prefers Qt6 if both are present; only Qt6 is tested. |
| C++ toolchain | C++17    | GCC, Clang, MSVC, or MinGW. Verified with MinGW 13.1.                  |
| libsndfile    | (any)    | Audio file I/O (WAV export). Required on all platforms.                |
| libvorbis + libogg | (any) | Ogg Vorbis audio codec (OGG export). Required on all platforms.   |
| pkg-config    | (any)    | macOS/Linux only: how the render deps are located. Windows uses vcpkg. |

Per-platform audio dependencies are listed below.

## Linux

### 1. Install the prerequisites

Debian / Ubuntu — this is the whole list, and it is the same line `_env.sh`'s
`apt_packages_line()` prints when something is missing (keep the two in step):

```bash
sudo apt install build-essential cmake ninja-build pkg-config git qt6-base-dev \
                 libsndfile1-dev libogg-dev libvorbis-dev libasound2-dev
```

Optional — the libsecret backend of `SSecretStore` (proposal 38):

```bash
sudo apt install libsecret-1-dev
```

It is deliberately NOT in the line above, which is the REQUIRED list and is
mirrored by `_env.sh`'s `apt_packages_line()` ("nothing here is optional").
Without it the credential store falls back to `none`, which means "Remember"
is disabled in the media browser's account dialog; nothing else changes, and
the build succeeds either way.

**Installing it is a CONFIGURE-time change, so re-configure afterwards** —
`./ci/build.sh --clean`, or `cmake` over an existing `build/`. CMake probes
`libsecret-1` with `pkg_check_modules` once, at configure time
(`main/CMakeLists.txt`), so an incremental `./ci/build.sh` after the install
will NOT pick it up and the backend stays `none`. A configure prints which
backend it settled on; `ctest -R secret_store_test` then names the backend it
actually exercised.

First verified on Ubuntu 2026-08-21 (libsecret 0.21.7), against a real Secret
Service session bus. It had never been compiled before that — and compiling it
took two fixes, because an optional dependency nobody installs is one nobody
builds: the `pkg_check_modules` call was missing `IMPORTED_TARGET` (so *finding*
libsecret broke the CMake generate step), and `ssecretstore_linux.cpp` included
Qt before glib (Qt's `#define signals public` against glib's `signals` member).
It is still **not covered by CI**: CI installs `libsecret-1-dev`, so the backend
is compiled on every push, but `secret_store_test` is one of CI's two Linux
exclusions, because a hosted runner has no session bus or keyring
(`docs/LINUX_GATE.md` §1). Exercising it stays a manual check on a desktop.
(The macOS Keychain backend is no longer unbuilt: `ssecretstore_mac.mm` is
compiled on every macOS build, and `secret_store_test` passed through it in the
hand-measured baseline of `docs/MACOS_GATE.md`.)

| Package | Why it is needed |
|---|---|
| `build-essential` | g++ and the C++17 toolchain. |
| `cmake` (>= 3.16) | The build system. |
| `ninja-build` | The generator the scripts prefer. **Not strictly required on Linux/macOS** — without it they configure with `-G "Unix Makefiles"` and print `Generator:   Unix Makefiles`. Neither ninja nor make stops the script before configuring. (On Windows ninja *is* required; see below.) |
| `pkg-config` | How `tw303a/CMakeLists.txt` finds sndfile/ogg/vorbis on Linux (`pkg_check_modules(... REQUIRED ...)`). Configure fails without it even when the libraries are installed. |
| `git` | Fetches the CLAP/VST3 submodules under `smaragd/third_party/`. Without them the build succeeds but **silently drops plugin hosting**, which disables the `plugin_*` qxa cases. It also fetches the **nassau-digital** core (proposal 56), which is NOT a submodule: `smaragd/cmake/NassauDigital.cmake` takes `-DNASSAU_DIGITAL_DIR=<checkout>`, else a sibling `../nassau-digital` beside this checkout, else a FetchContent of the commit pinned in `smaragd/tw303a/CMakeLists.txt` (needs github.com once; the repo is public). Unlike CLAP it is REQUIRED: finding none of the three (`-DNASSAU_DIGITAL_ALLOW_FETCH=OFF` and no checkout) stops the configure with the `git clone` command. The configure log says which route and commit it used (`nassau-digital: ...`). A worktree under `.claude/worktrees/` has no sibling at that depth and fetches. |
| `qt6-base-dev` | Qt 6 `Core` `Gui` `Widgets` `Xml` `Network` `Concurrent`. It also depends on the `qmake6` package, which puts `qmake6`/`qtpaths6` on PATH — that is how the scripts locate Qt with no `QT_PATH` argument (see below). |
| `libsndfile1-dev` | Audio file I/O: WAV and MP3 export, and general sample import (MP3/FLAC/AIFF/Ogg/Opus). MP3 in either direction needs a libsndfile built with its MPEG support (LAME + mpg123), which Debian/Ubuntu's is. |
| `libogg-dev`, `libvorbis-dev` | Ogg Vorbis export. Both are separate `find_package`/`pkg_check_modules` calls; `libvorbis-dev` does not pull `libogg-dev`'s headers in on every release. |
| `libasound2-dev` | ALSA — `ENABLE_ALSA` defaults **ON** on Linux, and it carries the MIDI half too (the ALSA sequencer, proposal 37 P7a). |

Verified on Ubuntu (development branch) with Qt 6.10.2. Names on other
distributions — **not verified on this repo's boxes**, so treat them as a
starting point:

- **Fedora / RHEL:** `gcc-c++ cmake ninja-build pkgconf-pkg-config git
  qt6-qtbase-devel libsndfile-devel libogg-devel libvorbis-devel
  alsa-lib-devel` (optional `libsecret-devel`)
- **Arch:** `base-devel cmake ninja git qt6-base libsndfile libogg libvorbis
  alsa-lib` (optional `libsecret`)
- **openSUSE:** `gcc-c++ cmake ninja pkg-config git qt6-base-devel
  libsndfile-devel libogg-devel libvorbis-devel alsa-devel`

### 2. Build

```bash
./ci/build.sh --clean   # from the repo root; no QT_PATH needed
```

The distro Qt is found automatically: its prefix is `/usr` and its CMake
package lives under `/usr/lib/<arch>/cmake/Qt6`, which is neither `~/Qt` nor a
Qt-installer "kit" directory — so `_env.sh` asks `qmake6`/`qtpaths6` for the
prefix, and failing that scans for a system `Qt6Config.cmake`. An official Qt
installer kit still wins when it is present and can always be forced
explicitly:

```bash
./ci/build.sh --clean "$HOME/Qt/6.11.1/gcc_64"
```

If a prerequisite is missing, `./ci/build.sh` prints the `apt install` line for
exactly what it could not find before CMake gets a chance to fail.

Driving CMake directly, if you prefer:

```bash
cd smaragd
cmake -B build -G Ninja -DCMAKE_PREFIX_PATH=/usr -DENABLE_ALSA=ON
cmake --build build -j
./build/bin/smaragd
```

### Status

**CI builds and tests Linux on every push**, but no gate drives a real audio
device. `.github/workflows/ci.yml` runs `ci/gates.sh` on a pinned Ubuntu image;
`docs/LINUX_GATE.md` holds the measured baseline and the two exclusions. CI
installs `libasound2-dev`, so the ALSA backend is compiled, but every
`--test-case` run selects the in-memory capture backend
(`smaragd/main/shell/src/main.cpp` sets `SMARAGD_AUDIO_BACKEND=capture`). By
the git log, ALSA **output** was last checked by hand on 2026-08-20, after the
module refactor (`ab0a3396`). ALSA **input** has been written and reviewed but
never run (`d1e27833`). **Xrun recovery** on both sides is reached by no test.
A timing figure in `plan/STATE.md` or a plan is a measurement on whatever
machine made it; the Linux figures with a stated provenance are CI's, in
`docs/LINUX_GATE.md`.

Other backends (PipeWire, PulseAudio, JACK) are stubbed in the CMake but their
runtime implementations are not yet wired up. Enable with
`-DENABLE_PIPEWIRE=ON`, etc., once the backends land.

## macOS

```bash
cd smaragd
cmake -B build -G Xcode -DCMAKE_PREFIX_PATH="$(brew --prefix qt@6)"
cmake --build build --config Release
```

Install dependencies via Homebrew:

```bash
brew install qt cmake libsndfile libvorbis
```

Alternatively, for Qt5:

```bash
brew install qt@5 cmake libsndfile libvorbis
```

> **Status:** Builds and runs; the CoreAudio backend is audible with a device
> picker. The build scripts also work here — `./ci/build.sh --clean $HOME/Qt/6.11.1/macos`
> (uses Ninja + clang). The Xcode generator above remains a valid alternative.

### macOS is the strictest compiler this project sees, and it is not a warning level

Apple clang uses **libc++**, and libc++'s headers include far less
transitively than libstdc++'s do. So a translation unit that uses `std::max`
with only `<cmath>` and `<cstdio>` compiles cleanly on the Linux and Windows
boxes this project is developed on and **fails to compile on macOS**:

```
error: no member named 'max' in namespace 'std'; did you mean 'fmax'?
```

`<algorithm>` (`max`/`min`/`sort`/`clamp`/`fill`/`copy`), `<cstdint>` (the
fixed-width integer types) and `<cstddef>` (`size_t`) are the three that bite.

**`<algorithm>` is now checked on every box**, because it is the one that
actually has bitten: `python3 tools/check_includes.py` fails when a file uses
`std::max`, `std::sort`, `std::fill` and the rest without including
`<algorithm>` itself. It found twelve such files when it landed — six in
`tw303a`, six in `main` — every one of which had compiled clean here for years.

**The other two are deliberately NOT checked, and the numbers are why.**
Measured on the same tree: **106** files use a `std::`-qualified `<cstdint>`
spelling without including `<cstdint>`, and **120** do the same for `<cstddef>`,
against **12** for `<algorithm>`. Those two ride in on `<string>`/`<vector>` on
every implementation this project has ever been built with, so enforcing them
would be a 226-file mechanical change buying portability nobody has been able
to demonstrate a need for. If a macOS build ever does fail on one of them, add
the rule to the checker rather than fixing the single file — the checker is
written to take it.

Adding a new source or test file? The checker covers `<algorithm>`; for
anything else, check its `std::` symbols against its includes before pushing.
A one-line grep over the file is cheaper than a round trip through somebody
else's machine.

## Windows

**Verified working:** Qt 6.11.1 + MinGW 13.1 + Ninja, both bundled by the Qt
online installer.

The render deps (libsndfile/libvorbis) are not part of Qt's MinGW kit; they come
from **vcpkg** built for the MinGW-ABI triplet (`x64-mingw-dynamic`).

**Easiest path — use the script** (from Git Bash, repo root). It puts the MinGW
toolchain on PATH, wires up vcpkg, and — if the render deps are missing — runs
`vcpkg install` for you (bootstrapping `vcpkg.exe` first if needed):

```bash
./ci/build.sh --clean /c/Qt/6.11.1/mingw_64
```

The auto-install only triggers when the libs are absent (a one-time cost on a
fresh machine; it can take several minutes as vcpkg builds them with Qt's g++).
It requires a **vcpkg clone** to already exist — the script looks in
`$VCPKG_ROOT` (either spelling, `C:\vcpkg` or `/c/vcpkg`), a `vcpkg` beside the
qbx checkout, `~/vcpkg`, `/c/vcpkg`, `/c/Users/*/vcpkg`, and on `PATH`.
`ci/install-all.sh` and `ci/clean-all.sh` set `VCPKG_ROOT` to `../vcpkg` (beside
the repos) unless you have set it. If you
don't have one yet:

```bash
git clone https://github.com/microsoft/vcpkg "$HOME/vcpkg"
```

To install the deps manually instead (equivalent to what the script runs):

```powershell
# Run with Qt's MinGW bin on PATH so gcc is available to vcpkg.
.\vcpkg install --triplet x64-mingw-dynamic --host-triplet x64-mingw-dynamic libsndfile libvorbis
```

> `--host-triplet x64-mingw-dynamic` is required on a machine without Visual
> Studio: otherwise vcpkg builds its host/build-time tools for the default
> `x64-windows` (MSVC) triplet and fails with "Unable to find a valid Visual
> Studio instance".
>
> Use `x64-mingw-dynamic`, **not** `x64-windows` — the latter is MSVC-ABI and
> won't link against a MinGW build. The Windows build uses the **CMake config
> packages** vcpkg ships (`find_package(SndFile/Ogg/Vorbis CONFIG)`), so it needs
> **no pkg-config / pkgconf** — only macOS/Linux use pkg-config (their system
> libraries ship the `.pc` files for it).

**Manual equivalent** (PowerShell, from `smaragd/`):

```powershell
$env:PATH = "C:\Qt\Tools\mingw1310_64\bin;C:\Qt\Tools\Ninja;" + $env:PATH
cd smaragd
cmake -B build -G Ninja `
  -DCMAKE_PREFIX_PATH="C:/Qt/6.11.1/mingw_64" `
  -DCMAKE_TOOLCHAIN_FILE="C:/Users/<you>/vcpkg/scripts/buildsystems/vcpkg.cmake" `
  -DVCPKG_TARGET_TRIPLET=x64-mingw-dynamic
cmake --build build
```

The resulting `build\bin\smaragd.exe` is **self-contained and runnable in
place** — `AUTO_DEPLOY_QT` (ON by default) runs `windeployqt` as a post-build
step, copying the Qt runtime, the `platforms\qwindows.dll` plugin, and the
MinGW compiler runtime (`libstdc++-6`, `libgcc_s_seh-1`, `libwinpthread-1`) next
to the exe; vcpkg deploys the audio DLLs alongside. No PATH setup is needed to
launch it. (If you build with `AUTO_DEPLOY_QT=OFF` for faster iteration, you
must instead put Qt's `bin` and the MinGW `bin` on PATH to run.)

Alternative generators (untested but should work once `CMAKE_PREFIX_PATH`
points at a matching Qt build):

```powershell
# MSVC
cmake -B build -G "Visual Studio 17 2022" -DCMAKE_PREFIX_PATH="C:/Qt/6.11.1/msvc2022_64"
cmake --build build --config Release

# Qt5 MSVC
cmake -B build -G "Visual Studio 17 2022" -DCMAKE_PREFIX_PATH="C:/Qt/5.15.2/msvc2019_64"
```

> **Status:** Builds and runs with the Qt 6.11.1 MinGW kit (Ninja). The Phase 2
> audio abstraction has landed, so the POSIX-only includes that previously broke
> the MinGW build are gone. See `plan/STATE.md`.

## Testing Audio Render

After building successfully, test the render feature:

1. **Launch:** `./build/bin/smaragd` (or `..\build\bin\smaragd.exe` on Windows)

2. **Create/open a project** — File → New (or open an existing project)

3. **Test WAV export:**
   - File → Render...
   - Select "WAV" format
   - Entire project / Time selection as available
   - Choose output file (e.g., `/tmp/test.wav`)
   - Click Render; watch progress dialog
   - Verify output file exists and plays in external player

4. **Test OGG Vorbis export:**
   - File → Render...
   - Select "OGG Vorbis" format
   - Adjust quality slider (0-10)
   - Render and verify playback

5. **Test MP3 export:**
   - *Rewritten 2026-10-10 (QBX-145).* This step used to say MP3 was enabled
     only when `libmp3lame.dll/.dylib/.so` sat in the app directory. That was
     never true in practice: the dlopen'd writer's `open()` always failed, so
     MP3 export did not work with or without the library. MP3 is now written
     by libsndfile (its `mpeg` feature, the same one MP3 import uses); there
     is no user-provided binary. On Windows the build already deploys
     `libmp3lame-0.dll` beside the executable with the rest of vcpkg's `bin/`.
   - File → Render shows MP3 enabled for a 1- or 2-channel project at an MPEG
     rate (8000–48000 Hz, the nine MPEG rates). For a wider project, a 96 kHz
     project, or a libsndfile without MPEG, it is disabled and the tooltip
     says which.
   - The MP3 bitrate list offers 128, 160, 192, 224, 256 and 320 kbps only,
     and opens on 192 (QBX-154).
   - Render at two bitrates (e.g. 128 and 320 kbps) and check the files play,
     have the arrangement's length, and differ in size about 2.5×.

6. **Stress tests:**
   - Cancel mid-render → verify file cleanup and UI recovery
   - Render long project → verify progress updates smoothly
   - Switch projects during render → should not crash
   - Play synth during render → playback should be blocked (one player at a time)

Expected: Output files are valid, audio is audible, UI remains responsive.

## Testing Audio Recording

The recording feature allows you to capture audio from external input devices (microphone,
line-in, etc.) and place them as clips on armed tracks. To test:

1. **Launch:** `./build/bin/smaragd`

2. **Create/open a project** — File → New (or open an existing project)

3. **Arm a track for recording:**
   - Right-click a track or use the mixer panel
   - Click the ARM button (red "R") to arm the track
   - You can arm multiple tracks; recordings are placed on all armed tracks simultaneously

4. **Select input device:**
   - Edit → Options → Audio tab
   - Choose your input device from the dropdown (e.g., built-in microphone, line-in)
   - Click OK

5. **Start recording:**
   - Press Ctrl+R or use the red Record button in the transport toolbar
   - Speak into the microphone / feed audio into the input device
   - Watch the real-time duration display in the progress dialog

6. **Stop recording:**
   - Click "Stop Recording" in the progress dialog, or press Ctrl+R again
   - The dialog shows completion status
   - A WAV file is written to the project directory with timestamp: `YYYYMMDD_HHMMSS_mmm_input0.wav`
   - The recorded clip appears on all armed tracks at the current playhead position

7. **Stress tests:**
   - Arm/disarm different tracks and re-record; verify clips appear on the right tracks
   - Try different input devices; verify device switching works mid-session
   - Record with playback muted vs. unmuted; verify one operation at a time (mutual exclusion)
   - Record then immediately render; verify both features work in sequence

Expected: Recording completes successfully, clips appear on armed tracks, audio is audible.

### Known Limitations

- **Input enumeration:** Input device list updates on startup only; device plug/unplug during session are not detected
- **Hardware monitoring:** Currently records external input only (no playback + input blend)
- **Sample rate:** Recording uses the project's sample rate; no per-input resampling yet
- **Multi-input:** Single-input only; simultaneous multi-device recording not yet supported
- **Latency control:** No user-facing buffer size control for input device

## Build options

| Option              | Default                | Description                                       |
|---------------------|------------------------|---------------------------------------------------|
| `ENABLE_ALSA`       | ON on Linux            | Build the ALSA audio backend.                     |
| `ENABLE_PIPEWIRE`   | OFF                    | Build the PipeWire backend (Linux, planned).      |
| `ENABLE_PULSEAUDIO` | OFF                    | Build the PulseAudio backend (Linux, planned).    |
| `ENABLE_JACK`       | OFF                    | Build the JACK backend (planned).                 |
| `ENABLE_WASAPI`     | ON on Windows          | Build the WASAPI backend (planned).               |
| `ENABLE_COREAUDIO`  | ON on macOS            | Build the modern CoreAudio backend (planned).     |
