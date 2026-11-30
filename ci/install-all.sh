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

# vcpkg lives beside the repos, in ../vcpkg, unless the caller says otherwise.
# (This used to be "$ROOT/vcpkg", a vcpkg INSIDE the qbx checkout, which does
# not exist, so every ci/build.sh below reported vcpkg as missing.)
VCPKG_ROOT="${VCPKG_ROOT:-$(cd "$QBX_PARENT" && pwd)/vcpkg}"
export VCPKG_ROOT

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
