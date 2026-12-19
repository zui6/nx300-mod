# NX300 用户态硬件 JPEG 编码链路离线复核报告

> 日期：2026-12-18  
> 范围：只读本地 rootfs / 库副本 / 旧 harness 源码与产物，不连接相机、不运行设备程序、不改源码。  
> 结论优先级：二进制反汇编 + 内核源码 > 旧文档转述。

---

## 0. 一句话结论

**旧 deepseek harness 的核心行为结论不可靠。**

旧文档（`D:\workbuddy\2026-10-16-19-57-08\docs\nx300-params-reverse-engineering.md` 第 620–826 行）认为：

1. `mmf_jpeg_encode` 完全忽略调用者传入的 `p1/p2/p3`，硬件编码的是“相机自己的 liveview 缓冲”；
2. 输出固定约 42 KB、质量不可调；
3. 直接调 `jpeg_encoder` 必然卡死相机。

本次重新反汇编后，**这三条均没有成立，第一条基本可以判定为错误**：

- **真正被旧 harness 搞错的是 `tMmfYuvData.size` 字段的语义。** 它并不是“Y 平面字节数 `w*h`”，而是传给 libudd 任务 `+0x34/+0x38`、最终写入 JPEG 硬件寄存器 **`0x81c/0x830` 的行/行对步长 delta**。旧 harness 全部传了 `320*240=76800`（或 `800*480=384000`），导致 DMA 按 76 KB/384 KB 步长越界读取物理 DDR，输出自然是绿色横条纹垃圾，而不是调用者的输入，但更不是相机 liveview。
- **旧输出图不是取景画面。** `fields/hw3.png`、`fields/geo.png` 等是带 8 行周期条纹的绿/洋红噪声；同样量化表下，真正全 128 的 320×240 图像应只有约 **1.8 KB**，而旧输出是 **32–63 KB**。
- **质量在高层的 `mmf_jpeg_encode` 中固定**（指向 libmmfhal 内置静态表，恰好等于 libsif `eImgQuality=2` 最高画质表），**但底层 `libudd::jpeg_encoder` 的 `task+0x0c` 可以传任意 4 组量化表指针**；旧 `jpegctl.c` 已尝试这样做，只是它自己的 `P_FMT=2`、缺 `bma_open()`、步长/指针值错误，根本没走到正确的硬件编码。
- **`jpegctl.c` 按当前磁盘上的代码并不会把硬件挂住**：`P_FMT=2` 会被 libudd 的 `FUN_0xd268c` 校验直接判非法（`0x20000000` 位），`jpeg_set_yuv_stream` 返回 `-7`，不会启动硬件。旧“参数表不可重建、必然卡死”属于证据不足/可能把修改版或其它原因归因到了参数表。

---

## 1. 旧 harness 源码实际做了什么

### 1.1 旧文档中的结论来源

