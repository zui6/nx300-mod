# 硬件 JPEG 取景代理：`:8081` 从 `mjpeg_proxy` 切到 `hwjpeg_proxy`

2026-12-19 上机切换并验证；同日加固取帧稳定性修复快速移动画面割裂（见“快速移动画面割裂加固”）。
旧的软件代理 `/mnt/mmc/mjpeg_proxy` 原样保留，可一条命令回滚。

## 背景

网页取景走 `:8081` 的 MJPEG 流（`?scale=1`）。旧 `mjpeg_proxy` 只是把每帧 loopback 转发给
daemon `:80` 的 `/api/v1/liveview/jpeg`，帧率被网络/loopback 限制在 **17~18 fps / 507~543 KB/s**。

新 `hwjpeg_proxy` 直接读 `/dev/mem` 里的 3 个 NV12 视频缓冲，用 DRIMe4 硬件 JPEG
（`/dev/d4_jpeg` + libudd `jpeg_encoder`）编码后直接推 multipart MJPEG，不经过 daemon，也不占 CPU 编码。
同一相机实测 **23.6~24.2 fps / 850~870 KB/s**（25 fps 上限、q70→q75n、约 37 KB/帧）。

## 架构与关键设计（`remote/tools/camera/hwjpeg_proxy.c` + `qtables.h`）

- **位置参数与旧代理兼容**：`hwjpeg_proxy <端口> [默认scale] [默认q] [fps,0=不限] [daemon端口] [ui] [ui_ms]`。
  线上参数：`8081 1 70 25 80`（scale=1、q=70、25 fps 上限、daemon :80）。
- **直接 DMA / 零拷贝**：启动时用 `SMA_ALLOC` 固定分配输入/输出缓冲（IN `577536 B` = 576000 向上取整到页，
  OUT `262144 B`），再用 `bma_virt_to_phys` 校验 3 个视频缓冲的物理地址；全部对得上就走 `--direct`
  （硬件直接从视频缓冲取 NV12）。任一不匹配自动回退 `--copy`：把 `/dev/mem` 帧拷进 SMA 再编码。
  本次上机日志：`direct mode OK (3 video buffers translated)`、`direct=1`。
- **每帧 open-close**：每帧完整 `jpeg_open → init → encoder → deInit → close`，不长期占用
  `/dev/d4_jpeg` 和 IRQ；单帧编码约 2.6~3.9 ms。
- **帧完成判定（多条带 + 稳定窗口，2026-12-19 加固）**：在整帧 576000 B（Y+UV）上等距取
  8 个 2KB 条带（头/中/尾都覆盖），每条带内均匀采样 16 个 32 位字，共 128 字/缓冲
  （3 缓冲每次轮询 384 个非缓存字读，读取量很小）。每缓冲记录本轮签名首次变化与最后一次
  变化时间；等待期间签名再次变化即判定“相机还在分段写入”，重置稳定计时；连续
  `--settle-ms`（默认 25ms，旧 12ms 不够）不变才确认整帧完整。多个缓冲就绪时取最新一次
  变化（`cap_last_ms` 最大）的缓冲、丢弃更旧的就绪帧；超时不返回任何缓冲，绝不编码半成品。
  旧版只看帧尾最后 8KB（24 字）+ 12ms，快速移动时会在相机仍在写其它条带时提前编码，
  导致水平撕裂 / 新旧帧拼接。
- **取帧节拍与发送缓冲**：fps 节拍（25fps→`pace_ms=40`）放在 `wait_new_frame` 内部：
  等节拍时仍持续轮询签名（不靠主循环 sleep），稳定计时不会因“下次唤醒”才看到写入而虚增
  延迟掉帧；`--sw` 软件 relay 仍用主循环外部节拍。`SO_SNDBUF` 由 64KB 提到 256KB，
  吸收 WiFi 抖动下偶发的 ~35ms 阻塞写，避免打断取帧轮询。
