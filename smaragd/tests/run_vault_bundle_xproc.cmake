# Driver for qxa.vault_bundle_xproc (plan 59 V3, QBX-360, AC3).
#
# "An export bundle opens and renders identically with the vault disabled."
# The vault's `off` is read at startup (SMARAGD_VAULT_DIR=off), so the claim
# spans two processes over ONE output directory:
#
#   p1_export   (SMARAGD_VAULT_DIR=<OUTDIR>/vault) builds a project on vault
#               items and outside files, renders it (bundle_ref.wav) and
#               exports the bundle to <OUTDIR>/bundle/;
#   p2_open_off (SMARAGD_VAULT_DIR=off) opens the bundle, which must resolve
#               every reference from its own media/, and renders it; the
#               render is compared with p1's by assert-file-identical, and
#               again here.
#
# The passes live in tests/cases/vault_bundle_xproc/, outside the glob, so
# pass 2 is never registered as a case of its own.
#
# Invoked as:
#   cmake -DRUNNER=<smaragd exe> -DCASEDIR=<tests/cases/vault_bundle_xproc>
#         -DOUTDIR=<dir> -DWORKDIR=<tests/cases> -P run_vault_bundle_xproc.cmake

foreach(_var RUNNER CASEDIR OUTDIR WORKDIR)
    if(NOT DEFINED ${_var})
        message(FATAL_ERROR "run_vault_bundle_xproc.cmake: -D${_var}= is required")
    endif()
endforeach()

file(REMOVE_RECURSE "${OUTDIR}")
file(MAKE_DIRECTORY "${OUTDIR}")
file(MAKE_DIRECTORY "${OUTDIR}/vault")
set(ENV{SMARAGD_CONFIG_DIR} "${OUTDIR}/config")
set(ENV{SMARAGD_VAULT_INDEX_DIR} "${OUTDIR}/index")

function(run_pass _case _vault)
    message(STATUS "vault_bundle_xproc: ${_case} (SMARAGD_VAULT_DIR=${_vault})")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "SMARAGD_VAULT_DIR=${_vault}"
                "${RUNNER}" --test-case "${CASEDIR}/${_case}.qxa"
                --test-output-dir "${OUTDIR}"
        WORKING_DIRECTORY "${WORKDIR}"
        RESULT_VARIABLE _rc
    )
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "vault_bundle_xproc: ${_case} exited with ${_rc}")
    endif()
endfunction()

run_pass(p1_export "${OUTDIR}/vault")
if(NOT EXISTS "${OUTDIR}/bundle/song.qxp")
    message(FATAL_ERROR "vault_bundle_xproc: pass 1 wrote no bundle")
endif()
run_pass(p2_open_off "off")

# Belt and braces: pass 2 compared these already.
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E compare_files
            "${OUTDIR}/bundle_ref.wav" "${OUTDIR}/bundle_off.wav"
    RESULT_VARIABLE _cmp
)
if(NOT _cmp EQUAL 0)
    message(FATAL_ERROR "vault_bundle_xproc: bundle_ref.wav and bundle_off.wav differ")
endif()
message(STATUS "vault_bundle_xproc: the bundle renders the same with the vault off")
