# nuNX 项目调研报告（David Koňařík / Samsung NX300 / DRIMe4）

- 调研日期：2026-12-18（网络访问经 `http://127.0.0.1:7890`）
- 调研方式：只读访问网页 / API / 浅克隆源码到 D 盘；**未连接相机、未刷写任何东西、未在 C 盘安装任何东西**
- 背景对齐：本报告与 `D:\nx300work\out\mfc-offline-analysis.md` 配合阅读（该文已确认 NX300/NX300M 的 `/dev/s5p-mfc` 属于 DRIMe4 MFC5X/FIMV 驱动，固件 `mfd_vo_130329.bin` 为内核内建固件；本报告在 nuNX 内核源码里找到了对应源码级证据）。

---

## 0. 一句话结论

1. **nuNX 确实存在且是活跃的**：主页 <https://dvdkon.ggu.cz/projects/nunx/>（页面标注 **November 2026**），源码分散在 Codeberg（`samsung-nx-bootloader`、`samsung-nx-linux`）与 GitLab（`pahil`）。
2. **截至 2026-12-18，没有任何预编译镜像 / release / 安装包**：两个 Codeberg 仓库均无 release、无 package、无 wiki、无 issue；仓库里唯一的二进制 `xImage` 是 Samsung 原厂 2012 年的旧 uImage（Linux-2.6.39+），不是 nuNX 构建产物。要上机必须自备交叉工具链自行编译。
3. **核心能力（改版 bootloader：调试 shell + SD 卡启动 + microUSB 软件 UART）全部依赖把改版 `D4_PNLBL.bin` 写入 NAND 的 PNLBL 分区（block 1）**。原厂 PNLBL 源码里没有任何 SD/FAT 访问（`InitFs()`/`f_mount` 只存在于 dnloader 路径），因此**不写引导分区就没有“从 SD 启动内核”或“串口 shell”**。仓库没有给出首次安装步骤/工具，这是项目当前最大的空白。
4. **对两件事的评估**：
   - (a) 调试/拿完整内核日志定位 `/dev/s5p-mfc` open 卡死：**技术路径成立且很对路**（改版 PNLBL + SD 上的定制 uImage + `console=ttySW0,57600 swuart` 串口 + 可自由加 printk、且作者已移除会把非致命错误变致命的 Samsung 私有 fault handler、已把 Android logger 的 main 缓冲区从 256K 扩到 768K），但**前置条件是写 NAND 引导分区（有变砖风险）**；不改引导分区则拿不到 nuNX 的 shell/UART。
   - (b) 定制内核从 SD 启动以安全启用硬件 MFC H.264、不动系统分区：**部分成立**——内核文件可以放 SD，但**根文件系统仍是 NAND 上的原厂 UBIFS（`root=ubi0!rootdir ... ubi.mtd=4`）**，且必须先把改版 PNLBL 写入 NAND；不是“整系统从 SD 跑”。目前 nuNX 没有任何 MFC 相关改动/补丁，PAHIL 也只是用户态 hook 库，不解决内核驱动 open 卡死。**不建议作为产品化路线；只适合在可牺牲的机器上做诊断性实验。**

---

## 1. 项目入口、仓库与作者

| 项目 | URL | 关键信息 |
|---|---|---|
| nuNX 项目主页 | <https://dvdkon.ggu.cz/projects/nunx/> | 日期 November 2026，英文状态说明；页脚 "Cross-compilation toolchain, firmware hooks, modding tools TODO"；正文 CC-BY 4.0，联系邮箱 `dvdkon@konarici.cz` |
| 作者主页 | <https://dvdkon.ggu.cz/> | 有 NX300/NX30 拆修文章；链接到其 GitHub/GitLab/Codeberg 账号 `dvdkon` |
| Bootloader 仓库（Codeberg） | <https://codeberg.org/dvdkon/samsung-nx-bootloader> | 描述 "A modified version of Samsung's bootloader for DRIMe4 cameras"；唯一分支 `master`，最新提交 `9c67f21` (2026-08-20 22:18 +0200)，共 71 个提交；创建于 2025-12-13；tag 仅有 Samsung 原始 `nx300-oss-release`、`nx30-oss-release` 等；无 README 内容（仅 "Initialize"）、无 release、无 wiki、无 issue；`doc/SHELL.md` 是唯一文档 |
| 内核仓库（Codeberg） | <https://codeberg.org/dvdkon/samsung-nx-linux> | 描述 "Linux kernel sources for Samsung NX DRIMeIV and DRIMeV-based cameras, based on Samsung's releases."；默认分支 `nx300m`，tip `e8bb9cbd` (2026-08-20)；其它分支：`nx300`(2025-01-10)、`nx300-with-aufs`(2025-01-11)、`nx2000`、`nx30`、`nx1`、`nx500`、`galaxy-nx`(均 2025-01-12)；无 release；`README` 是 Linux 3.5 通用 README；`build.sh` 是 Samsung 原厂构建脚本；仓库体积约 750 MB |
| PAHIL（GitLab） | <https://gitlab.com/dvdkon/pahil> | "Patching & hooking library"，MPL 2.0，C++23 + Meson；最近活动 2026-08-21，最后一笔 "Add more hook helpers"；关键历史：2025-06-10 "Add ARM support"、2025-11-11 "Change injection to work on Samsung NX300" / "Fix compilation on NX300" |
| 空仓库（Codeberg） | <https://codeberg.org/dvdkon/nunx> | 0 文件，描述 "NuNX (TODO)"，2025-11-30 后无内容（占位） |

- GitHub 上**没有** nuNX 项目；搜索 GitHub 关键词搜不到，与已知信息一致。
- 用 Codeberg API 遍历 `dvdkon` 全部 11 个仓库，与 NX 相关的只有上述 3 个（bootloader、kernel、空 nunx）；**不存在独立的 tools / firmware-hooks / toolchain 仓库**（与项目主页 "TODO" 一致）。
- 仓库无 LICENCE 文件（bootloader 目录内保留 Samsung 版权头；内核为 GPLv2；PAHIL 为 MPL 2.0）。

### 1.1 项目主页原文（2026-11 状态，逐字）

