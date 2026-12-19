# NX300 硬件 JPEG（/dev/d4_jpeg、/dev/d4_sma）内核离线核验报告

- 日期：2026-12-18
- 方式：**纯离线、只读本地文件**；未连接相机、未执行任何设备操作、未修改任何源码。
- 主要依据：
  - 原厂内核源码：`D:\nx300work\third_party\samsung-nx-kernel`（Linux 3.5.0 + DRIMe4，含 NX300/NX2000/NX300 板级文件）
  - 相机实机元数据：`D:\nx300work\camdump\meta\{dmesg.txt,dev.txt,cmdline.txt,lib_firmware.txt}`、`D:\nx300work\camroot`
  - 原厂库：`D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\`（libudd.so.3.1、libmmfhal.so.0、libsys-mmap-manager.so 等）
  - 旧 harness 源码：`D:\workbuddy\2026-10-16-19-57-08\daemon-build\{jpeghelper.c,jpegsrv.c,jpegctl.c,smaprobe.c,hw.cfg}` 及旧文档 `D:\workbuddy\2026-10-16-19-57-08\docs\nx300-params-reverse-engineering.md:620-837`
- 标记约定：**【源码确认】**=内核/库反汇编/元数据直接可见；**【推断】**=由代码/硬件行为推断，无数据手册或实机复测确认；**【旧实测】**=仅来自旧 harness 记录，本次无法离线证实。

---

## 0. 结论速览

| 问题 | 结论 | 依据等级 |
|---|---|---|
| `/dev/d4_jpeg` 是什么 | **只是 KDD 控制垫片**：把 JPEG 寄存器物理窗映射给用户态 + 时钟门控 + IRQ 挂钩 + completion/status；**没有任何编码、缓冲、格式、分辨率、质量、缩放逻辑**，`read/write` 是空桩 | 【源码确认】`d4_jpeg_ioctl.c:114-130,140-243,255-272` |
| 是否允许用户态任意输入/输出缓冲 | **允许**。内核不校验；真正编程寄存器的 `libudd` 把调用者传入的 p1/p2/p3/p4、输出 buf、宽高、量化表地址全部写入硬件寄存器（输入/输出地址经 `/dev/d4_bma` `BMA_VIRT_TO_PHYS` → `d4_uservirt_to_phys()` 转物理地址） | 【源码确认】`d4_jpeg_ioctl.c`；【反汇编确认】`libudd.so.3.1` `jpeg_set_yuv_stream`/`jpeg_do_encoder`/`bma_virt_to_phys` |
| 是否只能编相机固件自己的实时画面/OTF 源 | **否**。内核与 `libudd` 中都不存在“固定取景源 / OTF / ISP 直写”路径；JPEG 是独立 bus-master DMA 编码器，源/目的地址来自寄存器 0x814–0x838。旧结论“输入被完全忽略”与代码矛盾 | 【源码/反汇编确认】无固定源；【推断】旧绿噪声是缓存一致性/地址/时序问题 |
| 分辨率/质量/缩放 | 内核完全不校验。`libudd` 直接把 width/height 写 0x810/0x40C，把 `param[3]` 指向的 4×16 个 u32 量化表写 0x41C..0x518；宽高 16 对齐是库/硬件约束（内核不查）；**无缩放寄存器/逻辑** | 【源码确认】内核；【反汇编确认】libudd；16 对齐为【旧实测】/【推断】 |
| `/dev/d4_sma` 是否 bump 不回收 | **不是**。`SMA_ALLOC` 走 `d4_cma_alloc()`→`dma_alloc_writecombine()`；`SMA_FREE`/`SMA_FREE_PHYS` 走 `d4_cma_free()`→`dma_free_writecombine()` 真正归还 CMA 位图。**但**：`close(fd)`/进程退出**不会**自动释放；且内核 boot 时 `sma_probe` 已预占 395 MiB，**400 MiB CMA 只剩约 5 MiB** 给直接 `SMA_ALLOC` | 【源码确认】`d4_sma.c:41-64`、`d4_sma_ctrl_dd.c:57-105`、`d4-cma.c:41-133`、`d4_cma.h:33-39` |
| 与相机拍照/预览冲突 | **同一个硬件实例、同一 IRQ 21、全局静态状态、无锁、IRQ 独占且 fd 释放不 `free_irq`**。相机拍照也经 `libmmfhal→libudd→/dev/d4_jpeg`；并发使用会互相覆盖寄存器/复位硬件，持有 fd 者崩溃可永久占死 IRQ。风险高 | 【源码确认】`d4_jpeg_ctrl_dd.c:58-94,104-128,143-175,185-188`、`d4_jpeg_ioctl.c:84-105`、libudd 反汇编 |
| 驱动有无错误恢复/复位接口 | **没有**。`jpeg_k_reset()`/`jpeg_reset()`/`jpeg_dma_reset()` 均未从 ioctl 暴露，`jpeg_reset()` 只在 `#if 0` 死代码里出现；超时 10s 后无内核复位。用户态只能自己通过 mmap 寄存器写复位序列（libudd 在 `jpeg_init` 里做） | 【源码确认】`d4_jpeg_ctrl_dd.c:379-472,517-589` |
| 固件 | JPEG/SMA 不使用任何可下载固件；根文件系统 `/lib/firmware` 为空，内核仅 MFC 调 `request_firmware` | 【源码/元数据确认】 |

---

## 1. 硬件地址、中断、时钟、配置、设备节点

### 1.1 地址与资源 【源码确认】

| 项 | 值 | 位置 |
|---|---|---|
| JPEG 物理基址 | `0x500A0000`（`DRIME4_PA_JPEG`） | `arch/arm/mach-drime4/include/mach/map.h:218` |
| TOP（时钟/公共）窗 | `0x500A0000`，大小 `0x8`（`DRIME4_JPEG_CLOCK_SIZE`） | `map.h:86`；`dev-jpeg.c:17-21` |
| CTRL/IP/IF 窗 | `0x500A1000` 起，end=`0x500A0000+0x2000+0x800+0x58-1` → 大小 `0x1858` | `dev-jpeg.c:22-26`；`map.h:89-93` |
| 子块偏移 | ACC=`0x0..0x10`；IP=`0x400` size `0x2C8`；IF=`0x800` size `0x58`；XR=`0x2000` size `0x80`（XR 驱动未编译） | `map.h:85-95`、`dev-jxr.c:18-19` |
| 中断 | `IRQ_JPEG = 21` | `arch/arm/mach-drime4/include/mach/irqs.h:39`、`dev-jpeg.c:27-31` |
| 内核资源映射 | probe/resume 对 res[0] `0x500A0000..+7` 与 res[1] `0x500A1000..0x500A2857` 做 `request_mem_region`+`ioremap` | `d4_jpeg.c:49-98,174-189,357-370` |

### 1.2 时钟 【源码确认】

- `jpeg_clk`：`name="jpeg"`、`lookup.dev_id="d4_jpeg"`、`flags=CLK_SEL_FREQ|CLK_GCON`、`freq_reg=GCLKSEL2[7:4]`、`con_reg=GCLKCON1[9]`（即门控位 GCLKCON1 bit9）。
  - 位置：`arch/arm/mach-drime4/clock.c:1184-1205,1736`
- 频率源表（`jpeg_freq_table`）：`lcdpll_fout_div2`、`syspll2_fout_div3`、`clk_xtl_hdmi`、`mclk` 的组合（`clock.c:1184-1194`）。`clk_set_rate()` 用 `round_rate` 选最近的一档，不是任意连续频率。
- `clk_enable/clk_disable` 由本平台自维护 `clk->refcnt`（`clock.c:169-237`）；`clk_get/clk_put` 在 ARM 无 `HAVE_MACH_CLKDEV` 时是 no-op（`arch/arm/include/asm/clkdev.h:20-23`；`ARCH_DRIME4` 未 select `HAVE_MACH_CLKDEV`，见 `arch/arm/Kconfig:907-924`），因此源码里 `clk_get` 后未 `clk_put` 不会造成引用计数泄漏。

**打开/关闭 `/dev/d4_jpeg` 的时钟语义**（`d4_jpeg_ioctl.c:44-105` + `d4_jpeg_ctrl_dd.c:489-512`，`CONFIG_PMU_SELECT=y`）：

- 首次 `open()`：`d4_kdd_open(KDD_JPEG)==KDD_OPEN_FIRST` → `jpeg_k_pmu_on_off(K_JPEG_OFF)`（命名反着写）→ 进入 `else` 分支：`clk_get("jpeg"); clk_enable(); clk_set_rate(216 MHz)`。即 **open 即开 JPEG 时钟**。
- 最后一次 `release()`：`KDD_CLOSE_FINAL` → `jpeg_k_pmu_on_off(K_JPEG_ON)` → `clk_disable()`。
- `KDD_JPEG` 最多允许 `MAX_KDD_OPEN_CNT=100`（`d4_opener_type.h:14`、`d4_opener_ctrl_dd.c:55-99`）；超过时仅打印，`open()` 仍返回 0（`d4_jpeg_ioctl.c:65-67`）。

### 1.3 配置（`arch/arm/configs/drime4_defconfig`）【源码确认】

