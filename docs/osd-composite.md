# 取景里的相机 UI：单独出图 + 浏览器合成

## 问题

现在网页遥控的取景是两路数据在浏览器里叠出来的：

- 画面：`mjpeg_proxy :8081` → daemon `:80` 的 `/api/v1/liveview/jpeg`（纯视频）
- OSD：网页 JS 每 100 ms `POST /api/v1/osd/get`，把变化的 80×40 **RGBA 块**拉回来，在 `<canvas>` 上逐块 `putImageData`

全屏变化时一帧 OSD 就是 1.5 MB 原始 RGBA，再加上相机端要抓 X11、算块哈希、同时跑 JPEG 推流 —— 单核、5–9 MB 空闲内存的相机扛不住，结果就是 **OSD 延迟大、整体卡顿**。

原版 nx300m-mod 的做法是 `overlay=0`：**服务端把 X11 UI 层合成进视频帧，再出一次 JPEG**，一路流里画面和菜单同帧。

## 现行方案：视频流不带 UI，UI 单独出图，浏览器合成

实测把瓶颈钉死了：**不是 CPU，是每帧响应的字节数**。相机网络栈在单核被 di-camera-app 抢占下只有
500~700 KB/s（loopback 传 576 KB 要 1.23 s）；daemon 自己记账，带 UI 的整帧请求 45~50 ms、纯视频 35 ms，
只差 12 ms，可帧间隔差了 45 ms —— 差在传输。带 UI 的帧 49.5 KB、纯视频 31 KB，于是 9.7 fps 对 16.7 fps。
降 JPEG 质量方向对但不成比例（q=50 实测帧 36 KB → 11.4 fps）。

所以改成：**视频走纯视频流，UI 作为两层单独发，只在 UI 变了时才重取**，浏览器用 CSS 混合模式合成。

daemon 侧（`:8082`）接口：

| 接口 | 内容 |
|---|---|
| `/api/v1/liveview/ui_ver` | 纯文本版本号（`ui_overlay_version()`，`invalidate()` 时 +1） |
| `/api/v1/liveview/ui_pair` | 现行网页使用的合并响应：RGB JPEG + 无损 PackBits alpha |
| `/api/v1/liveview/ui_rgb` | 预乘 UI 叠在黑底上的 JPEG（单图调试用） |
| `/api/v1/liveview/ui_mask` | `255 - alpha` 的灰度 JPEG（旧路径/调试用） |

`ui_pair` 的二进制头为 `"NXP1" | jpeg_len:u32le | alpha_rle_len:u32le | width:u16le | height:u16le`，
后面直接跟 JPEG 和 PackBits alpha。PackBits 用 `0..127` 表示字面量、`128..255` 表示重复段；
alpha 通常是长串的 0/255，所以 384000 字节的 alpha 实测只压到 17~19 KB，而且**完全无损**。
这比再编一张灰度 JPEG 更快、更小，也省掉一次网络往返。

两张图层都带 `ui_ms`（多久允许重抓一次屏）和 `q`（10~95，默认 80）；`refresh=1` 会强制 invalidate，
避免快速连续输入时撞上 150 ms 抓屏下限而拿到旧 UI。为了能直接出「UI 叠黑底」这张图，
`ui_overlay.c` 的缓存改成 **Y 和 UV 连在一块**——它本身就是一张 NV12，交给 `jpeg_nv12_encode()` 就行；
`ui_overlay_get_nv12()` 把这张 NV12 和 alpha 一起交出去。

浏览器侧（`webroot/js/viewfinder.js` 的 `startUiOverlay()`）：

```css
mask  mix-blend-mode: multiply      /* 视频按 (1-alpha) 压暗 */
rgb   mix-blend-mode: plus-lighter  /* 再把预乘 UI 加上去 */
```

`out = ui + video*(255-a)/255`，和服务端合成逐像素一致；`plus-lighter` 不支持时退回 `screen`（中间调偏亮一点）。
容器加 `isolation:isolate`，保证混合的底是画面而不是页面背景。

刷新时机（UI 是静态的，不该每帧重发）：

