# rwMem 内核读写原理与 process_vm_readv 对比

本文记录本项目内核读写模块的实现原理，以及它与 Linux 内核原版 `process_vm_readv` / `process_vm_writev` 的差异，并解释为什么在 Android 上对目标进程（普通用户态、无 root）使用本项目方案时目标不会被杀掉，而直接使用 `process_vm_readv` 经常导致目标闪退。

## 一、本项目的内核读写原理

代码集中在 `rwMem/phy_mem.h` 与 `rwMem/sys.c`，核心是 **"页表行走 → 物理地址 → 物理内存直读直写"**：

1. **拿到目标进程 mm**：`get_task_mm(task)`（`phy_mem.h:69`），仅用于获取 mm 引用，不持 `mmap_lock`。
2. **手动遍历页表** `pgd → p4d → pud → pmd → pte`（`phy_mem.h:74-127`），把目标虚拟地址翻译成物理页帧 + 页内偏移：

   ```c
   page_addr   = page_to_phys(pte_page(*pte));
   page_offset = virt_addr & ~PAGE_MASK;
   paddr       = page_addr | page_offset;
   ```

3. **临时翻 PTE 权限位**：写之前若 PTE 是只读，调用 `change_pte_write_status(pte, true)`（即 `pte_mkwrite`），写完再 `pte_wrprotect` 还原（`phy_mem.h:182-199`、`sys.c:88-100`）。读路径同理处理 `pte_read`。
4. **物理地址直接读写**：用 `xlate_dev_mem_ptr` 把物理地址映射成可访问的内核虚拟地址，再用 `probe_kernel_read` / `copy_to_user` / `copy_from_user` 搬运（`phy_mem.h:238-348`），本质上走 `drivers/char/mem.c`（即 `/dev/mem`）那一套通道。
5. **按页分块循环**：每次只处理一页内剩余的字节，跨页时重新解析 PTE（`sys.c:33-63`）。

入口是 `/dev/rwmem` 字符设备的 `RWMEM_IOCTL_READ_MEM` / `RWMEM_IOCTL_WRITE_MEM`，由 user_hook 把 `process_vm_readv/writev` 调用拦截后重投递进来。

## 二、内核原版 process_vm_readv 的实现路径

源码位于 `mm/process_vm_access.c`。核心流程：

1. 拿到目标进程 `task` / `mm`，**加 `mmap_lock` 读锁**。
2. 用 **`get_user_pages_remote()`**（GUP）把目标地址对应的 `struct page` **pin 住**。GUP 内部会：
   - 校验 VMA 权限（写时必须 `VM_WRITE`，且非 `VM_IO/VM_PFNMAP`）。
   - 缺页时触发 `handle_mm_fault`，把页 swap in 或按需分配。
   - 写访问携带 `FOLL_WRITE`，遇到只读页正常走 COW 或失败。
3. 对 pin 住的 page 用 `kmap` 临时映射，再用 `copy_page_to_iter` / `copy_page_from_iter` 在本地 iov 与远端页之间拷贝。
4. `put_page` 释放引用，`mmap_unlock` 退出。

## 三、关键区别对照

| 维度 | rwMem | 内核 process_vm_readv |
|---|---|---|
| 地址翻译 | 手写遍历 pgd→pte 自取物理地址 | `get_user_pages_remote()` 合规 GUP |
| 物理访问 | `xlate_dev_mem_ptr` + `probe_kernel_read`（`/dev/mem` 风格） | `kmap` page + `copy_page_to/from_iter` |
| 锁 | 不持 `mmap_lock`，裸跑页表 | 全程持 `mmap_read_lock` |
| 引用计数 | 不 pin page，存在与页表并发改动的竞争窗口 | `get_user_pages` 增加 refcount，pin 住 |
| 权限检查 | 绕过 VMA 权限，直接翻 PTE 写位 | 严格按 VMA 权限校验 |
| 缺页处理 | PTE 为空直接返回 EFAULT，不触发 fault | 触发 fault handler，按需载入或 COW |
| 副作用 | 仅临时翻 PTE 标志位 | 触发缺页分配、COW 拆分、TLB shootdown |
| 目标可见统计 | RSS / PSS / Shared_Clean 全部不变 | RSS 暴涨、PSS 增加、Shared_Clean 减少 |

## 四、关于 "未映射" 与 "换出" 两种缺失页

| 情况 | PTE 状态 | 数据物理上在哪 | 本项目行为 | process_vm_readv 行为 |
|---|---|---|---|---|
| 从未访问的匿名页 | `pte_none` | 没数据（概念上是 0） | 失败 EFAULT | 触发 fault 分配零页，读到 0 |
| 从未访问的文件页 | `pte_none` | 在磁盘文件里 | 失败 EFAULT | 触发 fault 读文件，返回文件内容 |
| 匿名页换到 swap/zRAM | 非 `pte_none`、非 `pte_present`（swap entry） | swap 分区 / zRAM 压缩区 | 失败（pfn 无效） | 从 swap 换回，正常读 |
| 干净文件页被回收 | `pte_none` | 在磁盘原文件里 | 失败 EFAULT | 重新从文件读入，正常读 |
| 已在内存的页 | `pte_present` 为真 | RAM 某页 | 成功 | 成功 |

