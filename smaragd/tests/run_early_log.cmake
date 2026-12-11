# Driver for qxa.early_log (QBX-405).
#
# A line logged while SApplication is being CONSTRUCTED must reach the console
# and the log file. main() builds SApplication before it can read the user's
# log options (they live in SSettings, which needs the application), and it
# used to configure the sink afterwards with a setCapacity() that CLEARED the
# ring -- so every record of the constructor was gone before the console was
# switched on or the file sink attached to replay the ring. The one line that
# would have revealed QBX-404 ("no plugin probe executable ...") was among them.
#
# The line used here is SVault::init()'s, which the constructor alone calls:
# SMARAGD_VAULT_DIR=off makes it log, at info, exactly
#   vault: DISABLED by SMARAGD_VAULT_DIR=off
# on every platform and with nothing moved aside. Three passes:
#
#   1. --test-case --log-console --log-level info: on stderr, EXACTLY once.
#      Once, not at least once: a console that was already on while the
#      constructor ran (a Debug build) printed it live, and the replay must
#      not print it a second time.
#   2. --test-case --log-console --log-level warn: NOT on stderr. The replay
#      honours the level the run resolved. Only meaningful where the console
#      was off during construction (CONSOLE_DEFAULT=OFF, every non-Debug
#      build): a Debug build tees the line live, before --log-level is known.
#   3. A GUI start (--list-actions, which builds SApplication, attaches the
#      file sink and exits through the orderly shutdown that flushes it):
#      smaragd.log in the run's own config directory holds the line. The
#      directory does not exist when the run starts (QBX-419). Linux only,
#      where the offscreen platform needs no display; a non-test start on
#      macOS would put the app in the Dock and take the foreground.
#
# Invoked as:
#   cmake -DRUNNER=<smaragd exe> -DCASE=<early_log/startup.qxa>
#         -DOUTDIR=<dir> -DWORKDIR=<tests/cases> -DCONSOLE_DEFAULT=<ON|OFF>
#         -P run_early_log.cmake

foreach(_var RUNNER CASE OUTDIR WORKDIR CONSOLE_DEFAULT)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "run_early_log.cmake: -D${_var}= is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUTDIR}")
file(MAKE_DIRECTORY "${OUTDIR}")

set(LINE "vault: DISABLED by SMARAGD_VAULT_DIR=off")

# Everything a run reads from the environment that could change the answer is
# set or unset here: the config (and so the persisted log options) is the
# run's own, and the developer's SMARAGD_LOG_* cannot reach it.
set(ENV_ARGS
    "SMARAGD_CONFIG_DIR=${OUTDIR}/config"
    "SMARAGD_PLUGIN_CACHE_DIR=${OUTDIR}/plugincache"
    "SMARAGD_VAULT_INDEX_DIR=${OUTDIR}/vault-index"
    "SMARAGD_VAULT_DIR=off"
    --unset=SMARAGD_LOG_CONSOLE
    --unset=SMARAGD_LOG_LEVEL)

# How often LINE occurs in _text.
function(count_line _text _out)
    string(LENGTH "${_text}" _all)
    string(REPLACE "${LINE}" "" _rest "${_text}")
    string(LENGTH "${_rest}" _left)
    string(LENGTH "${LINE}" _one)
    math(EXPR _n "(${_all} - ${_left}) / ${_one}")
    set(${_out} ${_n} PARENT_SCOPE)
endfunction()

function(run_case _tag _level _errOut)
    message(STATUS "early_log: --test-case --log-console --log-level ${_level}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env ${ENV_ARGS}
                "${RUNNER}" --test-case "${CASE}"
                --test-output-dir "${OUTDIR}/${_tag}"
                --log-console --log-level ${_level}
        WORKING_DIRECTORY "${WORKDIR}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE  _err
    )
    file(WRITE "${OUTDIR}/${_tag}.stderr.txt" "${_err}")
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "early_log: the ${_tag} run exited with ${_rc}; "
                            "stderr in ${OUTDIR}/${_tag}.stderr.txt")
    endif()
    set(${_errOut} "${_err}" PARENT_SCOPE)
endfunction()

# --- 1. the console shows the constructor's line, once ----------------------
run_case(console_info info _err)
count_line("${_err}" _n)
if(NOT _n EQUAL 1)
    message(FATAL_ERROR "early_log: --log-console printed '${LINE}' ${_n} "
                        "time(s), expected exactly 1 (stderr in "
                        "${OUTDIR}/console_info.stderr.txt)")
endif()
# The config directory the run resolved, from main()'s "starting" line: pass 3
# reads smaragd.log there.
if(NOT _err MATCHES "starting; log level=[^\n]* dir=([^\n]*)")
    message(FATAL_ERROR "early_log: no 'starting ... dir=' line on the console")
endif()
set(CONFIG_DIR "${CMAKE_MATCH_1}")

# --- 2. ... and honours --log-level ----------------------------------------
if(CONSOLE_DEFAULT)
    message(STATUS "early_log: console on by default in this build (Debug): "
                   "the level pass cannot discriminate, skipped")
else()
    run_case(console_warn warn _err)
    count_line("${_err}" _n)
    if(NOT _n EQUAL 0)
        message(FATAL_ERROR "early_log: --log-level warn still printed the "
                            "info line '${LINE}' ${_n} time(s)")
    endif()
endif()

# --- 3. a GUI start's log file holds it -------------------------------------
if(CMAKE_HOST_UNIX AND NOT CMAKE_HOST_APPLE)
    message(STATUS "early_log: GUI start (--list-actions), file sink")
    # ... in a config directory that DOES NOT EXIST yet, as on a first run
    # (QBX-419). The file sink creates it: it used to open smaragd.log in it
    # without, so a first run wrote no log until the first settings write had
    # made the directory, and this pass had to create it beforehand. The
    # console passes above may have made it; take it away again.
    file(REMOVE_RECURSE "${OUTDIR}/config")
    if(EXISTS "${CONFIG_DIR}")
        message(FATAL_ERROR "early_log: ${CONFIG_DIR} survived its removal")
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env ${ENV_ARGS}
                QT_QPA_PLATFORM=offscreen
                SMARAGD_AUDIO_BACKEND=capture
                SMARAGD_AUDIO_INPUT_BACKEND=null
                SMARAGD_MIDI_BACKEND=capture
                "${RUNNER}" --list-actions --log-level info
        WORKING_DIRECTORY "${WORKDIR}"
        RESULT_VARIABLE _rc
        OUTPUT_QUIET
        ERROR_VARIABLE _err
    )
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "early_log: the GUI start exited with ${_rc}: ${_err}")
    endif()
    set(_log "${CONFIG_DIR}/smaragd.log")
    if(NOT EXISTS "${_log}")
        message(FATAL_ERROR "early_log: the GUI start wrote no ${_log}")
    endif()
    file(READ "${_log}" _file)
    count_line("${_file}" _n)
    if(NOT _n EQUAL 1)
        message(FATAL_ERROR "early_log: ${_log} holds '${LINE}' ${_n} "
                            "time(s), expected exactly 1")
    endif()
else()
    message(STATUS "early_log: the file pass runs on Linux only, skipped")
endif()

message(STATUS "early_log: every pass held")
