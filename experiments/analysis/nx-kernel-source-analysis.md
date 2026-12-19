# NX300 内核源码（atsidaev/samsung-nx-kernel）MFC 驱动与卡死原因源码级分析

> 日期：2026-12-18
> 性质：**纯离线源码分析**。只从 GitHub 下载源码到 `D:\nx300work\third_party\samsung-nx-kernel`，只读取本地已有的 `D:\nx300work\camroot`、`D:\nx300work\mfcwork`、`D:\nx300work\camdump` 作为对照；**未连接相机、未执行任何设备操作**。
> 仓库根目录（下文相对路径均相对此目录）：`D:\nx300work\third_party\samsung-nx-kernel`
> 标注：**【已确认】** = 源码/二进制直接可见；**【源码推断】** = 由源码路径直接推导但未在 NX300 1.45 真机验证；**【待核实】** = 需要串口/1.45 内核镜像才能定论。

---

## 0. 一句话结论

1. 这个仓库就是 **NX300 原厂开放的内核源码包（Linux 3.5.0 + DRIMe4 平台，`nx300.tar.gz`）**，实际在用的 MFC 驱动是 `drivers/media/video/drime4/mfc5x/`（**FIMV v5.x** 驱动，30 个文件约 1.2 万行），不是 mainline `drivers/media/video/s5p-mfc/`（那份在 `drime4_defconfig` 里根本没开）。
2. 仓库里带着与相机内建固件**逐字节一致**的 `firmware/mfd_vo_130329.bin.ihex`：转二进制后 **379,056 B，md5 `fd2f655e57fd855c3c7879cf038cd957`**，与 NX300M 1.15 vmlinux `builtin_fw` 表里的 blob 完全相同；`firmware/Makefile:141` 把它挂到 `CONFIG_VIDEO_MFC5X`，在 `CONFIG_FIRMWARE_IN_KERNEL=y` 下编译进 `.builtin_fw` 段，由 `request_firmware_nowait("mfd_vo_130329.bin")` 命中内建表直接使用。
3. 用户态观测到的 `ioctl 0x80000005 / 0x80000006 / 0x80000014` 实为 **`0x00800005 / 0x00800006 / 0x00800014`**（反汇编里是 `mov r1,#5; movt r1,#0x80`，rizin 省略了前导 0），与源码 `mfc_interface.h:34/35/40` 完全对应：`IOCTL_MFC_HW_INIT` / `IOCTL_MFC_FB_STATE` / `IOCTL_MFC_GET_MMAP_SIZE`。NX300M 1.15 vmlinux 中本驱动特有字符串（`&mfcdev->wait_sys`、`&mfcdev->wait_codec[0/1]`、`IOCTL_MFC_HW_INIT`、`MFC NLC : %d`、`mfc_pd`、`mfd_vo_130329.bin` 等）与源码逐条、按相同顺序对应，说明 **NX300M 1.15 与 NX300 1.45 用的是同一份 mfc5x 驱动代码线**。
4. **裸 `open("/dev/s5p-mfc")` 本身不碰 MFC 硬件寄存器**（只做 `mutex_lock`、`clk_get("mfc")+clk_set_rate(300MHz)`、`kzalloc` 实例、分配实例号）；但源码里存在两个可直接解释“卡死”的确定性缺陷：
   - **缺陷 A（确定性死锁，源码直接证明）**：`IOCTL_MFC_ENC_INIT` / `IOCTL_MFC_DEC_INIT` 在实例状态不等于 `INST_STATE_CREATE` 时 `break` **忘了 `mutex_unlock(&dev->lock)`**（`mfc_dev.c:1266-1275`、`1287-1296`）。此后任何进程的 `open()`/`ioctl()`/`close()` 都永久卡在 `mutex_lock(&mfcdev->lock)`（不可中断睡眠，`mfc_dev.c:942`），表现为驱动/相机调 MFC 时整机假死。
   - **缺陷 B（裸 open→close 必踩的硬件路径）**：`mfc_power_on()`（`mfc_clock_on()`，开 `cod` 时钟门控 `GCLKCON1[8]`）**只在 `IOCTL_MFC_HW_INIT` 的 id==0 分支里调用**（`mfc_dev.c:1222`）；而 `mfc_release()` 在 `inst_cnt` 变 0 时**无条件先调 `mfc_fb_reset()`**（`mfc_dev.c:1121-1124`），后者直接 `readl/writel` 访问 `0x5009f000`（`DRIME4_FB_*` 寄存器）。裸 open 从未做过 HW_INIT，时钟门控处于关闭状态（若相机侧没有别的 fd 持有），在关闭 fd / 进程退出时对关时钟的 CODEC 模块读寄存器**可能导致总线挂死**；即便能读回，也会在 `while(1)` 里无调度地忙等 5 秒（`FB_RESET_TIMEOUT=5000ms`），超时后打印 `FB reset timeout!!`，再 `clk_disable` 触发 `Attempting to disable clock mfc with refcnt 0` 的 WARN。
5. 另外还有多项会放大风险的源码问题：HW_INIT 完全信任用户态传入的物理基址 `0xc8000000`/`0xcc000000`（无校验，直接 `memcpy` 379KB 固件到 `phys_to_virt(base0)`）、每次 `open` 都重复 `clk_get + clk_set_rate(300MHz)` 且不配对 `clk_put`、`mfc_create_inst()` 失败继续解引用 NULL、实例槽满时 `inst_ctx[-1]` 越界写、异步固件加载与 `misc_register` 存在开机竞态、`cod`/`srp` 两个 clk 对象共用同一门控/复用位、`mfc_dbg/mfc_err/mfc_info` 在默认配置（`CONFIG_VIDEO_MFC5X_DEBUG` 未开）下是**空宏**（所以 dmesg 里 0 条 mfc 日志是正常现象，不能据此判断驱动没跑）。
6. **安全调用结论**：仅靠用户态无法把“裸 open→close”变成安全操作（时钟只能由驱动的 `HW_INIT` 打开，用户态无合法途径预先开时钟）；唯一相对可控的是完整走官方 `SsbSipMfcEncOpen → SsbSipMfcEncInit → ... → Close` 且要求 HW_INIT 明确成功、绝不重复 INIT、确保独占与可恢复（满电/串口/last_kmsg），但驱动本身无看门狗（`CONFIG_DRIME4_WDT`/`CONFIG_WATCHDOG` 均未开）、上述缺陷无法在只读系统上修复，**风险仍不可接受，不建议用于产品**。

---

## 1. 仓库获取与构成

### 1.1 获取方式【已确认】

```bash
# 远端只有 master 一个分支（git ls-remote 仅返回 refs/heads/master）
git -c http.proxy=http://127.0.0.1:7890 clone --depth 1 \
  https://github.com/atsidaev/samsung-nx-kernel.git \
  /d/nx300work/third_party/samsung-nx-kernel
```

| 项 | 值 |
|---|---|
| 本地路径 | `D:\nx300work\third_party\samsung-nx-kernel` |
| 体积 / 文件数 | 667 MB / 40,135 个文件（`git clone` 统计） |
| 分支 / tag | 仅 `master`（无 tag、无其他分支） |
| HEAD | `780274609c6c874d08ea9007a53cfbb3231cefa5`，2019-06-20，作者 Alexander Tsidaev，提交说明 `Kernel sources from NX300 opensouce package (nx300.tar.gz)` |
| 浅克隆完整性 | `--depth 1` 即完整工作树；Windows 大小写不敏感导致 16 组 netfilter 头文件/源文件冲突警告（内核构建常见，不影响 MFC 分析） |

> 备注：clone 输出有 `include/linux/netfilter/xt_*.h`、`net/netfilter/xt_*.c` 大小写冲突警告（Linux 3.5 老代码在 Windows 上的固有问题），MFC 相关文件均无冲突。

### 1.2 版本与支持机型【已确认】

- `Makefile:1-5`：`VERSION=3 PATCHLEVEL=5 SUBLEVEL=0 EXTRAVERSION= NAME=Saber-toothed Squirrel` → **Linux 3.5.0**，与 NX300 1.45 的 `uname -r` 3.5.0 一致。
- `build.sh`：仅支持两种目标：
  - `nx300` → `make ARCH=arm drime4_defconfig`
  - `nx2000` → `make ARCH=arm drime4_nx2000_defconfig`（**注意：`arch/arm/configs/` 里没有 `drime4_nx2000_defconfig`，只有 `drime4_defconfig`、`drime4_ximage_defconfig`、`drime4_ximage_gu_defconfig`**）
  - 编译命令 `ARCH=arm CROSS_COMPILE=arm-none-linux-gnueabi- uImage`；模块只复制 `ath.ko`、`ath6kl_sdio.ko`、`cfg80211.ko`（与相机 rootfs 里实际存在的 .ko 完全一致，见 `mfc-offline-analysis.md §2.2`）。
- `arch/arm/configs/drime4_defconfig`：`CONFIG_DEFAULT_HOSTNAME="nx300"`（40 行）、`CONFIG_MACH_D4_NX300=y`（275 行）、`CONFIG_DRIME4_REAL_BOARD=y`（279 行）、`CONFIG_CPU_DRIME4=y`（273 行）。
- `arch/arm/mach-drime4/` 板级文件：`board-d4-nx300.c`（NX300）、`board-d4-nx2000.c`（NX2000）、`board-d4-galaxynx.c` / `board-d4-galaxynx-simulator.c`（内部的 Galaxy NX 项目）、`board-d4jig2nd.c`；`arch/arm/configs/drime4_ximage*_defconfig` 是 ximage 用配置。
- 版本快照时间：`arch/arm/mach-drime4/include/mach/version_nx300.h:26-32`：
  ```c
  #define CSC_PROJECT        "NX300"
  #define CSC_VER_DATE_YEAR  "12"
  #define CSC_VER_DATE_MON   "08"
  #define CSC_VER_DATE_DAY   "07"
  #define CSC_FW_VERSION_USER "00.01"
  #define CSC_FW_VERSION_FULL ... // "NX300_FW_X_F1208071"
  ```
  → 这是 **2012-08-07 的 NX300 开放源码快照（版本 00.01）**，而用户相机是 2014 年的 1.45 量产固件；二者同属 DRIMe4/Linux 3.5.0 同一代码线，但理论上 1.45 可能有后续修补（见 §6）。

### 1.3 仓库带/不带什么【已确认】