- **探活**：先 `GET ui_ver`，通了才启用；不通就什么都不改，OSD 轮询照旧扛 UI
- **版本**：每 500 ms 轮询 `ui_ver`，变了就重取
- **输入**：按键 / 触摸走的是 `:80` 的 daemon，`:8082` 看不到，所以页面自己盯着
  `/api/v1/input/inject?...` 请求（`inject_keep_alive` 不算，那是 25 s 心跳），最后一次输入**完成后 40 ms**
  强制重取（只留相机重绘的短暂时间，不再固定等 300 ms）
- **兜底**：每 2 s 重取一次，相机自己变的读数（直方图、曝光）才跟得上

`ui_pair` 一次抓屏、一次响应同时给出 RGB 和 alpha，天然保证两层来自同一帧。浏览器把 alpha 解成
`ImageData` 画到 mask canvas，再和 RGB 一起显示，不会出现「RGB 先到、mask 还没到」的一帧错位。
请求忙时如果又来输入，会记下 pending，当前响应结束后立刻补一次，不会丢掉快速连按。

实测（NX300 1.45，2026-12-12）：`:8081` 纯视频 `scale=1` **15~22 fps**（负载不同会有波动），对照带 UI 的合成流 9.7 fps。
抓屏本身约 150 ms（其中转置 108 ms）。输入后的旧路径是「固定等 300 ms + RGB 请求 + mask 请求」，
同一画面实测旧路径约 0.66~0.81 s；现行 `ui_pair` 路径约 0.36~0.67 s（随相机当前负载波动），
至少去掉固定的 300 ms 等待，菜单响应大约快一倍，且 alpha 无损、画质不变。

## 旧方案：服务端合成（`:8083`）

网页已经不用这条流了（每帧多 18 KB，帧率就是被这点字节数除下来的），但 daemon 和 `mjpeg_proxy-ui` 都还留着，
需要一路「画面和菜单同帧」的流时可以直接用。

daemon 侧合成（`remote/daemon/ui_overlay.c` + `jpeg_nv12.c` + `liveview.c`）：

1. `liveview_get()` 从 `/dev/mem` 的 LCD 视频面拿当前 NV12 帧
2. `ui_overlay_prepare(ui_ms)`：UI 层缓存过期才重抓（抓屏贵），间隔下限 150 ms；被 `invalidate()` 标记过（注入按键、客户端带 `refresh=1`）就立刻重抓
3. `jpeg_nv12_encode_ui()` 一次做完：
   - `fill_planes()` 把 NV12 拆成 Y / Cb / Cr 平面（编码本来就要拆）
   - `ui_overlay_blend_planar()` 按**预乘 alpha** 把 UI 层合到平面上
     - 亮度逐像素 `Y = ui_y + video * (255 - a) / 255`
     - 色度每 2×2 只做一次，用块内平均 alpha，避免边缘偏色；单独一趟扫
     - 用行可见性标记跳过整行没 UI 的行
   - `encode_planes()` 编码输出

**没有帧拷贝**：UI 直接合进编码用的平面，省掉一次 576 KB 的 memcpy（每帧约 8 ms）。
代价是 UI 路径只支持 `scale=1`（平面要和 UI 缓存同尺寸）；`uijpeg` 的 `scale` 参数因此被忽略。

### UI 层抓取：按行流式 + 按块转置，不留整屏缓冲

`x11_capture.c` **直接说 X11 线协议**（进程内 `GetImage`，不走 libX11，相机上没有 `.Xauthority`），并且**按行流式**读：每读一行之前先问调用方「这一行放哪」，直接读进调用方的缓冲，**不再有整屏 RGBA 缓冲，也不再有旋转副本**。

- 根窗口是 480×800 竖屏，画面是 800×480：`out(x, y) = in(行 = x, 列 = 479 - y)`
- 转换按块转置：先攒 16 行输入（`TILE_ROWS`，都在 L1/L2 里），再一次把同一输出行的 16 个像素连续写出去，落在同一条 cache line 上。块大小可用 `NX_TILE_ROWS` 调（2–64，默认 16）
- **不再回退 xwd**：xwd 路径要先攒整屏 RGB（1.5 MB）再旋转出第二份，峰值会顶到 OOM
- setup reply 按标准偏移解析（vendor 长度在 24、format 列表在 `40 + pad(vendor)`、之后才是 screen）；标准位置对不上才扫描「像 screen 头」的 40 字节块
- **image-byte-order 在偏移 30**（旧代码读 16，读到的是 resource-id-mask 的字节，通道顺序会整体反）。本机是 LSBFirst，内存里是 **B,G,R,X**

