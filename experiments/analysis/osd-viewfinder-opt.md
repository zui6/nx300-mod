# NX300 取景 / OSD 增量推流离线优化分析

- 日期：2026-12-18
- 范围：仅只读本地源码/文档与 `D:\nx300work\out\` 下已有抓包做离线分析；**未连接/操作相机、未部署、未改仓库文件**，只写本报告。
- 背景基线（2026-12-18 现状）：`:8081` 单观看端 MJPEG `scale=1` 15~17.5 fps、约 560~640 KB/s；`:8082` NXP2 增量 OSD，空闲 150 ms / boost 60 ms 扫描；单核 ARMv7 700 MHz，di-camera-app 常驻，空闲内存约 6~10 MB。

---

## 1. 结论先行

### 1.1 瓶颈模型：两个天花板叠加，单改 CPU 不够

1. **字节/WiFi 天花板约 560~640 KB/s**：`scale=1, q=70` 单帧约 32~33 KB，按此折算物理上限就是 **17.0~19.4 fps**，与实机 15~17.5 fps 吻合。要跑 20 fps、33 KB/帧需要 **660 KB/s**，已超过实测上限；要把帧压到 ≤31 KB 才可能过 20。
2. **编码/拷贝 CPU 约 35 ms/帧**（纯视频请求 35 ms、带 UI 45~50 ms，见 `nx300-mod/docs/osd-composite.md:16-19`）：编码本身对应 28 fps 上限，单看不是第一约束，但单核上它和 WiFi 协议栈、OSD 扫描、di-camera-app 抢 CPU；同时 proxy 的 64 KB `SO_SNDBUF` 让“发送到内核缓冲”与“WiFi 慢慢排空”和下一帧编码重叠，所以真正决定帧率的往往是 **WiFi 有效吞吐**，而编码 CPU 会压低这个有效吞吐。
3. **结论**：想“画质不降、接近/达到 20+ fps”，要同时做两件事：
   - **几乎无损地减字节**：预生成优化 Huffman 表（样本上 JPEG 体积 −6.6%~−13.7%，静态表不增加每帧 CPU/内存）+ 代理合并发送、去掉每帧日志；不要把 `optimize_coding=TRUE` 用在整帧/视频上（会多出约 1.15 MB 系数缓存和双趟）。
   - **减 CPU/内存流量**：Y 平面直通（省掉 384 KB/帧拷贝，估算 3~5 ms）、OSD 哈希 NEON 化、缩短 boost 扫描占空比。
4. **不要碰的捷径**：降 q / 降 scale 属于画质损失；硬件 JPEG 在现有文档中已被证实“能跑但不能用/会卡死”；`savsenc_h264` 是 ARM NEON 软编且 640×480 只有 9.2 fps；WiFi 遥控模式 `:7679` 原生 H.264 需要切模式，和当前正常拍摄/调试互斥。

### 1.2 建议 Top 5（按收益/风险排序）

| 排名 | 建议 | 类型 | 预期收益 | 风险 |
|---|---|---|---|---|
| 1 | **Y 平面直通**（`jpeg_nv12.c`，视频与 OSD 矩形共用） | 立刻可做 | 省 384 KB/帧拷贝 ≈ 3~5 ms；像素级完全一致 | 低 |
| 2 | **OSD 哈希 NEON/64 位化 + boost 扫描 60→100 ms**（`ui_fb.c`、`api_server.c`） | 立刻可做 | 扫描 6~14 ms → 2.5~5.5 ms；boost 视频影响 −10% → 约 −3~5% | 低~中 |
| 3 | **alpha 4-bit 打包 RLE**（NXP2 可选扩展；`api_server.c`、`viewfinder.js`） | 立刻可做（需视觉验收） | 实测整屏 alpha 59.8 KB → 21.2 KB（−64.6%），整屏补丁 104.5→65.9 KB；视觉近无损 | 低~中 |
| 4 | **预生成静态优化 Huffman 表**（`jpeg_nv12.c`） | 实机验证实验 | 视频 JPEG −6.6~−7.2%，33 KB → 约 30.7 KB；UI 整屏 JPEG −11.8~−13.7% | 中 |
| 5 | **清理项**：删每帧 `fprintf`、修 `liveview_get` 只哈希顶部两行、代理一次发送 | 立刻可做 | 消除 tmpfs 日志增长与重复帧；少量 WiFi/CPU 开销 | 极低 |

---

## 2. 取景流（`:8081` → daemon `:80`）

### 2.1 基线事实

- 链路：`viewfinder.js:285-356` 的 `<img src="http://host:8081/?scale=1">` ← `mjpeg_proxy.c` 单客户端 multipart 长连接 ← 每帧短连接 loopback 到 daemon `:80` 的 `/api/v1/liveview/jpeg`（默认 q=70，`scale=1` 时 800×480）。
- 编码：`libjpeg-turbo 3.0.4`，`WITH_SIMD=1`，`build-neon.ps1:56-60` 已启用 `-mcpu=cortex_a9 -mfpu=neon`，NEON FDCT/量化/Huffman 已编译；`jpeg_nv12.c:256-267` 用 `JCS_YCbCr`、`raw_data_in=TRUE`、`JDCT_IFAST`、4:2:0（无 RGB 转换）。
- **每帧 `jpeg_create_compress` / `jpeg_destroy_compress`**（`jpeg_nv12.c:237,292`），OSD 每个矩形也各创建/销毁一次（`api_server.c:561`）。
- `fill_planes()`（`jpeg_nv12.c:136-210`）在 scale=1 时：Y 384 KB 逐行 `memcpy`，UV 192 KB 由 NV12 交错拆成 Cb/Cr 两个平面；随后 `encode_planes()` 再读这些平面。文档注释称 576 KB 整帧拷贝约 8 ms（`jpeg_nv12.c:309-310`、`osd-composite.md:87`）。
- `liveview_get()`（`liveview.c:90-138`）只对每个视频缓冲的前 `frame_width*2` 字节（顶部两行）求和做“是否换帧”判断，`liveview.c:121-124`。

### 2.2 立刻可做的小改动

#### V1. Y 平面直通（最高优先级）

- **位置**：`D:\nx300work\daemon-build\jpeg_nv12.c`
  - `fill_planes()` L136-210（Y 拷贝 L166-180）；
  - `encode_planes()` L213-295（Y 行指针组装 L275-285）；
  - `jpeg_nv12_encode()` L297-306；
  - `jpeg_nv12_encode_rect()` L325-365（Y 拷贝 L350-353）；
  - `jpeg_nv12_encode_ui()` L312-322 保持不变（合成会改写 Y，仍需平面缓冲）。
- **怎么改**：
  1. 给 `encode_planes()` 增加 `const unsigned char *y_src, int y_stride, int y_xoff`；`yrows[i] = y_src + (size_t)(row+i)*y_stride + y_xoff`。
  2. `jpeg_nv12_encode()`：条件 `scale == 1 && !expand_range` 时跳过 `fill_planes` 的 Y 循环，只拆 UV；调用 `encode_planes(nv12, width, 0, ...)`。`scale>1` 或 `expand_range` 仍走原 LUT/降采样拷贝。
  3. `jpeg_nv12_encode_rect()`：跳过 L350-353 的 Y 拷贝，只拆 UV（L354-363）；调用 `encode_planes(nv12 + (size_t)y*full_w + x, full_w, 0, ...)`。源是 `ui_overlay` 的 NV12 时同样成立（Y 平面连续、行步长 800）。
  4. 保留 `s_yp` 分配与原布局（`s_cbp/s_crp` 偏移不用改），减少改动面；`jpeg_nv12_encode_ui()` 仍填 `s_yp` 并传 `s_yp, ow, 0`。
- **预期收益**：
  - 依据：576 KB 拷贝约 8 ms → 384 KB Y 拷贝约 5.3 ms；实际保守估计 **3~5 ms/帧**，并可省 384 KB 写 + 384 KB 二次读内存流量。纯视频请求 35 ms → 约 30~32 ms；单核上腾出的 CPU 可给 WiFi/OSD 使用。
  - OSD 整屏矩形同样省 384 KB Y 拷贝（3~5 ms）；16×16 小补丁收益近似为零。
  - 注意：如果瓶颈纯在 WiFi 560~640 KB/s，单靠 V1 帧率提升可能 0~+1 fps；它主要是 CPU/稳定性收益，并为 V5 减字节后真正上 20 fps 铺路。
- **风险与验证**：
  - 风险低：输出 JPEG 应逐字节一致（同输入、同参数、同采样）；不改 libjpeg 生命周期。
  - 验证：用 `jpeg_only_test.c` 或离线抓到的 800×480 NV12 帧，对旧/新 `jpeg_nv12_encode(scale=1, expand=0)` 与 `jpeg_nv12_encode_rect` 输出做 md5 对比 100 帧；在实验端口上测 fps 与 `/tmp` 内存；确认 UI 合成路径（`with_ui`）仍走 `s_yp` 未被绕过。

#### V2. 代理 multipart 一次发送

- **位置**：`D:\nx300work\nx300-mod\remote\tools\camera\mjpeg_proxy.c` L313-327（当前 `send(part)`、`send(jpeg)`、`send("\r\n")` 三次）。
- **怎么改**：把 `part + jpeg + "\r\n"` 合并为一次写出：`writev()` 三段 iovec，或让 `fetch_jpeg()` 把 body 写到 `jpeg + 160`，再把头拼在前面、尾部拼在后面，一次 `send()`；也可用 `TCP_CORK` 包住三次发送。保留 `TCP_NODELAY` 与 64 KB `SO_SNDBUF` 不动。
- **预期收益**：每帧少 2 个 TCP 小包/2 次 syscall，减少 WiFi 小包唤醒与 ACK 开销；33 KB 帧下约 **0~2% 有效吞吐 / <1 ms CPU**，不要期待成主要杠杆。
- **风险与验证**：低；检查客户端能正常解析 multipart、无粘包问题；用 tcpdump/抓包确认每帧段数减少、`viewfinder.js` 正常出图。

#### V3. 删除每帧无条件 `fprintf`（跨取景/OSD）

- **位置**：`D:\nx300work\daemon-build\jpeg_nv12.c` L154-155：
  `fprintf(stderr, "[jpeg] src %dx%d -> %dx%d, need %u bytes\n", ...)`。
  （`util.h:8-15` 的 `print_log` 已在非 DEBUG 下编译为空，但这条是裸 `fprintf`，一直执行。）
- **怎么改**：删除，或用 `#ifdef DEBUG` / 节流开关包住。
- **预期收益**：零画质影响。`start-ui.sh:23-24` 把 stderr 重定向到 `/tmp/nx-daemon-ui.log`（`/tmp` 通常为 tmpfs）；按 50 B/帧 × 17 fps ≈ 0.85 KB/s ≈ **3 MB/小时**，OSD 多矩形时更多，直接吃掉 6~10 MB 空闲内存；另外省每帧格式化+写 syscall（约 0.1~0.5 ms）。
- **风险与验证**：极低；重启实验实例后观察 `/tmp/nx-daemon-ui.log` 不再增长、`df /tmp` 稳定、日志里仍有真正的错误输出。

