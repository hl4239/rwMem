#!/bin/sh

set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
cd "${SCRIPT_DIR}"

if [ -z "${NDK_BUILD:-}" ]; then
	echo "Please set NDK_BUILD to your ndk-build executable path."
	exit 1
fi

"${NDK_BUILD}" clean
"${NDK_BUILD}" V=1

if [ -f "${SCRIPT_DIR}/libs/arm64-v8a/lib5" ]; then
	cp -f "${SCRIPT_DIR}/libs/arm64-v8a/lib5" \
		"${SCRIPT_DIR}/libs/arm64-v8a/lib5.so"
fi
