# OSD 走 JPEG：服务端合成方案

## 问题

现在网页遥控的取景是两路数据在浏览器里叠出来的：

- 画面：`mjpeg_proxy :8081` → daemon `:80` 的 `/api/v1/liveview/jpeg`（纯视频）
- OSD：网页 JS 每 100 ms `POST /api/v1/osd/get`，把变化的 80×40 **RGBA 块**拉回来，在 `<canvas>` 上逐块 `putImageData`

全屏变化时一帧 OSD 就是 1.5 MB 原始 RGBA，再加上相机端要抓 X11、算块哈希、同时跑 JPEG 推流 —— 单核、5–9 MB 空闲内存的相机扛不住，结果就是 **OSD 延迟大、整体卡顿**。

原版 nx300m-mod 的做法是 `overlay=0`：**服务端把 X11 UI 层合成进视频帧，再出一次 JPEG**，一路流里画面和菜单同帧。

## 方案

daemon 侧合成（`remote/daemon/ui_overlay.c` + `liveview.c`）：

1. `liveview_get()` 从 `/dev/mem` 的 LCD 视频面拿当前 NV12 帧
2. `frame_with_ui()` 把帧**拷贝**到常驻缓冲（绝不能直接改 `s_nv12_mem`，那是相机正在扫描输出的缓冲）
3. `ui_overlay_prepare(ui_ms)`：UI 层缓存过期才重抓（抓屏贵），间隔下限 150 ms
4. `ui_overlay_blend()`：按**预乘 alpha** 把 UI 层合到 NV12 上
   - 亮度逐像素 `Y = ui_y + video * (255 - a) / 255`
   - 色度每 2×2 只做一次，用块内平均 alpha，避免边缘偏色
   - 用行可见性标记跳过整行没 UI 的行
5. `jpeg_nv12_encode()` 一次编码输出

UI 层抓取（`ui_overlay.c` + `x11_capture.c`）：

- 首选 `x11_capture.c`：**直接说 X11 线协议**（进程内 `GetImage`，不走 libX11，相机上没有 `.Xauthority`）
- 失败回退 `screen_capture_rgba()`（起 `xwd` 子进程解析 XWD，几百毫秒）
- X server 不给 alpha 时回退到亮度阈值（`r+g+b > 90` 视为 UI）

推流侧（`remote/tools/camera/mjpeg_proxy.c`）新增三个可选参数：

```text
mjpeg_proxy <端口> [scale] [q] [fps] [daemon端口] [ui] [ui_ms]
mjpeg_proxy 8083 1 70 0 8082 1 1000
```

`ui=1` 时改抓 `/api/v1/liveview/uijpeg` 并带上 `ui_ms`；客户端连上时强制 `refresh=1` 一次。代理本身仍然只服务一个客户端（后来者踢掉旧的）、64 KB 发送缓冲。

## 内存预算（必须先算）

| 项 | 大小 |
|---|---|
| 合成帧副本（800×480 NV12） | 576 KB |
| UI 层亮度 `s_y` | 384 KB |
| UI 层色度 `s_uv` | 192 KB |
| UI 层 alpha `s_a` | 384 KB |
| 抓屏 RGBA（瞬时，用完即释放） | 1.5 MB |
| JPEG 输出缓冲 | ~50 KB |

峰值约 **3 MB**，常驻约 1.5 MB。相机空闲内存只有 5–9 MB，所以：

- 只在**实验端口**起新实例，不替换稳定的生产 daemon
- 同时只允许 **1 个观看端**
- 上机前确认空闲内存，全程有人盯着，随时能拔电

## 上机步骤

1. 部署二进制到 SD（`pipe.py deploy` 会自动留 `.bak`）：
   - `remote/daemon/build-neon.ps1` 的产物 `nx-daemon-ui` → `/mnt/mmc/nx-t-ui/nx-daemon-ui`
   - `remote/tools/camera/mjpeg_proxy.c` 的产物 → `/mnt/mmc/nx-t-ui/mjpeg_proxy-ui`
2. 起实验实例（**不碰** `:80` 的生产 daemon 和 `:8081` 的现有代理）：
   ```sh
   /mnt/mmc/nx-t-ui/nx-daemon-ui --listen 0.0.0.0:8082 &      # 若 daemon 支持 --listen
   /mnt/mmc/nx-t-ui/mjpeg_proxy-ui 8083 1 70 0 8082 1 1000 &
   ```
3. 单帧验证：`curl -s -o /tmp/ui.jpg "http://127.0.0.1:8082/api/v1/liveview/uijpeg?q=70&scale=1&ui_ms=1000&refresh=1"`，确认 OSD 在画面上、位置正确
4. 浏览器打开 `http://<相机IP>:8083/`，确认是带菜单的连续画面
5. 记录前后 `free -m` 与 daemon 的 CPU 时间
6. 正常后：把网页 UI 的取景 `<img>` 指到 `:8083`，并停掉 `osd.js` 的 RGBA 轮询

## 回滚

停掉 8082 / 8083 两个实验进程，网页 UI 指回 `:8081` 即可。生产 daemon 与现有代理都没被改动。

## 已知限制

- UI 判定依赖 X11 层的 alpha；没有 alpha 时退化为亮度阈值，偏暗的 UI 元素会丢
- 抓屏成本决定 OSD 刷新率：`ui_ms` 最小 150 ms，xwd 回退路径下实际只能 1–2 秒一次
- 合成是 CPU 软编（libjpeg-turbo NEON），单帧 800×480 约 42–61 ms；不做硬件 JPEG（`/dev/d4_jpeg` 与拍照争用、BMA 分配未知）
