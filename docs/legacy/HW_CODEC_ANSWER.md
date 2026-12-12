# 硬件编解码能力 —— 答复与结论

> 对应 `HW_CODEC_HANDOFF.md` 的 A/B/C/D 四组问题。
> 数据来源：NX300 实机（2026-12-06）+ `libudd.so.3.1` 静态分析 + nx300m-mod 的 `HARDWARE.md`。
> 标注约定：**【实测】** = 本次在实机/二进制上直接观察到；**【文档】** = nx300m-mod 已有记录；
> **【推断】** = 由证据推出但未验证；**【未知】** = 无证据。

---

## 0. 一句话结论

**硬编是"能接但要付代价"，软编已经够用，建议先做软编 + 合成。**

`libudd.so.3.1` 直接导出完整的硬件 JPEG 编码 API，而且**不依赖 libsif**
（只依赖 libc/libm/libpthread/libgcc/liblogutil）——这意味着硬编可以独立接入，不用撬开原厂 HAL。
但它要求物理连续缓冲 + 自己的任务结构体，且与相机拍照争用同一个 `/dev/d4_jpeg`。
在只剩 **9.8 MB** 空闲内存、目标只要 10–15 fps 的前提下，**软编 36–61 ms/帧已经在预算内**。

---

## 1. A. 硬编能力本身

### A1. 用哪个设备／哪个库？【实测】

```
/dev/d4_jpeg   crwxrwxrwx  10,111      ← 硬件 JPEG 编解码器
/dev/s5p-mfc   crwxrwxrwwX 10,252      ← 视频编解码器（H.264 等），与 JPEG 无关
```

- JPEG 走 **`/dev/d4_jpeg`**，经 **`libudd.so.3.1`**。
- **不是 `libd4c.so`**：`libd4c` 是 D4C 芯片的 SPI 寄存器通道（`get_com_channel` → SPI1），
  在 `libudd` 的导出符号里 `libd4c` 相关的是 `d4c_dpc_*`，属于另一个硬件模块。
- `libudd` 内部还会打开 `/dev/d4_bma`（BMA 缓冲分配）、`/dev/drime4_be`、`/dev/d4_ipcs` 等，
  但 **JPEG 编解码本身只依赖 `/dev/d4_jpeg`**。

### A2. 编码方向可用吗？【实测】

`libudd.so.3.1` 的 `.dynsym` 导出（1575 个函数中，17 个带 jpeg）：

| 符号 | 地址 | 大小 | 作用 |
|---|---|---|---|
| `jpeg_open` | 0xd1ac8 | 236 B | 打开设备 + mmap 寄存器 → 返回 fd |
| `jpeg_init` | 0xd1c48 | 24 B | 初始化（薄包装） |
| **`jpeg_encoder`** | **0xd1cc8** | **76 B** | **编码：吃 1 个参数（任务结构体指针）** |
| `jpeg_deInit` | 0xd1c60 | 24 B | 反初始化 |
| `jpeg_close` | 0xd1bb4 | 148 B | 关闭 |
| `jpeg_decoder` / `jpeg_do_decoder` | — | — | 解码方向（本次不需要） |
| `jpeg_set_yuv_stream` / `jpeg_parsing_Jpeg_Header` / `writeJpegTopReg` | — | — | 内部/半公开 |

`jpeg_encoder` 的反汇编（本机 capstone）：

```
0xd1cc8: push {fp, lr}
0xd1cd0: sub  sp, sp, #0x10
0xd1cd4: str  r0, [fp, #-0x10]      ← 只保存 1 个参数
0xd1cdc: bl   #0x1a9f8               ← 第一次尝试
0xd1ce4: cmp  r3, #0
0xd1cec: bne  #0xd1d04               ← 非 0 直接返回
0xd1cf4: bl   #0x18a3c               ← 返回 0 时走第二条路
```

所以签名是 **`int jpeg_encoder(void *task)`**；内部两个分支对应"编码"与"YUV 流"两种模式
（对应【文档】里的 `jpeg_do_encoder` / `jpeg_set_yuv_stream`）。

### A3. 可复用代码 / 头文件？【文档】

**没有现成头文件**，但 `nx300m-mod` 已经把 HAL 层的结构体布局逆出来了（见 `docs/HARDWARE.md`）：

调用方任务结构体 `sJpegOp`（32-bit ARM ABI）：

