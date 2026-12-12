# NX300 OSD/取景 移植 —— 移交说明

> 交接时间：2026-12-11
> 背景：用户决定改用上游 nx300m-mod 的新版本（OSD 已并入 JPEG 流），
> 本文档记录本轮工作的**可复用成果**与**已验证结论**，供接手者参考。

---

## 0. 一句话

**「重编 daemon」这个卡了很久的硬坎已经解开了** —— 卡点不是玄学，是 `params.h` 缺字段导致源码根本编译不过。
现在 daemon 能完整编出 ARM 静态二进制（2,286,184 B），构建管线可复现。

---

## 1. 最重要的成果：daemon 构建管线已打通

### 1.1 真正的卡点（原 RESUME.md 记为「未定位的累计差异」）

```
daemon/api_server.c:402   cp.af_x, cp.af_y
daemon/params.h           struct cam_params 里没有 af_x / af_y   → 编译错误
```

**根因**：`docs/nx300-params-reverse-engineering.md` 第 538/607 行已定论 ——
**对焦框由显示控制器硬件直接画，不在任何可读缓冲里，拿不到**。
所以这两个字段只能恒为 -1，但 `api_server.c` 已经引用了它们，`params.h` 没跟上。

**修法**（已落地）：
- `params.h`：`struct cam_params` 补 `int af_x; int af_y;`
- `params.c`：`params_read()` 里 `p->af_x = p->af_y = -1;`

### 1.2 第二个坑：libjpeg 静态库

daemon 是**静态链接**的（`ldd` 报 `not a dynamic executable`），
所以不能用相机上的 `libjpeg.so.8`，必须自带静态库。

已从 libjpeg-turbo **2.1.5.1** 源码编出 `libjpeg.a`（1,618,652 B）。
三个容易踩的点：

| 坑 | 现象 | 修法 |
|---|---|---|
| `WITH_SIMD` | 定义成 `0` 也会让 `jcsample.c`/`jccolor.c` 引用 `jsimd_*`，链接报 undefined | **不要定义 WITH_SIMD**；另外把官方 `jsimd_none.c` 编进库做兜底 |
| `jpeg_mem_dest` 不存在 | 编译报未声明 | `jconfig.h` 里必须 `#define MEM_SRCDST_SUPPORTED 1` |
| 缺宏 | `FALLTHROUGH` / `PACKAGE_NAME` / `VERSION` / `JCOPYRIGHT_SHORT` 未定义 | 手写 `jconfigint.h`、`jversion.h` 补上 |

`jconfig.h` 关键内容：
```c
#define JPEG_LIB_VERSION 62
#define C_ARITH_CODING_SUPPORTED 1
#define D_ARITH_CODING_SUPPORTED 1
#define MEM_SRCDST_SUPPORTED 1
#define BITS_IN_JSAMPLE 8
#define INLINE inline __attribute__((always_inline))
```

### 1.3 完整构建命令（可复现）

工具链：`D:\AndroidSdk\zig\zig-windows-x86_64-0.13.0\zig.exe`

