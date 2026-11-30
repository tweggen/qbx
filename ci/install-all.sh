#!/usr/bin/env bash
#
# This is for building the entire suite during development.
# It builds everything in the respective repos as they are living side by
# side on hard drive.
# For deployment, look into the nassau-suite.
#
# Stops at the first repo whose pull, build or install fails, and names it.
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
trap '[ "$BASH_SUBSHELL" -eq 0 ] && { echo "install-all: FAILED in $current" >&2; trap - ERR; }' ERR

# Runs one command in one repo. Not called from a conditional (no `||`,
# `&&` or `if` around it), so set -e still applies inside.
in_repo() {
	current="$1"
	shift
	echo "==> $current: $*"
	( cd "$QBX_PARENT/$current" && "$@" )
}

# nassau-dsp and nassau-digital before qbx and the plugins: nassau-digital and
# nassau-analogue build against nassau-dsp, and qbx against nassau-digital.
for i in nassau-plugin-sdk nassau-dsp nassau-digital qbx
do
	in_repo "$i" git pull
	in_repo "$i" ./ci/build.sh
done

for i in nassau-analogue nassau-bloom nassau-eq nassau-mangrove2 nassau-zermatt
do
	in_repo "$i" git pull
	in_repo "$i" ./ci/build.sh
	in_repo "$i" ./ci/install.sh
done

echo "install-all: done"
