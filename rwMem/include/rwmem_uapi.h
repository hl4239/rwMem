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

struct rwmem_io {
	rwmem_i32 pid;
	rwmem_u32 flags;
	rwmem_u64 remote_addr;
	rwmem_u64 local_addr;
	rwmem_u64 size;
};

#define RWMEM_IOCTL_READ_MEM _IOWR(RWMEM_IOCTL_MAGIC, 0x01, struct rwmem_io)
#define RWMEM_IOCTL_WRITE_MEM _IOWR(RWMEM_IOCTL_MAGIC, 0x02, struct rwmem_io)

#endif /* RWMEM_UAPI_H_ */
