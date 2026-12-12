# 硬件编解码能力对接说明

> 用途：把当前实测到的上下文交给负责「硬解/硬编」的 agent，避免重复摸索。
> 设备：Samsung NX300（单核 ARM，Linux 3.x，glibc 2.13）

---

## 一、要解决什么问题

浏览器遥控页面的取景（MJPEG）和 OSD（相机菜单图层）现在是**两条独立链路**，
OSD 走的是「未压缩 RGBA 增量传输」，导致延迟 1.5～2 秒。

目标形态是：**OSD 图层合成到视频帧上，一次 JPEG 编码，一条 MJPEG 流推出去**。
这样传输量从 1.5 MB/帧 降到 40～60 KB/帧，OSD 和画面天然像素对齐。

瓶颈已经确认**不在编解码**，而在「未压缩像素的传输量」。但如果硬编能几乎零成本地
完成这一帧编码，那整条链路会非常轻。所以需要确认硬编的可用性和接入成本。

---

## 二、当前三条链路

```
:80   daemon（用户自己的项目 zui6/nx300-remote）
      /dev/mem → mmap LCD 视频缓冲 → NV12 → libjpeg → GET /api/v1/liveview/jpeg
      实测 800×480 原生，14 fps（scale=1）

:8081 mjpeg_proxy（用户自己的项目）
      轮询 :80 的 jpeg，包成 multipart/x-mixed-replace 推 MJPEG
      `GET /api/v1/liveview/jpeg?q=%d&scale=%d`（从 strings 看出）

:8781 nx-remote-controller（上游 nx300m-mod 的移植）
      OSD：POST /api/v1/osd/get，120 块（10×12，每块 80×40）RGBA 增量协议
      按键注入、相册、面板快捷键等
```

关键矛盾：**视频在 :80，OSD 在 :8781，两个进程各自只有一半。**

---

## 三、实测数据（2026-12-06，实机）

### OSD 接口

| 场景 | 耗时 | 数据量 |
|---|---|---|
| 稳态（画面无变化，0 块） | **30–50 ms** | 12 字节 |
| 全量（120 块全变） | **1670 ms** | **1,536,972 字节** |
| 普通接口 `/api/v1/health` | 70–160 ms | 几百字节 |

- 全量数据量核对：`120 × 80 × 40 × 4 + 12 = 1,536,012`，实测 1,536,972（含块头），吻合
- 带宽折算：`1.5 MB / 1.67 s ≈ 0.9 MB/s`

### 系统负载

```
MemTotal:      512092 kB
MemFree:        13836 kB     ← 只剩 13.5 MB
Cached:         44104 kB
nproc:          1            ← 单核
loadavg:        1.31 1.35 0.74
```

### 同分辨率对比

- 原始 RGBA：800×480×4 = **1.5 MB**
- JPEG（q85）：约 **40–60 KB**
- **差 30 倍以上**

---

## 四、已探明的硬件资源

### 设备节点（都存在，权限全开）

```
crwxrwxrwx  10, 111  /dev/d4_jpeg     ← 硬件 JPEG 编解码器
crwxrwxrwx  10, 252  /dev/s5p-mfc     ← 三星 MFC 多媒体编解码器
```

- 两者权限都是 `crwxrwxrwx`，**无独占锁**，用户态可直接 open
- `cat < /dev/d4_jpeg` 返回 0，设备存在且可访问

### 相关库

```
/usr/lib/libd4c.so -> libd4c.so.0.19     ← 疑似 DRIMe4 芯片支持库
/usr/lib/libjpeg.so.8 -> libjpeg.so.8.3.0 ← 软件 libjpeg（已在用）
```

### 一个重要的现状发现

上游后端 `capture()` 里合成路径是这样的：

```c
if (!overlay && !lcd_video_read(width,height)) return 0;   // 读视频平面
...
rgba[0]=clamp_rgb(pixel[2]+(video[0]*(255-alpha)+127)/255); // 叠视频
```

而 `lcd_video_read()` 读的是 `/var/run/nx300m-lcd-video-N.yuv`：

```
$ ls /var/run/nx300m-lcd-video-*.yuv
ls: No such file or directory      ← 文件根本不存在
```