| 配置 | 值/说明 |
|---|---|
| `CONFIG_DRIME4_JPEG=y` | 第 1377 行；`drivers/media/video/drime4/jpeg/Makefile:6-8` 编译 `d4_jpeg.o d4_jpeg_ioctl.o d4_jpeg_ctrl_dd.o` |
| `CONFIG_DRIME4_JPEG_XR` | 未设置（第 1378 行）→ 不注册 `d4_jpeg_xr`，避免与 JPEG 共用 IRQ 21 |
| `CONFIG_DRIME4_SMA=y` | 第 1366 行 |
| `CONFIG_PMU_SELECT=y` / `CONFIG_RMU_DEV=y` | 第 1128/1126 行（走 `jpeg_k_pmu_on_off` 的 PMU_SELECT 分支） |
| `CONFIG_SCORE_SUSPEND=y` / `FAST_BOOT=y` / `FAST_RESUME=y` | 第 527/533/535 行（dmesg 看到的是 resume 路径，`d4_jpeg.c:447-451` `fast_dev_initcall`） |
| `CONFIG_CMA=y`，`CONFIG_CMA_SIZE_MBYTES=8`，`CONFIG_CMA_ALIGNMENT=4` | 第 680/686/691 行；全局 CMA 8 MiB + 板级 SMA 专属 400 MiB |
| `CONFIG_HZ=200`，`CONFIG_PREEMPT=y` | 第 450/448 行（影响 completion 超时换算，见 §2.3） |
| `CONFIG_VMSPLIT_3G=y`、`CONFIG_ARM_PATCH_PHYS_VIRT=y` | 第 441/18 行；`PLAT_PHYS_OFFSET=PAGE_OFFSET=0xC0000000`（`arch/arm/mach-drime4/include/mach/memory.h:19`、`map.h:114`）→ **DRAM 内核直接映射 VA 与 PA 数值相同**，这是很多驱动/缓存接口行为的关键前提 |

### 1.4 实机元数据佐证 【元数据确认】

- `D:\nx300work\camdump\meta\dev.txt:18`：`crwxrwxrwx 1 root device 10,111 d4_jpeg`
- `dev.txt:25`：`crwxrwxrwx 1 root device 10,62 d4_sma`（两者均 0666，任何本地进程可打开）
- `dmesg.txt:6-11`：
  - `cma: dma_declare_contiguous(size 19000000, base c6800000, limit 00000000)`
  - `cma: CMA: reserved 400 MiB at c6800000`
  - `cma: dma_contiguous_reserve: reserving 8 MiB for global area` → `reserved 8 MiB at df800000`
- `dmesg.txt:27-28`：`Memory: 512MB total`，`94192k available, 430096k reserved`（400M+8M CMA 预留后普通区仅约 92 MiB）
- `dmesg.txt:196-197`：`Register CMA nosave region` / `PM: Registered nosave memory: 00000000c6800000 - 00000000df300000`（0xC6800000+0x18B00000=0xDF300000，正好 395 MiB，对应 `CMA_REGION1_SMA_SIZE`）
- `dmesg.txt:605-613`：`[ jpeg resume start ]` → `d4_jpeg d4_jpeg: probe success.` → `[ jpeg resume end ]`；无 jpeg/sma 报错。
- `cmdline.txt:1`：`mem=512M ...`（与 `PLAT_PHYS_OFFSET=0xC0000000` 的 0xC0000000–0xE0000000 512 MiB 吻合）。
- 固件：`D:\nx300work\camdump\meta\lib_firmware.txt` 显示 `/lib/firmware` 只有空 `.gitignore`；`drivers/media/video/drime4` 下 `request_firmware` 仅 MFC 使用；`CONFIG_DRIME4_JPEG` 无固件加载代码。

> 说明：CMA 预留 + nosave 区间与 `d4_cma.h` 常量完全一致，可认为内核源码、配置与实机固件匹配（未做 vmlinux 哈希比对，属高置信度匹配）。

---

## 2. `/dev/d4_jpeg` 驱动接口全貌

### 2.1 文件与 fops 【源码确认】

`drivers/media/video/drime4/jpeg/d4_jpeg_ioctl.c:274-281`：

```c
const struct file_operations jpeg_ops = {
    .open = d4_jpeg_open,
    .release = d4_jpeg_release,
    .read = d4_jpeg_read,      /* return 0 空桩 (114-117) */
    .write = d4_jpeg_write,    /* return 0 空桩 (127-130) */
    .unlocked_ioctl = d4_jpeg_ioctl,
    .mmap = d4_jpeg_mmap,
};
```

misc 设备名 `"d4_jpeg"`（`d4_jpeg.c:31-35`、`arch/arm/mach-drime4/include/mach/jpeg/d4_jpeg.h:14`）。

### 2.2 ioctl 命令表（头文件 `include/media/drime4/jpeg/d4_jpeg_ioctl.h:17-32` 计算值）【源码确认】

| 宏 | 值 | 参数/返回结构 | 驱动实现与语义 |
|---|---|---|---|
| `JPEG_IOCTL_OPEN_IRQ` | `0x00006a01` | 无 | `request_irq(21, d4_Jpeg_IRQ, IRQF_DISABLED, "d4_jpeg", jpegDev)`（`ctrl_dd.c:104-115`）。**独占 IRQ，不共享；返回值在 ioctl 里被丢弃**（`ioctl.c:164-166`） |
| `JPEG_IOCTL_CLOSE_IRQ` | `0x00006a02` | 无 | `free_irq(21, jpegDev)`（`ctrl_dd.c:125-128`） |
| `JPEG_IOCTL_INIT_COMPLETION` | `0x00006a03` | 无 | `init_completion(&JpegOpCompletion)`（`ctrl_dd.c:130-133`） |
| `JPEG_IOCTL_SET_CLOCK` | `0x40046a04` | `unsigned int rate` | `clk_get("jpeg"); clk_set_rate(rate)`（`ctrl_dd.c:135-141`）。可任意改时钟档位，无锁/无权限检查 |
| `JPEG_IOCTL_REGISTER_INT` | `0x80046a05` | `signed int*` 返回 0/负 | 6 个 ACC 中断位全部使能：bit1(ERR)→`jpeg_encode_error_callback`，其余 5 位→`jpeg_callback`；写 `ACC_INT_EN`（0x04）（`ctrl_dd.c:143-160,293-326`） |
| `JPEG_IOCTL_DEREGISTER_INT` | `0x80046a06` | `signed int*` | 清 `jpegIsr[]` 并关 `ACC_INT_EN` 各位（`ctrl_dd.c:162-175,336-368`） |
| `JPEG_IOCTL_SEMAPHORE` | `0xc0086a07` | `struct JPEG_IOCTL_SEMA_INFO { unsigned long timeOut; int result; }`（8 字节） | `wait_for_completion_timeout(&JpegOpCompletion,(timeOut*20)/HZ)`，返回剩余 ticks 存 `result`（0=超时，>0=被 complete）（`ctrl_dd.c:185-188`、`ioctl.c:202-214`） |
| `JPEG_IOCTL_GET_PHYS_REG_INFO` | `0xc00c6a08` | `struct JPEG_GET_REG_INFO { enum JPEG_REG_TYPE type; struct JPEG_PHY_REG_INFO {u32 startAddr; u32 size;} info; }`（12 字节） | 返回 `JPEG_TOP_REG`: `0x500A0000/0x8`；`JPEG_CTRL_REG`: `0x500A1000/0x1858`（`type.h:65-96`、`ctrl_dd.c:198-232`） |
| `JPEG_IOCTL_CHECK_ENC_STATUS` | `0x80046a09` | `signed int*` | 返回并清零全局 `streamOverFlow`（出错时由错误回调置 `JPEG_STREAM_SIZE_OVERFLOW=-9`）（`ctrl_dd.c:274-281`、`ioctl.c:229-236`） |

ioctl 入口校验：只检查 `_IOC_TYPE(cmd)=='j'` 和 `access_ok`（`d4_jpeg_ioctl.c:140-162`），无状态机/无权限/无并发锁。

### 2.3 mmap：任意物理页映射 【源码确认】

`d4_jpeg_ioctl.c:255-272`：

```c
int d4_jpeg_mmap(struct file *file, struct vm_area_struct *vma) {
    size = vma->vm_end - vma->vm_start;
    vma->vm_flags |= VM_IO; vma->vm_flags |= VM_RESERVED;
    vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
    if (io_remap_pfn_range(vma, vma->vm_start, vma->vm_pgoff, size, vma->vm_page_prot))
        return -EAGAIN;
    return 0;
}
```

- `offset` 直接当物理页号；**不校验 pfn 范围/大小**，任何进程可把任意物理页（含寄存器、DDR 内核内存）以非缓存方式映射进用户态。
- libudd 的用法正是：`JPEG_IOCTL_GET_PHYS_REG_INFO` 取 TOP/CTRL 物理地址 → `mmap(fd, size, RW, SHARED, startAddr>>12)`（反汇编 `libudd.so.3.1` `0xd39a0`：`ioctl 0xC00C6A08` 后 `mmap`）。

### 2.4 中断、完成量、错误/超时路径 【源码确认】

`d4_jpeg_ctrl_dd.c`：

- 全局静态：`jpegIsr[6]`（58-59）、`JpegOpCompletion`（48）、`streamOverFlow`（49）、`jpegTopRegBase/jpegCtrlRegBase/jpegIrqNum/jpegDev`（32-39）——**单实例、无 per-fd 上下文、无 mutex**。
- `d4_Jpeg_IRQ()`（69-94）：
  ```c
  status = readl(jpegCtrlRegBase + 0x0C);          /* JPEG_ACC_INT_STATUS */
  if (status & 0x2) {                               /* ERR 位 */
      if (jpegIsr[1]) 1[jpegIsr]();
      writel(0x2, jpegCtrlRegBase + 0x08);          /* 只清 ERR */
  } else {
      for (cnt=0; cnt<6; cnt++)
          if (cnt != 1 && status & (1<<cnt)) {
              if (jpegIsr[cnt]) cnt[jpegIsr]();
              writel(1<<cnt, jpegCtrlRegBase + 0x08);
          }
  }
  return IRQ_HANDLED;
  ```
