#include <android/log.h>
#include <cstdarg>
#include <cstdint>
#include <cerrno>
#include <cstddef>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include "rwmem_uapi.h"

#if !defined(__aarch64__)
#error "This library is restricted to AArch64 (64-bit) only."
#endif

#define TAG "rwmemHook"

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#define LOG_ONCE(msg)                                                          \
	do {                                                                   \
		static bool logged = false;                                    \
		if (!logged) {                                                 \
			logged = true;                                         \
			LOGI(msg);                                             \
		}                                                              \
	} while (0)

#ifndef likely
#define likely(x) __builtin_expect(!!(x), 1)
#endif
#ifndef unlikely
#define unlikely(x) __builtin_expect(!!(x), 0)
#endif

using syscall_func_t = long (*)(long, ...);

static syscall_func_t g_orig_syscall = nullptr;
static pthread_mutex_t g_driver_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_driver_fd = -1;
static bool g_logged_readv = false;
static bool g_logged_writev = false;

static void log_process_vm_hit(bool write_remote, const char *entry_name)
{
	bool *logged = write_remote ? &g_logged_writev : &g_logged_readv;

	if (!*logged) {
		*logged = true;
		LOGI("%s hook active: captured first %s", entry_name,
		     write_remote ? "process_vm_writev" :
				    "process_vm_readv");
	}
}

__attribute__((always_inline)) static inline long
fallback_syscall_impl(long number, long arg1, long arg2, long arg3, long arg4,
		      long arg5, long arg6)
{
	register long x8 asm("x8") = number;
	register long x0 asm("x0") = arg1;
	register long x1 asm("x1") = arg2;
	register long x2 asm("x2") = arg3;
	register long x3 asm("x3") = arg4;
	register long x4 asm("x4") = arg5;
	register long x5 asm("x5") = arg6;

	asm volatile("svc #0"
		     : "+r"(x0)
		     : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5),
		       "r"(x8)
		     : "memory");
	return x0;
}

static long call_original_syscall(long number, long arg1, long arg2, long arg3,
				  long arg4, long arg5, long arg6)
{
	if (likely(g_orig_syscall)) {
		return g_orig_syscall(number, arg1, arg2, arg3, arg4, arg5,
				      arg6);
	}

	return fallback_syscall_impl(number, arg1, arg2, arg3, arg4, arg5,
				     arg6);
}

static int get_driver_fd()
{
	if (likely(g_driver_fd >= 0)) {
		return g_driver_fd;
	}

	pthread_mutex_lock(&g_driver_lock);
	if (g_driver_fd < 0) {
		g_driver_fd = open(RWMEM_DEVICE_PATH, O_RDWR | O_CLOEXEC);
		if (g_driver_fd < 0) {
			LOGE("open %s failed: errno=%d", RWMEM_DEVICE_PATH,
			     errno);
		} else {
			LOGI("connected to %s", RWMEM_DEVICE_PATH);
		}
	}
	pthread_mutex_unlock(&g_driver_lock);

	return g_driver_fd;
}

static long rwmem_ioctl_copy(int pid, uintptr_t remote_addr,
			     uintptr_t local_addr, size_t size, bool write_remote)
{
	int fd = get_driver_fd();
	if (unlikely(fd < 0)) {
		errno = ENODEV;
		return -1;
	}

	rwmem_io req = {};
	req.pid = pid;
	req.flags = 0;
	req.remote_addr = static_cast<uint64_t>(remote_addr);
	req.local_addr = static_cast<uint64_t>(local_addr);
	req.size = static_cast<uint64_t>(size);

	long ret = ioctl(fd,
			 write_remote ? RWMEM_IOCTL_WRITE_MEM :
					RWMEM_IOCTL_READ_MEM,
			 &req);
	if (ret < 0) {
		// LOGE("%s ioctl failed pid=%d remote=0x%lx local=0x%lx size=%zu errno=%d",
		//      write_remote ? "writev" : "readv", pid,
		//      static_cast<unsigned long>(remote_addr),
		//      static_cast<unsigned long>(local_addr), size, errno);
		return -1;
	}
	return ret;
}

static bool next_iov_chunk(const iovec *iov, unsigned long count,
			   unsigned long *index, size_t *offset,
			   uintptr_t *addr, size_t *len)
{
	while (*index < count) {
		const iovec &entry = iov[*index];
		if (*offset < entry.iov_len) {
			*addr = reinterpret_cast<uintptr_t>(entry.iov_base) +
				*offset;
			*len = entry.iov_len - *offset;
			return true;
		}

		(*index)++;
		*offset = 0;
	}

	return false;
}

static void consume_iov_chunk(const iovec *iov, unsigned long count,
			      unsigned long *index, size_t *offset,
			      size_t used)
{
	*offset += used;
	if (*index < count && iov[*index].iov_len == *offset) {
		(*index)++;
		*offset = 0;
	}
}