- **默认只走硬件**：`hw_init()` 失败直接报错退出，**绝不自动降级软件 relay**。软件 relay 只能手动
  `--sw` 或 `NX_HW_SW=1` 开启（支持 `scale!=1`）；硬件模式下 `scale!=1` 返回 400。
  q 映射：`q<=42→q35n`、`<=56→q50n`、`<=68→q60n`、`<=78→q75n`、`<=84→q80n`、其余 `q85n`；
  `--table NAME` 可强制指定量化表。
- **单观看端**：已有客户端连接时不再 `accept`，后来者留在监听队列，当前连接断开后才接下一个
  （和旧代理一致，避免第二个页面把画面挤黑）。发送超时 0.5 s，卡住的客户端会被丢弃。
- **信号与资源**：`SIGTERM/SIGINT` 置停止标志 → 退出循环 → `SMA_FREE_PHYS` 归还两块 SMA、
  关闭 fd、`munmap`；`SIGPIPE/SIGHUP` 忽略。日志 `--log PATH` 追加写，同时写 stderr。
- **实验/诊断选项**：`--verbose` 每帧日志（含 `wait_ms`/`cap_lat_ms`）、`--copy` 禁用 direct、
  `--settle-ms N` 整帧稳定窗口毫秒（默认 25，环境变量 `NX_HW_SETTLE_MS`，0..200）、
  `--hw-timeout N`（libudd 等待超时，默认 2000，HZ=200 时每次等待 1 s，一次编码最多两次等待）、
  `--selftest` 单帧自检（不监听端口，可配 `--out PATH` 保存 JPEG）。
- **取帧统计日志**：连接汇总追加 `cap_wait_ms`（wait_new_frame 平均耗时）、`cap_lat_ms`
  （首见签名变化→确认完整平均耗时）、`cap_reset`（等待稳定期间签名再变次数，写入分段证据）、
  `cap_skip`（多缓冲就绪时丢弃的旧帧数）、`cap_to`（取帧超时次数）、`settle_ms`。

### 与拍照共用 `/dev/d4_jpeg`

`/dev/d4_jpeg` 与相机拍照共用、内核无锁。每帧编码前 `hwjpeg_proxy` 扫描 `/proc/*/fd`，
若 `di-camera-app*` 打开了 `/dev/d4_jpeg` 就暂停本帧（`camera using /dev/d4_jpeg (photo?), pausing stream`），
释放后自动恢复（`camera released /dev/d4_jpeg, resuming`）。这只缩小竞态窗口，**不能消除毫秒级竞态**。
另外若进程在 `OPEN_IRQ` 之后被强杀，内核 `d4_jpeg_release` 不 `free_irq`，可能把拍照链路卡死到重启。

**拍照/快门并发测试未做，风险未验证，不要拿拍照与硬件取景流并发压测。** 需要拍照时建议先回滚软件代理。

## 实测数据（NX300 1.45，2026-12-19 01:37~01:51）

### 切换前（旧软件代理 `./mjpeg_proxy 8081 3 70 0 80`，`:8081/?scale=1`）

| 条件 | 帧数/时长 | fps | 吞吐 | 帧间隔 |
|---|---|---|---|---|
| 切换前当场复测 6 s | 103 帧 | 17.04 fps | 507 KB/s | 中位 46 ms / p90 93 ms |
| 早前基线 8 s | 146 帧 | 18.20 fps | 543 KB/s | 中位 44 ms / p90 92 ms |

### 临时端口 `:8097` 预验证（旧 `:8081` 全程未动）

- `--selftest`：PASS（`table=q75n`、`direct=1`、`bytes=37019`、`enc_us=2962`、`err=0x0`、SMA delta=0）。
- 30 s 稳定性：713 帧 / **23.72 fps / 856 KB/s**（中位 41 ms、p90 52 ms），日志 FAIL/error = 0。
- 量化表档位（6 s / 4 s）：q35→q35n 24.4 fps/375 KB/s；q50→q50n 24.7 fps/500 KB/s；
  q60→q60n 24.4 fps/598 KB/s；q70→q75n ~23.5 fps/846 KB/s；q80→q80n 20.7 fps/905 KB/s；
  q88→q85n 21.2 fps/1178 KB/s。