#### V4. 修正 `liveview_get()` 只哈希顶部两行

- **位置**：`D:\nx300work\daemon-build\liveview.c` L121-124（`for (j = 0; j < *frame_width * 2; j++) hash += p[j];`）。
- **怎么改**：改为整帧 Y 平面跨行采样（例如每 8 行取一行、每 8 字节取 1 字节，或 32 位字累加；成本 <0.1 ms），保留现有“变化才切换 `s_nv12_mem`”逻辑。
- **预期收益**：旧文档 `remote/docs/mjpeg-viewer.md:74-90` 实测因只哈希顶部两行，不同画面只有 27.8 fps（约 22% 重复帧）；修复后顶部静止/底部运动时也能拿到最新缓冲，减少重复编码/重复发送，改善运动画面新鲜度。不改变画质。
- **风险与验证**：低；构造“顶部全黑、底部运动”场景检查帧内容随底部变化；用抓包/逐帧 hash 统计重复帧比例下降。

### 2.3 需要实机验证的实验

#### V5. 预生成静态优化 Huffman 表（最值得做的减字节实验）

- **位置**：`jpeg_nv12.c` `encode_planes()` L256-269（`jpeg_set_defaults` 之后、`jpeg_start_compress` 之前；当前用标准 Annex K Huffman 表）。
- **怎么做**：
  - **不要**直接把整帧/视频的 `cinfo->optimize_coding` 设为 `TRUE`：`jcmaster.c:586-589,787-788` 会强制 `JBUF_SAVE_AND_PASS` + 两趟，需要保存整帧 DCT 系数（约 `9000 blocks × 64 × 2 B ≈ 1.15 MB` 额外内存），在 6~10 MB 空闲内存和单核上都不划算，还会增加熵编码扫描时间。
  - 改为离线用 `jpeg_gen_optimal_table` 或样本帧统计生成一组固定的 DC/AC 表，覆盖完整符号字母表（含少见符号，避免“Missing Huffman code table entry”），以常量嵌入；运行时在 `jpeg_set_defaults` 后把 `dc_huff_tbl_ptrs/ac_huff_tbl_ptrs` 指向常量表，保留标准表回退路径。
  - 视频 q70 与 UI q80 可各用一组表。