> NuNX is a work-in-progress software modification or alternate firmware for Samsung NX cameras using the DRIMe4 SoC, so the Samsung NX300, NX2000, NX30, and their variants.
>
> Current status:
>  For the NX300, I have a modified bootloader that supports a debugging shell, booting from SD card, UART I/O over the microUSB port, and more. I've built the Linux kernel from source and fixed a few bugs in it on the way. The basic hooking through PAHIL just about works, and I'm now getting into actually modifying the firmware proper.
>
> Source code: Linux kernel / Bootloader / patching & hooking library – PAHIL
> Cross-compilation toolchain, firmware hooks, modding tools TODO

### 1.2 时间线（从提交历史还原）

- **2025-01-10 ~ 01-12**：建立 `samsung-nx-linux`，第一个提交即 "Add support for DRIMeIV cameras"，注明是 Samsung OSS portal 上 NX300（2014-07-08）/ NX2000 / NX30 原厂源码原样导入；试过合并 aufs3.5（`nx300-with-aufs`）后停用。
- **2025-06 ~ 11**：PAHIL 加 ARM 支持，并专门改到能在 Samsung NX300 用户态进程里注入/hook。
- **2025-12-04 ~ 12-20**：把 Samsung bootloader（IPL/PNLBL/dnloader）从 RVDS 移植到 `arm-none-eabi-gcc` 可编，加 bit-bang SWUART、dnloader 串口 shell、fatfs source/load、fwupd 命令、autorun（`dnloader.aut`）。
- **2026-07-20 ~ 08-20**：功能密集期——PNLBL 加 `pnlbl.aut`（快门全按/录制键触发）、从 SD FAT 文件启动内核、覆盖内核 cmdline、`flash write`、`gpio`/`mem`/`keys`/`dbgio` 命令、shell 控制流；内核侧加 early-boot bit-bang UART console 与 `ttySW` 串口驱动、`swuart` 开关参数、移除 Samsung fault handler、扩大日志缓冲、修 JPEG 时钟表、hibernation/pinmux 清理等。
- **2026-08-20**：bootloader 与内核 `nx300m` 分支最后一笔提交。
- **2026-11**：主页更新上述状态——"PAHIL 的 hook 基本能用，正在进入真正改固件本体"；tools/toolchain 仍 TODO。

---

## 2. 支持机型 / 固件版本

- **目标机型**：DRIMe4 SoC 全家——NX300、NX2000、NX30 及变体（NX300M 也在代码里，但当前主线只有 NX300/NX300M 的 `prj=nx300`/`nx300m` 能编过并被测试过）。
- **实际验证/可用范围**：只有 **NX300**。内核 `nx300m` 分支的 defconfig 清理提交（2026-08-03 `386d821e`）写明："Leave only one tested config for NX300. Configs for other models are TODO."，树里只剩 `arch/arm/configs/drime4_nx300_defconfig`（`build.sh` 里提到的 `drime4_nx300m_defconfig` 已不在树内）。
- **Bootloader 配置**：`Makefile.config` 里 `prj ?= nx300`；`Makefile.common` 支持 `nx300?/nx300m/nx2000/galaxy-nx/nx30`。代码仍含 NX300/NX300M 的板版本检测（`version_information.c`）和 `GPIO_FLIP` 区分 NX300/NX300M（`dnloader.c`）。
- **固件版本要求**：项目**没有**文档说明必须搭配哪个原厂固件版本；改版 PNLBL 位于 NAND 引导分区，与 rootfs 版本解耦；内核源码基于 Samsung NX300/NX300M OSS 发布包（2014 年）。有实际验证价值的信息是：NX300 NAND 分区布局——IPL 128K、PNLBL 128K（=1 个 128KB 块，从 block 1 开始，加载到 `0x70200000`）、reserved0 128K、kernel 10M（加载到 `0xC0007FC0`）、rootfs `ubi.mtd=4`；NX300 上 **PNLBL 实际可用大小约 64 KiB**（`Makefile.pnlbl` 注释：超过或接近 64KiB 会出垃圾，因此编译时开 `CONFIG_TERSE_MESSAGES` 压缩调试输出）。

---

## 3. 组件构成与细节

### 3.1 Bootloader（`samsung-nx-bootloader`，master `9c67f213`）

**构成**：一份源码通过 `CONFIG_IPL` / `CONFIG_PNLBL` / `CONFIG_DNLOADER` 编译出三个目标：

| 目标 | 链接地址 | 作用 |
|---|---|---|
| `D4_IPL.bin` | `0x00000000`（`D4_IPL.ld`） | 一级引导：初始化 DDR/时钟，从 NAND 读 PNLBL 到 `0x70200000` 并跳转（`usr/ipl.c do_ipl()`） |
| `D4_PNLBL.bin` | `0x70200000`（`D4_PNLBL.ld`） | 二级引导：关闭 GPU、初始化 GPIO/按键、做电量检查、冷启/热启/snapshot 启动判定、准备 ATAG 并跳 `0xC0008000`（`usr/pnlbl.c`、`usr/params.c`） |
| `dnloader.bin` | `0x70200000`（`dnloader.ld`） | 工厂下载/刷机 loader（原厂用于从 SD 的 `rom.txt`+镜像写 NAND）；nuNX 里加了默认走 SWUART 的交互 shell |

**相对 Samsung 原厂（tag `nx300-oss-release`）新增/改动**（`git diff nx300-oss-release master`，163 文件，+31143/−24779）：

- 构建：RVDS→GCC（`-mcpu=cortex-a9 -Os -flto -mno-unaligned-access`，`CROSS_COMPILE ?= arm-none-eabi-`），统一 `Makefile.common`；`make` 生成全部三个 bin。
- **命令解释器 / 调试 shell**（`usr/bootloader_shell*.c`，说明见 `doc/SHELL.md`）：
  - 语言 TCL 风格：空白分隔、`{...}` 包裹、`;`/换行分句；每条命令返回整数，负数失败。
  - 顶层命令：`boot [0|1|2|3] [-k kernel_file] [-c cmdline_extra]`、`dbgio (in|out) (uart0|swuart|get)`、`dbgio swuart_baud [rx_baud] [tx_baud]`、`fatfs ls|exists|source|load`、`flash info|dump|write`、`fwupd run_vimage|do_update`、`gpio <bank> <pin> [value]`、`if`、`not`、`return`、`keys [sh1|sh2|rec|all]`、`mem dump <start> <count>`、`show ...`、`echo`、`testddr`、`help`。
  - **autorun**：`dnloader` 启动时**无条件**执行 SD FAT 根目录的 `dnloader.aut`，跑完进入交互 shell；`PNLBL` 仅在**快门全按（sh2）或录制键（rec）按住时**才挂载 SD 并执行 `pnlbl.aut`，若脚本最后返回值为 1 则进入交互 shell，否则继续正常启动（`usr/pnlbl.c` 的 `do_pnlbl()`）。
  - 交互 shell 无本地回显（为避免 SWUART 轮询收字符时漏字），命令缓冲 128 字节；`fatfs source` 脚本最大 1024 字节。