| 内容 | 情况 |
|---|---|
| device tree（dts） | **没有 DRIMe4/NX300 dts**（`arch/arm/boot/dts/` 里无 d4/drime/nx 相关文件），全部用 `arch/arm/mach-drime4/board-d4-nx300.c` 等 C 板级文件 + `dev-*.c` platform_device |
| 内核 config | 有 `arch/arm/configs/drime4_defconfig`（NX300）、`drime4_ximage_defconfig`、`drime4_ximage_gu_defconfig`；**没有预置 `.config`，没有预编译 uImage/vmlinux/.o** |
| MFC 驱动 | **两份**：① `drivers/media/video/drime4/mfc5x/`（`CONFIG_VIDEO_MFC5X=y`，NX300/NX2000 实际使用）；② `drivers/media/video/s5p-mfc/`（mainline V4L2 MFC 5.1，`CONFIG_VIDEO_SAMSUNG_S5P_MFC` 未设置、`CONFIG_VIDEO_SAMSUNG` 未设置、`drivers/media/Makefile` 不编译它，与本机无关） |
| MFC 固件 | 只有二进制 Intel HEX：`firmware/mfd_vo_130329.bin.ihex`、旧版 `firmware/mfd_vo_120406.bin.ihex`；**没有 RISC 固件 C 源码或构建脚本** |
| 其他固件 | `firmware/ath6k/AR6003/hw2.1.1/{athtcmd_ram,bdata-nx300,bdata-nx2000,bdata-nx300-Tunisia,fw-3}.bin.ihex`、`convert.sh`（`objcopy -Ibinary -Oihex`） |
| 用户态 API 头 | `drivers/media/video/drime4/mfc5x/SsbSipMfcApi.h`（389 行，声明 `SsbSipMfcEncOpen/Init/Exe/...`，`SAMSUNG_MFC_DEV_NAME "/dev/s5p-mfc"`），与 rootfs 里 `libsecmfcencapi`/`libmmfhal` 同名 API 对应 |
| 关键 config（drime4_defconfig） | 下述均为行号：`CONFIG_VIDEO_MFC5X=y`(1379)、`CONFIG_VIDEO_MFC_MAX_INSTANCE=2`(1380)、`CONFIG_VIDEO_MFC_MEM_PORT_COUNT=2`(1381)、`# CONFIG_VIDEO_MFC5X_DEBUG is not set`(1382)、`CONFIG_VIDEO_SAMSUNG_MEMSIZE_MFC0=32768`(1388)、`..._MFC1=32768`(1389)、`CONFIG_DRIME4_MEM_CMA=y`(1393)、`CONFIG_FW_LOADER=y`(668)、`CONFIG_FIRMWARE_IN_KERNEL=y`(669)、`CONFIG_EXTRA_FIRMWARE=""`(670)、`CONFIG_PM=y`(546)、`# CONFIG_PM_RUNTIME is not set`(545)、`CONFIG_SUSPEND=y`(526)、`CONFIG_SCORE_FAST_RESUME=y`(535)、`CONFIG_PMU=y`(1127)、`CONFIG_PMU_SELECT=y`(1128)、`CONFIG_DRIME4_PMU=y`(336)、`# CONFIG_DRIME4_WDT is not set`(335)、`# CONFIG_WATCHDOG is not set`(1220)、`CONFIG_CMA=y`(680)、`CONFIG_CMA_SIZE_MBYTES=8`(686)、`CONFIG_DRIME4_MEM_CMA=y`(1393)、`CONFIG_DRIME4_SRP=y`(1376)、`# CONFIG_S5P_DEV_MFC is not set`(268) |

---

## 2. 固件证据（与本机内建固件逐字节核对）

### 2.1 `firmware/mfd_vo_130329.bin.ihex` → bin，md5 完全一致【已确认】

用 Python 解析 Intel HEX（`typ=0` 数据、`typ=4` 扩展线性地址）得到二进制：

| 文件 | 大小 | md5 |
|---|---|---|
| `firmware/mfd_vo_130329.bin.ihex` 解码后 | **379,056 B (0x5c8b0)** | **`fd2f655e57fd855c3c7879cf038cd957`** |
| `firmware/mfd_vo_120406.bin.ihex` 解码后（旧版，被注释掉的备选） | 378,928 B | `c7d1c6f519c9f9eb727a275b1af8bbb1` |

- 前者与 `mfc-offline-analysis.md §2.5` 从 NX300M 1.15 vmlinux `builtin_fw[0]` 提取的 379,056 B blob md5 完全相同（`fd2f655e57fd855c3c7879cf038cd957`）。
- 该 blob 做 32-bit 字节序翻转后可见 `Re-start Main`、`Invaild Sequence Header`、`Firmware Hanged [%x]`、`Dynamic Context Allocation Successful...` 等 MFC 固件内部日志串（与离线报告一致），确认是编解码固件本体。
- 驱动引用名：`mfc_dev.c:64-66`
  ```c
  #define MFC_MINOR   252
  //#define MFC_FW_NAME "mfd_vo_120406.bin"
  #define MFC_FW_NAME "mfd_vo_130329.bin"
  ```

### 2.2 固件进入内核 `.builtin_fw` 表的机制【已确认】

1. `firmware/Makefile:141-149` 原文：
   ```make
   fw-shipped-$(CONFIG_VIDEO_MFC5X) += mfd_vo_130329.bin
   fw-shipped-$(CONFIG_WLAN) += ath6k/AR6003/hw2.1.1/athtcmd_ram.bin
   ...
   fw-shipped-$(CONFIG_WLAN) += ath6k/AR6003/hw2.1.1/bdata-nx300.bin
   fw-shipped-$(CONFIG_WLAN) += ath6k/AR6003/hw2.1.1/bdata-nx2000.bin
   fw-shipped-$(CONFIG_WLAN) += ath6k/AR6003/hw2.1.1/fw-3.bin
   ```
2. `firmware/Makefile:252`：`obj-$(CONFIG_FIRMWARE_IN_KERNEL) += $(patsubst %,%.gen.o, $(fw-shipped-y))`；`.ihex` 先由 `cmd,ihex`（objcopy）转成 bin（`firmware/Makefile:236-239`），再由 `cmd,fwbin`（`firmware/Makefile:170-193`）生成 `.S`：`.incbin` 二进制到 `.rodata`，并在 `.builtin_fw` 段放一项 `{name, data, size}`。
3. `drime4_defconfig`：`CONFIG_FIRMWARE_IN_KERNEL=y` + `CONFIG_VIDEO_MFC5X=y` → 必然内建 `mfd_vo_130329.bin`（`CONFIG_EXTRA_FIRMWARE=""` 不影响 `fw-shipped-y`；`CONFIG_EXTRA_FIRMWARE` 只用于 `fw-external-y`）。`firmware/Makefile:110` 的 `ifdef CONFIG_FIRMWARE_IN_KERNEL` 只影响 keyspan 条目，不影响 mfd。
4. `drivers/base/firmware_class.c`：
   - `35-51`：`fw_get_builtin_firmware()` 遍历 `__start_builtin_fw..__end_builtin_fw`，按 `strcmp(name, b_fw->name)` 命中后直接 `fw->size = b_fw->size; fw->data = b_fw->data;`（**不读文件系统**）。
   - `473-501` `_request_firmware_prepare()`：内建命中时直接 `return NULL`（不创建 uevent/等待用户态 helper）。
   - `634-667` `request_firmware_work_func()`：`IS_ERR_OR_NULL(fw_priv)` → `ret = 0` → 直接 `fw_work->cont(fw, context)`。
   - `686-713` `request_firmware_nowait()`：**总是 `schedule_work(&fw_work->work)` 后立即返回 0**。
   - `614-621` `release_firmware()`：对 builtin 固件只 `kfree(fw)`，不释放 rodata。

### 2.3 驱动的固件加载路径与副作用【已确认】

- `mfc_dev.c:1875-2020` `mfc_probe()`：
  - `1889-1892`：
    ```c
    mutex_init(&mfcdev->lock);
    init_waitqueue_head(&mfcdev->wait_sys);
    init_waitqueue_head(&mfcdev->wait_codec[0]);
    init_waitqueue_head(&mfcdev->wait_codec[1]);
    ```
    这正是 NX300M 1.15 vmlinux 里 `&mfcdev->lock`/`&mfcdev->wait_sys`/`&mfcdev->wait_codec[0]`/`&mfcdev->wait_codec[1]` 四个 lockdep 名字串的来源（内核 3.5 的 `mutex_init`/`init_waitqueue_head` 会把实参名存进 lockdep map）。
  - `1939`：`request_irq(mfcdev->irq, mfc_irq, IRQF_DISABLED, mfcdev->name, mfcdev)`。
  - `1960`：`mfc_init_pm(mfcdev)`；失败只打印 `"failed to init. MFC PM interface"`（KERN_ERR，见 `1962`）。
  - `1981-1987`：
    ```c
    ret = request_firmware_nowait(THIS_MODULE, FW_ACTION_HOTPLUG, MFC_FW_NAME,
                                  &pdev->dev, GFP_KERNEL, pdev,
                                  mfc_firmware_request_complete_handler);
    if (ret)
        dev_err(&pdev->dev, "could not load firmware (err=%d)\n", ret);
    ```
  - `2011`：`misc_register(&mfc_miscdev)`（minor 252、name `"s5p-mfc"`，`1855-1859`）。
  - 之后才 `return 0`（`2020`）。
- `mfc_dev.c:1861-1872` 回调：
  ```c
  static void mfc_firmware_request_complete_handler(const struct firmware *fw, void *context)
  {
      if (fw != NULL) {
          mfcdev->fw.info = fw;     // 注意 mfc_load_firmware 被注释掉了，加载推迟到 HW_INIT
      } else {
          mfc_info("failed to load MFC F/W, MFC will not working\n"); // debug off 时为空宏
      }
  }
  ```
- **开机竞态（源码推断）**：`request_firmware_nowait` 只是 `schedule_work`（`firmware_class.c:710-711`），`mfc_probe` 没等完成就 `misc_register`。Windows 极短：若 `/dev/s5p-mfc` 在 workqueue 回调执行前被打开并调用 `IOCTL_MFC_HW_INIT`，`1236` 行 `mfcdev->fw.info->data` 会 NULL 解引用。正常开机用户态启动远晚于 workqueue，实际几乎不会发生，但属于无同步保护的设计缺陷。
- **对上一份报告的一点修正**：由于走的是异步 `request_firmware_nowait` 且失败回调里的 `mfc_info` 在默认配置下被编译为空宏（见 §4.7），即使内建固件真的缺失，**probe 也不会打印 `could not load firmware (err=%d)`**（那行只在 `request_firmware_nowait` 同步返回非 0，如 kzalloc/try_module_get 失败时打印），设备节点仍会注册，直到第一次 `HW_INIT` 因 `fw.info == NULL` 崩溃。不过当前固件确实内建且 md5 匹配，这个分支不会走到。

---

## 3. MFC 驱动形态、设备节点、资源与时钟

### 3.1 设备注册与资源【已确认】

- `arch/arm/mach-drime4/dev-mfc.c`（由 `arch/arm/mach-drime4/Makefile:58` `obj-${CONFIG_VIDEO_MFC5X} += dev-mfc.o` 编译）：
  - `s5p_mfc_resource[]`：`IORESOURCE_MEM` = `DRIME4_PA_CODEC`(0x50090000，`include/mach/map.h:217`) 起 **64 KB**；`IORESOURCE_IRQ` = `IRQ_CODEC_MFC`。
  - `platform_data` = `codec_fb_pdata[]`（`drime4_codec_framebuffer_info` 表：CIF 352x288、VGA 640x480、HD 1920x1080、720P 1280x720、SD 720x480、HD 1920x816，用于 FB 硬件配置）。
  - `platform_device drime4_device_mfc = { .name = "s5p-mfc", .id = -1, ... }`。
