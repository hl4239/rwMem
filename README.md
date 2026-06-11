# rwMem process_vm Hook

本项目用于把 GG 对 `process_vm_readv` / `process_vm_writev` 的调用，无感转发到本项目的 Android arm64 内核读写模块。用户态仍按原逻辑发起 `process_vm_*`，hook 层把请求转换为 `/dev/rwmem` ioctl，内核模块再完成目标进程内存读写。

当前方案已经按 GG 的实际启动方式调整：GG 会直接 `exec lib5.so`。因此本项目生成的 `lib5.so` 是一个 AArch64 PIE 可执行代理，不是普通 shared library。

## 当前架构

```text
GG exec lib5.so
  -> 本项目 lib5.so 可执行代理启动
  -> 设置 LD_PRELOAD=同目录/libKernelGg.so
  -> execve 同目录/lib5.primary.so
  -> GG 原始 lib5.primary.so 继续运行
  -> libKernelGg.so hook syscall() 与 process_vm_readv/writev()
  -> 捕获 process_vm_readv / process_vm_writev 调用
  -> 转为 /dev/rwmem ioctl
  -> rwMem 内核模块读写目标进程内存
```

## 目录结构

```text
rwMem/
  内核模块源码，只保留字符设备、ioctl ABI、页表解析和物理内存读写逻辑。

rwMem/include/rwmem_uapi.h
  内核态与用户态共用的 ioctl ABI。

user_hook/
  用户态可执行代理 lib5.so 与 syscall hook 库 libKernelGg.so。

docs/process_vm_rwmem_hook.md
  详细实现、部署、日志验证和后续接入说明。
```

已清理旧 Rust CLI、CEServer、硬件断点、寄存器/单步、maps 查询、perf patch 等无关功能。

## 用户态产物

在 `user_hook/` 编译后会得到：

```text
user_hook/libs/arm64-v8a/lib5.so
user_hook/libs/arm64-v8a/libKernelGg.so
```

职责：

- `lib5.so`：替换 GG 原始 `lib5.so` 的可执行代理。
- `libKernelGg.so`：hook `syscall()`、`process_vm_readv()`、`process_vm_writev()` 并把 `process_vm_*` 转为 ioctl 的 so。
- `lib5.primary.so`：不由本项目生成，需要把 GG 原始 `lib5.so` 重命名得到。

## 编译用户态

```sh
cd /home/helon/rwMem/user_hook
export NDK_BUILD=/home/helon/android-ndk-r26c/ndk-build
./build.sh
```

`build.sh` 会调用 `ndk-build`，并把生成的可执行文件 `libs/arm64-v8a/lib5` 复制为 `libs/arm64-v8a/lib5.so`。

期望文件类型：

```text
lib5.so        ELF 64-bit LSB pie executable, ARM aarch64
libKernelGg.so ELF 64-bit LSB shared object, ARM aarch64
```

## 部署方式

在 GG 实际运行目录中放置：

```text
GG-xxxx/
├── lib5.so           # 本项目生成的可执行代理
├── libKernelGg.so    # 本项目生成的 syscall hook so
└── lib5.primary.so   # GG 原始 lib5.so 重命名
```

权限建议：

```sh
chmod 755 lib5.so lib5.primary.so
chmod 644 libKernelGg.so
```

同时确认 `/dev/rwmem` 已存在，并且运行 GG lib5 的进程有权限打开该设备节点。

## 日志验证

过滤日志：

```sh
adb logcat -s rwmemLib5Exec rwmemHook
```

正常链路应看到：

```text
rwmemLib5Exec: exec proxy lib5.so started pid=...
rwmemLib5Exec: LD_PRELOAD=.../libKernelGg.so
rwmemLib5Exec: exec primary lib5: .../lib5.primary.so
rwmemHook: libKernelGg loaded pid=...
rwmemHook: syscall/process_vm hooks initialized
rwmemHook: ... hook active: captured first process_vm_readv
rwmemHook: ... hook active: captured first process_vm_writev
rwmemHook: connected to /dev/rwmem
```

如果出现 `errno=14`，含义是 `EFAULT`。扫描未映射、不可读或当前无法解析物理页的地址时会出现该错误，不等于 hook 链路失败。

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

ioctl：

- `RWMEM_IOCTL_READ_MEM`：目标进程 `remote_addr` -> 当前进程 `local_addr`
- `RWMEM_IOCTL_WRITE_MEM`：当前进程 `local_addr` -> 目标进程 `remote_addr`

`flags` 当前必须为 `0`。ioctl 返回实际处理字节数；完全失败返回负 errno；部分成功返回已处理字节数。

## 重要限制

- 当前用户态只支持 Android arm64。
- hook 生效范围是被 `LD_PRELOAD` 加载 `libKernelGg.so` 的进程。
- 显式 `syscall(__NR_process_vm_*)` 和动态链接到 libc `process_vm_readv/writev()` 的调用都会被捕获。
- 如果目标代码直接内联 `svc #0`，或静态链接/隐藏绑定绕过动态符号解析，该路径不会进入本 hook。
- 本项目不负责注入目标 APP。当前适配方式依赖 GG 自身 `exec lib5.so` 的启动链路。

更多部署和排错细节见 [docs/process_vm_rwmem_hook.md](/home/helon/rwMem/docs/process_vm_rwmem_hook.md)。

内核读写原理、与 `process_vm_readv` 的对比，以及为什么本项目方案不会让目标进程闪退，见 [docs/kernel_rw_principle.md](/home/helon/rwMem/docs/kernel_rw_principle.md)。