- 普通回调 `jpeg_callback()`（242-245）：仅 `complete(&JpegOpCompletion)`。
- 错误回调 `jpeg_encode_error_callback()`（255-272）：向 `JPEG_JP_CMD(0x400)`、`JPEG_JF_CMD(0x800)` 写停止位，`streamOverFlow = -9`，再 `complete()`。
- **超时换算**：`wait_for_completion_timeout(..., (timeOut*20)/HZ)`。`HZ=200` 时 `timeOut=20000`（libmmfhal 写死的值）= `2000 jiffies = 10 s`。
- **隐患**：
  - 若 ERR 位与其他位同时置位，第一轮只处理 ERR 并 `complete()` 一次，下一轮再处理其他位又 `complete()` 一次 → completion 计数增加，后续等待提前返回；
  - 若超时后迟到的中断才到达，`complete()` 的 done 计数遗留，下一轮等待会立即返回（libudd 反汇编中未见调用 `JPEG_IOCTL_INIT_COMPLETION` 0x00006a03；只有内核提供该 ioctl）；
  - `complete()`/`init_completion` 对全局 completion 操作，多进程并发会互相干扰。
- **模块复位/错误恢复**：`jpeg_k_reset()`（379-392）、`jpeg_reset()`（395-466）、`jpeg_dma_reset()`（468-472）没有任何 ioctl 调用点；`jpeg_reset()` 仅出现在 `jpeg_k_pmu_on_off()` 内部 `#if 0` 块（517-589）。→ **内核没有提供复位/看门狗/恢复接口**。用户态只能靠 mmap 自己写寄存器（libudd `jpeg_initialize` 调用的 `0xd372c` 会写 ctrl+0x0 = 0x7/0x0/0x7 等复位序列，与内核 dead 的 `jpeg_k_reset()` 类似）。

### 2.5 open/release 未清理 IRQ 【源码确认】

`d4_jpeg_release()`（`d4_jpeg_ioctl.c:84-105`）只做 `d4_kdd_close(KDD_JPEG)`，最终关闭时关时钟；**不会调用 `free_irq`，也不清 `jpegIsr`/不 `deregister_interrupt`**。若进程在 `JPEG_IOCTL_OPEN_IRQ` 之后崩溃/被杀，IRQ 永久保持已注册状态，之后任何进程的 `request_irq` 都返回 `-EBUSY`（`JPEG_IRQ_FAIL=-2`），且 libudd 对 `0x00006a01` 的 ioctl 返回值不检查 → 相机后续拍照将等不到中断直到超时，直至重启。

### 2.6 suspend/resume 【源码确认】

- `d4_jpeg_suspend()`（`d4_jpeg.c:266-309`）：iounmap、关时钟、释放 mem region、`kfree(jpeg_main_ctx)`（但没把全局 `jpeg_main_ctx=NULL` → 悬空指针；ioctl 不使用 `filp->private_data` 所以实际未踩到）。
- `d4_jpeg_resume()`（319-406）：重建 ctx/ioremap；`if (d4_get_kdd_open_count(KDD_JPEG) > 0)` 才 `clk_get/clk_enable/set_rate 216M`；重新 `jpeg_set_reg_ctrl_base_info()`；不重新 `request_irq`。
- 若打开过 `/dev/d4_jpeg` 的进程跨休眠仍持有 fd，resume 后会重新开时钟；否则保持关时钟，等再次 open 时打开。

---

## 3. 用户态如何驱动硬件（libudd 反汇编对照，回答“能否任意输入/输出/质量”）

内核只给寄存器窗口 + IRQ + completion；真正的编码逻辑在 `libudd.so.3.1`，由 `libmmfhal.so.0` 的 `mmf_jpeg_encode()` 调用。

### 3.1 调用链 【反汇编确认】

`libmmfhal.so.0`：
- `mmf_jpeg_encode` (`0x1aba8`) → `cHalJpeg::GetInstance` (`0xdc94`) → `cHalJpeg::Encode` (`0xd3d0`/`0x1bb44`)。
- `cHalJpeg::Encode`（`0x1bb44`）从 `tMmfYuvData` 构造 18 项参数表 `param[]`（基址 sp+0xc）：
  - `param[0]`=fmt（0/1/2）；`param[1]`=1；`param[2]`=fmt 相关标志（1 或 0）
  - `param[3]`= **量化表指针**（指向 libmmfhal 内部静态区 `r8+...+0x20`）
  - `param[4]`=width，`param[5]`=height
  - `param[7..10]`=p1/p2/p3/p4（按 fmt 重排/加 size）——**来自调用者 `tMmfYuvData`**
  - `param[13]`=`param[14]`=size
  - `param[15]`=输出缓冲 `out->buf`，`param[17]`=输出容量低 16 位（`ldrh [out+4]`）
  - `param[16]`= `20000`（**这是 `JPEG_IOCTL_SEMAPHORE` 的超时值，不是质量！**）
  - 然后依次调用 `jpeg_open`(0xd9c4)、`jpeg_init`(0xdfb8)、`jpeg_encoder`(0xdfe8)、`jpeg_deInit`(0xe09c)、`jpeg_close`(0xd580)；输出长度写回 `out->size`。
- 即：**每次 `mmf_jpeg_encode` 都会 open/mmap 寄存器/注册 IRQ/编码/注销/close 一次**（不是常驻打开）。

`libudd.so.3.1`：
- `jpeg_open` (`0xd1ac8`)：`open("/dev/d4_jpeg", O_RDWR)` + `d4_udd_open`（`0x1aea8`）；首次（KDD_OPEN_FIRST）时 `d4_udd_open` 调用 `jpeg_openRegBase` (`0xd1df4`/`0xd39a0`)：`ioctl 0xC00C6A08 GET_PHYS_REG_INFO` 分别取 TOP/CTRL 物理地址并 `mmap`；`d4_udd_open` 还负责 `open("/dev/d4_bma")` 等共享设备。
- `jpeg_initialize` (`0xd1f10`)：`ioctl 0x80046A05 REGISTER_INT` → `ioctl 0x00006A01 OPEN_IRQ` → `reset` 序列（`0xd372c`）。
- `jpeg_deinitialize` (`0xd1fa8`)：`ioctl 0x00006A02 CLOSE_IRQ` → `ioctl 0x80046A06 DEREGISTER_INT` → 关寄存器映射。
- `jpeg_encoder` (`0xd1cc8`)：先 `jpeg_set_yuv_stream` (`0xd1a9f8`/`0xd2224`)，成功再 `jpeg_do_encoder` (`0xd3594`，经 `0x18a3c` 跳板)。

### 3.2 `jpeg_set_yuv_stream` 写入的寄存器 【反汇编 + 内核 reset 序列交叉确认】

`jpeg_set_yuv_stream` (`0xd2224`) 逻辑：
1. 若 `param[0]!=0`：算 `size = W*H/128 - 1`；否则 `size = W*H/256 - 1`（存局部 `[fp-0x10]`）。
2. 调 `0xd268c(param)` 组装模式/格式字段。
3. `jpeg_set_max_compsize(*(u16*)(param+0x44))` (`0xd2318`) → 见下 `0xd24c8`: 读 `param[17]` 低 16 位 `v`，写 **reg 0x414 = (v & 0xffff) | 0x40000**。
4. 调 `0xd2cac(param, size)`：写 IF 数据通路寄存器（全部经 `0xd3b2c` → `bma_virt_to_phys()` 转物理地址）：

