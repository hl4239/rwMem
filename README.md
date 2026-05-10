# rwMem process_vm Hook

本项目将 `process_vm_readv` / `process_vm_writev` 无感转发到 Android
arm64 内核读写模块。用户态 hook 源码借鉴
`/home/helon/Gg_Docking_Kernel` 的 Universal Hook 思路，通过拦截
`syscall` 符号识别 `__NR_process_vm_readv` 与
`__NR_process_vm_writev`，再使用 ioctl 调用本项目内核模块完成目标进程
内存读写。

本次整合只保留最终需求相关代码：

- `rwMem/`：内核字符设备与物理内存读写逻辑。
- `rwMem/include/rwmem_uapi.h`：内核与用户态共享 ioctl ABI。
- `user_hook/`：Gg 风格用户态 syscall hook 源码。
- `docs/process_vm_rwmem_hook.md`：实现说明与后续接入文档。

已移除旧 Rust workspace、CLI、CEServer、硬件断点、寄存器/单步控制、
maps 查询和 perf patch 等无关代码。

## 接口

设备节点统一为：

```text
/dev/rwmem
```

共享 ABI：

```c
struct rwmem_io {
        int32_t pid;
        uint32_t flags;
        uint64_t remote_addr;
        uint64_t local_addr;
        uint64_t size;
};
```

ioctl 命令：

- `RWMEM_IOCTL_READ_MEM`：目标进程 `remote_addr` -> 当前进程 `local_addr`
- `RWMEM_IOCTL_WRITE_MEM`：当前进程 `local_addr` -> 目标进程 `remote_addr`

`flags` 当前必须为 `0`，预留给后续扩展。

## 用户态 Hook

`user_hook/jni/lib5native_hook.cpp` 会导出新的 `syscall` 符号：

- 非 `process_vm_readv/writev` 调用直接透传原始 `syscall`。
- `process_vm_readv` 被转换为 `RWMEM_IOCTL_READ_MEM`。
- `process_vm_writev` 被转换为 `RWMEM_IOCTL_WRITE_MEM`。
- iovec 按真实 Linux 语义顺序消费，不要求 `liovcnt == riovcnt`。
- 连续的 local/remote 地址会合并为不超过一页的 ioctl 请求。

NDK 模块名保持 Gg 风格：

```text
KernelGg
```

同时提供一个用于替换 GG 原 `lib5.so` 的代理库：

```text
lib5.so
```

该代理库会先加载同目录 `libKernelGg.so`，再加载同目录
`lib5.primary.so`，并把 `JNI_OnLoad/JNI_OnUnload` 转发给原始
`lib5.primary.so`。

## 后续接入

内核侧后续接入 Android 内核源码时，将 `rwMem/` 放入内核源码对应
`drivers/` 目录，并在上层 Makefile/Kconfig 中接入。

用户态后续编译时，在 `user_hook/` 中设置 `NDK_BUILD` 指向
`ndk-build` 后再执行 `build.sh`。本次提交不执行 NDK 编译。

编译后产物位于：

```text
user_hook/libs/arm64-v8a/libKernelGg.so
user_hook/libs/arm64-v8a/lib5.so
```

替换式部署时，将 GG 原始 `lib5.so` 重命名为 `lib5.primary.so`，并把
新的 `lib5.so` 与 `libKernelGg.so` 放在同一目录。

## 当前状态

本次只做源码整合、清理和文档更新，不参与内核编译、用户态编译或运行
测试。