### alpha 怎么用

合成按预乘 over：`out = ui + video * (255 - a) / 255`，缓存里存的是已乘 alpha 的 Y / UV。

- 相机 X 根窗口 depth=24，每像素第 4 字节可能是填充字节
- 第 4 字节**全 0 或全 0xff 一律视为不可用**，退回亮度阈值（`r+g+b > 90` 视为 UI，UI 层里视频区域是纯黑）
- 只有 alpha 真的有变化才按 alpha 合成 —— 否则「整屏不透明」会被当成「整屏都是 UI」，黑底菜单会连视频一起盖掉

推流侧（`remote/tools/camera/mjpeg_proxy.c`）新增三个可选参数：

```text
mjpeg_proxy <端口> [scale] [q] [fps] [daemon端口] [ui] [ui_ms]
mjpeg_proxy 8083 1 70 0 8082 1 2000
```

`ui=1` 时改抓 `/api/v1/liveview/uijpeg` 并带上 `ui_ms`；客户端连上时强制 `refresh=1` 一次。代理本身只服务一个客户端（已有连接时新连接排队，不踢旧连接）、64 KB 发送缓冲。

## 内存预算

| 项 | 大小 |
|---|---|
| UI 层亮度 `s_y` | 384 KB |
| UI 层色度 `s_uv` | 192 KB |
| UI 层 alpha `s_a` | 384 KB |
| 抓屏块缓冲（16 行 × 1920 字节） | 30 KB |
| JPEG 平面 + 输出缓冲 | ~640 KB |

daemon 侧常驻约 **1.7 MB**、峰值约 **1.9 MB**（旧实现：帧副本 + 整屏 RGBA + 旋转副本，峰值 4.5 MB）。
另外 X server 自己为 `GetImage` 回复会瞬时占 ~1.5 MB，抓完即释放。相机空闲内存 5–9 MB，所以：

- 只在**实验端口**起新实例，不替换稳定的生产 daemon
- 同时只允许 **1 个观看端**
- 上机前确认空闲内存，全程有人盯着

## 实测数据：服务端合成流 `:8083`（NX300 1.45，2026-12-12）

| 步骤 | 耗时 |
|---|---|
| X11 流式抓屏（纯读 socket） | 约 40 ms |
| 转置成 Y/UV/alpha | 80–140 ms（亮度 50–100 + 色度 20–40），每次抓屏跑一次 |
| 铺平面 + 合成 + 编码（`ui_ms` 之外每帧都跑） | 约 40 ms（黑帧 + UI）到 60 ms（真实画面 + UI） |
| MJPEG 带 UI 推流 | 10.4–11.0 fps，帧间隔中位 84 ms / p90 124 ms（`ui_ms=2000`） |

对照：纯视频 `:8081` 约 20 fps；老路径叠 20 Hz OSD 轮询约 15.5 fps 但 OSD 会滞后。

`ui_ms` 决定 UI 层重抓频率：稳态下抓屏被跳过，每帧只剩合成 + 编码。带 UI 的帧比纯视频大（56 KB vs 37 KB），
编码时间跟着涨，而编码主要卡在这台机器的内存带宽上（L2 只有 64 KB），所以降 JPEG 质量换不来多少帧率。

## 上机步骤

1. 编译：`remote/daemon/build-neon.ps1` → `nx-daemon-ui`；`remote/tools/camera/mjpeg_proxy.c` → `mjpeg_proxy-ui`
2. 传到 SD（**见下面「SD 卡的坑」：用 FTP 传到新文件名，不要覆盖已有文件**）
3. 起实验实例（**不碰** `:80` 的生产 daemon 和 `:8081` 的现有代理）：
   ```sh
   sh /mnt/mmc/nx-t-ui2/start-ui.sh        # 幂等，已在跑就跳过
   ```
   脚本内容等价于：
   ```sh
   cd /mnt/mmc/nx-t-ui2 && DISPLAY=:0 NX_HTTP_PORT=8082 setsid nohup ./nx-daemon-ui > /tmp/nx-daemon-ui.log 2>&1 &
   ```
   实例不是 autoexec 启动的，**相机重启后要手动再跑一次**；没跑时网页自动退回 `:8081` + OSD 轮询，功能不受影响。
   想开机自启的话，可以把这一行挂到 `/mnt/mmc/nx300m-mod/mfw-service-entry.sh`（autoexec.sh 会调它）——但那会改启动链，要先确认。