- **从 SD 卡启动内核**：`boot 0 -k <FAT 根目录文件名> -c "<cmdline>"`（`usr/bootloader_shell_boot.c` → `usr/params.c do_boot_kernel()`）：`copy_file_to_memory(file, 0xC0007FC0, 8MiB)` 后按正常 ATAG 流程跳 `0xC0008000`；`-c` 的字符串**替换默认的 `console=...` 段**，随后仍会追加 ` mem=...` 与 `get_part_cmdline_tag()` 生成的 NAND `mtdparts`/`root=ubi0!rootdir rootfstype=ubifs rootflags=bulk_read,no_chk_data_crc ubi.mtd=4 ...`（COLD_BOOT_NORESUME 还会追加 `noresume`）。默认不传 `-c` 时 console 是 `ttyAMA0,115200n8`（硬件 UART0，不在 microUSB 上）。
- **SWUART**（`usr/swuart.c`、`usr/swuart.h`、`usr/dbgio.c`、`usr/pins.h`）：
  - TX = `GPIO_SH_KEY2_MUIC`（NX300 零售板 `DRIME4_GPIO8(7)`；最早版本表里是 `GPIO9(0)`），RX = `GPIO_SH_KEY1_MUIC`（`DRIME4_GPIO5(7)`），均为 GPIO bit-bang（写 GPIO DATA 寄存器 + `DelayMicrosecond`）。
  - 默认 2400 baud；**RX 线上有 RC 滤波，作者注释要求低波特率**（默认 RX/TX 都 2400；内核侧 RX 建议 2400，TX 可到 57600，内核作者说 57600 是当前朴素实现的上限）。
  - `dbg_output_channel`/`dbg_input_channel` 可选 `UART0` 或 `SWUART`，启动默认由 `DBGIO_OUT_DEFAULT/DBGIO_IN_DEFAULT` 决定：PNLBL 默认 0（无输出），dnloader 默认 SWUART。
- **固件/闪存命令**：`flash write <filename> <startblock>` 从 FAT 文件写到 NAND（`CopyImage2PNL`，带 ECC），`flash dump <page>` 读一页并 hexdump；`fwupd run_vimage` 是从 SD 跑原厂 `nx300.bin` 的更新内核（原有逻辑整理）。
- 其它修复：修 NX300 分区表（`61df0ebf`：`PART_NUM_MAX` 9→10，补 SNAPSHOT 分区，`drv/nand/nand_part.c`、`drv/partition.h`）；boot config 检查失败/非法启动时关机；修 I2C0 引脚重映射、修错误引脚分配；未对齐访问修复；SWUART 写字节时关中断。

**microUSB UART 是怎么接的（源码能佐证的部分）**：

- 项目主页明确写 "UART I/O over the microUSB port"，代码用到的两条线是 SoC 的 `GPIO_SH_KEY1_MUIC` / `GPIO_SH_KEY2_MUIC`（即经 TSU6712/TSU6111A **MUIC（microUSB 开关芯片）** 通往 microUSB 口的引脚）。
- 内核树里有 `drivers/misc/tsu6712.c` / `tsu6111a.c`：MUIC 在 UART 模式下配置为 `VAL_DP2RX | VAL_DM2TX`（microUSB 的 D+→RX、D−→TX）；检测到 UART/JIG UART 附件时才会切换（`DEV_TYPE_UART`、`BIT_JIG_UART_ON/OFF`）。
- **注意**：仓库没有给出任何接线图、USB-TTL 适配器接法、是否需要 ID 电阻/MUIC 手动模式或拆机测试点的说明；bootloader 侧代码并没有显式通过 I2C 配置 MUIC。因此"具体怎么接 microUSB（D+/D− 直连 USB-TTL？是否需要 JIG 识别？是否需在 bootloader 里额外初始化 MUIC/上拉）"**文档缺失，需要实测/直接问作者**。这条属于"项目页宣称可用、但细节未公开"的信息，不能直接当作现成说明书。

**首次安装方式与风险（关键）**：

- 仓库只有源码，**没有安装脚本、没有预编译 `D4_PNLBL.bin`、没有任何 instructions**（README 仅 "Initialize"）。内核/文档里也搜不到 "install/recover/restore" 之类的步骤说明。
- 从源码可知：改版 `D4_PNLBL.bin` 必须替换 NAND 的 PNLBL 分区（block 1，128K 块，最多 ~64KB 数据，运行于 `0x70200000`）。**这是对引导分区的写操作**——虽然它不是系统/rootfs 分区，但：
  - 写坏/断电/编译产物超过 64KB/对不上板型（如 NX300 vs NX300M，或早期板 `gpio_SH_KEY2_MUIC` 不同）会导致 SoC 从 NAND 读不出可运行的 PNLBL；原厂 IPL 只从 NAND 读 PNLBL，**没有 SD 回退**，此时只能外部 NAND 编程器/厂商工具救砖。
  - 改版运行起来后，shell 自带 `flash write`，可以把原厂 PNLBL 写回（备份/恢复都在"MUX 已能进 shell"的前提下）。原厂 PNLBL 本身也带一个 UART0 的 Enter 触发 Samsung 原厂 shell（`nx300-oss-release:usr/Main.c` `do_pnlbl()` 中 `rUART0_FR & 0x40` 检查），但 UART0 不是 microUSB，且 nuNX 的 SD autorun/boot from file 只在改版 PNLBL 里。
  - **原厂 PNLBL 完全不挂载 SD**（源码确认：`f_mount`/`InitFs` 只在 dnloader 的 `do_dnloader` 和 fwupd 路径出现，`do_pnlbl()` 路径没有）；原厂 dnloader 才是从 SD 的 `rom.txt` + `D4_IPL.BIN`/`D4_PNLBL.BIN`/`uImage` 写 NAND 的工具。因此"不改任何 NAND 就让相机执行 nuNX 的 dnloader"在 NX300 上也没有公开路径（NX30 社区有在 SD 根目录放 `dnloader.bin` + `nx30.bin` 的恢复说法，但那是 eMMC 的 NX30，不是 NX300 的 NAND 启动链）。
