# Driver for install.ships_plugin_probe (QBX-404).
#
# Convention ship-plugin-probe-on-every-platform: every INSTALLED build ships
# smaragd_pluginprobe beside the app, so plugin scans run out of process. The
# build tree always had the probe beside the binary; what an install carried
# was nobody's question, and ci/install.sh left it out on Linux and Windows, so
# an installed app scanned in-process and a plugin that crashed while being
# probed took it down. A .qxa case runs the BUILD tree's binary, so it cannot
# see that. This driver runs the INSTALLED one:
#
#   1. ci/install.sh with HOME pointed into OUTDIR, which on Linux makes the
#      per-user domain OUTDIR/home/.local -- the developer's real install is
#      never touched, and no option of the script's had to be invented for it;
#   2. the installed launcher, OUTDIR/home/.local/bin/smaragd, on a one-action
#      case, with a private config whose plugin search path holds one copy of
#      the twtestclap fixture and a cold scan cache, so the startup scan really
#      probes one module;
#   3. reads the console log: the app's end-of-scan summary must name the
#      INSTALLED probe (lib/smaragd/, not build/bin/) and count the one module
#      as judged out of process, with no in-process fallback anywhere;
#   4. ci/uninstall.sh, after which the probe must be gone with the app.
#
# Linux only (smaragd/CMakeLists.txt): HOME decides the destination there, and
# the gate runs where CI runs. macOS ships the probe inside the .app (a
# post-build copy) and Windows's installer is nassau-suite's; both are checked
# by ci/install.sh itself, not by this driver.
#
# Invoked as:
#   cmake -DREPO=<checkout> -DBINDIR=<build/bin> -DCASE=<qxa> -DOUTDIR=<dir>
#         -P run_install_probe.cmake

foreach(_var REPO BINDIR CASE OUTDIR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "run_install_probe.cmake: -D${_var}= is required")
    endif()
endforeach()

find_program(_bash bash REQUIRED)

file(REMOVE_RECURSE "${OUTDIR}")
set(_home    "${OUTDIR}/home")
set(_config  "${OUTDIR}/config")
set(_plugins "${OUTDIR}/plugins")
set(_cache   "${OUTDIR}/cache")
file(MAKE_DIRECTORY "${_home}" "${_config}/Smaragd" "${_plugins}" "${_cache}")

set(_libdir  "${_home}/.local/lib/smaragd")
set(_probe   "${_libdir}/smaragd_pluginprobe")
set(_launch  "${_home}/.local/bin/smaragd")

# --- 1. install into the scratch HOME ---------------------------------------
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "HOME=${_home}"
            "${_bash}" "${REPO}/ci/install.sh"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE  _out)
message(STATUS "install.sh:\n${_out}")
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "install_probe: ci/install.sh exited with ${_rc}")
endif()
if(NOT EXISTS "${_probe}")
    message(FATAL_ERROR
        "install_probe: ci/install.sh put no smaragd_pluginprobe beside the "
        "installed binary (${_libdir}); the installed app would scan plugins "
        "IN-PROCESS")
endif()

# --- 2. run the installed app's startup scan ---------------------------------
if(NOT EXISTS "${BINDIR}/twtestclap.clap")
    message(FATAL_ERROR
        "install_probe: no twtestclap.clap fixture in ${BINDIR}; the scan "
        "would have nothing to probe and the gate would prove nothing")
endif()
file(COPY "${BINDIR}/twtestclap.clap" DESTINATION "${_plugins}")

# plugins/* are machine facts (sprefgroups.cpp), so they live in this INI and
# never in a vault; SMARAGD_CONFIG_DIR puts the INI at <dir>/Smaragd/.
file(WRITE "${_config}/Smaragd/smaragd.ini"
     "[plugins]\nsearchPaths=${_plugins}\nscanOnStartup=true\n")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
            "HOME=${_home}"
            "SMARAGD_CONFIG_DIR=${_config}"
            "SMARAGD_PLUGIN_CACHE_DIR=${_cache}"
            "${_launch}" --test-case "${CASE}"
                         --test-output-dir "${OUTDIR}/out"
                         --log-console --log-level info
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _log
    ERROR_VARIABLE  _log)
file(WRITE "${OUTDIR}/run.console.log" "${_log}")
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR
        "install_probe: the installed app exited with ${_rc}; console log in "
        "${OUTDIR}/run.console.log")
endif()

# --- 3. what the log says -----------------------------------------------------
# The app's own summary, logged on the main thread once the scan is over
# (SApplication::onPluginScanFinished_), naming the probe it used. The full
# path is the point: the build tree's probe would also say "out of process".
# Exact counts: the search path holds one module and the cache is cold.
set(_want "[app] plugin scan finished: 1 module(s) probed out of process, 0 in process; probe '${_probe}'")
string(FIND "${_log}" "${_want}" _at)
if(_at EQUAL -1)
    message(FATAL_ERROR
        "install_probe: the installed app did not log\n  ${_want}\nConsole "
        "log in ${OUTDIR}/run.console.log")
endif()
message(STATUS "install_probe: ${_want}")

# The scan thread's own per-module line is printed for the record but NOT
# required: that thread starts inside SApplication's constructor, so on a slow
# enough start its lines could predate the console. The summary above is
# logged on the main thread after the scan and carries the same verdict.
string(REGEX MATCH
       "\\[scan\\] '[^']*twtestclap\\.clap': [0-9]+ plugin\\(s\\) \\([a-z-]+\\)"
       _scanned "${_log}")
if(_scanned)
    message(STATUS "install_probe: ${_scanned}")
endif()

# No fallback may appear: a probe that would not start, a module judged
# in-process, or the app's own "no plugin probe executable" warning. That one
# is logged inside SApplication's constructor and reaches the console only
# since QBX-405, which stopped main() from clearing the log ring after it.
foreach(_bad "falling back to in-process scanning" "plugin(s) (in-process)"
             "no plugin probe executable")
    string(FIND "${_log}" "${_bad}" _at)
    if(NOT _at EQUAL -1)
        message(FATAL_ERROR
            "install_probe: the installed app logged \"${_bad}\". Console log "
            "in ${OUTDIR}/run.console.log")
    endif()
endforeach()

# --- 4. uninstall takes the probe with it -------------------------------------
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "HOME=${_home}"
            "${_bash}" "${REPO}/ci/uninstall.sh"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE  _out)
message(STATUS "uninstall.sh:\n${_out}")
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "install_probe: ci/uninstall.sh exited with ${_rc}")
endif()
if(EXISTS "${_probe}" OR EXISTS "${_launch}")
    message(FATAL_ERROR
        "install_probe: ci/uninstall.sh left ${_probe} or ${_launch} behind")
endif()
message(STATUS "install_probe: PASS")