- **预期收益（离线样本，用 Pillow 对现有 JPEG 解码后同 q、4:2:0、optimize 重编码估算；实际 C 实现需复核）**：

| 样本 | 原文件 / 重编码基线 | q/opt | 估算体积 | 相对基线降幅 |
|---|---:|---:|---:|---:|
| `out/stream_frame.jpg` | 47,109 / 47,085 | q70 optimize | 43,969 | −6.6% |
| `out/prod.jpg` | 35,115 / 35,102 | q70 optimize | 32,572 | −7.2% |
| `out/uistream-full.jpg` | 38,852 / 38,708 | q80 optimize | 33,387 | −13.7% |
| `out/afterfn-full-0.jpg` | 44,673 / 44,419 | q80 optimize | 39,420 | −11.8% |

  - 视频按 −6.6~−7.2%：33 KB → **30.7~30.8 KB**；在 560 / 600 / 640 KB/s 下对应 **18.2 / 19.5 / 20.8 fps**（这是跨过 20 fps 的关键）。UI 整屏 JPEG 44.7→39.4 KB（−5.2 KB）。
- **风险与验证**：
  - 中：自定义表若漏符号会编码报错；生成时用多场景样本并补全符号表，运行时保留错误回退/重建标准表；验证 libjpeg 与浏览器 `<img>` 解码，逐帧核对无坏块。
  - 验证每帧 CPU 与内存不升（静态表额外内存 <1 KB）；先离线用 C 单测确认体积与 CPU，再上实验端口。

#### V6. 复用 libjpeg 压缩器（跨帧/跨矩形）

- **位置**：`jpeg_nv12.c` L237 `jpeg_create_compress`、L292 `jpeg_destroy_compress`；`api_server.c:561` 每个 OSD 矩形调用一次 `jpeg_nv12_encode_rect`。
- **怎么做**：
  - 方案 A（低改动）：在 `ui_encode_frame()` 的循环内复用一个压缩器，每帧 `jpeg_abort_compress()` 重置参数，而不是每个矩形 create/destroy；
  - 方案 B：全局常驻，每帧 `jpeg_abort_compress()`，只在 `setjmp` 捕获错误后 `jpeg_destroy_compress()` 并下次重建。注意 `jpeg_nv12.c:233` 注释明确记录过“常驻复用出错后残留导致请求挂死”，必须做错误恢复与看门狗。
- **预期收益**：省每帧/每矩形几十次小内存分配、表初始化和释放；估计 **0.3~1.5 ms/次**。对 16×16 小补丁（当前编码总量 3~7 ms，`osd-composite.md:244`）可能省 10~20%；整屏/视频约 1~3%；32 个小矩形时收益累加明显。
- **风险与验证**：中；需在实验进程上 1000 帧 + 故意错误路径压测、检查不挂死；对比输出 md5。若无法可靠恢复，只做方案 A（单次 `ui_encode_frame` 内复用）。

#### V7. UV 去交错 NEON 化 / UI 平面 UV 缓存

- **位置**：`jpeg_nv12.c` `fill_planes()` L183-208、`jpeg_nv12_encode_rect()` L355-363；`ui_overlay.c` `fb_convert_block()` L256-277（当前把 UI 色度写成交错 `s_uv`）。
- **怎么做**：
  - 视频 UV：用 NEON `vld2_u8/vld2q_u8` 一次读 32 字节并拆成 Cb/Cr 16+16 字节写出，替换标量逐像素循环；`build-neon.ps1:56-60` 已开 NEON，可用 `#ifdef __ARM_NEON` 保护。
  - OSD：UI 缓存改为平面 Cb 400×240 + Cr 400×240（同样 192 KB，不增内存）；`jpeg_nv12_encode_rect` 在源为平面 UI 时直接给 `cbrows/crrows` 指针，完全跳过 UV 拆分；旧 `ui_pair/ui_rgb` 路径相应适配或保留转换层。