- `arch/arm/mach-drime4/board-d4-nx300.c:1950-1952`：
  ```c
  #if defined(CONFIG_VIDEO_MFC5X)
      platform_device_register(&drime4_device_mfc);   // CONFIG_VIDEO_MFC5X
  #endif
  ```
  （NX2000 板在 `board-d4-nx2000.c:1780-1781`。）
- 驱动侧：`mfc_dev.c:64` `MFC_MINOR=252`，`mfc_dev.h:26` `MFC_DEV_NAME "s5p-mfc"`，`mfc_dev.c:1855-1859` miscdevice → 与相机运行时 `/dev/s5p-mfc`（misc 10,252）一致。
- 驱动文件清单（`drivers/media/video/drime4/mfc5x/`，共 30 文件 12,230 行）：

  | 文件 | 作用 |
  |---|---|
  | `mfc_dev.c` (2272) / `mfc_dev.h` (119) | probe/open/release/ioctl/mmap/PM suspend，核心 |
  | `mfc_interface.h` (542) | ioctl 编号、`mfc_common_args`、编码/解码参数结构 |
  | `mfc_user.h` (442) | 旧版用户 ABI 定义（ioctl 编号几乎一致，缺 HW_INIT/FB_STATE/SET_BUF_CACHE） |
  | `mfc_ctrl.c` (196) | `mfc_reset`、`mfc_load_firmware`、`mfc_start`、`mfc_sleep`、`mfc_wakeup` |
  | `mfc_cmd.c` (633) / `.h` (90) | H2R/R2H 命令、`mfc_irq`、`mfc_wait_sys`、超时宏 |
  | `mfc_pm.c` (419) / `.h` | 时钟/电源（注意死代码分支，见 §4.6） |
  | `mfc_inst.c` (233) / `.h` | 实例创建销毁、状态机、配置 |
  | `mfc_buf.c` (896) / `.h` | 端口 0/1 缓冲区分配器（free list） |
  | `mfc_mem.c` (739) / `.h` | 内存管理器（固定物理基址/CMA/vmalloc 三选一） |
  | `mfc_enc.c` (1386) / `mfc_dec.c` (2245) | 编码/解码流程与 H2R 命令 |
  | `mfc_shm.c` (66) | 实例共享内存（1 KB，位于端口 0） |
  | `SsbSipMfcApi.h` (389) | 对应用户态 SsbSipMfc* API 头 |
  | `anon-allocator.c` 等 | 独立杂项分配器，与 MFC 主路径无关 |

### 3.2 时钟 / 电源域【已确认】

- **活动代码**是 `mfc_pm.c:24-150` 的第一段 `#if defined(CONFIG_CPU_DRIME4)`；`152-385` 的 `#elif defined(CONFIG_CPU_DRIME4)`（含 `MFC_PARENT_CLK_NAME "mout_mfc0"`、`pm_runtime_get_sync` 等）是**永远不会编译的死代码**（同一条件的分支重复，原作者把原 S5PV210 分支的条件直接替换成了 DRIME4）。
- 活动段要点：
  - `mfc_pm.c:27-28`：`#define MFC_CLK_NAME "mfc"`、`#define MFC_PD_NAME "mfc_pd"`。
  - `mfc_init_pm()` `mfc_pm.c:32-57`：
    ```c
    sprintf(pm->clk_name, "%s", MFC_CLK_NAME);
    sprintf(pm->pd_name, "%s", MFC_PD_NAME);
    pm->clock = clk_get(mfcdev->device, pm->clk_name);
    if (pm->clock == -2) return -EINVAL;
    if (IS_ERR(pm->clock)) ret = -ENOENT;
    clk_set_rate(pm->clock, 300 * 1000000);
    return ret;
    ```
    注意 `pd_name="mfc_pd"` 只被 `sprintf` 进 `pm->pd_name`，**后续没有任何 `pd` 使用**（没有 `pm_runtime`、没有设备电源域 API）；vmlinux 里出现 `mfc_pd` 字符串就是这次 `sprintf` 带进去的。
  - `mfc_clock_on()/off()` `mfc_pm.c:64-72`：`clk_enable(pm->clock)` / `clk_disable(pm->clock)`。
  - `mfc_power_on()` `mfc_pm.c:81-107`：`#ifdef CONFIG_PMU_SELECT` 下因 `#if 0` 屏蔽了所有 `d4_pmu_*` 掉电/上电序列，实际只执行 `mfc_clock_on()`（103 行）。`CONFIG_PMU_SELECT=y` 在 `drime4_defconfig:1128`。
  - `mfc_power_off()` `mfc_pm.c:110-137`：只执行 `mfc_clock_off()`（133 行）。
  - `mfc_bus_disable()` `mfc_pm.c:140-150`：suspend 用，`d4_pmu_check(PMU_CODEC)` + `d4_pmu_isoen/scpre/scall_set(PMU_CODEC, ON)` + `mfc_clock_off()`；**正常运行时不会调用**。
  - 无 `CONFIG_PM_RUNTIME`（defconfig:545 未开）、无 `CONFIG_CPU_FREQ`（未出现在 defconfig），所以 `mfc_power_on/off` 对 `atomic_t power` / `pm_runtime` 的那套完全没编进来。
- **时钟本体**在 `arch/arm/mach-drime4/clock.c`：
  - `1187-1227` 定义 `cod_clk`：
    ```c
    static struct clk cod_clk = {
        .name = "cod",
        .lookup = { .dev_id = "s5p-mfc", .con_id = "mfc" },   // 1224
        .type = CLK_PERI,
        .ops = &drime4_clk_peri_ops,
        .flags = CLK_SEL_FREQ | CLK_GCON,
        .u.mux = { .sel_table = cod_freq_table, },
        .freq_reg = CLK_REG(GCLKSEL2, 0, 0xF),               // 复用选择 bits[3:0]
        .con_reg  = CLK_REG(GCLKCON1, 8, 1),                 // 门控 bit8
    };
    ```
  - `cod_freq_table`（`1205-1220`）：`{9, 1, &syspll2_fout_div4} /* 300Mhz */`；`mfc_init_pm` 的 `clk_set_rate(300MHz)` 走 `drime4_peri_clk_setrate()`（`clock.c:652-674`）精确匹配 `sel_rate == rate` 后把 `GCLKSEL2[3:0]` 写成 9。
  - `clk_enable/clk_disable`（`clock.c:169-232`）按 `clk->refcnt` 引用计数；`refcnt==0` 时 `clk_disable` 打印 `WARN(1, "Attempting to disable clock %s with refcnt 0", ...)`（`clock.c:198-203`）并直接返回；`refcnt==1` 时才调 `drime4_peri_clk_disable()` 清 `GCLKCON1[8]`（`clock.c:607-650`）。
  - **别名陷阱**：紧接的 `srp_clk`（`clock.c:1229-1240`）`dev_id="d4_srp"` 但 `.freq_reg` 同样是 `GCLKSEL2[0..3]`、`.con_reg` 同样是 `GCLKCON1[8]` —— `cod` 与 `srp` 两个独立 `clk` 对象共用同一硬件复用位和门控位，各自维护 `refcnt`，互不知情。`CONFIG_DRIME4_SRP=y`（defconfig:1376），若 SRP 正在用时钟，MFC 的 `clk_disable("mfc")` 会把 `GCLKCON1[8]` 清掉，反之 `clk_set_rate("mfc",300MHz)` 会改 `GCLKSEL2`。属于潜在并发风险。
  - **PMU_CODEC 电源**：活动代码从未真正调用 `d4_pmu` 给 CODEC 上电（只在不执行的 `#if 0` / suspend 的 `mfc_bus_disable` 中出现）。`pm.c:975-983` 的 `__DRIME4_VA_CODEC_CLK_ON()`（GCLKCON1 bit8）和 `__DRIME4_VA_CODEC_PWR_ON()`（PMU_SCACK bit8 反向）表明硬件上有独立 CODEC 电源位，但驱动正常运行假设它一直开着；相机 dmesg 仅在第 527 行 suspend 流程有 `PMU not responding (!ack)`（`camdump/meta/dmesg.txt:527`），与正常开机 MFC 无关，但说明 PMU 通信本身在该机固件上并不总是可靠（**待核实**：若某次 resume 后 PMU_CODEC 真的掉了，MFC 寄存器访问同样可能挂总线）。

### 3.3 中断与等待队列【已确认】

- 中断号 `IRQ_CODEC_MFC`，`request_irq(..., IRQF_DISABLED)`；`mfc_irq()` `mfc_cmd.c:126-217`：
  - `130`：`struct mfc_inst_ctx *ctx = dev->inst_ctx[0];`（只取 0 号实例，多实例时是共享全局变量）。
  - `132-133`：读 `MFC_RISC2HOST_CMD`（0x50090044）和 `DRIME4_FB_INTR_STAT`（0x5009f008）。
  - `138-140`：合法 R2H 命令范围 `OPEN_CH_RET(0x01)..CLOSE_CH_RET(0x02)`、`SEQ_DONE_RET(0x04)..EDFU_INIT_RET(0x10)`、`ERR_RET(0x20)`；读 ARG1..4（`143-146`）。
  - `172-180`：仅当 `fb_intr_stat & 0x1` 或 `& 0x2` 时清中断，且只有 `ctx && ctx->fb_state == FB_OFF` 才 `dev->irq_sys=1; wake_up(&dev->wait_sys)`。
  - `181-185`：其它值打印 `"[MFC_ERR]Invalid interrupt!\n"`，写 `0` 到 `MFC_RISC_HOST_INT` 后**直接 return，不唤醒 wait_sys**（因此若硬件给出异常中断，等待方只能等 `wait_event_timeout` 超时，最长 5 秒，不会立即返回）。
  - `204-214`：正常路径 `dev->irq_sys = 1; wake_up(&dev->wait_sys); write 0xFFFF MFC_SI_RTN_CHID; write 0 MFC_RISC2HOST_CMD; write 0 MFC_RISC_HOST_INT`。
- 等待函数 `mfc_wait_sys()` `mfc_cmd.c:246-279`：
  ```c
  if (wait_event_timeout(dev->wait_sys, dev->irq_sys, timeout) == 0) {
      mfc_err("F/W timeout: 0x%02x\n", ret);  // debug off 时为空
      dev->irq_sys = 0; return false;
  }
  dev->irq_sys = 0;
  ...
  ```
  `wait_event_timeout` 是 `TASK_UNINTERRUPTIBLE`，且调用时持有 `dev->lock`（全部 ioctl 都在 mutex 内调用）。