4. 单帧验证：`curl -s -o /tmp/ui.jpg "http://127.0.0.1:8082/api/v1/liveview/uijpeg?q=70&scale=1&refresh=1"`，确认 OSD 在画面上、位置和颜色正确；
   再取 `ui_pair`，确认二进制头是 `NXP1`，JPEG 是黑底 UI、解出的 alpha 在 UI 处为 255、视频处为 0
5. 浏览器打开 `http://<相机IP>:8781/`，确认取景画面上叠着相机 UI；点一下画面里的 MENU，确认菜单约 0.4 s 后出现
6. 网页侧（`webroot/js/`，从相机拉下来改的）：
   - `viewfinder.js` 的 `addMjpegView()` 取景 `<img>` 固定连 `:8081` 纯视频流，其上叠 mask canvas（multiply）
     和 RGB `<img>`（plus-lighter）；`startUiOverlay()` 探活 `ui_ver` 成功就 `osd.stop()` + `osd.clear()`，
     之后按「版本轮询 / 输入完成后 40 ms / 2 s 兜底」请求 `ui_pair`；`:8082` 没起（实验实例不是 autoexec 启动的）
     就什么都不改，OSD 轮询照旧扛 UI
   - `osd.js` 的 `start()` 在 `streamHasUi` 时直接返回，不再轮询；新增 `clear()` 把画布清成全透明
   - **画布不能隐藏**：点按对焦 / 双击拍照都挂在 OSD 画布上，所以只清空、不 `hide()`
   - 部署顺序：FTP 传到 `.new` → 校验 md5 → `rm` 旧文件 → `cp` 新文件 → `sync` → 再 `cp` 到
     `/tmp/nx300m-mfw/runtime/web_root/js/`（运行时目录开机从卡上重建，两个地方都要改）

## 踩过的坑

### 1) 「新进程的第一帧 JPEG 必崩」——不是内存问题

一开始把相机重启归因于合成路径的内存峰值（4.5 MB），改到 2.4 MB 后**照样重启**，而且 8 MB 空闲时也崩。最后定位到 `jpeg_nv12.c`：

```c
static unsigned char *s_out = NULL;      /* 初始为 NULL */
static void nx_dst_init(j_compress_ptr c) {
    s_dst.pub.next_output_byte = s_out;   /* NULL */
    s_dst.pub.free_in_buffer = s_out_cap; /* 0 */
}
```

libjpeg 写文件头（SOI）时是**先往 `next_output_byte` 写字节、写完才判断缓冲够不够**，于是 `s_out` 还是 NULL 的新进程会在这一字节上段错误。生产 daemon 之所以没事，只是因为它的 `s_out` 早被之前的请求分配过了。

修法：进压缩器之前先 `malloc(65536)`，失败就返回 -1。

定位方法（都留在 `remote/daemon/` 里）：

- `jpeg_only_test.c`：只编码，不抓屏不合成 → 区分「内存不够」和「编码本身有问题」
- `ui_capture_test.c`：只抓屏 + 打印内存 → 证明抓屏本身安全
- `ui_composite_test.c`：抓屏 → 转换 → 合成到黑帧 → 编码，全链路逐步打印内存

排查时让程序**前台跑、stderr 直接走 telnet**，这样即使相机崩了也能拿到崩溃前的全部输出；日志写 `/tmp`（tmpfs）的话重启就没了。

### 2) SD 卡的坑

- 这张卡的 exfat 目录里存在**同名重复目录项**，`mv -f` 覆盖已有文件后重启会退回旧内容（新建文件不受影响）
- 所以部署一律 **FTP 传到新文件名**（`ftpd -w /mnt/mmc/`，匿名可写），不覆盖、不 rename
- 验证阶段尽量**不写卡**：二进制 `wget` 到 `/tmp`、日志写 `/tmp`、产物用 `nc` 取回

## 回滚