- **预期收益**：NV12 UV 192 KB 读 + 192 KB 写，按 576 KB≈8 ms 折算约 2.7 ms/帧；NEON 只降指令开销，若受内存带宽限制实际可能只省 **0.5~1 ms**，属于辅助项。UI 平面缓存可省整屏矩形 UV 拆分约 **2~3 ms**，且像素一致。
- **风险与验证**：低~中；输出 md5/逐像素一致；注意 `ui_overlay_get_nv12()`（`ui_overlay.c:98-106`）及 `send_ui_pair`（`api_server.c:318-363`）兼容性。

#### V8. 代理/daemon 合并或 daemon 直出 MJPEG（仅当实测 loopback 成本 >2 ms）

- **位置**：`mjpeg_proxy.c` L117-181 每帧短连接、L256-329 主循环；`liveview.c:348-375` 已有 `liveview_encode_jpeg()` 但 HTTP 未直接用。
- **评估**：loopback 建连约 0.2 ms，另有一次 33 KB 拷贝和进程切换；估计合并可省 **1~3 ms CPU/帧**、少一次 33 KB 内存拷贝。但：
  - 若做在 `:8082`，视频 35 ms 编码会阻塞同一事件循环里的 OSD 扫描/补丁派发，不可取；
  - 若改生产 `:80`，风险高且旧文档记录过重编 daemon 挂死/keep-alive 饿死问题（`remote/docs/mjpeg-viewer.md:92-101`、`osd-composite.md:29-35`）；让 proxy 自己读 `/dev/mem` 并链接 libjpeg 会让代理多约 0.6 MB 常驻缓冲并复制编码逻辑。
- **结论**：暂不做，先用计时器量清每帧 loopback+HTTP 的实际耗时；若确实 >2 ms，再在独立实验实例上做 `:8083` 直出原型。风险高。

#### V9. 不建议的方向

- 降 `q`（70→60）或降 `scale`：画质损失，违背约束；文档也显示降 q 对帧率不成比例。
- 全帧/视频开启 `optimize_coding=TRUE`：约 1.15 MB 峰值系数缓存 + 第二趟 CPU，违背内存安全。
- 盲目加大 `SO_SNDBUF`：只会让更多旧帧堆在内核里增加延迟，不提高 WiFi 吞吐。
- daemon 侧 HTTP keep-alive 复用：历史上造成单线程 daemon 多客户端互相饿死（`mjpeg-viewer.md:33-34,54`）。
- OSD 哈希抽样一部分像素：1 px 网格线/文字笔画可能漏检，必须全块覆盖。

---

## 3. OSD 增量推流（`:8082`）

### 3.1 现状与离线抓包补充

- 链路：`ui_fb.c` 只读 mmap 480×800 BGRA UI 窗口（`0xdf300000/0xdf480000` 双缓冲跟随，`ui_fb_follow()` L271-329）；16×16 块共 1500 块，`block_hash()` L357-380 全屏扫描 6~14 ms；`ui_overlay.c` 只把变化块转成 800×480 Y/UV/alpha 缓存，pending 位图给 `api_server.c` 合并矩形、编码 NXP2。
- 时机：`api_server.c:661-663` 空闲 150 ms、boost 60 ms、boost 窗口 2500 ms；输入后 `viewfinder.js:923-942` 调 `/ui_boost`。实测空闲视频 17.3→17.5 fps，boost 15.7 fps（约 −10%）。
- 实测样本（`out/afterfn_full.bin`，最新 NXP2 整屏，seq=13 flags=1）：

| 项 | 数值 |
|---|---:|
| 总大小 | 104,520 B |
| 头 + 矩形头 | 16 + 16 B |
| JPEG（q80, 800×480） | 44,673 B |
| alpha PackBits RLE | 59,815 B |
| alpha 还原后 | 384,000 B，254 种取值 |
| alpha 主要取值 | 0:126,498；255:68,080；254:62,416；128:57,025；中间值合计 189,422（49.3%） |

  说明：任务背景给的“正常拍摄 alpha RLE 约 32 KB、jpeg 约 32 KB，整屏 45~65 KB”是典型值；带菜单/半透明整屏罩的场景可到上述 104.5 KB（`out/watch_idle.log` 的空闲整屏为 jpeg 38,852 + rle 9,792）。半透明网格/直方图使 alpha 有大量中间值，并非只有 0/255，这是 RLE 压不下去的原因。

### 3.2 alpha 编码方案实测对比（同一份 `afterfn_full.bin` alpha）

| 方案 | 体积 | 相对现 RLE | 误差/说明 |
|---|---:|---:|---|
| 现 8-bit 行 PackBits | 59,815 B | 100% | 无损 |
| **4-bit 截断 + 打包 nibble + 行 PackBits** | **21,173 B** | **−64.6%** | 最大 alpha 误差 15/255（5.9%），平均 2.22/255（0.87%）；0/255 精确，128→136 |
| 4-bit 调色板（前 16 常见值）+ RLE | 24,649 B | −58.8% | 86.4% 像素精确，平均误差 1.23/255，最大 26；前 16 值为 0,255,254,128,253,201,123,129,153,127,61,114,152,156,37,160 |
| 灰度 JPEG q80（普通优化） | 28,087 / 21,957 B | −53% / −63% | 有 DCT 振铃/块效应，还要再编一次 JPEG，不推荐 |
| 灰度 JPEG q70 optimize | 19,209 B | −68% | 同上，边缘振铃；q80 已和 4-bit RLE 差不多大但更糊 |
| 半分辨率灰度 JPEG q80 | 9,536 B | −84% | alpha 边缘明显发虚，不推荐 |
| 水平差分 + PackBits | 81,903 B | +37% | 中间值多时反而变差 |
| **zlib/deflate level 9（无损）** | **9,372 B** | **−84.3%** | 完全无损，但相机压缩 CPU/内存与浏览器 `DecompressionStream` 依赖需实测 |

