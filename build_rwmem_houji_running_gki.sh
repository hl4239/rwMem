#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="${ROOT_DIR}/rwMem"
OUT_BASE="${OUT_BASE:-${ROOT_DIR}/out/houji-running-gki}"
BUILD_DIR="${OUT_BASE}/build"

ANDROID_BASE="${ANDROID_BASE:-/home/helon/xiaomi14_android}"
COMMON_DIR="${COMMON_DIR:-${ANDROID_BASE}/common-android14-6.1}"
DEVICE_CONFIG="${DEVICE_CONFIG:-${ANDROID_BASE}/device/houji-running.config}"
KERNEL_OUT="${KERNEL_OUT:-${OUT_BASE}/kernel-out}"
KERNEL_REPO="${KERNEL_REPO:-https://android.googlesource.com/kernel/common}"
KERNEL_COMMIT="${KERNEL_COMMIT:-0c3d559bcd85c64dae9c9c9687abbe5347fff3ad}"
SCMVERSION="${SCMVERSION:--android14-11-g0c3d559bcd85}"
BUILD_NUMBER="${BUILD_NUMBER:-14529422}"
GKI_BRANCH="${GKI_BRANCH:-aosp_kernel-common-android14-6.1-2025-06}"
GKI_TARGET="${GKI_TARGET:-kernel_debug_aarch64}"
CLANG_VERSION="${CLANG_VERSION:-r487747c}"
KBUILD_TOOLS_BIN="${KBUILD_TOOLS_BIN:-${ANDROID_BASE}/prebuilts/kernel-build-tools/linux_musl-x86/bin}"

export ARCH="${ARCH:-arm64}"
export SUBARCH="${SUBARCH:-arm64}"
export LLVM="${LLVM:-1}"
export LLVM_IAS="${LLVM_IAS:-1}"
export CLANG_TRIPLE="${CLANG_TRIPLE:-aarch64-linux-gnu-}"
export CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}"
unset TMP TEMP
export TMPDIR="${TMPDIR:-/tmp}"

die() {
	echo "error: $*" >&2
	exit 1
}

ensure_common_tree() {
	mkdir -p "${ANDROID_BASE}"
	if [ ! -d "${COMMON_DIR}/.git" ]; then
		git clone --filter=blob:none "${KERNEL_REPO}" "${COMMON_DIR}"
	fi
	git -C "${COMMON_DIR}" checkout "${KERNEL_COMMIT}"
	printf '%s' "${SCMVERSION}" >"${COMMON_DIR}/.scmversion"
}

prepare_abi_symbollist() {
	{
		cat "${COMMON_DIR}/android/abi_gki_aarch64"
		cat "${COMMON_DIR}/android/abi_gki_aarch64_xiaomi"
		printf '%s\n' \
			__arch_copy_from_user \
			__arch_copy_to_user \
			__check_object_size \
			__class_create \
			__list_add_valid \
			__list_del_entry_valid \
			__mutex_init \
			__put_task_struct \
			__rcu_read_lock \
			__rcu_read_unlock \
			_printk \
			_raw_spin_lock_irqsave \
			_raw_spin_unlock_irqrestore \
			alloc_chrdev_region \
			alt_cb_patch_nops \
			cdev_add \
			cdev_del \
			cdev_init \
			class_destroy \
			copy_from_kernel_nofault \
			cpu_hwcaps \
			device_create \
			device_destroy \
			find_get_pid \
			get_pid_task \
			get_task_mm \
			gic_nonsecure_priorities \
			kfree \
			kmalloc_caches \
			kmalloc_trace \
			ktime_get_mono_fast_ns \
			mem_section \
			memset \
			memstart_addr \
			mutex_lock \
			mutex_unlock \
			mmput \
			perf_event_disable \
			perf_event_enable \
			pid_task \
			put_pid \
			refcount_dec_and_test \
			refcount_inc \
			register_kprobe \
			unregister_kprobe \
			unregister_chrdev_region \
			vfree \
			vzalloc
	} | sed 's/#.*$//' |
		sed 's/^[[:space:]]*//; s/[[:space:]]*$//' |
		grep -E '^[A-Za-z_][A-Za-z0-9_]*$' |
		sort -u >"${COMMON_DIR}/abi_symbollist.raw"
	rm -f "${KERNEL_OUT}/include/generated/autoksyms.h"
}