### 切换后（`hwjpeg_proxy.arm 8081 1 70 25 80 --log /tmp/hwjpeg_proxy.log`）

部署后相机上 `--selftest`：PASS（`table=q75n buf=2 bytes=36913 total_us=2580 enc_us=2575 err=0x0 direct=1`，
`SMA_FREE_PHYS` 两块均返回 0，`allocated after delta=0`）。

| 测试 | 帧数/时长 | fps | 吞吐 | 帧间隔 |
|---|---|---|---|---|
| `stream_fps.py` 第 1 轮 8 s | 190 帧 | 23.64 fps | 852 KB/s | 中位 40 ms / p90 55 ms |
| `stream_fps.py` 第 2 轮 8 s | 194 帧 | 24.16 fps | 870 KB/s | 中位 40 ms / p90 56 ms |
| 无头浏览器长连接 ~55 s（含菜单开/关） | 1271 帧 | 23.22 fps | 834 KB/s | 代理 5 s 进度日志 22.1~24.4 fps / 794~885 KB/s |

- 单帧解码：从 `:8081/?scale=1` 抓到 36908 B JPEG，Pillow 解码 **800×480 RGB**，RGB 极值
  (0..230, 0..233, 0..252)，亮度均值 92.2（画面正常，非黑帧）。
- 日志：所有连接 `hw=… sw=0 err=0`，无 `FAIL`/`error`/`errno`/`SIG`；每 5 s 进度行记录
  `avg_enc_us` 3.0~3.9 ms、`avg_send_us` 6.2~10.2 ms。
- 相机 uptime 全程连续增长（1530.9 s → 1755.7 s，**无重启**）；`MemFree` 6.7~7.7 MB 平稳；
  切换瞬间 SMA 占用 839680 B（`in 577536 + out 262144`），进程退出时由 `SMA_FREE_PHYS` 归还。

### `:8082` OSD 与浏览器验证

- `ui_stream_check.py --watch 1.2`：初始整屏帧 **32 ms** 送达，`800x480+0+0`，`jpeg=29547 rle=17907`，
  `:8082` daemon（PID 1412）未重启、`ui_stream` 正常推补丁。
- 无头 Edge 159（CDP，独立临时 profile，测完已关闭并删除 profile）打开 `http://192.168.1.142:8781/`：
  - `img.nx300-mjpeg`（`:8081/?scale=1`）`complete=true`、`naturalWidth=800`、`naturalHeight=480`；
    间隔 1.2 s 的两张截图内容不同（画面在动，不是冻结帧）。
  - `:8082/api/v1/liveview/ui_stream` 长连接建立；`canvas.nx300-ui-mask` / `canvas.nx300-ui-rgb`
    均 `display:block`、800×480、像素非空，取景上正常叠出相机 OSD（MENU/Fn、曝光参数、直方图、图标等）。
  - 注入 `Menu` 打开相机菜单：菜单（AutoShare/照片尺寸/画质/ISO/白平衡等）正确叠加在实时画面上；
    再注入 `Menu` 关闭，画面与常规拍摄 OSD 恢复。
  - `Runtime.exceptionThrown` = 0，`console.error/warning` = 0，无加载失败请求。
    日志里的 `501 /api/v1/params`、`/api/v1/led/on|off` 与 `/favicon.ico` 404 是 `:8781` 控制器原有轮询行为，
    与本次切换无关。
- 浏览器请求的 `:8081` 连接结束时代理记录 `frames=1271 (hw=1271 sw=0 err=0) fps=23.22 kb_s=834`。

### 快速移动画面割裂加固与实测（2026-12-19 16:0x）

**根因判断**：相机往某个视频缓冲写一帧是分段完成的。加固后的多条带签名日志显示
`cap_reset≈12 次/帧`（一次帧更新中整帧签名变化十余次），`cap_lat_ms≈46~52ms`（含 25ms
静默等待，首末签名变化跨越约 20~27ms）。旧版只采样帧尾最后 8KB（24 字）且稳定窗
`SETTLE_MS=12ms`：帧尾变化后 12ms 就可能编码，而相机此时仍在写头/中/色度条带；
direct DMA 硬件 JPEG 读到的就是“上半新帧 + 下半旧帧/半成品”的混合，快速移动时出现
水平撕裂 / 新旧帧拼接。加固后要求整帧 8 个条带签名连续 25ms 不变才编码。

