# process_vm_readv/writev 无感转内核读写说明

## 目标

将调用方原本对 `process_vm_readv` / `process_vm_writev` 的访问，无感转为
本项目内核模块的物理内存读写。上层程序仍然调用标准 syscall，hook 层负责
转换通信方式。

整体流程：

```text
目标程序
  -> syscall(__NR_process_vm_readv / __NR_process_vm_writev)
  -> user_hook/libKernelGg.so 拦截 syscall
  -> /dev/rwmem ioctl
  -> rwMem 内核模块
  -> 页表解析与物理内存读写
```

## 目录结构

```text
.
├── rwMem
│   ├── Makefile
│   ├── api_proxy.h
│   ├── include/rwmem_uapi.h
│   ├── phy_mem.h
│   ├── sys.c
│   ├── sys.h
│   └── ver_control.h
├── user_hook
│   ├── build.sh
│   └── jni
│       ├── Android.mk
│       ├── Application.mk
│       ├── lib5_loader.cpp
│       └── lib5native_hook.cpp
└── docs/process_vm_rwmem_hook.md
```

## ioctl ABI

共享头文件：`rwMem/include/rwmem_uapi.h`

```c
struct rwmem_io {
        int32_t pid;
        uint32_t flags;
        uint64_t remote_addr;
        uint64_t local_addr;
        uint64_t size;
};
```

- `pid`：目标进程 PID。
- `flags`：预留字段，当前必须为 `0`。
- `remote_addr`：目标进程虚拟地址。
- `local_addr`：当前 hook 进程的用户态缓冲区地址。
- `size`：本次读写字节数。

命令：

- `RWMEM_IOCTL_READ_MEM`：目标进程内存读取到当前进程缓冲区。
- `RWMEM_IOCTL_WRITE_MEM`：当前进程缓冲区写入目标进程内存。

内核 ioctl 返回实际处理字节数。完全失败返回负 errno；部分成功返回已处理
字节数。

## 用户态 Hook 行为

用户态实现基于 Gg_Docking_Kernel 的 Universal Hook 模式精简：

- 通过 `dlsym(RTLD_NEXT, "syscall")` 获取原始 syscall。
- 导出 `syscall(long number, ...)`，优先处理目标 syscall。
- 非目标 syscall 直接透传；原始符号不可用时使用 AArch64 `svc #0`
  fallback。
- 只支持 Android arm64，源码中保留 `__aarch64__` 限制。

另有 `lib5_loader.cpp` 生成替换式代理库 `lib5.so`：

- 代理库自身作为 GG 修改器的 `lib5.so` 被加载。
- 构造函数先加载同目录 `libKernelGg.so`。
- 再加载同目录 `lib5.primary.so`。
- 如果原始库导出 `JNI_OnLoad/JNI_OnUnload`，代理库会转发调用。

`process_vm_readv` 转换规则：

```text
remote_iov -> RWMEM_IOCTL_READ_MEM -> local_iov
```

`process_vm_writev` 转换规则：

```text
local_iov -> RWMEM_IOCTL_WRITE_MEM -> remote_iov
```

iovec 按 Linux 真实语义顺序消费，不要求 `liovcnt == riovcnt`。当 local 与
remote 地址都连续时，hook 层会合并请求，但单次 ioctl 不超过一页。

## 内核模块行为

内核侧保留最小读写能力：

- 字符设备名：`rwmem`
- 设备节点：`/dev/rwmem`
- 通过目标 PID 获取 `task_struct` 和页表。
- 根据目标虚拟地址解析物理地址。
- 读取时从物理地址复制到当前进程用户缓冲区。
- 写入时从当前进程用户缓冲区复制到目标进程物理地址。

旧的断点、寄存器、单步、maps 查询、Rust CLI、CEServer 均不再作为本项目
能力范围。

## 后续编译接入

内核侧：

1. 将 `rwMem/` 放入 Android 内核源码的驱动目录。
2. 在上层 `drivers/Makefile` 或你的内核模块接入点中加入 `rwMem`。
3. 根据目标内核版本处理 `class_create`、页表 helper 等兼容差异。

用户态：

1. 准备 Android NDK。
2. 进入 `user_hook/`。
3. 设置 `NDK_BUILD`：

```sh
export NDK_BUILD=/path/to/ndk-build
```

4. 执行：

```sh
./build.sh
```

目标输出路径由 `ndk-build` 生成，模块名为 `KernelGg`，产物为
`libKernelGg.so`；同时会生成用于替换原始 `lib5.so` 的代理库
`lib5.so`。

替换式部署：

```text
目标 GG 目录/
├── lib5.so           # 本项目生成的代理库
├── libKernelGg.so    # 本项目生成的 syscall hook 库
└── lib5.primary.so   # GG 原始 lib5.so 重命名后的文件
```

## 本次实施边界

本次只完成源码整合与规范化清理，未执行：

- 内核编译
- NDK 编译
- Rust 编译
- 设备真机运行验证