- **结论**：想使用 nuNX 的 UART shell / SD 启动内核，**前置条件就是一次引导分区写入**；源码未提供零风险/免刷写入口，也没有预编译产物。

### 3.2 microUSB UART 与内核串口控制台（内核 `nx300m` 分支）

- `arch/arm/mach-drime4/sw-uart.c` + `arch/arm/mach-drime4/include/mach/sw-uart.h`：
  - TX 固定 `DRIME4_GPIO8(7)`（`SWUART_GPIO`，注释："on most board versions (all retail versions?)"）；RX = `GPIO_SH_KEY1_MUIC`（`DRIME4_GPIO5(7)`）。
  - 默认 57600（`SWUART_BAUD 57600`），`swuart_set_baud()` 可改；注释说 57600 是朴素 bit-bang 上限，理论上调延时能到 115200。
  - 设备名 `ttySW`，`nr=1`，即 `/dev/ttySW0`；设备驱动 `drivers/tty/serial/d4-sw-uart.c`（`CONFIG_SERIAL_DRIME4_SW_UART`），console `CONFIG_SERIAL_DRIME4_SW_UART_CONSOLE`。
- **启用条件**：
  - 内核早期参数 `swuart`（`early_param("swuart", ...)`）把 `swuart_in_use=true`；没有该参数时 `swuart_probe()` 直接返回 `-ENODEV`（不抢占 GPIO，按键/PWM 仍正常用这两个脚）。
  - `console=ttySW0[,baud][,recv]` 选作控制台；`recv` 选项才启动 RX 线程（`swuart_startup`），否则串口只发不收。
  - 因此**推荐 cmdline：`console=ttySW0,57600 swuart`**（经 bootloader：`boot 0 -k <uImage> -c "console=ttySW0,57600 swuart"`；若只用早期输出可不需要 `recv`）。`drime4_nx300_defconfig` 已带：`CONFIG_SERIAL_DRIME4_SW_UART=y`、`CONFIG_SERIAL_DRIME4_SW_UART_CONSOLE=y`、`CONFIG_SERIAL_DRIME4_SW_UART_UNCOMPRESS is not set`（可另外开启解压期 debug 输出，但默认关）。
  - 注意 `init/main.c` 在 `start_kernel()` 里对 `swuart_early_console` 的注册逻辑对 `swuart_in_use` 检查不完整（`dffddde9` 留下的代码，`swuart_early_init()` 恒返回 0），但 console 名字匹配仍取决于 `console=ttySW0`；不影响推荐用法，只是提示若发现 TX 脚被提前占用/行为怪异，可对照这段代码。
- `d4-sw-uart.c` 的 RX 是内核线程轮询 GPIO 电平（`cond_resched()`），发送是关本地中断后 `udelay` 的 bit-bang；**长输出/高波特率时中断延迟、丢字符、时序漂移都可能有**，且输入通过轮询 `swuart_getc()` 等待下降沿（阻塞、无 FIFO）。适合看日志/敲少量调试命令，不适合当稳定 115200 控制台。

### 3.3 内核 `samsung-nx-linux`（默认/活跃分支 `nx300m`，tip `e8bb9cbd`，2026-08-20）

- 基线：**Linux 3.5.0**（`Makefile`: VERSION 3 / PATCHLEVEL 5 / SUBLEVEL 0）+ Samsung DRIMe4 BSP（`arch/arm/mach-drime4/`、`drivers/media/video/drime4/`）。
- 分支：
  - `nx300`（`86e513f`，2025-01-10）：Samsung NX300 OSS 原样源码（原厂发布日 2014-07-08），只有 1 个自定义提交；
  - `nx300-with-aufs`：在 `nx300` 上合并 `aufs3-linux/aufs3.5`（2025-01-11，之后未动；可用于只读/合并根文件系统的思路，但无文档、非活跃分支）；
  - `nx2000` / `nx30` / `nx1` / `nx500` / `galaxy-nx`（2025-01-12）：各机型 Samsung OSS 原样导入，无后续开发；
  - **`nx300m`（默认分支，活跃）**：在 Samsung NX300M OSS 基础上做了 2025-11 ~ 2026-08 的全部修复与调试改造（约 20+ 个作者提交叠在 3.5 历史之上）。
- `nx300m` 上相对原厂的主要改动（提交信息 + 逐文件核对）：
  1. **编译性修复**（2025-11-21 ~ 11-23）：`Remove hardcoded compiler settings`、`Use bash from PATH`、`Define GCC_VERSION macro`、`Make C standard used explicit to fix build`、`Fix compilation error on "register const"`、`Revert Samsung change in ubifs breaking compile`、`Replace unsupported Solaris-style flag`、`Fix compile errors in Samsung DRIMe4 code`。
  2. **调试可见性**：
     - `Remove Samsung's fault handlers`（2026-08-03）：删掉 `arch/arm/kernel/traps.c`、`arch/arm/mm/fault.c`、`kernel/panic.c` 里 Samsung 私有异常处理（作者说明：它们把本来非致命的事件变致命，让调试**更难**）；
     - `Add more debugging code for heap corruption`（2026-08-01）；
     - `Fix possible null-pointer deref in error screen code`（2026-07-27）；
     - `Improve debug prints for memory mapping failure`（2026-08-08）；
     - `Add missing NULL terminator to JPEG clock table`（2026-08-08）；
     - `Resize logs based on actual use in camera`（2026-08-08）：Android logger `logger.c` 的 MAIN 从 256K→**768K**，SYSTEM 256K→128K，EVENTS/RADIO 256K→16K（给主日志腾空间）；
     - `Clean up DRIMe4 defconfigs`（2026-08-03）：只留一份测试过的 `drime4_nx300_defconfig`；
     - `Clean up hibernation code` / `Save and restore pinmux registers on hibernate`（2026-08-20，作者注：原厂 resume 靠 bootloader 重建硬件，他在内核里也做了 pinmux 保存恢复）。
  3. **SWUART 串口控制台**：`Add early-boot bit-banged UART console`（2026-07-27）、`Add receive support to SWUART`（2026-08-03）、`Create separate config option for uncompress debug output`（2026-08-03）、`Enable SWUART only when console param given`（2026-08-07）——详见 §3.2。
  4. **从 SD 启动相关**：内核侧无特殊需求（bootloader 负责把 uImage 放 `0xC0007FC0`、ATAG 放 `0xC0000100`、以 `r0=0, r1=0xfffe, r2=0xC0000100` 跳 `0xC0008000`；内核 `arch/arm/mach-drime4/Makefile.boot` `zreladdr-y += 0xC0008000`，`PLAT_PHYS_OFFSET = 0xC0000000`）。
