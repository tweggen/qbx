cmake_minimum_required(VERSION 3.16)
project(smaragd VERSION 1.0.0 LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    # Optimized-with-asserts is the DEFAULT (proposal 27 M4). The project shipped
    # at -O0 for its whole life, which made the DSP paths (vocoder, resampler,
    # Rubber Band driving loops) 10-20x slower than the same code at -O2 — the
    # reported "minutes to warp a minute of audio". RelWithDebInfo here is
    # customized below: -O2 -g WITHOUT -DNDEBUG, because the engine's safety
    # nets (twRtThreadGuard, teardown asserts) must stay armed in every build
    # developers and tests actually run. Explicit -DCMAKE_BUILD_TYPE=Debug
    # still gives the classic -O0 debugging build.
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()
if(NOT MSVC)
    # Keep asserts in optimized builds (strip NDEBUG from the standard flags).
    string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
    string(REPLACE "-DNDEBUG" "" CMAKE_C_FLAGS_RELWITHDEBINFO "${CMAKE_C_FLAGS_RELWITHDEBINFO}")
endif()

# Ensure Debug builds include full source line information for LLDB/GDB
if(NOT MSVC)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR NOT CMAKE_BUILD_TYPE)
        # -g = full debug info, -O0 = no optimization (preserves line numbers)
        # Set CMAKE_CXX_FLAGS directly (not _DEBUG variant) for single-config generators
        string(APPEND CMAKE_CXX_FLAGS " -g -O0 -fno-omit-frame-pointer")
        string(APPEND CMAKE_C_FLAGS " -g -O0 -fno-omit-frame-pointer")

        # macOS: Keep debug symbols in executable (don't strip)
        if(APPLE)
            string(APPEND CMAKE_EXE_LINKER_FLAGS " -Wl,-dead_strip_dylibs")
        endif()

        message(STATUS "Debug build: full source line info enabled (-g -O0 -fno-omit-frame-pointer)")
        message(STATUS "To debug with line numbers, use:")
        message(STATUS "  lldb -s .lldbinit ./smaragd/build/bin/smaragd.app/Contents/MacOS/smaragd")
    endif()
endif()

include_directories(${CMAKE_BINARY_DIR}/generated)   # smaragd_version.h (M5)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Network and Concurrent arrive with proposal 38 (the media browser). Network
# is the first HTTP client in this tree and is not used until gate 4 -- it is
# named here so that gate does not have to touch the root file. Concurrent is a
# SEPARATE Qt component and was absent from the tree entirely; forgetting it is
# a link error at the END of a gate rather than at its start.
# Plan 50 M5: SMARAGD_VERSION + the suite stamp, generated into
# ${CMAKE_BINARY_DIR}/generated/smaragd_version.h. Included before the
# targets so they can all see the header.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/SmaragdVersion.cmake)

find_package(QT NAMES Qt6 Qt5 COMPONENTS Core Widgets Xml Network Concurrent REQUIRED)
find_package(Qt${QT_VERSION_MAJOR} COMPONENTS Core Widgets Xml Network Concurrent REQUIRED)
message(STATUS "smaragd: using Qt ${QT_VERSION_MAJOR} (${Qt${QT_VERSION_MAJOR}_VERSION})")

set(SMARAGD_MACOS   OFF)
set(SMARAGD_WINDOWS OFF)
set(SMARAGD_LINUX   OFF)
if(APPLE)
    message(STATUS "smaragd: target platform = macOS")
    set(SMARAGD_MACOS ON)
elseif(WIN32)
    message(STATUS "smaragd: target platform = Windows")
    set(SMARAGD_WINDOWS ON)
elseif(UNIX)
    message(STATUS "smaragd: target platform = Linux")
    set(SMARAGD_LINUX ON)
else()
    message(WARNING "smaragd: unrecognised target platform")
endif()

option(ENABLE_ALSA       "Enable ALSA audio backend (Linux)"          ${SMARAGD_LINUX})
option(ENABLE_PIPEWIRE   "Enable PipeWire audio backend (Linux)"      OFF)
option(ENABLE_PULSEAUDIO "Enable PulseAudio audio backend (Linux)"    OFF)
option(ENABLE_JACK       "Enable JACK audio backend (cross-platform)" OFF)
option(ENABLE_WASAPI     "Enable WASAPI audio backend (Windows)"      ${SMARAGD_WINDOWS})
option(ENABLE_COREAUDIO  "Enable CoreAudio audio backend (macOS)"     ${SMARAGD_MACOS})
# ASIO additionally needs the Steinberg ASIO SDK dropped into
# smaragd/third_party/asiosdk (license forbids redistributing it as a
# submodule); without the SDK the option is inert and configure warns once.
option(ENABLE_ASIO       "Enable ASIO audio backend (Windows)"        ${SMARAGD_WINDOWS})

if(MSVC)
    add_compile_options(/W3 /permissive-)
    add_compile_definitions(_USE_MATH_DEFINES NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall)

    # Address Sanitizer (detects memory errors: use-after-free, buffer overflows, etc.)
    # Enable with: -DENABLE_ASAN=ON
    option(ENABLE_ASAN "Enable Address Sanitizer for memory error detection" OFF)
    if(ENABLE_ASAN)
        message(STATUS "smaragd: Address Sanitizer ENABLED (will catch memory errors)")
        add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address)
    endif()
endif()

enable_testing()

# --- vcpkg's applocal step is redundant here, and breaks the build ----------
# The vcpkg toolchain file wraps add_executable() and appends a POST_BUILD call
# to scripts/buildsystems/msbuild/applocal.ps1, which walks the new binary's
# import table and copies the vcpkg DLLs it needs alongside it. To read that
# import table it needs dumpbin, llvm-objdump or objdump, and a Windows box
# with Qt's bundled MinGW need have none of them:
#
#     applocal.ps1:162  Neither dumpbin, llvm-objdump nor objdump could be
#                       found. Can not take care of dll dependencies.
#     ninja: build stopped: subcommand failed.
#
# It fires once per executable, so the failure lands on whichever of the ~30
# test binaries links first and reads as a test problem rather than a toolchain
# one.
#
# WE DO NOT NEED IT. main/CMakeLists.txt already copies the whole vcpkg bin/
# directory next to smaragd.exe itself ("so the binary stays self-contained --
# windeployqt handles only the Qt DLLs"), and CMAKE_RUNTIME_OUTPUT_DIRECTORY
# puts EVERY executable in that same bin/, so one copy serves the app and all
# the tests. applocal would be doing the same work per target, by a route that
# needs a tool we do not otherwise require.
#
# Set here rather than passed by _env.sh, so that a build driven by
# nassau-suite -- which calls cmake on this directory directly and never sources
# _env.sh -- is covered by the same decision.
if(SMARAGD_WINDOWS)
    set(VCPKG_APPLOCAL_DEPS OFF)
endif()

add_subdirectory(tw303a)
add_subdirectory(main)

