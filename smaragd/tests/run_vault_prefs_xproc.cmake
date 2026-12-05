# Driver for qxa.vault_prefs_xproc (plan 59 V6, QBX-358).
#
# Roaming preferences are a claim about STARTS and about OTHER DEVICES: first
# use copies the INI into the vault once, a second start does not overwrite
# the vault with the INI, a second machine binding the vault copies only into
# groups that have no file, a sync tool's conflict copy is never read. A .qxa
# case is one process, so this runs the passes in
# tests/cases/vault_prefs_xproc/ in order, as separate processes over ONE
# output directory and ONE vault, with machine A's INI (or machine B's, for
# pass 6) pointed into that directory. Between passes it writes what another
# device or a sync tool would have written, and compares the vault's files
# byte for byte, which no in-process check can vouch for.
#
# Invoked as:
#   cmake -DRUNNER=<smaragd exe> -DCASEDIR=<tests/cases/vault_prefs_xproc>
#         -DOUTDIR=<dir> -DWORKDIR=<tests/cases> -P run_vault_prefs_xproc.cmake

foreach(_var RUNNER CASEDIR OUTDIR WORKDIR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "run_vault_prefs_xproc.cmake: -D${_var}= is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUTDIR}")
file(MAKE_DIRECTORY "${OUTDIR}")

set(VAULT "${OUTDIR}/vault")
set(PREFS "${VAULT}/.prefs")
set(CONFIG_A "${OUTDIR}/configA")
set(CONFIG_B "${OUTDIR}/configB")

# A pass: one process with its own SMARAGD_CONFIG_DIR (one machine), and
# SMARAGD_VAULT_DIR set to `_vault` or UNSET when that is empty.
function(run_pass _case _config _vault)
    set(_env "${CMAKE_COMMAND}" -E env "SMARAGD_CONFIG_DIR=${_config}")
    if(_vault STREQUAL "")
        list(APPEND _env --unset=SMARAGD_VAULT_DIR)
    else()
        list(APPEND _env "SMARAGD_VAULT_DIR=${_vault}")
    endif()
    message(STATUS "vault_prefs_xproc: ${_case} (SMARAGD_VAULT_DIR=${_vault})")
    execute_process(
        COMMAND ${_env} "${RUNNER}" --test-case "${CASEDIR}/${_case}.qxa"
                --test-output-dir "${OUTDIR}"
        WORKING_DIRECTORY "${WORKDIR}"
        RESULT_VARIABLE _rc
    )
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "vault_prefs_xproc: ${_case} exited with ${_rc}")
    endif()
endfunction()

function(read_hex _path _out)
    if(NOT EXISTS "${_path}")
        message(FATAL_ERROR "vault_prefs_xproc: ${_path} does not exist")
    endif()
    file(READ "${_path}" _hex HEX)
    set(${_out} "${_hex}" PARENT_SCOPE)
endfunction()

function(expect_same _path _hex _what)
    read_hex("${_path}" _now)
    if(NOT _now STREQUAL _hex)
        message(FATAL_ERROR "vault_prefs_xproc: ${_path} CHANGED ${_what}")
    endif()
endfunction()

function(expect_contains _path _text)
    if(NOT EXISTS "${_path}")
        message(FATAL_ERROR "vault_prefs_xproc: ${_path} does not exist")
    endif()
    file(READ "${_path}" _got)
    string(FIND "${_got}" "${_text}" _at)
    if(_at EQUAL -1)
        message(FATAL_ERROR "vault_prefs_xproc: ${_path} lacks '${_text}':\n${_got}")
    endif()
endfunction()

function(expect_lacks _path _text)
    file(READ "${_path}" _got)
    string(FIND "${_got}" "${_text}" _at)
    if(NOT _at EQUAL -1)
        message(FATAL_ERROR "vault_prefs_xproc: ${_path} holds '${_text}':\n${_got}")
    endif()
endfunction()

# A group file as another device's qbx (or a newer build) would have left it.
function(write_group _path _group _values)
    file(WRITE "${_path}"
         "{\n    \"format\": 1,\n    \"group\": \"${_group}\",\n    \"values\": {\n${_values}\n    }\n}\n")
endfunction()

set(GROUPS recording mixer-sampler look-and-feel media-browser)

# Every group file's bytes, into <prefix>_<group> variables in the caller.
macro(snapshot _prefix)
    foreach(_g ${GROUPS})
        if(EXISTS "${PREFS}/${_g}.json")
            file(READ "${PREFS}/${_g}.json" ${_prefix}_${_g} HEX)
        else()
            set(${_prefix}_${_g} "ABSENT")
        endif()
    endforeach()