- **内核配置（`arch/arm/configs/drime4_nx300_defconfig`）中与 MFC 相关的直接证据**：
  - `CONFIG_VIDEO_MFC5X=y`、`CONFIG_VIDEO_MFC_MAX_INSTANCE=2`、`CONFIG_VIDEO_MFC_MEM_PORT_COUNT=2`、`CONFIG_VIDEO_SAMSUNG_MEMSIZE_MFC0=32768`、`CONFIG_VIDEO_SAMSUNG_MEMSIZE_MFC1=32768`——即 Samsung FIMV 5.x MFC 驱动**内建（=y）**；
  - `CONFIG_S5P_DEV_MFC is not set`（但 `dev-mfc.c` 的 `drime4_device_mfc` 是直接按 `CONFIG_VIDEO_MFC5X` 编的，`board-d4-nx300.c` 里 `platform_device_register(&drime4_device_mfc)`，设备名 `"s5p-mfc"`）；
  - `drivers/media/video/drime4/mfc5x/` 注册 misc 设备名 `MFC_DEV_NAME "s5p-mfc"`（`mfc_dev.c`：`mfc_miscdev.name = "s5p-mfc"`，platform driver 同名），所以 **`/dev/s5p-mfc` 对应的就是这个 mfc5x 驱动**；
  - 树里另一份 `drivers/media/video/s5p-mfc/`（mainline V4L2 s5p-mfc，固件名 `s5p-mfc.fw`）**未启用**（`CONFIG_VIDEO_SAMSUNG_S5P_MFC` 需 `PLAT_S5P` 且 defconfig 未设），与离线分析结论一致：不要被同名目录误导。
  - **内建固件源码级确认**：defconfig `CONFIG_FIRMWARE_IN_KERNEL=y`、`CONFIG_EXTRA_FIRMWARE=""`；`firmware/Makefile:141` `fw-shipped-$(CONFIG_VIDEO_MFC5X) += mfd_vo_130329.bin`，源文件 `firmware/mfd_vo_130329.bin.ihex` 就在内核树里；`mfc_dev.c` 里 `#define MFC_FW_NAME "mfd_vo_130329.bin"`，probe 用 `request_firmware_nowait(THIS_MODULE, FW_ACTION_HOTPLUG, MFC_FW_NAME, ...)` 在回调里存 `mfcdev->fw.info`。这与 `mfc-offline-analysis.md` §2.5 完全对上（NX300 固件镜像内建 `mfd_vo_130329.bin` 379,056 B）。
  - 驱动代码里可直接用于定位"裸 open 卡死"的落点（我们在源码里核对到的）：
    - `mfc_dev.c: mfc_open()`：`mutex_lock(&mfcdev->lock)` → `mfc_init_pm(mfcdev)`（内部 `clk_get(dev, "mfc")` + `clk_set_rate(pm->clock, 300MHz)`，见 `mfc_pm.c`；时钟查找表 `arch/arm/mach-drime4/clock.c:1225` 有 `.lookup = { .dev_id = "s5p-mfc", .con_id = "mfc" }`）→ `mfc_create_inst()` → `get_free_inst_id()` → 返回。**`mfc_open` 本身没有检查固件是否加载完成，也不做 `mfc_power_on()`**（`mfc_power_on/mfc_clock_on` 在 `IOCTL_MFC_HW_INIT` 路径里；`mfc_open` 里对 `clk_set_rate` 的返回值也未检查）。
    - `mfc_release()`/`IOCTL_MFC_HW_INIT`：`mfc_power_on()` → `mfc_init_mem_mgr()` → `mfc_init_buf()` → `mfc_load_firmware(mfcdev->fw.info->data, ...)`（**未判空 `fw.info`**，若固件请求回调尚未完成或失败会空指针）→ `mfc_start()`（`mfc_cmd.c` 里读 `MFC_FW_VERSION` 等寄存器、`wait_for_completion` 等待 `wait_sys`/`wait_codec`，失败会返回 `MFC_FW_INIT_FAIL`）。
    - 也就是说，若现象是"裸 open 就挂死"，从源码看嫌疑集中在 `clk_set_rate`/时钟与 PMU 交互、`mutex_lock` 被原厂进程占住、或 `mfc_init_pm` 里的 clock 操作；若实际是 open 之后的 ioctl/mmap 挂死，则看 `mfc_power_on`/`mfc_start` 的完成量等待。**自定义内核加 printk（或 SWUART 早期输出）在 `mfc_open` 入口、`mfc_init_pm` 前后、`mfc_power_on`、`mfc_start`、`wait_for_completion` 前后打点，即可把卡死位置缩到函数/寄存器级。**
- **构建说明（现状）**：
  - `build.sh`：`make ARCH=arm drime4_defconfig` / `drime4_nx300m_defconfig`（树内无该文件，应使用 `drime4_nx300_defconfig`）/ `make ARCH=arm CROSS_COMPILE=arm-none-linux-gnueabi- uImage`，产物 `arch/arm/boot/uImage`；`scripts/` 里的 Kbuild 脚本已被 dvdkon 适配现代宿主工具（`Use bash from PATH`、`Make C standard used explicit to fix build`）。
  - 本机（截至调研）**未安装任何 ARM 交叉工具链**（`arm-none-eabi-gcc`、`arm-none-linux-gnueabi-gcc`、`arm-linux-gnueabihf-gcc` 均不在 PATH；也没有 meson/ninja），所以本次只做了静态核对，未实际编译。按代码推断：bootloader 用 `arm-none-eabi-`（bare-metal，gcc + ld + objcopy + LTO）；内核用任意支持 ARMv7 的 Linux 交叉 gcc（原厂脚本写 `arm-none-linux-gnueabi-`，dvdkon 的提交在适配新 gcc）。
  - 无预编译 `uImage`/`D4_PNLBL.bin`/`D4_IPL.bin`/`dnloader.bin`；仓库里 `xImage` 经 `file` 鉴定为 `u-boot legacy uImage, Linux-2.6.39+, ARM, ... Fri May 4 04:27:09 2012`，是 Samsung 原厂 OSS 包自带的旧镜像，不是 NX300 3.5.0 的 nuNX 内核。

### 3.4 PAHIL（`gitlab.com/dvdkon/pahil`，MPL 2.0）

