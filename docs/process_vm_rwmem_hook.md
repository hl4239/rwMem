# process_vm_readv/writev 无感转内核读写说明

本文记录当前分支的最终形态：保留本项目 Android arm64 内核读写模块，并新增 GG 风格用户态 hook，使 GG 原本的 `process_vm_readv` / `process_vm_writev` 调用自动转为 `/dev/rwmem` ioctl。

## 结论

GG 实测启动方式是直接执行目录中的 `lib5.so`：

```text
exec /data/user/0/<pkg>/files/GG-xxxx/lib5.so
```

所以当前方案不是 JNI loader，也不是普通 `dlopen` 代理，而是三件文件配合：

```text
lib5.so          本项目生成，AArch64 PIE executable，用来被 GG exec
libKernelGg.so   本项目生成，shared library，用来 LD_PRELOAD hook syscall() 与 process_vm_*()
lib5.primary.so  GG 原始 lib5.so 重命名，继续作为原始主程序运行
```

## 运行流程

```text
GG Java/Service
  -> exec GG 目录/lib5.so
  -> 本项目 lib5.so 可执行代理启动
  -> 解析自身所在目录
  -> 设置 LD_PRELOAD=<目录>/libKernelGg.so
  -> execve <目录>/lib5.primary.so
  -> 原始 GG lib5 继续运行
  -> 动态链接器加载 libKernelGg.so
  -> libKernelGg.so 导出的 syscall() / process_vm_readv() / process_vm_writev() 覆盖原符号
  -> 捕获 syscall(__NR_process_vm_*) 或直接 process_vm_readv/writev()
  -> 转为 RWMEM_IOCTL_READ_MEM / RWMEM_IOCTL_WRITE_MEM
  -> /dev/rwmem 内核模块完成目标进程内存读写
```

## 当前目录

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
│       ├── lib5_exec_loader.cpp
│       └── lib5native_hook.cpp
└── docs/process_vm_rwmem_hook.md
```

## 用户态组件

### `lib5_exec_loader.cpp`

该文件生成替换用 `lib5.so`。虽然文件名是 `.so`，但它是可执行文件。

职责：

- 被 GG 通过 `exec lib5.so` 启动。
- 通过 `/proc/self/exe` 或 `argv[0]` 解析自身目录。
- 检查同目录 `libKernelGg.so` 是否可读。
- 检查同目录 `lib5.primary.so` 是否可执行。
- 设置 `LD_PRELOAD=<dir>/libKernelGg.so`。
- 调用 `execve(<dir>/lib5.primary.so, argv, environ)`，把控制权交回 GG 原始 lib5。

日志 tag：

```text
rwmemLib5Exec
```

### `lib5native_hook.cpp`

该文件生成 `libKernelGg.so`，导出 `syscall(long number, ...)`、`process_vm_readv(...)`、`process_vm_writev(...)`。

职责：

- 构造函数中通过 `dlsym(RTLD_NEXT, "syscall")` 获取原始 syscall。
- 非目标 syscall 直接透传。
- 原始 syscall 符号不可用时，使用 AArch64 `svc #0` fallback。
- 捕获 `syscall(__NR_process_vm_readv, ...)` 并转为 `RWMEM_IOCTL_READ_MEM`。
- 捕获 `syscall(__NR_process_vm_writev, ...)` 并转为 `RWMEM_IOCTL_WRITE_MEM`。
- 捕获直接调用的 `process_vm_readv(...)` 并转为 `RWMEM_IOCTL_READ_MEM`。
- 捕获直接调用的 `process_vm_writev(...)` 并转为 `RWMEM_IOCTL_WRITE_MEM`。
- 按 Linux `process_vm_*` 的 iovec 顺序消费 local/remote iovec，不要求 `liovcnt == riovcnt`。
- local/remote 地址连续时合并请求，单次 ioctl 最大不超过一页。

日志 tag：

```text
rwmemHook
```

## 用户态编译

入口：

```sh
cd /home/helon/rwMem/user_hook
export NDK_BUILD=/home/helon/android-ndk-r26c/ndk-build
./build.sh
```

输出：

```text
user_hook/libs/arm64-v8a/
├── lib5              # ndk-build 生成的原始可执行文件
├── lib5.so           # build.sh 复制出的替换文件
└── libKernelGg.so    # syscall/process_vm hook shared library
```

检查类型：

```sh
file user_hook/libs/arm64-v8a/lib5.so
file user_hook/libs/arm64-v8a/libKernelGg.so
```

期望：

```text
lib5.so:        ELF 64-bit LSB pie executable, ARM aarch64
libKernelGg.so: ELF 64-bit LSB shared object, ARM aarch64
```

## 部署到 GG 目录

目标目录示例：

```text
/data/user/0/com.pcgxpbhsz.iiuneleg/files/GG-58nS/
```

部署前，把 GG 原始 `lib5.so` 重命名：

```text
lib5.so -> lib5.primary.so
```

部署后结构：

```text
GG-58nS/
├── lib5.so           # 本项目生成的可执行代理
├── libKernelGg.so    # 本项目生成的 hook so
└── lib5.primary.so   # GG 原始 lib5.so
```

权限建议：

```sh
chmod 755 lib5.so lib5.primary.so
chmod 644 libKernelGg.so
```

如果 GG 启动日志中出现 `chmod failed: EPERM`，但随后能看到 `rwmemLib5Exec` 日志，说明 chmod 失败没有阻断执行链路。

## 内核模块要求

设备节点固定为：

```text
/dev/rwmem
```

用户态 hook 首次命中 `process_vm_*` 时会打开该设备。需要满足：