- 超时宏 `mfc_cmd.h:21-24`：
  ```c
  #define H2R_CMD_TIMEOUT   100   /* ms */
  #define H2R_INT_TIMEOUT   5000  /* ms */
  #define CODEC_INT_TIMEOUT 1000  /* ms */
  #define FB_RESET_TIMEOUT  5000  /* ms */
  ```
  `write_h2r_cmd()`（`mfc_cmd.c:353-382`）以 `schedule_timeout_uninterruptible(1)` 轮询 `MFC_HOST2RISC_CMD == H2R_NOP`，最多 100 ms；超时返回 false → `MFC_CMD_FAIL`。
  各命令等待上限：`FW_STATUS_RET`/`SYS_INIT_RET`/`OPEN_CH_RET`/`CLOSE_CH_RET`/`SLEEP_RET` 均 5000 ms；`WAKEUP_RET` 20000 ms（`mfc_cmd.c:459`，只在 resume）；`SEQ_DONE_RET`/`INIT_BUFFERS_RET`/`FRAME_DONE_RET` 1000 ms。
  **所有等待都有超时上界，不是无限等待**——源码里真正的“无限阻塞”来自 `mutex_lock`（见 §5.1）和可能的寄存器总线挂死（见 §5.2）。

---

## 4. 关键函数逐项（附行号与关键片段）

### 4.1 ioctl 编号表（`mfc_interface.h:30-47`，驱动 `mfc_dev.c:1190-1548` 分发）

| 编号 | 名称 | 处理位置 | 说明 |
|---|---|---|---|
| `0x00800001` | `IOCTL_MFC_DEC_INIT` | `mfc_dev.c:1265-1284` | 要求实例 state==`INST_STATE_CREATE`；失败分支 **漏 unlock** |
| `0x00800002` | `IOCTL_MFC_ENC_INIT` | `mfc_dev.c:1286-1305` | 同上，**漏 unlock** |
| `0x00800003` | `IOCTL_MFC_DEC_EXE` | `mfc_dev.c:1307-1336` | 解码一帧 |
| `0x00800004` | `IOCTL_MFC_ENC_EXE` | `mfc_dev.c:1338-1371` | 编码一帧 |
| **`0x00800005`** | **`IOCTL_MFC_HW_INIT`** | `mfc_dev.c:1215-1261` | 仅 `mfc_ctx->id==0` 执行：上电+内存初始化+装载固件+`mfc_start`；打印 `id = %d`、`IOCTL_MFC_HW_INIT` |
| **`0x00800006`** | **`IOCTL_MFC_FB_STATE`** | `mfc_dev.c:1192-1213` | 设置 `ctx->fb_state`（`FB_ON=0`/`FB_OFF=1`）与 `ctx->nlc_state`（`NLC_ON=1`/`NLC_OFF=2`），打印 `MFC NLC : %d` |
| `0x00800010` | `IOCTL_MFC_GET_IN_BUF` | `mfc_dev.c:1373-1417` | 从端口 1/0 分配缓冲区，返回 `offset` |
| `0x00800011` | `IOCTL_MFC_FREE_BUF` | `mfc_dev.c:1419-1428` | 释放 |
| `0x00800012` | `IOCTL_MFC_GET_REAL_ADDR` | `mfc_dev.c:1430-1447` | offset→物理地址 |
| **`0x00800014`** | **`IOCTL_MFC_GET_MMAP_SIZE`** | `mfc_dev.c:1472-1487` | 要求 state==CREATE（此时无 mutex 未解锁问题）；返回端口 0+1 可 mmap 字节数，`ret_code=MFC_OK(1)` |
| `0x00800018` | `IOCTL_MFC_SET_IN_BUF` | `mfc_dev.c:1490-1512` | 仅 `CONFIG_VIDEO_MFC_VCM_UMP` 编译，本配置未用 |
| `0x0080001c` | `IOCTL_MFC_WORK_TILE2LINEAR` | `mfc_dev.c:1450-1469` | FB 关闭时做 tile→linear 转换 |
| `0x00800101` | `IOCTL_MFC_SET_CONFIG` | `mfc_dev.c:1514-1527` | 预置/运行时配置 |
| `0x00800102` | `IOCTL_MFC_GET_CONFIG` | `mfc_dev.c:1529-1536` | 基本空实现 |
| `0x00800201` | `IOCTL_MFC_SET_BUF_CACHE` | `mfc_dev.c:1538-1541` | 设置缓存属性 |

`mfc_ioctl` 入口（`1147-1188`）：先读 `file->private_data`（非空校验 1165），`mutex_lock(&dev->lock)` → `copy_from_user(&in_param, arg, sizeof(struct mfc_common_args))` → `mutex_unlock` → `switch(cmd)`；每个 case 内部再 `mutex_lock`，退出时 `mutex_unlock`（除 DEC_INIT/ENC_INIT 失败分支）。`out_ioctl:`（1550-1561）无条件 `copy_to_user(arg, &in_param, sizeof(...))`。
另注：`copy_from_user`/`copy_to_user` 返回未拷贝字节数（`unsigned long`），代码存到 `int ret` 后判断 `if (ret < 0)`（`1177`、`1554`）**永远不成立**，非法用户指针会被静默忽略。

### 4.2 `mfc_open`（`mfc_dev.c:933-1080`）

```c
static int mfc_open(struct inode *inode, struct file *file)
{
    file->private_data = NULL;
    mutex_lock(&mfcdev->lock);                       // 942
    ret = mfc_init_pm(mfcdev);                       // 944 每次 open 都重新 clk_get + clk_set_rate(300MHz)
    if (ret < 0)
        printk(KERN_ERR "failed to init. MFC PM interface\n");   // 946
    mfc_ctx = mfc_create_inst();                     // 949 kzalloc 实例
    if (!mfc_ctx) {
        mfc_err("failed to create instance context\n");
        ret = -ENOMEM;                               // 952 没有 return/goto，继续解引用 NULL！
    }
    /* there was hardware init code 2012-07-24 */    // 955 硬件初始化已挪到 IOCTL_MFC_HW_INIT
    mfc_ctx->id = get_free_inst_id(mfcdev);          // 957
    if (mfc_ctx->id < 0) {
        mfc_err("There are no openings for the instance\n");
        ret = -EINVAL;                               // 960 同样没有 return，随后写 inst_ctx[-1]！
    }
    ...
    atomic_inc(&mfcdev->inst_cnt);
    mfcdev->inst_ctx[mfc_ctx->id] = mfc_ctx;         // 967  id<0 时越界写
    file->private_data = mfc_ctx;
    mutex_unlock(&mfcdev->lock);                     // 1064
    return 0;                                        // 1068
err_start_hw: ...                                    // 1070 不可达 dead code
}
```
要点：
- **open 本身不写任何 MFC 寄存器**；唯一硬件相关动作是 `mfc_init_pm()` 对 CMU 的 `clk_get("mfc")` + `clk_set_rate(300MHz)`（写 `GCLKSEL2`），以及 `kzalloc`。因此“纯 open 不产生 MFC 指令”这一点在源码上成立。
- 每次 `open` 调 `mfc_init_pm()` 会重复 `clk_get`（不配对 `clk_put`，直到 `mfc_final_pm`），并且会覆盖写 `GCLKSEL2[3:0]`（若此时相机正持有 MFC/或 SRP 在用同一复用位，会改时钟复用；虽写入同一值 9，但无锁保护）。
- `mfc_create_inst()` 失败、实例槽满两条错误路径都是“设了 ret 却继续执行”，在内存紧张的相机上（空闲约 5–10 MB）OOM 即 NULL 解引用/越界写，可能直接 oops 或破坏 `mfcdev->inst_cnt`/`lock` 邻近字段。
- `get_free_inst_id()` `mfc_dev.c:915-926` 依赖 `MFC_MAX_INSTANCE_NUM = CONFIG_VIDEO_MFC_MAX_INSTANCE = 2`（defconfig:1380）。两个槽都占用时返回 -1 → 上述越界写 `mfcdev->inst_ctx[-1] = mfc_ctx`（结构体布局 `mfc_dev.h:97-101`：`atomic_t inst_cnt` 后紧跟 `inst_ctx[2]`）。

### 4.3 `IOCTL_MFC_HW_INIT`（`mfc_dev.c:1215-1261`）与 `mfc_start`（`mfc_ctrl.c:116-153`）

```c
case IOCTL_MFC_HW_INIT:
    mutex_lock(&dev->lock);                          // 1216
    printk("id = %d\n", mfc_ctx->id);                // 1218（无条件打印）
    if (mfc_ctx->id == 0) {
        printk("IOCTL_MFC_HW_INIT\n");               // 1221（无条件打印）
        mfc_power_on();                              // 1222 -> mfc_clock_on() -> clk_enable("mfc") 开 GCLKCON1[8]
        ret = mfc_init_mem_mgr(mfcdev, &(in_param.args)); // 1223 用用户态 args.cma_base.base0/base1
        if (ret < 0) { mfc_err(...); ret = -EIO; /* goto 被注释掉 */ } // 1224-1228 失败仍继续
        mfc_init_buf(&(in_param.args));              // 1230 建立端口 0/1 空闲链表
        mfcdev->fw.state = mfc_load_firmware(mfcdev->fw.info->data,
                                             mfcdev->fw.info->size);   // 1236-1237 memcpy 379,056 B
        ...
        retcode = mfc_start(mfcdev);                 // 1252
        if (retcode != MFC_OK) { mfc_err(...); ret = -ENODEV; /* goto 被注释掉 */ }
    }
    mutex_unlock(&dev->lock);                        // 1260
    break;
```

`mfc_start()`（`mfc_ctrl.c:116-153`）实际动作：
1. `mfc_reset()`（`mfc_ctrl.c:37-72`）：
   ```c
   write_reg(0x3F6, MFC_SW_RESET);   // offset 0x0000
   write_reg(0x3E2, MFC_SW_RESET);
   mdelay(10);
   timeo += msecs_to_jiffies(MC_STATUS_TIMEOUT);  // 1000ms
   do {
       mc_status = (read_reg(MFC_MC_STATUS) & 0x3);  // 0x0510
       if (mc_status == 0) break;
       schedule_timeout_uninterruptible(1);
   } while (time_before(jiffies, timeo));
   if (mc_status != 0) return false;               // -> mfc_start 返回 MFC_FAIL(-1000)
   write_reg(0x0, MFC_SW_RESET); write_reg(0x3FE, MFC_SW_RESET);
   ```
