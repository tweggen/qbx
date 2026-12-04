# Driver for qxa.vault_xproc (plan 59 V0, QBX-356).
#
# The vault's promises are about STARTS: a second start keeps `.vault/id` byte
# for byte and writes nothing; a folder the INI names is opened at startup and
# never recreated when it has gone missing; SMARAGD_VAULT_DIR beats the INI,
# and `off` beats both. A .qxa case is one process, so this runs the passes in
# tests/cases/vault_xproc/ in order, as separate processes over ONE output
# directory and ONE private smaragd.ini, setting or unsetting
# SMARAGD_VAULT_DIR per pass and checking the files on disk between passes.
# The passes assert SVault's own view (assert-vault); this script asserts the
# bytes, which no in-process check can vouch for.
#
# Invoked as:
#   cmake -DRUNNER=<smaragd exe> -DCASEDIR=<tests/cases/vault_xproc>
#         -DOUTDIR=<dir> -DWORKDIR=<tests/cases> -P run_vault_xproc.cmake
#
# Everything starts from a clean OUTDIR, the INI included: SMARAGD_CONFIG_DIR
# is pointed INTO it, so no run inherits a vault/path from the last one and
# no pass can reach the developer's real settings.

foreach(_var RUNNER CASEDIR OUTDIR WORKDIR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "run_vault_xproc.cmake: -D${_var}= is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUTDIR}")
file(MAKE_DIRECTORY "${OUTDIR}")
set(ENV{SMARAGD_CONFIG_DIR} "${OUTDIR}/config")

set(ADOPT_ID  "3f2504e0-4f89-41d3-9a0c-0305e82c3301")
set(ADOPT2_ID "6ba7b810-9dad-11d1-80b4-00c04fd430c8")

# A pass: one process, SMARAGD_VAULT_DIR set to `_vault` or, when that is
# empty, UNSET (a developer's shell may have it set).
function(run_pass _case _vault)
    if(_vault STREQUAL "")
        set(_env "${CMAKE_COMMAND}" -E env --unset=SMARAGD_VAULT_DIR)
    else()
        set(_env "${CMAKE_COMMAND}" -E env "SMARAGD_VAULT_DIR=${_vault}")
    endif()
    message(STATUS "vault_xproc: ${_case} (SMARAGD_VAULT_DIR=${_vault})")
    execute_process(
        COMMAND ${_env} "${RUNNER}" --test-case "${CASEDIR}/${_case}.qxa"
                --test-output-dir "${OUTDIR}"
        WORKING_DIRECTORY "${WORKDIR}"
        RESULT_VARIABLE _rc
    )
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "vault_xproc: ${_case} exited with ${_rc}")
    endif()
endfunction()

function(read_hex _path _out)
    if(NOT EXISTS "${_path}")
        message(FATAL_ERROR "vault_xproc: ${_path} does not exist")
    endif()
    file(READ "${_path}" _hex HEX)
    set(${_out} "${_hex}" PARENT_SCOPE)
endfunction()

function(expect_same _path _hex _what)
    read_hex("${_path}" _now)
    if(NOT _now STREQUAL _hex)
        message(FATAL_ERROR "vault_xproc: ${_path} CHANGED ${_what}")
    endif()
endfunction()

function(expect_content _path _text)
    if(NOT EXISTS "${_path}")
        message(FATAL_ERROR "vault_xproc: ${_path} does not exist")
    endif()
    file(READ "${_path}" _got)
    if(NOT _got STREQUAL _text)
        message(FATAL_ERROR "vault_xproc: ${_path} holds '${_got}', expected '${_text}'")
    endif()
endfunction()

set(ENV_VAULT "${OUTDIR}/env-vault")

# --- 1. created where SMARAGD_VAULT_DIR says (acceptance 2) ----------------
run_pass(p1_env_create "${ENV_VAULT}")
file(READ "${ENV_VAULT}/.vault/id" _id1)
if(NOT _id1 MATCHES "^[0-9a-f]+-[0-9a-f]+-4[0-9a-f]+-[89ab][0-9a-f]+-[0-9a-f]+\n$")
    message(FATAL_ERROR "vault_xproc: .vault/id is not a random UUID: '${_id1}'")
endif()
expect_content("${ENV_VAULT}/.vault/format" "1\n")
read_hex("${ENV_VAULT}/.vault/id" ID1_HEX)

# --- 2. a second start keeps the id byte for byte --------------------------
run_pass(p2_env_reopen "${ENV_VAULT}")
expect_same("${ENV_VAULT}/.vault/id" "${ID1_HEX}" "on a second start")

# --- 3. an existing id is adopted as is (acceptance 3) ---------------------
file(WRITE "${OUTDIR}/adopt/.vault/id" "${ADOPT_ID}\n")
read_hex("${OUTDIR}/adopt/.vault/id" ADOPT_HEX)
run_pass(p3_env_adopt "${OUTDIR}/adopt")
expect_same("${OUTDIR}/adopt/.vault/id" "${ADOPT_HEX}" "when adopted")
expect_content("${OUTDIR}/adopt/.vault/format" "1\n")

# --- 4/5. the user's choice goes into the INI and is opened at startup -----
file(WRITE "${OUTDIR}/adopt2/.vault/id" "${ADOPT2_ID}\n")
file(WRITE "${OUTDIR}/adopt2/.vault/format" "1\n")
read_hex("${OUTDIR}/adopt2/.vault/id" ADOPT2_HEX)
run_pass(p4_choose_adopt "")
file(WRITE "${OUTDIR}/afile" "not a folder\n")
run_pass(p5_settings_reopen "")
expect_same("${OUTDIR}/adopt2/.vault/id" "${ADOPT2_HEX}" "when chosen and reopened")

# --- 6. the environment wins over the INI ----------------------------------
run_pass(p6_env_wins "${ENV_VAULT}")
expect_same("${ENV_VAULT}/.vault/id" "${ID1_HEX}" "when the env won over the INI")

# --- 7. off disables it, and creates nothing -------------------------------
run_pass(p7_env_off "off")
foreach(_never "${WORKDIR}/off" "${OUTDIR}/off" "${OUTDIR}/off-choice")
    if(EXISTS "${_never}")
        message(FATAL_ERROR "vault_xproc: SMARAGD_VAULT_DIR=off created ${_never}")
    endif()
endforeach()

# --- 8/9. a configured folder that went missing is not recreated -----------
run_pass(p8_choose_new "")
# Forget (in pass 8) touched no file of the vault it forgot.
expect_same("${OUTDIR}/adopt2/.vault/id" "${ADOPT2_HEX}" "when forgotten")
expect_content("${OUTDIR}/adopt2/.vault/format" "1\n")
if(NOT EXISTS "${OUTDIR}/gone/.vault/id")
    message(FATAL_ERROR "vault_xproc: the chosen folder got no .vault/id")
endif()
file(REMOVE_RECURSE "${OUTDIR}/gone")
run_pass(p9_missing_not_recreated "")
if(EXISTS "${OUTDIR}/gone")
    message(FATAL_ERROR "vault_xproc: the missing vault folder was RECREATED")
endif()
# Neither did pass 9's forget of the missing one.
expect_same("${OUTDIR}/adopt2/.vault/id" "${ADOPT2_HEX}" "after the last forget")

message(STATUS "vault_xproc: all passes held")