停掉 8082 实验进程即可：网页探活 `ui_ver` 失败，取景退回 `:8081` 纯视频 + OSD 轮询。生产 daemon 与现有代理都没被改动。

## 已知限制

- 抓屏成本决定 UI 刷新率：`ui_ms` 最小 150 ms；抓屏 + 转换 150–260 ms，所以 UI 变化最快也就 3–4 fps
  （现行方案里表现为：按键后约 0.4 s 菜单出现，相机自己变的读数最慢 2 s 跟上）
- RGB 层仍是有损 JPEG（q=80）；alpha 层已改为无损 PackBits，不再有灰度 JPEG 的振铃。
  现行合并响应实测约 54 KB（复杂菜单画面）
- `:8081` 的 MJPEG 代理只服务一个观看端：已有连接时不再 `accept` 后来者，后来者留在监听队列，
  当前连接断开后再接。旧实现会踢掉旧连接，两个页面同时打开时会互相把画面挤黑；
  网页断流重连也会给 URL 加 `reconnect` 参数，避免相同 `src` 被浏览器当成空操作
- UI 判定用亮度阈值（`r+g+b > 90`，alpha 只有 0/255），偏暗的 UI 元素会丢；第 4 字节不是可靠显示 alpha，不能直接当预乘 alpha 用
- `plus-lighter` 需要较新的浏览器（Chrome 113+ / Safari 16+ / Firefox 123+），更老的引擎退回 `screen`，中间调偏亮
- 合成是 CPU 软编（libjpeg-turbo NEON），单帧 800×480 约 47–61 ms；不做硬件 JPEG（`/dev/d4_jpeg` 与拍照争用、BMA 分配未知）

## 增量推流方案（2026-12-18 上机验证）

相机上线后把“去掉 GetImage 整屏扫描”的方案接进了 `:8082`，实测可用：

- **直接 mmap UI 帧缓冲**（`remote/daemon/ui_fb.c`）：从 `/dev/mem` 只读映射 `0x500b0000` 寄存器页，运行时读 `0x500b0920` 的窗口基址，校验页对齐/范围后再只读映射 480×800×4 的 UI 窗口
  - **双缓冲坑**：UI 窗口基址会在 `0xdf300000` / `0xdf480000` 之间来回翻（每次 UI 更新 page flip）。daemon 用 `ui_fb_follow()` 每次扫描读寄存器跟随当前显示缓冲，两块映射都缓存互切，且**哈希基线不重置**（基线是上一帧内容，翻页后仍只差分内容真正变化的块；早期一换缓冲就整屏重传的 bug 由此而来）
  - **alpha 仍用亮度阈值，不用第 4 字节**：直接读 framebuffer 时看到第 4 字节有 0..255 的中间值（网格线、直方图底色、文字抗锯齿边缘），一度按真实预乘 ARGB 合成，但菜单/Fn 面板出现一块块半透明“灰斑”，说明第 4 字节不是显示控制器合成用的可靠 alpha（X 根窗口是 24 位）。改回 X11 路径一直用的亮度阈值（`r+g+b > 90` 视为 UI，alpha 只有 0/255），观感与之前实机验证的一致；而且整屏 alpha RLE 从 ~32KB 降到 10~18KB
  - 16×16 一块，共 1500 块，哈希用 NEON 实现（`block_hash()`：每行 4 次 `vld1q_u32` + 向量累加/异或旋转混合，最后折叠成 32 位）；相机上 `ui_fb_test3` 测 20 次全屏扫描 min 5.9 / avg 8.5 / max 11.8 ms（旧标量版 avg 10.4 / max 34.1 ms，FNV 逐字节版 40~90 ms）
- **增量协议 NXP2**（`api_server.c`）：`ui_poll` 与 `ui_stream` 共用
  - 头 16 字节：`"NXP2" | seq:u32 | flags:u32 | nrects:u16 | rsv:u16`；每个矩形 16 字节 `x,y,w,h:u16 | jpeg_len:u32 | alpha_len:u32` + JPEG + PackBits alpha（按行编码，JS 仍按 w*h 顺序解）
  - 变化块按行合并成矩形（最多 32 个；变化过半直接整屏一帧）；`seq` 用于检测客户端漏帧，漏了就补整屏
  - 小补丁一次约 6~9 KB（菜单动画每帧）；整屏快照约 50 KB（JPEG 32KB + alpha RLE 17.6KB）