2. `write_reg(0x1, DRIME4_FB_DUAL_BANK)`（offset 0xb14）；
3. `mfc_init_memctrl()`（`mfc_ctrl.c:74-89`）：把 `mfc_mem_base(0)` 写 `MFC_MC_DRAMBASE_ADR_A`、`mfc_mem_base(1)` 写 `MFC_MC_DRAMBASE_ADR_B`；
4. `write_reg(0x1 << 25, DRIME4_FB_CODEC_TOP_CTRL)`（offset 0xf000，注释“Set base address: 0xc8000000 ~ 128MB”）；
5. `mfc_clear_cmds()`（写 `0xFFFFFFFF` 到 `MFC_SI_CH1_INST_ID`/`CH2`，写 NOP 到 `MFC_RISC2HOST_CMD`/`MFC_HOST2RISC_CMD`）；
6. `mfc_cmd_fw_start()`（`mfc_cmd.c:384-396`）：`write_reg(0x3FF, MFC_SW_RESET)` 释放 RISC 复位 → `mfc_wait_sys(dev, FW_STATUS_RET, 5000ms)`；失败则 `mfc_start` 调 `mfc_clock_off()`（`mfc_ctrl.c:144`，把刚开的门控又关掉）并返回 `MFC_FW_LOAD_FAIL`；
7. `mfc_cmd_sys_init()`（`mfc_cmd.c:398-425`）：`write_h2r_cmd(SYS_INIT, arg0=MFC_FW_SYSTEM_SIZE)` → `mfc_wait_sys(dev, SYS_INIT_RET, 5000ms)` → 读 `MFC_FW_VERSION` 与 `r2h_args.arg[0]`。

`HW_INIT` 的参数来自用户态 `struct mfc_common_args` 的 `args.cma_base`（`mfc_interface.h:424-430,466`）：
```c
struct mfc_buf_cma_base {
    unsigned int base0;
    unsigned int base1;
    struct mfc_dec_desc_input_buf desc_input_buf;  // start_addr, size, align
};
```
`mfc_init_mem_mgr()` `mfc_mem.c:509-560`（`CONFIG_DRIME4_MEM_CMA` 且 `mem_ports==2` 分支）：
```c
size = MFC_MEMSIZE_PORT_A;            // 32768 KB = 32MB (mfc.h:41-45)
// cma_alloc(...) 被注释掉
base = cma_base->base0;               // 533 直接信任用户态！
...
dev->mem_infos[0].base = ALIGN(base, ALIGN_128KB);
dev->mem_infos[0].size = size - align_margin;
dev->mem_infos[0].addr = phys_to_virt(dev->mem_infos[0].base);  // 544 (本平台 __va 等同 p)
...
base = cma_base->base1;               // 548
dev->mem_infos[1].base = ALIGN(base, ALIGN_128KB);
dev->mem_infos[1].size = size - align_margin;
dev->mem_infos[1].addr = phys_to_virt(dev->mem_infos[1].base);
```
**注意**：`mfc_init_mem_mgr` 对 `base0/base1`、`desc_input_buf.size` 没有任何合法性/重叠/范围校验，也不向 CMA/SMA 申请或保留这段物理内存；是用户态库与驱动之间的硬编码约定。`mfc_init_buf()`（`mfc_buf.c:266-295`）随后按 `export_base = base0 + MFC_FW_SYSTEM_SIZE(0x200000) + desc_input_buf.size`、`export_size = 32MB - 0x200000 - desc.size` 建立空闲链表（`mfc_mem.c:85-126`）。

`mfc_load_firmware()`（`mfc_ctrl.c:100-114`）：
```c
fw = mfc_mem_addr(0);                 // mem_infos[0].addr（phys_to_virt(base0)）
memcpy((void *)fw, data, size);       // 379,056 字节
mfc_mem_cache_clean((void *)fw, size);
return 1;
```
如果用户态传入 `base0=0` 或任意地址，内核会直接 `memcpy` 到 `phys_to_virt(base0)` → 写坏内核/其他模块预留的物理内存或数据异常（**若绕过官方库自行构造 ioctl 参数，这是立即致命点**）。

### 4.4 `mfc_release`（`mfc_dev.c:1083-1144`）与 `mfc_fb_reset`（`mfc_dev.c:833-884`）

```c
static int mfc_release(struct inode *inode, struct file *file)
{
    mfc_ctx = file->private_data;
    if (!mfc_ctx) return -EINVAL;
    dev = mfc_ctx->dev;
    mutex_lock(&dev->lock);                          // 1095
    ...
    dev->inst_ctx[mfc_ctx->id] = NULL;               // 1113
    atomic_dec(&dev->inst_cnt);                      // 1114
    mfc_destroy_inst(mfc_ctx);                       // 1116（state>CREATE 才发 CLOSE_CH，否则只释放内存）
    if (atomic_read(&dev->inst_cnt) == 0) {          // 1121
        ret = mfc_fb_reset();                        // 1122 无条件！不检查是否做过 HW_INIT
        if (ret < 0) mfc_err("fb reset failed\n");   // 1124 空宏
        ret = mfc_power_off();                       // 1125 -> mfc_clock_off()
        ...
    }
    ret = 0;
err_pwr_disable:
    mutex_unlock(&dev->lock);                        // 1141
    return ret;
}
```

`mfc_fb_reset()`（`mfc_dev.c:833-884`）：
```c
static int mfc_fb_reset(void)
{
    unsigned long timeout = jiffies;
    timeout += msecs_to_jiffies(FB_RESET_TIMEOUT);       // 5000ms
    reg = read_reg(DRIME4_FB_CODEC_TOP_CTRL);            // 0x5009f000
    reg |= DRIME4_FB_CTRL_SOFT_RESET_STEP1;              // (1<<31)
    write_reg(reg, DRIME4_FB_CODEC_TOP_CTRL);
    reg = read_reg(DRIME4_FB_CODEC_TOP_CTRL);
    reg &= DRIME4_FB_CTRL_SOFT_RESET_STEP2;              // (0<<31) -> 写 0
    write_reg(reg, DRIME4_FB_CODEC_TOP_CTRL);
    while (1) {                                          // 854 无 schedule/无 cpu_relax 忙等
        ref1_luma_state   = read_reg(DRIME4_FB_REF1_LUMA_STATE)   & DRIME4_FB_FSM_MASK;   // 0x5009f07c
        ... 共 6 个状态寄存器 0xf07c/0xf080/0xf084/0xf088/0xf08c/0xf090 ...
        if ((ref1_luma_state == 0) & (ref1_chroma_state == 0) & ... & (recon_chroma_state == 0))
            break;
        if (time_after(jiffies, timeout)) {
            mfc_err("FB reset timeout!!\n");             // 空宏
            printk("FB reset timeout!!\n");              // 875 无条件打印
            return MFC_FB_RESET_FAIL;
        }
    }
    reg = read_reg(DRIME4_FB_CODEC_TOP_CTRL);
    reg = reg & 0xBFFFFFFF;
    write_reg(reg, DRIME4_FB_CODEC_TOP_CTRL);
    return 0;
}
```
要点（均直接可见）：
- `release` 不看 `mfc_ctx->state` 是否曾经到过 `INST_STATE_OPEN/INIT`；**只要这是最后一个 fd（`inst_cnt`→0），就会执行 `mfc_fb_reset()`**。裸 `open()` 后直接 `close()`/进程退出也走这里。
- 裸 open 从未调用 `mfc_power_on()`（只在 `HW_INIT` id==0 调用），所以 `mfc_clock_on()` 没被执行过；`release` 的顺序是先 `mfc_fb_reset()` 后 `mfc_power_off()`，即 **在时钟门控关闭状态下去 `readl/writel` 0x5009f000 一带的 CODEC/FB 寄存器**。读关时钟的 IP 寄存器在 Samsung AXI/AHB 互联上可能导致总线事务永久不完成（CPU 卡在 `readl`，中断/调度都不再前进）——这是**源码推断**，但与“裸 open 后整机卡死、只能拔电池”的现场现象吻合。
- 即使该读能返回：FB 状态机不为 0 时 `while(1)` 会无调度地烧 5 秒 CPU（单核，相机 3.5 内核默认 `CONFIG_RCU_BOOST=y` 但此处未睡眠），然后打印 `FB reset timeout!!`；随后 `mfc_power_off()`→`clk_disable("mfc")` 时若该 clk `refcnt==0` 会触发 `WARN(1, "Attempting to disable clock mfc with refcnt 0")`（`clock.c:198`）。
- 如果裸 open 时相机自己的进程已经打开了 `/dev/s5p-mfc`（`inst_cnt≥1`），那么裸 open 得到 `id=1`、close 后 `inst_cnt` 不为 0 → 不会走 `mfc_fb_reset/mfc_power_off`；但这时裸 open 会做 `mfc_init_pm()` 的 `clk_set_rate(300MHz)`，对正在工作的 MFC/SRP 时钟复用位有一次无锁写入。

### 4.5 `IOCTL_MFC_ENC_INIT` / `DEC_INIT` 的互斥锁泄漏（确定性死锁）

`mfc_dev.c:1286-1305`（DEC_INIT 在 `1265-1284` 结构完全相同）：
```c
case IOCTL_MFC_ENC_INIT:
    mutex_lock(&dev->lock);                                  // 1287
    if (mfc_chk_inst_state(mfc_ctx, INST_STATE_CREATE) < 0) { // 1289
        mfc_err("IOCTL_MFC_ENC_INIT invalid state: 0x%08x\n", mfc_ctx->state);
        in_param.ret_code = MFC_STATE_INVALID;
        ret = -EINVAL;
        break;                                               // 1294 ← 直接跳出 switch，没有 mutex_unlock！
    }
    ...
    mutex_unlock(&dev->lock);                                // 1304（只有成功路径经过）
    break;
```
触发条件（任一）：
- 对同一个 fd 第二次调用 `ENC_INIT`（第一次成功后 state 变为 `INST_STATE_INIT=0x11`，见 `mfc_enc.c:1115,1215`）；
- 编码实例上再调 `DEC_INIT`，或解码实例上再调 `ENC_INIT`；
- 实例已进入 `EXE`/`EXE_DONE` 后再调任意 `*_INIT`；
- 任何让 `ctx->state != INST_STATE_CREATE(1)` 的调用路径。

后果（源码直接证明）：`dev->lock`（全局唯一，`mfcdev->lock`，probe 中 `mutex_init`）**永久保持锁定**，进入 `out_ioctl` 后返回 `-EINVAL` 给该用户态调用者。此后：
- 任意进程 `open("/dev/s5p-mfc")` 在 `mfc_open:942` 的 `mutex_lock(&mfcdev->lock)` 永久阻塞（`TASK_UNINTERRUPTIBLE`，`SIGKILL` 杀不掉，ps 里是 `D` 状态）；
- 任意 `ioctl`/`close`（`mfc_release:1095`）同样永久阻塞；
- 如果原厂相机 app（`di-camera-app`/MMF）之后进入录像或 Wi-Fi RVF 需要 open MFC，它也会永久阻塞 → 相机 UI 卡死，按键无响应；内核本身没有 panic，但 `CONFIG_DRIME4_WDT`/`CONFIG_WATCHDOG` 都未开（defconfig:335,1220），不会自动重启。
- 这也解释了“历史上某次不完整的 MFC 调用之后，即使只是再裸 `open()` 也会卡死”的现象——**卡在 open 的 `mutex_lock`，而不是 open 里访问了硬件**。