| 寄存器偏移（相对 CTRL 基址 `0x500A1000`） | 写入内容 | 证据 |
|---|---|---|
| `0x000` | 复位/DMA 控制（reset 序列写 7→0→7） | 内核 `d4_jpeg_ctrl_dd.c:381-383`；libudd `0xd372c` |
| `0x004` | ACC 中断使能 `ACC_INT_EN`（内核 `0x04`） | `d4_jpeg_type.h:24`、`ctrl_dd.c:306,322` |
| `0x008` | ACC 中断清除 `ACC_INT_CLR`（libudd 写 `0x3f`） | `d4_jpeg_type.h:25`、libudd `0xd31f4` |
| `0x00C` | ACC 中断状态 `ACC_INT_STATUS` | `d4_jpeg_type.h:26`、`ctrl_dd.c:72` |
| `0x400` | JP 命令（libudd 写 bit0/1/2；内核复位写 4/0/4，libudd `0xd37e8` 写 1/2/4） | `d4_jpeg_type.h:28`、`ctrl_dd.c:385-387,260-263` |
| `0x40C` | `(width<<16) | (height & 0xffff)` | libudd `0xd2364-0xd23b0` |
| `0x410` | 格式/采样配置位域（按 `param[0]` fmt 填 0x1000000/0x100000/0x20000/0x100…；`0xd30d0`） | libudd `0xd30d0`；内核 reset 写 `0x1120111`（`ctrl_dd.c:426`） |
| `0x414` | 最大压缩大小（16 位）：`(cap16 & 0xffff) | 0x40000` | libudd `0xd24c8`；内核 reset 写 `0xFFFF`（`ctrl_dd.c:427`） |
| `0x418` | `size - 1`（这里 `size` 是 `jpeg_set_yuv_stream` 按 fmt 由 W*H/128 或 W*H/256 算出的值） | libudd `0xd23d4-0xd23dc` |
| `0x41C..0x518`（步长 4，共 64 个寄存器） | 4 张量化表 ×16 个 u32（`param[3]` 指向 4 个指针的数组，每个指针指向 16 个 u32；`0xd2b0c` 写 `0x41C + i*0x40 + j*4`；某张表指针为 NULL 跳过） | libudd `0xd2b0c` |
| `0x51C..` | Huffman 表（静态表，`0xd291c` 循环写） | libudd `0xd291c` |
| `0x6BC` / `0x6C0` / `0x6C4` | 编码结果/状态/输出字节数等（`0xd1d60` 读；`0xd31f4` 读 0x6c4、0x6c0 并写 0x8=0x3f 清中断） | libudd `0xd1d60,0xd31f4,0xd3594` |
| `0x800` | JF 命令（libudd `0xd3908` 写 1/2/4/8；内核复位写 0x0/0x2；JP_CMD 同族） | `d4_jpeg_type.h:29`、libudd `0xd3908`、`ctrl_dd.c:423,429` |
| `0x804` | 写 `0xD932`（内核 reset） | `ctrl_dd.c:406` |
| `0x80C` | `size-1`（按 fmt 算出的行/块大小值） | libudd `0xd2ce0-0xd2ce8` |
| `0x810` | `(width<<16) | (height & 0xffff)` | libudd `0xd2cec-0xd2d14` |
| `0x814` | 输入平面0 物理地址（`bma_virt_to_phys(param[7])`） | libudd `0xd2d28-0xd2d44`（fmt 分支 1）/`0xd2e50-0xd2e6c`（else） |
| `0x818` | 平面0 第二地址（`phys(param[7])+param[13]` 或 `phys(param[8])`） | libudd `0xd2d48-0xd2d70`/`0xd2e70-0xd2e8c` |
| `0x81C` | `param[13]<<1`（fmt 分支1）或 `param[13]`（else） | libudd `0xd2d74-0xd2d88`/`0xd2e90-0xd2ea0` |
| `0x820` | 平面1 物理地址（`phys(param[9])`） | libudd `0xd2d8c-0xd2da8`/`0xd2ea4-0xd2ec0` |
| `0x824` | 平面1 结束/偏移地址（`phys(param[9])+param[13]` 或 `phys(param[10])`） | libudd `0xd2dac-0xd2dd4`/`0xd2ec4-0xd2ee0` |
| `0x828`/`0x82C` | 可选平面（仅 `param[1]==0`）：`phys(param[11])` / `phys(param[12])` | libudd `0xd2de8-0xd2e30`/`0xd2ef4-0xd2f30` |
| `0x830` | `param[14]<<1`（fmt 分支1）或 `param[14]` | libudd `0xd2e34-0xd2e48`/`0xd2f34-0xd2f44` |
| `0x838` | **输出缓冲物理地址** `bma_virt_to_phys(param[15])` | libudd `0xd2334-0xd2350` |
| `0x844` | 写 `0x4D`（内核 reset） | `ctrl_dd.c:465` |

5. 之后 `0xd2b0c(param[3])` 加载量化表（`0x41C..0x518`，连续 64 个 u32 寄存器）、`0xd291c()` 加载静态 Huffman 表（从 `0x51C` 起）、`0xd37e8(2)` 与 `0xd37e8(0)` 写 `0x400`（启动第一/第二阶段），并 `ioctl 0xC0086A07`（SEMAPHORE）等待 `param[16]=20000`（10 s）。
6. `jpeg_do_encoder_impl` (`0xd3594`)：写 `0x800`（`0xd3908(0)` → bit0）、写 `0x400`（`0xd37e8(1)` → bit1）、`ioctl 0xC0086A07` 等第二次完成、读 `0x6BC` 得写入字节数、`0xd31f4` 读 `0x6C4`/`0x6C0` 并写 `0x8=0x3F`、`ioctl 0x80046A09` 查 overflow（返回值 == -9 时返回错误 -8 且 out size=0）、最后 `0xd32d0(outbuf,len)` 从尾部扫描 `FF D9` 修正 JPEG 长度并写回 `param[6]`。

**地址转换链** 【反汇编确认】：
- `0xd3b2c` → `bma_virt_to_phys`（`libudd 0x20d3c`）→ 检查 bma fd 已打开（`0x20898`：fd<0 打印 `"bma device driver is not opened"` 并返回 -1；此时 `bma_virt_to_phys` 直接返回 **0**，不调用 ioctl）。
- 否则 `ioctl(bma_fd, 0xC0046203, &addr)`（`BMA_VIRT_TO_PHYS`）→ 内核 `d4_bma_ioctl.c:135-143` → `d4_uservirt_to_phys()`（`arch/arm/mach-drime4/d4_mem.c:33-70`）：
  ```c
  vma = find_vma(mm, virt_addr);
  if (!vma) return 0;
  if (virt_addr >= PAGE_OFFSET) phy_addr = virt_to_phys((void*)virt_addr);
  else { follow_pfn(vma, virt_addr, &curr_pfn); phy_addr = (curr_pfn<<PAGE_SHIFT)+offset; }
  ```
  - `follow_pfn()`（`mm/memory.c:3728-3745`）只接受 `VM_IO | VM_PFNMAP` 映射（`/dev/d4_sma` mmap 正是 `remap_pfn_range` 的 PFNMAP；普通 malloc/anon VMA 会返回 -EINVAL→0）。
  - **传物理地址会失败**：先 `find_vma`，`0xC6xxxxxx` 在用户 mm 里无 VMA → 返回 0 → 寄存器地址变 0。旧文档“必须传用户虚拟地址”成立。
- 因为 `PAGE_OFFSET == PHYS_OFFSET == 0xC0000000`，对于 ≥0xC0000000 的地址 `virt_to_phys(v) == v`，但 `find_vma` 前置检查仍会让纯物理地址返回 0（除非恰好用户 mmap 了该地址段）。

### 3.3 对问题 2 的明确回答

- **输入**：用户态可指定任意多平面 YUV 缓冲（`tMmfYuvData` 的 p1..p4 以及底层 `param[7..14]` 的平面地址/跨度布局；`libmmfhal` 按 fmt=0/1/2/3 选择平面组合；硬件有 8 个 0x814–0x830 平面基址/跨度寄存器）。输入必须是**物理连续、对 DMA 可见**的内存（通常 `/dev/d4_sma` 或 BMA 管理的内存；普通 anon 页经 `BMA_VIRT_TO_PHYS` 会因 `follow_pfn` 不接受而变成 0）。NV12/平面 I420 均能表达（`libmmfhal` fmt 分支 + libudd `param[2]` 分支）；具体硬件采样格式由寄存器 0x410/0x810 位域决定（未获数据手册，不逐位断言）。
- **输出**：`tMmfData.buf`（底层 `param[15]`）经 `bma_virt_to_phys` 写 0x838；容量取 `out->size` 低 16 位写 0x414（`jpeg_set_max_compsize`）。>65535 会截断（旧文档 observation 与 libudd `ldrh` 一致）。
- **分辨率/缩放**：宽高直接写 0x40C/0x810；**没有缩放寄存器**，也没有内核缩放；16 对齐是库/硬件限制（旧实测；内核无校验）。
- **质量**：底层 `libudd jpeg_encoder(param)` 的 `param[3]` 就是 4×16 量化表指针数组，`0xd2b0c` 写 64 个寄存器 `0x41C..`；**可调**。但 `libmmfhal` 的 `mmf_jpeg_encode` 固定把 `param[3]` 指向其内部静态量化表，所以从高层 API 看“质量固定”。
- **是否必须走相机实时画面/OTF**：**没有这种机制**。JPEG 是独立 DMA 引擎（有自己的 DMA 地址寄存器），不由 ISP/BE 直写，也不依赖相机流水线注册的固定缓冲；`libudd` 中也没有全局“源缓冲区”状态（每次 encode 从参数表重写 0x814.. 全部地址寄存器）。

---

## 4. `/dev/d4_sma` 与 CMA 分配器细节（回答泄漏/耗尽/限制）

### 4.1 内存布局 【源码 + 元数据确认】

`arch/arm/mach-drime4/include/mach/d4_cma.h:33-39`：

```c
#define CMA_REGION1_NAME  "sma"
#define CMA_REGION1_START 0xC6800000  /* 104MB */
#define CMA_REGION1_SIZE  0x19000000  /* 400MB */
#define CMA_REGION1_SMA_SIZE 0x18B00000 /* 395MB */
#define CMA_REGION1_DISP_SIZE 0x200000  /* 2MB */
```

`board-d4-nx300.c:1731-1736` `drime4_reserve()`：
```c
#ifdef CONFIG_DRIME4_SMA
    if (dma_declare_contiguous(&drime4_device_sma.dev, CMA_REGION1_SIZE, CMA_REGION1_START, 0))
        printk("sma region declare is failed \n");
#endif
```
- 声明 400 MiB（`dma_declare_contiguous` 内部按 `PAGE_SIZE<<max(MAX_ORDER,pageblock_order)` 对齐，0x19000000 本身已对齐，dmesg 也打印 `size 19000000`）绑定到 `drime4_device_sma.dev` 专属 CMA（`dev_set_cma_area`，`drivers/base/dma-contiguous.c:208-223,238-314`、`include/asm-generic/dma-contiguous.h:10-23`）。
- `dmesg.txt:6-7,54` 证实：`reserved 400 MiB at c6800000`，`cma_create_area(base 000c6800, count 19000)`。
- 另有全局默认 CMA 8 MiB（`0xDF800000`，`dmesg.txt:8-11,56-57`），供没有专属 CMA 的设备（如 BMA）使用。