ensure_toolchain() {
	local clang_bin="${ANDROID_BASE}/prebuilts/clang/host/linux-x86/clang-${CLANG_VERSION}/bin/clang"
	if [ ! -x "${clang_bin}" ]; then
		local clang_archive="${OUT_BASE}/clang-${CLANG_VERSION}.tar.gz"
		local clang_dir
		clang_dir="$(dirname "$(dirname "${clang_bin}")")"
		mkdir -p "${OUT_BASE}" "${clang_dir}"
		curl -fL --retry 3 \
			-o "${clang_archive}" \
			"https://android.googlesource.com/platform/prebuilts/clang/host/linux-x86/+archive/refs/heads/android14-release/clang-${CLANG_VERSION}.tar.gz"
		rm -rf "${clang_dir}/clang-${CLANG_VERSION}"
		mkdir -p "${clang_dir}/clang-${CLANG_VERSION}"
		tar -xzf "${clang_archive}" -C "${clang_dir}/clang-${CLANG_VERSION}"
	fi
	[ -x "${KBUILD_TOOLS_BIN}/pahole" ] || die "Android kernel pahole not found: ${KBUILD_TOOLS_BIN}/pahole"
	PATH="$(dirname "${clang_bin}"):${KBUILD_TOOLS_BIN}:${PATH}"
	export PAHOLE="${PAHOLE:-${KBUILD_TOOLS_BIN}/pahole}"
	export PATH
}

ensure_device_config() {
	mkdir -p "$(dirname "${DEVICE_CONFIG}")"
	if [ ! -s "${DEVICE_CONFIG}" ]; then
		adb shell su -c 'zcat /proc/config.gz' >"${DEVICE_CONFIG}"
	fi
	[ -s "${DEVICE_CONFIG}" ] || die "device config not found: ${DEVICE_CONFIG}"
}