### 4.6 `IOCTL_MFC_ENC_INIT` 成功路径与编码/解码命令链（`mfc_enc.c:1041-1240`、`mfc_cmd.c`）

编码初始化 `mfc_init_encoding()`：
1. `mfc_set_encoder()`（`mfc_enc.c:888-931`）按 codec type 建 `mfc_enc_ctx`（H264_ENC=0x42）；
2. `alloc_ctx_buf` / `init_shm()`（`mfc_enc.c:1087-1099`，`mfc_shm.c:24-46` 从端口 0 空闲链表分配 1KB 共享内存）；
3. `mfc_cmd_inst_open()`（`mfc_cmd.c:467-511`）：`write_h2r_cmd(OPEN_CH, {codecid, crc<<31|pixelcache, ctxbufofs, ctxbufsize})` → `mfc_wait_sys(dev, OPEN_CH_RET, 5000ms)`；返回的 `r2h_args.arg[0]` 作为 `ctx->cmd_id`；
4. `mfc_set_inst_state(ctx, INST_STATE_OPEN)`（`1115`）；
5. `mfc_fb_init(ctx)`（`mfc_dev.c:670-831`）：按分辨率选 `codec_fb_pdata[]`，写 `DRIME4_FB_CODEC_TOP_CTRL`（0xf000）、FB 中断屏蔽（0xf004）、`img_width/height/partition/mbx_tile_info/portB_base/address_range_*`；不支持的分辨率打印 `[%s] fb do not support %d image`；≥1280 以外的 width 等；
6. H264 `pre_seq_start`（写 codec 参数寄存器，`mfc_enc.c:329-577`）→ `mfc_cmd_seq_start()`（`mfc_cmd.c:532-549`）：写 `MFC_SI_CH1_HOST_WR_ADR = ctx->shmofs`、`MFC_SI_CH1_INST_ID = (SEQ_HEADER<<16 & 0x70000)|cmd_id` → `mfc_wait_sys(dev, SEQ_DONE_RET, 1000ms)`；
7. `set_init_arg` → `mfc_set_inst_state(ctx, INST_STATE_INIT)`（`1215`）。

编码一帧 `IOCTL_MFC_ENC_EXE` → `mfc_exec_encoding`（`mfc_enc.c:1368-1385`）→ `mfc_encoding_frame()`（`1242-1366`）：
- 写 `SET_FRAME_TAG`、`MFC_ENC_SI_CH1_SB_ADR = mfc_mem_base_ofs(in_strm_st)>>11`、`MFC_ENC_SI_CH1_SB_SIZE`、`CUR_Y_ADR=(in_Y_addr - mem_base(1))>>11`、`CUR_C_ADR=...`；
- `mfc_cmd_frame_start()`（`mfc_cmd.c:574-632`）：写 `MFC_SI_CH1_INST_ID = (FRAME_START<<16)|cmd_id` → `mfc_wait_sys(dev, FRAME_DONE_RET, 1000ms)`；
- 读回 `MFC_ENC_SI_SLICE_TYPE`、`MFC_ENC_SI_STRM_SIZE`、`GET_FRAME_TAG_TOP/BOT`、`MFC_ENCODED_Y_ADDR/C_ADDR`。

**失败路径特性**：以上每一步失败都返回错误码，`mfc_init_encoding` 的 `err_handling`（`1221-1239`）在 `state>CREATE` 时发 `CLOSE_CH` 并把 state 重置回 CREATE；但如果 `mfc_cmd_inst_close` 自己也超时（硬件没响应），最多再等 5 秒。每次 `wait_event_timeout` 期间 `dev->lock` 一直被持有，其它进程在这几秒内会阻塞在 `mutex_lock`（可恢复，但表现为卡顿/ANR）。

### 4.7 日志宏与 dmesg 解释【已确认】

`mfc_log.h:48-60`：
```c
#ifdef CONFIG_VIDEO_MFC5X_DEBUG
#define mfc_dbg(...) ...
#define mfc_err(...) MFC_ERROR(...)
#define mfc_info(...) MFC_INFO(...)
...
#else
#define mfc_dbg(fmt, ...)
#define mfc_err(fmt, ...)
#define mfc_notice(fmt, ...)
#define mfc_info(fmt, ...)
#define mfc_warn(fmt, ...)
#endif
```
`drime4_defconfig:1382` `# CONFIG_VIDEO_MFC5X_DEBUG is not set` ⇒ 所有 `mfc_dbg/mfc_err/mfc_info/mfc_warn` **编译为空**；只有直接写的 `printk`/`dev_err` 保留。因此本驱动在相机上的“可见”输出只有：
- `mfc_open`：`printk(KERN_ERR "failed to init. MFC PM interface\n")`（仅 PM 获取失败时）；
- `IOCTL_MFC_FB_STATE`：`printk("MFC NLC : %d\n ")`；
- `IOCTL_MFC_HW_INIT`：`printk("id = %d\n")`、`printk("IOCTL_MFC_HW_INIT\n")`；
- `mfc_fb_reset` 超时：`printk("FB reset timeout!!\n")`；
- `mfc_irq` 异常：`printk("[MFC_ERR]Invalid interrupt!\n")`；
- `mfc_fb_init` 不支持分辨率：`printk(KERN_ERR "[%s] fb do not support %d image\n", ...)`；
- probe 失败路径：`printk(KERN_ERR "failed to allocate control memory\n")`、`"no memory resource specified"`、`"failed to ioremap memory region"`、`"failed to allocate irq (%d)"`、`"failed to init. MFC PM interface"`、`dev_err "could not load firmware (err=%d)"`、`printk(KERN_ERR "FIMV MFC platform device registration failed..\n")`；
- 以及 vmlinux 中确认存在的 `&mfcdev->lock`/`&mfcdev->wait_sys`/`&mfcdev->wait_codec[0/1]`/`mfc_pd`/`mfd_vo_130329.bin`/`MFC NLC : %d`/`id = %d`/`IOCTL_MFC_HW_INIT` 等字符串。

对照 `camdump/meta/dmesg.txt`：**0 条 mfc 相关字符串** ⇒
- probe 成功（成功路径本身没有可见 printk，`mfc_info("... registered successfully")` 是空宏），所以 dmesg 无声 ≠ 驱动没跑；
- 从开机到抓 dmesg 为止，**没有任何进程成功调用过 `IOCTL_MFC_FB_STATE` / `IOCTL_MFC_HW_INIT`**（否则必出现 `MFC NLC : 2`、`id = 0`、`IOCTL_MFC_HW_INIT`）；
- 如果那次“裸 open 卡死”发生在抓 dmesg 之后且是 `mfc_fb_reset` 的 FSM 轮询超时（5 秒后），应能看到 `FB reset timeout!!`；若卡死时 dmesg 里也没有新输出，则符合“总线读挂死”或“卡在 mutex_lock（`release`/`open` 阻塞在锁上）”两种不打印的情况（注：camdump 的 dmesg 抓取时间点与裸 open 实验的先后关系未知，**待核实**）。

### 4.8 用户态库调用序列核对（与源码 ABI 对齐）【已确认】

用 rizin 反汇编 `D:\nx300work\camroot\usr\lib\libsecmfcencapi.so.0.0.0` 的 `SsbSipMfcEncOpen`（0x0b90 起）：
```
0x0c1c  ldr r0, "/dev/s5p-mfc"; mov r1, #0(F_OK);  bl access
0x0c30  ldr r0, "/dev/s5p-mfc"; movw r1, #0x802;   bl open        ; O_RDWR|O_NONBLOCK
0x0c48  mov r1, #5;  movt r1, #0x80;               ; r1 = 0x00800005  IOCTL_MFC_HW_INIT
0x0c54  mov r3, #0xc8000000  (str 到 &arg+12: args.cma_base.base0)
0x0c60  mov r3, #0xcc000000  (str 到 &arg+16: args.cma_base.base1)
0x0c6c  bl ioctl(fd, 0x00800005, &arg)
0x0c78  mov r1, #6;  movt r1, #0x80;               ; r1 = 0x00800006  IOCTL_MFC_FB_STATE
        arg.fb_state=0(FB_ON), arg.nlc_state=2(NLC_OFF)
0x0c94  bl ioctl(fd, 0x00800006, &arg)
0x0cec  mov r1, #0x14; movt r1, #0x80;             ; r1 = 0x00800014 IOCTL_MFC_GET_MMAP_SIZE
0x0cfc  bl ioctl(fd, 0x00800014, &arg)
0x0d00  ldr r3, [arg+0] (in_param.ret_code); cmp r3, #1(MFC_OK); bne fail
0x0d24  bl mmap(NULL, ioctl返回值, PROT_READ|PROT_WRITE(3), MAP_SHARED(1), fd, 0)
```
与源码逐项吻合：`IOCTL_MFC_HW_INIT=0x00800005`、`IOCTL_MFC_FB_STATE=0x00800006`、`IOCTL_MFC_GET_MMAP_SIZE=0x00800014`；`struct mfc_common_args` 布局（`mfc_interface.h:471-478`）：`ret_code`@0、`fb_state`@4、`nlc_state`@8、`args`@12；`args.cma_base.base0=0xc8000000`、`base1=0xcc000000`、`desc_input_buf.start_addr=0`、`.size=0`。官方库本身每次 Open 都会先调 HW_INIT（打开时钟、装载固件、启动 RISC），之后才 malloc 和 GET_MMAP_SIZE/mmap。

由此可算出 GET_MMAP_SIZE/mmap 大小（`MFC_MEMSIZE_PORT_A/B = 32768 KB = 0x2000000`，`MFC_FW_SYSTEM_SIZE=0x200000`，`desc_input_buf.size=0`）：
- 端口 0：`export_base = 0xc8000000 + 0x200000 = 0xc8200000`，`export_size = 0x2000000 - 0x200000 = 0x1e00000`（30 MiB）；
- 端口 1：`base = 0xcc000000`，`size = 0x2000000`（32 MiB）；
- `GET_MMAP_SIZE` 返回 `0x1e00000 + 0x2000000 = 0x3e00000`（62 MiB）；`mfc_mmap`（`mfc_dev.c:1619-1845`，本配置 `SYSMMU_MFC_ON` 未定义走 `#else not SYSMMU_MFC_ON` 分支，`1762-1843`）分两次 `remap_pfn_range` 把物理 `0xc8200000..0xca000000` 与 `0xcc000000..0xce000000` 映射给用户。这两段位于 boot dmesg 中 CMA/SMA 区域 `0xc6800000..0xdf300000`（`camdump/meta/dmesg.txt:6-7` 400 MiB SMA + 8 MiB global CMA at 0xdf800000）之内，但**内核 MFC 驱动并没有向 CMA/SMA 申请这两段**，完全是硬编码约定（**待核实**原厂 SMA/`libsys-mmap-manager` 是否在用户态避让这两段；从 `mfc_mem.c:529-533` 被注释掉的 `cma_alloc`/`desc_input_buf` 代码看，厂商原意曾想让用户态告知已分配范围）。
- `mfc_mmap` 不检查实例状态（只要 `GET_MMAP_SIZE` 能过 state==CREATE 且 `dev->mem_ports` 非 0 即可）；但裸 open 未 HW_INIT 时 `dev->mem_ports` 仍为 0（`mfc_init_mem_mgr` 才赋值，`mfc_mem.c:396`），`GET_MMAP_SIZE` 返回 0 → 官方库的 `mmap(...,0,...)` 失败路径，不会暴露物理内存。