```bash
ZIG="D:/AndroidSdk/zig/zig-windows-x86_64-0.13.0/zig.exe"

# ---- 1) libjpeg 静态库 ----
cd tmp/jpegsrc
SRCS="jcapimin jcapistd jcarith jccoefct jccolor jcdctmgr jchuff jcicc jcinit \
jcmainct jcmarker jcmaster jcomapi jcparam jcphuff jcprepct jcsample jctrans \
jdapimin jdapistd jdarith jdatadst jdatasrc jdcoefct jdcolor jddctmgr jdhuff \
jdicc jdinput jdmainct jdmarker jdmaster jdmerge jdpostct jdsample jdtrans \
jerror jfdctflt jfdctfst jfdctint jidctflt jidctfst jidctint jidctred \
jmemmgr jmemnobs jquant1 jquant2 jutils jaricom jsimd_none"
for f in $SRCS; do
  "$ZIG" cc -target arm-linux-musleabihf -mcpu=cortex_a9 -O2 -I . -c $f.c -o $f.o
done
rm -f ../build/libjpeg.a
"$ZIG" ar rcs ../build/libjpeg.a *.o

# ---- 2) daemon 各源文件 ----
cd ../..                      # 回到仓库根
for f in api_server command fields gallery input jpeg_nv12 lcd led liveview \
         main names network nx_model osd params screen_jpeg shutter status \
         ui_overlay util x11_capture; do
  "$ZIG" cc -target arm-linux-musleabihf -mcpu=cortex_a9 -O2 \
    -I tmp/btree -I tmp/jpegsrc -c tmp/btree/$f.c -o tmp/build/$f.o
done
"$ZIG" cc -target arm-linux-musleabihf -mcpu=cortex_a9 -O2 -I tmp/btree -c \
  tmp/btree/mongoose.c -o tmp/build/mongoose.o

# ---- 3) 链接 ----
cd tmp/build
"$ZIG" cc -target arm-linux-musleabihf -mcpu=cortex_a9 -O2 -static \
  -o daemon-ui api_server.o command.o fields.o gallery.o input.o jpeg_nv12.o \
  lcd.o led.o liveview.o main.o mongoose.o names.o network.o nx_model.o osd.o \
  params.o screen_jpeg.o shutter.o status.o ui_overlay.o util.o x11_capture.o \
  libjpeg.a
```

⚠️ `zig cc -c` **一次只能编一个文件**，传多个源文件只会产出第一个 `.o`，必须循环。

产物：`tmp/build/daemon-ui`（ARM 32-bit 静态 ELF，2,286,184 B，未上机验证）

### 1.4 源码树位置

| 路径 | 内容 |
|---|---|
| `tmp/nx300remote/` | 用户仓库 `zui6/nx300-remote` 的完整副本（本轮改动都在这里） |
| `tmp/daemon/` | 上游 `mewlips/nx-remote-controller-mod` 的 daemon 文件（main.c/osd.c/network.c/util.c… 仓库里缺的那些） |
| `tmp/btree/` | 上面两者合并后的完整构建树（含 `version.h`） |
| `tmp/jpegsrc/` | libjpeg-turbo 2.1.5.1 源码 + 手写的 `jconfig.h`/`jconfigint.h`/`jversion.h` |
| `tmp/mg/` | mongoose 6.18 |
| `tmp/build/` | 所有 `.o`、`libjpeg.a`、`daemon-ui` |

`version.h` 是 build.sh 自动生成的，内容：
```c
#define VERSION "0.5.0"
```

---

## 2. X11 抓屏：不用 libX11 也能 53ms 抓到

### 2.1 为什么需要

原实现抓 UI 层是 `popen("chroot ... xwd -root -silent")`：
每次 fork+exec、经管道搬 1.5MB。**实测 300ms/次（10 次 3 秒）**，最多 3fps。

### 2.2 做法：直接说 X11 线协议

`daemon/x11_capture.c`（282 行，零依赖）：
连 `/tmp/.X11-unix/X0` → 12 字节握手 → 解析 setup reply → 一个 GetImage 请求。

**实测 53.1ms/次**（20 次 1063ms），比 xwd 快 5.6 倍。

前提：相机 X server **没有 `.Xauthority`**（已确认 `/root/.Xauthority` 不存在），认证为空。

### 2.3 这台 X server 的 setup reply 是非标准的

标准布局里 vendor_len 在 offset 8、vendor 在 26；
**这台机器 vendor_len 在 24、vendor 在 40、screen 头在 116**，比标准多十几字节。

所以 `x11_open()` 的解析写成「先按标准偏移试 → 校验不过就扫描」：
判据是 40 字节块里 root≠0、宽高在 16..4096、depth 1..32、n_depths 1..16。
实测能稳定命中 116。

### 2.4 实测到的 X 参数

```
root window = 0x49
480 x 800，root_depth = 24（但第 4 字节确实有 alpha）
```