**改动点**（`remote/tools/camera/hwjpeg_proxy.c`）：
- 采样：`SIG_BANDS=8 × SIG_BAND_BYTES=2048 × SIG_WORDS_BAND=16 = SIG_WORDS=128` 字/缓冲，
  8 个 2KB 条带等距覆盖 576000 B 整帧（Y/UV），`frame_sig` FNV-1a 合并。
- 稳定判定：`SETTLE_MS_DEF=25`，`--settle-ms N`（0..200）/`NX_HW_SETTLE_MS` 可调；每缓冲
  `cap_first_ms`/`cap_last_ms`/`cap_ready`，等待期间签名再变则 `cap_reset_total++` 并重新
  计时；多个缓冲 ready 时取 `cap_last_ms` 最新的一个、丢弃旧 ready 帧（`cap_skip`）；
  超时不返回任何缓冲（`cap_to`），宁可不发也不编码不稳定帧。
- 性能/节拍：fps 节拍移入 `wait_new_frame`（等节拍时仍持续轮询签名，`pace_ms=40`）；
  `SO_SNDBUF` 64KB→256KB（消除偶发 ~35ms 写阻塞打断轮询）；主循环外部节拍仅保留给 `--sw`。
- 日志：启动打印 `sig_bands=8 strip=2048B words=128 settle_ms=25 ... pace_ms=40`；连接汇总
  追加 `cap_wait_ms/cap_lat_ms/cap_reset/cap_skip/cap_to/settle_ms`；`--verbose` 每帧加
  `wait_ms`、`cap_lat_ms`。

**参数选择**：256KB 发送缓冲下实测 `--settle-ms 20` = 24.66fps/894KB/s，`--settle-ms 25` =
24.56fps/890KB/s（都高于 23fps 目标）；选默认 **25ms** 给分段写入间隔留更大余量，不建议
低于 20ms（旧 12ms 已知割裂）。需要更低延迟可 `sh` 启动参数追加 `--settle-ms 20`。

**最终实测**（`./hwjpeg_proxy.arm 8081 1 70 25 80 --log /tmp/hwjpeg_proxy.log`，默认 settle=25）：
- `--selftest`：PASS（`direct=1 table=q75n settle_ms=25 sig_bands=8 sig_words=128`、
  `buf=1 bytes=37199 total_us=2898 enc_us=2892 err=0x0`、两块 `SMA_FREE_PHYS -> 0`、
  `allocated after delta=0`、rc=0）。
- `stream_fps.py` 8s 多轮：

| 轮次 | 帧数 | fps | 吞吐 | 间隔中位 / p90 |
|---|---|---|---|---|
| 1 | 195 | 24.36 | 889 KB/s | 40 / 45 ms |
| 2 | 197 | 24.62 | 897 KB/s | 40 / 46 ms |
| 3 | 197 | 24.54 | 891 KB/s | 40 / 47 ms |
| 4（selftest 重启后） | 196 | 24.47 | 888 KB/s | 40 / 47 ms |

- 连接汇总（每轮 8s）：`hw=197 sw=0 err=0`、`avg_enc_us=2.8~3.5ms`、`avg_send_us=1.5~2.7ms`、
  `cap_wait_ms=31~33`、`cap_lat_ms=46~52`、`cap_reset=2377~2449`（≈12 次/帧，证明多条带
  确实捕捉到分段写入并重置稳定等待）、`cap_skip=0`、`cap_to=0`、`settle_ms=25`；
  日志无 FAIL/error/errno/SIG。
- 单帧 Pillow 解码：37248 B JPEG，`800×480 RGB`，均值 (89.4, 91.3, 90.7)，亮度均值
  90.7、范围 0..255，SOI/EOI 正常。
