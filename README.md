# rwMem process_vm Hook

本项目是独立的王者定制分支，模块名为 `rwMemWz`，设备节点为
`/dev/rwmem_wz`，可与原版 `rwMem` 和 `/dev/rwmem` 同时存在。用户态仍按原逻辑
发起 `process_vm_*`，hook 层把请求转换为定制设备 ioctl。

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
  -> 转为 /dev/rwmem_wz ioctl
  -> rwMemWz 内核模块读写目标进程内存
```

## 目录结构

```text
rwMem/
  内核模块源码，包含内存读写和精简的 ARM64 执行 tracepoint。

rwMem/include/rwmem_uapi.h
  内核态与用户态共用的 ioctl ABI。

user_hook/
  用户态可执行代理 lib5.so 与 syscall hook 库 libKernelGg.so。

docs/process_vm_rwmem_hook.md
  详细实现、部署、日志验证和后续接入说明。
```

通用 tracepoint 提供按进程和指令地址添加/删除、完整寄存器上下文、批量读取和
清空事件。王者绘制定制分支另外提供紧凑坐标事件，在命中时原子采集坐标和玩家
身份。两类接口都没有暂停、调试单步、条件表达式、栈采集、maps 查询或周期线程
刷新。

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

同时确认 `/dev/rwmem_wz` 已存在，并且运行 GG lib5 的进程有权限打开该设备节点。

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
rwmemHook: connected to /dev/rwmem_wz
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
- `RWMEM_IOCTL_TRACE_ADD`：将执行 tracepoint 注册到目标进程当前全部线程
- `RWMEM_IOCTL_TRACE_REMOVE`：按返回的 `id` 删除 tracepoint
- `RWMEM_IOCTL_TRACE_READ_BATCH`：批量读取线程 ID 和 ARM64 寄存器上下文
- `RWMEM_IOCTL_TRACE_CLEAR`：清空当前文件会话的事件队列
- `RWMEM_IOCTL_WZ_POSITION_ADD/REMOVE`：注册/删除王者远端坐标提交专用 tracepoint
- `RWMEM_IOCTL_WZ_POSITION_READ_BATCH`：读取紧凑的原子坐标与 CoreSeq 事件
- `RWMEM_IOCTL_WZ_POSITION_CLEAR`：清空王者坐标事件队列

`flags` 当前必须为 `0`。ioctl 返回实际处理字节数；完全失败返回负 errno；部分成功返回已处理字节数。

tracepoint ABI 版本为 `RWMEM_TRACE_ABI_VERSION=1`。添加参数只包含 `pid` 和
4 字节对齐的指令地址；`registered_threads` 返回实际注册线程数。每条事件包含
`seq`、`timestamp_ns`、`pid`、`tid`、`pc`、`x0-x30`、`sp` 和
`pstate`。队列按打开的文件会话隔离，首次添加时才分配，容量 1024 条，单次最多
批量读取 256 条。

王者坐标接口使用独立队列。硬件断点命中时直接从当前目标线程地址空间执行
无缺页读取，原子保存：

- `x1` 指向的 VInt3 `x/y/z`
- `x0` PositionWrapper 地址（仅保留作诊断）
- `x21` 与 `x23` 两份稳定 owner handle
- `[handle+0x00]` owner、`[handle+0x08]` CoreSeq
- `[owner+0x0c]` CoreSeq、`[owner+0xa0]` ObjID

专用 ABI 当前为 `RWMEM_WZ_POSITION_ABI_VERSION=3`。只有坐标有效、两份 handle
都能通过 owner CoreSeq/ObjID 校验，并且两份身份完全相同时，事件才会进入队列。
生产 hook 固定在 `libGameCore+0x2A6620C`，因此事件来自主远端同步提交路径；
PositionWrapper 不再参与身份归属。

LG G8X / mh2lm LineageOS 20 内核模块编译：

```sh
./build_rwmem_lgg8x_mh2lm_lineage20.sh
```

产物位于 `out/lgg8x-mh2lm-lineage20/rwMemWz.ko`。

小米 14 / houji 当前运行 GKI 内核模块编译：

```sh
./build_rwmem_houji_running_gki.sh
```

产物位于 `out/houji-running-gki/rwMemWz.ko`，构建脚本会校验其
`vermagic` 和 `__this_module` 布局是否匹配当前手机内核。

## 重要限制

- 当前用户态只支持 Android arm64。
- tracepoint 添加时覆盖目标进程当时存在的全部线程；之后新建线程需要重新添加。
- hook 生效范围是被 `LD_PRELOAD` 加载 `libKernelGg.so` 的进程。
- 显式 `syscall(__NR_process_vm_*)` 和动态链接到 libc `process_vm_readv/writev()` 的调用都会被捕获。
- 如果目标代码直接内联 `svc #0`，或静态链接/隐藏绑定绕过动态符号解析，该路径不会进入本 hook。
- 本项目不负责注入目标 APP。当前适配方式依赖 GG 自身 `exec lib5.so` 的启动链路。

更多部署和排错细节见 [docs/process_vm_rwmem_hook.md](/home/helon/rwMem/docs/process_vm_rwmem_hook.md)。