prepare_rwmem_build_dir() {
	mkdir -p "${BUILD_DIR}" "${KERNEL_OUT}"
	case "${BUILD_DIR}" in
		"${ROOT_DIR}"/out/*) ;;
		*) die "refusing to prepare unexpected build dir: ${BUILD_DIR}" ;;
	esac

	local item
	for item in Makefile sys.c sys.h api_proxy.h phy_mem.h ver_control.h include; do
		rm -rf "${BUILD_DIR:?}/${item}"
		ln -s "${SRC_DIR}/${item}" "${BUILD_DIR}/${item}"
	done
}

prepare_kernel_out() {
	cp "${DEVICE_CONFIG}" "${KERNEL_OUT}/.config"
	make -C "${COMMON_DIR}" \
		O="${KERNEL_OUT}" \
		ARCH="${ARCH}" \
		SUBARCH="${SUBARCH}" \
		LLVM="${LLVM}" \
		LLVM_IAS="${LLVM_IAS}" \
		CLANG_TRIPLE="${CLANG_TRIPLE}" \
		CROSS_COMPILE="${CROSS_COMPILE}" \
		BUILD_NUMBER="${BUILD_NUMBER}" \
		olddefconfig modules_prepare

	local release
	release="$(make -s -C "${COMMON_DIR}" O="${KERNEL_OUT}" ARCH="${ARCH}" BUILD_NUMBER="${BUILD_NUMBER}" kernelrelease)"
	if [ "${release}" != "6.1.138-android14-11-g0c3d559bcd85-ab14529422" ]; then
		die "kernelrelease mismatch: ${release}"
	fi
}

prepare_kernel_symvers() {
	if [ -s "${KERNEL_OUT}/Module.symvers" ] &&
		grep -q $'0xea759d7f\tmodule_layout\tvmlinux\tEXPORT_SYMBOL' "${KERNEL_OUT}/Module.symvers"; then
		return
	fi
	local artifact_dir="${OUT_BASE}/gki-artifacts"
	local artifact_page="${artifact_dir}/vmlinux.symvers.html"
	local artifact_url="${artifact_dir}/vmlinux.symvers.url"
	local artifact_symvers="${artifact_dir}/vmlinux.symvers"
	mkdir -p "${artifact_dir}"

	curl -fL --retry 3 \
		-o "${artifact_page}" \
		"https://ci.android.com/builds/submitted/${BUILD_NUMBER}/${GKI_TARGET}/latest/vmlinux.symvers"
	python3 - "${artifact_page}" "${artifact_url}" <<'PY'
import re
import sys
from pathlib import Path

page = Path(sys.argv[1]).read_text()
match = re.search(r'"artifactUrl":"(https:[^"]+)"', page)
if not match:
    raise SystemExit("artifactUrl not found in CI artifact page")
url = match.group(1).encode("utf-8").decode("unicode_escape")
Path(sys.argv[2]).write_text(url)
PY
	curl -fL --retry 3 -o "${artifact_symvers}" "$(cat "${artifact_url}")"
	cp "${artifact_symvers}" "${KERNEL_OUT}/Module.symvers"

	if grep -q $'0xea759d7f\tmodule_layout\tvmlinux\tEXPORT_SYMBOL' "${KERNEL_OUT}/Module.symvers"; then
		return
	fi

	echo "warning: official vmlinux.symvers did not contain expected module_layout CRC; falling back to local modules build" >&2
	rm -f "${KERNEL_OUT}/Module.symvers"
	make -C "${COMMON_DIR}" \
		O="${KERNEL_OUT}" \
		ARCH="${ARCH}" \
		SUBARCH="${SUBARCH}" \
		LLVM="${LLVM}" \
		LLVM_IAS="${LLVM_IAS}" \
		CLANG_TRIPLE="${CLANG_TRIPLE}" \
		CROSS_COMPILE="${CROSS_COMPILE}" \
		BUILD_NUMBER="${BUILD_NUMBER}" \
		KBUILD_MODPOST_WARN=1 \
		modules
}

build_rwmem_module() {
	local sign_file="${KERNEL_OUT}/scripts/sign-file"
	local signing_key="${KERNEL_OUT}/certs/signing_key.pem"
	local signing_cert="${KERNEL_OUT}/certs/signing_key.x509"

	make -C "${COMMON_DIR}" \
		O="${KERNEL_OUT}" \
		M="${BUILD_DIR}" \
		ARCH="${ARCH}" \
		SUBARCH="${SUBARCH}" \
		LLVM="${LLVM}" \
		LLVM_IAS="${LLVM_IAS}" \
		CLANG_TRIPLE="${CLANG_TRIPLE}" \
		CROSS_COMPILE="${CROSS_COMPILE}" \
		BUILD_NUMBER="${BUILD_NUMBER}" \
		modules
	install -m 0644 "${BUILD_DIR}/rwMemWz.ko" "${OUT_BASE}/rwMemWz.ko"
	if [ -x "${sign_file}" ] && [ -s "${signing_key}" ] && [ -s "${signing_cert}" ]; then
		"${sign_file}" sha1 "${signing_key}" "${signing_cert}" "${OUT_BASE}/rwMemWz.ko"
	else
		echo "warning: module signing key/tool not found; leaving rwMemWz.ko unsigned" >&2
	fi
	modinfo "${OUT_BASE}/rwMemWz.ko"
}

verify_module_shape() {
	local ko="${OUT_BASE}/rwMemWz.ko"
	local readelf_tool
	readelf_tool="$(command -v llvm-readelf || true)"
	[ -n "${readelf_tool}" ] || die "llvm-readelf not found in PATH"

	local section_headers
	section_headers="$("${readelf_tool}" -S "${ko}")"

	local this_module_size
	this_module_size="$(awk '/\.gnu\.linkonce\.this_module/ {print $6; exit}' <<<"${section_headers}")"
	[ "${this_module_size}" = "000440" ] ||
		die "${ko} has wrong __this_module size ${this_module_size:-<missing>}; expected 000440 for the running houji kernel"

	if ! grep -q ' \.BTF ' <<<"${section_headers}"; then
		echo "warning: ${ko} has no .BTF section because no matching vmlinux is available; module loading is unaffected" >&2
	fi
}

ensure_common_tree
prepare_abi_symbollist
ensure_toolchain
ensure_device_config
prepare_rwmem_build_dir
prepare_kernel_out
prepare_kernel_symvers
build_rwmem_module
verify_module_shape