### 3.3 立刻可做 / 低风险

#### O1. 分块哈希 NEON/64 位化（OSD 首要 CPU 优化）

- **位置**：`D:\nx300work\daemon-build\ui_fb.c` `block_hash()` L357-380、`ui_fb_hash_refresh()` L398-419；`ui_fb.h` `hashes[1500]` L94。
- **怎么改**：
  - 去掉每行 64 B 的 `memcpy(rowbuf, ...)` 标量路径；每块每行 16 个 32 位字用 4 次 `vld1q_u32`（或 2 次 64 位 `vld1q_u64`）直接读入 NEON 寄存器，4 行展开。
  - 保持“两路独立累加”的抗碰撞思路：例如 64 位/向量 lane 一个做 `vadd` 累加、一个做带 lane 轮换的 `vxor` 混合，最后折叠为 32/64 位哈希；不要用对称 XOR-only（可能漏掉位置置换）。
  - 新哈希建议存 `uint64_t hashes[1500]`（+6 KB 内存，总体仍很小），并在首次扫描重建基线；`block_hash` 加 `static inline`。
  - 注意保留 `volatile`/防优化语义：这是共享物理内存，编译器不能跨扫描缓存旧值；用 `vld1` 读取时可把源指针强转或内联 asm，确保每次都发真实加载。
- **预期收益**：
  - 当前 384,000 次 word 迭代（1500×256）≈ 6~14 ms；NEON 后指令数约为 1/4，估算 **2.5~5.5 ms**（若受内存带宽限制保守 1.5~2×，即 3.5~9 ms）。
  - 占空比：空闲 150 ms 从 4.0~9.3% → 1.6~3.7%；boost 60 ms 从 10~23% → 4~9%。对应 boost 视频 −10% 有望收窄到约 **−3~5%**（约 +0.8~1.2 fps），且不增加 UI 检测延迟。
- **风险与验证**：
  - 低~中（哈希算法改变，但只在进程内比较，不涉及协议）；做碰撞/灵敏度测试：对每个块分别翻转 1 bit、改单个像素、交换两行，确认必检出；修改后不同内容碰撞率测试。
  - 上机验证用 `ui_fb_test.c` 的 20 次扫描 bench（`ui_fb_test.c:140-156`），并对比 `ui_stream_check.py --watch` 延迟与视频 fps。

#### O2. boost 扫描间隔 60→100 ms（或两阶段）

- **位置**：`api_server.c:661-663` 常量 `UI_STREAM_IDLE_MS 150`、`UI_STREAM_BOOST_MS 60`、`UI_STREAM_BOOST_WINDOW_MS 2500`；调度 L699-701；boost 入口 L797-799。
- **怎么改**：`UI_STREAM_BOOST_MS` 改 90~100 ms；或两阶段：输入后前 600~800 ms 保持 60 ms，剩余 boost 窗口改 120 ms（保住首帧反馈，同时缩短 2.5 s 的持续扫描）。`UI_STREAM_BOOST_WINDOW_MS` 可按实测缩到 2000 ms。
- **预期收益**：
  - 扫描占空比降 33~40%：当前 6~14 ms/60 ms=10~23% → 100 ms 时 6~14%；若不改哈希，boost 视频影响约 −10% → −6~8%；与 O1 叠加后可到 **−2~4%**。
  - 最长检测延迟 +40 ms；相机 UI 自身动画约 150 ms/帧（`osd-composite.md:244`），100 ms 扫描仍能在下一帧 UI 重绘后捕获；菜单首帧 0.3~0.8 s 主要由相机重绘/翻页决定，+40 ms 可接受。
- **风险与验证**：低；用 `ui_stream_check.py --keys Menu,Menu` 对比 p50/p95 补丁到达时间，同时跑 `:8081?scale=1` 测 boost 期间 fps；若首帧延迟回退明显，用两阶段或保留 60 ms 而只依赖 O1。

#### O3. OSD 整屏补丁直通 Y / 单趟 RLE 与减少临时拷贝

- **位置**：`jpeg_nv12.c:350-353`（与 V1 共用，跳过 Y 拷贝）；`api_server.c` `alpha_rect_rle_size()` L430-440 + `alpha_rect_rle_encode()` L442-453 两趟扫描；`ui_encode_frame()` L537-591 每矩形 `malloc(a_buf)`、把 JPEG/alpha 再 `memcpy` 进输出 buf。
- **怎么改**：
  - V1 的 `jpeg_nv12_encode_rect` 直通 Y 对整屏 OSD 直接省 3~5 ms；小矩形可忽略。
  - RLE 改为单趟：按最大可能 size 预留（`w*h + h*ceil(w/128)`，整屏约 387 KB）或直接编码到输出缓冲预留区后紧缩；避免先算一遍长度再编码一遍，也省 `a_buf` malloc/free + 一次 60 KB 拷贝。注意峰值内存：整屏临时多约 380 KB，空闲内存 6~10 MB 时可接受，但必须在实验实例确认。
  - 预估省 **1~2 ms/整屏**；小补丁 <0.3 ms。属于清理型优化，优先级低于 O1/O2。
- **风险与验证**：中低（内存峰值/越界边界）；用 800×480、16×16、非满宽边界用例校验 RLE 长度与解码一致；观察 MemFree 峰值。

#### O4. alpha 4-bit 打包 RLE（视觉近无损，建议做成可选协议）

