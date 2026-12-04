# Driver for qxa.vault_index_xproc (plan 59 V1, QBX-357).
#
# The index's promises reach across starts and into the bytes on disk, which
# no in-process assertion can vouch for:
#   - every hash in the index file is the SHA-256 of the file's bytes, as
#     CMake's own file(SHA256) computes it -- an independent implementation
#     (AC1);
#   - a scan without tagging leaves the vault's file tree exactly as the case
#     wrote it plus `.vault/id` and `.vault/format`, and the index is under
#     SMARAGD_VAULT_INDEX_DIR, never in the vault (AC6);
#   - a second start rehashes only the renamed and the changed file (AC3), and
#     the renamed one keeps its hash (AC2);
#   - a deleted index is rebuilt to the same hashes (plan 59 3.5).
#
# Invoked as:
#   cmake -DRUNNER=<smaragd exe> -DCASEDIR=<tests/cases/vault_index_xproc>
#         -DOUTDIR=<dir> -DWORKDIR=<tests/cases> -P run_vault_index_xproc.cmake
#
# Everything starts from a clean OUTDIR. The INI (SMARAGD_CONFIG_DIR), the
# vault (SMARAGD_VAULT_DIR) and the index (SMARAGD_VAULT_INDEX_DIR) all live
# inside it, so no pass can reach the developer's own.

foreach(_var RUNNER CASEDIR OUTDIR WORKDIR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "run_vault_index_xproc.cmake: -D${_var}= is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUTDIR}")
file(MAKE_DIRECTORY "${OUTDIR}")
set(VAULT "${OUTDIR}/vault")
set(INDEX "${OUTDIR}/index")
set(ENV{SMARAGD_CONFIG_DIR} "${OUTDIR}/config")
set(ENV{SMARAGD_VAULT_DIR} "${VAULT}")
set(ENV{SMARAGD_VAULT_INDEX_DIR} "${INDEX}")

function(fail _msg)
    message(FATAL_ERROR "vault_index_xproc: ${_msg}")
endfunction()

function(run_pass _case)
    message(STATUS "vault_index_xproc: ${_case}")
    execute_process(
        COMMAND "${RUNNER}" --test-case "${CASEDIR}/${_case}.qxa"
                --test-output-dir "${OUTDIR}"
        WORKING_DIRECTORY "${WORKDIR}"
        RESULT_VARIABLE _rc
    )
    if(NOT _rc EQUAL 0)
        fail("${_case} exited with ${_rc}")
    endif()
endfunction()

# AC6: the vault holds exactly `_expected` (relative paths) and the skeleton.
function(expect_tree _expected)
    file(GLOB_RECURSE _all LIST_DIRECTORIES false RELATIVE "${VAULT}" "${VAULT}/*")
    list(SORT _all)
    set(_want ${_expected} ".vault/id" ".vault/format")
    list(SORT _want)
    if(NOT "${_all}" STREQUAL "${_want}")
        fail("the vault holds\n  ${_all}\nexpected exactly\n  ${_want}")
    endif()
endfunction()

# AC1: the index file's entries are exactly `_expected`, each with the hash
# file(SHA256) computes. Sets <path-with-slashes-replaced>_HASH in the caller.
function(check_index _expected)
    file(READ "${VAULT}/.vault/id" _id)
    string(STRIP "${_id}" _id)
    set(_file "${INDEX}/${_id}/index")
    if(NOT EXISTS "${_file}")
        fail("no index at ${_file}")
    endif()
    file(GLOB_RECURSE _stray LIST_DIRECTORIES false "${VAULT}/*index*")
    if(_stray)
        fail("an index-like file is in the vault: ${_stray}")
    endif()
    file(READ "${_file}" _json)
    string(JSON _vid GET "${_json}" vault)
    if(NOT _vid STREQUAL _id)
        fail("the index names vault '${_vid}', expected '${_id}'")
    endif()
    string(JSON _n LENGTH "${_json}" files)
    set(_paths "")
    math(EXPR _last "${_n} - 1")
    foreach(_i RANGE 0 ${_last})
        string(JSON _p GET "${_json}" files ${_i} path)
        string(JSON _h GET "${_json}" files ${_i} hash)
        if(NOT EXISTS "${VAULT}/${_p}")
            fail("the index lists '${_p}', which is not in the vault")
        endif()
        file(SHA256 "${VAULT}/${_p}" _ref)
        if(NOT _h STREQUAL "sha256:${_ref}")
            fail("'${_p}': the index says ${_h}, file(SHA256) says sha256:${_ref}")
        endif()
        list(APPEND _paths "${_p}")
        string(MAKE_C_IDENTIFIER "${_p}" _key)
        set(${_key}_HASH "${_h}" PARENT_SCOPE)
    endforeach()
    list(SORT _paths)
    set(_want ${_expected})
    list(SORT _want)
    if(NOT "${_paths}" STREQUAL "${_want}")
        fail("the index lists\n  ${_paths}\nexpected\n  ${_want}")
    endif()
    message(STATUS "vault_index_xproc: ${_n} index entries match file(SHA256)")
endfunction()

set(FILES1
    "Drums/kick.wav" "Drums/snare.wav" "Tones/a440.wav" "Tones/a880.wav"
    "Noise/noise.wav" "Docs/notes.txt" "Dup/kick.wav")

# --- 1. generate, scan, compare --------------------------------------------
run_pass(p1_build)
expect_tree("${FILES1}")
check_index("${FILES1}")
set(SNARE_HASH "${Drums_snare_wav_HASH}")
set(A880_HASH "${Tones_a880_wav_HASH}")
if(NOT Drums_kick_wav_HASH STREQUAL Dup_kick_wav_HASH)
    fail("the two identical kicks have different hashes")
endif()

# --- 2. outside qbx: a rename and a change; a second start -----------------
file(RENAME "${VAULT}/Drums/snare.wav" "${VAULT}/Drums/Snare 2.wav")
file(APPEND "${VAULT}/Tones/a880.wav" "appended outside qbx")
set(FILES2
    "Drums/kick.wav" "Drums/Snare 2.wav" "Tones/a440.wav" "Tones/a880.wav"
    "Noise/noise.wav" "Docs/notes.txt" "Dup/kick.wav")
run_pass(p2_restart)
expect_tree("${FILES2}")
check_index("${FILES2}")
if(NOT Drums_Snare_2_wav_HASH STREQUAL SNARE_HASH)
    fail("the renamed snare's hash ${Drums_Snare_2_wav_HASH} is not its old ${SNARE_HASH}")
endif()
if(Tones_a880_wav_HASH STREQUAL A880_HASH)
    fail("the changed a880 kept its old hash")
endif()

# --- 3. the index deleted: rebuilt to the same hashes ----------------------
set(_before "${Drums_kick_wav_HASH};${Drums_Snare_2_wav_HASH};${Tones_a880_wav_HASH}")
file(REMOVE_RECURSE "${INDEX}")
run_pass(p3_rebuilt)
expect_tree("${FILES2}")
check_index("${FILES2}")
set(_after "${Drums_kick_wav_HASH};${Drums_Snare_2_wav_HASH};${Tones_a880_wav_HASH}")
if(NOT _before STREQUAL _after)
    fail("the rebuilt index differs: ${_after} vs ${_before}")
endif()

message(STATUS "vault_index_xproc: all passes held")