---

## 5. “裸 open / SsbSipMfcEncOpen 为什么会卡死”的源码级判断

先重申排除项：**不是固件缺失**。本仓库证明固件 `mfd_vo_130329.bin` 内建于内核（§2），`/lib/firmware` 为空是设计如此；驱动 probe 不因缺固件失败（内建直接命中）。

### 5.1 机制 A（确定性、源码直接证明）：异常 ioctl 造成 `dev->lock` 永久泄漏

- 源码位置：`mfc_dev.c:1265-1275`（DEC_INIT）、`:1287-1296`（ENC_INIT）。
- 触发：任何使实例状态不是 `INST_STATE_CREATE` 时调用 `*_INIT`（如重复 EncInit、EncInit 后再 DecInit、Exe 后再 Init 等）。
- 表现：该 ioctl 返回 `-EINVAL`，但 `mfcdev->lock` 永不释放；之后**所有**对 `/dev/s5p-mfc` 的 `open/ioctl/close` 在 `mutex_lock` 上无限期不可中断阻塞（`mfc_dev.c:942`、`1095`、`1171` 等）。若相机自身 MMF/录像/RVF 也去 open MFC，会一并卡死 → 整机“死机”假象；无看门狗自救。
- 与“裸 open”的关系：若此前相机运行期间或探测程序有过一次重复 INIT / 错序 INIT（哪怕返回了 -EINVAL），锁已泄漏；随后任何裸 `open()` 就会卡在 `mutex_lock`，看起来就是“open 卡死”。**这是目前对裸 open 卡死最直接、最可复现的源码解释。**

### 5.2 机制 B（强源码推断）：裸 open→close 时 `mfc_fb_reset()` 在时钟门控关闭下访问 CODEC/FB 寄存器

- `mfc_power_on()`（只做 `clk_enable("mfc")` 打开 `GCLKCON1[8]`）**只出现在 `IOCTL_MFC_HW_INIT` 的 `id==0` 分支**（`mfc_dev.c:1222`）；`mfc_open` 本身从不开时钟（唯一相关调用是 `mfc_init_pm` 的 `clk_set_rate`）。
- `mfc_release()` 在 `inst_cnt` 归零时**先**执行 `mfc_fb_reset()`（读 `0x5009f000/f000..f090` 寄存器），**后**才 `mfc_power_off()`（`mfc_dev.c:1121-1125`）；并且 `mfc_destroy_inst()` 对 `state==CREATE` 的裸实例只释放内存、不发任何 RISC 命令（`mfc_inst.c:63-98`）。
- 因此一个干净的“open → close/进程退出”必然在**时钟从未打开**的状态下读 CODEC/FB 寄存器。DRIME4 上关时钟 IP 的寄存器读是否会让 AXI 总线永久等待，源码本身无法证明（取决于总线/时钟控制器实现），但这是嵌入式 ARM SoC 的常见“死机”来源；若时钟恰好处于默认开启或已被相机其他 fd 打开，则会进入 5 秒忙等并打印 `FB reset timeout!!`，之后 `clk_disable` 报 refcnt 0 WARN。
- 另外一条可达的“时钟被关后再 fb_reset”路径：`IOCTL_MFC_HW_INIT` 中 `mfc_cmd_fw_start()` 超时 → `mfc_start` 内 `mfc_clock_off()`（`mfc_ctrl.c:144`）→ HW_INIT 返回 `-ENODEV`，实例仍挂着；用户态随后 `close()` → `mfc_release` 走 `mfc_fb_reset()`，此时时钟已关，同样落入 §5.2 风险。

### 5.3 机制 C：正常走 `SsbSipMfcEncOpen` 时可能卡/死的地方（按顺序）

1. **`open()` 卡住**：说明此前已有机制 A 的锁泄漏，或相机侧正在长时间 ioctl（最长 5 秒一次硬件超时）。`mfc_open` 本身不做 MFC 硬件访问。
2. **`ioctl 0x00800005 HW_INIT` 卡住**：
   - `mfc_power_on()` 打开 `cod` 时钟（clk framework 写 CMU 寄存器，一般不会卡）；
   - `mfc_load_firmware()` 把 379,056 B 写到 `phys_to_virt(0xc8000000)`；若 `base0` 不是合法 RAM（非官方参数），可能 data abort 或写坏他人内存（见 5.4）；
   - `mfc_reset()` 最多 1000 ms 轮询 `MFC_MC_STATUS`（若硬件无响应/总线挂死则无限）；失败返回 `MFC_FAIL`，HW_INIT 最终返回 `-ENODEV`；
   - `mfc_cmd_fw_start()` 等 `FW_STATUS_RET` 最多 5000 ms；失败则 `mfc_clock_off()`；
   - `mfc_cmd_sys_init()` 等 `SYS_INIT_RET` 最多 5000 ms；若 `mfc_irq` 收到无法识别的中断，只打印 `[MFC_ERR]Invalid interrupt!` 且不唤醒，等待方要熬满超时；
   - 上述每一步都持有 `dev->lock`，其它进程的 open/ioctl/close 在此期间阻塞（最长 11 秒以上）。
3. **`ioctl 0x00800006 FB_STATE`**：只赋值并打印 `MFC NLC : %d`，不会卡（但会输出可见日志）。
4. **`ioctl 0x00800014 GET_MMAP_SIZE` / `mmap`**：不卡；但若 HW_INIT 失败后 `dev->mem_ports`/静态 `mem_ports` 状态不完整，返回 0 或错误，`mmap` 失败。
5. **`SsbSipMfcEncInit`（0x00800002）**：若此前状态不是 CREATE 触发机制 A 永久死锁；否则正常进入 `OPEN_CH`（5s 超时）→ `mfc_fb_init` → `SEQ_HEADER`（1s 超时）等。
6. **`close()`/进程退出**：触发 `mfc_release` → `mfc_fb_reset`（见 5.2），这是**即使前面全部成功、正常关闭也必然走的路径**；FB 状态机若未回到 0 会忙等 5 秒；若时钟因 HW_INIT 失败已被 `mfc_clock_off()` 关掉，则落入关时钟读寄存器的风险。

### 5.4 其他会放大风险的源码缺陷（均已确认存在）

| # | 位置 | 问题 |
|---|---|---|
| C1 | `mfc_mem.c:533,548,540-559` | `HW_INIT` 的 `cma_base->base0/base1/desc_input_buf.size` 全部来自用户态且**零校验**；`base0=0` 会让 `phys_to_virt(0)` 指向内核镜像起始处并 `memcpy` 379KB 固件；`desc_input_buf.size` 过大时 `export_size = 32MB - 2MB - size` 无符号下溢成巨大值，`mmap` 可把任意物理连续内存映射给用户 |
| C2 | `mfc_dev.c:1152-1182`、`1551-1557` | `copy_from_user`/`copy_to_user` 返回值语义用错（`if (ret < 0)` 永不成立），坏指针/短拷贝被忽略 |
| C3 | `mfc_dev.c:949-967` | `mfc_create_inst()` 返回 NULL 后不 return，直接 `mfc_ctx->id = ...` → NULL 解引用；`get_free_inst_id()<0` 后不 return，`mfcdev->inst_ctx[-1] = mfc_ctx` 越界写（`MFC_MAX_INSTANCE_NUM=2`，相机已占 2 个实例或槽被脏占时触发） |
| C4 | `mfc_dev.c:944` + `mfc_pm.c:32-57` | 每次 open 重复 `mfc_init_pm()`：`clk_get` 引用泄漏、每次都 `clk_set_rate("mfc", 300MHz)` 写 `GCLKSEL2[3:0]`（与 `d4_srp` 共用该复用位/门控位，无互斥）；另外 `if (pm->clock == -2)` 判断写法错误，`clk_get` 真返回 `ERR_PTR` 时只置 `ret=-ENOENT` 仍继续 `clk_set_rate(ERR_PTR)` |
| C5 | `mfc_dev.c:1981-2011` + `1861-1872` | `request_firmware_nowait` 异步 + 立即 `misc_register`，`fw.info` 无同步保护；初始化完成回调前若 HW_INIT 会 NULL 解引用（开机窗口极小） |
| C6 | `mfc_dev.c:1218,1221,1210` + `mfc_cmd.c:126-217` | 多实例设计（MAX_INSTANCE=2）但 `mfc_irq`/`r2h_cmd`/`r2h_args`/`fb_intr_stat` 是文件级全局；`mfc_irq` 只取 `dev->inst_ctx[0]`；`HW_INIT` 只在 `id==0` 做硬件初始化，而 close 后槽 0 可被新 open 复用并在实例 1 活跃时再次 HW_INIT，破坏硬件状态 |
| C7 | `mfc_dev.c:1070-1079` | `mfc_open` 错误恢复标签 `err_start_hw` 不可达；probe 错误路径（`2045-2066`）与资源申请不匹配（如 `release_mem_region` 对应已注释的 `request_mem_region`） |
| C8 | `mfc_pm.c:24-150` vs `152-385` | 两段 `#if defined(CONFIG_CPU_DRIME4)`/`#elif defined(CONFIG_CPU_DRIME4)` 条件重复，带 `pm_runtime` 的第二段是死代码；阅读/移植时极易误判电源路径 |
| C9 | `mfc_dev.c:854-878` | `mfc_fb_reset` 5 秒 `while(1)` 忙等无 `schedule()`/`cpu_relax()`，单核期间系统响应明显变差；且超时返回值在 `release` 里被忽略（仅 `mfc_err` 空宏，实际只有 `printk` 留痕） |
| C10 | `drime4_defconfig:335,545,1220,1382` | 无看门狗（`CONFIG_DRIME4_WDT`/`CONFIG_WATCHDOG` 都未开）、无 `PM_RUNTIME`、无 MFC 调试日志；一旦前述任一 hang 发生，无内核自救、无日志线索（只有少量硬编码 `printk`） |

---

## 6. 与 NX300 1.45 的差异评估与可审计性