| 偏移 | 字段 |
|---|---|
| +0x00 / +0x04 | width / height |
| +0x08 / +0x0c | Y even / odd 地址 |
| +0x10 / +0x14 | 第二分量组 even / odd（可含交织 CbCr）|
| +0x18 / +0x1c | 第三分量组 even / odd（部分 pack 下为 0）|
| +0x20 / +0x24 | Y / chroma 的地址 delta |
| +0x28 | JPEG 输出缓冲地址 |
| +0x2c | YCC type |
| +0x30 | 实际输出字节数（调用前清零）|
| +0x34 / +0x38 | pack type / quality enum |
| +0x3c | timeout（原厂写 2000）|

`libudd` 内部请求结构体：

| 偏移 | 字段 |
|---|---|
| +0x10 / +0x14 | width / height |
| +0x18 | 输出长度 |
| +0x1c .. +0x30 | 六个源地址 |
| +0x34 / +0x38 | delta |
| +0x3c | 输出地址 |
| +0x40 | timeout |
| +0x44 | 16-bit 容量字段 = `(capacity >> 10) - 4` |
| +0x48 | 错误结果 |

ioctl 序列【文档】：`0xc0086a07`（等待完成，参数为 timeout）、
完成后读寄存器 **`0x6bc`** 取实际长度、`0x80046a09` 读错误状态。
寄存器读写：`0xc00c6a08` 取 base reg 信息 + `mmap`（`jpeg_openRegBase`）。

### A4. 单帧 800×480 的实测耗时【实测 / 本次软编】

走 loopback 打 `/api/v1/liveview/jpeg`（排除 WiFi），20 帧一组、3 轮：

| scale | 分辨率 | 每帧耗时 | 折算串行 fps |
|---|---|---|---|
| 1 | 800×480 | **42–61 ms**（均 49）| ~20 |
| 2 | 400×240 | **51–61 ms**（均 57）| ~17 |
| 3 | 266×160 | **31–45 ms**（均 36）| ~27 |

> 抖动 ±10 ms 来自相机自身 `di-camera-app-nx300` 常驻 99% CPU。
> 硬编耗时**【未知】**——没有可用的 ARM 反汇编器/探针环境，本次未真正跑硬件编码。

---

## 2. B. 接口约束

### B5. 输入格式【文档 + 实测】

- `libudd` 请求要的是**分量的 even/odd 两组地址**，即 planar 布局：
  Y（even/odd 行）+ 两组色度（even/odd）。
- `sJpegOp` 的 pack type 决定 planar 还是"连续 Y + 交织 CbCr"。
- 你现在手上是 **NV12**（Y 连续 + 交织 UV），OSD 是 **RGBA**。
  → 合成必须在某个地方先转成 libudd 认的布局。

### B6. 输出是不是标准 JPEG？【文档】

是。原厂 `EncodeJfif` 在调用后会检查 `mybuf.size > 0` 并做 EOI 检查，
输出可直接塞进 multipart MJPEG。

### B7. 4:4:4 / 灰度 / 4:2:2？【文档 —— 这条对 OSD 很关键】

> **HAL 把 YCC type 0 配成 4:2:2，非 0 配成 4:2:0。**

- **4:2:2 可用**（YCC type 0）→ 色度水平方向只减半，垂直方向全采样，
  对 8–10 px 的小字**比 4:2:0 好很多**。
- 4:4:4 和灰度：**没有证据**，【未知】。
- 补充一个容易忽略的点：**即使是 4:2:0，亮度 Y 仍是全分辨率**，
  白色/灰色 OSD 文字不会被糊掉，只有彩色元素的边缘会掉色度。
  所以"4:2:0 会让文字发糊"这个担心，对单色文字并不成立。

### B8. 分辨率/对齐【文档 + 实测】

800×480 两轴都是 16 的倍数 ✓。`sJpegOp` 的 timeout 写 2000 ms 说明原厂认为单帧可能很慢。

---

## 3. C. 工程可行性

### C9. 需要多少 DMA / 连续内存【推断】

- 源数据 800×480 NV12 = **576 KB**；输出 JPEG q70 实测 **33 KB**。
- 但硬编要求**物理连续**缓冲，且 `libudd` 自己会去开 `/dev/d4_bma` 分配 → 必须走它的 BMA 接口。
- 实机 **`MemFree` 只剩 9.8 MB**（比 handoff 里记的 13.5 MB 更紧）。
  一两个 576 KB 缓冲理论上放得下，但 BMA 是独立池，能否分配成功**【未知】**。