- `ui_stream_check.py --watch 1.2`：初始整屏帧 40ms、`800x480+0+0`、`jpeg=29082 rle=17541`；
  `:8082` daemon（PID 2455，由 `start-ui.sh` 拉起）正常出帧。
- `--sw` 手动软件 relay 快速回归（临时 :8098，测完已停）：3s 53 帧 17.63fps / 542KB/s，
  `sw=53 err=0`，确认未破坏。
- 相机状态：测试期间 `/proc/uptime` 51490.55 → 51609.95 连续增长（无重启）；MemFree
  5.9~7.6MB；`:80`(372)、`:8781`(743)、`:8082`(2455)、`:8081`(1278) 正常；未改
  autoexec.sh / 未写系统分区 / 未碰 `/dev/s5p-mfc` / 未做拍照测试。
- 换电池重启恢复：`/tmp` 清空、autoexec 自启旧 `mjpeg_proxy`（PID 602）；已执行
  `sh /mnt/mmc/nx-t-ui2/start-ui.sh` 拉起 :8082（daemon 日志早期有 `chroot ... tools`
  提示，但 `ui_stream_check` 正常）、备份旧二进制为 `hwjpeg_proxy.arm.bak-pretear`
  （md5 `d799a05b68e7c55d83968ed95f991ed9`）、上传新二进制并 `sh start-hw-proxy.sh hw`
  切回 :8081 新 `hwjpeg_proxy`。

## 部署与文件

| 位置 | 路径 | 大小 | md5 |
|---|---|---|---|
| 本地构建产物（加固版） | `D:\nx300work\out\hwjpeg-proxy\hwjpeg_proxy.arm` | 41280 | `6ebe78414a0c2784c0f96d2febd7be08` |
| 本地旧版备份 | `D:\nx300work\out\hwjpeg-proxy\hwjpeg_proxy.arm.bak_pretear` | 40788 | `d799a05b68e7c55d83968ed95f991ed9` |
| 仓库源码 | `remote/tools/camera/hwjpeg_proxy.c` | 57126 | `4d5a8306f1e086e2a4141a1de3df6b61` |
| 仓库量化表 | `remote/tools/camera/qtables.h` | 13531 | `1f53df34b1d1a29bb180fe6c049412d8` |
| 仓库脚本 | `remote/tools/camera/start-hw-proxy.sh` | 4224 | `f4c68fd0ceb3dbbf72eb2ab891251b60` |
| 相机二进制（加固版） | `/mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm` | 41280 | `6ebe78414a0c2784c0f96d2febd7be08` |
| 相机旧版备份 | `/mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm.bak-pretear` | 40788 | `d799a05b68e7c55d83968ed95f991ed9` |
| 相机脚本（未改） | `/mnt/mmc/nx-t-ui2/start-hw-proxy.sh` | 4224 | `f4c68fd0ceb3dbbf72eb2ab891251b60` |
| 旧软件代理（保留未动） | `/mnt/mmc/mjpeg_proxy` | 877532 | `428c22166c5cc9e4c9cfc62b05fc4f96` |

- 源码先在远程构建机 `/home/zui/nx300build/hwjpeg-proxy/` 用 stock `libudd.so.3.1` 编译：
  `nxbuild.sh hwjpeg_proxy.arm hwjpeg_proxy.c --lib /home/zui/nx300build/stock/libudd.so.3.1 --extra "-Wl,--allow-shlib-undefined"`；
  本地仓库源码 md5 与构建所用版本一致（`4d5a8306f1e086e2a4141a1de3df6b61`）。
- 相机旧版回滚：`cp -p /mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm.bak-pretear /mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm && sync && sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh hw`
  （或 `sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh sw` 回旧软件代理）。
- 上机部署：匿名 FTP（根目录即 `/mnt/mmc`，目标 `/nx-t-ui2/`）或 `tools/pipe.py deploy`（开发机起 HTTP
  :8098，相机 `wget` 到 `/tmp` 临时目录 → `md5sum` 校验与本地一致 → 备份旧文件 → `mv` 成正式文件名 →
  `chmod +x` → `sync` → 清理临时目录）。本次加固版用 `pipe.py deploy` 部署，上传/安装后 md5 均与本地一致；
  随后 `--selftest` 确认硬件编码链与 SMA 回收正常。