- **位置**：
  - 服务端：`api_server.c` `rle_row_size/encode` L376-428、`alpha_rect_rle_size/encode` L430-453、`ui_encode_frame()` L537-591、协议头 L365-370；`ui_stream_poll` L714-740 / `ui_poll` L593-648。
  - 客户端：`viewfinder.js` `decodeAlpha()` L558-584、`applyNxp2()` L591-659。
- **怎么改**：
  1. 协议向后兼容：新客户端请求 `ui_stream?q=80&alpha=4`（或新 magic `NXP3` / 用 NXP2 保留字段仅在新客户端明确协商后启用）；旧客户端仍走 8-bit RLE。
  2. 编码：每个像素 alpha 取高 4 位（`a >> 4`），每两像素打包为 1 字节（所有矩形宽/高都是 16 的倍数，宽必为偶数，无半字节浪费），再按现有 PackBits 逐行 RLE；解码端 `nibble * 17` 还原 alpha，mask 值 `255 - alpha`。
  3. 可选调色板模式：每帧/每矩形带 16 个常用 alpha 原值（样本前 16 见 3.2），4-bit 索引映射到最近调色板值；对 0/128/254/255 等精确，代价是 16 B 调色板 + 服务端最近邻查找（或 256→4-bit 查表，256 B）。
  4. 建议默认先上固定 4-bit（实现最简、最大误差有上界），调色板作为 A/B 选项。
- **预期收益**：
  - 实测 `afterfn_full.bin`：alpha 59,815 → 21,173 B（−64.6%），整屏补丁 104,520 → 65,878 B（−37.0%）；按 600 KB/s 省约 **64 ms** 传输。
  - 典型值 alpha 32 KB → 估算约 13~18 KB（需抓正常拍摄带网格/直方图的整屏确认），省约 25~30 ms；空闲整屏 9.8 KB → 约 5 KB。
  - 服务端 RLE 计算量随数据减半而下降；客户端多一次 nibble 解包，桌面浏览器预计 1~3 ms，且 UI 更新频率只有 7~16 Hz，不是瓶颈。
- **风险与验证**：
  - **不是数学无损**：固定 4-bit 截断最大 alpha 误差 15/255（最大不透明度偏差 5.9%），平均 0.87%；0 与 255 精确，半透明 128 会偏到 136（略更不透明）。在 800×480 取景预览上通常肉眼不可辨，但需视觉 A/B 确认网格/直方图/抗锯齿文字。
  - 若要求严格无损，改用 O5；协议改动需验证旧客户端仍可工作、边界尺寸解码不越界、`seq` 补帧/重连整屏正常。
  - 验证：对同一 NXP2 帧分别用 8-bit 与 4-bit 解码合成，算逐像素差/PSNR，抽菜单、网格、直方图、文字四类截图人工对比；用 `ui_stream_check.py` 校验长度和帧率。

### 3.4 需要实机验证的实验

#### O5. 大矩形 alpha 无损 deflate（zlib/miniz）

- **位置**：`api_server.c` alpha 编解码与 `ui_encode_frame()`；新增轻量 zlib/miniz 源到 `build-neon.ps1`；客户端 `viewfinder.js` `decodeAlpha()` 增加 `DecompressionStream('deflate')` 分支（老浏览器回退 RLE）。
- **怎么做**：仅当某矩形 alpha RLE 长度超过阈值（如 16 KB，通常是整屏变化）时改用 deflate；小补丁继续 RLE（先压缩反而慢）。协议 flag 标明压缩方式。
- **预期收益**：样本中 **59,815 → 9,372 B（−84.3%）**，完全无损；整屏补丁总大小 104,520 → 约 54,000 B（−48%），按 600 KB/s 省约 **84 ms**。正常 32 KB alpha 预计可降到 8~15 KB。
- **风险与验证**：
  - 中高：相机端压缩 CPU 未实测（384 KB 在 A9 700 MHz 上可能 10~30 ms 或更高），会短暂阻塞 `:8082` 事件循环；zlib 需额外状态/窗口内存（注意 6~10 MB 空闲）；浏览器 `DecompressionStream` 需要较新版本（Chrome 80+/Firefox 113+/Safari 16.4+，当前 `plus-lighter` 已要求 Chrome 113/Safari 16/Firefox 123，目标浏览器基本满足，但仍需检测与回退）。
  - 只在实验端口用独立测试程序量压缩耗时/内存后决定；若压缩 >40 ms，可只对整屏（本来就是低频更新）启用，或改 4-bit RLE 默认。
  - 验证：同一 alpha 输入压缩-解压逐字节相同；测不同场景耗时 p95；内存峰值；老浏览器回退 RLE。

#### O6. 灰度 JPEG 编码 alpha：不推荐

- **位置**：`jpeg_nv12.c:371-443` `jpeg_gray_encode()`、`api_server.c:229` 旧 `ui_mask` 路径。
- **结论**：样本 q80 普通 28,087 B，比 4-bit RLE 的 21,173 B 大 33%；开 optimize 虽 21,957 B 与 4-bit RLE 接近，但有 DCT 振铃/8×8 块效应，且多一次 JPEG 编码，半分辨率 9.5 KB 又明显糊 alpha 边缘。旧文档也记录过灰度 JPEG 振铃问题（`osd-composite.md:215`）。除非与 zlib/4-bit 都失败的兜底，否则不采用。

#### O7. 小补丁压缩器复用（与 V6 同一实现）

- 一次 `ui_encode_frame()` 最多 32 个矩形，当前每个矩形一次 create/destroy + 168 B JPEG 头表开销；改为循环内复用可省固定开销。预期 0.3~1.5 ms/矩形，对 3~7 ms 的小补丁编码提升可观；风险与验证见 V6（历史挂死问题必须做错误重建 + 压测）。