抓下来的帧和 `xwd` 的基准图**逐像素一致**，颜色正确。
alpha 分布：**83.4% 全透明 / 10% 不透明** —— 与 mod 那边测到的 83.5%/10% 吻合，
说明 root_depth=24 但像素第 4 字节是可用的 alpha。

旋转：根窗口 480×800 竖屏 → 800×480 横屏，`out[y][x] = in[x][W-1-y]`（等同原 `rot=2`）。

---

## 3. OSD 延迟的根因（已定量）

| 场景 | 耗时 | 数据量 |
|---|---|---|
| OSD 稳态（画面无变化） | 30–50 ms | 12 字节 |
| OSD 全量（120 块全变） | **1670 ms** | **1,536,972 字节** |
| 普通接口 `/api/v1/health` | 70–160 ms | 几百字节 |

瓶颈是**未压缩 RGBA 的传输量**，不是抓屏、不是编解码：

- 原始 RGBA 800×480×4 = **1.5 MB**
- 同样画面 JPEG（`?scale=1&q=70`）= **26,003 字节**
- **差 30 倍以上**

这正是上游新版「OSD 也走 JPEG」能解决问题的原因 —— 方向是对的。

---

## 4. 三个已验证的死路（别重走）

### 4.1 `/dev/fb0` 不是 UI 层

- `/dev/fb0` 存在，480×800 / 32bpp / stride 1920，看起来完美
- 但读出来的**不是图像**：第 20 行是递增的 16 位序列（像计数器），
  8 种字节序×旋转组合全部渲染不出可读文字
- 帧间变化只有 **2.2%（4308/192000 字节）**，说明它是某种结构化缓冲，不是扫描输出的画面

**结论：别指望读 fb0 拿 UI 层。**

### 4.2 相机进程级 CPU 计数是坏的

- `top -b -n 1` 首采样把「自启动累计 CPU 时间 ÷ 运行时长」当 %CPU，连 `top` 自己都显示 99.9%
- 铁证：`uptime` 219s，而 `di-camera-app` 的 `TIME+` = 61:29（3690s）—— 单核不可能跑出 16 倍物理时间
- 校准：`yes` 满跑 10.13s，`utime` 涨 30823 tick；按 HZ=100 应约 1013 → **膨胀约 30 倍**
- **系统级 `/proc/stat` 是准的**（总 tick 21797 ≈ uptime 219.8s × 100Hz）

正确用法：进程级只能用「同区间增量做相对归因」，绝对值不可信。

真实归因（10s 增量 ÷ 膨胀因子 32.7）：

| 进程 | 占单核 |
|---|---|
| di-camera-app-nx300 | ~75% |
| nx-remote-controller | ~13% |
| 其余 | ~12% |

**相机本体已吃掉约 3/4 单核，mod 只剩约 1/4 余量。** 这是所有方案的前提约束。

### 4.3 OSD 轮询的 CPU 代价

| 场景 | idle | usr |
|---|---|---|
| 无 OSD 请求 | 22.3% | 15.3% |
| 持续 OSD 请求 | **3.7%** | **29.4%** |

**OSD 轮询约吃掉 19% CPU，几乎用光 mod 的余量** —— 这就是「OSD 一开就卡」的机制性原因。

---

## 5. 本轮改动的代码（可能已被上游新版取代）

### 5.1 `daemon/ui_overlay.c`（重写，365 行）

旧实现用亮度阈值猜 UI：
```c
mask[i] = (r+g+b > 90) ? 1 : 0;   // 不透明黑底菜单会被判成透明
```
→ 画面从菜单里透出来，和原机屏幕不符。

新实现按 **premultiplied alpha** 合成：
```c
out = ui_premult + video * (255 - alpha) / 255
```
- alpha=0 露视频，alpha=255 的黑底如实盖住，抗锯齿边缘自然过渡
- 刷新时**只转一次 YUV**，之后每帧只剩乘加
- `s_row[]` 行有效位，整行跳过
- alpha 全 0 时自动退回亮度判定兜底
- **色度必须按「围绕 128 的偏移」混合**（`blend_chroma()`）——
  早期版本当绝对值相加，红色会溢出成 255