- 启动脚本（POSIX sh）：
  - `hw`（默认）：停掉 `:8081` 上监听的 `mjpeg_proxy` / `hwjpeg_proxy`（`netstat -ltnp` 取 PID +
    `/proc/<pid>/cmdline` 校验，不误杀其它服务），`cd /mnt/mmc/nx-t-ui2` 后
    `setsid nohup ./hwjpeg_proxy.arm 8081 1 70 25 80 --log /tmp/hwjpeg_proxy.log > /tmp/hwjpeg_proxy.out 2>&1 < /dev/null &`，
    等 `:8081` 监听；若 `:8082` 未监听且 `start-ui.sh` 存在则顺带拉起（本次重启后已先执行
    `start-ui.sh` 拉起 :8082，切换时它已在跑）。
  - `sw`：停 `hwjpeg_proxy`，`cd /mnt/mmc` 后
    `setsid nohup ./mjpeg_proxy 8081 3 70 0 80 > /tmp/mjpeg_proxy.log 2>&1 < /dev/null &`，等 `:8081` 监听。
- 只写 `/tmp` 与 `/mnt/mmc/nx-t-ui2/` 下的新文件名；未改 `/mnt/mmc/autoexec.sh`，未写系统分区，未碰 `/dev/s5p-mfc`。

## 切换、重启与回滚

当前线上（2026-12-19 16:20 加固版切换后）：`PID 1278 /mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm`（md5
`6ebe78414a0c2784c0f96d2febd7be08`）监听 `:8081`，cmdline
`./hwjpeg_proxy.arm 8081 1 70 25 80 --log /tmp/hwjpeg_proxy.log`；`:80`（PID 372）、
`:8781`（PID 743）、`:8082`（PID 2455，`start-ui.sh` 拉起）保持运行。
旧版二进制备份：本机 `out/hwjpeg-proxy/hwjpeg_proxy.arm.bak_pretear` 与相机
`/mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm.bak-pretear`（均 md5 `d799a05b68e7c55d83968ed95f991ed9`）。

```sh
# 切到硬件 JPEG 代理
sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh hw

# 回滚到旧软件代理（旧二进制 /mnt/mmc/mjpeg_proxy 原样保留）
sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh sw
```

**相机重启后**：`/mnt/mmc/autoexec.sh` 未改动，仍会在启动 4 s 后自启旧软件代理
（`./mjpeg_proxy 8081 3 70 0 80`，取景回落到 daemon `:80`）。要回到硬件模式需**手动**执行
`sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh hw`；`:8082` 同理若未起可跑 `sh /mnt/mmc/nx-t-ui2/start-ui.sh`
（hw 模式脚本也会检查并在未监听时拉起）。`/tmp/hwjpeg_proxy.log`、`/tmp/hwjpeg_proxy.out` 在 `/tmp` 下，重启即清空。

## 已知风险与限制

1. **拍照共用 `/dev/d4_jpeg`**：`camera_busy()` 只能降概率；并发未验证。进程异常强杀在 `OPEN_IRQ` 之后
   可能卡死拍照链路直到重启。拍照前先 `sw` 回滚最稳。
2. **仅 `scale=1`**：网页取景默认即 `scale=1`；其它 scale 在硬件模式下返回 400。
   需要其它 scale 时用 `--sw` 手动走软件 relay，或回滚 `sw`。
3. **不自动降级**：硬件初始化失败直接退出，`:8081` 会没有监听（不会悄悄变慢）；`hw` 脚本会检测监听失败并打印日志尾部。
   编码失败只跳过该帧并记 `hw encode FAIL #n`，连续失败应回滚。
4. **SMA / 内存**：启动固定占 839680 B SMA；正常 SIGTERM 退出 `SMA_FREE_PHYS` 返回 0、`delta=0`。
   相机空闲内存只有 ~7 MB，若异常退出或 SMA delta 非 0，先回滚 `sw`，必要时重启相机再观察。