`lcd_video_read()` 在 state==0 时返回 1（注释写着 "Stock X11-only screens also
remain usable"），`screen_video` 全 0。所以**合成出来的"画面"其实是 OSD 叠在纯黑上**。

实测抓帧验证：近黑像素占 **88.1%**，平均亮度 16.4 —— 确认没有真实取景内容。

**结论：NX300 上后端拿不到视频平面，视频只有用户自己的 daemon 有（走 /dev/mem）。**

---

## 五、要问的问题

### A. 硬编能力本身

1. 你说的「硬解」，具体用的是 `/dev/d4_jpeg` 还是 `/dev/s5p-mfc`？
   还是通过 `libd4c.so` 调的？
2. 是**编码**（RGB/YUV → JPEG）还是**解码**（JPEG → RGB）？
   本次需要的是**编码**方向。
3. 有没有可复用的代码/示例/头文件？哪怕是一段 ioctl 调用序列也好。
4. 实测单帧 800×480 的编码耗时和 CPU 占用是多少？（软件 libjpeg 约 30–50 ms）

### B. 接口约束（决定能不能接进来）

5. 输入格式要求是什么？NV12 / YUYV / RGB888 / RGBA？
   daemon 侧现在拿到的是 **NV12**，OSD 图层是 **RGBA**，
   如果要合成，中间需要一次格式转换——这一步谁做、代价多大？
6. 输出是不是标准 JPEG（JFIF）？能否直接塞进 multipart MJPEG？
7. **色度采样支持 4:4:4 或灰度吗？**
   这点很关键：OSD 是 8–10 px 的小字，4:2:0 下采样会让文字发糊。
   如果只能 4:2:0，需要评估文字可读性。
8. 有没有分辨率/对齐要求？（800×480 是 16 对齐，应该没问题，但要确认）

### C. 工程可行性（这台机器资源很紧）

9. 硬编需要多大的 DMA / 连续内存缓冲？
   相机 `MemFree` 只剩 **13.5 MB**，如果硬编要预分配大块 CMA 可能直接失败。
10. 硬编是阻塞调用还是可以异步？调用期间会不会锁住整个 SoC？
11. 能否和相机原生的拍照 JPEG 编码**并发**？
    （相机本身拍照时也在用硬件 JPEG，可能抢设备）
12. 如果硬编不可用（被占用 / 驱动不暴露 ioctl / 内存不够），
    软件 libjpeg 编一帧 30–50 ms 是否可接受？
    按目标 10–15 fps（67–100 ms/帧）算，软编其实够用。

### D. 架构选择

13. 你倾向哪种合成位置？
    - **(a) 在 daemon 里合成**：daemon 已有视频（/dev/mem），需加 X11 `XGetImage` 取 OSD 层
    - **(b) 在 nx-remote-controller 里合成**：它已有 OSD（X11），需加 /dev/mem 取视频
    - **(c) 独立合成进程**：两边都读，但多一次拷贝 + 多一份内存（13.5 MB 下偏紧）

    我的判断是 (a)，因为 daemon 已经在做「取帧 → 编码」的完整闭环，
    加一步 alpha 合成最自然，也不用动 :8781 的按键注入逻辑。

---

## 六、如果硬编不可用，备选顺序

1. **软编 + 合成**（推荐）：一次 libjpeg 编码 30–50 ms，传输 40–60 KB，延迟降到 ~100 ms
2. **降轮询频率**：`osd.js` 现在 50 ms 一次（`controller.js:254`），改 200 ms 可立刻降 4 倍 CPU
3. **只传 OSD 不传视频**：`?overlay=1`（源码支持，但卡上旧二进制不认，需重编）

---

## 七、给对接 agent 的一句话总结

> NX300 上 `/dev/d4_jpeg` 和 `/dev/s5p-mfc` 都在，权限全开，`libd4c.so.0.19` 也在。
> 需要确认的是：能不能用它们把一帧 800×480 的「NV12 视频 + RGBA OSD 合成图」
> 编成 JPEG，以及要多少内存（这台机器只剩 13.5 MB 可用）。
> 如果不行，软件 libjpeg 30–50 ms 也够用，不必强上硬编。