#### O8. 浏览器 canvas 合成成本与可做的轻量优化

- **现状成本**：
  - `decodeAlpha()`（`viewfinder.js:558-584`）为每个矩形分配 `Uint8ClampedArray(w*h*4)`（整屏 **1.5 MB**），逐像素 JS 循环解 RLE 并写 RGBA；
  - `applyNxp2()`（L591-659）每个矩形建 `Blob` + `URL.createObjectURL` + `new Image` 异步解码，全部完成后同一 tick 做 mask `putImageData` + rgb `drawImage`；
  - 画面由 `<img>`(MJPEG) + mask canvas(`multiply`) + rgb canvas(`plus-lighter`/`screen`) 三层由浏览器 GPU 合成；另有 AF canvas、OSD canvas（`viewfinder.js:298-318,337-343`）。
  - 估算：整屏 UI 更新一次桌面端解码+两次绘制约 5~12 ms，小补丁 <1 ms；没有每视频帧的 JS 计算，CSS 混合是浏览器合成器做。**不是相机端瓶颈，主要是 UI 显示延迟。**
- **可选优化（低优先级）**：
  1. 用 `createImageBitmap(blob)` 替代 `URL.createObjectURL + Image`（支持时），减少 URL 生命周期与主线程解码等待；`onStreamData()`（L725-755）当前每次 chunk 都新建并拷贝整个 `rbuf`，大帧多 chunk 时是 O(n²)，可改 chunk 数组、凑够完整帧后一次拼接。
  2. 页面隐藏时暂停 `ui_stream`：`startAfOverlay()` 已有 `viewfinderVisible()` 含 `document.hidden` 检查（L428-439），但 `startUiOverlay()` 没有；`visibilitychange` 时 abort fetch，恢复时重连（服务端 `ui_stream` 建连即发整屏，`api_server.c:708-723`，天然自愈），同时页面可暂停/重建 MJPEG `<img>`，省相机扫描与编码。
  3. 单 RGBA canvas 方案：数学上 `out = ui_premult + video*(1-a)` 正是标准 source-over；把 JPEG 的预乘 RGB 与 alpha 合成为一张 unpremultiplied RGBA canvas（`R' = R*255/a`，用 256×256 LUT，clamp），可去掉两个全屏 `mix-blend-mode` 层并修正旧浏览器 `screen` 回退偏亮；但每次 UI 更新增加 384k 像素 JS 运算，只有客户端 profiling 证明混合开销大时才值得。

#### O9. 扫描分区轮询 / 空闲退避（备选）

- 若 O1 的 NEON 收益因内存带宽受限不足：可把 1500 块分两半，每 60 ms 只扫一半、交替进行——扫描 CPU 减半，但变化检测最坏延迟从 60 ms 变 120 ms，相当于用延迟换 CPU；相比直接改 100 ms 全扫，后者延迟仍 100 ms 且逻辑更简单，**优先 O2 不优先分区**。
- 空闲时可自适应退避：长时间（如 10 s）无变化则 150→300 ms，检测到变化或 `/ui_boost` 立即回 150 ms；空闲扫描原本就未见掉帧，收益主要是省电/余量，低优先级。
- **不要**按行/按采样点跳读整块（漏检 1 px 网格线/细文字）；变化检测要不漏块只能全字节参与哈希或依赖硬件的 dirty 通知（文档未证实有可用 dirty 寄存器）。

---

## 4. 原厂硬件 / 管线可借用项（仅文档已证实）

| 资源 | 文档结论 | 对本次优化的意义 |
|---|---|---|
| `/dev/d4_jpeg` + `libudd.so.3.1` 硬件 JPEG | `libudd` 导出 `jpeg_open/jpeg_encoder`，但 `mmf_jpeg_encode` 忽略输入缓冲（1 MB 全 128 输出仍是绿色噪声 32,465 B）；绕过 HAL 直接调底层 `jpeg_encoder` 会**卡死相机需强制重启**；量化表加载器 `FUN_000e2b0c` 找到但参数表无法可靠重建。硬件单帧耗时未知，BMA 分配未知，且与拍照共用设备（`nx300-params-reverse-engineering.md:754-837`、`HW_CODEC_ANSWER.md:10-17,131-166`） | **不可借用**。除非拿到原厂寄存器/参数表文档或完整反编译 HAL，并在独立相机上验证 BMA 与拍照并发；当前共享在线相机绝不能试验 |
| `savsenc_h264` / `libs264` | 实际是 **ARM NEON 软编**（不是 MFC）；只吃 I420；实测 400×240 40 帧编码约 1 s（25 ms/帧，约 40 fps），静态 quant=26 约 475 B/帧，但 640×480 仅 9.2 fps、480×360 15 fps、320×240 30 fps（含 gst 启动开销的旧测）。800×480 会更慢（`nx300-params-reverse-engineering.md:884-943`） | 不能替代当前 800×480 取景（现有 JPEG 路径约 15~17.5 fps 且已有浏览器 MJPEG 通路）；若未来接受 400×240 分辨率可另评估，但属于产品形态变化 |
| 原生 Wi‑Fi 遥控 H.264 `:7679/livestream.avi` | 固件自带硬件编码，640×480 AVI+H.264，零 CPU、约 100 ms 延迟；但必须先切到 Wi‑Fi 遥控模式（`nx300-params-reverse-engineering.md:828-837`） | 只作为未来独立“遥控模式”方案；与正常拍摄/当前调试互斥，不在本轮范围 |
| Display controller / LCD | 已证实 UI 窗口基址寄存器 `0x500b0920`、双缓冲 `0xdf300000/0xdf480000`、480×800 BGRA 预乘 ARGB，并已用于 `ui_fb.c` mmap；文档**没有**证实存在可直接读取的“视频+UI 合成后输出缓冲”或可用硬件 2D 混合/缩放接口 | 可复用的只有现有 UI 帧缓冲直读；不要臆造合成输出寄存器或硬件 blend 路径 |
| libjpeg-turbo NEON | `WITH_SIMD=1`，ARM NEON FDCT/量化/Huffman 已编入；`build-neon.ps1` 已开 NEON | 无需换库；V7 的自定义 NEON 可直接用相同编译选项 |

