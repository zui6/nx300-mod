# NX300 MFC 离线分析：固件在哪、原厂为什么能驱动、裸 open 为什么卡死

> 日期：2026-12-18
> 性质：**纯离线分析**。只读取了 `F:\camdump\` 并拷贝到本地副本，全程未连相机、未写系统分区/相机、未改 F 盘任何文件。
> 数据：`F:\camdump\` → 本地副本 `D:\nx300work\camdump\`；解包 `D:\nx300work\camroot\`；中间脚本与输出 `D:\nx300work\mfcwork\`。
> 标注约定：**【已确认】** = 本次直接从本地副本/meta/二进制/内核镜像中看到；**【强推断】** = 多条证据指向但未直接看到 NX300 1.45 内核本体；**【未知/待核实】** = 现有材料无法判定。

---

## 0. 一句话结论

1. **`/lib/firmware` 为空不是故障，也不是卡死原因**：DRIMe4（NX300/NX300M，Linux 3.5.0）的 MFC 固件 **`mfd_vo_130329.bin`（379,056 B）是编译进内核镜像的“内建固件”（built-in firmware / `CONFIG_EXTRA_FIRMWARE` 的 `builtin_fw` 表）**，同一张表里还内建了 ath6kl Wi-Fi 固件。根文件系统 `/lib/firmware` 从出厂就是空的（只有一个 `.gitignore`），init 脚本、ubi 分区、用户态 libmmfhal 都不负责加载固件。
2. **原厂 Wi-Fi Remote Viewfinder 能驱动 MFC**：因为固件在开机 probe 时由内核从内建固件表加载成功；原厂程序走的是完整的用户态 MFC API 流程（`libmmfhal` 内嵌的 `SsbSipMfcEncOpen/Init/Exe/...`：`open("/dev/s5p-mfc", O_RDWR|O_NONBLOCK)` → 固定 ioctl 握手 `0x80000005`/`0x80000006`/`0x80000014` → `mmap` → 编码初始化/执行），并且内核驱动统一管理 `s5p-mfc` 时钟、`mfc_pd` 电源域与 PM 接口。
3. **裸 `open("/dev/s5p-mfc")` 卡死不是“缺固件”**：如果固件真的缺失，驱动 `request_firmware()` 会在 probe 阶段打印 `could not load firmware (err=%d)` 并导致设备注册失败（`/dev/s5p-mfc` 不会存在），而不是之后 open 才把内核卡死。现场 dmesg 中 **0 条 mfc/firmware/s5p 报错**，`/dev/s5p-mfc`（misc 10,252）确实存在。卡死发生在驱动/硬件状态机一侧（无超时等待、电源/时钟/中断/共享状态约束被破坏，或与相机自身占用冲突），不是去 `/lib/firmware` 找文件失败。
4. **安全复用结论**：不存在“把固件补到 ubi/SD/`/lib/firmware` 再安全用 MFC”的途径——固件本来就在内核里，且 `/lib/firmware` 在只读 UBIFS rootfs 上，放文件既不可行也无用；历史上 `D:\workbuddy\...\mfc-fw\` 里的 `s5p-mfc*.fw` 是 mainline `linux-firmware-s5p-mfc` 包，驱动架构/文件名都与 DRIMe4 的 FIMV 老驱动不匹配。理论上不改系统分区的“用户态复用”只有从 SD 卡调用 rootfs 只读的 `libsecmfcencapi.so` / `libmmfhal` 的 `SsbSipMfc*`，但仍会碰同一个内核驱动；鉴于已有裸 open 卡死前科、无 NX300 1.45 vmlinux 可审计、内存极紧（空闲约 5–10 MB）且可能与相机自身 MFC 使用冲突，**风险过高，不建议作为产品路线；若仅做验证必须严格受控（详见 §5）**。

---

## 1. 数据准备与校验（本地副本）

| 项目 | 结果 |
|---|---|
| D 盘可用空间 | 76 GB（`df -h /d`：203G 总 / 128G 已用 / 76G 可用，> 2 GB） |
| 拷贝方式 | `mkdir -p /d/nx300work/camdump && cp -r /f/camdump/. /d/nx300work/camdump/` |
| `rootfs.tar` 字节数 | F 盘 527,531,008 = D 盘 527,531,008 ✅ |
| 文件数 | F 盘 39 = D 盘 39 ✅（`rootfs.tar` 1 个 + `meta\` 20 个 + `sd_config\` 18 个） |
| 之后对 F 盘 | 只读，未再写入任何内容 |

解包（`D:\nx300work\mfcwork\extract.py`，Python `tarfile` 流式解包）：

- 输出：`D:\nx300work\camroot\`。
- tar 目录项计数：**17,749 条**，与 `meta/tar-list-result.txt`（`17749`）及 `meta/tar-members.txt`（17,749 行）一致。
- 结构统计：目录 2,262、普通文件 14,214 条、链接 1,273 条、其他类型 0；普通文件总字节 514,423,019。
- 路径安全：逐条检查 `name.startswith('/')` / 含 `..` / 含 `\` —— **bad = 0**，没有越界路径。
- 符号链接：Windows 非管理员无创建符号链接权限（`WinError 1314`），**1,273 个 symlink 全部跳过**，改为写入 `<名字>.symlink.txt` 占位文本（记录目标），日志 `D:\nx300work\mfcwork\extract-log.txt`；硬链接缺失/错误 0 条。符号链接不影响文本/二进制分析。
- rootfs 顶层：`bin etc lib opt org sbin usr` + `adj/home/pref/sdcard` 等链接占位；**tar 内没有 `mnt/` 条目**，即 `/mnt/ubi1`、`/mnt/ubi2` 两个运行时挂载分区没有被导出（见 §2.4）。

---

## 2. 固件到底在哪、怎么加载

### 2.1 `/lib/firmware` 在 rootfs 与运行时都是空的【已确认】

- tar 成员中与 firmware 相关的只有两行：
  ```
  lib/firmware/
  lib/firmware/.gitignore
  ```
- 解包后 `D:\nx300work\camroot\lib\firmware\`：仅 `.gitignore`（0 字节，2014-11-25）。
- 相机运行时抓到的 `meta/lib_firmware.txt`：
  ```
  total 0
  drwxr-xr-x    2 root     root           232 Nov 25  2014 .
  drwxr-xr-x    9 root     root          5800 Nov 25  2014 ..
  -rw-r--r--    1 root     root             0 Nov 25  2014 .gitignore
  ```
- 全盘按文件名找（`find . \( -iname '*mfc*' -o -iname '*firmware*' -o -iname '*.fw' -o -iname '*s5p*' -o -iname '*mfd*' \)`）：**没有**任何 `s5p-mfc*.fw`、`mfd_vo*.bin`、`mfc_fw*`，也没有 `ath6k` 固件目录；只有 MFC 相关用户态库 `libmmf*.so` / `libsecmfc*.so` 和相机 UI 的“机身固件升级”图标/库 `libfirmware-upgrade.so`。
- 整个 rootfs 内 `grep -rl 'mfd_vo'` 为 0 个文件。
- `meta/find_mfc_fw.txt`（相机运行时 `find` 结果）同样只有 `/lib/firmware`（空目录）和一串 `libmmf*/libsecmfc*` 库，没有任何固件文件。

### 2.2 内核模块只有 Wi-Fi/exFAT，MFC 驱动是内核内建【已确认】

- rootfs 里所有 `.ko`（`find . -name '*.ko'`）：
  ```
  lib/modules/ath.ko              lib/modules/ath6kl_sdio.ko     lib/modules/cfg80211.ko
  usr/lib/dw_mmc_sdcard-pltfm.ko  usr/lib/exfat_core.ko          usr/lib/exfat_fs.ko
  ```
  没有 `s5p-mfc.ko`、没有 `s5p-mfc-v*.fw`。
- `/etc/modules` 为空（只有注释）；`/etc/init.d/rcS` 只 `insmod /usr/lib/exfat_core.ko`、`exfat_fs.ko`；`/etc/modprobe.d` 的 blacklist/aliases 里没有 mfc。
- 运行时 `/dev/s5p-mfc` 已存在（`meta/dev.txt:165`）：
  ```
  crwxrwxrwx    1 root     device     10, 252 Jan  1  1970 s5p-mfc
  ```
  权限 777 来自 `rcS` 的 `chmod -R 777 /dev/*`（udev 规则 `lib/udev/rules.d/95-permissions-slp.rules:6` 原为 `KERNEL=="s5p-mfc", MODE="0660", GROUP="hwcodec"`）。
- devtmpfs 已挂载，设备节点来自内核驱动注册（misc 设备 10,252），说明 MFC 驱动在启动时就属于内核并已完成 probe/注册。

### 2.3 init 脚本与用户态库都不碰固件文件【已确认】

- 全量搜 `etc/`、`usr/etc/` 中的 `firmware|/lib/firmware|mfc|s5p|ubiattach|/mnt/ubi`：仅命中
  - `etc/init.d/rcS`：挂载 `/mnt/ubi1`（mtd6，rw_volume）、`/mnt/ubi2`（mtd7，adj_volume），处理 `/mnt/ubi1/fw/snapshot` 休眠快照/固件升级标志；**没有任何拷贝固件、加载 MFC 模块或启动 MFC 服务的脚本**。
  - `etc/init.d/vconf-init`：`wifi_firmwarenoti_state`（Wi-Fi 固件通知 UI 状态，无关）。
- `lib/udev/firmware.agent` 是发行版自带的老式 udev 固件加载代理（`FIRMWARE_DIRS="/lib/firmware/$(uname -r) /lib/firmware /usr/local/lib/firmware /usr/lib/hotplug/firmware"`），但 `rcS` 用的是 `mdev -s`，没有启动 udevd，且 `/lib/firmware` 为空——它对本机 MFC/Wi-Fi 没有作用。
- 全 rootfs 二进制字符串扫描（`D:\nx300work\mfcwork\scan_strings.py` → `string-hits.txt`，遍历约 500 MB）：
  - 没有任何可执行文件/库出现 `mfd_vo_130329.bin`、`s5p-mfc*.fw`、`request_firmware`、`/lib/firmware/...` 的固件路径（`/lib/firmware` 字符串仅出现在 `firmware.agent` 里；`bin/busybox` 的命中类型的是无关词）。
  - 所有 `firmware` 字样均属“机身/镜头固件升级”或“Wi-Fi 固件版本通知”（`libfirmware-upgrade.so`、`di-camera-app-nx300` 的 `MENU_SETUP_FIRMWARE_*`、`smart-wifi-app-nx300` 的 `handleFirmware` 等）。
  - 唯一引用 `/dev/s5p-mfc` 的是：`libmmfhal.so.0.0.0`、`libmmfile_formats.so.0.0.0`、`libsecmfcencapi.so.0.0.0`、`libsecmfcdecapi.so.0.0.0`。

**结论：用户态库（libmmfhal/libsecmfc*）不加载固件，只操作 `/dev/s5p-mfc`。**

### 2.4 ubi 分区【已确认 + 说明】

`meta/cmdline.txt`、`meta/dmesg.txt`（第 110–123、341 行起、1.16 s 处）、`meta/mount.txt`、`etc/init.d/rcS`：

| MTD | 名称 | UBI 设备 | 挂载点 | 说明 |
|---|---|---|---|---|
| mtd3? | `kernel`（10m） | — | — | 内核分区，**不在 rootfs.tar 里**（tar 只有 ubi0 rootdir 的文件） |
| mtd4 | `platform_img`（400 MiB） | ubi0 卷 `rootdir` | `/`（ro UBIFS） | 根文件系统；`/lib/firmware` 就在这，只读 |
| mtd6 | `rw_volume`（5m/2 MB 用） | ubi1 | `/mnt/ubi1`（rw） | `rcS` 挂载；放 `pref`、`/fw/snapshot` 休眠/升级标志；**未被导出** |
| mtd7 | `adj_volume`（10m） | ubi2 | `/mnt/ubi2`（ro） | 调整数据；**未被导出** |

- `root` 挂载参数：`root=ubi0!rootdir rootfstype=ubifs rootflags=bulk_read,no_chk_data_crc ubi.mtd=4`；`mount.txt` 显示 `/` 为 `ubi0!rootdir on / type ubifs (ro,...)`。
- 没有脚本从 ubi1/ubi2 取 MFC 固件；而且固件实际来源见 2.5，不依赖这两个分区。

### 2.5 真相：MFC（以及 Wi-Fi）固件是**内核内建固件**（`builtin_fw` 表）【NX300M 1.15 内核直接证据 + NX300 1.45 强推断】

本地没有 NX300 1.45 的 kernel 分区镜像（rootfs.tar 只有 rootfs），但历史资料里有同平台 DRIMe4 的 **NX300M 1.15 固件镜像** `D:\workbuddy\2026-10-16-19-57-08\downloads\nx300m_fw\nx300m.bin`（331,140,200 B，头部 `SLP\0 1.15 ... NX300M ... Linux-3.5.0`）。从它里面可以提取出同代 Linux 3.5.0 DRIMe4 内核并直接看到 MFC 驱动与固件：

1. `nx300m.bin` 中 0x50ac20 起是 gzip 压缩的内核（zlib wbits=31 解压得到 6,890,116 B 的 ARM Image，保存为 `D:\nx300work\mfcwork\nx300m_vmlinux.bin`）。
2. 内核 rodata 中有 MFC 驱动字符串（文件偏移 → 字符串）：
   ```
   0x5eb5b8: <3>FIMV MFC platform device registration failed..
   0x5eb5f0: <3>[%s] fb do not support %d
   0x5eb614: FB reset timeout!!
   0x5eb628: <3>failed to init. MFC PM interface
   0x5eb650: MFC NLC : %d
   0x5eb66c: IOCTL_MFC_HW_INIT
   0x5eb680: failed to allocate control memory
   0x5eb6a4/6b4/6c8/6e0: &mfcdev->lock / &mfcdev->wait_sys / &mfcdev->wait_codec[0] / &mfcdev->wait_codec[1]
   0x5eb6f8/718/73c: no memory resource specified / failed to ioremap memory region / failed to allocate irq (%d)
   0x5eb75c: mfd_vo_130329.bin
   0x5eb770: could not load firmware (err=%d)
   0x5eb82c: [MFC_ERR]Invalid interrupt!
   0x5eb84c: mfc_pd
   ```
   另外时钟表（0x5b6b80 附近）里有 `d4_jpeg`/`jpeg`/`s5p-mfc`/`d4_ipcm`/`ipcm` 等名字——`s5p-mfc` 是内核时钟框架里的一个时钟名，`mfc_pd` 是 PM domain 名。
3. **内建固件表**（`struct builtin_fw { const char *name; const void *data; unsigned long size; }`，ARM 加载基址 0xc0008000，表在文件偏移 0x5f5f90）：
   | 表项 | name | data（虚拟地址→文件偏移） | size | 校验 |
   |---|---|---|---|---|
   | 0 | `mfd_vo_130329.bin` | 0xc0542a94 → **文件 0x53aa94** | **379,056 B (0x5c8b0)** | md5 `fd2f655e57fd855c3c7879cf038cd957`，sha256 `7a2da429cc6bcc9ed50992d2126b21550807fbc8e1ea7f7c42155f9be12d6d68` |
   | 1 | `ath6k/AR6003/hw2.1.1/athtcmd_ram.bin` | 0xc059f344 → 0x597344 | 16,153 B (0x3f19) | — |
   | 2 | `ath6k/AR6003/hw2.1.1/bdata-nx300.bin` | 0xc05a3260 → 0x59b260 | 2,048 B (0x800) | — |
   | 3 | `ath6k/AR6003/hw2.1.1/fw-3.bin` | 0xc05a3a60 → 0x59ba60 | 87,269 B (0x154e5) | — |
4. 对表项 0 指向的 379,056 B 数据做字节序还原后，能看到典型 MFC 固件内部日志字符串：`Invaild Sequence Header`、`Dynamic Context Allocation Successful, Context Size = [%x]`、`Firmware Hanged [%x]`、`Re-start Main`、`Processing Flush Operation`、`Change of Res informed to host with disp_status = [%x]` 等——**可以确定它是 MFC 编解码器固件本体（H.264 解码/编码固件）**，不是普通数据。
5. 这解释了“为什么 `/lib/firmware` 空但功能正常”：Linux 3.5 `request_firmware()` 在文件系统查找之外会先查 `.builtin_fw` 内建固件表（`CONFIG_EXTRA_FIRMWARE` 机制）；驱动里的 `could not load firmware (err=%d)` 只会在内建和文件系统都找不到时打印。
6. **NX300（1.45）同样使用内建固件的强证据**：`meta/dmesg.txt` 第 1009–1010、1109–1110 行：
   ```
   [   10.552755] ath6kl: ath6kl_readwrite_file: file /mnt/mmc/bdata.bin filp_open error (file might not be existed)
   [   10.552777] ath6kl: ath6kl_fetch_board_file() boarddata filename is ath6k/AR6003/hw2.1.1/bdata-nx300.bin
   ...
   [   10.769682] ath6kl: ar6003 hw 2.1.1 sdio fw 3.2.0.30021 api 3
   ```
   NX300 的 `/lib/firmware` 是空的（`meta/lib_firmware.txt`），ath6kl 却成功加载了名字完全相同的 `ath6k/AR6003/hw2.1.1/bdata-nx300.bin` 和固件——只能来自内核内建固件表；而同一张表在内核构建时也一并内建了 `mfd_vo_130329.bin`（NX300M 1.15 与 NX300 1.45 同为 DRIMe4 + Linux-3.5.0 内核线）。此外 `meta/dmesg.txt` 里 **没有任何** `mfc`/`firmware`/`s5p` 报错（`grep -c` 全为 0），也没有 `could not load firmware`——如果 MFC 固件加载失败，probe 会打印该错误。
7. 旁证：历史材料 `D:\workbuddy\2026-10-16-19-57-08\mfc-fw\mfc.apk` 解压后是 Alpine 包 `linux-firmware-s5p-mfc 20261019-r0`，内含 `s5p-mfc.fw.zst`、`s5p-mfc-v6/v7/v8/v12.fw.zst`（解压到 `mfc-fw/fw/*.fw`）。那套是 **mainline s5p-mfc 驱动**的固件命名；本机用户态库自称 `FIMV5.x driver`、内核用 `mfd_vo_130329.bin`，两者**不是同一驱动体系**，放进去也不会被使用。

---

## 3. 原厂 Wi-Fi RVF 是怎么驱动 MFC 的（用户态证据）

### 3.1 链路（延续并补强 `D:\nx300work\out\wifi-remote-analysis.md` §3）

```
di-camera-app-nx300（Wi-Fi→Remote Viewfinder，mode 31）
  → libmmfcore cMmfVideoEncoder → libmmfhal cHalMfcVideoEncoder::Initialize/Configure/Encode
  → open("/dev/s5p-mfc", O_RDWR|O_NONBLOCK) + ioctl 握手 + mmap
  → 内核 FIMV s5p-mfc 驱动：内建固件 mfd_vo_130329.bin + 时钟 s5p-mfc + mfc_pd + PM 接口 + IRQ wait_sys/wait_codec
  → H.264 码流 → cDlnaWriter(AVI) → cRvfDlnaSink → HTTP 7679
```

### 3.2 用户态调用序列【已确认，反汇编】

`D:\nx300work\camroot\usr\lib\libsecmfcencapi.so.0.0.0`（11,904 B，`DT_NEEDED` 只有 `libsecosal.so.0, libpthread.so.0, libgcc_s.so.1, libc.so.6`）导出 `SsbSipMfcEncOpen/Init/Exe/GetInBuf/SetInBuf/GetOutBuf/SetOutBuf/SetConfig/GetConfig/Close/OpenExt`。`SsbSipMfcEncOpen`（0xb90，800 B）反汇编（Rizin/capstone）：

```
0xc1c  r0 = "/dev/s5p-mfc"; r1 = 0;                     bl access          ; F_OK 检查
0xc30  open("/dev/s5p-mfc", 0x802)                      ; O_RDWR|O_NONBLOCK
0xc48  ioctl(fd, 0x80000005, &arg)                      ; 参数区预设 0xc8000000 / 0xcc000000 (MFC0/MFC1 相关)
                                                        ; 失败日志 "IOCTL_MFC_HW_INIT failed"
0xc78  ioctl(fd, 0x80000006, &arg)                      ; 参数 {0, 2}，失败日志 "IOCTL_MFC_FB_STATE failed"
0xca0  malloc(0x18) / malloc(0x26c) 句柄与控制结构
0xcec  ioctl(fd, 0x80000014, &out)                      ; 输出==1 则继续，否则 "IOCTL_MFC_GET_MMAP_SIZE failed"
0xd10  mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0)
                                                        ; 失败日志 "FIMV5.x driver address mapping failed"
```

其它可读字符串：`MFC device node not exists`、`MFC Open failure`、`IOCTL_MFC_ENC_INIT failed`、`input_info->YPhyAddr & input_info->CPhyAddr should be 64KB aligned`、`SsbSipMfcEncInit] H264 Encode`、`IOCTL_MFC_ENCODE_EXE failed(ret : %d)`、`mfc0_virtual_addr` / `mfc1_physical_addr` 等。解码侧 `libsecmfcdecapi.so.0.0.0` 是同一套 `SsbSipMfcDec*`，还需要 `libsys-mmap-manager.so`。

`usr\lib\libmmfhal.so.0.0.0`（167,132 B）**自己静态内嵌了一份同名 `SsbSipMfcEnc*`/`SsbSipMfcDec*`**（符号在 0x1e7d0–0x2144c 一带），`cHalMfcVideoEncoder::Initialize`(0x1e2e4) / `Configure`(0x1dbd8) / `Encode`(0x1d9c4) / `Release`(0x1e218) 通过它操作 MFC；内嵌的 `SsbSipMfcEncOpen`(0x1ff64) 与 libsecmfcencapi 的流程一致（`access("/dev/s5p-mfc",0)` → `open(path,0x802)` → ioctl `0x80000005` → `malloc` → ioctl `0x80000014` → `mmap`）。`libmmfhal` 的 `DT_NEEDED` 很重（`libX11/libXv/libXext/libasound/libcapture-fw-slpcam/libdi-network-dlna-api/libmm-displayer/...`），单独拉起不现实。

配置旁证：`usr/etc/mmfw_camcorder.ini:61-64` `[VideoEncoder] H264 = omx_h264enc`（GStreamer OpenMAX 插件 → `libOMX.SEC.AVC.Encoder.so` → `SsbSipMfcEnc*`）。

### 3.3 内核驱动形态【NX300M 内核镜像已确认 + NX300 推断】

- 这是 Samsung 的 **FIMV 系列 MFC 平台驱动**（用户态日志 `FIMV5.x driver`；内核里有 `FIMV MFC platform device registration failed..`、`FIMV1..FIMV4`、`IOCTL_MFC_HW_INIT`、`&mfcdev->wait_sys`、`&mfcdev->wait_codec[0..1]`、`mfc_pd`、`failed to init. MFC PM interface`、`FB reset timeout!!`），不是 mainline `s5p-mfc`（后者固件名是 `s5p-mfc*.fw`）。
- 驱动 probe/初始化阶段做：ioremap 寄存器、申请 IRQ、分配控制内存、`request_firmware("mfd_vo_130329.bin")`（命中内建固件）、初始化 PM 接口（`mfc_pd`）；随后才注册 misc 设备 `/dev/s5p-mfc`。
- 驱动通过 `wait_sys`/`wait_codec[]` 完成队列与中断等待和硬件同步，通过 `s5p-mfc` 时钟与 `mfc_pd` 电源域控制模块供电/时钟。

---

## 4. 为什么原厂 RVF 能驱动 MFC，而裸 `open("/dev/s5p-mfc")` 把内核卡死

### 4.1 先排除“缺固件”

| 假设 | 证据 | 结论 |
|---|---|---|
| 缺 `/lib/firmware/s5p-mfc*.fw` 导致 open 卡死 | ① NX300M 内核内置 `mfd_vo_130329.bin`（379,056 B）+ ath6k 固件（§2.5）；② NX300 运行时 `/lib/firmware` 空但 ath6kl 正常加载同名 `ath6k/AR6003/hw2.1.1/bdata-nx300.bin`（dmesg 1009–1010、1109–1110）；③ dmesg 无 `could not load firmware`/any mfc 报错；④ `/dev/s5p-mfc` 节点存在 = misc 设备已注册 | **不成立**。固件不缺，且用户态根本不需要/不提供固件 |

另外，真正缺固件的行为也不是“open 卡死”：驱动 probe 会打印 `could not load firmware (err=%d)` 并失败（设备节点不会出现）；即使驱动把 firmware 加载推迟到 open，Linux 3.5 firmware_class 找不到时也是返回错误（或等待用户态 helper 超时后失败），不会造成需要断电的硬卡死。

### 4.2 原厂 RVF 能成功的必要条件

1. **内核侧已就绪**：boot probe 已用内建固件完成下载/初始化，PM 接口/时钟/IRQ 就绪；`/dev/s5p-mfc` 存在。
2. **完整官方调用序列**：不是只 `open()`，而是 `SsbSipMfcEncOpen` 内部连续执行 `ioctl 0x80000005(HW_INIT)`、`0x80000006(FB_STATE)`、`0x80000014(GET_MMAP_SIZE)` + `mmap`，然后 `SsbSipMfcEncInit(H264)` → `GetInBuf/SetInBuf`（64KB 对齐物理地址）→ `Exe` → `GetOutBuf` → `Close`。这一整套由 `di-camera-app → libmmfcore cMmfVideoEncoder → libmmfhal cHalMfcVideoEncoder` 在 RVF 状态里驱动。
3. **电源/时钟状态由驱动按约定管理**：`s5p-mfc` 时钟、`mfc_pd` 电源域、MFC PM 接口在 HW_INIT/打开时按驱动预期进入工作态。
4. **单一使用者、无并发**：进入 RVF 时相机处于 Wi-Fi 档的专用状态，`di-camera-app` 把 MFC 当 RVF 编码器独占使用，不与别的进程争用 `mfcdev->lock`/`wait_sys`/`wait_codec`。

### 4.3 裸 open 卡死的最可能原因（【推断】，现有 dump 无法定位到具体指令）

说明：`rootfs.tar` 只含 rootfs，**不包含 mtd3 `kernel` 分区**，因此我们无法反汇编 NX300 1.45 驱动的 `open()`/ioctl 实现（上面的内核信息来自 NX300M 1.15 的 vmlinux，同平台同内核线，可作行为参考但不是 NX300 1.45 本体）。结合驱动字符串与设计，卡死最可能是：

1. **在错误的状态下直接碰硬件寄存器/等中断**：驱动内部有 `wait_sys`/`wait_codec[]` 完成量与硬件状态轮询；`FB reset timeout!!` 说明有复位等待逻辑（很多此类老驱动是无限/超长轮询状态位）。单核 ARM 上一旦时钟未开、电源域未上电或硬件不响应，内核态死等 = 整机假死/看门狗都救不了。
2. **MFC 硬件/时钟/电源域（`s5p-mfc` 时钟、`mfc_pd`、MFC PM interface）处于由相机 MMF/媒体管线管理的状态**，裸进程绕过官方栈直接 open，驱动 open/HW_INIT 的时序假设不成立（例如设备已被相机侧占用/上电状态未按预期切换、MMF 的缓冲/sysmmap 未准备好），触发驱动异常路径。
3. **共享单实例驱动并发保护不足**：相机运行中 `di-camera-app`/MMF 媒体框架已占用或半占用 MFC 驱动（`mfcdev->lock`、单实例 misc 设备、全局 `wait_sys` 完成量）；非官方进程 open 可能破坏驱动内部引用计数/等待队列，导致死锁或中断丢失，表现为卡死。
4. **固件/中断交互**：`[MFC_ERR]Invalid interrupt!`、`Firmware Hanged` 等字符串说明驱动对异常中断/固件挂起的处理很脆弱；不按顺序初始化时硬件回不来，驱动卡在等待中断上。

**要区分 1–4 需要**：在电池满电、可串口抓 `ttyAMA0` 或至少能取 `/proc/last_kmsg` 的条件下复现一次裸 open，看最后停在哪条打印/是否 CPU 停住；本次任务禁止碰相机，故不做。无论哪一种，**都不是“缺固件”**。

---

## 5. 是否存在“不碰系统分区、不变砖”的安全复用 MFC 途径

### 5.1 不可行的方案

| 方案 | 为什么不行 |
|---|---|
| 往 `/lib/firmware` 放 `s5p-mfc*.fw` / `mfd_vo_130329.bin` | `/` 是只读 UBIFS（ubi0`rootdir`, ro），运行时不可写；且固件来自内核 `.builtin_fw`，驱动使用 `mfd_vo_130329.bin` 名字，放 mainline 的 `s5p-mfc*.fw` 不被识别；重打包 rootfs 刷机 = 动系统分区，违反约束且风险高 |
| 从 `/mnt/ubi1`、`/mnt/ubi2` 或 SD 卡“加载固件” | 这些分区没有 MFC 固件（§2.1/2.4），驱动也不接受用户态喂固件；SD 卡 `/mnt/mmc/bdata.bin` 只被 ath6kl 用作可选 boarddata，与 MFC 无关 |
| 启动脚本/服务拉起 MFC 模块 | 没有 MFC 模块，驱动内建；init 脚本里也没有任何 MFC 服务 |
| 把原厂 RVF 那套 UPnP/DLNA 栈拉进 daemon | 需要 `di-camera-app` 的 RVF 状态机 + 14+4 个回调 + 2.8 MB 库 + 内存，占用/内存不现实（与既有报告结论一致） |
| 用 mainline `s5p-mfc*.fw` 配合别的驱动 | 内核是 FIMV 老驱动，不是 mainline s5p-mfc；无法替换内核（动 kernel 分区 = 变砖风险） |

### 5.2 理论上“只读 rootfs + SD 卡用户态程序”的 MFC 复用途径【可行但高风险，不建议产品化】

- **不改任何系统分区**的做法只能是：把自写 ARM 程序放 SD 卡（`/mnt/mmc/...`），运行时链接/加载 rootfs 里已有的只读库：
  - 最轻入口：`/usr/lib/libsecmfcencapi.so.0.0.0`（11.9 KB，依赖只有 `libsecosal.so.0/libpthread/libgcc_s/libc`，均在 rootfs 只读可用）+ 调 `SsbSipMfcEncOpen → SsbSipMfcEncInit(H264) → GetInBuf/SetInBuf → Exe → GetOutBuf → Close`，完全复刻官方 ioctl 序列（见 §3.2）。注意它导出 `mfc0_virtual_addr`/`mfc0_physical_addr` 等全局符号，未公开结构体（`SsbSipMfcEncInit` 的 `input_info` 等）需要逆向或从 libmmfhal 抄布局。
  - 或者从 SD 卡程序直接 `dlopen("/usr/lib/libmmfhal.so.0.0.0")` 调 `cHalMfcVideoEncoder`：需要满足其全部 `DT_NEEDED`（X11、capture、dlna、显示、audio…）并构造私有 C++ 对象/回调，代价高、内存占用大，不推荐。
- **仍需评估的风险（为什么说“风险过高”）**：
  1. **内核驱动容错差已被验证**：裸 open 即卡死；任何一次驱动 hang 都只能拔电池。虽然 ipl/pnlbl/kernel/rootfs 都在只读分区、**真正“变砖”概率低**，但每次断电都威胁 `rw_volume`（ubi1，可写，含 `pref` 设置）与 `adj_volume`（ubi2）的数据完整性，可能丢设置/需恢复。
  2. **与相机自身 MFC 使用冲突**：MFC 是单实例硬件与共享中断/等待队列（`mfcdev->lock`、`wait_sys`、`wait_codec[0..1]`）；相机录视频或进入原厂 RVF 时也会用同一驱动。并发使用可能导致录像/RVF 失败或双方卡死。
  3. **内存极紧**：实机空闲内存约 5–10 MB（既有报告 `HW_CODEC_ANSWER.md` 实测 MemFree 9.8 MB，后续 `RESUME.md` 记录更低到 5 MB）；MFC 需要驱动侧 mmap 的连续/对齐缓冲与库内存，往相机再塞一个编码进程容易触发 OOM/重启（H.264 三进程方案已经因此被放弃）。
  4. **不可审计**：没有 NX300 1.45 的 vmlinux/内核源码，驱动 open/HW_INIT/Close 的具体行为和超时点无法确认；出问题时没有串口日志很难定位。
  5. **没有现成“安全复用”实证**：本地所有历史资料（`HW_CODEC_ANSWER.md`、`HW_CODEC_HANDOFF.md`、`RESUME.md`、`NEXT.md`、`wifi-remote-analysis.md`）都只到“设备节点存在、原厂库调用链已知”，**从未有独立进程成功驱动 MFC 的记录**；唯一一次尝试（裸 open）把内核卡死。
- **如果一定要做受控验证（非本次任务，仅建议）**：
  - 条件：电池满电/外接电源、能看 `ttyAMA0` 串口或至少每次复位后能读 `/proc/last_kmsg`；程序与日志全部放 SD 卡；不写 `/lib`、`/etc`、`/opt`、ubi。
  - 步骤：先从 SD 运行最小程序只调用 `libsecmfcencapi.so` 的 `SsbSipMfcEncOpen("/dev/s5p-mfc")`（内部含官方 HW_INIT ioctl）再 `SsbSipMfcEncClose`，观察是否返回；确认能开后再做 `SsbSipMfcEncInit(H264)`→单帧编码；全程不与相机录像/RVF 并发，先退出 `di-camera-app` 或至少在正常拍摄空闲时做；任何一步超时/无响应立即放弃。
  - 预期收益 vs 成本：即使跑通，和现有 MJPEG 路径（38/19/14 fps）相比只是把软编换成硬编、省 CPU，但引入卡死/冲突风险；**工程上建议维持现有 JPEG + `mjpeg_proxy` 方案，不接 MFC**。

### 5.3 明确结论

- **“补固件”方向可彻底排除**：固件不在文件系统，已内建于内核；`/lib/firmware` 空是正常设计；历史下载的 `s5p-mfc*.fw` 不适用于本机 FIMV 驱动。
- **裸 open 卡死与固件无关**，是内核 FIMV MFC 驱动的状态/时序/等待问题（具体指令需串口或 1.45 内核镜像才能定位）。
- **不存在“不碰系统分区且已被证实安全”的 MFC 复用途径**；唯一原理上不动系统分区的路子是 SD 卡用户态程序调用只读的 `libsecmfcencapi`/`libmmfhal` 的 `SsbSipMfc*`，但风险（卡死断电、与相机争用、OOM、不可审计）显著高于收益，**结论：风险过高，不推荐；仅可在可串口观测的受控条件下做一次最小 `SsbSipMfcEncOpen/Close` 探针验证**。

---

## 6. 已确认 / 强推断 / 待核实清单

### 已确认（本地副本可直接复核）

- 拷贝校验：F 盘与 D 盘 `rootfs.tar` 均 527,531,008 B，文件数均 39。
- 解包：17,749 条目与 `meta/tar-list-result.txt` 一致；无 `..`/绝对路径；1,273 个 symlink 因 Windows 权限未创建，记入 `extract-log.txt` 并存 `.symlink.txt` 占位。
- rootfs（含运行时 `meta/lib_firmware.txt`）`/lib/firmware` 仅 `.gitignore`；全盘无 `mfd_vo*`、`s5p-mfc*.fw`、`mfc_fw*` 文件；二进制中无固件文件路径引用。
- 内核模块只有 ath/ath6kl_sdio/cfg80211/dw_mmc_sdcard-pltfm/exfat_core/exfat_fs；`/etc/modules` 空；`rcS` 只 insmod exfat 并把 ubi1（mtd6）挂 `/mnt/ubi1`、ubi2（mtd7）挂 `/mnt/ubi2`。
- 运行时 `/dev/s5p-mfc` 为 char 10,252 `crwxrwxrwx`；dmesg 中 `mfc/MFC/firmware/s5p` 关键词命中 0 条。
- NX300M 1.15 固件解压出的 Linux 3.5.0 vmlinux 含 `mfd_vo_130329.bin`、`could not load firmware (err=%d)`、`IOCTL_MFC_HW_INIT`、`mfc_pd`、`failed to init. MFC PM interface`、`FB reset timeout!!`、`&mfcdev->wait_sys`、`&mfcdev->wait_codec[0/1]`、`s5p-mfc` 时钟名等字符串。
- 该 vmlinux 的 `builtin_fw` 表（文件 0x5f5f90 起 4 项）内建了 `mfd_vo_130329.bin`（数据在文件 0x53aa94，379,056 B，md5 `fd2f655e57fd855c3c7879cf038cd957`）和 3 个 `ath6k/AR6003/hw2.1.1/*` 文件；固件 blob 字节序还原后含 MFC 固件日志字符串，确认是 MFC 编解码固件。
- 相机 NX300 1.45 dmesg 证明 `/lib/firmware` 为空时 ath6kl 仍加载了 `ath6k/AR6003/hw2.1.1/bdata-nx300.bin` 与 `fw 3.2.0.30021`。
- `libsecmfcencapi.so.0.0.0` 的 `SsbSipMfcEncOpen` 反汇编：`access("/dev/s5p-mfc")` → `open(path,0x802)` → `ioctl 0x80000005` → `ioctl 0x80000006` → `ioctl 0x80000014` → `mmap(...,MAP_SHARED)`；`DT_NEEDED` 仅 `libsecosal/libpthread/libgcc_s/libc`。
- `libmmfhal.so.0.0.0` 静态包含同名 `SsbSipMfcEnc*/Dec*`，`cHalMfcVideoEncoder::Initialize/Configure/Encode/Release` 调用之；`DT_NEEDED` 含 X11/Xv/asound/capture/dlna 等大量依赖。
- 历史 `mfc.apk` 是 Alpine 的 `linux-firmware-s5p-mfc 20261019-r0`（s5p-mfc-v6/v7/v8/v12 + s5p-mfc.fw），与 DRIMe4 FIMV 驱动不匹配。

### 强推断

- NX300 1.45 的 mtd3 kernel 与 NX300M 1.15 同线，同样内建 `mfd_vo_130329.bin`（由 ath6kl 内建固件成功加载 + 无 mfc 报错 + 同平台同 3.5.0 内核推导）。
- MFC probe 在开机时用 `request_firmware` 命中内建固件并完成初始化，之后才创建 `/dev/s5p-mfc`。
- 裸 open 卡死发生在内核 FIMV 驱动对 MFC 的打开/初始化路径（无超时等待、PM/时钟/硬件状态或并发冲突），与 `/lib/firmware` 无关。

### 待核实（本次无法确认，需要额外材料/实验）

- NX300 1.45 自己的内核镜像（mtd3 `kernel` 分区 dump 或 vmlinux）里内建固件表的确切内容与驱动 `open()` 反汇编。
- 裸 open 卡死时串口/`last_kmsg` 的最后输出、CPU 是否停在某个轮询/等待点。
- 原厂 RVF 之外的进程能否与相机并存地多次打开 `/dev/s5p-mfc`（单实例/引用计数行为）。
- `libsecmfcencapi`/`libmmfhal` 私有结构体（`tVideoCodecConfig`、`tMmfYuvData`、`SsbSipMfcEncInit` 的 `input_info`）完整布局与最小可用编码参数。

---

## 7. 附：复现命令与产物路径

```bash
# 1) 拷贝与校验
mkdir -p /d/nx300work/camdump && cp -r /f/camdump/. /d/nx300work/camdump/
stat -c '%s %n' /f/camdump/rootfs.tar /d/nx300work/camdump/rootfs.tar
find /f/camdump -type f | wc -l; find /d/nx300work/camdump -type f | wc -l