### 4.2 `sma_probe` 在启动时吃掉 395 MiB 【源码确认】

`drivers/media/video/drime4/sma/d4_sma.c:41-64`：

```c
static int __devinit sma_probe(struct platform_device *pdev) {
    misc_register(&sma_miscdev);
    d4_sma_set_dev_info(&pdev->dev);
    info.size = CMA_REGION1_SMA_SIZE;        /* 0x18B00000 = 395 MiB */
    ret = d4_sma_alloc_buf(&info);           /* d4_cma_alloc(&sma_dev, 395MiB) */
    if (ret < 0) misc_deregister(&sma_miscdev);
    return ret;
}
```

- `d4_sma_alloc_buf()`（`d4_sma_ctrl_dd.c:57-75`）→ `d4_cma_alloc(sma_dev, 0x18B00000)`（`d4-cma.c:41-83`）→ `dma_alloc_writecombine(dev,size,&phys,GFP_KERNEL)` → `__dma_alloc()`（`arch/arm/mm/dma-mapping.c:669-716`）→ `__alloc_from_contiguous()`（606-622）→ `dma_alloc_from_contiguous(dev, count=101120, order=17→clamp 4)`（`drivers/base/dma-contiguous.c:327-387`）。
- 结果是：**395 MiB 在启动时被永久标记为占用**（`allocated_list` 里一条 `sma_dev` 节点，phys=`0xC6800000`，size=0x18B00000）。400 MiB 专属 CMA 只剩 `0xDF300000–0xDF800000` 共 **5 MiB（1280 页）** 空闲给后续直接 `SMA_ALLOC`。
- 实机验证：`dev.txt:25` 存在 `/dev/d4_sma`；若 probe 里分配失败会 `misc_deregister` 并返回错误，不会出现节点；`dmesg` 也未见 `sma region declare is failed`/`Out of memory`。
- `dmesg:197` nosave 区间 `c6800000-df300000` 与 `CMA_REGION1_SMA_SIZE` 一致，说明固件与源码同源。
- **重要**：这个 395 MiB 预占块由用户态 `libsys-mmap-manager.so` 以“内核已分配好的大块”方式继续管理：
  - `sysmmap_osif_get_base_buf_info()`（`0xd0a0`）调 `SMA_GET_REGION_START_ADDR(0x80047304)`、`SMA_GET_REGION_SIZE(0x80047301)`；
  - `sysmmap_osif_open()`（`0xc548`）调 `SMA_GET_ALLOCATED_SIZE(0x80047308)` 并与此对比，识别出基址 0xC6800000/395MiB 已存在；
  - `sysmmap_osif_alloc()`（`0xc7a0`）只调 `SMA_SET_CACHE(0xC0047303)` + `mmap(/dev/d4_sma, offset)`，**不调用 SMA_ALLOC**；即相机自身管线是在这 395 MiB 里做用户态子分配（`sysmmap_mgr_alloc` 等），再由 `SMA_CACHE_FLUSH`/`SMA_VIRT_TO_PHYS` 维护。
  - `sysmmap_osif_alloc_buf()`（`0xcba4`）才调用 `SMA_ALLOC(0xC0087305)`，失败时每 100ms 重试 50 次（可能用于临时/兜底缓冲）。
  - → **两套“SMA 池”**：相机原生走 395 MiB 预占区；独立进程 `ioctl(SMA_ALLOC)` 只能吃剩余约 5 MiB 尾部（0xDF300000 起）。

### 4.3 `/dev/d4_sma` ioctl 表（头文件 `include/media/drime4/sma/d4_sma_ioctl.h:17-28`）【源码确认】

结构体 `struct SMA_Buffer_Info { unsigned int addr; unsigned int size; }`（`d4_sma_type.h:22-25`，8 字节）。

| 宏 | 值 | 语义/实现 |
|---|---|---|
| `SMA_GET_REGION_SIZE` | `0x80047301` | 返回常量 `CMA_REGION1_SMA_SIZE=0x18B00000`（395 MiB），**不是空闲量**（`d4_sma_ioctl.c:115-120`） |
| `SMA_VIRT_TO_PHYS` | `0xc0047302` | 入/出参 `u32`：`d4_uservirt_to_phys(va)` 返回物理地址（138/158、`d4_mem.c:33-70`） |
| `SMA_SET_CACHE` | `0xc0047303` | `flags==0` → `filp->f_flags = O_RDWR|O_SYNC`（此后 mmap 非缓存）；否则 `O_RDWR`（163-171）。只影响后续 mmap |
| `SMA_GET_REGION_START_ADDR` | `0x80047304` | 返回常量 `CMA_REGION1_START=0xC6800000`（110-114） |
| `SMA_ALLOC` | `0xc0087305` | 入参 `{size}`（addr 忽略）→ 出参 `{addr=phys, size=原值}`；`d4_sma_alloc_buf`→`d4_cma_alloc`→`dma_alloc_writecombine`。失败返回 `-EFAULT`（122-132、`ctrl_dd.c:57-75`） |
| `SMA_FREE` | `0xc0047306` | 入参 `u32 va` → `d4_uservirt_to_phys(va)` → `d4_sma_free_buf(phys)`（134-143） |
| `SMA_FREE_PHYS` | `0xc0047307` | 入参 `u32 phys` → `d4_sma_free_buf(phys)`（145-152） |
| `SMA_GET_ALLOCATED_SIZE` | `0x80047308` | 入/出参 `u32`：`d4_cma_get_allocated_memory_size(sma_dev)`，即 `allocated_list` 中 dev==sma_dev 的节点 size 求和——**包含 boot 的 395 MiB 及所有未释放的 SMA_ALLOC**（172-177、`d4-cma.c:144-167`）。旧 harness 把它误当“池大小” |
| `SMA_CACHE_FLUSH` | `0xc0087309` | 入参 `{addr,size}`；`dmac_flush_range((void*)info.addr, info.addr+size); outer_flush_range(info.addr, info.addr+size);`（178-183）。**直接把 `info.addr` 当内核虚拟地址用**（Cortex-A9 `v7_dma_flush_range` 见 `arch/arm/mm/cache-v7.S:303-322`，操作 VA）；本平台 DRAM direct-map VA==PA，传物理地址数值等价；传普通用户 VA 会刷错缓存行 |
| `SMA_SET_REMAIN_BUF` | `0xc008730a` | 入参 `{addr,size}`；`#if defined(SMA_TEMP_RESERVED_AREA)` 时调 `d4_sma_set_remain_buf()`（184-190）。`SMA_TEMP_RESERVED_AREA` 定义于 `d4_sma_if.h:23`，但 `d4_sma_get_remain_buf()` 在源码中**无任何调用者**（死接口） |
| `mmap` | — | `sma_mmap`（208-237）：`offset = __phys_to_pfn(vma->vm_pgoff<<PAGE_SHIFT)`，`remap_pfn_range` 映射任意物理页；`file->f_flags & O_SYNC` 时 `pgprot_noncached`，否则 cached（**CPU 写入不会自动对 DMA 可见**） |

### 4.4 分配/释放的真实行为与泄漏点 【源码确认】

- `d4_cma_alloc()`（`d4-cma.c:41-83`）：
  - 全局 `allocated_list` + `mutex`；`dma_alloc_writecombine(dev,size,&phys,GFP_KERNEL)`（size 内部 `PAGE_ALIGN`，连续物理内存；CMA 分配位图对齐 `align=min(order, CONFIG_CMA_ALIGNMENT=4)` → 最大 16 页=64 KiB 对齐；页被 `__dma_clear_buffer` 清零）。
  - 记录节点 `{dma_addr, cpu_addr, dev, size}` 到 `allocated_list`。
  - 小 bug：若 `kmalloc(pNode)` 失败直接 `return -EINVAL` 且**未解锁 mutex、未释放 DMA 内存**（65-66）——极度OOM 时才可能触发，之后 `d4_cma_free` 死锁。
- `d4_cma_free()`（96-133）：
  - 仅按 `pNode->dma_addr == addr` 匹配（**不校验 dev、不校验调用者/fd 归属、不校验重复释放**）；找到后 `list_del`+`kfree`+`dma_free_writecombine()`。
  - `dma_free_writecombine`→`arm_dma_free`→`__free_from_contiguous`→`dma_release_from_contiguous`（`dma-contiguous.c:399-424`）：`bitmap_clear + free_contig_range`，**确实归还给 400 MiB CMA**。
  - 找不到节点打印 `"It's wrong address. cma_free is failed"` 返回 `-ENOENT`。
- `sma_release()`（`d4_sma_ioctl.c:46-49`）空函数、`sma_mmap` 无 `.close` 回调 → **munmap/close/进程退出不会释放任何 `SMA_ALLOC` 分配的块**。必须显式 `SMA_FREE_PHYS(phys)` 或 `SMA_FREE(va)`。
- 因此：
  - “只增不减 bump 分配器” ❌ 错误（内核确有 free 路径，且通过 CMA 位图可回收/复用）；
  - “munmap 不归还、退出不归还” ✅ 正确（没有任何自动清理）；
  - “单次 4MB 失败/1MB 成功” 与源码相容：初始只剩 5 MiB 尾区，且其它进程/历史测试一旦泄漏直接 `SMA_ALLOC` 就会把尾区吃光；旧观测 0x80047308=0x18e00000（=395 MiB+3 MiB）正说明测试前已有 3 MiB 未释放/已占用，尾区只剩 2 MiB。
