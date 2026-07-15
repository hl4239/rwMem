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

#define RWMEM_DEVICE_PATH "/dev/rwmem_wz"
#define RWMEM_IOCTL_MAGIC 0x64
#define RWMEM_TRACE_ABI_VERSION 1U
#define RWMEM_TRACE_QUEUE_LEN 1024U
#define RWMEM_TRACE_READ_BATCH_MAX 256U
#define RWMEM_WZ_POSITION_ABI_VERSION 4U
#define RWMEM_WZ_POSITION_QUEUE_LEN 1024U
#define RWMEM_WZ_POSITION_READ_BATCH_MAX 256U

#define RWMEM_WZ_POSITION_VALID_COORD (1U << 0)
#define RWMEM_WZ_POSITION_VALID_ACTOR_IDENTITY (1U << 1)
#define RWMEM_WZ_POSITION_VALID_STABLE_OWNER (1U << 2)
#define RWMEM_WZ_POSITION_VALID_FINAL_CALLER (1U << 3)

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

/*
 * Compact Wangzhe position event captured atomically at the shared position
 * commit entry. x1 points at VInt3 and caller identifies the final writer.
 * The caller-specific stable owner handle is validated before queueing.
 */
struct rwmem_wz_position_record {
	rwmem_u64 seq;
	rwmem_u64 timestamp_ns;
	rwmem_i32 pid;
	rwmem_i32 tid;
	rwmem_u64 value_addr;
	rwmem_u64 wrapper;
	rwmem_u64 owner;
	rwmem_u64 owner_handle;
	rwmem_u32 core_seq;
	rwmem_u32 obj_id;
	rwmem_i32 x;
	rwmem_i32 y;
	rwmem_i32 z;
	rwmem_u32 valid_flags;
	rwmem_u64 caller;
};

struct rwmem_wz_position_read_batch {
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
#define RWMEM_IOCTL_WZ_POSITION_ADD \
	_IOWR(RWMEM_IOCTL_MAGIC, 0x07, struct rwmem_tracepoint)
#define RWMEM_IOCTL_WZ_POSITION_REMOVE \
	_IOW(RWMEM_IOCTL_MAGIC, 0x08, struct rwmem_tracepoint)
#define RWMEM_IOCTL_WZ_POSITION_READ_BATCH \
	_IOWR(RWMEM_IOCTL_MAGIC, 0x09, struct rwmem_wz_position_read_batch)
#define RWMEM_IOCTL_WZ_POSITION_CLEAR _IO(RWMEM_IOCTL_MAGIC, 0x0a)

#endif /* RWMEM_UAPI_H_ */
