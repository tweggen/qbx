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
#   - a deleted index is rebuilt to the same hashes (plan 59 3.5);
#   - a stray sidecar is merged into the one written beside the item tagged
#     and removed, and no user file changes byte-wise (QBX-367).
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

# --- 4. a stray sidecar merged when the item is tagged (QBX-367) ----------
# Every user file's bytes, before: only sidecars may move (plan 59 inv. 2).
set(_bytes_before "")
foreach(_p IN LISTS FILES2)
    file(SHA256 "${VAULT}/${_p}" _h)
    list(APPEND _bytes_before "${_p}=${_h}")
endforeach()
# A sidecar whose own file never existed, naming the kick: a stray.
file(SIZE "${VAULT}/Drums/kick.wav" _kick_size)
file(MAKE_DIRECTORY "${VAULT}/Elsewhere")
file(WRITE "${VAULT}/Elsewhere/gone kick.wav.qbxv"
    "{\"format\": 1, \"hash\": \"${Drums_kick_wav_HASH}\", \"size\": ${_kick_size}, "
    "\"tags\": [\"old\", \"dusty\"], \"note\": \"old note\", "
    "\"added\": \"2026-01-01T00:00:00Z\"}\n")
run_pass(p4_stray)
# One sidecar, beside the file tagged; the stray gone; none beside Dup/kick.wav.
expect_tree("${FILES2};Drums/kick.wav.qbxv")
check_index("${FILES2}")
set(_bytes_after "")
foreach(_p IN LISTS FILES2)
    file(SHA256 "${VAULT}/${_p}" _h)
    list(APPEND _bytes_after "${_p}=${_h}")
endforeach()
if(NOT _bytes_before STREQUAL _bytes_after)
    fail("a user file changed:\n  ${_bytes_after}\nwas\n  ${_bytes_before}")
endif()
# The merged content: the union of the tags, both notes (the new first), the
# stray's earlier `added`, the item's hash.
file(READ "${VAULT}/Drums/kick.wav.qbxv" _sc)
string(JSON _h GET "${_sc}" hash)
string(JSON _note GET "${_sc}" note)
string(JSON _added GET "${_sc}" added)
string(JSON _nt LENGTH "${_sc}" tags)
set(_tags "")
math(EXPR _last "${_nt} - 1")
foreach(_i RANGE 0 ${_last})
    string(JSON _t GET "${_sc}" tags ${_i})
    list(APPEND _tags "${_t}")
endforeach()
if(NOT _h STREQUAL Drums_kick_wav_HASH)
    fail("the merged sidecar names ${_h}, not the kick's ${Drums_kick_wav_HASH}")
endif()
if(NOT "${_tags}" STREQUAL "dusty;fresh;old")
    fail("the merged sidecar's tags are '${_tags}', expected 'dusty;fresh;old'")
endif()
if(NOT _note STREQUAL "new note\n\nold note")
    fail("the merged sidecar's note is '${_note}', expected both notes, the new first")
endif()
if(NOT _added STREQUAL "2026-01-01T00:00:00Z")
    fail("the merged sidecar's added is '${_added}', expected the stray's earlier one")
endif()

message(STATUS "vault_index_xproc: all passes held")