# Register every headless qxa case with CTest, so `ctest` (from build/) runs
# the module unit tests AND the integration suite in one command. The cases
# run from tests/cases/ so their ../test_sawtooth.wav fixture paths resolve.
# CONFIGURE_DEPENDS: without it this glob is evaluated once and cached, so a
# newly added .qxa is silently NOT registered until someone re-runs cmake by
# hand — and `ctest` then reports all-green while never having run the new case.
file(GLOB _QXA_CASES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/*.qxa)
foreach(_case ${_QXA_CASES})
    get_filename_component(_name ${_case} NAME_WE)
    add_test(NAME qxa.${_name}
        COMMAND $<TARGET_FILE:smaragd>
                --test-case ${_case}
                --test-output-dir ${CMAKE_BINARY_DIR}/test-output/${_name}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
    )
    # Two properties that together make the suite safe to run with `ctest -j`:
    #
    # SMARAGD_RENDER_TIMEOUT_MS -- SRenderAction's watchdog is a WALL-CLOCK budget
    #   for one render, defaulting to 30 s. It is meant to catch a hung render,
    #   but on a busy machine it fires on a perfectly healthy one, and `-j` makes
    #   the machine busy by construction. Measured under `-j8`: a render advancing
    #   steadily (a page every ~1.6 s rather than ~0.03 s) was killed at 96 % done,
    #   about a second short. <render> appears 147 times across these cases, so
    #   that one constant is what caps the usable -j. Raise it here and let the
    #   TIMEOUT below be the hang guard instead.
    # TIMEOUT -- and it has to BE a guard, or raising the budget would trade a
    #   fast false failure for a slow real one. CTest's default is 1500 s; 600 s
    #   bounds every case (the slowest observed is ~130 s, and that was under an
    #   8-way run plus three other suites on the box). legacy_project_recovery
    #   overrides it below with something tighter still.
    set_tests_properties(qxa.${_name} PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000"
        TIMEOUT 600
    )
    # THE REAL-TIME TIER (QBX-510). A case whose result depends on wall-clock
    # scheduling -- it runs the transport or the live pump on the headless
    # device and asserts what came out -- says so on a line of its own:
    #     <!-- ctest-label: realtime -->
    # and gets the CTest label `realtime`. `ci/gates.sh --fast` leaves those
    # out (they run continuously after merge, tools/rt_runner.sh); plain
    # gates.sh and CI run everything. tools/check_realtime_labels.py makes a
    # case that drives the clock carry either this line or a
    # `not-realtime: <reason>` one, so the split cannot decay. The regex here
    # and the checker's are the same pattern; change both together.
    file(STRINGS ${_case} _rt_marker REGEX "^<!-- ctest-label: realtime( |:)")
    if(_rt_marker)
        set_property(TEST qxa.${_name} PROPERTY LABELS realtime)
        list(APPEND _QXA_REALTIME qxa.${_name})
    endif()
endforeach()

# --- the POISONED-HEAP variants (QBX-288, QBX-300) -------------------------
#
# A member the code reads before it writes passes every ordinary run, because a
# fresh glibc heap is zero, and fails the moment the chunk is reused or the
# allocator fills it: ENABLE_ASAN (which fills new blocks with 0xbe) turned
# these four cases red with no sanitizer report, because STimeGridSpec's two
# members were read by SMVActualView's constructor before SStdMixerView's had
# set them. glibc's malloc.perturb=65 fills every new block with ~65 = 0xbe,
# the same byte, in the NORMAL build; tcache_count=0 is needed with it, since
# glibc's tcache fast path returns a block without perturbing it. Linux only:
# the tunable is glibc's, and macOS's MallocPreScribble byte (0xaa) happens to
# make this particular read round to an empty range, so it would gate nothing.
# Under ENABLE_ASAN the tunable is inert (ASan owns malloc) and ASan's own fill
# poisons instead. Cases are listed by hand: each is one whose assertion sees
# what an uninitialised read paints or reports, or a read of FREED memory
# turns into a crash (the perturb fills freed blocks too):
#   live_skip_reasons  QBX-300: open-project deleted the old project under the
#                      window's master view; that view's heads stayed wired to
#                      SLiveMonitor::skipsChanged and read the freed STrack.
#   mixerview_outliving_connections  QBX-301: the same window kept the old
#                      master VIEW wired to SApplication's locator signals; a
#                      locator tick read the freed mixer through rootName().
#   insert_sample_key  QBX-324: Ctrl+Return before any lane press read
#                      SMVActualView's uninitialised last-click track and
#                      dereferenced it (0xbebebebebebebebe under the perturb).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(_name transport_readout transport_readout_width_is_stable
                  folder_sum_preview take_comp_backdrop
                  live_skip_reasons mixerview_outliving_connections
                  insert_sample_key)
        if(TEST qxa.${_name})
            add_test(NAME qxa.poisoned_heap.${_name}
                COMMAND $<TARGET_FILE:smaragd>
                        --test-case ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/${_name}.qxa
                        --test-output-dir ${CMAKE_BINARY_DIR}/test-output/poisoned_heap.${_name}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            )
            set_tests_properties(qxa.poisoned_heap.${_name} PROPERTIES
                ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;GLIBC_TUNABLES=glibc.malloc.perturb=65:glibc.malloc.tcache_count=0"
                TIMEOUT 600
            )
            # The variant runs the SAME script, so any path the script spells
            # itself (live_skip_reasons saves and reopens
            # build/test-output/live_skip_reasons/armed.qxp) is shared with the
            # plain case: under ctest -j the two must not overlap.
            set_tests_properties(qxa.${_name} qxa.poisoned_heap.${_name} PROPERTIES
                RESOURCE_LOCK qxa_script_${_name}
            )
        endif()
    endforeach()
endif()

# --- the cross-process determinism gate (proposal 37 P3c, AC1 + AC2c) --------
#
# The render-vs-render byte gate is a FRESH-PROCESS property (design F4), and a
# .qxa case is one process with a private output directory, so no case can make
# that compare on its own. This test drives two of them through one shared
# output directory; the second case names the first's render as its reference
# with the ordinary assert-file-identical verb, and the driver cmp's the files
# again itself. Pass 2 lives in tests/cases/xproc/ so the CONFIGURE_DEPENDS glob
# above cannot register it as a standalone case (it would fail looking for a
# reference no one had rendered).
add_test(NAME qxa.instrument_render_determinism_xproc
    COMMAND ${CMAKE_COMMAND}
            -DRUNNER=$<TARGET_FILE:smaragd>
            -DCASE1=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/instrument_render_determinism.qxa
            -DCASE2=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/xproc/instrument_render_determinism_xproc.qxa
            -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/instrument_render_determinism_xproc
            -DWORKDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_xproc_determinism.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
)
set_tests_properties(qxa.instrument_render_determinism_xproc PROPERTIES
    ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000"
    TIMEOUT 900
)

# --- the user vault across STARTS (plan 59 V0, QBX-356) ----------------------
#
# The vault's claims are about process starts -- a second start keeps
# `.vault/id` byte for byte and writes nothing, a folder the INI names is
# opened and never recreated when missing, SMARAGD_VAULT_DIR beats the INI and
# `off` beats both -- so, like the determinism gate above, it is a driver over
# several cases in one output directory. The driver points SMARAGD_CONFIG_DIR
# into that directory itself (so the passes share one INI, as one machine's
# starts do, and every run begins from an empty one), and sets or unsets
# SMARAGD_VAULT_DIR per pass. The passes live in tests/cases/vault_xproc/,
# outside the glob, for the reason pass 2 above does.
add_test(NAME qxa.vault_xproc
    COMMAND ${CMAKE_COMMAND}
            -DRUNNER=$<TARGET_FILE:smaragd>
            -DCASEDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/vault_xproc
            -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/vault_xproc
            -DWORKDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_vault_xproc.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
)
set_tests_properties(qxa.vault_xproc PROPERTIES
    ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000"
    TIMEOUT 600
)

# --- the vault INDEX across starts (plan 59 V1, QBX-357) ---------------------
#
# What one process cannot show: a second start rehashes only what changed
# (the index on disk is the cache), a deleted index is rebuilt, the index file
# holds the hashes CMake's own file(SHA256) computes, and a scan without
# tagging leaves nothing in the vault but `.vault/`. The driver owns the vault
# (SMARAGD_VAULT_DIR), the index (SMARAGD_VAULT_INDEX_DIR) and the INI, all
# inside its output directory.
add_test(NAME qxa.vault_index_xproc
    COMMAND ${CMAKE_COMMAND}
            -DRUNNER=$<TARGET_FILE:smaragd>
            -DCASEDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/vault_index_xproc
            -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/vault_index_xproc
            -DWORKDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_vault_index_xproc.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
)
set_tests_properties(qxa.vault_index_xproc PROPERTIES
    ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000"
    TIMEOUT 600
)

# --- roaming preferences across STARTS and DEVICES (plan 59 V6, QBX-358) ----
#
# First use copies the INI into the vault ONCE, a second start does not
# overwrite the vault with the INI, a second machine binding the vault copies
# only into groups with no file, a conflict copy is never read, a restore never
# writes: claims about separate processes and about files another device or a
# sync tool left, so a driver over the passes in tests/cases/vault_prefs_xproc/
# (outside the glob), as qxa.vault_xproc above. The driver gives each pass its
# machine's SMARAGD_CONFIG_DIR inside the output directory itself.
add_test(NAME qxa.vault_prefs_xproc
    COMMAND ${CMAKE_COMMAND}
            -DRUNNER=$<TARGET_FILE:smaragd>
            -DCASEDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/vault_prefs_xproc
            -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/vault_prefs_xproc
            -DWORKDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_vault_prefs_xproc.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
)
set_tests_properties(qxa.vault_prefs_xproc PROPERTIES
    ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000"
    TIMEOUT 600
)

# --- an export bundle opens with the vault OFF (plan 59 V3, QBX-360, AC3) ----
#
# "An export bundle opens and renders identically with the vault disabled":
# SMARAGD_VAULT_DIR=off is read at startup, so pass 1 (vault on) renders and
# exports and pass 2 (vault off) opens the bundle and compares its render
# with pass 1's. The passes live in tests/cases/vault_bundle_xproc/, outside
# the glob, as qxa.vault_xproc's do.
add_test(NAME qxa.vault_bundle_xproc
    COMMAND ${CMAKE_COMMAND}
            -DRUNNER=$<TARGET_FILE:smaragd>
            -DCASEDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/vault_bundle_xproc
            -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/vault_bundle_xproc
            -DWORKDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_vault_bundle_xproc.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
)
set_tests_properties(qxa.vault_bundle_xproc PROPERTIES
    ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000"
    TIMEOUT 600
)

# --- what SApplication's CONSTRUCTOR logs is not lost (QBX-405) -------------
#
# main() can apply the user's log options only once SApplication exists, and it
# used to size the ring with a setCapacity() that CLEARED it: no line the
# constructor logged ever reached the console or the file. The driver runs
# tests/cases/early_log/startup.qxa with --log-console and reads stderr for
# SVault::init()'s line, once at info and never at warn, then (Linux) starts
# the app as a GUI run would and reads smaragd.log for it
# (tests/run_early_log.cmake). The case sits outside the glob, as the
# vault_xproc passes do, because alone it has no SMARAGD_VAULT_DIR=off.
add_test(NAME qxa.early_log
    COMMAND ${CMAKE_COMMAND}
            -DRUNNER=$<TARGET_FILE:smaragd>
            -DCASE=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/early_log/startup.qxa
            -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/early_log
            -DWORKDIR=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            -DCONSOLE_DEFAULT=${SMARAGD_LOG_CONSOLE_DEFAULT}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_early_log.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
)
set_tests_properties(qxa.early_log PROPERTIES TIMEOUT 300)

# --- the INSTALLED app scans out of process (QBX-404) ------------------------
#
# Convention ship-plugin-probe-on-every-platform. Every case above runs the
# build tree's binary, which always had the probe beside it; this one runs
# ci/install.sh into a scratch HOME and then the INSTALLED app, and reads its
# console log for the installed probe's path and an out-of-process scan verdict
# (tests/run_install_probe.cmake). Linux only: HOME decides the destination
# there, and that is where CI runs. Registered only for the build tree
# ci/install.sh reads (smaragd/build), or it would install some other build's
# binary and gate nothing about this one.
get_filename_component(_install_bin "${CMAKE_CURRENT_SOURCE_DIR}/build" REALPATH)
get_filename_component(_this_bin "${CMAKE_BINARY_DIR}" REALPATH)
if(UNIX AND NOT APPLE AND TARGET smaragd_pluginprobe
   AND _install_bin STREQUAL _this_bin)
    add_test(NAME install.ships_plugin_probe
        COMMAND ${CMAKE_COMMAND}
                -DREPO=${CMAKE_CURRENT_SOURCE_DIR}/..
                -DBINDIR=${CMAKE_RUNTIME_OUTPUT_DIRECTORY}
                -DCASE=${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/install_probe/wait_startup_scan.qxa
                -DOUTDIR=${CMAKE_BINARY_DIR}/test-output/install_ships_plugin_probe
                -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_install_probe.cmake
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
    )
    set_tests_properties(install.ships_plugin_probe PROPERTIES TIMEOUT 300)
endif()

# mc_legacy_pull_wide is proposal 36 AC B4.6: the LEGACY PULL path, exercised
# wide. SMARAGD_REVAL_WORKERS=0 disables the revalidator entirely, so there is no
# scheduler, no plan and no bound input pages -- every page is materialised by
# the recursive freeze through twStreamingLatch::copyData. That is the path
# assert-meter drives and the one no other AC in the proposal covers, and it is
# the configuration in which B4's extraction of copyData's page acquisition into
# a shared acquirePage() could be wrong with nothing else noticing. It has to be
# set HERE rather than in the .qxa, because the runner reads it before any script
# is parsed. The render timeout is re-stated because set_tests_properties REPLACES
# the ENVIRONMENT property rather than appending to it.
if(TEST qxa.mc_legacy_pull_wide)
    set_tests_properties(qxa.mc_legacy_pull_wide PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_REVAL_WORKERS=0"
    )
endif()

# vault_ref_off is plan 59 V2's AC5 (QBX-359): a project holding vault
# references, opened with the vault SWITCHED OFF. `off` is read by SVault at
# startup, so it is set here rather than in the .qxa. The render timeout is
# re-stated because set_tests_properties REPLACES the ENVIRONMENT property.
if(TEST qxa.vault_ref_off)
    set_tests_properties(qxa.vault_ref_off PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_VAULT_DIR=off"
    )
endif()

# legacy_project_recovery guards a loader bug whose symptom is a HANG, not a
# failure (an element that can never resolve made createObjects() rescan
# forever). Without a timeout a regression would keep ctest running until
# someone noticed, so bound it: the case itself takes a couple of seconds.
if(TEST qxa.legacy_project_recovery)
    set_tests_properties(qxa.legacy_project_recovery PROPERTIES TIMEOUT 300)
endif()

# The AudioUnit qxa cases (proposal 08 M8) host real macOS system AudioUnits, so
# they are meaningful only on macOS; disable them elsewhere rather than let them
# fail. On macOS the stock AUs they use (AULowpass) ship with the OS, so absence
# is not a concern — only OS-version DSP variance, which their loose RMS bands
# absorb.
if(NOT APPLE)
    foreach(_case ${_QXA_CASES})
        get_filename_component(_name ${_case} NAME_WE)
        if(_name MATCHES "^au_")
            set_tests_properties(qxa.${_name} PROPERTIES DISABLED YES)
        endif()
    endforeach()
endif()

# --- Running the suite in parallel (`ctest -jN`) ------------------------------
#
# The suite is safe to run concurrently. That is a property of the tests, not an
# accident, and it rests on four things that were audited rather than assumed:
#
#  * Per-case artifacts. Every case gets its own --test-output-dir
#    (${CMAKE_BINARY_DIR}/test-output/<case>), and renders, screenshots, capture
#    dumps and sidecar-root all resolve THROUGH it (SApplication::testOutputDir).
#    Nothing a case writes lands in the shared WORKING_DIRECTORY.
#  * Project save targets. The handful of cases that save a .qxp write to
#    ../../build/<name>.qxp, i.e. the build root. Those names are unique per case
#    (au_missing_resave, au_slot_resave, clip_properties_actions,
#    exact_stretch_roundtrip, plugin_missing_resave, plugin_remove_restores_param,
#    plugin_slot_resave, takes_roundtrip, warp_anchors_roundtrip) and each is
#    written and read back by ITS OWN case only. Everything under tests/ that a
#    case loads is a committed, read-only fixture.
#  * The derived-data sidecar store. One shared per-user directory, and cases
#    using the same fixture derive the same key, so concurrent stores of one key
#    are routine. They are safe because each writer stages its own temp file --
#    see tw303a/sidecar/CONTRACT.md inv. 2, which is exactly the invariant that
#    had to be repaired to make `-j` sound.
#  * The per-user config (smaragd.ini, plugincache.v<n>.json). Since QBX-194
#    smaragd.ini is NOT shared at all: every case gets its own config dir (see
#    "EVERY CASE HAS ITS OWN SETTINGS" at the end of the test section). This
#    bullet used to argue that sharing was safe because a concurrent write is
#    at worst a lost update -- true of the FILE, and beside the point for a
#    case asserting what the file CONTAINS, which another case could change
#    under it. Only the plugin cache is still shared, among the cases and
#    never with the developer; it is written through QSaveFile, so a
#    concurrent write is a lost update at worst, never a torn file. Headless
#    --test-case runs take no file log sink at all (see main.cpp), so the
#    rotating smaragd.log is not shared either.
#
# RUN_SERIAL is for the opposite kind of test: ones whose assertion is about
# WALL-CLOCK LATENCY, so a loaded machine changes the answer. They are not
# isolation failures -- they measure the box, and under `-j` the rest of the
# suite IS the load. RUN_SERIAL gives them the machine to themselves; it does not
# make them immune to load from outside this ctest invocation.
#
# qxa.log_dock_scale -- log-stress asserts NO SINGLE event-loop pump exceeds
#     maxStallMs=50 while the log dock drains 300k records. A stall cap is a
#     latency bound on the GUI thread, so background load moves it directly.
#
# The other one, twlog_test, is marked in tw303a/CMakeLists.txt instead:
# set_tests_properties() only reaches tests added in the SAME directory scope, so
# marking it from here silently does nothing (`if(TEST twlog_test)` is false
# here) -- which is exactly how it was missed the first time.
if(TEST qxa.log_dock_scale)
    set_tests_properties(qxa.log_dock_scale PROPERTIES RUN_SERIAL TRUE)
endif()

# --- cases that OWN a per-user key: parallel since QBX-343 --------------------
#
# Each case below writes a per-user SSettings key -- through set-option, the
# Options dialog, or a real panel persisting its own state -- and puts it back.
# They used to be RUN_SERIAL "for the shared INI and nothing else": every
# process wrote the developer's one smaragd.ini, so a case reading a key could
# see another case's value. Since QBX-194 each case has its OWN config dir
# (see "EVERY CASE HAS ITS OWN SETTINGS" at the end of the test section), a key
# one case writes is invisible to every other, and that reason is gone. None of
# them asserts a wall clock or plays in real time, so QBX-343 took them off
# RUN_SERIAL after measuring each one (50 full-suite `ctest -j4` loops, plus a
# run under 3x-per-core oversubscription; numbers in the PR).
#
#   record_mode_ini_seed          midi/recordMode
#   auto_fade_seed                audio/autoFadeMs (through Options -> Recording)
#   plugin_browser_format_filter  plugins/browserFormat (restored INSIDE
#                                 assert-plugin-browser, on every path out of
#                                 apply(), so even a FAILING run leaves it as
#                                 found -- it is a real developer preference)
#   media_browser_browse, media_browser_search, media_browser_drag_local,
#   media_browser_drag_belowlast, arrangement_arranger_gestures (QBX-243)
#                                 the four keys SMediaBrowserPanel persists:
#                                 media/lastSourceId, media/lastPath/<sourceId>,
#                                 media/categoryMask, media/searchRecursive.
#                                 Persistence is NOT suppressed under
#                                 --test-case (design AC 9): the gate tests the
#                                 shipping panel. Every verb waits for the panel
#                                 to go idle; waitMs is a timeout, not a bound.
#   mixer_sections                mixer/sections
#   solo_scope_project_wide, track_detail_meter_solo_scope (QBX-233),
#   solo_indicator_status_bar (QBX-257), arrangement_folder_solo_scoped (QBX-245)
#                                 mixer/soloScope. Four cases write it because
#                                 the semantics need both scopes; each restores
#                                 `global`. Nothing in them plays; the two
#                                 that render, render offline.
#   sampler_q7_default_view       sampler/defaultView (QBX-281: beside the
#                                 other sampler_q7_* cases on ONE shared INI
#                                 they read "view: want key, got map")
#   midi_options_page             midi/outOffsetMs (the MIDI-out pump reads it at
#                                 transport start; it only builds the page)
#   options_last_page             ui/optionsLastPage
#   media_options_no_store, media_webdav_browse, media_webdav_drop
#                                 media/nextcloud/<account>/* and the panel's
#                                 four keys; their blocks below keep only their
#                                 ENVIRONMENT (secret backend, media cache).
#
# The restores stay in every case: run by hand outside CTest, without
# SMARAGD_CONFIG_DIR, a case still writes the developer's REAL smaragd.ini.
#
# NOT released, and why:
#   monitor_needs_arm (QBX-260, below) -- it arms a live lane and sleeps
#     wall-clock waits (wait-ms 400/900) across the 250 ms disarm tail.
#   media_drop_deferred (further down) -- asserts that nothing placed inside
#     the test source's 800 ms fetch delay, a wall-clock window.
#   media_options_page / media_secret_redaction -- Windows-only (DPAPI) and so
#     not measured by QBX-343; they stay serial until someone measures them.
#   Every case that ALSO plays, records or monitors in real time keeps
#     RUN_SERIAL for that reason, even where it owns a key as well.

# --- monitor_needs_arm: serial for the CLOCK, not for its key (QBX-260) ------
#
# `monitor_needs_arm` writes `mixer/monitorArming` and restores SOpt::def()
# (`armed-only`) at the end -- which since QBX-194 needs no serialisation. It
# stays RUN_SERIAL because it arms a track and then waits WALL-CLOCK time
# (wait-ms 400 for the live set to settle, 900 to get past the 250 ms disarm
# tail) before each meter read: a loaded machine moves those deadlines.
if(TEST qxa.monitor_needs_arm)
    set_tests_properties(qxa.monitor_needs_arm PROPERTIES RUN_SERIAL TRUE)
endif()

# --- the deferred `media:` drop (proposal 38 gate 3) --------------------------
#
# It writes media/lastSourceId and media/lastPath/testdelay and restores both,
# which since QBX-194 needs no serialisation. It stays RUN_SERIAL for a CLOCK
# (QBX-343): the test source copies after delayMs=800, and the case asserts
# that NEITHER deferred drop has placed anything yet, and removes a track
# "while the fetch is in flight" -- both claims about what happens inside
# 800 ms of wall-clock time, which a loaded machine can overrun.
#
# It also needs two environment variables that CANNOT live in the .qxa
# because they are read before any script runs:
#
#   SMARAGD_MEDIA_TEST_SOURCE=1 registers SDelayedLocalSource, the test-only
#     provider that is remote-SHAPED (NeedsFetch + a delayed copy). Without it
#     the deferred branch has nothing to be driven by; a user must never see
#     "Delayed local (test)" in the source combo, which is why it is a knob and
#     not a build flag.
#   SMARAGD_MEDIA_CACHE_DIR points the cache into THIS case's own output
#     directory. The cache is otherwise a shared per-user directory, and the
#     case asserts an exact FETCH COUNT on a cold key -- which a hit inherited
#     from a previous run, or from another process under `ctest -j4`, would
#     silently make wrong. The same reason SMARAGD_SIDECAR_DIR exists.
#
# ENVIRONMENT is REPLACED, not appended, so the render timeout is restated.
# QBX-374 AC2: a plan-38 drop copy undone is listed in Unused files. The
# `media:` drop is the branch that copies into <project>/media/, so the case
# needs the remote-shaped test source, and its own media cache (emptied by the
# case) for the reason media_webdav_drop gives. It asserts no wall-clock
# window (media-drop-wait's waitMs is a timeout), so it is not RUN_SERIAL.
if(TEST qxa.unused_files_drop_copy)
    set_tests_properties(qxa.unused_files_drop_copy PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_MEDIA_TEST_SOURCE=1;SMARAGD_MEDIA_CACHE_DIR=${CMAKE_BINARY_DIR}/test-output/unused_files_drop_copy/mediacache")
endif()

# QBX-375: `cleanup-takes files="1"` must bin nothing a registered asset or a
# sampler layer uses. With the defect the sweep MOVES files to the OS trash, so
# the case gets a trash of its own: on Linux QFile::moveToTrash writes below
# XDG_DATA_HOME, here this case's output folder (the same filesystem as the
# files, so a defective sweep really moves them rather than failing to). With
# the fix nothing moves anywhere. No clock is asserted, so it stays parallel.
if(TEST qxa.unused_recordings_file_asset)
    set_tests_properties(qxa.unused_recordings_file_asset PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;XDG_DATA_HOME=${CMAKE_BINARY_DIR}/test-output/unused_recordings_file_asset/xdg-data")
endif()

if(TEST qxa.media_drop_deferred)
    set_tests_properties(qxa.media_drop_deferred PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_MEDIA_TEST_SOURCE=1;SMARAGD_MEDIA_CACHE_DIR=${CMAKE_BINARY_DIR}/test-output/media_drop_deferred/mediacache")
endif()

# zip_drops (QBX-376) drags a ZIP row of the remote-shaped test source onto the
# arranger, to show a `media:` zip is refused before any fetch starts. It needs
# the source registered (SMARAGD_MEDIA_TEST_SOURCE=1) and its own media cache
# directory; it asserts nothing about a clock, so it stays parallel.
if(TEST qxa.zip_drops)
    set_tests_properties(qxa.zip_drops PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_MEDIA_TEST_SOURCE=1;SMARAGD_MEDIA_CACHE_DIR=${CMAKE_BINARY_DIR}/test-output/zip_drops/mediacache")
endif()

# --- MIDI out (proposal 37 P7b) ----------------------------------------------
#
# These four PLAY, in real time, and assert WHEN a MIDI message reached the wire
# against the audio capture backend's own block log. That makes them
# wall-clock-latency tests in exactly the sense the section above describes, so
# they get the machine to themselves within the run. Two of them additionally
# write a per-user setting (midi/chaseNoteOns, midi/outOffsetMs) that the pump
# reads at every transport start, so a concurrent playback case would inherit
# it -- another reason the set is serialized rather than merely paced.
#
# midi_out_render_silent and midi_out_backend_reject neither play nor mutate a
# setting, so they stay parallel. midi_options_page, which owns
# midi/outOffsetMs but never plays, was serial for the shared INI alone and is
# parallel since QBX-343 (see "cases that OWN a per-user key" above).
foreach(_serial midi_out_capture midi_out_chase_and_stop midi_out_loop_wrap
                midi_out_offset_and_folder)
    if(TEST qxa.${_serial})
        set_tests_properties(qxa.${_serial} PROPERTIES RUN_SERIAL TRUE)
    endif()
endforeach()

# --- Nextcloud accounts / Options -> Media (proposal 38 GATE 5b) -------------
#
# All three write real per-user keys under media/nextcloud/qxatest/* into the
# case's OWN smaragd.ini (QBX-194) and restore every key they touch, verified
# by reading the file directly (assert-settings-file), not through a QSettings
# cache. media_options_no_store is parallel since QBX-343, its serialisation
# having been for the shared INI alone. The two `dpapi` cases are still
# RUN_SERIAL: they only exist on Windows, and QBX-343 measured on Linux, so
# nobody has shown them safe in parallel yet.
#
# media_options_page and media_secret_redaction additionally need a backend
# that actually PERSISTS to disk (AC 8/9/17 are specifically about what lands
# on disk), so they override SMARAGD_SECRET_BACKEND to `dpapi` -- `memory` is
# the --test-case default (§B.8 rule 5, T15) and would round-trip fine
# in-process, but never touches the INI at all, so it cannot gate any of
# those three ACs.
#
# media_options_no_store instead FORCES `none` -- SMARAGD_SECRET_BACKEND is
# read ONCE per process by SMediaAccountManager's constructor, so seeing that
# backend's "Remember is disabled" behaviour (AC 10) needs its own CTest entry
# with its own environment, the same way the other two need `dpapi` rather
# than the default.
#
# Note ENVIRONMENT is REPLACED, not appended, so the render timeout is
# restated in both blocks below.
#
# Both cases FORCE the backend to `dpapi`, so on a build that never compiled
# DPAPI (i.e. SMARAGD_HAVE_DPAPI unset -- every non-Windows build, and it is
# PROPAGATED from the exact `if(SMARAGD_WINDOWS)` block in main/CMakeLists.txt
# that adds ssecretstore_win.cpp and defines TW_HAVE_DPAPI, never re-derived
# here as a second `if(WIN32)`) `resolveBackend("dpapi")` warns and silently
# substitutes the platform default, so the case exercises the WRONG backend
# and its on-disk-ciphertext assertions (AC 8/9/17) cannot pass BY
# CONSTRUCTION -- this is the au_* precedent above, extended: a capability
# gap, not a bug, so DISABLED rather than left to fail. `keychain`/`libsecret`
# are not gated the same way because nothing here asks for them: neither
# backend writes to the INI at all (§B.8), so no qxa case forces one the way
# these two force `dpapi`.
# THE WRAPPED-TAKE-COLUMN GATES need the shape proposal 42 M4's post-load
# migration REMOVES, so they pin `SMARAGD_TAKE_MIGRATE=off`.
#
# This is not a workaround: a wrapper the migration REFUSES to fold (one that
# loops, is stretched, is panned or carries automation -- see
# `stakes::normalizeColumns`) survives a load in the field, and M2/M3's
# both-shape handling is what serves it. The knob is how the suite reaches
# that code with the fixtures it already has; making the fixtures
# non-composable instead would change the audio every one of them asserts.
#
# Note ENVIRONMENT is REPLACED, not appended, so the render timeout is
# restated -- the same rule the DPAPI block below documents.
foreach(_wrapped
        take_seam_through_window
        take_lane_slip_wrapped
        take_column_verbs_both_shapes)
    if(TEST qxa.${_wrapped})
        set_tests_properties(qxa.${_wrapped} PROPERTIES
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_TAKE_MIGRATE=off")
    endif()
endforeach()

if(SMARAGD_HAVE_DPAPI)
    foreach(_media_dpapi media_options_page media_secret_redaction)
        if(TEST qxa.${_media_dpapi})
            set_tests_properties(qxa.${_media_dpapi} PROPERTIES
                RUN_SERIAL TRUE
                ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_SECRET_BACKEND=dpapi")
        endif()
    endforeach()
else()
    foreach(_media_dpapi media_options_page media_secret_redaction)
        if(TEST qxa.${_media_dpapi})
            set_tests_properties(qxa.${_media_dpapi} PROPERTIES DISABLED YES)
        endif()
    endforeach()
endif()
if(TEST qxa.media_options_no_store)
    set_tests_properties(qxa.media_options_no_store PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_SECRET_BACKEND=none")
endif()

# --- the end-to-end WebDAV cases (proposal 38 GATE 5c) -----------------------
#
# The first time the WebDAV connector is driven from inside the app: an account
# pointed at an in-process SWebDavStub, the REAL SMediaBrowserPanel browsing and
# searching it, and a drop out of it placing a clip whose RENDERED AUDIO is
# asserted (PROPFIND -> GET -> cache -> project copy -> add-sample). The stub
# binds 127.0.0.1:0 -- an OS-assigned port, never a fixed one -- which is what
# lets these run beside three other processes without a port collision; the
# `media-webdav-stub` verb writes the resulting URL straight into the account,
# because a .qxa cannot interpolate a run-time value into a later attribute.
#
# NOT RUN_SERIAL since QBX-343. They were serial for the SETTINGS reason alone
# (nothing here asserts a wall clock; every verb waits for the panel to go
# idle, and waitMs is a timeout): both write media/lastSourceId,
# media/lastPath/nextcloud:qxastub, media/categoryMask, media/searchRecursive
# and media/nextcloud/qxastub/* -- into the case's own smaragd.ini since
# QBX-194 -- and both restore all of it.
#
# SMARAGD_SECRET_BACKEND=memory is spelled out rather than inherited from the
# --test-case default (proposal 38 §B.8 rule 5, T15). The account only has to
# work for THIS process, and `memory` writes no INI key and no keychain item at
# all -- which is exactly why, unlike the gate-5b options cases, neither of
# these needs `dpapi`. Leaving it implicit is how a default change would
# silently start writing real ciphertext from a case that never asked for it.
#
# media_webdav_drop additionally needs SMARAGD_MEDIA_CACHE_DIR pointed into its
# OWN output directory: the media cache is otherwise a shared per-user
# directory (the same reason SMARAGD_SIDECAR_DIR exists), and the case's "a
# repeat drop of the same remote file does not re-fetch and does not make a
# second project copy" claim would otherwise be measuring a hit inherited from
# a previous run.
#
# ENVIRONMENT is REPLACED, not appended, so the render timeout is restated.
if(TEST qxa.media_webdav_browse)
    set_tests_properties(qxa.media_webdav_browse PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_SECRET_BACKEND=memory")
endif()
if(TEST qxa.media_webdav_drop)
    set_tests_properties(qxa.media_webdav_drop PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_SECRET_BACKEND=memory;SMARAGD_MEDIA_CACHE_DIR=${CMAKE_BINARY_DIR}/test-output/media_webdav_drop/mediacache")
endif()

# --- the live lane (proposal 21 L1b) -----------------------------------------
#
# All five PLAY (or monitor) in real time against a paced FILE INPUT and assert
# what the capture backend was handed, so they are wall-clock tests in exactly
# the sense the section above describes: RUN_SERIAL, and SMARAGD_CAPTURE_SPEED=1
# spelled out rather than left to the default (the pacing is what makes a frame
# count mean a wall-clock duration on both sides of the measurement).
#
# SMARAGD_AUDIO_INPUT_BACKEND has to be set HERE and not in the .qxa: the runner
# reads it at the first createAudioInput() call, long after the script is
# parsed, and there is no verb that could set it earlier. The paths are relative
# to the shared WORKING_DIRECTORY (tests/cases), like every other fixture path
# in a case. Both fixtures are committed and regenerable:
# test_autosaw.wav by tests/tools/gen_auto_fixture.py, test_position.wav by
# `gen_position_fixture --verify`.
#
# Note ENVIRONMENT is REPLACED, not appended, so the render timeout is restated.
foreach(_live monitor_through_chain monitor_folder_closure arm_during_playback
              render_while_armed feel_flow_bounce_while_monitoring
              master_lane_closure_monitoring monitor_master_flip_midplay
              render_while_master_closure
              # proposal 47 M4 / D9: a live lane does not feed a send. It needs
              # a real input backend for the same reason as the rest of this
              # list -- without one an armed track never becomes a live SOURCE
              # and the case would pass over a condition that never happened.
              send_live_lane_does_not_feed
              # proposal 55 Q1 (a) / T9: an armed source's returns go silent
              # for the arm, announced once. Same reason again: without a
              # real input the source never becomes live-owned.
              return_track_live_source
              # proposal 48 M3 / AC3.6 / D11b: a MONITORED track's strip meter
              # reads the pre-FX input rather than going dark. Same reason as
              # the rest of this list -- without a real input backend the track
              # never becomes live-owned and the case would assert nothing.
              mixer_meter_audibility
              # proposal 49 M2 / AC2.5-2.6: a panned master sends monitoring to
              # the lane Closure, and the pump pans a monitored track per
              # channel. Both need a real input to have a live source at all.
              master_pan_closure monitor_pan_live
              # proposal 21 D2: STOPPED, an armed lane's pump must not sum the
              # frozen inputs (a folder's unarmed children; under Closure every
              # unarmed top-level track). Needs a real input so the lane stays
              # live across the stop at all.
              live_stopped_folder_silent live_stopped_closure_silent
              # Closing a project while a lane is live must take the lane down
              # with it (the File -> Close SIGSEGV). Needs a real input so the
              # lane is actually running when the project dies.
              live_monitor_project_close
              # QBX-307: a solo flip rebuilds the live plan. Needs a real input
              # so the armed lane is live and a plan is published at all; it
              # also writes mixer/monitorArming and mixer/soloScope, which
              # RUN_SERIAL covers.
              solo_rebuilds_live_plan
              # QBX-311: the same for a MUTE flip, and the stale plan is
              # heard: the case reads the ring through dump-playback-capture.
              # Writes mixer/monitorArming, which RUN_SERIAL covers.
              mute_rebuilds_live_plan
              # QBX-382: a project saved with an AUDIO-input track armed loads
              # with the flag cleared and not live. Needs a real input so the
              # track is provably live BEFORE the save -- without one "not
              # live after the load" would hold whatever the load did.
              live_arm_loaded_audio
              # QBX-401: two tracks armed on one input each hear (and record)
              # the WHOLE input. A real input is the whole point: the defect
              # was two live sources popping one device ring.
              monitor_shared_input
              # Proposal 60 M8 (QBX-413): a real latency change republishes
              # the live plan. Needs a real input so a plan exists at all.
              latency_change_republishes_live_plan
              # QBX-426 (proposal 60 D10 in the live lane): automation and
              # the fader in a monitored latent chain follow the material.
              # Plays and arms while playing, two tracks on one input; the
              # SAWTOOTH input is continuous, so every step has material.
              live_automation_follows)
    if(TEST qxa.${_live})
        set_tests_properties(qxa.${_live} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_autosaw.wav")
    endif()
endforeach()

# Proposal 60 M10 (QBX-414): the live lane delays the backing by D. Wall-clock
# cases on the capture backend with the GAPSAW input, whose third segment is a
# clean onset in every 4 s loop (threshold 0.33 over one 480-frame saw period)
# on the monitored input and on the backing clip alike.
# QBX-428: live_metronome_d_change, the click across five changes of D in one
# play, joins them for the same reasons.
foreach(_m10 live_backing_delay live_lanes_aligned live_metronome_backing_delay
             live_backing_delay_pump live_metronome_d_change)
    if(TEST qxa.${_m10})
        set_tests_properties(qxa.${_m10} PROPERTIES
            RUN_SERIAL TRUE
            TIMEOUT 600
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_gapsaw.wav")
    endif()
endforeach()

# Proposal 60 M11 (QBX-415): the meters, the drawn playhead and MIDI out on
# the heard position (out + D) while a latent instrument chain is monitored.
# A wall-clock case: it plays, arms while playing and maps MIDI out through
# the capture backend's block log, so RUN_SERIAL with SMARAGD_CAPTURE_SPEED=1.
# No audio input backend: the armed track is a MIDI instrument track. It writes
# transport/constrainDelayCompensation and puts it back.
# QBX-424 (heard-playhead-hold-and-settle): the same chain, the cursor held at
# Play / a locate / a cycle wrap and the locator settled at Stop. Same reasons.
# QBX-427 (at-the-playhead-means-heard-position): the same chain, every edit
# at the playhead (a control's write tick, split, a Read lane's point, the
# write pass's end at Stop) at the heard position while playing. Same reasons.
# QBX-433 / QBX-432: the event editor's playhead line and its playback-lit
# keys on the heard position of the same kind of chain. Same reasons.
# QBX-430: a live folder instrument over a latent live child (the plan's lag
# at P - insertLin[0]), its children MIDI-armed instrument tracks; it plays,
# arms while playing and captures. Same reasons, and it writes and restores
# transport/constrainDelayCompensation.
# QBX-434: the piano roll's keyboard audition sounds a held instrument through
# the live lane, measured in wall-clock windows (stopped, playing, recording).
# Same reasons.
foreach(_heard heard_position_backing_delay heard_playhead_hold_settle
               playhead_edit_heard piano_roll_playhead piano_roll_lit_keys
               live_folder_instrument_lag piano_roll_audition
               piano_roll_audition_play piano_roll_audition_record)
    if(TEST qxa.${_heard})
        set_tests_properties(qxa.${_heard} PROPERTIES
            RUN_SERIAL TRUE
            TIMEOUT 600
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
    endif()
endforeach()

# The four master_closure_* cases (proposal 45 M3, AC3.3) and
# master_insert_while_monitoring (the same discriminator with the master built
# LATE, while a lane is already live) take the SAWTOOTH fixture
# on the input instead, and that is load-bearing rather than incidental: they measure
# the SUM of the ring and an unarmed track carrying test_autosaw.wav, and two
# copies of one signal have no closed-form sum -- their RMS depends on a
# relative phase nothing here controls. Uncorrelated sources make
# every band a closed form. Hence their own entry rather than four more names above.
foreach(_mc master_closure_linear_ring master_closure_heard_ring
            master_closure_heard_root master_closure_heard_root_raised
            master_insert_while_monitoring master_closure_attach_hold
            # QBX-320: the frozen lane's clock. Same fixture, same reason: the
            # monitored lag is measured against test_sawtooth.wav, and the
            # unarmed track carries test_autosaw.wav.
            master_insert_monitor_clock reroot_warm_stale
            frozen_stall_resync closure_miss_keeps_clock
            # QBX-323: the pump's catch-up resync, measured the same way.
            pump_catchup_resync
            # QBX-325: reroot_warm_stale's fixture with the new root's cache
            # lock held across the re-root (set-reroot-cache-hold).
            reroot_handoff_locked reroot_probe_locked
            # QBX-333: the same fixture with a master lane edit forced into
            # the re-root's gap (set-reroot-master-edit).
            reroot_master_edit_gap
            # QBX-336: reroot_warm_stale's fixture with the readahead parked
            # across the flip (set-readahead-hold).
            reroot_readahead_old_root
            # QBX-401: pump_catchup_resync with TWO tracks armed on one
            # input -- the shared backlog is dropped once, not per track.
            monitor_shared_input_resync)
    if(TEST qxa.${_mc})
        set_tests_properties(qxa.${_mc} PROPERTIES
            RUN_SERIAL TRUE
            TIMEOUT 600
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_sawtooth.wav")
    endif()
endforeach()
# --- audio recording (proposal 21 L3b) ---------------------------------------
#
# All three RECORD in real time against the paced position-encoded file input
# and assert where the captured material was PLACED, so they are wall-clock
# tests in exactly the sense the section above describes: RUN_SERIAL, and
# SMARAGD_CAPTURE_SPEED=1 spelled out rather than left to the default.
#
# SMARAGD_AUDIO_INPUT_LATENCY_FRAMES=4800 is the driver's CLAIM and nothing
# else -- FileAudioInput does not actually delay by it. That is the point: the
# gate is on the CONVERSION (design D6) applying the reported latency with the
# right sign and the right scaling, which is a closed form in integers, not on
# the physics of a real device, which no headless run can see. Together with
# the capture backend's own 1024-frame output latency it makes the total
# compensation exactly -5824 frames, and +20 ms of recordingOffsetMs exactly
# 960 frames more.
#
# record_offset_zero WRITES audio/recordingOffsetMs/qxa-record-input through
# set-option and puts it back; it OWNS that key, and no other case reads it.
# (Every take READS some `recordingOffsetMs/<device>` key, though: a case that
# names no device reads `recordingOffsetMs/default`, a real user preference.
# That is why the record cases name `qxa-record-input`, and why a test run
# answers "default" for audio/inputDeviceId whatever the developer picked --
# SSettings::setTestMode, QBX-329, gated by record_input_device_test_mode.)
# The device name is deliberately one no real device can have, and the case's
# tracks NAME it through set-track-input, because the recorder resolves the
# offset key from the armed track's input first and the app-wide
# audio/inputDeviceId setting only as a fallback. It used to write the key for
# "default" and rely on that fallback, which made the assertion depend on
# whether the person running the suite had ever picked an input device in
# Edit -> Options -> Audio -- and it failed silently, because a missing key
# reads 0.0, the same answer an uncalibrated device gives.
#
# Note ENVIRONMENT is REPLACED, not appended, so the render timeout is restated.
foreach(_rec record_offset_zero record_loop_takes record_loop_late_start record_punch
              # Proposal 60 M6 (QBX-411): record_punch's take over a LATENT
              # backing lands exactly where record_punch's does.
              latency_record_over_latent_mix
              record_while_monitoring record_stays_armed
              record_loop_overshoot record_loop_overshoot_late_start
              record_mixed_one_undo
              # One press over two content kinds, under a punch: the P3 cell
              # where the audio and the event planner must agree number for
              # number (plan 53 P3 / QBX-181).
              record_mixed_band_punch
              # ...and its neighbours, one undo step each (QBX-190): the mixed
              # punch from an ARRANGEMENT tab, and the MIDI-only punch.
              record_punch_one_undo
              # The ONE merge-columns refusal that needs a recorder: a growing
              # clip exists only while a pass runs (plan 53 §6.1 / A1).
              merge_columns_refused_live
              # Mode A's live cycle cell: C8, a cycle recorded over a clip
              # that reaches past the cycle (plan 53 §3.1 step 5 / P2).
              rec_union_cycle_inside
              # The two P4 cells that need a RECORDER, because what they gate
              # is the recorder's own member enumeration (plan 53 §5.3, §3.4 /
              # QBX-182): an un-armed group member gains the group's column
              # under `takes`, and gains NOTHING under `replace` (G9).
              takes_group_record_unarmed
              record_mode_replace_group
              # ...and the EVENT twin of the first (QBX-191): the MIDI
              # recorder's own member enumeration, with an audio member in the
              # group for the kind filter.
              takes_group_record_unarmed_midi
              # P6's two FEEDBACK cells (plan 53 Q11/Q12 / QBX-184). Both need
              # a real press: where the locator ends up and whether the take
              # lanes opened are properties of what stop() did, and neither is
              # reachable by driving a verb. Each OWNS one INI key -- a case
              # header says which -- so neither may run beside another that
              # touches it, which RUN_SERIAL here already guarantees.
              record_locator_stay
              takes_auto_expand
              # P6's Unused recordings list (plan 53 §6.3 / QBX-184): it needs
              # a real press, because what it gates is what the project holds
              # after a take has been UNDONE.
              unused_recordings_list
              # The record dialog follows the RECORDING (QBX-290): a real
              # press, a MIDI-only take and a mixed one in the same window.
              record_dialog_follows_take
              # A test run does not inherit the developer's input device
              # (QBX-329): the take takes the SETTINGS rung of the device
              # resolution, with audio/inputDeviceId written to a value no
              # device has, and must still resolve "default". It owns that
              # key and restores it at exit, PASS or FAIL.
              record_input_device_test_mode
              # Punch is an explicit opt-in (QBX-174): the three cells of the
              # author's table that need a real press, each recorder half
              # asserted on its own -- a range with Cycle and Punch off records
              # normally, Cycle overrides Punch, and Punch with no range records
              # normally.
              record_range_no_punch
              record_cycle_overrides_punch
              record_punch_no_range
              # An input device changed DURING a take is re-applied when the
              # take lets go (QBX-387, shell inv. 96): a real press, and two
              # input ids the file backend tells apart (`file`, `fileB`).
              live_input_device_after_take
              # A 44.1 kHz project on a 48 kHz device (QBX-408, proposal 60
              # M9): the take is placed through the ONE output-latency
              # conversion, SApplication::outputLatencyFramesProject(), and
              # the device's 1024 frames scale to 941. It owns
              # audio/recordingOffsetMs/qxa-record-44k.
              record_rate_44k_on_48k_device
              # Proposal 60 M11 (QBX-415): an audio and a MIDI take while a
              # 10240-frame instrument chain is monitored are placed 10240
              # earlier (the heard conversion, out + D), and by 0 with
              # constrain on. It writes transport/constrainDelayCompensation
              # and puts it back.
              record_heard_backing_delay)
    if(TEST qxa.${_rec})
        set_tests_properties(qxa.${_rec} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_position.wav;SMARAGD_AUDIO_INPUT_LATENCY_FRAMES=4800")
    endif()
endforeach()

# The input-side twin (QBX-417): the latency READOUT shows the input term the
# take is placed with, through the ONE input-latency conversion,
# SApplication::inputLatencyFramesProject(). The same shape as the list above,
# but the driver claims 1001 frames rather than 4800: 4800 x 44100 / 48000 is
# an exact 4410, which cannot tell a conversion that rounds (920) from one that
# truncates (919). It owns audio/recordingOffsetMs/qxa-record-inrate.
if(TEST qxa.record_rate_input_readout)
    set_tests_properties(qxa.record_rate_input_readout PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_position.wav;SMARAGD_AUDIO_INPUT_LATENCY_FRAMES=1001")
endif()

# THE LOOPBACK MEASUREMENT LISTENS ON THE CHOSEN INPUT (QBX-457, shell inv.
# 106). The Options page's "Measure with a loopback cable..." runs headless
# through the REAL dialog on ONE duplex test device: the capture output
# (listed as `capture`) and a file input that SMARAGD_AUDIO_INPUT_DEVICE_ID
# lists under the same id, replaying test_loopback16.wav -- 16 inputs, silent
# but for the probe on INPUT 9 alone, 480 frames after the runner's emit
# frame. Found on 9, refused on 1 and on 10. Real time (the runner's 2 s pass,
# both sides paced), so the capture speed is spelled out; not RUN_SERIAL,
# because found/refused is decided by the file's bytes, not by timing.
if(TEST qxa.loopback_input_channel)
    set_tests_properties(qxa.loopback_input_channel PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_loopback16.wav;SMARAGD_AUDIO_INPUT_DEVICE_ID=capture")
endif()

# THE PASS-WIDE SNAP (plan 53 §3.5, QBX-171). Same real-time shape as the
# block above and the same reasons -- RUN_SERIAL, SMARAGD_CAPTURE_SPEED=1
# spelled out -- but a DIFFERENT input fixture: test_sawtooth.wav is stereo,
# and these two arm TWO lanes at once on channels 1 and 2 so that "every armed
# lane agrees" is a claim with more than one lane behind it. test_position.wav
# is mono and cannot host channel 2.
#
# They are also the only record cases that begin from a STOPPED transport, on
# purpose: that is what pins the landing to the locator exactly, which is the
# only way a few-hundred-frame snap can be told from a few-thousand-frame
# wall-clock jitter. Each case's header says so at length.
# record_lane_skipped_reported joins them for the same reason: it arms TWO
# lanes on channels 1 and 2 so that one lane refusing can be shown to cost
# the other nothing (plan 53 B6, QBX-164). It runs from a RUNNING transport,
# unlike the two snap cases, because it asserts no exact landing.
foreach(_snap record_snap_pass_wide record_snap_disagree
              record_lane_skipped_reported)
    if(TEST qxa.${_snap})
        set_tests_properties(qxa.${_snap} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_sawtooth.wav;SMARAGD_AUDIO_INPUT_LATENCY_FRAMES=4800")
    endif()
endforeach()

# --- transport polish (proposal 21 L5) ---------------------------------------
#
# THE METRONOME CASES have no audio input at all: the click is a live source
# that is a pure function of POSITION (twmetronome.h), so the `null` default a
# headless run already takes is exactly right - the same argument the
# live-instrument six make. They ARE wall-clock cases in the sense the section
# above describes (the click is produced by the pump and consumed by the RT
# callback, and the measurement is the capture backend's recording), so
# RUN_SERIAL with SMARAGD_CAPTURE_SPEED=1 spelled out.
# proposal 48 M3a: a Touch pass driven from the MIXER fader. It runs a real
# transport and waits on the playhead, so it is a wall-clock case in the same
# sense -- RUN_SERIAL with SMARAGD_CAPTURE_SPEED=1 spelled out. It needs no
# input backend: the fader is the source of the pass, not a device.
if(TEST qxa.mixer_write_pass)
    set_tests_properties(qxa.mixer_write_pass PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

# QBX-400: a LATENT effect is pre-rolled on an out-of-order page. The case
# plays in real time and reads the capture backend, so it is a wall-clock case
# in the sense above: RUN_SERIAL with SMARAGD_CAPTURE_SPEED=1 spelled out.
# TW_TESTCLAP_LATENCY=1000 makes tw.test.clap.gain report and apply a
# 1000-frame latency; the fixture reads it when an instance is CREATED, so it
# is set here rather than in the .qxa. Unset, the fixture reports 0 and is
# byte-identical (test_plugin_insert.cc asserts that 0).
# Proposal 60 M6 (QBX-411): playback of a latent mix, read on the capture
# backend -- a wall-clock case, so RUN_SERIAL with SMARAGD_CAPTURE_SPEED=1, as
# effect_latency_preroll below. The fixture's latency is set in the .qxa (a
# runtime parameter, tw.test.clap.latency), so no environment switch.
if(TEST qxa.latency_playback_aligned)
    set_tests_properties(qxa.latency_playback_aligned PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

# Proposal 60 M8 (QBX-413): a latency change WHILE PLAYING, read on the capture
# backend -- a wall-clock case like latency_playback_aligned above.
if(TEST qxa.latency_runtime_change_playback)
    set_tests_properties(qxa.latency_runtime_change_playback PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

if(TEST qxa.effect_latency_preroll)
    set_tests_properties(qxa.effect_latency_preroll PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;TW_TESTCLAP_LATENCY=1000")
endif()

# proposal 49 M4 AC4.4: the same shape for the PAN knob -- a Touch pass over a
# real transport, waiting on the playhead between ticks. Same reasons, same
# settings; it needs no input backend either, the knob being the source.
if(TEST qxa.automation_pan_write_pass)
    set_tests_properties(qxa.automation_pan_write_pass PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

foreach(_met metronome_click metronome_render_identity metronome_toggle_during_playback)
    if(TEST qxa.${_met})
        set_tests_properties(qxa.${_met} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
    endif()
endforeach()

# fix/loop-behaviour, issue h: a CONTINUITY assertion over real-time-paced
# playback through the capture backend — a wall-clock case in exactly the
# sense the section above describes (10 s of real wait-ms crossing multiple
# cycle-region wraps), so RUN_SERIAL with SMARAGD_CAPTURE_SPEED=1 spelled out.
if(TEST qxa.playback_loop_wrap_continuity)
    set_tests_properties(qxa.playback_loop_wrap_continuity PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

# --- AC-g1: the follow-playhead scroll HOLD ----------------------------------
#
# A manual scroll suspends re-paging for FOLLOW_HOLD_MS (5 s), measured
# against a real QElapsedTimer while real-time playback runs — a wall-clock
# case in exactly the sense the section above describes, so RUN_SERIAL with
# SMARAGD_CAPTURE_SPEED=1 spelled out (it is already the default; stating it
# is what makes the ~7 s of wait-ms below mean what the comments in the .qxa
# say they mean rather than an accident of whatever the default happens to be).
if(TEST qxa.follow_scroll_hold)
    set_tests_properties(qxa.follow_scroll_hold PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

# THE COUNT-IN / PRE-ROLL CASES record, so they take the same paced,
# position-encoded input and the same reported latency as the L3b record four -
# which is what makes `compensationFrames="-5824"` a closed form in both.
#
# record_count_in WRITES transport/countInBars and record_pre_roll writes
# transport/preRollBars through set-count-in / set-pre-roll, and each puts its
# own key back; between them they OWN those two keys, and no other case reads
# them.
#
# metronome_click_while_recording records too (a plain record-start with no
# count-in/pre-roll, straight from stopped into recording), so it takes the
# same paced input. It OWNS metronome/clickWhileRecording and puts it back.
#
# record_count_in_primed writes the same two keys and restores them, and is
# RUN_SERIAL for a second reason on top of that: it asserts that the frozen
# lane never waited for the readahead, which is a claim about work finishing
# inside the count-in. A box running three other cases could miss that window
# on a healthy build.
foreach(_pre record_count_in record_count_in_primed record_pre_roll
             record_count_in_master_insert
             metronome_click_while_recording)
    if(TEST qxa.${_pre})
        set_tests_properties(qxa.${_pre} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_position.wav;SMARAGD_AUDIO_INPUT_LATENCY_FRAMES=4800")
    endif()
endforeach()

# QBX-384 (shell inv. 94): an armed AUDIO-input track moved into a folder and
# removed. A live audio input read at wall clock, like the L1b group above:
# RUN_SERIAL, CAPTURE_SPEED=1 and the 100-frame autosaw, whose rms is a closed
# form over any whole number of periods.
if(TEST qxa.live_rederive_audio)
    set_tests_properties(qxa.live_rederive_audio PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_autosaw.wav")
endif()
# QBX-529: a device block delivered late (the file input's late-block seam)
# is no hole in the monitored input, at an arm and at a re-arm. Wall clock and
# the autosaw, like live_rederive_audio above.
if(TEST qxa.live_input_late_block)
    set_tests_properties(qxa.live_input_late_block PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_autosaw.wav")
endif()
# QBX-545 (plan 61 section 3.7): a seek gives no input back - a late seek (the
# inject-seek-late seam) and an adopted one, on the monitored autosaw; wall
# clock like live_rederive_audio above.
if(TEST qxa.live_seek_no_replay)
    set_tests_properties(qxa.live_seek_no_replay PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_autosaw.wav")
endif()
# QBX-465 (shell inv. 107): an input picked AFTER the arm is heard, and a
# channel changed while monitored is heard, on a driver that opens only the
# input channels asked for and changes that set only while it is stopped --
# ASIO's rule, emulated by SMARAGD_AUDIO_INPUT_DEMAND_CHANNELS for the file
# input and the capture output (devices inv. 32). The 4-channel 480 Hz fixture
# tells the channels apart by level; wall-clock windows, so RUN_SERIAL.
if(TEST qxa.live_input_after_arm)
    set_tests_properties(qxa.live_input_after_arm PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_channels4.wav;SMARAGD_AUDIO_INPUT_DEMAND_CHANNELS=1")
endif()
# QBX-431 (shell inv. 100): an armed MIDI-input track under Auto/Default is
# live while PLAYING, its live notes on top of its sequenced ones (wall-clock
# live instrument windows, live_instrument_merge's construction), Off silences
# it, and an AUDIO-input track keeps the tape machine - which needs a real
# audio input backend, or that track never becomes a live source at all.
if(TEST qxa.live_midi_on_top)
    set_tests_properties(qxa.live_midi_on_top PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_autosaw.wav")
endif()

if(TEST qxa.monitor_latency)
    set_tests_properties(qxa.monitor_latency PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_position.wav")
endif()

# --- live instruments (proposal 21 L2) ---------------------------------------
#
# Proposal 56 Q5 (QBX-271) adds the three sampler_q5_* cases: NassauDigital played
# through the same live lane and measured the way live_instrument_play measures
# (against the derived 7168-frame bound, and against the test sine from the
# same note), played along to a running transport, and a generation installed
# under a sounding live voice. Wall-clock in the same sense: same properties.
#
# QBX-291 added live_arm_inert_after_open (a loaded arm inert until re-armed);
# QBX-382 replaced that rule and rewrote it as live_arm_loaded_instrument: an
# instrument track saved armed is live straight after open-project and
# load-project, and the note is heard (the same onset bound).
# QBX-292 adds live_skip_reasons: every armed track the live path leaves out logs
# one [LIVE] reason and shows it on the arm button (it plays the transport).
#
# All six PLAY a live instrument in real time and assert what the capture
# backend was handed, so they are wall-clock tests in exactly the sense the
# section above describes: RUN_SERIAL, with SMARAGD_CAPTURE_SPEED=1 spelled out
# rather than left to the default. Three of them bound a LATENCY directly - the
# note-on-to-audio onset (live_instrument_play), the MIDI-thru delta
# (live_instrument_thru) and the hand-back gap (live_instrument_disarm_playback)
# - and those numbers measure the box as well as the code.
#
# No SMARAGD_AUDIO_INPUT_BACKEND here, unlike the L1b five: a MIDI-armed
# instrument track has NO audio input source at all (design section 3 case
# (ii)), so the `null` default a headless run already takes is exactly right.
# The MIDI half arrives through CaptureMidiInput, which
# SMARAGD_MIDI_BACKEND=capture already selects by default.
# QBX-213: midi_count_in_catch records MIDI THROUGH a count-in, so it is a
# wall-clock case for the same reasons as both groups around it: RUN_SERIAL
# with SMARAGD_CAPTURE_SPEED=1, and NO audio input backend, because its armed
# track is a MIDI instrument track with no audio input at all (the live
# instrument reading below, not the L3b one above). It WRITES
# transport/countInBars and transport/preRollBars, joining the group above
# that owns those two between them, and it OWNS midi/recordCatchRangeMs
# outright; all three are put back by the case itself.
if(TEST qxa.midi_count_in_catch)
    set_tests_properties(qxa.midi_count_in_catch PROPERTIES
        RUN_SERIAL TRUE
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
endif()

foreach(_liveinst live_instrument_play live_instrument_merge live_arm_loaded_instrument live_skip_reasons
                  # QBX-143: the monitor speaker's LIT state across stop, play
                  # and record. It plays and records a live instrument, and it
                  # writes mixer/monitorArming (put back by the case itself).
                  track_head_monitor_lit
                  # QBX-141 (shell inv. 99): the default monitoring option
                  # re-derives an armed Default lane while it plays; it
                  # writes recording/defaultMonitorMode (put back by itself).
                  monitor_default_live
                  live_instrument_disarm_playback live_instrument_ownership
                  live_instrument_thru live_instrument_keyboard
                  sampler_q5_live_play sampler_q5_live_playing
                  sampler_q5_live_generation sampler_armed_bounce_waits
                  sampler_armed_routing_waits
                  asset_capture_armed_holds asset_capture_armed_race
                  live_arrangement_arm live_arrangement_with_master
                  live_arrangement_no_feed live_arrangement_master_plays
                  live_arrangement_placed
                  # QBX-386: a port that failed to open / went away and came
                  # back is heard with no re-arm (live_instrument_play's bound).
                  midi_port_recovery_arm midi_port_recovery_replug
                  # QBX-387: the output device switched while armed.
                  live_output_device_switch
                  # QBX-384/385 (shell inv. 94): edits under an armed
                  # instrument track re-derive its live path, no re-arm.
                  live_rederive_instrument live_rederive_feed
                  live_rederive_structure live_rederive_moved_out
                  live_rederive_regressions
                  # QBX-437/436 (shell inv. 97 item 3): a hand-back while
                  # playing neither doubles nor drops the departing track
                  # (one-note level windows), and a flip of a live folder's
                  # child leaves no hole (assert-audio-continuity).
                  live_handback_no_doubling live_folder_child_flip
                  # QBX-443 (shell inv. 102): a forced slow chase at a flip is
                  # a COUNTED chase miss, its hole the counted frames.
                  live_flip_chase_miss
                  # QBX-453: a heavy arm (every chase slow) sounds, and the
                  # pump does not re-chase for its own chase's lateness.
                  live_heavy_arm_chase
                  # QBX-482 (playback inv. 33): a staying track's re-chase (its
                  # lag moved at a flip) runs on the join worker: the rest of
                  # the lane never waits, that track fades out and back in.
                  live_heavy_rechase
                  # QBX-486 (playback inv. 35): a disarm of the re-chased
                  # track while its chase runs defers the tail hand-off until
                  # the worker lets go; the departing track's material goes on.
                  live_disarm_mid_rechase
                  # QBX-490 (playback inv. 36 (b) as amended): a lag that
                  # grows while the re-chase runs keeps the job: the generator
                  # holds its run and repeats the difference, no second chase.
                  live_grow_mid_rechase
                  # QBX-492 (playback inv. 29 as amended): an ARRIVING
                  # generator's lag that moves while the join worker brings it
                  # in keeps the job (held, the difference repeated); a second
                  # latent arm under the arriving folder does not cancel it.
                  live_arrival_lag_grow
                  live_arrival_second_arm
                  # QBX-493 (shell inv. 98 item 4 as amended): every live
                  # track's alignment line keeps its history at delay 0 too,
                  # so a grow (0 -> N, N -> M) is no silent run.
                  live_arrival_top_second_arm
                  # QBX-546 (playback inv. 29, O1): a seek-cancelled member's
                  # effect moved onto the master lane while the join worker
                  # is still inside its last block has one renderer.
                  live_join_cancelled_to_master
                  # QBX-513 (playback inv. 24): a seek that cancels a join
                  # mid-block leaves the staying latent chain pre-rolled.
                  live_join_cancelled_staying_latent
                  # QBX-439: ...and a held note is ONE waveform through it, at
                  # the seam and at every later page (sine-predictor windows).
                  live_handback_phase
                  # QBX-454: ...through a 30 s arm too (QBX-445's H3): the tail
                  # is pre-rendered, so no thread re-chases the instrument.
                  live_handback_long_hold
                  # QBX-481 (playback inv. 31/32): a seek or a loop wrap
                  # inside the pre-render restarts the tail there; a pull
                  # across pages of two epochs is gated span by span.
                  live_handback_seek_restart
                  # QBX-538 (playback inv. 34 (5)): a seek back by less than
                  # the lead plus a block inside a tail.
                  live_handback_short_seek_back
                  # QBX-487 (playback inv. 34 as amended): a wrap after the
                  # claim, seen coming, leaves the departing track no gap.
                  live_handback_wrap_claim
                  # QBX-543 (playback inv. 34 (d)): a wrap with a tail in
                  # flight or taken back, every live track measured.
                  live_handback_wrap_staying
                  # QBX-438 (shell inv. 97 item 3 (g)/(h)): a flip of one
                  # top-level track drops and doubles no other live track
                  # (per-channel one-note windows, held pages, a folder, D
                  # moving).
                  live_flip_staying_member live_flip_staying_folder
                  live_flip_staying_latent
                  # QBX-521 (shell inv. 97 item 3 (g)): a republish inside an
                  # arm's re-freeze window (a latency change, a seek) keeps
                  # the arm's flux, so the members that stay never go dark.
                  live_republish_in_arm_window
                  # QBX-442 (playback inv. 24, plugins inv. 72): a live latent
                  # effect never starts on silence or stale state - a restart
                  # while live, a re-arm inside the tail, a seek, a folder.
                  live_latent_rearm_siblings
                  # QBX-451 (shell inv. 104): an arm wires its exclusion
                  # before it drains, so no freeze reaches what it takes
                  # (set-arm-interleave forces both windows).
                  live_arm_inflight_freeze
                  # QBX-540 (playback inv. 34 (4)): the take-back of a claimed
                  # tail keeps the arm's order (the same seam, at the seek).
                  live_takeback_inflight_freeze
                  # QBX-477 (schedule inv. 17): a verify-at-publish retry
                  # never re-renders what the arm retired (a held node).
                  live_arm_retry_freeze)
    if(TEST qxa.${_liveinst})
        set_tests_properties(qxa.${_liveinst} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
    endif()
endforeach()
# QBX-488 (playback inv. 36): live_disarm_mid_rechase is ENABLED again - the
# disarm hands the join's buffer to the tail (it was DISABLED by QBX-486 for
# the whole lane going dark in 2 of 25 runs: inv. 36's cause (c)).

# QBX-382: the two loaded-arm cases `load-project` OVER A LIVE LANE, which
# replaces the document the live monitor's state names. onProjectLoadedForLive
# tears that state down while the replaced tracks are still alive; a teardown
# that came a turn late would read freed tracks, and only a filled heap makes
# such a read crash reliably. So each also runs under glibc's perturb, as the
# QBX-288/300 variants above do, with its own live environment restated
# (ENVIRONMENT is replaced, not appended) and RUN_SERIAL like the plain case.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(_name live_arm_loaded_instrument live_arm_loaded_audio)
        if(TEST qxa.${_name})
            add_test(NAME qxa.poisoned_heap.${_name}
                COMMAND $<TARGET_FILE:smaragd>
                        --test-case ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases/${_name}.qxa
                        --test-output-dir ${CMAKE_BINARY_DIR}/test-output/poisoned_heap.${_name}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests/cases
            )
            set(_env "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;GLIBC_TUNABLES=glibc.malloc.perturb=65:glibc.malloc.tcache_count=0")
            if(_name STREQUAL "live_arm_loaded_audio")
                set(_env "${_env};SMARAGD_AUDIO_INPUT_BACKEND=file:../test_autosaw.wav")
            endif()
            set_tests_properties(qxa.poisoned_heap.${_name} PROPERTIES
                RUN_SERIAL TRUE TIMEOUT 600 ENVIRONMENT "${_env}")
            # The same script spells the same save path: never overlap.
            set_tests_properties(qxa.${_name} qxa.poisoned_heap.${_name} PROPERTIES
                RESOURCE_LOCK qxa_script_${_name})
        endif()
    endforeach()
endif()

# QBX-274: the race half arms a track under a HELD asset bounce. The arm makes
# the layer due, and the default 150 ms debounce would supersede the held job
# before it is released, so the worker's own refusal check would never be
# reached; the debounce is put out of reach for this one case (the case says
# why). It arms a live instrument, so it is RUN_SERIAL like the six above.
# QBX-285's race (a TAPPED source armed under a held bounce) is the same shape.
foreach(_liverace sampler_armed_bounce_race sampler_armed_routing_race)
    if(TEST qxa.${_liverace})
        set_tests_properties(qxa.${_liverace} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_SAMPLER_BOUNCE_DEBOUNCE_MS=60000")
    endif()
endforeach()

# --- MIDI recording (proposal 21 L4 = 37 P8b) --------------------------------
#
# All three RECORD a real-time-paced performance and assert where it was PLACED
# on the timeline, so they are wall-clock tests in exactly the sense the section
# above describes: RUN_SERIAL, with SMARAGD_CAPTURE_SPEED=1 spelled out rather
# than left to the default. The recorder maps a MIDI host time onto a project
# frame through the playhead clock, and any other pacing changes what a project
# frame means in wall-clock terms while the injected messages keep meaning
# wall-clock.
#
# No SMARAGD_AUDIO_INPUT_BACKEND, for the same reason the live-instrument six
# have none: a MIDI-armed track has NO audio input at all (design section 3
# case (ii)), so the `null` default a headless run already takes is right. The
# MIDI half arrives through CaptureMidiInput, which SMARAGD_MIDI_BACKEND=capture
# already selects by default.
#
# midi_record_modes WRITES midi/recordMode and midi/recordQuantize through
# set-option and puts both back; it OWNS those two keys, and no other case
# reads them.
foreach(_mrec midi_record_placement midi_record_modes midi_record_loop_takes
              midi_record_stays_armed midi_record_cycle_offset
              # QBX-386: the recorder records after its port comes back.
              midi_port_recovery_record)
    if(TEST qxa.${_mrec})
        set_tests_properties(qxa.${_mrec} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
    endif()
endforeach()

# --- recording into an ARRANGEMENT (proposal 58, QBX-330, QBX-247) -----------
#
# Real-time takes, like the two blocks above: RUN_SERIAL and
# SMARAGD_CAPTURE_SPEED=1. The MIDI cases need no audio input; the audio ones
# record test_position.wav, which encodes every frame's own index, so
# `assert-recorded-clip take= sourceAtStartFrame=` can say which captured frame
# a take begins with. NO input latency is set: the closed forms in the cases'
# headers are derived without one.
foreach(_arr arr_record_midi_master arr_record_midi_tab
              arr_record_midi_two_placements arr_record_midi_master_cycle
              arr_record_midi_comp arr_record_midi_unplaced arr_record_held)
    if(TEST qxa.${_arr})
        set_tests_properties(qxa.${_arr} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
    endif()
endforeach()
foreach(_arr arr_record_audio_loop arr_record_audio_late
              arr_record_audio_stretched arr_record_audio_growing
              arr_record_undo)
    if(TEST qxa.${_arr})
        set_tests_properties(qxa.${_arr} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_position.wav")
    endif()
endforeach()

# --- recording into NassauDigital (proposal 56 Q6, QBX-272) ------------------
#
# The three that RECORD (a real-time-paced take from the file input into the
# instrument) are wall-clock tests like the audio recording cases: RUN_SERIAL,
# SMARAGD_CAPTURE_SPEED=1. The input is test_stereo.wav, a looping sine of
# CONSTANT RMS on both channels (0.5 / 0.25), so where the capture starts in
# the file moves nothing a case asserts. sampler_q6_view_verbs records nothing
# and needs none of it.
foreach(_q6 sampler_q6_record sampler_q6_land_pad sampler_q6_land_key_empty
            sampler_q6_land_key_zones)
    if(TEST qxa.${_q6})
        set_tests_properties(qxa.${_q6} PROPERTIES
            RUN_SERIAL TRUE
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1;SMARAGD_AUDIO_INPUT_BACKEND=file:../test_stereo.wav")
    endif()
endforeach()

# SMARAGD_CAPTURE_SPEED=1 is spelled out rather than left to the default: the
# testkit maps a MIDI host time onto a project frame through the audio capture
# backend's block log, and any other pacing changes what a project frame means
# in wall-clock terms while the MIDI due times keep meaning wall-clock (D6).
foreach(_paced midi_out_capture midi_out_chase_and_stop midi_out_loop_wrap
               midi_out_offset_and_folder)
    if(TEST qxa.${_paced})
        set_tests_properties(qxa.${_paced} PROPERTIES
            ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_CAPTURE_SPEED=1")
    endif()
endforeach()

# AC5: `assert-midi-out` must REJECT when there is no capture MIDI recorder,
# instead of reporting "0 messages, all good". The only way to put the app in
# that state is to choose another backend before it starts.
if(TEST qxa.midi_out_backend_reject)
    set_tests_properties(qxa.midi_out_backend_reject PROPERTIES
        ENVIRONMENT "SMARAGD_RENDER_TIMEOUT_MS=180000;SMARAGD_MIDI_BACKEND=null")
endif()

# --- EVERY CASE HAS ITS OWN SETTINGS (QBX-194) --------------------------------
#
# A case never reads or writes the developer's real smaragd.ini, and never
# another case's. SMARAGD_CONFIG_DIR (main.cpp) moves the per-user config into
# test-config/<case>/, so set-option, settings-remove, the Options dialog, a
# panel persisting its state and assert-settings-file all act on a file only
# that case can see. It is the rule "any gate that runs Smaragd must redirect
# its config", applied per case rather than per run, and on Windows as well,
# which XDG_CONFIG_HOME cannot reach.
#
# WHY PER CASE. One file shared by every process under `ctest -j4` let any case
# change what any other observed. qxa.plugin_editor_persistence asserts a key
# is ABSENT, and qxa.plugin_native_editor_survives_strip WROTE that key on
# every run (a headless re-open showed the window; fixed in the same change):
# run beside a loop of it, the assertion failed 75 times in 200 on main. That
# case also passed on main only because some OTHER case had created the shared
# file first: alone, from a fresh config, it failed every time.
#
# The PLUGIN SCAN CACHE is the one thing deliberately kept shared, through
# SMARAGD_PLUGIN_CACHE_DIR (sapplication.cpp says why: a private cache per
# case would cold-probe every installed plugin and finish its startup scan
# mid-case). It is shared among the cases and still not the developer's.
#
# The directories persist between runs of the same case (nothing here wipes
# them), so a case that asserts a key is ABSENT still establishes that itself
# with settings-remove, as plugin_editor_persistence does -- otherwise a key a
# broken build left behind would fail the next, fixed, run.
#
# ENVIRONMENT_MODIFICATION, not ENVIRONMENT: the blocks above REPLACE their
# tests' ENVIRONMENT (each restates the render timeout for that reason), and a
# variable added to it here would be lost wherever one of them runs later. The
# modification is a separate property that nothing else sets. It needs CTest
# 3.22; an older one ignores it silently and the suite falls back to the
# developer's real settings, so say so at configure time.
#
# THE ONE-OWNER-PER-KEY RULE is now enforced by the directory, not by
# discipline: a key a case writes is visible to no other case, so "only one
# case may own a key" and "restore it at the end" no longer protect anything.
# The cases keep their restores (harmless, and a case run by hand outside
# CTest without SMARAGD_CONFIG_DIR still touches the real INI). Several blocks
# above were RUN_SERIAL "for the shared INI and nothing else"; QBX-343
# measured them in parallel and released them (see "cases that OWN a
# per-user key"). A new case that owns a key needs no RUN_SERIAL for it.
if(CMAKE_VERSION VERSION_LESS 3.22)
    message(WARNING "CTest older than 3.22 ignores ENVIRONMENT_MODIFICATION: "
                    "the qxa cases will share the developer's real smaragd.ini "
                    "(QBX-194).")
endif()
get_property(_all_tests DIRECTORY PROPERTY TESTS)
foreach(_t ${_all_tests})
    if(_t MATCHES "^qxa\\.(.+)$")
        set_property(TEST ${_t} PROPERTY ENVIRONMENT_MODIFICATION
            "SMARAGD_CONFIG_DIR=set:${CMAKE_BINARY_DIR}/test-config/${CMAKE_MATCH_1}"
            "SMARAGD_PLUGIN_CACHE_DIR=set:${CMAKE_BINARY_DIR}/test-config/_plugincache"
            # QBX-357: a case that opens a vault indexes it into its own
            # folder, never the developer's CacheLocation.
            "SMARAGD_VAULT_INDEX_DIR=set:${CMAKE_BINARY_DIR}/test-config/${CMAKE_MATCH_1}/vault-index")
    endif()
endforeach()

# The backend summary reports what the build HAS, not what it was asked for.
# Those are the same thing for every backend but ASIO: the other five either
# fail the configure when their library is missing (ALSA, PipeWire, PulseAudio
# and JACK are all find/pkg_check REQUIRED) or are system APIs that are always
# present (WASAPI, CoreAudio). ASIO's SDK is not redistributable, so a missing
# SDK warns and continues -- and ENABLE_ASIO, an option defaulting to ON on
# Windows, keeps saying ON regardless. tw303a sets TW_ASIO_ACTIVE from whether
# the SDK was actually found.
#
# The requested-but-unavailable case is spelled out rather than collapsed to
# OFF, because the two mean different things to whoever reads the log: one is
# "you did not ask for ASIO", the other is "you asked and did not get it, and
# here is why". A build that quietly reported OFF would be honest but would
# lose the reason.
if(TW_ASIO_ACTIVE)
    set(_smaragd_asio "ON")
elseif(ENABLE_ASIO AND SMARAGD_WINDOWS)
    set(_smaragd_asio "OFF (requested; the ASIO SDK is absent — see the warning above)")
else()
    set(_smaragd_asio "OFF")
endif()

message(STATUS "smaragd: ALSA=${ENABLE_ALSA} PipeWire=${ENABLE_PIPEWIRE} "
               "PulseAudio=${ENABLE_PULSEAUDIO} JACK=${ENABLE_JACK} "
               "WASAPI=${ENABLE_WASAPI} CoreAudio=${ENABLE_COREAUDIO} "
               "ASIO=${_smaragd_asio}")

# --- the real-time tier, for the variants (QBX-510) --------------------------
#
# A qxa.poisoned_heap.<case> variant runs <case>'s own script, so it is in the
# same tier as <case>: labelled here, after every variant above has been added,
# rather than in each of their loops, so a variant added later is covered too.
get_property(_rt_all_tests DIRECTORY PROPERTY TESTS)
foreach(_t ${_rt_all_tests})
    if(_t MATCHES "^qxa\\.poisoned_heap\\.(.+)$")
        if("qxa.${CMAKE_MATCH_1}" IN_LIST _QXA_REALTIME)
            set_property(TEST ${_t} PROPERTY LABELS realtime)
        endif()
    endif()
endforeach()