- **长连接推流 `/api/v1/liveview/ui_stream`**：一次 HTTP 连接，daemon 在 `MG_EV_POLL` 里按间隔扫描，有变化就推补丁帧。相机负载高时一次小 HTTP 往返都要 60~100 ms，轮询模式撑不到 15 fps，所以改成推
  - 连接建好先推一帧整屏；之后空闲 150 ms 扫一次（约 6.7 Hz），页面输入后调 `/api/v1/liveview/ui_boost` 开 2.5 s 加速窗（80 ms 扫一次，约 12.5 Hz）；没有变化时每 1 s 发 16 字节空帧保活；发送缓冲积压 ≥96 KB 时跳过本轮扫描
  - 页面（`viewfinder.js` 的 `startUiOverlay()`）用 `fetch` + `ReadableStream` 读流，按矩形把 mask `putImageData` 进 mask canvas、JPEG 解码后 `drawImage` 进 RGB canvas；同一帧的 mask 与 rgb 在同一个 JS tick 里画完。`ui_poll` 轮询留作降级路径；旧 daemon 404 时退回 `ui_ver + ui_pair` 的 legacy 路径
- **软件对焦框**（`viewfinder.js` 的 `startAfOverlay()`、`osd.js` 点击时 `flashAfFocus()`）
  - `params.c` 只读 `0x4df694/0x4df698` 得到 AF 点坐标（`/api/v1/params` 的 `af_x/af_y`），网页按 `nx300_view.py` 标定公式换算成 800×480 自己画；只在 `af_area==0`（选择 AF）或 `touch_af==2`（AF 点）显示，脸部侦测/跟踪 AF 不画

### 取景 / OSD 带宽与 CPU 优化（2026-12-18 第二轮）

- **Y 平面直通**（`jpeg_nv12.c`）：`scale=1` 且不扩量程时不再把 384 KB Y 拷进 `s_yp`，只拆 UV（`fill_uv_only()`），`encode_planes()` 直接从源 NV12 行读 Y（`y_src + (row+i)*y_stride`）；`jpeg_nv12_encode_rect()` 的 UI 矩形也跳过 Y 拷贝，直接按 `full_w` 步长从源帧取。像素级完全一致（同输入同参数输出不变），省 384 KB/帧的拷贝与内存流量
- **`liveview.c` 整帧哈希**：`liveview_get()` 原来只把每个视频缓冲顶部两行（`frame_width*2` 字节）相加当“换帧”判据，画面下方在动时可能一直拿旧缓冲；改为 `liveview_frame_hash()` 对整帧 Y 平面做 rotate/xor 32 位哈希（约 0.3 ms）
- **删每帧日志**：`fill_planes()` 里每帧 `fprintf("[jpeg] src ...")` 已删（原先会持续写 tmpfs 日志）
- **代理合并发送**（`remote/tools/camera/mjpeg_proxy.c`）：`writev()` 把 multipart 头、JPEG、`\r\n` 一次发出，带 partial-write 循环；每帧少 2 个小包 / 2 次 syscall
- **boost 扫描 60 → 80 ms**：持续 boost 时对视频帧率的占用从约 -10% 降到约 -2%

实测（2026-12-18，NX300 1.45）：
- 空闲推流时视频 `:8081?scale=1`：17.25 fps / 559 KB/s（中位间隔 47 ms）；持续 boost 扫描时 16.93 fps / 549 KB/s（约 -2%）
- 菜单打开/关闭的补丁首帧：取决于相机自身 UI 重绘/翻页（实测 0.3~0.8 s 波动），daemon 检测延迟 ≤80 ms（boost）/ ≤150 ms（idle），编码 3~7 ms；相机 UI 自身动画帧约 150 ms 一帧（~7 fps），每帧补丁 6~9 KB 都能跟上
- 整屏快照 800×480：JPEG 32.1 KB + alpha RLE 17.6 KB，首帧 31~38 ms 送达
- 浏览器实测：初始整屏 + 菜单开/关补丁渲染正确、图层对齐、控制台无错误

验证工具：`tools/ui_poll_check.py`（NXP2 全量/空闲校验）、`tools/ui_stream_check.py`（推流补丁延迟测量）。