- **危险点（权限/归属）**：
  1. `SMA_FREE_PHYS(0xC6800000)` 可把 boot 预占的 395 MiB 节点释放回 CMA；之后 `SMA_ALLOC` 会从 0xC6800000 起分配并把相机原生 `sysmmap` 正在使用的缓冲区覆盖 → 相机功能损坏/花屏/崩溃。`SMA_GET_REGION_START_ADDR` 直接把这个地址告诉了任意进程。
  2. `/dev/d4_sma` 的 mmap 不校验 pfn，可映射/写任意物理内存（含内核 direct-map 0xC0000000+、其它进程/相机缓冲、寄存器）。
  3. 缓存一致性：`SMA_ALLOC` 的默认 open（无 O_SYNC）→ mmap 为 **cached**；CPU 写输入后若不 flush（`SMA_CACHE_FLUSH` 传 phys）且 D-cache 脏行未回写，JPEG DMA 读到的是 DDR 旧值；这是旧“填 128 仍出噪声/旧画面”的高度可能根因之一（见 §6）。

---

## 5. 硬件 JPEG 引擎的固有限制与风险清单（回答问题 3）

### 5.1 缓冲/对齐/大小 【源码确认 + 推断】

- 必须**物理连续**（JPEG 是 bus-master DMA，直接用 32 位物理地址；DRIMe4 无 IOMMU 参与，`dma_addr=phys`），通常应来自 `/dev/d4_sma`（CMA）或 `/dev/d4_bma`（全局 8 MiB CMA）并由 `mmap` 给用户态。
- `SMA_ALLOC` 页对齐、最大 64 KiB 对齐（CMA_ALIGNMENT=4），size 页对齐，清零。
- 宽高/步长：`libmmfhal`/`libudd` 直接按用户给的 width/height 写寄存器，无显式校验（但旧实测 16 对齐约束来自硬件 MCU 要求；内核无校验）。【旧实测/推断】
- 输出上限：`libudd jpeg_set_max_compsize` 用 `ldrh` 取 `out->size` 低 16 位写 reg 0x414（`|0x40000`）；默认 kernel reset 也是 `0xFFFF` → **输出容量字段只有 16 位，最大 65535 字节**（超过会被截断为低位；`out->size=256KiB` 会变成 0 → 必挂/溢出错）。【源码/反汇编确认】
- 输入/输出指针必须传**用户虚拟地址**给 libudd（或 PFNMAP 映射 VA）；传物理地址经 `d4_uservirt_to_phys` 的 `find_vma` 检查会返回 0。libudd 不检查 `bma_virt_to_phys` 返回 0 → 把地址 0 写进 DMA 寄存器 → 硬件读/写物理 0，总线错误/卡死风险（旧“传物理地址导致内核崩溃重启”与此吻合）。【源码+反汇编确认】

### 5.2 错误处理/超时/挂死 【源码确认】

- 内核仅通过 ERR 中断（bit1）识别 overflow/错误：写 JP/JF 停止命令、`streamOverFlow=-9`、`complete`；普通 `JPEG_IOCTL_CHECK_ENC_STATUS` 把 -9 返回给 libudd，libudd 映射为 -8 且 out size=0。
- 超时：`JPEG_IOCTL_SEMAPHORE` 用 `(timeOut*20)/HZ`，`HZ=200`，libmmfhal 传 20000 → **10 秒**；超时返回 0，libudd 返回 -3（字符串 `JPEG Encode : Timeout Error - Transfer Complete`）。
- 内核**无硬件复位入口**：`jpeg_reset()` 等是死代码；超时或硬件挂起后驱动不会恢复 JPEG 模块、不清 ACC 状态、不重配。只能依赖下一次 `libudd jpeg_init` 的寄存器复位序列（写 ctrl+0=7/0/7、0x400=4/0/4 等）或重启。
- 错误回调里的停止命令序列与多中断位可能产生多次 `complete()`；completion 全局且未在 libudd 观察到的路径中每次重置（未发现 0x00006a03 立即数）→ 存在“提前返回/读到未完成输出”的脆弱性。【源码确认机制，实际触发属推断】
- 参数错误（错误宽高/地址/表指针）时没有任何内核层校验或保护；可能写飞 DMA、触发总线挂死/需重启（旧 jpegctl 卡死即属此类）。【推断/旧实测】

### 5.3 时钟/掉电/复位/冲突 【源码确认+推断】

- 时钟：open 开（216 MHz 档）、最后 close 关；`SET_CLOCK` 可运行中改档位，无互斥。若硬件仍在跑时 `release` 关时钟（例如进程被 kill 而硬件未停），可能造成总线/状态挂死。【推断】
- suspend/resume：驱动会 iounmap/关时钟/释放资源并在 resume 重建；若用户 daemon 跨 suspend 持 fd/mmap，resume 后时钟状态依赖 KDD open count；但寄存器内容/jpegIsr/完成量状态未恢复；跨电源状态使用不安全。【源码确认机制+推断】
- `d4_jpeg_xr` 共用 `IRQ_JPEG=21`；本配置未编译 JXR，无冲突。【源码确认】
- **与相机拍照/录像/预览的冲突**：
  - 根文件系统里只有 `libudd.so.3.1` 引用 `/dev/d4_jpeg`（本次扫描 `camroot/usr/lib`、`bin`、`sbin` 仅命中 libudd）；`libmmfhal`/`libmmfcore` 的 JPEG 编码/缩略图/拍照路径最终都走 libudd→`/dev/d4_jpeg`。
  - 硬件只有 1 个 JPEG 实例、1 个 IRQ 21、驱动全局 `jpegIsr`/`JpegOpCompletion`/`streamOverFlow`/寄存器基址，无任何锁/引用隔离/多上下文。
  - 并发时：第二个进程 `mmap` 同一寄存器并写/复位硬件 → 破坏第一个进程编码；`request_irq` 独占使后来者 `JPEG_IRQ_FAIL` 且 libudd 忽略该返回 → 后来者等中断 10s 超时；先打开者若未 `CLOSE_IRQ` 就崩溃 → IRQ 永久占用，之后所有用户（包括相机拍照）都无法注册中断，直到重启。
  - 因此：**任何长期常驻或并发调用 `/dev/d4_jpeg` 的方案都会与相机快门拍照竞争**；若拍照瞬间正好在跑我们的编码/持有 IRQ，轻则拍照失败/超时，重则寄存器/硬件挂死需重启。
  - 取景预览本身（当前 daemon 软件 libjpeg 路径）不经过 `/dev/d4_jpeg`；但系统相机进程在拍照/缩略图/可能某些模式会调用它。

### 5.4 其它暴露面 【源码确认】

- `/dev/d4_jpeg`、`/dev/d4_sma` 都是 0666；`d4_jpeg_mmap`/`sma_mmap` 不校验 pfn → 任意本地进程可读写物理内存和 MMIO（安全风险，但相机环境本就 root 化）。
- `sma_ioctl`/`d4_jpeg_ioctl` 的 `access_ok` 方向检查只对 `_IOC_DIR` 有值的 cmd 生效，`_IO` 类跳过，问题不大；copy_from_user 的 size 来自 `_IOC_SIZE(cmd)`（用户可控 cmd 需类型匹配 'j'/'s' 且 size 与分支结构体不一致时可能读越界？比如伪造成 `_IOWR('s',5,大size)` 则 `copy_from_user(&info,arg,size)` 栈溢出——源码确实用 `size` 而不是 `sizeof(info)`！`d4_sma_ioctl.c:123,135,146,155,164,179,185`、`d4_jpeg_ioctl.c:153,177,203,217,232`。这是内核栈溢出漏洞面，但利用需要本地进程；仅记录，不在本次离线任务范围）。【源码确认】
- 无 firmware 需求，无额外时钟/电源域除 GCLKCON1 bit9 外；PMU/RMU 复位代码在驱动里被 `#if 0` 禁用，`RST_JPEG` 位（`d4_rmu_regs.h:51-52`）无调用。

---

## 6. 旧 harness 结论逐条核对

旧结论来源：`D:\workbuddy\2026-10-16-19-57-08\docs\nx300-params-reverse-engineering.md:620-837`、旧代码 `daemon-build/{jpeghelper.c,jpegsrv.c,jpegctl.c,smaprobe.c}`。