5. **单观看端**：只能一个 `:8081` 客户端；多开标签页/刷新会让后连者排队等待。测试时先确认没人占用，
   不要踢掉用户连接。
6. **fps 上限**：脚本参数 `fps=25`、`pace_ms=40`；加固版实测 **24.4~24.6 fps / 888~897 KB/s**
   （中位 40ms、p90 45~47ms；`avg_send_us=1.5~2.7ms`，256KB `SO_SNDBUF`）。q70→q75n 约 37 KB/帧；
   想更省带宽可显式传较小 q（映射见上），但网页默认 URL 不带 q，走进程默认 q=70。
7. **割裂判定参数**：默认 `--settle-ms 25`（`NX_HW_SETTLE_MS`）；日志 `cap_reset` 大（>0）
   且 `cap_lat_ms ≥ settle_ms + 10` 表示相机分段写入被正确捕捉；`cap_skip`/`cap_to` 应接近 0。
   若日志 `cap_to` 持续增长（长时间无完整帧：静态场景或写入间隔 >25ms）可适当加大 `--settle-ms`
   或排查相机；不建议把 `--settle-ms` 降到 20ms 以下（12ms 已证实会割裂）。
8. **日志**：`--log /tmp/hwjpeg_proxy.log` 追加写，stderr 另存 `/tmp/hwjpeg_proxy.out`（两者内容基本相同）；
   每次连接结束一行 `conn end (...): ... frames=N (hw=.. sw=0 err=..) ... cap_wait_ms=.. cap_lat_ms=..
   cap_reset=.. cap_skip=.. cap_to=.. settle_ms=..`，每 5 s 一行 `progress`。

## 故障排查

```sh
# 1) 端口与进程
netstat -ltnp 2>/dev/null | grep -E ':(8081|8082) '
cat /proc/<pid>/cmdline | tr '\0' ' '; echo

# 2) 日志尾部与错误统计（正常只有启动信息、client connected / conn end，err=0）
tail -n 30 /tmp/hwjpeg_proxy.log
grep -nE 'FAIL|error|errno|SIG|pausing|resuming' /tmp/hwjpeg_proxy.log

# 3) 单帧硬件自检（先停掉 :8081 上的 hwjpeg_proxy，避免两个进程同时碰 /dev/d4_jpeg）
/mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm --selftest
```

- `:8081` 无监听：看日志尾部是 `[sma] SMA_ALLOC failed`、`[bma] ... mismatch`（会自动回退 copy）、
  `[init] hardware path init failed` 还是 `listen 8081 failed`；先 `sw` 回滚恢复取景。
- 首帧慢/卡住：默认 `--hw-timeout 2000`（每次等待约 1 s，最坏约 2 s）；`--verbose` 可看每帧耗时。
  若进程卡死无响应且 port 仍在，`kill` 不掉时注意不要用 `kill -9` 打断正在进行的硬件编码
  （可能留下 IRQ 未释放），优先 `sw` / 重启相机。
- 画面黑/无帧：先看 `di-camera-app` 是否一直占着 `/dev/d4_jpeg`（拍照或回放中），代理会暂停等待；
  退出拍照后应打印 `resuming`。仍无帧则检查 `/proc/<pid>/fd` 与 uptime 是否重启过。
- 画面割裂排查：确认运行的是加固版（启动日志含 `sig_bands=8 ... settle_ms=25`，连接汇总含
  `cap_reset/cap_lat_ms`）；若人为调低 `--settle-ms` 后复发，改回 25ms 或更高；日志里
  `cap_reset` 接近 0 说明长时间静帧/采样未覆盖写入，应结合 `--verbose` 每帧 `wait_ms/cap_lat_ms` 判断。
- 拍照失败或相机行为异常：立即 `sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh sw`，确认 `:8081` 恢复为
  `./mjpeg_proxy 8081 3 70 0 80`；若仍异常则重启相机（重启后默认就是软件代理）。
- 清理临时文件：测试用的 `/tmp` 辅助文件已清理；保留运行日志 `/tmp/hwjpeg_proxy.log`、`/tmp/hwjpeg_proxy.out`。