### 5.2 其余改动

| 文件 | 改动 |
|---|---|
| `screen_jpeg.c/.h` | 新增 `screen_capture_rgba()`（`capture_impl(rot, channels, ...)`，channels=4 时保留 alpha） |
| `liveview.c/.h` | `frame_with_ui()` 复制一份再合（**绝不能改 `s_nv12_mem`**，那是相机扫描输出缓冲）；`with_ui` 参数透传 |
| `api_server.c` | `/api/v1/liveview/jpeg?ui=1`、新增 `/uijpeg`、按键/触摸/对焦注入后 `ui_overlay_invalidate()` |
| `params.h/.c` | 补 `af_x/af_y`（= -1）—— **这条是解掉编译卡点的关键，务必保留** |
| `tools/camera/mjpeg_proxy.c` | 默认请求 `ui=1`，`?ui=0` 看纯净画面（已编译，881,908 B） |

### 5.3 离线验证

`tmp/test_overlay.c` + 假 `screen_capture_rgba`，在纯灰 NV12 上叠不透明红块/半透明红块/透明区：

| 检查项 | 结果 |
|---|---|
| 不透明红块 Y | 76（期望 76）✅ |
| 半透明红块 Y | 102（期望 102）✅ |
| 全透明区 | 128 未变 ✅ |
| 色度 | Cb=106 / Cr=192（与手算一致）✅ |
| 改动像素数 | 128（正好两个 8×8 块，无越界）✅ |

编译运行：
```bash
zig cc -O1 -I tmp/btree -o tmp/build/test_overlay.exe tmp/test_overlay.c tmp/btree/ui_overlay.c
./tmp/build/test_overlay.exe
```

---

## 6. 上机须知（沿用原 RESUME 的规矩）

1. **现用 daemon 是 `nx-remote-controller-daemon.bak3`（2,456,868 B），别覆盖**
   - 新编的 `daemon-ui` **从未上机运行过**，只验证了编译和链接
2. FTP/上传**必须先 kill 目标进程再覆盖**，否则 `Text file busy`，上传静默失败
3. 后台进程用 `setsid ... < /dev/null &`，`nohup` 不够（telnet 一断就死）
4. 相机 `/var/run` 是 tmpfs，**重启即清**；LUT 注入等内存态重启后要重新 apply
5. 写卡后主动 `sync` —— 之前换电池时卡在脏状态断电，exFAT 目录表坏过 859 个条目

---

## 7. 如果新方案还要动 daemon，建议顺序

1. 先确认上游新版的 OSD-JPEG 实现是否已覆盖需求（可能完全不需要本轮的 ui_overlay）
2. 若要保留 `ui=1` 能力：直接用 `tmp/btree` 构建，**务必带上 `params.h` 的 af_x/af_y 修复**
3. 若要实时抓 UI：用 `x11_capture.c`（53ms），不要用 xwd（300ms）
4. 上机前先在相机上跑一个不参与生产的探针（`tmp/build/x11test` 就是这个用途，
   监听 8091，`/info` `/bench` `/` 三个接口），确认 X11 抓屏在目标固件上仍可用

---

## 8. 遗留/未验证

- [ ] `daemon-ui` 未上机运行，运行时行为（尤其 mongoose 发大包、X11 长连接）未验证
- [ ] 周期性刷新间隔 `UI_OVERLAY_MIN_INTERVAL_MS = 150`（约 6.7Hz）未在真机调优
      —— 53ms 抓屏 + 40ms 编码 + 10ms 合成 ≈ 103ms/帧，单核上偏重
- [ ] `mjpeg_proxy` 的 `ui=1` 改动未与新 daemon 联调
- [ ] 相机防火墙仍未对 PC 放行，`tools/pull_file.py` 不可用
      （本轮靠自建 `fbserve` / `x11test` 走 HTTP 取数据绕过）
