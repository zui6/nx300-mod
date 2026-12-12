# remote/daemon

NX300 遥控 daemon（mongoose + libjpeg-turbo，跑在相机上，默认监听 `:80`）。

## 构建

需要 Zig（用它做 musl 静态交叉编译，产物不依赖相机上的 glibc）：

```powershell
$env:ZIG='D:\path\to\zig.exe'
powershell -File build-neon.ps1            # 产物 nx-daemon-ui
powershell -File build-neon.ps1 -Out nx-daemon-test
```

目标：`arm-linux-musleabi -mcpu=cortex_a9 -mfpu=neon -mfloat-abi=softfp -static -O2`。

编译时要注意的三处（脚本里已经处理）：

- `externals/libjpeg/jccolext.c` 由 `jccolor.c` `#include`，不能单独编译
- `externals/libjpeg/simd/arm/*ext-neon.c` 由各自的父文件 `#include`，不能单独编译
- `simd/arm/aarch32/jsimd_neon.S` 与 `jccolor-neon.c` / `jidctint-neon.c` / `jidctfst-neon.c` 重复定义同一批符号，只编 C 的 NEON 实现；`jsimd_stub.c` 与真实调度器 `aarch32/jsimd.c` 也冲突，不能带

## 模块

| 文件 | 作用 |
|---|---|
| `api_server.c` | HTTP 路由（参数读写、取景、OSD、按键注入等） |
| `liveview.c` / `jpeg_nv12.c` | 从 `/dev/mem` 取 LCD 视频面 NV12，可选叠 UI 层后编 JPEG |
| `ui_overlay.c` / `x11_capture.c` | 抓 X11 UI 层（直接走 X11 线协议，失败回退 xwd），预乘 alpha 混合到 NV12 |
| `screen_jpeg.c` | 整屏 / 横带抓取并编 JPEG |
| `osd.c` | 旧式 OSD 块接口（`/api/v1/osd/get`，RGBA 块） |
| `params.c` / `fields.c` / `names.c` | 相机参数读写与字段映射 |
| `command.c` / `input.c` / `lcd.c` / `led.c` / `shutter.c` / `status.c` / `nx_model.c` / `network.c` / `util.c` / `gallery.c` | 机身控制与辅助 |
| `main.c` | 入口 |
| `mongoose.c` / `mongoose.h` | 内嵌 HTTP 库（MIT） |
| `externals/libjpeg/` | libjpeg-turbo 3.0.4 源码（BSD-3-Clause），含 ARM NEON SIMD |

## 取景相关路由

| 路由 | 说明 |
|---|---|
| `GET /api/v1/liveview/get`、`get_low` | 原始 NV12（800×480 / 低清） |
| `GET /api/v1/liveview/raw?scale=` | 降采样 NV12，不编码 |
| `GET /api/v1/liveview/jpeg?q=&scale=&rng=&ui=` | JPEG；`ui=1` 时把相机 UI 层合进画面 |
| `GET /api/v1/liveview/uijpeg?q=&scale=&ui_ms=&refresh=` | 同上且总是合成；`refresh=1` 强制重抓 UI，`ui_ms` 是 UI 层重抓的最小间隔（daemon 内下限 150 ms） |

`ui_ms` 的意义：抓屏很贵（X11 协议约几十毫秒，xwd 回退要几百毫秒），UI 层缓存按这个间隔刷新；直方图、曝光读数这类会自己变的 UI 元素靠它跟进，按键/触摸注入后 daemon 会主动 `ui_overlay_invalidate()`。

合成细节见 [../../docs/osd-composite.md](../../docs/osd-composite.md)。