这是 README 中 `errno=14 (EFAULT)` 的来源 —— 扫描大段地址空间时大量 "未映射 / 已换出" 的页都会持续命中这条失败路径，**不代表 hook 链路失败**。

## 五、为什么目标进程使用本项目不会闪退

GG / CE 类工具的实际负载是扫描几百 MB 到几 GB 的虚拟地址空间。同样的工作量下，原版 `process_vm_readv` 经常把目标杀掉，本项目则不会。原因按影响排序：

### 1. 不触发缺页 → 不引发目标 RSS 暴涨 → 不被 LMK 杀掉

这是 Android 上**最主要的原因**。

`process_vm_readv` 内部走 `get_user_pages_remote()`，对每个未映射页都会触发 `handle_mm_fault`：

- 匿名 VMA 的未触摸页 → 内核分配 zero page / 真实物理页挂上去
- 文件映射未读入页 → 从磁盘读入并挂上去
- 被换出的页 → 从 zRAM / swap 换回来

结果是**仅扫描一遍目标的虚拟地址空间，目标 RSS 就会从 500 MB 飙到 2 GB+**。后果：

1. **Android LMKD** 看到 App 占用爆表，把它列为优先回收对象，直接 `SIGKILL`。
2. 设备内存紧张时触发内核 OOM killer。
3. zRAM 反复压缩/解压使 CPU 飙升导致 ANR，被系统杀死。

从用户视角就是 "闪退"，本质是 Android 系统判定目标占用异常后主动杀死。

本项目页表遍历到任意一级 `_none` 就直接 `goto out` 返回 0，**绝不调用 `handle_mm_fault`**：

```c
if (pte_none(*pte)) goto out;
```

目标进程 RSS 完全不变，LMK 看不到任何异常。

### 2. 不持目标 mmap_lock → 不卡住目标自身

`process_vm_readv` 每次调用都要 `mmap_read_lock(target_mm)`。在 GG 高频扫描期间，目标进程任何要拿写锁的操作都会被排队：

- `mmap` / `munmap` / `mprotect`（动态库加载、JIT 代码页分配）
- `brk`（堆扩展）
- `madvise` 改 VMA 属性
- 部分缺页路径分配新页

游戏通常带 JIT（V8、Hermes、Mono、ART jit），频繁分配纹理/资源，这些操作被卡住后：

- 主线程卡顿 → Choreographer 检测到掉帧 → ANR
- 渲染线程超时 → 部分游戏的看门狗线程直接 `abort()`
- Mono GC stop-the-world 阶段持锁失败 → 异常崩溃

本项目 `get_task_proc_phy_addr` **完全不持 `mmap_lock`**（仅 `get_task_mm` + `mmput` 拿引用），目标 mm 操作完全自由，感知不到任何阻塞。代价是页表遍历期间可能撞上目标侧并发改页表的竞争窗口，工程上大多数场景撞不上但**理论存在**。

### 3. 不破坏 COW / 不增加 page pin

`process_vm_writev` 通过 `get_user_pages_remote(FOLL_WRITE)` 写**共享的只读页**（如 `.text`、与 zygote 共享的页）会触发 **COW 拆分**：

- 原本和 zygote / 其他进程共享的物理页，被复制一份私有副本
- 目标 RSS / PSS 进一步增长
- 触发 `mmu_notifier`、TLB shootdown 等额外开销

本项目走 `set_pte(pte, pte_mkwrite(*pte))` 直接翻写保护位，写完再翻回去：

```c
set_pte(pte, pte_mkwrite(*pte));   // 临时去掉只读
// ... 物理内存直接写 ...
set_pte(pte, pte_wrprotect(*pte)); // 恢复只读
```

物理页还是原来那一页，**没有发生 COW**。这本质上比 `process_vm_writev` 更激进（共享页会被悄悄改），但目标进程从可见统计上看完全察觉不到。

### 4. 用户态可见统计不变 → 规避部分反作弊间接检测

部分游戏的反作弊会通过间接指标检测被外部读写：

- `/proc/self/status` 的 `VmRSS` 短时间异常增长
- 主线程帧时间统计异常（mmap_lock 卡过）
- `/proc/self/smaps` 的 `Shared_Clean` 突然减少（COW 被破坏的信号）

`process_vm_readv` 路径上述指标全中；本项目走的是页表 + 物理内存通道，**这些用户态可见的指标全都不动**。从被读进程的视角看，自己什么都没发生过——内存内容确实被改了，但 `/proc` 统计完全干净。

## 六、一句话总结

> `process_vm_readv` 走的是合规 mm 通道，会带来**正常的副作用**（缺页换入、COW 拆分、持锁、RSS 增长）。这些副作用在被高频大范围扫描时会让目标看上去 "中毒"，进而被 Android 系统（LMK / ANR）或目标自身的反作弊机制干掉。
>
> 本项目绕过 mm 子系统，**只读物理页、只翻 PTE 标志位**，目标进程的 RSS、锁状态、COW 共享、`/proc` 统计一律不变，自然也就没人会把它杀掉。

代价：

- 换出页 / 未映射页一律读不到，只能等目标自己访问过这些页之后才能读。
- 页表行走不持锁，存在与目标侧并发改页表的竞争窗口（理论风险）。
- 写共享页会"穿透"COW，影响范围超出单一目标进程（理论上其他共享同一份物理页的进程也会看到改动）。
