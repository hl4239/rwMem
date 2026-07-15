#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${ROOT_DIR}/rwMem"
OUT_BASE="${OUT_BASE:-${ROOT_DIR}/out/kernelsu-next}"
BUILD_DIR="${OUT_BASE}/build"

ANDROID_ROOT="${ANDROID_ROOT:-/home/helon/android}"
KERNEL_DIR="${KERNEL_DIR:-${ANDROID_ROOT}/kernel/lge/sm8150}"
KERNEL_OUT="${KERNEL_OUT:-${ANDROID_ROOT}/out/mh2lm-lineage20-kernelsu-next/obj/KERNEL_OBJ}"

CLANG_BIN="${ANDROID_ROOT}/prebuilts-master/clang/host/linux-x86/clang-r383902/bin"
GCC_BIN="${ANDROID_ROOT}/prebuilts/gcc/linux-x86/aarch64/aarch64-linux-android-4.9/bin"

export PATH="${CLANG_BIN}:${GCC_BIN}:${PATH}"
export ARCH=arm64
export LLVM=1
export LLVM_IAS=0
export CLANG_TRIPLE=aarch64-linux-gnu-
export CROSS_COMPILE=aarch64-linux-androidkernel-
unset TMP TEMP
export TMPDIR="${TMPDIR:-/tmp}"

mkdir -p "${BUILD_DIR}"

case "${BUILD_DIR}" in
	"${ROOT_DIR}"/out/*) ;;
	*) echo "Refusing to prepare unexpected build dir: ${BUILD_DIR}" >&2; exit 1 ;;
esac

for item in Makefile sys.c sys.h api_proxy.h phy_mem.h ver_control.h include; do
	rm -rf "${BUILD_DIR}/${item}"
	ln -s "${SRC_DIR}/${item}" "${BUILD_DIR}/${item}"
done

make -C "${KERNEL_DIR}" \
	O="${KERNEL_OUT}" \
	M="${BUILD_DIR}" \
	ARCH=arm64 \
	LLVM=1 \
	LLVM_IAS=0 \
	CLANG_TRIPLE=aarch64-linux-gnu- \
	CROSS_COMPILE=aarch64-linux-androidkernel- \
	DTC_EXT=/usr/bin/dtc \
	modules

install -m 0644 "${BUILD_DIR}/rwMemWz.ko" "${OUT_BASE}/rwMemWz.ko"
modinfo "${OUT_BASE}/rwMemWz.ko"
