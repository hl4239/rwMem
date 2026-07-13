#ifndef RWMEM_UAPI_H_
#define RWMEM_UAPI_H_

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
typedef __s32 rwmem_i32;
typedef __u32 rwmem_u32;
typedef __u64 rwmem_u64;
#else
#include <stdint.h>
#include <sys/ioctl.h>
typedef int32_t rwmem_i32;
typedef uint32_t rwmem_u32;
typedef uint64_t rwmem_u64;
#endif

#define RWMEM_DEVICE_PATH "/dev/rwmem"
#define RWMEM_IOCTL_MAGIC 0x64
#define RWMEM_TRACE_ABI_VERSION 1U
#define RWMEM_TRACE_QUEUE_LEN 1024U
#define RWMEM_TRACE_READ_BATCH_MAX 256U

struct rwmem_io {
	rwmem_i32 pid;
	rwmem_u32 flags;
	rwmem_u64 remote_addr;
	rwmem_u64 local_addr;
	rwmem_u64 size;
};

struct rwmem_tracepoint {
	rwmem_u32 abi_version;
	rwmem_u32 struct_size;
	rwmem_u64 id;
	rwmem_i32 pid;
	rwmem_u32 registered_threads;
	rwmem_u64 addr;
};

struct rwmem_trace_record {
	rwmem_u64 seq;
	rwmem_u64 timestamp_ns;
	rwmem_i32 pid;
	rwmem_i32 tid;
	rwmem_u64 pc;
	rwmem_u64 regs[31];
	rwmem_u64 sp;
	rwmem_u64 pstate;
};

struct rwmem_trace_read_batch {
	rwmem_u32 abi_version;
	rwmem_u32 struct_size;
	rwmem_u64 records_addr;
	rwmem_u32 capacity;
	rwmem_u32 count;
	rwmem_u32 record_size;
	rwmem_u32 queued_before;
	rwmem_u32 queued_after;
	rwmem_u32 lost;
};

#define RWMEM_IOCTL_READ_MEM _IOWR(RWMEM_IOCTL_MAGIC, 0x01, struct rwmem_io)
#define RWMEM_IOCTL_WRITE_MEM _IOWR(RWMEM_IOCTL_MAGIC, 0x02, struct rwmem_io)
#define RWMEM_IOCTL_TRACE_ADD \
	_IOWR(RWMEM_IOCTL_MAGIC, 0x03, struct rwmem_tracepoint)
#define RWMEM_IOCTL_TRACE_REMOVE \
	_IOW(RWMEM_IOCTL_MAGIC, 0x04, struct rwmem_tracepoint)
#define RWMEM_IOCTL_TRACE_READ_BATCH \
	_IOWR(RWMEM_IOCTL_MAGIC, 0x05, struct rwmem_trace_read_batch)
#define RWMEM_IOCTL_TRACE_CLEAR _IO(RWMEM_IOCTL_MAGIC, 0x06)

#endif /* RWMEM_UAPI_H_ */