---

## 5. 按收益/风险总排序

| 序号 | 项 | 类型 | 收益（估算） | 风险 | 依赖/备注 |
|---:|---|---|---|---|---|
| 1 | V1 Y 平面直通 | 立即 | 3~5 ms/帧、零画质损失 | 低 | 视频 + OSD 整屏共用；先做 md5 对比 |
| 2 | O1 NEON/64 位哈希 | 立即 | OSD 扫描 6~14→2.5~5.5 ms | 低~中 | 需碰撞/灵敏度测试 |
| 3 | O2 boost 60→100 ms/两阶段 | 立即 | boost 视频 −10%→约 −3~6%（叠加 O1 约 −2~4%） | 低 | +≤40 ms UI 延迟，先测 p95 |
| 4 | O4 4-bit 打包 alpha | 立刻（视觉验收） | 样本整屏 alpha −64.6%，总包 −37% | 低~中 | 可选协议；严格无损用 O5 |
| 5 | V5 静态优化 Huffman 表 | 实验 | 视频 JPEG −6.6~−7.2%，UI −11.8~−13.7% | 中 | 可能让视频跨过 20 fps；需完整符号表/回退 |
| 6 | V3 删每帧 `fprintf` | 立即 | 防 tmpfs 日志 3 MB/h 增长 | 极低 | 顺手做 |
| 7 | V4 修 `liveview_get` 哈希 | 立即 | 消除顶部静止时重复帧 | 低 | 改善运动新鲜度 |
| 8 | V2 代理合并发送 | 立即 | 0~2% 有效吞吐 | 极低 | 顺手做 |
| 9 | O5 大 alpha deflate 无损 | 实验 | 样本 59.8→9.4 KB（−84%） | 中高 | CPU/内存/浏览器支持实测后再用 |
| 10 | V6/O7 压缩器复用 | 实验 | 0.3~1.5 ms/次；小补丁/多矩形明显 | 中 | 历史挂死前科，错误恢复必测 |
| 11 | V7 UV NEON/平面缓存 | 实验 | 视频 0.5~1 ms，UI 整屏 2~3 ms | 低~中 | 辅助项 |
| 12 | O3 单趟 RLE/输出缓冲 | 立即/实验 | 整屏 1~2 ms | 中低 | 注意 +380 KB 峰值 |
| 13 | O8 浏览器优化 | 可选 | 降低客户端 UI 延迟/隐藏标签页省相机 CPU | 低 | 不改相机端亦可 |
| 14 | V8 代理/daemon 合并 | 暂不做 | 估计 1~3 ms CPU | 高 | 先量 loopback 成本 |
| - | 硬件 JPEG / H.264 替代 | 不采用 | 无已证实收益 | 高/卡死 | 见第 4 节 |

---

## 6. 建议实施与验证顺序（均需单独实验窗口，不碰生产 `:80/:8081/:8082`）

1. **离线单测**
   - V1：旧/新编码器同帧 md5 对比；V5：生成静态 Huffman 表并离线 C 测体积、CPU、解码。
   - O4：用 `out/afterfn_full.bin` 跑固定 4-bit / 调色板 RLE 编解码往返，比对 PSNR 与截图。
2. **实验端口快速验证（同一台空闲相机、有人盯内存）**
   - O1+O2：`ui_fb_test` 20 次扫描 bench；`ui_stream_check.py --keys Menu,Menu` 看 p50/p95 延迟；同步测 `:8081?scale=1` fps，确认 boost 掉帧收窄。
   - V1+V3+V2+V4：观察视频 fps、CPU `/proc/stat` 余量、`/tmp` 占用、MemFree、重复帧率。
3. **高收益实验**
   - V5（静态 Huffman）：测实际 33 KB→约 30.7 KB 及 560/600/640 KB/s 下的 fps，确认能否接近/达到 20+；检查浏览器逐帧解码。
   - O4（4-bit alpha）：整屏菜单/网格/直方图 A/B 视觉确认；若 OK，按“新 JS 协商 + 旧客户端回退 8-bit”上线。
   - O5（deflate）：先独立进程测 384 KB 压缩耗时/内存峰值，再决定是否只用于 >16 KB 大矩形。
4. **按实测决定后续**：若 V5 后仍卡在 640 KB/s，考虑 V8 直出；若编码 CPU 仍占大头，再做 V6/V7；硬件 JPEG/H.264 只做资料研究，不在共享相机上碰。

---

## 7. 代码审查旁注（非瓶颈但建议一并修）

- `jpeg_nv12.h:13` 注释仍写输出由调用方 `free()`，实际 `jpeg_nv12.c` 是内部常驻缓冲（`liveview.c:251` 也注明不要 free）；注释与实现不一致，易误用。
- `mjpeg_proxy.c` 顶注释第 115 行仍写“后来者踢掉旧的”，实际 L265-282 改为“已有客户端时不 accept，排队”；旧文档也过时。
- `liveview_get()` 只哈希顶部两行（V4），旧文档已实测导致约 22% 重复帧。
- `jpeg_nv12.c:154` 每帧裸 `fprintf`（V3），在 `/tmp` 为 tmpfs 的场景是内存泄漏式日志增长。
- `ui_fb.h` 开头仍称“原型模块，尚未接入 daemon”，实际已被 `ui_overlay.c` 接入；不影响功能。
