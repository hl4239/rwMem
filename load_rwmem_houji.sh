#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KO="${KO:-${ROOT_DIR}/out/houji-running-gki/rwMemWz.ko}"
REMOTE_KO="${REMOTE_KO:-/data/local/tmp/rwMemWz.ko}"
REMOTE_HELPER="${REMOTE_HELPER:-/data/local/tmp/load_rwmem_houji.sh}"
DEV_NAME="${DEV_NAME:-rwmem_wz}"

die() {
	echo "error: $*" >&2
	exit 1
}

[ -f "${KO}" ] || die "module not found: ${KO}"

local_helper="$(mktemp)"
trap 'rm -f "${local_helper}"' EXIT
cat >"${local_helper}" <<'REMOTE_SCRIPT'
#!/system/bin/sh
set -eu

remote_ko="$1"
dev_name="$2"
dev_path="/dev/${dev_name}"

if ! lsmod | grep -q '^rwMemWz[[:space:]]'; then
	insmod "${remote_ko}" create_device_node=0
fi

major="$(awk -v dev="${dev_name}" '$2 == dev { print $1; exit }' /proc/devices)"
if [ -z "${major}" ]; then
	echo "rwMemWz module is not registered in /proc/devices" >&2
	exit 1
fi

rm -f "${dev_path}"
mknod "${dev_path}" c "${major}" 0
chmod 666 "${dev_path}"
true < "${dev_path}"
ls -lZ "${dev_path}"
REMOTE_SCRIPT

adb get-state >/dev/null
adb push "${KO}" "${REMOTE_KO}" >/dev/null
adb push "${local_helper}" "${REMOTE_HELPER}" >/dev/null
adb shell chmod 755 "${REMOTE_HELPER}" >/dev/null
adb shell "su -c 'sh ${REMOTE_HELPER} ${REMOTE_KO} ${DEV_NAME}'"
