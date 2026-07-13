#!/system/bin/sh
set -eu

case "$0" in
	*/*) SCRIPT_DIR="${0%/*}" ;;
	*) SCRIPT_DIR="." ;;
esac

KO_PATH="${1:-${SCRIPT_DIR}/rwMem.ko}"
DEV_NAME="${DEV_NAME:-rwmem}"
DEV_PATH="/dev/${DEV_NAME}"
MODULE_NAME="${MODULE_NAME:-rwMem}"

if [ "$(id -u)" != "0" ]; then
	echo "error: run this script as root, for example: su -c 'sh $0'" >&2
	exit 1
fi

if [ ! -f "${KO_PATH}" ]; then
	echo "error: module not found: ${KO_PATH}" >&2
	exit 1
fi

if ! lsmod | grep -q "^${MODULE_NAME}[[:space:]]"; then
	insmod "${KO_PATH}" create_device_node=0
fi

major="$(awk -v dev="${DEV_NAME}" '$2 == dev { print $1; exit }' /proc/devices)"
if [ -z "${major}" ]; then
	echo "error: ${DEV_NAME} is not registered in /proc/devices" >&2
	exit 1
fi

rm -f "${DEV_PATH}" /dev/rwMem
mknod "${DEV_PATH}" c "${major}" 0
chmod 666 "${DEV_PATH}"

if ! true < "${DEV_PATH}"; then
	echo "error: ${DEV_PATH} exists but cannot be opened" >&2
	exit 1
fi

ls -lZ "${DEV_PATH}" 2>/dev/null || ls -l "${DEV_PATH}"
echo "rwMem ready: ${DEV_PATH} major=${major}"