- 定位："Patching & Hooking platform-Independent Library"——**用户态**库注入 + 函数 hook 库：Linux 下用 ptrace 附到进程、在目标进程里调 `dlopen` 注入共享库；提供 hook helper、thunk 解析、ARM/Thumb 互跳支持（`meson.build` 的 ARM 测试矩阵覆盖 arm/thumb 各种组合）；x86_64 用 Zydis 反汇编指令长度，ARM 下走 thunk/跳转解析路径。
- 提交历史里的 NX300 专项：`2025-11-11 Change injection to work on Samsung NX300`、`Fix compilation on NX300`；2026-08-21 `Add more hook helpers`。README 仍写"当前支持 x86_64 Linux 和 x86_64 Windows"（略滞后于 ARM 提交）。
- 作用边界：**这不是内核 hook，也不是内核模块框架**。项目主页"basic hooking through PAHIL just about works"指的是对相机 Linux 用户态进程（原厂 daemon / 库）做运行时注入/hook，用于改固件行为；不能替代改内核/驱动。
- 构建依赖：meson、C++23 编译器、libelf；x86_64 走 zydis subproject；ARM 交叉编译需自行配置（仓库未给交叉文件，且本机无工具链）。

---

## 4. 对两件事的帮助评估

### 4.1 安全调试 / 获取 dmesg / 内核日志，定位 `/dev/s5p-mfc` open 卡死原因

**能提供什么**

1. **完整内核源码 + 与 NX300 实际 BSP 对齐的 mfc5x 驱动**（`drivers/media/video/drime4/mfc5x/*.c`），可直接在 `mfc_open`/`mfc_init_pm`/`mfc_power_on`/`mfc_start`/`wait_for_completion` 等位置加 `printk`/`pr_err`；且作者已经：
   - 移除了会把非致命异常变成致命的 Samsung 私有 fault handler（崩溃现场可能变成标准 Oops/panic，而不是直接黑屏死机）；
   - 把 Android logger 主缓冲扩大到 768KB（`/dev/log/main` 里能保留更多历史日志；若系统有 logcat/日志服务可读）；
   - 给内核加了**从早期启动就工作的 bit-bang 串口控制台**（`ttySW0`，early_initcall + `console=ttySW0,57600 swuart`），能在不依赖原厂 rootfs/UI/服务 的情况下看到从 `start_kernel` 起的 printk 输出（只要卡死时中断/printk 还能跑；若 hard hang 或关中断则串口也停，但至少能定位到最后一条打点）。
2. **从 SD 启动自编 uImage**：`boot 0 -k uImage -c "console=ttySW0,57600 swuart"`，不改 NAND 的 kernel 分区（只读 NAND 的 rootfs 与快照头）；配合 `boot 0` + `noresume` 走冷启，避免 snapshot 恢复把状态搅进来。
3. **一个带电量检查、内存读写、NAND dump、GPIO/keys 测试、串口控制台的 bootloader 调试环境**（shell 命令见 §3.1），对硬件寄存器/PMU 级别的诊断也有用。
4. 源码本身已可核对：`mfc_open()` 只做 `mfc_init_pm`（`clk_get`+`clk_set_rate(300MHz)`）+ 分配 instance + 加锁，不碰固件/电源；固件加载与硬件初始化在 `IOCTL_MFC_HW_INIT` 路径（`mfc_power_on`/`mfc_load_firmware`/`mfc_start`），而 `mfc_open` 路径对 `clk_set_rate` 返回值不检查——可直接用来设计打点位置。

**前置条件（无法绕开）**

- 必须先把**改版 `D4_PNLBL.bin` 写入 NAND 引导分区（block 1）**（因为原厂 PNLBL 不读 SD、不会执行 `pnlbl.aut`、不会从文件启动内核）；仓库**没有**预编译 bin、没有安装脚本/说明，需自备 `arm-none-eabi-gcc` 编译并把产品控制在 ≤64KiB（NX300 上超限会出垃圾）。
- 需要 microUSB UART 接线/适配器（细节未公开，见 §3.1 的"文档缺失"提示；可能需要 JFET/MUIC 识别或额外实验）。
- 需要满电电池：bootloader 在 PNLBL/dnloader 里做 `CheckBatteryStartLevel()`（电压低于阈值约 55%~58% 会等待/报错/关机，不能只靠 USB 供电）。
- 相机必须拆机/已有办法写入引导分区（或已有 root 权限可写 `/dev/mtd1` 之类——这属于用户自己决定的风险操作）。

**风险**

- **变砖风险集中在首次写 PNLBL**：写错、断电、板型/版本不匹配（NX300 vs NX300M、早期板 `GPIO_SH_KEY2_MUIC` 在 `GPIO9(0)` 而非 `GPIO8(7)`）→ 原厂 IPL 只从 NAND 读 PNLBL，无法从 SD 回退，只能外部编程器救。
- 改版 PNLBL 跑起来之后，**恢复手段存在但依赖它还能进 shell**：`pnlbl.aut`（按住快门全按或 rec 键）或 `dnloader.aut` 里可用 `flash write <原厂 D4_PNLBL.bin> 1` 写回（写之前务必先备份原厂分区、验证 `flash dump`、保持供电）。
- 注意写 PNLBL 不等于只读：这是"写引导分区"，不是系统/rootfs 分区；对"不写系统分区"红线来说可能可接受，但对"不变砖"红线来说不是零风险，必须先和用户确认是否允许。

**结论（a）**：如果用户愿意承担一次引导分区写入并具备恢复预案（备份原厂 PNLBL、满电、能进 shell/外部编程器兜底），nuNX 是当前**最直接**的定位手段，能把"裸 open 卡死"从黑盒变成可打点的源码级问题；如果严格禁止写引导分区，则 nuNX 不能直接用于拿日志，只能把它的内核源码（3.5 DRIMe4 BSP + mfc5x 驱动）当作静态分析/自建内核的参考，另在没有改版 bootloader 的前提下寻找只读诊断途径（例如原厂系统内已有的日志/root 权限）。

### 4.2 用可加载/可替换驱动或定制内核（从 SD 启动）安全启用硬件 MFC H.264，而不动系统分区

**技术上可以做到的部分**