| 旧结论 | 判定 | 依据/说明 |
|---|---|---|
| 调用链 `mmf_jpeg_encode → cHalJpeg::Encode → libudd jpeg_open/jpeg_init/jpeg_encoder → mmap 0x500a0000/0x500a1000` | **成立** | libmmfhal/libudd 反汇编确认；libudd `0xd39a0` 用 `0xC00C6A08` 取物理地址后 mmap；`0xd1df4` 等 |
| 前置 `bma_open()` 否则报 `bma device driver is not opened` | **成立** | `libudd 0x20898` 检查 bma fd<0 打印该串并返回 -1；随后 `bma_virt_to_phys` 返回 0 |
| 结构体 `tMmfYuvData` 布局/字段偏移正确 | **基本成立** | `cHalJpeg::Encode 0x1bb44` 读取偏移 `[r1+0..0x28]` 与旧结构一致；但 `out->size` 只取低 16 位（`ldrh`）且作为 0x414 容量 |
| “必须传虚拟地址，传物理地址会 DMA 写飞崩溃” | **成立**（原因表述可补充） | `d4_uservirt_to_phys` 先 `find_vma`，物理地址无 VMA→返回 0→DMA 地址 0；传 mmap VA 经 `follow_pfn` 才能正确转物理 |
| “编码内容=相机实时取景画面，输入 p1/p2/p3 被完全忽略” | **不成立（与源码矛盾）** | libudd `0xd2cac` 明确把 `param[7..10]`（由 `cHalJpeg::Encode` 从 p1..p4 按 fmt 重排/加 size 生成）经 `bma_virt_to_phys` 写 `0x814..0x82C`，输出 `param[15]` 写 `0x838`；内核/硬件无固定源。最可能原因：① 旧代码 `/dev/d4_sma` 以 `O_RDWR` 打开、用户映射为 **cached**，填 128 后未做任何 cache clean（既无 O_SYNC 也无 `SMA_CACHE_FLUSH`），DMA 读到 DDR 旧值/零值 → 绿噪声；② 缓存行部分回写导致噪声；③ 若 `bma_open` 未先调/参数被截断，地址变 0 或错。都属实验方法问题，不能推出“输入被忽略” |
| “质量不可调；cHalJpeg::Encode 里写死的 20000 和内部静态配置块控制质量” | **部分错误** | `20000` 是 `param[16]` → `JPEG_IOCTL_SEMAPHORE` 超时（20ms 单位→10s），**不是质量**；质量表是 `param[3]` 指针数组（4×16 u32），高层 `mmf_jpeg_encode` 固定传内部静态表所以“经高层不可调”成立；底层 `libudd jpeg_encoder()` 的 `param[3]` 可换表，`0xd2b0c` 写 64 个寄存器 `0x41C..`。旧 doc 后面已自己找到 `FUN_000e2b0c` 是量化表加载器，与此一致 |
| “/dev/d4_sma 的 alloc 是只增不减 bump 分配器，驱动没有 free，munmap/退出不归还” | **前半错误，后半成立** | 内核有 `SMA_FREE(0xc0047306)`/`SMA_FREE_PHYS(0xc0047307)` → `d4_cma_free` → `dma_free_writecombine` 归还 CMA 位图（`d4_sma_ioctl.c:134-152`、`d4-cma.c:96-133`）。但 `sma_release` 为空，munmap/退出/崩溃**不会自动归还** → 旧程序没显式 free 就会泄漏 |
| “0x80047308 查询池大小约 398MB(0x18e00000)” | **错误** | `0x80047308` 是 `SMA_GET_ALLOCATED_SIZE`，返回已分配总量（含 boot 395 MiB + 之前泄漏/占用 3 MiB）。真正区域大小是 `SMA_GET_REGION_SIZE(0x80047301)=0x18B00000`（395 MiB），起始 `0x80047304=0xC6800000`；400 MiB CMA 中 boot 已占 395 MiB，直接 `SMA_ALLOC` 只有 **约 5 MiB** 尾区可用，因此旧实测“4MB 失败、1MB/256KB 成功、115200 失败”是尾区被历史泄漏吃掉的表象，不是“池子设计成只增不减” |
| “直接调 libudd jpeg_encoder 参数表错一个字段就卡死/需强制重启” | **机制上成立，原因可精确定位** | `jpegctl.c` 只 `jpeg_open()` 没有先 `bma_open()`；`bma_virt_to_phys` 因全局 bma fd<0 直接返回 0 → 所有输入/输出 DMA 寄存器（0x814..0x838）写 0 → DMA 访问物理 0，极可能总线挂死；且参数表基于反汇编重建、字段多（`param[7..14]` 的关卡结构、`param[2]` 分支等）极易错；内核无复位 ioctl、无看门狗，硬件挂起后只能重启。旧结论“底层参数表无法可靠重建/风险高”在工程上仍成立 |
| “16 对齐限制（160×120/240×180/400×300 失败）” | **无法从内核源码证实** | 内核完全不校验宽高；`libmmfhal`/`libudd` 也未看到明显 16 对齐检查（反汇编未见显式取模判断；可能有隐含位域）。保留为【旧实测】+硬件 MCU 16×16 的【推断】 |
| “SMA 单次分配上限 256KB~1MB” | **可解释，非固定限制** | 取决于 5 MiB 尾区剩余连续量 + CMA 分配对齐(≤64KiB)；初始空闲 5MiB，4MiB 应可成功，但旧测试若已有 ≥1MiB 占用/泄漏就会失败；并非驱动硬编码上限 |
| 硬件编码速度 ~16.8ms/帧@320×240、输出~42KB | **旧实测，内核不矛盾** | 内核无性能/质量限制；该数据是 libmmfhal 固定高质量表 + 320×240 的结果，不能外推到 800×480 或低质量 |

---

## 7. 对“网页取景流用硬件 JPEG”的可行性判断

### 7.1 技术可能性

- **有技术路径**：JPEG 是独立 DMA 编码器，用户态可给任意物理连续 YUV 缓冲、任意输出缓冲、宽高与量化表；内核不拦也不固定源。旧 harness 的“输入被忽略/只能拍相机自己的画面”不是硬件限制，而是缓存未维护 / 地址转换失败 / 参数表构造错误等实验问题。
- 但目前**不能把它当作安全的常规生产路径**替代软件 libjpeg 的 `:8081` MJPEG 取景流。

### 7.2 要真正试通/使用，必须同时满足的条件

1. **独占使用时窗**：只能在相机不拍照、无其它进程使用 `/dev/d4_jpeg` 时调用；因为相机拍照/缩略图也走同一设备，驱动无锁、IRQ 独占、全局状态共享。常驻服务必须在无编码时关闭 fd 并 `CLOSE_IRQ`；但网页浏览者随时可能触发拍照，**竞态无法靠用户态协议消除**——这是生产化最大障碍。
2. **正确处理缓冲与缓存**：
   - 用 `/dev/d4_sma` `SMA_ALLOC(0xC0087305)` 一次性申请输入/输出缓冲（只剩约 5 MiB 尾区；输入 800×480 NV12 ≈ 576 KiB、输出需 ≤64 KiB，合计 <1 MiB，理论可行；但相机其它直接 `SMA_ALLOC` 用户会争这 5 MiB）。
   - 必须用 `O_SYNC` 打开 `/dev/d4_sma`，或 `SMA_SET_CACHE(0xC0047303, 0)` 后再 mmap，或写完后调 `SMA_CACHE_FLUSH(0xC0087309, {phys,size})`（**传物理地址，不是用户 VA**）把 CPU 脏数据刷到 DDR；否则硬件读到旧数据/噪声。输出缓冲读取侧同理（DMA 写后若 CPU 缓存有旧行需 invalidate；新映射首次读通常无旧行）。
   - 退出/出错必须 `SMA_FREE_PHYS(0xC0047307, phys)` 显式释放；`munmap`/`close` 不释放。
   - 绝不能传 `0xC6800000` 给 free，也不要映射/修改 0xC6800000–0xDF300000 的相机 395 MiB 区域。
3. **libudd 参数与 bma**：必须先 `bma_open()`（让 `/dev/d4_bma` 打开，`BMA_VIRT_TO_PHYS` 才能工作）；缓冲区用 `/dev/d4_sma` `mmap` 得到的 VA 传给 libudd（`follow_pfn` 要求 `VM_IO/VM_PFNMAP`，普通 malloc/栈/文件映射会返回 0）。保活这些映射，不能释放/重映射。
4. **尺寸/容量/质量**：
   - 宽高按 16 对齐（旧实测；尽量用 640×480、800×480、320×240 等已验证值）。
   - 输出容量字段 16 位（`out->size` 低 16 位写 0x414），必须 ≤65535；800×480 在低质量下可能逼近/超过 64 KiB，需要低质量量化表或更小尺寸（如 640×480）。
   - 底层 `jpeg_encoder(param)` 可控制 `param[3]` 4×16 量化表（u32 数组，4 个指针）；高层 `mmf_jpeg_encode` 固定内部表（约 42 KiB@320×240 的高质量，对网页流偏大）。
   - 无缩放：要缩小需调用方先准备好目标分辨率的 YUV。
5. **故障恢复**：接受“一次参数错误/地址 0/硬件挂起 = 需要重启相机”的风险；内核没有 reset/看门狗；不要在无人值守/共享相机上不加串口观测地尝试。最小化风险的做法是每次调用都完整走 `jpeg_open→jpeg_init→jpeg_encoder→jpeg_deInit→jpeg_close`（libmmfhal 即如此），避免长期持 fd/IRQ；绝不能在 `OPEN_IRQ` 后异常退出且不 `CLOSE_IRQ`（会永久占死 IRQ）。
6. **验证与回退**：先在受控环境（相机空闲、串口可观测、可重启）用 libmmfhal 高层 API + 正确 cache flush 重新验证“输入是否真的生效”（预期应能编出自己填的灰帧/渐变帧；若仍不是，再查 bma_virt_to_phys 返回值、参数 fmt 分支、0x80C/0x810 设置）。只有确认且测出 800×480/≤64KiB 的质量、耗时（旧 16.8ms 仅是 320×240）、CPU 占用、与拍照并发行为后，才谈替换网页流编码。

### 7.3 建议