static long handle_process_vm_rw(bool write_remote, int pid,
				 const iovec *local_iov,
				 unsigned long liovcnt,
				 const iovec *remote_iov,
				 unsigned long riovcnt,
				 unsigned long flags)
{
	if (unlikely(flags != 0 || pid <= 0 || !local_iov || !remote_iov ||
		     liovcnt == 0 || riovcnt == 0)) {
		errno = EINVAL;
		return -1;
	}

	const size_t page_size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
	const size_t max_merge = page_size ? page_size : 4096;

	unsigned long local_index = 0;
	unsigned long remote_index = 0;
	size_t local_offset = 0;
	size_t remote_offset = 0;
	long total_done = 0;

	uintptr_t merge_local = 0;
	uintptr_t merge_remote = 0;
	size_t merge_len = 0;
	bool has_pending = false;

	auto flush_pending = [&]() -> bool {
		if (!has_pending) {
			return true;
		}

		size_t requested = merge_len;
		long ret = rwmem_ioctl_copy(pid, merge_remote, merge_local,
					    requested, write_remote);
		if (ret <= 0) {
			if (total_done > 0) {
				return false;
			}
			if (ret == 0) {
				errno = EFAULT;
			}
			total_done = -1;
			return false;
		}

		total_done += ret;
		has_pending = false;
		merge_len = 0;
		if (static_cast<size_t>(ret) != requested) {
			return false;
		}

		return true;
	};

	while (true) {
		uintptr_t local_addr = 0;
		uintptr_t remote_addr = 0;
		size_t local_len = 0;
		size_t remote_len = 0;

		bool has_local = next_iov_chunk(local_iov, liovcnt,
						&local_index, &local_offset,
						&local_addr, &local_len);
		bool has_remote = next_iov_chunk(remote_iov, riovcnt,
						 &remote_index,
						 &remote_offset,
						 &remote_addr, &remote_len);

		if (!has_local || !has_remote) {
			break;
		}

		size_t chunk_len = local_len < remote_len ? local_len :
							 remote_len;
		if (chunk_len > max_merge) {
			chunk_len = max_merge;
		}
		if (chunk_len == 0) {
			break;
		}

		bool can_merge =
			has_pending &&
			remote_addr == merge_remote + merge_len &&
			local_addr == merge_local + merge_len &&
			merge_len + chunk_len <= max_merge;

		if (!can_merge && has_pending && !flush_pending()) {
			return total_done;
		}

		if (!can_merge) {
			merge_remote = remote_addr;
			merge_local = local_addr;
			merge_len = chunk_len;
			has_pending = true;
		} else {
			merge_len += chunk_len;
		}

		consume_iov_chunk(local_iov, liovcnt, &local_index,
				  &local_offset, chunk_len);
		consume_iov_chunk(remote_iov, riovcnt, &remote_index,
				  &remote_offset, chunk_len);

		if (merge_len >= max_merge && !flush_pending()) {
			return total_done;
		}
	}

	if (has_pending && !flush_pending()) {
		return total_done;
	}

	return total_done;
}

__attribute__((constructor)) static void init_original_syscall()
{
	LOGI("libKernelGg loaded pid=%d", getpid());
	g_orig_syscall =
		reinterpret_cast<syscall_func_t>(dlsym(RTLD_NEXT, "syscall"));
	if (!g_orig_syscall) {
		LOGE("dlsym(RTLD_NEXT, syscall) failed; fallback svc enabled");
	} else {
		LOGI("syscall/process_vm hooks initialized");
	}
}

__attribute__((destructor)) static void close_driver_fd()
{
	if (g_driver_fd >= 0) {
		LOGI("close %s fd=%d", RWMEM_DEVICE_PATH, g_driver_fd);
		close(g_driver_fd);
		g_driver_fd = -1;
	}
}

extern "C" __attribute__((visibility("default"), noinline)) long
syscall(long number, ...)
{
	va_list ap;
	va_start(ap, number);
	long a1 = va_arg(ap, long);
	long a2 = va_arg(ap, long);
	long a3 = va_arg(ap, long);
	long a4 = va_arg(ap, long);
	long a5 = va_arg(ap, long);
	long a6 = va_arg(ap, long);
	va_end(ap);

	if (likely(number != __NR_process_vm_readv &&
		   number != __NR_process_vm_writev)) {
		return call_original_syscall(number, a1, a2, a3, a4, a5, a6);
	}

	bool write_remote = number == __NR_process_vm_writev;
	log_process_vm_hit(write_remote, "syscall");

	return handle_process_vm_rw(
		write_remote, static_cast<int>(a1),
		reinterpret_cast<const iovec *>(a2),
		static_cast<unsigned long>(a3),
		reinterpret_cast<const iovec *>(a4),
		static_cast<unsigned long>(a5),
		static_cast<unsigned long>(a6));
}

extern "C" __attribute__((visibility("default"), noinline)) ssize_t
process_vm_readv(pid_t pid, const struct iovec *local_iov,
		 unsigned long liovcnt, const struct iovec *remote_iov,
		 unsigned long riovcnt, unsigned long flags)
{
	log_process_vm_hit(false, "process_vm_readv");
	return static_cast<ssize_t>(handle_process_vm_rw(
		false, static_cast<int>(pid), local_iov, liovcnt, remote_iov,
		riovcnt, flags));
}

extern "C" __attribute__((visibility("default"), noinline)) ssize_t
process_vm_writev(pid_t pid, const struct iovec *local_iov,
		  unsigned long liovcnt, const struct iovec *remote_iov,
		  unsigned long riovcnt, unsigned long flags)
{
	log_process_vm_hit(true, "process_vm_writev");
	return static_cast<ssize_t>(handle_process_vm_rw(
		true, static_cast<int>(pid), local_iov, liovcnt, remote_iov,
		riovcnt, flags));
}
