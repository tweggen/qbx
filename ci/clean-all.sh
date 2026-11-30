#!/usr/bin/env bash
#
# Cleans every repo of the suite that lives beside this one on the hard drive,
# the counterpart of ci/install-all.sh. Stops at the first repo that fails.
#

set -Eeuo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

export QBX_PARENT="${QBX_PARENT:-$ROOT/..}"

# Keep a VCPKG_ROOT the caller already has. Without one, use a vcpkg checkout
# beside the repos or inside this one, if there is one; otherwise leave it
# unset, and _env.sh's detect_vcpkg searches ~/vcpkg, /c/vcpkg and PATH. This
# used to assign "$ROOT/vcpkg" unconditionally, which overwrote the caller's
# own VCPKG_ROOT with a directory that usually does not exist, so every
# ci/build.sh below reported vcpkg as missing.
if [ -z "${VCPKG_ROOT:-}" ]; then
	for cand in "$QBX_PARENT/vcpkg" "$ROOT/vcpkg"; do
		if [ -f "$cand/scripts/buildsystems/vcpkg.cmake" ]; then
			VCPKG_ROOT="$cand"
			break
		fi
	done
fi
if [ -n "${VCPKG_ROOT:-}" ]; then export VCPKG_ROOT; fi

current=""
trap '[ "$BASH_SUBSHELL" -eq 0 ] && { echo "clean-all: FAILED in $current" >&2; trap - ERR; }' ERR

# Runs one command in one repo. Not called from a conditional (no `||`,
# `&&` or `if` around it), so set -e still applies inside.
in_repo() {
	current="$1"
	shift
	echo "==> $current: $*"
	( cd "$QBX_PARENT/$current" && "$@" )
}

for i in nassau-plugin-sdk nassau-dsp nassau-digital qbx
do
	in_repo "$i" ./ci/clean.sh
done

for i in nassau-analogue nassau-bloom nassau-eq nassau-mangrove2 nassau-zermatt
do
	in_repo "$i" ./ci/clean.sh
done

echo "clean-all: done"