endmacro()

macro(expect_snapshot _prefix _what)
    foreach(_g ${GROUPS})
        if(EXISTS "${PREFS}/${_g}.json")
            file(READ "${PREFS}/${_g}.json" _now HEX)
        else()
            set(_now "ABSENT")
        endif()
        if(NOT _now STREQUAL "${${_prefix}_${_g}}")
            message(FATAL_ERROR "vault_prefs_xproc: ${_g}.json CHANGED ${_what}")
        endif()
    endforeach()
endmacro()

# --- 1. no vault: the INI, and the default --------------------------------
run_pass(p1_ini_only "${CONFIG_A}" "")
if(EXISTS "${VAULT}")
    message(FATAL_ERROR "vault_prefs_xproc: a run with no vault created ${VAULT}")
endif()

# --- 2. first use copies the INI's work-style values, one file per group ---
run_pass(p2_first_use "${CONFIG_A}" "${VAULT}")
expect_contains("${PREFS}/mixer-sampler.json" "\"mixer/soloScope\": \"arrangement\"")
expect_contains("${PREFS}/recording.json" "\"transport/countInBars\": \"2\"")
# QBX-365: a work style, no longer a machine fact.
expect_contains("${PREFS}/recording.json" "\"midi/chaseNoteOns\": \"true\"")
expect_contains("${PREFS}/look-and-feel.json" "\"mouse/wheelSensitivityPercent\": \"150\"")
expect_contains("${PREFS}/media-browser.json" "\"media/searchRecursive\": \"true\"")
foreach(_g ${GROUPS})
    # The machine fact never reaches the vault, and each key sits in its own
    # group's file only.
    expect_lacks("${PREFS}/${_g}.json" "outOffsetMs")
endforeach()
expect_lacks("${PREFS}/recording.json" "soloScope")
read_hex("${VAULT}/.vault/id" _id_hex)
file(READ "${VAULT}/.vault/id" VAULT_ID)
string(STRIP "${VAULT_ID}" VAULT_ID)
expect_contains("${CONFIG_A}/Smaragd/smaragd.ini" "prefsMigrated=${VAULT_ID}")

# --- 3. off: the INI alone, and the vault untouched -----------------------
snapshot(AFTER2)
run_pass(p3_vault_off "${CONFIG_A}" "off")
expect_snapshot(AFTER2 "while the vault was off")

# --- 4. a second start migrates and writes nothing ------------------------
run_pass(p4_ini_step "${CONFIG_A}" "${VAULT}")
expect_snapshot(AFTER2 "on a second start")

# --- 5. another device's group file wins, and is not overwritten ----------
write_group("${PREFS}/mixer-sampler.json" "mixer-sampler"
    "        \"mixer/sections\": 7,\n        \"mixer/soloScope\": \"global\"")
snapshot(BEFORE5)
run_pass(p5_vault_wins "${CONFIG_A}" "${VAULT}")
expect_snapshot(BEFORE5 "when the INI disagreed with the vault")

# --- 5b. first use is not repeated: a deleted group file stays deleted ----
file(REMOVE "${PREFS}/look-and-feel.json")
snapshot(BEFORE5B)
run_pass(p5b_migrated_once "${CONFIG_A}" "${VAULT}")
expect_snapshot(BEFORE5B "on a start after first use")

# --- 6. a second machine copies only into groups with no file -------------
file(REMOVE "${PREFS}/media-browser.json")
file(WRITE "${CONFIG_B}/Smaragd/smaragd.ini"
     "[media]\ncategoryMask=3\n\n[mixer]\nsoloScope=arrangement\n\n[mouse]\nwheelSensitivityPercent=80\n\n[transport]\npreRollBars=3\n")
read_hex("${PREFS}/mixer-sampler.json" _mixer6)
read_hex("${PREFS}/recording.json" _rec6)
run_pass(p6_second_machine "${CONFIG_B}" "${VAULT}")
expect_same("${PREFS}/mixer-sampler.json" "${_mixer6}" "when a second machine bound the vault")
expect_same("${PREFS}/recording.json" "${_rec6}" "when a second machine bound the vault")
expect_contains("${PREFS}/media-browser.json" "\"media/categoryMask\": \"3\"")
expect_lacks("${PREFS}/recording.json" "preRollBars")
expect_contains("${CONFIG_B}/Smaragd/smaragd.ini" "prefsMigrated=${VAULT_ID}")

# --- 7. one write, one group ----------------------------------------------
file(MAKE_DIRECTORY "${OUTDIR}/before")
foreach(_g ${GROUPS})
    file(COPY_FILE "${PREFS}/${_g}.json" "${OUTDIR}/before/${_g}.json")