- 改版 PNLBL 的 `boot 0 -k <uImage> -c "<cmdline>"` 允许**内核从 SD FAT 文件加载**，NAND 的 kernel 分区（分区 3）和 rootfs 分区（ubi.mtd=4，平台镜像）**不被写入**；rootfs 仍是 NAND 上的原厂 UBIFS（`root=ubi0!rootdir rootfstype=ubifs rootflags=bulk_read,no_chk_data_crc ubi.mtd=4`），即"**内核来自 SD、系统仍用原厂 rootfs**"。
- mfc5x 驱动是内核内建（=y），所以要对它做任何修改（加超时/判空/调试、修 open 卡死、改电源/时钟顺序、甚至用 `CONFIG_VIDEO_SAMSUNG_S5P_MFC` 之外的另一套驱动）都必须走"自编内核"这条路——nuNX 的 SD 内核加载正好满足，不需要动 rootfs/系统分区。你还可以自己在内核里直接把 `mfc_open` 的 `mfc_init_pm`/`clk_set_rate`/锁等待换成带超时和错误返回的版本，或加 `msleep`/看门狗策略来避免内核卡死（这属于对原厂驱动的定制，nuNX 源码给了完整基线）。
- 用户态库（`libmmfhal`/`libsecmfcencapi`）仍在原厂 rootfs 中，可作为参考/调用方；PAHIL 可以用于 hook 用户态流程做实验（例如拦截 `SsbSipMfcEncOpen` 前后），但 PAHIL 不解决内核驱动问题。

**限制与风险**

1. **仍必须先写改版 PNLBL 到 NAND**（同上）：这不是"只放 SD 卡就能启动"。原厂 PNLBL 不支持从文件/ SD 启动内核，也没有 `pnlbl.aut`。所以"不动系统分区"成立，但"不写任何 NAND"不成立。
2. **不是整系统从 SD 启动**：rootfs 仍来自 NAND（只读挂载 UBIFS，`bulk_read`）；`nx300-with-aufs` 分支虽然合并过 aufs3.5，但 2025-01 后没再动、没有文档、也没有 bootloader/rootfs 配套，不能当作现成的只读 overlay 方案。若想"完全 SD rootfs"需要额外大量工作（内核需对应文件系统/驱动、bootloader cmdline 需能覆盖 root= 等）。
3. **定制内核 + 原厂 rootfs 的兼容性风险**：版本同为 3.5.0、BSP 一致，但原厂系统会依赖特定内核行为（snapshot/hibernate、电源管理、MFC 共享状态、私有 ioctl、签名/模块校验未验证）；冷启 `boot 0`（`noresume`）可避免 snapshot 旧状态，但原厂 init 仍会按正常流程启动，可能和自定义调试内核相互影响。
4. **Samsung 原厂 MFC 驱动的固有风险没有被 nuNX 消除**：`mfc_open` 里 `mfc_init_pm` 不检查 `clk_set_rate` 返回值、`mfc_open` 不检查 `fw.info` 是否就绪、`mfc_start` 的完成量等待无超时（`wait_for_completion` 等中断）——裸 open 卡死的根因很可能仍在驱动/硬件状态机，需要你们用自编内核打点解决；nuNX 没有现成的 MFC 补丁或已验证的修复。
5. **工具链/产物缺失**：bootloader 与内核都要自己编（本机当前无 ARM 工具链），bootloader 还有 64KB 大小约束、板型/版本差异；没有 release 可以"下载即用"。PAHIL 是 C++23/Meson 的用户态库，也不是给内核用的。
6. **交互风险**：SWUART 是 bit-bang（无 FIFO、TX 关中断、RX 轮询，无本地回显），长日志/交互输入可能丢字符；用作 dmesg 抓取/少量命令可以，用作稳定 gdb/strace 通道不现实（内核也没开 KGDB？未验证）。相机内存很紧（离线分析约 5–10MB 空闲），自定义内核的调试代码/缓冲需控制。

**结论（b）**：nuNX 提供了一条**绕过系统分区写操作、从 SD 试验定制内核**的技术路径（前提是接受一次 NAND 引导分区写入），可以用来在可牺牲的机器上诊断/修复 mfc5x 驱动，但**当前还不是"能安全启用硬件 H.264"的可用方案**：没有现成镜像、没有 MFC 修改、工具链与 UART 接线细节都不完备；作为产品路线风险过高，不建议。

---

## 5. 是否需要先安装改版 bootloader（汇总判断）

- **是**。就源码证据看：
  - 原厂 NX300 启动链 `IPL(NAND block0) → PNLBL(NAND block1) → uImage(NAND kernel 分区) / snapshot`；`nx300-oss-release:usr/Main.c` 的 `do_pnlbl()`/`do_boot_kernel()` 没有读取 SD 的 kernel 文件、没有 `pnlbl.aut`、没有 SWUART；
  - 原厂 PNLBL 只在 UART0 上等 Enter 进入 Samsung 原始 bootloader shell（UART0 不是 microUSB 口）；
  - SD 卡相关代码只在原厂 dnloader（工厂写 NAND 工具）里；
  - nuNX 的 SD 启动、UART shell、autorun、`flash write` 全部在改版 PNLBL 中；而改版 PNLBL 是 NAND 引导分区的替代品，必须写入 NAND block 1。
- 所以：**"不改任何东西先在 SD 卡上试"对 NX300 不成立**。写 NAND 引导分区 = 偏离"完全不写 NAND"；但它的写入范围仅 1 个 128KB 块（实际 ~64KB），不涉及系统/rootfs 分区。是否能接受需由用户决定（并先备份原厂 PNLBL；承认仍有砖风险，尤其是首次写入）。

---

## 6. 可下载源码与本地落盘情况

均已浅克隆/加深到 D 盘（未装 C 盘、未改任何东西）：

| 本地路径 | 来源 | 内容 | 大小 |
|---|---|---|---|
| `D:\nx300work\third_party\nunx-bootloader` | <https://codeberg.org/dvdkon/samsung-nx-bootloader>（`git clone --depth 1` 后 `fetch --unshallow`，含 tag `nx300-oss-release`） | master `9c67f213`（2026-08-20）+ 全部 71 commits + 原厂 OSS tag；`doc/SHELL.md`、`usr/`、`drv/`、`bsp/`、`Makefile*`、`xImage`（原厂旧 uImage）；**无编译产物** | 约 15 MB |
| `D:\nx300work\third_party\nunx-linux` | <https://codeberg.org/dvdkon/samsung-nx-linux>（`--depth 1 --branch nx300m --single-branch`，随后 `fetch --deepen=45` 查看作者提交） | 分支 `nx300m` tip `e8bb9cbd`（2026-08-20），Linux 3.5.0 + DRIMe4 BSP + mfc5x 驱动 + SWUART console + 作者的修复提交；其它机型分支/最终内核未克隆。**无预编译 uImage** | 约 729 MB |
| `D:\nx300work\third_party\nunx-pahil` | <https://gitlab.com/dvdkon/pahil>（`--depth 1` 后 `fetch --unshallow`） | PAHIL master 全部历史（最新 2026-08-21），C++23 + meson + ARM/Thumb hook/inject 测试 | 约 0.3 MB |
| `D:\nx300work\third_party\samsung-nx-kernel`（调研开始前已存在，**非 nuNX**） | <https://github.com/atsidaev/samsung-nx-kernel> | NX300 原厂内核源码旧副本（master `78027460`） | 约 667 MB |