- **短期**：维持软件 libjpeg 路径（现有 `mjpeg_proxy` + `jpeg_nv12.c`，加上旧优化文档里的离线 Huffman 表等低风险优化）；硬件 JPEG 仅做离线/受控实验，不与生产相机共享。
- **中期**：若确需释放 A9 CPU，先做低风险探针：用正确 cache flush 的 `/dev/d4_sma` + `mmf_jpeg_encode` 验证输入生效与 800×480 输出大小/耗时；再决定是否值得承担独占/重启风险。若相机拍照期间无法保证独占，则放弃硬件 JPEG 方案。

---

## 8. 关键文件与行号索引

| 文件 | 关键位置 |
|---|---|
| `D:\nx300work\third_party\samsung-nx-kernel\include\media\drime4\jpeg\d4_jpeg_ioctl.h` | 17-32（ioctl 宏与命令号） |
| `...\include\media\drime4\jpeg\d4_jpeg_type.h` | 17-29（错误码/寄存器偏移）、48-56（中断位）、65-96（REG_INFO 结构） |
| `...\drivers\media\video\drime4\jpeg\d4_jpeg.c` | 31-39（misc 设备/全局）、49-98（iomap）、137-210（probe）、266-309（suspend）、319-406（resume）、447-451（initcall） |
| `...\drivers\media\video\drime4\jpeg\d4_jpeg_ioctl.c` | 44-74（open/KDD/时钟开）、84-105（release/时钟关）、140-243（ioctl switch）、255-272（mmap）、274-281（fops） |
| `...\drivers\media\video\drime4\jpeg\d4_jpeg_ctrl_dd.c` | 58-94（IRQ）、104-128（enable/disable IRQ）、130-141（completion/clock）、143-188（register/deregister/sema）、198-232（phys reg info）、242-281（回调/状态）、293-368（INT_EN 位）、379-472（reset 死代码）、489-592（PMU/clock） |
| `...\include\media\drime4\sma\d4_sma_ioctl.h` | 17-28（SMA ioctl 宏） |
| `...\include\media\drime4\sma\d4_sma_type.h` | 22-25（SMA_Buffer_Info） |
| `...\drivers\media\video\drime4\sma\d4_sma.c` | 41-64（probe 预占 395MiB） |
| `...\drivers\media\video\drime4\sma\d4_sma_ioctl.c` | 33-49（open/release 空）、85-196（ioctl 实现）、208-237（mmap） |
| `...\drivers\media\video\drime4\sma\d4_sma_ctrl_dd.c` | 57-75（alloc）、77-105（free）、107-110（allocated size）、112-162（SMA_TEMP_RESERVED_AREA 死接口） |
| `...\drivers\media\video\drime4\sma\d4_sma_if.h` | 23（`#define SMA_TEMP_RESERVED_AREA`） |
| `...\arch\arm\mach-drime4\d4-cma.c` | 41-83（alloc）、96-133（free）、144-167（get_allocated_size） |
| `...\arch\arm\mach-drime4\include\mach\d4_cma.h` | 29-43（CMA_REGION1 常量） |
| `...\arch\arm\mach-drime4\d4_mem.c` | 33-70（d4_uservirt_to_phys） |
| `...\drivers\base\dma-contiguous.c` | 208-223（初始化）、238-314（declare）、327-387（alloc）、399-424（release） |
| `...\arch\arm\mm\dma-mapping.c` | 606-629（contiguous alloc/free）、669-716（__dma_alloc）、762-786（arm_dma_free） |
| `...\arch\arm\mach-drime4\dev-jpeg.c` | 16-32（资源：PA/IRQ） |
| `...\arch\arm\mach-drime4\dev-sma.c` | 17-27（sma 平台设备/dma_mask） |
| `...\arch\arm\mach-drime4\board-d4-nx300.c` | 1731-1763（reserve/CMA 声明/nosave）、1917-1918（注册 sma）、1939-1941（注册 jpeg） |
| `...\arch\arm\mach-drime4\include\mach\map.h` | 85-95（JPEG 尺寸）、114（SDRAM 0xC0000000）、218（JPEG 基址） |
| `...\arch\arm\mach-drime4\include\mach\irqs.h` | 39（IRQ_JPEG=21） |
| `...\arch\arm\mach-drime4\include\mach\memory.h` | 19（PLAT_PHYS_OFFSET=C0000000） |
| `...\arch\arm\mach-drime4\clock.c` | 169-237（clk_enable/disable 引用计数）、607-674（peri clk enable/disable/set_rate）、1184-1205（jpeg_clk）、1736（时钟表注册） |
| `...\arch\arm\mach-drime4\pm.c` | 985-993（JPEG clock/power 检查宏）、1024-1057（仅打印检查） |
| `...\arch\arm\mm\cache-v7.S` | 303-322（v7_dma_flush_range 按 VA 操作） |
| `...\mm\memory.c` | 3718-3745（follow_pfn 仅 VM_IO/VM_PFNMAP） |
| `...\drivers\media\video\drime4\bma\d4_bma_ioctl.c` | 106-143（BMA_ALLOC/FREE/VIRT_TO_PHYS） |
| `...\drivers\media\video\drime4\opener\d4_opener_ctrl_dd.c` | 55-139（KDD open/close 计数） |
| `...\include\media\drime4\opener\d4_opener_type.h` | 14（MAX_KDD_OPEN_CNT=100）、17-31（KDD_JPEG） |
| `...\arch\arm\configs\drime4_defconfig` | 18/441/446-450（VMSPLIT/PHYS/PREEMPT/HZ）、527-535（SUSPEND/FAST）、680-691（CMA）、1126-1128（RMU/PMU_SELECT）、1366/1377-1378（SMA/JPEG/JPEG_XR） |
| `D:\nx300work\camdump\meta\dmesg.txt` | 6-11（CMA 400M+8M）、27-28（内存）、196-197（nosave 395M）、605-613（jpeg resume/probe success） |
| `D:\nx300work\camdump\meta\dev.txt` | 18（d4_jpeg 10,111 0666）、25（d4_sma 10,62 0666） |
| `D:\nx300work\camdump\meta\lib_firmware.txt` | /lib/firmware 空 |
| `D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\libudd.so.3.1` | `0xd1ac8 jpeg_open`、`0xd1df4/0xd39a0 jpeg_openRegBase(GET_PHYS_REG_INFO+mmap)`、`0xd1f10 jpeg_initialize(REGISTER_INT 0x80046a05/OPEN_IRQ 0x6a01)`、`0xd1fa8 jpeg_deinitialize(CLOSE_IRQ 0x6a02/DEREGISTER_INT 0x80046a06)`、`0xd2224 jpeg_set_yuv_stream`、`0xd268c/0xd2cac/0xd2b0c/0xd291c/0xd30d0/0xd37e8/0xd3908`（寄存器写）、`0xd24c8 jpeg_set_max_compsize(0x414)`、`0xd3594 jpeg_do_encoder_impl`、`0xd31f4`（读 0x6c4/0x6c0 清中断）、`0xd3b2c→0x20d3c bma_virt_to_phys`、`0x20898`（bma fd 检查） |
| `...\bin\camlibs\libmmfhal.so.0` | `0x1aba8 mmf_jpeg_encode`、`0x1bb44 cHalJpeg::Encode`（参数表构造：param[3]=静态量化表、param[4/5]=宽高、param[7..10]=p1..p4、param[15]=outbuf、param[16]=20000 超时、param[17]=容量低16位）、`0xd9c4 jpeg_open`、`0xdfb8 jpeg_init`、`0xdfe8 jpeg_encoder`、`0xe09c jpeg_deInit`、`0xd580 jpeg_close` |
| `...\bin\camlibs\libsys-mmap-manager.so` | `0xc548 sysmmap_osif_open`（识别内核预分配的 395MiB SMA）、`0xc7a0 sysmmap_osif_alloc`（SMA_SET_CACHE+mmap，不走 SMA_ALLOC）、`0xcba4 sysmmap_osif_alloc_buf`（才调 SMA_ALLOC 并重试 50×100ms）、`0xd0a0 get_base_buf_info`（0x80047304/0x80047301） |
| `D:\workbuddy\2026-10-16-19-57-08\daemon-build\{jpeghelper.c,jpegsrv.c,jpegctl.c,smaprobe.c}` | 旧实验代码：jpeghelper/jpegsrv 以 `O_RDWR` mmap `/dev/d4_sma` 后直接填数、无 cache flush；jpegctl 未 `bma_open()` 即调用 `jpeg_encoder(param)`（导致地址全 0 的直接原因） |
| `D:\workbuddy\2026-10-16-19-57-08\docs\nx300-params-reverse-engineering.md` | 620-837（旧硬件 JPEG 实验记录与结论） |

---

## 9. 本次核验未做/不可证事项

- 未连接相机、未实际运行硬件 JPEG、未验证寄存器各位域语义（无 DRIMe4 JPEG 数据手册；表中寄存器含义由内核 reset 序列 + libudd 写入模式交叉推断，已标注）。
- 未验证 16 对齐之外的硬件限制（如最大分辨率、最小分辨率、具体支持的 YUV 采样格式、JPEG 输出缓冲是否必须 4/16 对齐、是否支持 restart marker 等）；这些需原厂寄存器文档或受控实机实验。
- 未核验 vmlinux 二进制与源码哈希一致性；但 defconfig + dmesg CMA 地址/大小（0xC6800000/400MiB/395MiB nosave/8MiB global）+ 设备节点 + 驱动 probe 日志与源码完全对应。
- 未分析 `libjpeg` 软件编码路径之外的其他硬件编码器（MFC/H.264 不在本报告范围）。