| 证据 | 结论 |
|---|---|
| 仓库源码版本：`version_nx300.h` 显示 `NX300_FW_X_F1208071`（2012-08-07 开发快照），`version_information.c` 同样是 2012 工程 | 这是 NX300 上市前后的开放源码包，**不是 2014 年 1.45 量产固件的精确源码标签** |
| NX300M 1.15 vmlinux（`D:\nx300work\mfcwork\nx300m_vmlinux.bin`）中本驱动专属字符串：`FIMV MFC platform device registration failed..`、`[%s] fb do not support %d image`、`FB reset timeout!!`、`failed to init. MFC PM interface`、`MFC NLC : %d`、`id = %d`、`IOCTL_MFC_HW_INIT`、`failed to allocate control memory`、`&mfcdev->lock`、`&mfcdev->wait_sys`、`&mfcdev->wait_codec[0]`、`&mfcdev->wait_codec[1]`、`no memory resource specified`、`failed to ioremap memory region`、`failed to allocate irq (%d)`、`mfd_vo_130329.bin`、`could not load firmware (err=%d)`、`[MFC_ERR]Invalid interrupt!`、`mfc_pd`、`invalid port num` 等，在 vmlinux rodata 0x5eb5b8-0x5eb9d4 区域**按与 `mfc_dev.c`/`mfc_cmd.c`/`mfc_mem.c` 相同的先后顺序连续排列**；而 `mfc_err/mfc_info/mfc_dbg` 专属字符串全部缺失，与 `CONFIG_VIDEO_MFC5X_DEBUG` 未开一致 | 说明 **NX300M 1.15 内核里的 MFC 驱动就是用这份/极接近这份 mfc5x 源码、以同样 config（debug off）编译的** |
| 用户态 `libsecmfcencapi.so` 的 ioctl 实参 `0x00800005/0x00800006/0x00800014` 与源码 `mfc_interface.h` 完全一致 | ABI 未变 |
| 内建固件 `mfd_vo_130329.bin` md5 与 NX300M 1.15 完全一致 | 固件未变 |
| NX300 1.45 的 mtd3 `kernel` 分区/vmlinux 不在本地 dump 内（`camdump` 只有 rootfs + meta），无法反汇编 1.45 的 `mfc_open/mfc_ioctl/mfc_release` 做逐指令核对 | **待核实**：1.45 是否对上述缺陷 A/B/C 做过修补未知；但老式厂商驱动通常长期沿用同源，且现象（裸 open 卡死）与当前源码缺陷吻合，故判断 1.45 沿用同源逻辑的可能性很高 |

---

## 7. 对“能否安全调 MFC / 需要什么前提”的结论

### 7.1 源码层面的事实前提

1. **固件不需要用户准备**：内建固件由 `HW_INIT` 中的 `mfc_load_firmware()` 自动从内核 rodata 复制到 `0xc8000000`（`mfc_dev.c:1236`、`mfc_ctrl.c:100-114`），用户态无法也不应提供固件。
2. **时钟/电源只能靠驱动打开**：`"mfc"` 时钟（`cod_clk`，`GCLKCON1[8]`）由 `mfc_power_on()` 在 `IOCTL_MFC_HW_INIT` 的 `id==0` 分支打开（`mfc_dev.c:1222`）；`mfc_open` 不打开时钟，也没有 sysfs/debugfs 等用户态接口；`pm_runtime` 路径是死代码。**不存在“用户态先让 MFC 上电/开时钟再 open”的合法前提**——只要没先做成功的 HW_INIT，任何后续 `close` 都会踩 §5.2 的“关时钟读 FB 寄存器”。
3. **正常拍摄模式下时钟是否常开**：取决于相机进程是否一直持有 `/dev/s5p-mfc` fd；只要 `inst_cnt` 归零，`mfc_release` 就 `clk_disable("mfc")` 清 `GCLKCON1[8]`（`mfc_dev.c:1121-1130`、`mfc_pm.c:133`）。因此空闲时大概率是关的（**待核实**：无法在不连相机的前提下确认相机 app 是否常持 fd）。
4. **没有“特定进程/权限”门槛**：设备节点 `rcwxrwxrwx` 777，任意进程都能 open；只有 2 个实例槽（`MFC_MAX_INSTANCE=2`），且所有实例共享全局 `dev->lock`、`wait_sys`、`r2h_cmd`、`inst_ctx[0]` 的 IRQ 语义。
5. **驱动无容错/无看门狗**：异常状态只能靠拔电池恢复；没有串口日志、`last_kmsg` 或 dmesg 线索时无法定位。

### 7.2 结论

- **裸 `open("/dev/s5p-mfc")` → `close`/退出：不可安全执行。** 它不是“打开再关掉就没事”的设备：`close` 会无条件执行 `mfc_fb_reset()`，在从未 HW_INIT（时钟未开）时触碰 FB 寄存器；更糟的是，如果之前任何调用让实例状态进入过非 CREATE 再调 `*_INIT`，会永久泄漏 `dev->lock`，之后连 `open` 都永不返回。两者都能造成“整机卡死、只能拔电池”。
- **不存在“绕过驱动、在用户态先把时钟/电源打开”的安全路径**：时钟只能由 `HW_INIT` 打开；直接写 `/dev/mem` 改 CMU 属于更危险的系统级操作，不在“安全复用”范围内。
- **相对完整、受控的调用（仅理论/验证意义上）必须同时满足**：
  1. 系统是独占使用者：相机自身（`di-camera-app`/录像/RVF/MMF）不能同时持有或使用 MFC；确认 `/dev/s5p-mfc` 当前没有其他 fd，且实例槽空闲（最多 2 个）；
  2. 只走官方库完整序列 `SsbSipMfcEncOpen → SsbSipMfcEncInit(H264) → GetInBuf/SetInBuf/… → Exe → GetOutBuf → Close`，**不要**自己拼 `ioctl` 参数（`base0/base1` 必须是 `0xc8000000/0xcc000000` 且不与其他模块冲突）；`SsbSipMfcEncOpen` 返回成功即表示 HW_INIT 的 `mfc_reset`、`FW_STATUS_RET`、`SYS_INIT_RET` 全部在超时内成功（`id = 0`/`IOCTL_MFC_HW_INIT` 会出现在 dmesg）；
  3. 绝不重复调用 `EncInit`/`DecInit`，不在初始化后混用另一编解码器（否则触发机制 A）；任何 ioctl 返回错误立即停止并（在可观测条件下）检查 dmesg 是否出现 `FB reset timeout!!` / `[MFC_ERR]Invalid interrupt!`；
  4. 必须保证可恢复：满电、能看 `ttyAMA0` 串口或能取 `/proc/last_kmsg`，并接受“任何一步无响应只能拔电池”的代价（`rw_volume`/`adj_volume` 有数据损坏风险）；
  5. 仍无法规避：`mfc_release` 末尾的 `mfc_fb_reset` 5 秒忙等/超时、HW_INIT 失败后时钟被关导致的下一轮 close 风险、多实例/与 SRP 共享时钟复用位、OOM 时 open 的 NULL 解引用、无看门狗、以及 1.45 是否修补过这些缺陷不可审计。
- **工程建议**：与上一份离线报告结论一致并进一步强化——MFC 路径的驱动缺陷是确定性的（至少机制 A 是铁证），**不建议作为产品路线或常规能力调用；若仅做一次性探针验证，必须满足 7.2 第 1–4 条并在可串口观测的受控条件下进行，且优先继续使用现有 JPEG/`mjpeg_proxy` 软件路径**。

---

## 8. 附：核对命令与产物

```bash
# 克隆（仅 master，浅克隆）
git -c http.proxy=http://127.0.0.1:7890 clone --depth 1 \
  https://github.com/atsidaev/samsung-nx-kernel.git /d/nx300work/third_party/samsung-nx-kernel
git -C /d/nx300work/third_party/samsung-nx-kernel log -1 --oneline
# 7802746 Kernel sources from NX300 opensouce package (nx300.tar.gz)

# 固件 ihex → bin 并核对 md5（Python，结果 379056 / fd2f655e57fd855c3c7879cf038cd957）
python - <<'PY'
import hashlib
def ihex2bin(p):
    out=bytearray(); base=0
    for line in open(p):
        line=line.strip()
        if not line.startswith(':'): continue
        b=bytes.fromhex(line[1:]); cnt=b[0]; addr=(b[1]<<8)|b[2]; typ=b[3]; data=b[4:4+cnt]
        if typ==0:
            if len(out)<base+addr+cnt: out.extend(b'\0'*(base+addr+cnt-len(out)))
            out[base+addr:base+addr+cnt]=data
        elif typ==4: base=((data[0]<<8)|data[1])<<16
        elif typ==2: base=((data[0]<<8)|data[1])<<4
    return bytes(out)
d=ihex2bin(r'D:\nx300work\third_party\samsung-nx-kernel\firmware\mfd_vo_130329.bin.ihex')
print(len(d), hashlib.md5(d).hexdigest())
PY

# 对照 NX300M vmlinux 字符串
python - <<'PY'
k=open(r'D:\nx300work\mfcwork\nx300m_vmlinux.bin','rb').read()
for s in [b'IOCTL_MFC_HW_INIT', b'&mfcdev->wait_sys', b'mfd_vo_130329.bin', b'mfc_pd']:
    print(s, hex(k.find(s)))
PY

# 反汇编 libsecmfcencapi 验证 ioctl 常量（0x00800005/6/14）
"/c/Program Files/Rizin/bin/rizin.exe" -q -e bin.cache=true \
  -c 'aaa; s sym.SsbSipMfcEncOpen; pdf' \
  D:/nx300work/camroot/usr/lib/libsecmfcencapi.so.0.0.0
```

产物：
- 源码仓库：`D:\nx300work\third_party\samsung-nx-kernel`（667 MB，commit `780274609c6c874d08ea9007a53cfbb3231cefa5`）
- 本报告：`D:\nx300work\out\nx-kernel-source-analysis.md`
- 关键源码文件（均在仓库内）：
  - `drivers/media/video/drime4/mfc5x/mfc_dev.c` / `mfc_dev.h`
  - `drivers/media/video/drime4/mfc5x/mfc_interface.h` / `mfc_user.h`
  - `drivers/media/video/drime4/mfc5x/mfc_ctrl.c` / `mfc_cmd.c` / `mfc_cmd.h`
  - `drivers/media/video/drime4/mfc5x/mfc_pm.c` / `mfc_mem.c` / `mfc_buf.c` / `mfc_inst.c`
  - `drivers/media/video/drime4/mfc5x/mfc_enc.c` / `mfc_dec.c` / `SsbSipMfcApi.h`
  - `drivers/media/video/drime4/mfc5x/mfc_log.h`
  - `drivers/media/video/drime4/Kconfig`、`Makefile`
  - `drivers/base/firmware_class.c`
  - `firmware/Makefile`、`firmware/mfd_vo_130329.bin.ihex`
  - `arch/arm/mach-drime4/dev-mfc.c`、`board-d4-nx300.c`、`clock.c`、`include/mach/map.h`、`include/mach/regs-mfc.h`、`include/mach/regs-codec_fb.h`、`include/mach/version_nx300.h`
  - `arch/arm/configs/drime4_defconfig`、`build.sh`
