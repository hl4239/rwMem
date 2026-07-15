#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${ROOT_DIR}/rwMem"
TARGET_DEVICE="${TARGET_DEVICE:-houji}"
OUT_BASE="${OUT_BASE:-${ROOT_DIR}/out/xiaomi14-${TARGET_DEVICE}}"
BUILD_DIR="${OUT_BASE}/build"

XIAOMI_ROOT="${XIAOMI_ROOT:-/home/helon/xiaomi14_android}"
KERNEL_REPO="${KERNEL_REPO:-https://github.com/MiCode/Xiaomi_Kernel_OpenSource.git}"
KERNEL_BRANCH="${KERNEL_BRANCH:-shennong-u-oss}"
KERNEL_DIR="${KERNEL_DIR:-${XIAOMI_ROOT}}"
KERNEL_OUT="${KERNEL_OUT:-${OUT_BASE}/kernel-out}"
CLANG_VERSION="${CLANG_VERSION:-r487747c}"
KBUILD_TOOLS_BIN="${KBUILD_TOOLS_BIN:-${XIAOMI_ROOT}/prebuilts/kernel-build-tools/linux_musl-x86/bin}"

export ARCH="${ARCH:-arm64}"
export SUBARCH="${SUBARCH:-arm64}"
export LLVM="${LLVM:-1}"
export LLVM_IAS="${LLVM_IAS:-1}"
export CLANG_TRIPLE="${CLANG_TRIPLE:-aarch64-linux-gnu-}"
export CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-android31-}"
export DTC_EXT="${DTC_EXT:-/usr/bin/dtc}"
unset TMP TEMP
export TMPDIR="${TMPDIR:-/tmp}"

die() {
	echo "error: $*" >&2
	exit 1
}

ensure_kernel_tree() {
	mkdir -p "$(dirname "${XIAOMI_ROOT}")"

	if [ ! -e "${XIAOMI_ROOT}" ] || [ -z "$(find "${XIAOMI_ROOT}" -mindepth 1 -maxdepth 1 -print -quit 2>/dev/null)" ]; then
		rm -rf "${XIAOMI_ROOT}"
		git clone --depth=1 --branch "${KERNEL_BRANCH}" "${KERNEL_REPO}" "${XIAOMI_ROOT}"
	fi

	[ -d "${XIAOMI_ROOT}/.git" ] || die "${XIAOMI_ROOT} is not a git checkout of ${KERNEL_REPO}"

	local origin_url
	origin_url="$(git -C "${XIAOMI_ROOT}" remote get-url origin 2>/dev/null || true)"
	case "${origin_url}" in
		*"MiCode/Xiaomi_Kernel_OpenSource"*|*"${KERNEL_REPO}"*) ;;
		*) die "${XIAOMI_ROOT} origin is '${origin_url}', expected ${KERNEL_REPO}" ;;
	esac

	if ! git -C "${XIAOMI_ROOT}" rev-parse --verify --quiet "${KERNEL_BRANCH}" >/dev/null &&
	   ! git -C "${XIAOMI_ROOT}" rev-parse --verify --quiet "origin/${KERNEL_BRANCH}" >/dev/null; then
		die "${XIAOMI_ROOT} does not contain branch ${KERNEL_BRANCH}"
	fi
}

prepend_toolchain_path() {
	local clang_bin
	clang_bin="$(find "${XIAOMI_ROOT}" -path '*/prebuilts/clang/host/linux-x86/*/bin/clang' -type f 2>/dev/null | sort -V | tail -n 1)"
	if [ -z "${clang_bin}" ]; then
		local clang_archive
		local clang_dir
		clang_archive="${OUT_BASE}/clang-${CLANG_VERSION}.tar.gz"
		clang_dir="${XIAOMI_ROOT}/prebuilts/clang/host/linux-x86/clang-${CLANG_VERSION}"
		mkdir -p "${OUT_BASE}" "$(dirname "${clang_dir}")"
		echo "Android kernel clang ${CLANG_VERSION} not found; downloading official prebuilt..."
		curl -fL --retry 3 \
			-o "${clang_archive}" \
			"https://android.googlesource.com/platform/prebuilts/clang/host/linux-x86/+archive/refs/heads/android14-release/clang-${CLANG_VERSION}.tar.gz"
		rm -rf "${clang_dir}"
		mkdir -p "${clang_dir}"
		tar -xzf "${clang_archive}" -C "${clang_dir}"
		clang_bin="${clang_dir}/bin/clang"
	fi
	[ -x "${clang_bin}" ] || die "no executable Android kernel clang prebuilt found under ${XIAOMI_ROOT}; install/sync kernel prebuilts instead of using the NDK"

	local clang_dir
	clang_dir="$(dirname "${clang_bin}")"
	[ -x "${KBUILD_TOOLS_BIN}/pahole" ] || die "Android kernel pahole not found: ${KBUILD_TOOLS_BIN}/pahole"
	PATH="${clang_dir}:${KBUILD_TOOLS_BIN}:${PATH}"
	export PAHOLE="${PAHOLE:-${KBUILD_TOOLS_BIN}/pahole}"

	export PATH
}

