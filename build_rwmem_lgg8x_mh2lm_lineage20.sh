#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${SRC_DIR:-${ROOT_DIR}/rwMem}"
OUT_BASE="${OUT_BASE:-${ROOT_DIR}/out/lgg8x-mh2lm-lineage20}"
BUILD_DIR="${OUT_BASE}/build"

ANDROID_ROOT="${ANDROID_ROOT:-/home/helon/android}"
KERNEL_DIR="${KERNEL_DIR:-${ANDROID_ROOT}/kernel/lge/sm8150}"
KERNEL_OUT="${KERNEL_OUT:-${ANDROID_ROOT}/out/mh2lm-lineage20/obj/KERNEL_OBJ}"
CLANG_BIN_DIR="${CLANG_BIN_DIR:-${ANDROID_ROOT}/prebuilts-master/clang/host/linux-x86/clang-r383902/bin}"
GCC_BIN_DIR="${GCC_BIN_DIR:-${ANDROID_ROOT}/prebuilts/gcc/linux-x86/aarch64/aarch64-linux-android-4.9/bin}"
JOBS="${JOBS:-$(nproc)}"

export ARCH="${ARCH:-arm64}"
export LLVM="${LLVM:-1}"
export LLVM_IAS="${LLVM_IAS:-0}"
export CLANG_TRIPLE="${CLANG_TRIPLE:-aarch64-linux-gnu-}"
export CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-androidkernel-}"
export DTC_EXT="${DTC_EXT:-/usr/bin/dtc}"
unset TMP TEMP
export TMPDIR="${TMPDIR:-/tmp}"

die() {
	echo "error: $*" >&2
	exit 1
}

prepare_build_dir() {
	mkdir -p "${BUILD_DIR}" "${OUT_BASE}"
	case "${BUILD_DIR}" in
		"${ROOT_DIR}"/out/*) ;;
		*) die "refusing to prepare unexpected build dir: ${BUILD_DIR}" ;;
	esac

	local item
	for item in Makefile sys.c sys.h api_proxy.h phy_mem.h ver_control.h include; do
		rm -rf "${BUILD_DIR}/${item}"
		ln -s "${SRC_DIR}/${item}" "${BUILD_DIR}/${item}"
	done
}

build_module() {
	[ -f "${KERNEL_DIR}/Makefile" ] || die "kernel Makefile not found: ${KERNEL_DIR}"
	[ -d "${KERNEL_OUT}" ] || die "kernel output directory not found: ${KERNEL_OUT}"
	[ -x "${CLANG_BIN_DIR}/clang" ] || die "clang not found: ${CLANG_BIN_DIR}/clang"
	[ -d "${GCC_BIN_DIR}" ] || die "gcc bin directory not found: ${GCC_BIN_DIR}"
	export PATH="${CLANG_BIN_DIR}:${GCC_BIN_DIR}:${PATH}"

	make -j"${JOBS}" -C "${KERNEL_DIR}" \
		O="${KERNEL_OUT}" \
		M="${BUILD_DIR}" \
		ARCH="${ARCH}" \
		LLVM="${LLVM}" \
		LLVM_IAS="${LLVM_IAS}" \
		CLANG_TRIPLE="${CLANG_TRIPLE}" \
		CROSS_COMPILE="${CROSS_COMPILE}" \
		DTC_EXT="${DTC_EXT}" \
		modules

	install -m 0644 "${BUILD_DIR}/rwMemWz.ko" "${OUT_BASE}/rwMemWz.ko"
	modinfo "${OUT_BASE}/rwMemWz.ko"
}

prepare_build_dir
build_module