- 内核模块已经加载。
- `/dev/rwmem` 已创建。
- 运行 `lib5.primary.so` 的进程有权限打开 `/dev/rwmem`。

## ioctl ABI

共享头文件：

```text
rwMem/include/rwmem_uapi.h
```

结构体：

```c
struct rwmem_io {
        int32_t pid;
        uint32_t flags;
        uint64_t remote_addr;
        uint64_t local_addr;
        uint64_t size;
};
```

字段：

- `pid`：目标进程 PID。
- `flags`：预留字段，当前必须为 `0`。
- `remote_addr`：目标进程虚拟地址。
- `local_addr`：hook 所在进程的用户态缓冲区地址。
- `size`：本次读写字节数。

命令：

- `RWMEM_IOCTL_READ_MEM`：目标进程 `remote_addr` 读取到当前进程 `local_addr`。
- `RWMEM_IOCTL_WRITE_MEM`：当前进程 `local_addr` 写入目标进程 `remote_addr`。

返回值：

- 完全成功：返回实际处理字节数。
- 部分成功：返回已处理字节数。
- 完全失败：返回负 errno，用户态 ioctl 表现为 `-1` 并设置 `errno`。

## process_vm 语义映射

读取：

```text
process_vm_readv(pid, local_iov, liovcnt, remote_iov, riovcnt, flags)
  -> remote_iov 数据
  -> /dev/rwmem RWMEM_IOCTL_READ_MEM
  -> local_iov 缓冲区
```

写入：

```text
process_vm_writev(pid, local_iov, liovcnt, remote_iov, riovcnt, flags)
  -> local_iov 数据
  -> /dev/rwmem RWMEM_IOCTL_WRITE_MEM
  -> remote_iov 地址
```

注意：

- `flags` 必须为 `0`。
- iovec 会按 Linux 原始规则顺序消费。
- local 与 remote 的 iov 数量可以不同。
- 遇到部分复制时，返回已复制字节数；没有任何字节成功时返回错误。

## 内核读写范围

当前内核侧只保留读写能力：

- 注册字符设备 `rwmem`。
- 根据目标 PID 获取目标进程。
- 解析目标进程虚拟地址到物理地址。
- 读取：物理地址 -> 当前进程用户缓冲区。
- 写入：当前进程用户缓冲区 -> 物理地址。

已移除能力：

- Rust CLI / librwmem
- CEServer
- 硬件断点
- 寄存器读写
- 单步执行
- maps 查询
- perf patch

## logcat 验证

过滤：

```sh
adb logcat -s rwmemLib5Exec rwmemHook
```

代理启动成功：

```text
rwmemLib5Exec: exec proxy lib5.so started pid=...
rwmemLib5Exec: exec proxy directory: ...
rwmemLib5Exec: LD_PRELOAD=.../libKernelGg.so
rwmemLib5Exec: exec primary lib5: .../lib5.primary.so
```

hook so 加载成功：

```text
rwmemHook: libKernelGg loaded pid=...
rwmemHook: syscall/process_vm hooks initialized
```

首次命中读写：

```text
rwmemHook: ... hook active: captured first process_vm_readv
rwmemHook: ... hook active: captured first process_vm_writev
rwmemHook: connected to /dev/rwmem
```

这三类日志都出现时，说明 `exec proxy -> LD_PRELOAD -> process_vm hook -> /dev/rwmem` 链路已经打通。

## 常见问题

### `exit value: 132`

通常是把普通 shared library 当可执行文件运行导致。当前 `lib5.so` 已改为 PIE executable wrapper，用来适配 GG 的 `exec lib5.so` 行为。

### `open /dev/rwmem failed`

说明 hook 已加载并命中了 `process_vm_*`，但无法打开内核设备。检查模块加载、设备节点和权限。

### `errno=14`

`14` 是 `EFAULT`。扫描不可读、未映射、已释放或无法解析到物理页的地址时会出现。该错误本身不代表 hook 失败；判断链路是否可用应看可读地址是否能成功返回。

### 只看到 `libKernelGg loaded`，没有 readv/writev

说明 so 已加载，但当前进程还没有走到 `process_vm_readv/writev()` 或 `syscall(__NR_process_vm_readv/writev)`。需要触发 GG 的实际扫描或读写逻辑。

### hook 没有捕获调用

当前方案依赖 `LD_PRELOAD` 覆盖动态符号。显式 `syscall(__NR_process_vm_*)` 和动态链接到 libc `process_vm_readv/writev()` 的路径都会被捕获；若原始代码直接内联 `svc #0`，或静态链接/隐藏绑定绕过动态符号解析，则不会被本 hook 捕获。

## 后续接入内核源码

后续接入 Android 内核源码时，建议按以下方式处理：

```text
kernel_source/
└── drivers/
    └── rwMem/
        ├── Makefile
        ├── api_proxy.h
        ├── include/rwmem_uapi.h
        ├── phy_mem.h
        ├── sys.c
        ├── sys.h
        └── ver_control.h
```

然后在目标内核的上层 `Makefile` / `Kconfig` / 模块接入点中加入 `rwMem`。不同 Android 内核版本的页表 helper、权限位和 `class_create` API 可能存在差异，需要以后续目标内核源码为准调整。

## 当前边界

- 当前源码面向 Android arm64。
- 本文档描述源码结构、编译入口、部署方式和运行链路。
- 本项目不提供独立注入器；当前使用 GG 自身 `exec lib5.so` 的链路加载 hook。
- 当前分支已完成源码整合和文档整理；内核源码集成、内核编译和最终设备适配留到后续接入目标内核时处理。