prepare_rwmem_build_dir() {
	mkdir -p "${BUILD_DIR}" "${OUT_BASE}" "${KERNEL_OUT}"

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

prepare_xiaomi_open_source_gaps() {
	local kconfig
	for kconfig in \
		drivers/misc/hwid/Kconfig; do
		if [ ! -e "${KERNEL_DIR}/${kconfig}" ]; then
			mkdir -p "$(dirname "${KERNEL_DIR}/${kconfig}")"
			printf '# Empty placeholder for omitted Xiaomi open-source driver directory.\n' >"${KERNEL_DIR}/${kconfig}"
		fi
	done
}

prepare_kernel_out() {
	[ -d "${KERNEL_DIR}" ] || die "kernel directory not found: ${KERNEL_DIR}"
	[ -f "${KERNEL_DIR}/Makefile" ] || die "kernel Makefile not found in ${KERNEL_DIR}"
	[ -f "${KERNEL_DIR}/arch/arm64/configs/vendor/${TARGET_DEVICE}_GKI.config" ] || die "missing ${TARGET_DEVICE}_GKI.config in Xiaomi kernel tree"
	[ -f "${KERNEL_DIR}/arch/arm64/configs/vendor/${TARGET_DEVICE}_consolidate.config" ] || die "missing ${TARGET_DEVICE}_consolidate.config in Xiaomi kernel tree"

	if [ -f "${KERNEL_OUT}/.config" ]; then
		make -C "${KERNEL_DIR}" O="${KERNEL_OUT}" olddefconfig modules_prepare
		return
	fi

	local merged_defconfig
	merged_defconfig="${DEFCONFIG:-vendor/${TARGET_DEVICE}-rwmem_defconfig}"
	mkdir -p "${KERNEL_OUT}/arch/arm64/configs/vendor"
	KCONFIG_CONFIG="${KERNEL_OUT}/arch/arm64/configs/${merged_defconfig}" \
		"${KERNEL_DIR}/scripts/kconfig/merge_config.sh" \
		-m -r -y \
		"${KERNEL_DIR}/arch/arm64/configs/gki_defconfig" \
		"${KERNEL_DIR}/arch/arm64/configs/vendor/${TARGET_DEVICE}_GKI.config" \
		"${KERNEL_DIR}/arch/arm64/configs/vendor/${TARGET_DEVICE}_consolidate.config"

	make -C "${KERNEL_DIR}" O="${KERNEL_OUT}" "${merged_defconfig}"
	make -C "${KERNEL_DIR}" O="${KERNEL_OUT}" olddefconfig modules_prepare
}

prepare_kernel_symvers() {
	if [ -s "${KERNEL_OUT}/Module.symvers" ] && [ "${FORCE_KERNEL_MODULES:-0}" != "1" ]; then
		return
	fi

	echo "Building Xiaomi ${TARGET_DEVICE} kernel modules to generate Module.symvers..."
	make -C "${KERNEL_DIR}" \
		O="${KERNEL_OUT}" \
		ARCH="${ARCH}" \
		SUBARCH="${SUBARCH}" \
		LLVM="${LLVM}" \
		LLVM_IAS="${LLVM_IAS}" \
		CLANG_TRIPLE="${CLANG_TRIPLE}" \
		CROSS_COMPILE="${CROSS_COMPILE}" \
		DTC_EXT="${DTC_EXT}" \
		KBUILD_MODPOST_WARN=1 \
		modules
}

build_rwmem_module() {
	make -C "${KERNEL_DIR}" \
		O="${KERNEL_OUT}" \
		M="${BUILD_DIR}" \
		ARCH="${ARCH}" \
		SUBARCH="${SUBARCH}" \
		LLVM="${LLVM}" \
		LLVM_IAS="${LLVM_IAS}" \
		CLANG_TRIPLE="${CLANG_TRIPLE}" \
		CROSS_COMPILE="${CROSS_COMPILE}" \
		DTC_EXT="${DTC_EXT}" \
		modules

	install -m 0644 "${BUILD_DIR}/rwMemWz.ko" "${OUT_BASE}/rwMemWz.ko"
	modinfo "${OUT_BASE}/rwMemWz.ko"
}

ensure_kernel_tree
prepend_toolchain_path
prepare_rwmem_build_dir
prepare_xiaomi_open_source_gaps
prepare_kernel_out
prepare_kernel_symvers
build_rwmem_module