### C10. 阻塞还是异步【文档】

阻塞：ioctl `0xc0086a07` 带 timeout 等待完成，然后读寄存器 0x6bc。
调用期间**不一定锁整个 SoC**，但会把这次 JPEG 任务占满。

### C11. 能否与相机原厂拍照并发？【推断 —— 高风险】

同一个 `/dev/d4_jpeg`。原厂拍照走 `libsif → DscJfifHal::Encode → libudd`。
**两个进程同时开同一个设备节点，行为未知**，最坏情况是拍照失败或双方超时。
这也是我不建议在相机上做硬编实验的首要原因。

### C12. 软编 30–50 ms 够不够？【实测】

**够。** 目标 10–15 fps = 67–100 ms/帧，实测最慢的 400×240 档也只有 57 ms。

---

## 4. D. 架构选择

**同意 (a)：在 daemon 里合成。**

理由：

1. daemon 已经持有视频（`/dev/mem` 的 NV12），并且已经做完"取帧 → 编码 → 发 HTTP"闭环，
   加一步 alpha 合成只是插入一个循环。
2. OSD 在 `:8781` 那侧是通过 X11 拿的（120 块 80×40 RGBA）。daemon 只需 `XGetImage` 取一次整屏，
   或者让 `:8781` 把 OSD 块推给 daemon。
3. 不动 `:8781` 的按键注入逻辑，风险最小。
4. 合成本身成本：800×480 逐像素 YUV→RGB→混合→RGB→YUV，单核约 **15–25 ms**
   （【推断】，未实测；可以只混合变化块来省）。

---

## 5. 建议路线（按性价比）

| 优先级 | 做法 | 收益 | 风险 |
|---|---|---|---|
| **P0** | 合成 + 软编一次 | 数据量 1.5 MB/帧 → 33 KB/帧，延迟 1.5–2 s → ~100 ms | 低 |
| P1 | `osd.js` 轮询 50 ms → 200 ms | 立刻降 4 倍 CPU | 零 |
| P2 | 只传 OSD（`?overlay=1`，需重编）| 增量传输 | 低 |
| P3 | 硬件 JPEG（libudd） | 省 40–50 ms CPU/帧 | **高**：BMA 分配未知、与拍照争用、需自建任务结构体 |

**P0 是唯一现在就能做完的。** 硬编（P3）建议等 P0 上线、确认瓶颈确实在 CPU 之后再做，
而且要单独做一个不参与生产的探针程序验证 `jpeg_open` 能否在相机上成功。

---

## 6. 回答"硬编不可用"的判定依据

如果下面任意一条成立，就直接放弃硬编：

1. `jpeg_open()` 在本机返回 -1（【文档】里开发环境就出现过 `JPEG Device could not be opened.`）；
2. `/dev/d4_bma` 无法分配到 576 KB 连续区；
3. 与相机拍照同时运行时出现超时/失败；
4. 只能 4:2:0 且 OSD 彩色元素不可接受（注意：单色文字不受影响）。

---

## 7. 本次新增的事实清单（可直接引用）

```
【实测】/dev/d4_jpeg 存在，10,111，crwxrwxrwx
【实测】/dev/s5p-mfc 存在，10,252，crwxrwxrwx（视频用，与 JPEG 无关）
【实测】libudd.so.3.1 = 1,018,360 B，导出 jpeg_open/jpeg_init/jpeg_encoder/jpeg_deInit/jpeg_close
【实测】libudd 的 DT_NEEDED 只有 libm/libpthread/liblogutil/libgcc_s/libc —— 不依赖 libsif
【实测】libudd 内含 /dev/d4_jpeg、/dev/d4_jpeg_xr、/dev/d4_bma 等路径字符串
【实测】jpeg_encoder 签名 = int jpeg_encoder(void *task)，内部两个分支
【实测】软编 loopback 耗时：800×480 42–61 ms、400×240 51–61 ms、266×160 31–45 ms
【实测】MemFree 9.8 MB（MemTotal 512 MB）
【实测】q70 800×480 单帧 33,335 B
【文档】YCC type 0 = 4:2:2，非 0 = 4:2:0；硬件 4:4:4/灰度未知
【文档】ioctl 0xc0086a07（等待）/ 0x80046a09（错误）/ 0xc00c6a08（base reg + mmap）
【未知】硬编单帧耗时、BMA 分配可行性、与拍照并发行为
```