未克隆/未下载：Codeberg releases（不存在）、任何固件包/原厂 `nx300.bin`、工具链、bootloader 其他机型历史分支（均可用上面 URL 复现）。

复现命令（Git Bash，经代理）：

```bash
git -c http.proxy=http://127.0.0.1:7890 clone --depth 1 https://codeberg.org/dvdkon/samsung-nx-bootloader.git nunx-bootloader
git -C nunx-bootloader -c http.proxy=http://127.0.0.1:7890 fetch --unshallow
git -c http.proxy=http://127.0.0.1:7890 clone --depth 1 --branch nx300m --single-branch https://codeberg.org/dvdkon/samsung-nx-linux.git nunx-linux
git -C nunx-linux -c http.proxy=http://127.0.0.1:7890 fetch --deepen=45 origin nx300m
git -c http.proxy=http://127.0.0.1:7890 clone --depth 1 https://gitlab.com/dvdkon/pahil.git nunx-pahil
git -C nunx-pahil -c http.proxy=http://127.0.0.1:7890 fetch --unshallow
```

---

## 7. 建议的后续动作（若决定推进）

1. **先确认红线边界**：是否允许"写 1 个 NAND 引导块（PNLBL）"？若绝对不允许，nuNX 当前对实机无可用入口，建议只保留其内核源码作为参考，另找只读诊断路径。
2. **若允许**：在可牺牲的 NX300 上、满电电池、先完整备份 NAND（至少 block 0/1 与 `ImgInfo`）；自备 `arm-none-eabi-gcc` 与 ARM Linux 交叉工具链，编译改版 `D4_PNLBL.bin`（`make prj=nx300`，确认 ≤64KiB）和调试版 `uImage`（`drime4_nx300_defconfig`，可先加 `CONFIG_SERIAL_DRIME4_SW_UART=y` + `CONSOLE=y`、在 mfc5x 里打点）；写 PNLBL 前先用 shell 的 `flash dump`/`mem dump` 校验；SD 根目录放 `pnlbl.aut`（打开 SWUART + 交互 shell）和 `uImage`，用 `boot 0 -k uImage -c "console=ttySW0,57600 swuart"` 启动。
3. **联系作者**（`dvdkon@konarici.cz`，或 Codeberg/GitLab 上提问）：询问 ① 是否有/能否发布预编译 `D4_PNLBL.bin`、`dnloader.bin`、`uImage` 及首次刷入步骤；② microUSB UART 的具体接线（D+/D− 对 USB-TTL 的接法、是否需要 MUIC UART/JIG 或改电阻）；③ 是否有意向合入 mfc5x 的调试 printk/超时修复；④ `samsung-nx-linux` 的推荐工具链版本与 `uImage` 生成命令。作者目前 issues 为空、仓库无 release，直接邮件最可靠。
4. **不建议**把"nuNX 改版 bootloader + 定制内核"作为产品化启用 MFC H.264 的路线；若只是验证/定位，可先只做内核源码静态审计 + 在可牺牲机上做有限实验。

---

## 8. 来源 URL 清单

- 项目主页：<https://dvdkon.ggu.cz/projects/nunx/>（November 2026）
- 作者主页：<https://dvdkon.ggu.cz/>
- Bootloader 仓库：<https://codeberg.org/dvdkon/samsung-nx-bootloader>（API：`https://codeberg.org/api/v1/repos/dvdkon/samsung-nx-bootloader`）
- 内核仓库：<https://codeberg.org/dvdkon/samsung-nx-linux>（API：`https://codeberg.org/api/v1/repos/dvdkon/samsung-nx-linux`）
- 空占位仓库：<https://codeberg.org/dvdkon/nunx>
- PAHIL：<https://gitlab.com/dvdkon/pahil>
- 作者 Codeberg 用户页：<https://codeberg.org/dvdkon>；GitLab：<https://gitlab.com/dvdkon>
- 背景参考（社区其他 NX 改机资料，仅用于交叉理解启动链，非 nuNX 官方）：
  - <https://www.dpreview.com/forums/threads/samsung-nx30-unsuccessful-upgrade-frimware.4793582/>（NX30 SD 卡恢复需要 `dnloader.bin` + `nx30.bin`，来自 OSS 包 `project/NX30/binary/dnloader.bin`）
  - <https://hackaday.com/2014/05/14/samsung-nx300-gets-rooted/>（NX300 通过 SD `autoexec.sh` 获取 root 的旧方法）
  - <https://github.com/ge0rg/samsung-nx-hacks>（第三方 NX 资料索引；非 nuNX）

---

## 附：本次检索中未能确认/文档缺失项（需实测或问作者）

1. 首次安装改版 PNLBL 的官方/作者推荐步骤（源码仓库完全没有）；作者实际是如何把 `D4_PNLBL.bin` 写进第一台 NX300 的。
2. microUSB 做 SWUART 的物理接线细节（D+/D− 极性、电平 1.8V/3.3V、是否需要串口线/ID 电阻/JIG 识别、是否要拆机或短接/配置 MUIC）；MUIC（TSU6712/TSU6111A）在 bootloader 阶段是否/如何进入 UART 路由。
3. 作者实际使用的交叉工具链版本与 `uImage` 的 mkimage 参数/压缩方式（`build.sh` 是原厂脚本；作者只提交了修复使其可编，未写构建文档）。
4. `nx300m` 分支名虽带 `m`，但代码含 NX300/NX300M 两套配置（`prj=nx300`/`nx300m`）；作者在 NX300 上的具体 `prj` 与板版本兼容细节需在其机器上验证。
5. `nx300-with-aufs` 分支的用途与可用性（2025-01 合并后无文档、无后续提交）。