- 行为结论：`D:\workbuddy\2026-10-16-19-57-08\docs\nx300-params-reverse-engineering.md`，第 620–826 行“硬件 JPEG 编码器（已打通，有重大限制）”。
- 静态资料：`D:\workbuddy\2026-10-16-19-57-08\daemon-build\` 下：
  - `jpeghelper.c` / `jpeghelper.so`
  - `jpegsrv.c` / `jpegsrv.so`
  - `jpegctl.c` / `jpegctl.so`
  - `smaprobe.c` / `smaprobe.so`
  - `geotest.c` / `geotest.so`
  - `bigfill.c` / `bigfill.so`
  - `hw.cfg`（内容 `320 12000`）
- 旧产物：`D:\workbuddy\2026-10-16-19-57-08\fields\` 下 `hw2.jpg`、`hw3.jpg`、`lay0.jpg`、`lay1.jpg`、`gray.jpg`、`geo.jpg`、`fill.jpg` 及 `hw3.png`、`geo.png`、`hw_live.png`。
- 旧库副本：`D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\`；与 `D:\nx300work\camroot\usr\lib\` 中对应库 SHA-256 完全一致（`libmmfhal`、`libudd`、`libsys-mmap-manager`）。

### 1.2 `jpeghelper.c`（高层 `mmf_jpeg_encode` 路径）

实际流程：

1. 打开 `/dev/d4_sma`，`ioctl(fd, 0xc0087305, {phys=0,size})` 分配物理连续内存；
2. `mmap2(NULL, size, PROT_RW, MAP_SHARED, sma_fd, phys>>12)` 映射成用户 VA；
3. 调 `bma_open()`；
4. 构造 `struct yuv_data`（即 `tMmfYuvData`）：
   ```c
   struct yuv_data {
       int fmt; int width; int height; int size;
       int pad10; int pad14; int pad18;
       void *p1; void *p2; void *p3; void *p4;
   };
   ```
5. 调 `extern void mmf_jpeg_encode(struct yuv_data*, struct mmf_data*)`（C++ 修饰名 `_Z15mmf_jpeg_encodeP11tMmfYuvDataP8tMmfData`，DT_NEEDED `libmmfhal.so.0`）；
6. 从 `out_va` 写 `/mnt/mmc/test.jpg`。

关键问题：

- **`read_cfg()` 被调用了两次，`lay` 实际拿到第一个数字。**  
  `hw.cfg` 为 `320 12000`：
  - 第 123 行 `cfg = read_cfg()` → `cfg=320`，同时 `g_cfg2=12000`；
  - 第 144 行 `int lay = read_cfg()` → 又把第一个数字 `320` 当 `lay`；  
  于是分支 `if (lay==0) ... else if (lay==1) ... else ...` **永远走 `else`**：`fmt=0`、`p1=in_va`、`p3=in_va+PLANE`、`p2=p4=0`。代码里的 `lay0/lay1` 分支在 `hw.cfg=320 ...` 时根本不会执行；除非当时临时把第一个数字改成 0/1，否则测试布局记录不可信。
- **`yd.size = PLANE = W*H`（320×240 时为 76800）是根本性错误。**  
  实际 `tMmfYuvData+0x0c` 被 `cHalJpeg::Encode` 写到 libudd 任务 `+0x34` 和 `+0x38`，再写入寄存器 `0x81c` 和 `0x830`，这两个是 **stride/delta**，不是平面字节数（证据见 §2）。
- **`od.size` 容量处理含混。**  
  `cHalJpeg::Encode` 只取 `*(uint16_t*)(param_2+4)` 原样写入硬件最大压缩尺寸寄存器 `0x414`；而 libsif 的 HAL 写的是 `(capacity_bytes >> 10) - 4`。旧 harness 把 `od.size` 直接填 12000/65535，相当于把容量上限设成很大（约 12 MB/64 MB 量级），并不是“缓冲 128 KB”的语义；输出长度回写倒是正确的。
- 没有调用 `SMA_FREE_PHYS` 释放分配，且 `munmap`/进程退出不会释放驱动里的 `d4_cma_alloc` 记录，导致池子泄漏。

### 1.3 `jpegsrv.c`（常驻服务）

与 `jpeghelper.c` 同一错误，并且更严重：

```c
yd.fmt = 2;
yd.width = 320; yd.height = 240;
yd.size = PLANE;                 // 76800，被当作 stride
yd.p1 = g_dummy_va;              // 仅分配 4 KB
yd.p2 = g_dummy_va + PLANE/4;    // 物理上已越出 4 KB 映射
yd.p3 = g_dummy_va + PLANE/2;    // 同样越界
yd.p4 = 0;
```

- `fmt=2` 在 `cHalJpeg::Encode` 中被转成 `task+0x08=0`（split 模式），四个地址分别写入 `0x814/0x818/0x820/0x824`，`0x81c/0x830 = 76800`；`p4=0` 经 `bma_virt_to_phys(0)` 变为 0，DMA 直接读物理 0。
- “4 KB 哑输入”在这组步长和指针下完全无意义，必然读到映射外 DDR。
- 旧文档引用其输出“绿色噪声/画面是相机自己的取景内容”同样不能作为“输入被忽略”的证据。

### 1.4 `smaprobe.c`（SMA 分配/映射探测）

- 使用的 ioctl：
  - `0x80047308` = `SMA_GET_ALLOCATED_SIZE`（读池已分配量）
  - `0xc0087305` = `SMA_ALLOC`（`struct SMA_Buffer_Info{addr,size}` 8 字节）
  - `0xc0047302` = `SMA_VIRT_TO_PHYS`（4 字节输入/输出）
  - `0x80047301`/`0x80047304` 对应 `SMA_GET_REGION_SIZE` / `SMA_GET_REGION_START_ADDR`
- 代码逻辑：对比 `mmap(fd, phys>>12)`、`mmap(fd, 0)` 与 `/dev/mem` 映射的写入可见性，并用 `/dev/d4_sma` 的 `0xc0047302` 验证 VA→物理地址。  
  结合内核源码（`d4_mem.c` 的 `follow_pfn` 实现），“`mmap(fd, phys>>12)` 指向该物理页”和 `SMA_VIRT_TO_PHYS` 可用这两点是可信的。
- **但旧文档把“SMA 分配不释放”描述成驱动只增不减，这是不准确的：**  
  内核 `d4_sma_ioctl.c` 明确有 `SMA_FREE(0xc0047306)` 和 `SMA_FREE_PHYS(0xc0047307)`，`d4_sma_ctrl_dd.c::d4_sma_free_buf()` 会调用 `d4_cma_free()` 归还。旧 harness 从未调用，才造成泄漏。  
  另外 CMA 区域声明为 `CMA_REGION1_SIZE=0x19000000`（400 MB，起始 `0xC6800000`，`SMA_REGION_SIZE=0x18B00000` 约 395 MB），旧文档“64 KB 成功、115200 失败 = 单次分配上限”更可能是多次泄漏后的池耗尽，不是驱动单次上限。

### 1.5 `geotest.c` / `bigfill.c`

两者都走 `fmt=2`、`yd.size = PLANE`：

| 程序 | 源填充 | 传入字段 | 结果产物 |
|---|---|---|---|
| `geotest.c` | 800×480 横向渐变 Y，U/V=128 | `W=320,H=240`, `yd.size=384000`, `p1=in`, `p2=U`, `p3=V`, `p4=0` | `geo.jpg` 63501 B |
| `bigfill.c` | 1 MB 全部填 128 | `W=320,H=240`, `yd.size=76800`, `p1=in`, `p2=in+76800`, `p3=in+96000`, `p4=0` | `fill.jpg` 32465 B |

- `geotest` 还混用了“源 800×480 / 输出 320×240”，即便 stride 正确也只能靠抽点或缩放；但实际配置是 `delta=384000`，且 `p3` 位于 800×480 的 V 平面，硬件读法完全错位。
- `bigfill` 声称“只要编码器读这块 1 MB 内存，输出必然是均匀灰”。实际因为 `delta=76800`，Y 240 行需要跨约 18 MB 地址空间，绝大部分行在 1 MB 映射之外；`p4=0` 又使色度奇数行从地址 0 读取。**该实验没有隔离“忽略输入”这一假设。**

### 1.6 `jpegctl.c`（直接调 libudd）

它按 Ghidra 反编译 `cHalJpeg::Encode` 的栈布局猜了 24 个 u32 的 `param[]`：

```c
param[P_FMT]=2; param[P_ONE]=1; param[P_FLAG]=0;
param[P_QTAB]=(unsigned)qtp; param[P_W]=320; param[P_H]=240;
param[P_OUTSZ]=0;
param[P_Y]=in; param[P_U]=p+PLANE; param[P_V]=p+PLANE+PLANE/4; param[P_P4]=0;
param[P_SIZE13]=PLANE; param[P_SIZE14]=PLANE;
param[P_OUTBUF]=out; param[P_16]=20000; param[P_CAP]=65535;
```

逐项对比真实布局（见 §2.3）：

- `P_FMT(0)`, `P_ONE(1)`, `P_FLAG(2)`, `P_QTAB(3)`, `P_W(4)`, `P_H(5)`, `P_OUTSZ(6)` 偏移正确；
- 指针 `P_Y..P_P4` 偏移 7..10 正确；
- `P_SIZE13(13)=+0x34`、`P_SIZE14(14)=+0x38` 偏移正确，但语义是 **delta/stride**，填 `PLANE=76800` 错误；
- `P_OUTBUF(15)=+0x3c`、`P_16(16)=+0x40 timeout`、`P_CAP(17)=+0x44` 偏移正确；
- **错误 1：`param[0]=2`。** `jpeg_encoder` 接收的是已由 `cHalJpeg` 转换后的 mode：`0=4:2:0`、`1=4:2:2`，不能传 `tMmfYuvData.fmt=2` 原值。libudd `FUN_0xd268c` 看到 `task[0] != 0/1` 会置位 `0x20000000`，`jpeg_set_yuv_stream` 直接返回 `-7`，不会碰硬件。
- **错误 2：没有调用 `bma_open()`。** 如果修正 `P_FMT=0`，`FUN_0xd2cac` 会调 `bma_virt_to_phys()`；未 `bma_open()` 时内部检查失败、打印 `bma device driver is not opened...` 并使所有 DMA 地址变成 **0**（`0x814/0x818/0x820/0x824/0x838` 全 0），这才是真正可能把 JPEG 硬件/DMA 挂死的配置。
- **错误 3：`P_FLAG(2)=0` + `P_P4=0`。** mode 2 的 split 模式下，`p4` 会被 `bma_virt_to_phys(0)` 转为物理 0 写入 `0x824`；即使 `P_FMT` 改成 0，`p4=0` 也会让色度奇数行从地址 0 读。
- **错误 4：量化表格式理解错误。** `FUN_0xd2b0c` 每张表读取 16 个 **u32 字**（=64 字节原始量化表，4 个量化系数打包在一个字里）写入连续寄存器。`jpegctl.c` 把 `qt[i][j]=255`，得到的是字节 `FF 00 00 00` 重复，而不是全 255 系数；正确做法是 `memset(table, 0xff, 64)`。

因此，磁盘上的 `jpegctl.c` 按代码路径会在 `FUN_0xd268c` 校验处返回 `-7`，**不可能走到硬件启动**。若旧会话确实观察到“卡死”，更可能是当时跑过另一个修过 `P_FMT`/加过 `bma_open` 的版本，或错把串口/设备状态异常归因到参数表；现有代码与日志不足以支持“直接调 `jpeg_encoder` 必然卡死”。

### 1.7 旧输出产物的复核

检查 `D:\workbuddy\2026-10-16-19-57-08\fields\`：

| 文件 | 大小 | 尺寸 | DQT(Y) 前 8 个 | 唯一颜色数 | 平均 RGB | 现象 |
|---|---:|---|---|---:|---|---|
| `hw3.jpg` | 42672 | 320×240 | 5,3,3,5,8,13,17,20 | 8614 | [25.2,154.1,8.8] | 绿色横条纹噪声 |
| `lay0.jpg` | 41162 | 320×240 | 同上 | 8700 | [27.2,152.3,7.0] | 同上 |
| `lay1.jpg` | 38701 | 320×240 | 同上 | 5241 | [24.3,148.1,5.2] | 同上 |
| `gray.jpg` | 45227 | 320×240 | 同上 | 10084 | [26.4,154.3,10.1] | 同上 |
| `geo.jpg` | 63501 | 320×240 | 同上 | 15862 | [30.5,154.5,15.5] | 同上 |
| `fill.jpg` | 32465 | 320×240 | 同上 | 4391 | [21.7,154.6,10.8] | 同上 |

- 所有文件 DQT 完全相同，SOF 为 `320×240, Y 0x22 / C 0x11 / C 0x11`（4:2:0, baseline）。
- 用同一组 DQT 在 PC 上编码纯灰 320×240 近似只能得到 **1825 B**（`PIL` 参考）；旧输出 32–63 KB 说明内容高度噪声化，不可能是“全 128 输入被正常采样”的结果。
- 视觉上 `hw3.png`/`geo.png` 为带宽约 8 行周期的绿色条纹，无任何取景内容；旧文档“10084 种颜色 = 实时场景”是把颜色数误当成了画面内容。

---

## 2. 用户态库反汇编结果与调用链

### 2.1 各库职责与设备节点

| 库 | 职责 | 直接打开/使用的设备 |
|---|---|---|
| `libmmfhal.so.0.0.0` | 三星 MMF HAL：`mmf_jpeg_encode` / `cHalJpeg::Encode`、`mmf_jpeg_decode` / `cHalJpeg::Decode`、MFC H.264 编解码、摄像头/显示/缩放封装 | 自身字符串含 `/dev/s5p-mfc`、`/dev/fb0`、`/dev/HDMI`；**不含 `/dev/d4_jpeg`、`/dev/d4_sma`、`/dev/d4_bma`**。JPEG 完全委托给 `libudd` |
| `libudd.so.3.1` | DRIMe4 底层驱动封装（UDD） | 含 `/dev/d4_jpeg`、`/dev/d4_jpeg_xr`、`/dev/d4_bma`，另有 IPCM/IPCS/PP/MIPI/EP/BWM/SRP/DRIME4_BE 等路径字符串。JPEG 器件由 `jpeg_open` 打开；地址转换由 `bma_virt_to_phys` 通过 `/dev/d4_bma` 的 BMA_VIRT_TO_PHYS ioctl 完成 |
| `libsys-mmap-manager.so` | 用户态共享内存池/映射管理（`sysmmap_alloc/free`、opmode、client 池管理） | 含 `/dev/d4_sma`；`sysmmap_osif_open` 打开，`sysmmap_osif_alloc_buf` 分配，`sysmmap_osif_virt_to_phys` 用 `0xc0047302`（SMA_VIRT_TO_PHYS） |
| `libd4c.so.0.19` | D4C 伴随芯片控制（SPI 寄存器），导出 217 个 `d4c_*`（MIPI、AF、DPC、SSIF、EFS、PNR 等） | **无任何 `/dev/*` 字符串，无 JPEG 符号**；不在 JPEG 路径上 |
| `libmmfcore.so.0.0.0` | MMF 核心管线/引擎：`cMmfVideoEncoder/Decoder`、`cMmfCamera`、`cMmfBufferQue`、`cMmfPlayer/Recorder` 等；动态符号表导入 `mmf_jpeg_encode`/`mmf_jpeg_decode`（转调 libmmfhal） | 无 `/dev/d4_jpeg`、无 `cHalJpeg`、无 `jpeg_encoder`；不直接碰 JPEG 硬件 |
| `libmmfcamcorder.so.0.0.0` | 录像机/相机中间件（GStreamer/Glib 属性与状态机，导出 `mm_camcorder_*`） | 无 `/dev/d4_jpeg`、无 JPEG 编码符号；DT_NEEDED 含 `libmmfcore`、`libmmfhal`、`libsys-mmap-manager` |

注：`libmmfhal` 的 `DT_NEEDED` 没有直接列 `libsys-mmap-manager.so`，但它导入 `sysmmap_alloc/free/virt_addr_to_phy_offset`；该依赖由 `libcapture-fw-slpcam.so`（在 `libmmfhal` 的 NEEDED 中）传递引入，`libcapture-fw-slpcam.so` 自身 NEEDED `libsys-mmap-manager.so`。

### 2.2 完整调用链（照片/编码两条路径）

```
[原厂拍照路径]
libsif.so
  DscJfif::EncodeJfif            0x28c50   (组装 sJpegOp, 选量化表 index 10/6/2)
    -> DscJfif::JpegEncode       0x28a88   (调 GetMaxEncodeSize, 调回调 HAL Encode)
      -> DscJfifHal::Encode      0x29830   (libsif 内的 HAL 实现, 填 libudd 任务)
        -> bma_open              libudd
        -> jpeg_open / jpeg_init / jpeg_encoder / jpeg_deInit / jpeg_close (libudd)

[高层 MMF 路径，旧 harness 用的]
libmmfhal.so
  mmf_jpeg_encode                0x1aba8
    -> cHalJpeg::GetInstance     0x1bae4
    -> cHalJpeg::Encode          0x1bb44   (把 tMmfYuvData 转成 libudd 任务, 固定量化表)
      -> jpeg_open / jpeg_init / jpeg_encoder / jpeg_deInit / jpeg_close (libudd)

[libudd 内部]
jpeg_open            0xd1ac8  -> d4_udd_open("/dev/d4_jpeg",2,7,...) + jpeg_openRegBase
jpeg_openRegBase     0xd1df4  -> ioctl(fd, 0xc00c6a08, {type=0/1}) + mmap 寄存器
jpeg_init            0xd1c48  -> jpeg_initialize 0xd1f10:
                                 ioctl 0x80046a05 (REGISTER_INT), ioctl 0x6a01 (OPEN_IRQ)
jpeg_encoder         0xd1cc8  ->
    jpeg_set_yuv_stream  0xd2224  (参数校验、写格式/尺寸/量化表/输入DMA/输出DMA、等待)
    jpeg_do_encoder      0xd2570  -> FUN_0xd3594 (等待完成、读 0x6bc 长度、校验 0x80046a09)
jpeg_deInit          0xd1c60  -> jpeg_deinitialize 0xd1fa8: ioctl 0x6a02, 0x80046a06
jpeg_close           0xd1bb4  -> ioctl 7? + close + 清 fd
```

说明：旧 `HW_CODEC_ANSWER.md` 说 `jpeg_encoder` 内部“两个分支对应编码与 YUV 流两种模式”不准确。实际反汇编是**顺序调用**：

```text
0xd1cc8 jpeg_encoder:
  sub sp,sp,#0x10
  str r0,[fp,#-0x10]
  ldr r0,[fp,#-0x10]
  bl  0x1a9f8        ; PLT -> jpeg_set_yuv_stream (GOT 0xfb4a0)
  str r0,[fp,#-8]
  cmp r3,#0
  bne 0xd1d04        ; 非 0 直接返回错误
  ldr r0,[fp,#-0x10]
  bl  0x18a3c        ; PLT -> jpeg_do_encoder (GOT 0xfaa0c)
```

### 2.3 `cHalJpeg::Encode` 的真实 `tMmfYuvData` 字段映射

符号：`libmmfhal.so.0` `cHalJpeg::Encode(tMmfYuvData*, tMmfData*)` @ `0x1bb44`（size 564）。反汇编关键片段（ELF 虚拟地址）：

```text
0x1bb44 push {r4,r5,r6,r7,r8,lr}
0x1bb4c ldr  r2,[r1]            ; r1 = tMmfYuvData*, r2 = fmt
0x1bb50 sub  sp,sp,#0x58        ; 构造 libudd 任务于 sp+0x0c
...
; fmt == 0: derived (task[2]=1), p1/p3 + size
0x1bb68 ldr  ip,[r1,#0x1c]      ; p1
0x1bb6c mov  r6,#1
0x1bb70 ldr  r0,[r1,#0x24]      ; p3
0x1bb74 ldr  r3,[r1,#0xc]       ; size 字段
0x1bb78 str  r2,[sp,#0xc]       ; task+0x00 = 0
0x1bb7c add  lr,r3,ip           ; p1 + size
0x1bb80 add  r2,r0,r3           ; p3 + size
0x1bb84 str  r6,[sp,#0x14]      ; task+0x08 = 1 (derived)
0x1bb88 str  ip,[sp,#0x28]      ; task+0x1c = p1
0x1bb8c str  lr,[sp,#0x2c]      ; task+0x20 = p1+size
0x1bb90 str  r0,[sp,#0x30]      ; task+0x24 = p3
0x1bb94 str  r2,[sp,#0x34]      ; task+0x28 = p3+size
...
; fmt == 2: split (task[2]=0), p1..p4 直接使用
0x1bc3c ldr  lr,[r1,#0x1c]      ; p1
0x1bc40 mov  r3,#0
0x1bc44 ldr  ip,[r1,#0x20]      ; p2
0x1bc48 ldr  r0,[r1,#0x24]      ; p3
0x1bc4c ldr  r2,[r1,#0x28]      ; p4
0x1bc50 str  r3,[sp,#0xc]       ; task+0x00 = 0 (4:2:0)
0x1bc54 str  r3,[sp,#0x14]      ; task+0x08 = 0 (split)
0x1bc58 str  lr,[sp,#0x28]      ; task+0x1c = p1
0x1bc5c str  ip,[sp,#0x2c]      ; task+0x20 = p2
0x1bc60 str  r0,[sp,#0x30]      ; task+0x24 = p3
0x1bc64 str  r2,[sp,#0x34]      ; task+0x28 = p4
0x1bc68 ldr  r3,[r1,#0xc]       ; size 字段
...
; 公共尾部
0x1bb98 ldrh r2,[r4,#4]         ; r4 = tMmfData*，只取 size 低 16 位作为容量
0x1bb9c mov  r6,#1
0x1bba0 ldr  ip,[r1,#4]         ; width
0x1bba4 ldr  lr,[r4]            ; output buffer ptr
0x1bba8 ldr  r1,[r1,#8]         ; height
0x1bbac strh r2,[sp,#0x50]      ; task+0x44 = (uint16)tMmfData.size
0x1bbb0 ldr  r2,[pc,#0x1b0]     ; 取静态 qtab 基址（见下）
0x1bbb4 ldr  r0,[r5,#0x18]      ; cMmfMutex*
0x1bbc0 add  r2,r2,#0x20        ; 指向静态表行 {Y表,C表,0,0}
0x1bbc4 str  ip,[sp,#0x1c]      ; task+0x10 = width
0x1bbc8 str  r1,[sp,#0x20]      ; task+0x14 = height
0x1bbcc str  r2,[sp,#0x18]      ; task+0x0c = qtab 指针
0x1bbd0 str  r3,[sp,#0x40]      ; task+0x34 = size 字段 (deltaY)
0x1bbd4 str  r3,[sp,#0x44]      ; task+0x38 = size 字段 (deltaC)
0x1bbd8 movw r3,#0x4e20         ; 20000
0x1bbdc str  r6,[sp,#0x10]      ; task+0x04 = 1 (two-group)
0x1bbe0 str  r3,[sp,#0x4c]      ; task+0x40 = timeout 20000
0x1bbc4..0x1bbc8 ...
0x1bbbc str  lr,[sp,#0x48]      ; task+0x3c = output buffer
0x1bbe4 bl   cMmfMutex::Lock
0x1bbe8 bl   0xd9c4             ; PLT -> jpeg_open
0x1bbec bl   0xdfb8             ; PLT -> jpeg_init
0x1bbf8 add  r0,sp,#0xc
0x1bbfc bl   0xdfe8             ; PLT -> jpeg_encoder(&task)
0x1bc08 ldr  r3,[sp,#0x24]      ; task+0x18 = 编码后长度
0x1bc0c str  r3,[r4,#4]         ; 回写到 tMmfData.size
0x1bc10 bl   0xe09c             ; jpeg_deInit
0x1bc14 bl   0xd580             ; jpeg_close
```

由此得到 **`tMmfYuvData` 字段语义**（至少 `cHalJpeg` 实际读取的字段）：

| 偏移 | 旧 harness 名称 | 真实含义 | 证据 |
|---:|---|---|---|
| `+0x00` | `fmt` | `0=4:2:0 derived`，`1=4:2:2 derived`，`2=4:2:0 split`，`3=4:2:2 split` | `cHalJpeg::Encode` 0x1bb5c/0x1bc2c/0x1bc34/0x1bd20；`FUN_0xd30d0` |
| `+0x04` | `width` | 宽度（必须 16 对齐，见校验） | `ldr [r1,#4]` → task+0x10 → 寄存器 `0x810`/`0x40c` |
| `+0x08` | `height` | 高度（420 下 16 对齐，422 下 8 对齐） | `ldr [r1,#8]` → task+0x14 → 寄存器 `0x810`/`0x40c` |
| `+0x0c` | **`size`** | **行步长/行对步长 delta（不是平面字节数！）** | 写入 task+0x34/+0x38，再写入 `JPEG_CTRL+0x81c/0x830`；libsif 的 `sJpegOp` 对应字段名是 deltaY/deltaC；`tools/inspect_jpeg_decode.py` 注释也确认“strides 0x81c and 0x830” |
| `+0x10..+0x18` | `pad10/14/18` | `cHalJpeg` 未读取 | 反汇编中无引用 |
| `+0x1c` | `p1` | fmt0/1: Y 基址；fmt2/3: Y even 基址 | task+0x1c → `0x814` |
| `+0x20` | `p2` | fmt0/1: 忽略；fmt2/3: Y odd 基址 | task+0x20 → `0x818` |
| `+0x24` | `p3` | fmt0/1: 色度基址；fmt2/3: CbCr even 基址 | task+0x24 → `0x820` |
| `+0x28` | `p4` | fmt0/1: 忽略；fmt2/3: CbCr odd 基址 | task+0x28 → `0x824` |

补充：`cHalJpeg::Encode` 的 `local_64[1]` 恒为 1（task+0x04=1，two-group，即 Y + 一组交织色度），所以 fmt0/1/2/3 都不会使用组 3（task+0x2c/+0x30）；旧文档“fmt 0/1/2/3 经 cHalJpeg 后实际都变成 0 或 1”只描述了 task+0x00，漏掉了 task+0x08（derived/split）这一关键状态。

另外，`cHalJpeg::Encode` 的静态量化表指针解析结果：

- cHalJpeg 源码静态表基址（ELF `.data.rel.ro`）：`base = 0x2f498`，传给 `FUN_0xd2b0c` 的指针是 `base+0x20 = 0x2f4b8`；
- 该行的 4 个指针为 `{0x243d4, 0x24414, 0, 0}`；
- 两张 64 字节表内容：
  - Y: `05 03 03 05 08 0d 11 14 04 04 04 06 08 13 14 12 ...`
  - C: `05 06 08 0f 21 21 21 21 06 07 08 16 21 21 21 21 ...`
- 与 `libsif.so` 的量化表行 `0x6c018 + 2*16`（quality enum 2，对应 `0x5f178/0x5f1b8`）的**两张表逐字节完全相同**；
- 与旧输出 `hw3.jpg` 的 DQT 两个表也逐值一致。

所以：**高层 `mmf_jpeg_encode` 的固定画质 = libsif 的 `eImgQuality=2`（最高档表），不是 42 KB 固定体积。** 低层可用自己的表指针覆盖。

### 2.4 libudd 任务结构（真实布局）

反汇编 `libudd.so.3.1`：`jpeg_set_yuv_stream` @ `0xd2224`（size 676）、`FUN_0xd268c`（校验）、`FUN_0xd2cac`（DMA 寄存器配置）、`FUN_0xd2b0c`（量化表装载）、`FUN_0xd30d0`（格式位）、`FUN_0xd3594`（编码完成/长度读取）。任务基址即 `jpeg_encoder` 的 `param_1`（`cHalJpeg` 栈上 `sp+0x0c`）。

| 偏移 | 类型 | 字段 | 反汇编/寄存器证据 |
|---:|---|---|---|
| `+0x00` | u32 | YCC mode：`0=4:2:0`，`1=4:2:2`，其它非法 | `FUN_2be4` 写 `0x804`；`FUN_30d0` 写 `0x410 & 0xf`：0→2(420)，1→1(422)，其它→返回 `-16` |
| `+0x04` | u32 | two-group 标志：1=只用组0(Y)+组1(CbCr)；0=三组（组2为第三分量） | `FUN_2cac` 0xd2dd8/0xd2ee4 检查 `[task,#4]`，为 0 才写 `0x828/0x82c` |
| `+0x08` | u32 | derived 标志：1=由 base+delta 自动算 odd；0=split，使用显式 even/odd 地址 | `FUN_2cac` 0xd2d18/0xd2e50 分叉 |
| `+0x0c` | ptr | 量化表指针数组 `uint32_t *qtab[4]`；每个非空指针指向 64 字节（16 个 u32）量化表，依次写入 `0x41c` 起连续寄存器 | `FUN_0xd2b0c`：`ldr r3,[r3,r2,lsl#2]` → `write_reg(0x41c+..., r3)` |
| `+0x10` | u32 | width | 写入 `0x810` 高 16 位、`0x40c` 高 16 位 |
| `+0x14` | u32 | height | 写入 `0x810` 低 16 位、`0x40c` 低 16 位 |
| `+0x18` | u32 | 输出长度（libudd 写回） | `FUN_0xd3594` 读 `0x6bc` 写 `[task,#0x18]`；随后 `FUN_0xd32d0` 做 EOI 修剪 |
| `+0x1c` | ptr | 组0 even / derived 基址（Y） | `FUN_2cac` → `0x814 = bma_virt_to_phys(+0x1c)` |
| `+0x20` | ptr | 组0 odd（split 时用；derived 时忽略） | `0x818 = bma_virt_to_phys(+0x20)`（split） |
| `+0x24` | ptr | 组1 even / derived 基址（CbCr） | `0x820 = bma_virt_to_phys(+0x24)` |
| `+0x28` | ptr | 组1 odd（split 时用；derived 时忽略） | `0x824 = bma_virt_to_phys(+0x28)`（split） |
| `+0x2c` | ptr | 组2 even（仅 two_group=0） | `0x828 = bma_virt_to_phys(+0x2c)` |
| `+0x30` | ptr | 组2 odd（仅 two_group=0） | `0x82c = ...` |
| `+0x34` | u32 | Y delta/stride | `0x81c` |
| `+0x38` | u32 | C delta/stride | `0x830` |
| `+0x3c` | ptr | 输出缓冲区虚拟地址 | `jpeg_set_yuv_stream` 0xd2334→0xd2350：`0x838 = bma_virt_to_phys([task,#0x3c])` |
| `+0x40` | u32 | timeout（传给 ioctl `0xc0086a07`） | `jpeg_set_yuv_stream` 0xd2408；`FUN_0xd3594` 0xd35f0 |
| `+0x44` | u16 | 最大压缩长度 `(out_buf_bytes>>10)-4` | `DscJfifHal::Encode` 0x299fc–0x29a24；`FUN_0xd24c8` 写 `0x414 = cap16 | 0x40000` |
| `+0x48` | u32 | 错误码（libudd 写） | `jpeg_set_yuv_stream` 0xd24a0；`FUN_0xd3594` 0xd370c |
| `+0x4c` | u32 | libsif 写入 quality index（10/6/2），但在已检查的 libudd 编码函数中未见读取 | `DscJfifHal::Encode` 0x299a0/0x29a28；libudd 侧无引用证据 |

`FUN_0xd2cac` 的两个关键路径（寄存器写入）：

```text
; derived 模式 (task+0x08 == 1): 只使用 +0x1c 和 +0x24 作为基址
0xd2d28 ldr r3,[src,#0]        ; p1 = task+0x1c
0xd2d34 bl  bma_virt_to_phys
0xd2d3c movw r0,#0x814
0xd2d44 bl  write_reg          ; 0x814 = phys(p1)
0xd2d48..0xd2d70:
  0x818 = phys(p1) + task[0x34]
  0x81c = task[0x34] * 2
  0x820 = phys(task[0x24])
  0x824 = phys(task[0x24]) + task[0x38]
  0x830 = task[0x38] * 2
  若 task[0x04]==0 还写 0x828/0x82c（组2）

; split 模式 (task+0x08 != 1): 使用四个显式 even/odd 地址
0xd2e50..0xd2f48:
  0x814 = phys(task[0x1c])
  0x818 = phys(task[0x20])
  0x81c = task[0x34]             ; 注意：不是 *2
  0x820 = phys(task[0x24])
  0x824 = phys(task[0x28])
  若 task[0x04]==0:
      0x828 = phys(task[0x2c])
      0x82c = phys(task[0x30])
  0x830 = task[0x38]             ; 注意：不是 *2
```

这解释了 `tMmfYuvData.size` 的语义差异：

- **derived 模式**（fmt 0/1）：`odd = base + delta`，寄存器 `delta_reg = 2*delta`。硬件行为等价于连续按行排列（row pitch = delta），所以 `delta` 就是**每行字节步长**（如 NV12 Y 的 width）。
- **split 模式**（fmt 2/3）：even/odd 地址分开给，寄存器 `delta_reg = delta`。若 even/odd 是分开存放的半平面（各含 H/2 行、行距 stride），`delta = stride`；若仍用连续 row-major 内存并把 odd 设为 `base+stride`，则 `delta` 必须是 `2*stride`（同奇偶行间隔）。

### 2.5 地址转换与物理内存

`libudd` 中 `bma_virt_to_phys` @ `0x20d3c`：

```text
0x20d3c push ...
0x20d64 bl   0x20898            ; bma_open 状态检查；未打开则打印错误并返回 0
0x20d90 ldr  r2,[GOT bma_fd]
0x20d9c mov  r0,r2
0x20da0 movw r1,#0x6203
0x20da4 movt r1,#0xc004          ; 0xc0046203 = BMA_VIRT_TO_PHYS
0x20da8 mov  r2,r3
0x20dac bl   ioctl
0x20dbc ...
0x20dc0 ldr  r3,[fp,#-0x10]      ; 返回 ioctl 回写后的值
```

- `FUN_0xd3b2c` 就是调用 `bma_virt_to_phys` 的包装（`bl 0x19168` → PLT GOT `0xfac70` → `bma_virt_to_phys`）。
- 内核 `D:\nx300work\third_party\nunx-linux\drivers\media\video\drime4\bma\d4_bma_ioctl.c` 中 `BMA_VIRT_TO_PHYS` 调用 `d4_uservirt_to_phys(addr)`；`arch/arm/mach-drime4/d4_mem.c` 的实现是 `find_vma(mm, addr)` + `follow_pfn(vma, addr, &pfn)`，返回 `pfn<<12 | offset`。
- `SMA_VIRT_TO_PHYS (0xc0047302)` 在 `d4_sma_ioctl.c` 中同样调用 `d4_uservirt_to_phys()`。  
  **所以：`/dev/d4_bma` 的翻译接口并不只认 BMA 分配，它只依赖当前进程的 VMA 页表；SMA 映射（`remap_pfn_range`）同样能被 `bma_virt_to_phys` 正确翻译。** 旧 harness 的 SMA 分配 + VA 传参本身不是错误；必须传 VA、由 libudd 转物理地址，这一点旧结论正确。
- 若传物理地址当 VA：`find_vma()` 在用户空间地址空间里找不到对应 VMA（物理 0xC6800000 等不在用户 VMA 范围）→ 返回 0；`libudd` 不检查 ioctl 错误，也不检查返回 0，最终会把 0 写入 DMA 地址寄存器。因此“传物理地址 → DMA 地址 0 → 异常/挂死”机制成立；但旧记录的“内核崩溃重启”没有现场日志，只能算合理推断，无法离线验证。

### 2.6 参数校验、格式与输出

`FUN_0xd268c`（被 `jpeg_set_yuv_stream` 在 0xd22d8 调用）返回位掩码，非 0 时 `jpeg_set_yuv_stream` 返回 `-7`（0xd2300 `mvn r3,#6` = -7）。从反汇编可确认的约束：

- `task[0x10]`（width）低 4 位必须为 0 → **宽度 16 对齐**；
- `task[0x14]`（height）：
  - mode 0（4:2:0）检查 `height << 28 == 0` → **高度 16 对齐**；
  - mode 1（4:2:2）检查 `height << 29 == 0` → **高度 8 对齐**；
- 使用的源地址与 stride：`task+0x1c/0x20/0x24/0x28`（以及 two_group=0 时的 `+0x2c/+0x30`）低 3 位必须为 0（**8 字节对齐**）；`task+0x34/0x38` 也做 `<<29` 检查（**stride/delta 必须 8 对齐**）；
- `task[0]` 不是 0/1 → 置 `0x20000000` 位，同样被当作非法返回 `-7`。

`task[0]` 格式在 `FUN_0xd30d0`（0xd30d0）中：

- 先读 `0x410`，清掉若干位，写入固定值 `0x1120110` 的基础；
- 若 `task[0]==1` → `0x410 = 0x1120111`（低 4 位 1 → 4:2:2）；
- 若 `task[0]==0` → `0x410 = 0x1120112`（低 4 位 2 → 4:2:0）；
- 其它 → 返回 `-16`（0xd31ac `mvn r3,#0xf`），不写 `0x410`。

`FUN_0xd3594`（`jpeg_do_encoder` 的核心）在完成后：

- 读 `0x6bc` 得到实际 JPEG 长度，写入 `task+0x18`；
- 调 `FUN_0xd31f4` 检查 `0x6c4`/`0x6c0` 错误状态，再 ioctl `0x80046a09` 取状态；
- 成功时调 `FUN_0xd32d0(outbuf, len)` 检查末尾 `FF D9` 并在必要时向前最多 64 字节回退修剪长度，再写回 `task+0x18`。

旧文档 `HW_CODEC_ANSWER.md` 里关于 `jpeg_encoder` 导出、`/dev/d4_jpeg`、ioctl `0xc0086a07`/`0x80046a09`/`0xc00c6a08`、寄存器 `0x6bc`、sJpegOp 布局等静态事实，与本次反汇编基本一致；错误的是从旧 harness 实验推导出来的行为结论。

### 2.7 量化表与“固定质量”的真相

`DscJfif::EncodeJfif`（libsif 0x28c50）在 0x29988 一带把 `eImgQuality` 映射为行索引：

| quality enum | qtable 行 index | 表地址 (libsif) | 说明 |
|---:|---:|---|---|
| 0 | 10 | `0x5ed78` / `0x5edb8` | 最低画质（量化值最大） |
| 1 | 6 | `0x5ef78` / `0x5efb8` | 中 |
| 2 | 2 | `0x5f178` / `0x5f1b8` | 最高画质 |

`FUN_0xd2b0c` 加载方式已确认：

```text
0xd2b24 movw r2,#0x41c        ; 起始寄存器
...
0xd2b78 ldr  r3,[qtab_ptr]
0xd2b7c ldr  r2,[i]
0xd2b80 ldr  r3,[r3,r2,lsl#2] ; 每个元素是 32-bit 字（4 个量化字节）
0xd2b94 bl   write_reg        ; 写 32-bit 到 0x41c + ...
0xd2b98 add  r3,r3,#4
```

- 每张表 16 个 u32 = 64 字节，正好是一张 8×8 量化表按自然顺序存放的 64 个字节（每 4 个字节打包为一个 u32）；
- 只有非空指针才消耗寄存器地址；`{Y表指针, C表指针, 0, 0}` 会连续写 32 个 u32 到 `0x41c..0x498`；
- `libmmfhal` 的 `cHalJpeg` 静态行就是这一组 `{q2 Y, q2 C, 0, 0}`，所以高层固定到 quality enum 2；
- **直接调 libudd 时 `task+0x0c` 指向调用者自己的 `uint32_t *qt[4]` 即可自由控制量化表**，从而控制画质/码率，不需要修改 libmmfhal。

---

## 3. 旧结论逐条判断

| # | 旧结论（位置） | 判断 | 依据/修正 |
|---:|---|---|---|
| 1 | 调用链 `libmmfhal mmf_jpeg_encode → cHalJpeg::Encode → libudd jpeg_open/init/encoder`（params 文档 620–630） | **有证据** | 已用反汇编逐条核对；`jpeg_encoder` 是顺序调用 `jpeg_set_yuv_stream` 然后 `jpeg_do_encoder`，不是两个互斥分支 |
| 2 | 必须先 `bma_open()`，否则报 `bma device driver is not opened`（兼 `HW_CODEC_ANSWER`） | **有证据** | `bma_virt_to_phys` 0x20d64 检查 0x20898，失败返回 0；`jpegctl.c` 漏掉了这一步 |
| 3 | 必须传虚拟地址，udd 内部转物理；传物理地址会 DMA 写飞/崩溃（params 649–650） | **机制有证据；“内核崩溃重启”细节证据不足** | `FUN_0xd3b2c` → PLT 0x19168 → `bma_virt_to_phys` → ioctl `0xc0046203` → `d4_uservirt_to_phys`/`follow_pfn`；传物理地址会得到 0。`jpeg_openRegBase` 寄存器 mmap 与 DMA 指针是两回事 |
| 4 | `struct yuv_data.size` = Y 平面大小 `w*h`（params 638–646） | **错误（根因）** | 该字段被写入 task+0x34/+0x38，最终是 `0x81c/0x830` stride/delta；不是平面字节数。旧 harness 的 `76800/384000` 导致全部输入实验越界 |
| 5 | `fmt 0/1/2/3` 经 `cHalJpeg` 后都变成 0 或 1（params 639） | **部分正确但不完整** | task+0x00 变成 0/1 对；同时 task+0x08 区分 derived（fmt0/1）与 split（fmt2/3），旧测试据此设置错误的 `p4/stride` |
| 6 | `width/height` 必须 16 的倍数（params 641–642、682） | **部分正确** | width 低 4 位必须 0；height：420 必须 16 对齐，422 只需 8 对齐；地址/delta 还要 8 对齐。旧测试的 160×120/240×180/400×300 失败符合 420 高度要求，不能据此声称所有模式都要求 16 |
| 7 | 输入指针被忽略，编码内容 = 相机实时取景（params 675–676、754–775） | **基本错误/证据不成立** | 输入地址寄存器来自调用者 task；`cHalJpeg`/libudd 没有隐藏 liveview 源。旧图是绿色条纹噪声，不是取景画面；全 128 应约 1.8 KB，旧输出 32–63 KB；按 76 KB stride 越界读 DDR 才能解释。旧“10084 种颜色”是颜色数，不是场景识别 |
| 8 | 质量不可调，输出固定 42 KB（params 678–679） | **部分/错误** | 高层 `mmf_jpeg_encode` 确实无 quality 参数且固定 q2 表；但 42 KB 是垃圾内容的字节数，不是固定值（同一 qtable 下旧文件 32–63 KB 波动，纯灰约 1.8 KB）。底层 `task+0x0c` 可传任意 qtable，质量可调 |
| 9 | SMA 分配只增不减，munmap/进程退出不归还（params 680–681） | **对旧 harness 行为属实，对驱动能力描述错误** | 驱动有 `SMA_FREE/SMA_FREE_PHYS`，`d4_cma_free` 可归还；旧程序未调用。所谓“64 KB 成功、115200 失败 = 单次上限”多半是泄漏累积所致；SMA 区域声明约 400 MB |
| 10 | 直接调 `jpeg_encoder` 卡死，参数表无法可靠重建（params 789–826） | **证据不足/很可能误判** | 磁盘上 `jpegctl.c` 的 `P_FMT=2` 会被 `FUN_0xd268c` 判 `0x20000000` 并在 `jpeg_set_yuv_stream` 返回 `-7`，不会到硬件；另缺 `bma_open`、`p4=0`、`P_SIZE13/14=76800` 才是真正会 DMA 故障的组合（可能发生在修改过的版本） |
| 11 | `jpegctl` 用全 255 qtable 验证质量可控（params 789–813） | **未验证/实现错误** | 该测试没走到硬件；且 qt[4][16] 每项 255 写入的是字节 `FF 00 00 00` 而非全 255 量化系数（应为 `memset(table,0xff,64)`） |
| 12 | `HW_CODEC_ANSWER.md` 静态事实：`/dev/d4_jpeg`、libudd 不依赖 libsif、jpeg API 导出、ioctl、`sJpegOp` 布局、YCC type0=422 等 | **基本有证据** | 本次反汇编和内核源码复核一致；仅需补充 `task+0x00/04/08` 与 `+0x34/+0x38` 的真实语义，以及 `libmmfhal` 也可以直接走 libudd 这一层级 |
| 13 | 旧输出“绿色 = Y 有数据、色度为 0”（params 725–726） | **现象描述部分对，归因错误** | 绿色主要来自异常色度（0/越界读）；但原因是 stride 越界/`p4=0`，不是“输入被忽略”或“只读固定源” |

---

## 4. 最小安全测试程序设计（只设计，不上机）

目标：在**不依赖 libmmfhal 大量 GUI/多媒体依赖**的前提下，用 `libudd.so.3.1` 直接编码一块自定义物理连续缓冲，并验证：

1. 输入确实来自我们给的 NV12；
2. 可以控制 JPEG 分辨率/采样（420/422）、stride、量化表（画质）；
3. 输出容量和结束标记正确，内存可回收。

### 4.1 方案 A：最小修改旧 `jpeghelper`（先验证输入通路，画质仍固定）

如果只想最快证伪“输入被忽略”，改 `jpeghelper.c` 两处即可：

- `hw.cfg` 改为 `0 12000`（或修复 `read_cfg` 只读一次；让 `fmt=0`、`p1=in_va`、`p3=uv`）；
- `yd.size = W;`（320，行步长），**不是 `PLANE`**；`yd.p2`/`yd.p4` 可置 0（derived 模式忽略，但保持 8 对齐）；
- `yd.width=320, yd.height=240`（均为 16 倍数）；`in_va`/`uv` 都在 115200 字节 SMA 分配内；
- `od.size` 建议传 `(out_alloc_bytes>>10)-4`（如 256 KB 缓冲传 252）而不是 12000/65535；输出缓冲至少 128 KB；
- 结果对比：全 128 输入应得到约 1–2 KB 的均匀灰 JPEG，而不是旧 32–42 KB 的绿色噪声；`test.jpg` 解码后应为均匀中性灰。

### 4.2 方案 B：直接调用 `libudd`（推荐，能同时控制输入、尺寸、采样和量化表）

#### 依赖与链接

- 目标运行时库：相机 rootfs `/usr/lib/libudd.so.3.1`（`DT_NEEDED` 仅 `libm.so.6, libpthread.so.0, liblogutil.so, libgcc_s.so.1, libc.so.6`）；另用 libc 的 `open/mmap/ioctl/write/close`。
- 编译：ARM 32-bit EABI5（与 `jpegctl.so` 相同，可直接 `NEEDED libudd.so`）；或继续用旧式“共享对象 + `/lib/ld-linux.so.3` 运行”，但需保证 `libudd.so` 可被加载。
- 需要的导出符号：`bma_open`、`bma_close`、`bma_virt_to_phys`、`jpeg_open`、`jpeg_init`、`jpeg_encoder`、`jpeg_deInit`、`jpeg_close`。

#### libudd 任务结构（按反汇编，建议显式 `uint32_t` 数组，至少 0x50 字节）

```c
uint32_t task[20];                 // 0x50 bytes, zero initialized
// 偏移/字段（详见 §2.4）
// task[0x00] = ycc_mode: 0=4:2:0, 1=4:2:2
// task[0x04] = two_group: 1 (Y + interleaved chroma)
// task[0x08] = derived: 1 (base+delta auto odd) for NV12 row-major
// task[0x0c] = (uint32_t)(uintptr_t)qtab_ptr_array[4]
// task[0x10] = width
// task[0x14] = height
// task[0x18] = 0 (libudd writes output length here)
// task[0x1c] = Y_va
// task[0x20] = Y_va + stride_y   // derived mode ignored, but align and keep valid
// task[0x24] = UV_va
// task[0x28] = UV_va + stride_c  // derived mode ignored
// task[0x2c] = task[0x30] = 0    // two_group=1, unused
// task[0x34] = stride_y          // row pitch in bytes (not bytes-per-plane)
// task[0x38] = stride_c
// task[0x3c] = out_va
// task[0x40] = timeout (e.g. 2000, or 20000 safer for slow hardware)
// task[0x44] = (out_alloc_bytes >> 10) - 4   // low 16 bits used by libudd
// task[0x48] = 0
```

#### 量化表

```c
// 每张表 64 字节，按 16 个小端 u32 传入；不要写成 "16 个值各 255"。
static uint32_t qt_y[16], qt_c[16];
// 高画质（libsif index 2，与 cHalJpeg 相同）可直接 memcpy 以下字节：
// Y: 05 03 03 05 08 0d 11 14 04 04 04 06 08 13 14 12
//    04 04 05 08 0d 13 17 12 04 05 07 09 11 1d 1a 14
//    06 07 0c 12 16 24 22 19 08 0b 12 15 1b 22 25 1e
//    10 15 1a 1d 22 28 28 21 18 1e 1f 20 25 21 22 21
// C: 05 06 08 0f 21 21 21 21 06 07 08 16 21 21 21 21
//    08 08 12 21 21 21 21 21 0f 16 21 21 21 21 21 21
//    21 21 21 21 21 21 21 21 21 21 21 21 21 21 21 21
//    21 21 21 21 21 21 21 21 21 21 21 21 21 21 21 21
static uint32_t *qt[4] = { qt_y, qt_c, 0, 0 };
task[0x0c] = (uint32_t)(uintptr_t)qt;
```

低画质对照：`memset(qt_y, 0xff, 64); memset(qt_c, 0xff, 64);`（每个 u32 为 `0xffffffff`）。

#### 调用顺序（单进程、一次分配、复用）

1. `open("/dev/d4_sma", O_RDWR)`；
2. `SMA_ALLOC (0xc0087305)` 分配输入块（320×240 NV12 = 115200 B，建议取整到 128 KB/256 KB，页对齐）和输出块（256 KB）；用 `mmap2(..., fd, offset=phys>>12)` 映射（offset 单位是页号）；
3. 填输入图案：Y 平面全 128，UV 平面全 128（或测试图案）；
4. `bma_open()`（必须；建议最后 `bma_close()`）；
5. **预检**：分别调用 `bma_virt_to_phys((uint32_t)(uintptr_t)in_va)`、`bma_virt_to_phys(out_va)`，断言结果分别等于 SMA 返回的 `in_phys`、`out_phys`。若不等，直接退出，不要进入 `jpeg_encoder`。再做范围断言：
   - `in_va` 到 `in_va + (height-1)*stride_y + width` 不超过输入分配；
   - `in_va + plane_y` 到 `+ (height/2-1)*stride_c + width` 不超过输入分配（NV12 UV 每行 `width` 字节）；
   - 输出容量字段 `task[0x44] <= out_alloc_bytes/1024 - 4`；
6. `fd = jpeg_open()`；返回 `<0` 则退出（只打开 `/dev/d4_jpeg`，不碰硬件 DMA）；
7. `rc = jpeg_init()`；非 0 则 `jpeg_close()` 退出；
8. 填 `task`，调用 `rc = jpeg_encoder((uint32_t*)task)`；
   - 检查 `rc == 0`、`task[0x18] > 0`、`task[0x18] <= out_alloc_bytes`、输出头 `FF D8`、尾部 `FF D9`、`task[0x48]==0`；
9. 保存输出到文件/串口回传，`jpeg_deInit()`、`jpeg_close()`；
10. 完成后调用 `SMA_FREE_PHYS (0xc0047307, &in_phys)`、`SMA_FREE_PHYS(..., &out_phys)`，再 `munmap/close`；`bma_close()`。**务必释放，避免旧 harness 的泄漏。**

#### 期望参数（NV12，320×240）

| 字段 | 值 | 说明 |
|---|---|---|
| `task[0x00]` | 0 | 4:2:0 |
| `task[0x04]` | 1 | two-group（Y + 交织 CbCr） |
| `task[0x08]` | 1 | derived 模式：NV12 连续行，`odd = base + delta` |
| `task[0x10]/[0x14]` | 320 / 240 | 宽度 16 对齐，高度 16 对齐 |
| `task[0x1c]` | `in_va` | Y 平面起始 |
| `task[0x20]` | `in_va + 320` | 对齐用；derived 硬件不读 |
| `task[0x24]` | `in_va + 320*240` | UV 交织平面起始 |
| `task[0x28]` | `in_va + 76800 + 320` | 对齐用 |
| `task[0x34]/[0x38]` | 320 / 320 | 行步长字节数（NV12 两平面每行均 320 B） |
| `task[0x3c]` | `out_va` | 输出缓冲 |
| `task[0x40]` | 2000（或 20000） | ioctl 等待超时 |
| `task[0x44]` | `(out_size>>10)-4` | 例如 256 KB → 252 |

可选对照实验：

- **split 模式（验证 fmt=2 正确用法）**：`task[0]=0, task[1]=1, task[2]=0`，`p1=Y`，`p2=Y+320`，`p3=UV`，`p4=UV+320`，`task[0x34]=task[0x38]=640`（连续 row-major 下同奇偶行的行距为 2×320）。编码结果应与 derived 模式等价/高度一致。
- **4:2:2**：`task[0]=1`，高度可放宽到 8 对齐（仍用 240 也行）；解码 SOF 应显示 Y 采样 `0x21`。
- **量化表控制**：同一图案分别用 libsif index2 表与全 `0xff` 表，比较输出字节数、DQT 标记和主观质量；全 `0xff` 应显著变小且仍能解码。

#### 安全注意事项

- 该设计**不需要** `/dev/mem` 或大范围扫描；只操作自己分配的 SMA 映射，并在 `bma_virt_to_phys` 预检通过后才启动编码。
- `libudd` 不做输入/输出缓冲边界检查，所有边界必须由调用者按上面公式预检；`p2/p4` 不要留 0 以外的未对齐值；split 模式下绝不能再把 `p4` 设为 0。
- 仍存在的风险是**与相机原厂进程争用 `/dev/d4_jpeg`**：内核 `d4_jpeg_open` 允许多次打开/引用计数，但两个使用者同时提交任务可能互相超时或直接干扰拍照。必须作为受控探针单独运行，不要放进生产 daemon，也不要在相机正在拍照/回放时跑。
- 建议先只跑步骤 1–5（SMA 分配 + 填数 + `bma_virt_to_phys` 预检 + 释放），确认地址转换和回收不泄漏；再跑一次单帧编码。`jpeg_init`/`jpeg_close` 本身不启动 DMA，可用于确认 `/dev/d4_jpeg` 可打开。

---

## 5. 关键证据路径索引

- 旧 harness 源码：
  - `D:\workbuddy\2026-10-16-19-57-08\daemon-build\jpeghelper.c`
  - `D:\workbuddy\2026-10-16-19-57-08\daemon-build\jpegsrv.c`
  - `D:\workbuddy\2026-10-16-19-57-08\daemon-build\jpegctl.c`
  - `D:\workbuddy\2026-10-16-19-57-08\daemon-build\smaprobe.c`
  - `D:\workbuddy\2026-10-16-19-57-08\daemon-build\geotest.c`
  - `D:\workbuddy\2026-10-16-19-57-08\daemon-build\bigfill.c`
- 旧文档与结论：
  - `D:\workbuddy\2026-10-16-19-57-08\docs\nx300-params-reverse-engineering.md` 第 620–826 行
  - `D:\nx300work\nx300-mod\docs\legacy\HW_CODEC_ANSWER.md`
  - `D:\nx300work\nx300-mod\docs\legacy\HW_CODEC_HANDOFF.md`
  - `D:\workbuddy\2026-10-16-19-57-08\repo\nx300m-mod\tools\inspect_jpeg_decode.py` 第 100–160 行（UDD 请求结构/derived vs split/寄存器分组说明）
- 旧产物：
  - `D:\workbuddy\2026-10-16-19-57-08\fields\{hw2,hw3,lay0,lay1,gray,geo,fill}.jpg`
  - `D:\workbuddy\2026-10-16-19-57-08\fields\{hw3,geo,hw_live}.png`
- 用户态库（camlibs 与 rootfs 对应文件哈希一致）：
  - `D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\libmmfhal.so.0`
  - `D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\libudd.so.3.1`
  - `D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\libsys-mmap-manager.so`
  - `D:\workbuddy\2026-10-16-19-57-08\bin\camlibs\libd4c.so.0.19`
  - `D:\nx300work\camroot\usr\lib\libsif.so`
- 内核/驱动源码：
  - `D:\nx300work\third_party\nunx-linux\arch\arm\mach-drime4\d4_mem.c`（`d4_uservirt_to_phys` / `follow_pfn`）
  - `D:\nx300work\third_party\nunx-linux\arch\arm\mach-drime4\d4-cma.c`（CMA 分配/释放）
  - `D:\nx300work\third_party\nunx-linux\arch\arm\mach-drime4\board-d4-nx300.c`（400 MB CMA 区域声明）
  - `D:\nx300work\third_party\nunx-linux\drivers\media\video\drime4\bma\d4_bma_ioctl.c`（`BMA_VIRT_TO_PHYS`）
  - `D:\nx300work\third_party\nunx-linux\drivers\media\video\drime4\sma\d4_sma_ioctl.c`、`sma\d4_sma_ctrl_dd.c`（`SMA_ALLOC/FREE/VIRT_TO_PHYS`）
  - `D:\nx300work\third_party\nunx-linux\drivers\media\video\drime4\jpeg\d4_jpeg_ioctl.c`、`d4_jpeg_ctrl_dd.c`（JPEG 设备 ioctl/中断/复位）
  - `D:\nx300work\third_party\nunx-linux\include\media\drime4\jpeg\d4_jpeg_ioctl.h`、`d4_jpeg_type.h`

---

## 6. 建议下一步（未执行）

1. 先按 §4.2 步骤 1–5 在相机上只做 **SMA 分配 + `bma_virt_to_phys` 对账 + 释放**（不启动 JPEG），确认地址翻译和内存回收无误；这是对旧 `smaprobe` 和“SMA 泄漏”的纠正性验证。
2. 再用 320×240 全 128 NV12 做单帧编码；验收标准是输出约 1–3 KB、解码均匀灰、`task[0x18]` 与文件长度一致、EOI/哨兵不变。若得到旧式 32–42 KB 绿噪声，说明仍有 stride/指针或寄存器状态错误，应立即停止并检查 `task[0x34]/[0x38]` 及 `bma_virt_to_phys` 结果。
3. 通过后再做左右灰度分割图、反色图、不同量化表（q2 vs 全 `0xff`）、以及 fmt=1/3（422）与 split 模式对照；全部通过后才有资格讨论把硬件 JPEG 接到 daemon 的收益/风险（还需评估与原厂 JPEG/拍照并发、单核/内存预算以及与软件 libjpeg-turbo 的耗时对比）。
