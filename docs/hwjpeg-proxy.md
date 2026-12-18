# 硬件 JPEG 取景代理：`:8081` 从 `mjpeg_proxy` 切到 `hwjpeg_proxy`

2026-12-19 上机切换并验证。旧的软件代理 `/mnt/mmc/mjpeg_proxy` 原样保留，可一条命令回滚。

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
- **帧完成判定**：对每帧末尾 8 KB（底部 UV 行）均匀采样 24 个 32 位字做帧尾签名；签名变化后
  稳定 `SETTLE_MS=12 ms` 才视为完整新帧；多个缓冲同时就绪时取最新、丢弃更旧的。
- **默认只走硬件**：`hw_init()` 失败直接报错退出，**绝不自动降级软件 relay**。软件 relay 只能手动
  `--sw` 或 `NX_HW_SW=1` 开启（支持 `scale!=1`）；硬件模式下 `scale!=1` 返回 400。
  q 映射：`q<=42→q35n`、`<=56→q50n`、`<=68→q60n`、`<=78→q75n`、`<=84→q80n`、其余 `q85n`；
  `--table NAME` 可强制指定量化表。
- **单观看端**：已有客户端连接时不再 `accept`，后来者留在监听队列，当前连接断开后才接下一个
  （和旧代理一致，避免第二个页面把画面挤黑）。发送超时 0.5 s，卡住的客户端会被丢弃。
- **信号与资源**：`SIGTERM/SIGINT` 置停止标志 → 退出循环 → `SMA_FREE_PHYS` 归还两块 SMA、
  关闭 fd、`munmap`；`SIGPIPE/SIGHUP` 忽略。日志 `--log PATH` 追加写，同时写 stderr。
- **实验/诊断选项**：`--verbose` 每帧日志、`--copy` 禁用 direct、`--hw-timeout N`（libudd 等待超时，
  默认 2000，HZ=200 时每次等待 1 s，一次编码最多两次等待）、`--selftest` 单帧自检（不监听端口，
  可配 `--out PATH` 保存 JPEG）。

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

## 部署与文件

| 位置 | 路径 | 大小 | md5 |
|---|---|---|---|
| 本地构建产物 | `D:\nx300work\out\hwjpeg-proxy\hwjpeg_proxy.arm` | 40788 | `d799a05b68e7c55d83968ed95f991ed9` |
| 仓库源码 | `remote/tools/camera/hwjpeg_proxy.c` | 50142 | `4c21fb4f218ccc8d042d897c1fb37a80` |
| 仓库量化表 | `remote/tools/camera/qtables.h` | 13531 | `1f53df34b1d1a29bb180fe6c049412d8` |
| 仓库脚本 | `remote/tools/camera/start-hw-proxy.sh` | 4224 | `f4c68fd0ceb3dbbf72eb2ab891251b60` |
| 相机二进制 | `/mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm` | 40788 | `d799a05b68e7c55d83968ed95f991ed9` |
| 相机脚本 | `/mnt/mmc/nx-t-ui2/start-hw-proxy.sh` | 4224 | `f4c68fd0ceb3dbbf72eb2ab891251b60` |
| 旧软件代理（保留未动） | `/mnt/mmc/mjpeg_proxy` | 877532 | `428c22166c5cc9e4c9cfc62b05fc4f96` |

- 源码先在远程构建机 `/home/zui/nx300build/hwjpeg-proxy/` 用 `nxbuild.sh` + stock `libudd.so.3.1`
  + `-Wl,--allow-shlib-undefined` 编译；本地仓库源码 md5 与构建所用版本一致。
- 上机走匿名 FTP（根目录即 `/mnt/mmc`，目标 `/nx-t-ui2/`）：先上传 `*.new` → `md5sum` 校验与本地一致 →
  `mv` 成正式文件名 → `chmod +x` → `sync`。随后 `--selftest` 确认硬件编码链正常。
- 启动脚本（POSIX sh）：
  - `hw`（默认）：停掉 `:8081` 上监听的 `mjpeg_proxy` / `hwjpeg_proxy`（`netstat -ltnp` 取 PID +
    `/proc/<pid>/cmdline` 校验，不误杀其它服务），`cd /mnt/mmc/nx-t-ui2` 后
    `setsid nohup ./hwjpeg_proxy.arm 8081 1 70 25 80 --log /tmp/hwjpeg_proxy.log > /tmp/hwjpeg_proxy.out 2>&1 < /dev/null &`，
    等 `:8081` 监听；若 `:8082` 未监听且 `start-ui.sh` 存在则顺带拉起（本次 `:8082` 已在跑，未动）。
  - `sw`：停 `hwjpeg_proxy`，`cd /mnt/mmc` 后
    `setsid nohup ./mjpeg_proxy 8081 3 70 0 80 > /tmp/mjpeg_proxy.log 2>&1 < /dev/null &`，等 `:8081` 监听。
- 只写 `/tmp` 与 `/mnt/mmc/nx-t-ui2/` 下的新文件名；未改 `/mnt/mmc/autoexec.sh`，未写系统分区，未碰 `/dev/s5p-mfc`。

## 切换、重启与回滚

当前线上（2026-12-19 切换后）：`PID 3814 /mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm` 监听 `:8081`，
cmdline `./hwjpeg_proxy.arm 8081 1 70 25 80 --log /tmp/hwjpeg_proxy.log`；
`:80`（PID 370）、`:8781`（PID 737）、`:8082`（PID 1412）保持原进程。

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
6. **fps 上限**：脚本参数 `fps=25`；实际 22~24 fps，受单核与发送耗时影响（`avg_send_us` 高时略降）。
   q70→q75n 约 37 KB/帧；想更省带宽可显式传较小 q（映射见上），但网页默认 URL 不带 q，走进程默认 q=70。
7. **日志**：`--log /tmp/hwjpeg_proxy.log` 追加写，stderr 另存 `/tmp/hwjpeg_proxy.out`（两者内容基本相同）；
   每次连接结束一行 `conn end (...): ... frames=N (hw=.. sw=0 err=..) ...`，每 5 s 一行 `progress`。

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
- 拍照失败或相机行为异常：立即 `sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh sw`，确认 `:8081` 恢复为
  `./mjpeg_proxy 8081 3 70 0 80`；若仍异常则重启相机（重启后默认就是软件代理）。
- 清理临时文件：测试用的 `/tmp` 辅助文件已清理；保留运行日志 `/tmp/hwjpeg_proxy.log`、`/tmp/hwjpeg_proxy.out`。