endforeach()
file(MAKE_DIRECTORY "${OUTDIR}/deliver")
write_group("${OUTDIR}/deliver/look-and-feel.json" "look-and-feel"
    "        \"mouse/wheelSensitivityPercent\": 175,\n        \"ui/theme\": \"system\"")
run_pass(p7_one_group_write "${CONFIG_A}" "${VAULT}")
# The other device's key in the written group survived the write.
expect_contains("${PREFS}/mixer-sampler.json" "\"mixer/sections\": 7")
expect_contains("${PREFS}/mixer-sampler.json" "\"mixer/soloScope\": \"arrangement\"")

# --- 8. conflict copies are not read and not touched ----------------------
write_group("${PREFS}/mixer-sampler.json" "mixer-sampler"
    "        \"mixer/soloScope\": \"global\"")
set(_conflicts
    "mixer-sampler (conflicted copy 2026-12-04 101010).json"
    "mixer-sampler.sync-conflict-20261204-101010-ABCDEFG.json"
    "mixer-sampler (Laptop's conflicted copy 2026-12-04).json")
foreach(_c ${_conflicts})
    write_group("${PREFS}/${_c}" "mixer-sampler"
        "        \"mixer/soloScope\": \"arrangement\"")
endforeach()
read_hex("${PREFS}/mixer-sampler.json" _mixer8)
set(_i 0)
foreach(_c ${_conflicts})
    read_hex("${PREFS}/${_c}" _conf${_i})
    math(EXPR _i "${_i} + 1")
endforeach()
run_pass(p8_conflict_copies "${CONFIG_A}" "${VAULT}")
expect_same("${PREFS}/mixer-sampler.json" "${_mixer8}" "next to its conflict copies")
set(_i 0)
foreach(_c ${_conflicts})
    expect_same("${PREFS}/${_c}" "${_conf${_i}}" "(a conflict copy)")
    math(EXPR _i "${_i} + 1")
endforeach()
foreach(_c ${_conflicts})
    file(REMOVE "${PREFS}/${_c}")
endforeach()

# --- 9. a restore never writes ---------------------------------------------
write_group("${PREFS}/look-and-feel.json" "look-and-feel"
    "        \"plugins/browserFormat\": \"au\"")
write_group("${PREFS}/mixer-sampler.json" "mixer-sampler"
    "        \"mixer/soloScope\": \"per-bus\",\n        \"sampler/defaultView\": \"tape\"")
snapshot(BEFORE9)
run_pass(p9_restore_never_writes "${CONFIG_A}" "${VAULT}")
expect_snapshot(BEFORE9 "when this machine could not offer a stored value")

# --- 10. a test run does not bind the vault the INI names -----------------
snapshot(BEFORE10)
run_pass(p10_test_mode_configured "${CONFIG_A}" "")
expect_snapshot(BEFORE10 "in a test run with a configured vault")

# --- 11. a group file qbx cannot parse is never rewritten ------------------
file(WRITE "${PREFS}/media-browser.json" "{\n    \"format\": 1,\n    \"values\": {\n        \"media/categ")
read_hex("${PREFS}/media-browser.json" _half11)
run_pass(p11_unreadable_kept "${CONFIG_A}" "${VAULT}")
expect_same("${PREFS}/media-browser.json" "${_half11}" "although it could not be parsed")

# --- 12. Options OK writes only what the user changed (QBX-365) -----------
# A solo scope no build knows, as a newer build on another device would leave
# it, and a parseable media-browser.json again after pass 11.
write_group("${PREFS}/mixer-sampler.json" "mixer-sampler"
    "        \"mixer/soloScope\": \"per-bus\"")
write_group("${PREFS}/media-browser.json" "media-browser"
    "        \"media/searchRecursive\": \"true\"")
file(MAKE_DIRECTORY "${OUTDIR}/before12")
foreach(_g ${GROUPS})
    file(COPY_FILE "${PREFS}/${_g}.json" "${OUTDIR}/before12/${_g}.json")
endforeach()
run_pass(p12_options_ok_changed_only "${CONFIG_A}" "${VAULT}")
expect_contains("${PREFS}/mixer-sampler.json" "\"mixer/soloScope\": \"per-bus\"")
expect_contains("${PREFS}/recording.json" "\"audio/autoFadeMs\"")
foreach(_g mixer-sampler look-and-feel media-browser)
    read_hex("${OUTDIR}/before12/${_g}.json" _b12)
    expect_same("${PREFS}/${_g}.json" "${_b12}" "when Options OK changed only a recording control")
endforeach()

message(STATUS "vault_prefs_xproc: all passes held")