# 2) 解包（保留路径安全检查；symlink 失败写 .symlink.txt + 日志）
python D:/nx300work/mfcwork/extract.py

# 3) 关键检索
grep -n -i -E 'mfc|firmware|s5p' D:/nx300work/camdump/meta/dmesg.txt        # 0 条
cat D:/nx300work/camdump/meta/lib_firmware.txt                               # 仅 .gitignore
grep -i -E 'mfc|firmware|\.fw|s5p' D:/nx300work/camdump/meta/tar-members.txt # 仅有 lib/firmware/.gitignore 与库名
grep -n 'ath6kl' D:/nx300work/camdump/meta/dmesg.txt                         # 1009-1010, 1109-1110 内建 firmware 证据
find D:/nx300work/camroot \( -iname '*mfc*' -o -iname '*mfd*' -o -iname '*firmware*' -o -iname '*.fw' \)
python D:/nx300work/mfcwork/scan_strings.py                                  # → D:/nx300work/mfcwork/string-hits.txt

# 4) 历史 NX300M 1.15 固件 → 解压内核 → 查看 builtin_fw 表
python - <<'PY'
import zlib, struct
d = open(r'D:\workbuddy\2026-10-16-19-57-08\downloads\nx300m_fw\nx300m.bin','rb').read()
f = open(r'D:\workbuddy\2026-10-16-19-57-08\downloads\nx300m_fw\nx300m.bin','rb'); f.seek(0x50ac20)
k = zlib.decompressobj(31).decompress(f.read(20*1024*1024))     # 6,890,116 B ARM Image
open(r'D:\nx300work\mfcwork\nx300m_vmlinux.bin','wb').write(k)
for i in range(4):                                                # struct builtin_fw 表
    name, data, size = struct.unpack_from('<III', k, 0x5f5f90 + i*12)
    print(hex(name), hex(data), size)
PY

# 5) 反汇编 MFC 用户态库
python D:/nx300work/mfcwork/dis_mfc.py D:/nx300work/camroot/usr/lib/libsecmfcencapi.so.0.0.0 SsbSipMfcEncOpen
# 或："/c/Program Files/Rizin/bin/rizin.exe" -q -e bin.cache=true -c 'aaa; s sym.SsbSipMfcEncOpen; pdf' D:/nx300work/camroot/usr/lib/libsecmfcencapi.so.0.0.0
```

产物路径：

- 本地副本：`D:\nx300work\camdump\`（仅读自 F 盘；F 盘未改）
- 解包根目录：`D:\nx300work\camroot\`
- 中间脚本与结果：
  - `D:\nx300work\mfcwork\extract.py`、`extract-log.txt`、`extract-out.txt`
  - `D:\nx300work\mfcwork\scan_strings.py`、`string-hits.txt`
  - `D:\nx300work\mfcwork\dis_mfc.py`
  - `D:\nx300work\mfcwork\nx300m_vmlinux.bin`（从历史 NX300M 1.15 固件解出的 DRIMe4 Linux 3.5.0 Image）
- 本报告：`D:\nx300work\out\mfc-offline-analysis.md`
