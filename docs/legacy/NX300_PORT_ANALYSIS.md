# NX300M Mod → NX300 1.45 移植：离线分析（修订版）

> 日期：2026-12-05
> 范围：**离线分析，不接触相机**。LUT 后端（拍照 + 取景）视为已完成；本轮重点回答"Metol 主菜单 / LUT 面板怎么落到 NX300"。
> 上游：`YeJianbo/nx300m-mod` @ `918c916`
> 目标：`zui6/nx300-lut-port` @ `51c38b2`（NX300 1.45）

---

## 0. 结论（修订）

前一版把"NX300 没有启动入口"当成前提，这是错的。实际情况：

1. **NX300 的 SD 卡 `autoexec.sh` 会自动执行。** 交接文档里有 NX300 上的真实 `autoexec.sh`：它已经启动过 `nx-remote-controller`（`:8781`）、`mjpeg_proxy`（`:8081`）、`wifi-guard`，并调用过 `nx300m-mod/mfw-service-entry.sh`。**不需要 MFW，也不需要改 rootfs 的启动包装器。**
2. **菜单/LUT 面板的唤起链不依赖 `LD_PRELOAD`。** 上游的 `nx-remote-controller` 内置了一个**被动 evdev 监听**（`menu_key.h` + `panel_shortcut.h`）：检测 `Custom`/`Fn` 长按，然后 `exec` 面板脚本。`autoexec.sh` 里只要设 `NX_REMOTE_PANEL_SHORTCUT=1`、`NX_REMOTE_PANEL_KEY=custom` 即可。
3. 所以菜单这条路是：**autoexec → 遥控服务 → evdev 长按 → `mfw-panel.sh` → `nxui.arm`**，全程独立进程，不碰相机进程内存。
4. 真正需要 `LD_PRELOAD` 的只剩参数类 `.so`（曝光、快门限制、色彩风格、手动镜头、Quick Share 菜单）。它们可以放到菜单之后再做；而且既然 `autoexec` 能在开机早期跑，是否能把 `LD_PRELOAD` 传给随后启动的 `di-camera-app`，值得用一次实验确认——如果成立，`.so` 全家桶也能低成本过去。

**一句话：先做菜单，它不欠任何机制债；`.so` 那批再单独解决。**

---

## 1. 两个项目的现状

### 1.1 上游 NX300M（`src/nx300m-mod` @ `918c916`）

| 项 | 值 |
|---|---|
| 规模 | 1,614 文件 / 28 MB |
| 相机端 | C 126 个、C++ 85 个（C++ 主要是 NXConnect 的 LibRaw） |
| 核心 UI | `mod/metol/nxui.c` 2,736 行 |
| 遥控服务 | `mod/metol/remote/remote.c` 1,299 行 |
| 部署 | `mod/deployment/mfw/*`，依赖 SD `autoexec.sh` |

四类组件：

| 类型 | 例子 | 进相机的方式 | NX300 可用性 |
|---|---|---|---|
| A. ptrace RAM blob | 拍照 LUT、ABI7 取景 LUT | loader 远程 `mmap2` + 写 GOT/虚表 | ✅ 已打通 |
| B. `LD_PRELOAD` `.so` | 曝光、快门限制、色彩风格、手动镜头、Quick Share 菜单、拨盘动画 | 启动时 `LD_PRELOAD`，`.so` 里 `dlsym` + 打函数头 | ⚠️ 机制待验证 |
| C. 独立 ARM 进程 | `nxui.arm`、`nx-remote-controller.arm`、`lut_engine.arm` | 从 SD/tmpfs 直接 exec，连 X11 | ✅ autoexec 可拉起 |
| D. 手机 App | NXConnect | 走 C 类服务的 HTTP API | ✅ 依赖 C |

### 1.2 NX300 目标工程（`work/nx300/nx300-lut-port` @ `51c38b2`）

| 项 | 状态 |
|---|---|
| 拍照 LUT | ✅ 实机出片（黑白测试表） |
| 普通取景 LUT（ABI7 Session S2） | ✅ 实机目视确认，1,522 帧 / `s2_path=1` / 错误 0 |
| 注入方式 | telnet root shell + ptrace，手动 apply |
| 启动入口 | ✅ SD `autoexec.sh`（已在 NX300 上跑过服务） |
| 控制接口 | `sf-loader.arm apply/hot-apply/status/restore`，表由命令行传入 |

---

## 2. 菜单/LUT 面板的完整启动链（本轮重点）

### 2.1 上游的真实链路

```
autoexec.sh
  └─ nx-remote-controller.arm --listen 0.0.0.0:8781
       ├─ panel_shortcut_init()        # 读 NX_REMOTE_PANEL_SHORTCUT / NX_REMOTE_PANEL_KEY
       ├─ menu_key_poll()              # 被动读 /dev/input/event0（或 /dev/event0）
       └─ 检测到 Custom 长按
            └─ exec mfw-panel.sh
                 └─ exec bin/nxui.arm --mfw-services --root <panel> \
                        --font-file /usr/share/fonts/SDIC_GP_US_20120720.ttf
```

关键源码：

| 文件 | 作用 |
|---|---|
| `mod/metol/remote/menu_key.h` | 被动 evdev 监听，不 grab、不注入；扫描 `/dev/input/event0`、`/dev/event0`、`event1` |
| `mod/metol/remote/panel_shortcut.h` | 长按判定 + 启动 `mfw-panel.sh` / `lut-panel.sh` |
| `mod/deployment/mfw/fn-panel.sh` | 面板启动器；校验字体、`gui_mfw.NX300M`、`nxui.arm` |
| `mod/metol/nxui.c` | 800×480 Nuklear UI，创建原厂窗口的 override-redirect 子窗口，拿焦点 |
| `mod/metol/panel_input.h` | X11 按键 + `/dev/event0` 半按快门（code 125） |

**这条链没有任何一处需要改相机进程内存**，所以 NX300 可以直接用。

### 2.2 NX300 上需要改的四段

| 段 | 现状 | NX300 要做什么 |
|---|---|---|
| `autoexec.sh` | 已有真实样例 | 加 `NX_REMOTE_PANEL_SHORTCUT=1`、`NX_REMOTE_PANEL_KEY=custom`，指向 SD 上的服务 |
| `nx-remote-controller.arm` | 针对 NX300M 编译 | 用 NX300 的 `libjpeg.so.8` / X11 / libc 重编；屏幕源先用 X11 抓屏 |
| `mfw-panel.sh` | 校验 NX300M 字体与 `gui_mfw.NX300M` | 改路径、字体回退、品牌字符串 |
| `nxui.arm` | 假设 X 屏 480×800 竖屏 | **加横屏分支**（见 2.3） |

### 2.3 唯一的硬编码假设：X 屏是竖屏

`nxui.c` 初始化时：

```c
width = 800; height = 480;
if (DisplayHeight(display, screen) < width || DisplayWidth(display, screen) < height) {
    fprintf(stderr, "NX300M raw display must be at least %dx%d\n", height, width);
    return 4;
}
...
window = XCreateWindow(display, panel_parent, 0, (panel_parent_height - width) / 2,
                       (unsigned)height, (unsigned)width, ...);   /* 480 宽 × 800 高 */
```

它要求 X root 至少 **480 宽 × 800 高（竖屏）**，窗口按 480×800 创建，绘制内容 800×480，present 时旋转。

NX300 的物理屏是 800×480（`capture_osd()` 断言 OSD 返回 `800,480,80,40`），但 **X11 root 的横竖方向没有实测过**。两种可能：

- 若 X root 也是 480×800（与 NX300M 相同）→ 现有代码直接可用，只需改路径/字体。
- 若 X root 是 800×480（横屏）→ 现在的几何检查会直接退出，必须加横屏分支：窗口按 800×480 创建、present 不做旋转。

**这是 M1 的第一个要验证的点，跑一次 `nxui.arm --dry-run` 看 `PANEL_DISPLAY raw=…` 即可。**

---

## 3. 逐模块移植矩阵（修订）

图例：✅ 已完成 / 🟢 低风险 / 🟡 需适配 / 🔴 需先解决 preload / ⛔ 暂不做

| # | 功能 | 源码 | 机制 | NX300 结论 | 规模 |
|---|---|---|---|---|---|
| 0 | 拍照 3D LUT | `runtime/lut_live_loader.c`、`lut_ram_blob.c` | ptrace blob | ✅ 已完成 | — |
| 1 | 取景 3D LUT（ABI7） | `runtime/smartfilter_*` | ptrace blob | ✅ 已完成 | — |
| 2 | **MOD 主菜单 / LUT 面板** | `mod/metol/nxui.c` | 独立 X11 进程 | 🟡 可移植；X 方向 + 路径 + 品牌 + LUT 适配 | M |
| 3 | **Custom 键唤起** | `menu_key.h` + `panel_shortcut.h` | 遥控服务内置 evdev | 🟢 链路现成；验证设备/键码 | S |
| 4 | LUT 引擎 / 风格库 | `mod/metol/lut_engine.c`、`looks/` | 独立进程 | 🟡 需把 `/var/run` 协议接到 NX300 loader | S–M |
| 5 | 网页遥控 / MJPEG | `mod/metol/remote/remote.c` | 独立进程 | 🟡 X11 抓屏 + `libjpeg.so.8` | M |
| 6 | NXConnect | `mod/nxconnect/` | 手机 App | 🟢 依赖 #5 | S |
| 7 | 曝光 / ISO | `runtime/exposure_controls.c` | `LD_PRELOAD` `.so` | 🔴 逻辑可复用，机制待验证 | M |
| 8 | 快门限制 / 拨盘 / 菜单键 | `shutter_limit.c`、`camera_firmware_mod.c` | `LD_PRELOAD` `.so` | 🔴 同上；CAPPGUI 符号齐全 | M |
| 9 | 色彩风格 | `color_style.c` 等 | `LD_PRELOAD` `.so` | 🔴 同上 | M |
| 10 | 手动镜头 | `manual_lens_cs.c` 等 | `LD_PRELOAD` `.so` | 🔴 同上，变量最多 | L |
| 11 | Quick Share | `gallery_share.c` + Rust | `LD_PRELOAD` + 原生服务 | 🔴 同上 + Wi-Fi P2P | L |
| 12 | 开机服务编排 | `mod/deployment/mfw/*` | `autoexec.sh` | 🟢 已证明可跑 | S |
| 13 | Windows 安装器 | `tools/nx300m_installer.py` | PC 端 | 🟢 后期 | S |

---

## 4. 菜单移植的具体工作项（M1）

### 4.1 构建

上游 `tools/build_metol.py` 用 `arm-linux-gnueabi-gcc`，显式链接：

```
libX11.so.6  libXext.so.6  libXtst.so.6  libfreetype.so.6
libc-2.13.so  librt.so.1
```

NX300 侧：

- `libc-2.13.so` 与 NX300M **逐字节相同**（`a3605b6e…`），无风险。
- `libX11` / `libXext` / `libXtst` 在 NX300 的 `DT_NEEDED` 里已确认存在。
- `libfreetype` 需上机确认（EFL 字体栈通常会带）。
- 先直接用 NX300M 的 rootfs 库编译；若运行时报符号版本错，再从 NX300 拉库重编。

### 4.2 屏幕方向

在 `nxui.c` 加一个运行时判定：

```c
landscape = DisplayWidth(display, screen) > DisplayHeight(display, screen);
```

- `landscape`：窗口 800×480，位于 (0,0)，present 跳过旋转。
- 否则：保持现有 480×800 路径。

改动集中在：几何检查、`XCreateWindow` 的宽高、`nxui_ximage.h` 的 present 分支。**不要动 NX300M 的竖屏路径**，用分支隔离。

### 4.3 字体

启动脚本已经支持 `--font-file`。优先级：

1. `/usr/share/fonts/SDIC_GP_US_20120720.ttf`（原厂）；
2. 若不存在，用 SD 包里自带的开源 TTF（freetype 可读 SD 路径）；
3. 再不行，用 `nk_xfont_create` 走 fontconfig 匹配。

### 4.4 路径与品牌

- 增加 `NX300_MOD_ROOT` 作为 `NX300M_MOD_ROOT` 的别名；默认根目录 `/mnt/mmc/nx300`（或沿用 `/mnt/mmc/nx300m-mod`，减少改动）。
- 用户可见的 `NX300M` 字符串改成 `NX300`；环境变量名保持兼容，避免大面积改脚本。

### 4.5 LUT 控制适配（关键）

上游 `lut_engine.c` 的协议是：

```
写 /var/run/nx300m-lut-selection
写 /var/run/nx300m-lut-preview-table.d4lut
写 /var/run/nx300m-lut-generation
```

NX300 的两个 loader **不读这些文件**。需要一层适配：

| 面板动作 | NX300 实际调用 |
|---|---|
| 选风格 / 调强度（取景） | `sf-loader.arm hot-apply --pid <pid> --blob sf-ram.bin --table <look>.bin --look <id> --strength <n>` |
| 关闭取景 LUT | `sf-loader.arm restore --pid <pid>`（或 `stock`） |
| 拍照 LUT 开关 | `lut.arm apply --pid <pid> --blob blob.bin` / `lut.arm restore` |
| 状态查询 | `sf-loader.arm status --pid <pid>` |

两种实现：

- **改 `lut_engine.c`**：在写 `/var/run` 之后，额外 `fork/exec` 上述命令；保持原协议，NX300 专用分支。
- **加一个 watcher 守护进程**：监听 selection 文件变化，调用 loader。面板不用改，但多一个进程。

推荐前者：改动集中、时序可控；面板的"保存/应用"本来就有明确的提交点。

### 4.6 唤起

`autoexec.sh` 里：

```sh
export NX_REMOTE_LISTEN=0.0.0.0:8781
export NX_REMOTE_PANEL_SHORTCUT=1
export NX_REMOTE_PANEL_KEY=custom
/mnt/mmc/nx300/remote/nx-remote-controller.arm --listen "$NX_REMOTE_LISTEN" &
```

需要确认：

- `/dev/input/event0` 或 `/dev/event0` 是否存在、可读；
- `Custom` 键的 evdev code 是否与 NX300M 相同（`menu_key.h` 里按名字/能力扫描，可能要加 NX300 的键码）；
- 面板启动后能否拿到焦点（它创建原厂窗口的子窗口）。

### 4.7 打包

SD 目录建议：

```
/mnt/mmc/nx300/
  autoexec.sh
  bin/nxui.arm
  bin/nx-remote-controller.arm
  bin/sf-loader.arm
  bin/lut.arm
  panel/gui_mfw.NX300
  panel/mfw-panel-actions.sh
  looks/*.d4lut
  fonts/*.ttf
```

---

## 5. 里程碑

| 阶段 | 目标 | 验收 |
|---|---|---|
| **M1a** | `nxui.arm` 在 NX300 上出画面 | `PANEL_DISPLAY raw=…` 日志 + 屏幕可见菜单 |
| **M1b** | Custom 长按唤起/退出 | 取景界面长按 Custom 出菜单，MENU 返回 |
| **M1c** | LUT 选择接到 NX300 loader | 面板选风格 → 取景变色；关闭 → 恢复原厂 |
| **M2** | 网页遥控 | `:8781/remote/` 可开，`/liveview.mjpg` 出流，按键注入可用 |
| **M3** | 参数类 `.so` | 先验证 autoexec 的 `LD_PRELOAD` 是否能传给 app；不能则走 ptrace |
| **M4** | 手动镜头 / Quick Share | 按价值逐个移植 |

---

## 6. 上机验证清单（按顺序）

1. `ls -l /dev/input/ /dev/event0`：确认按键设备。
2. `cat /proc/bus/input/devices`：确认 Custom 键的 name/code。
3. `ls /usr/share/fonts/`：确认原厂 TTF。
4. `ls /usr/lib/libfreetype* /usr/lib/libjpeg*`：确认运行库。
5. 跑 `nxui.arm --dry-run`，读 `PANEL_DISPLAY raw=…`：确认 X 方向。
6. 跑 `nx-remote-controller.arm`，看 `panel_shortcut` 日志：确认长按能触发。
7. 确认 `sf-loader.arm hot-apply` 在面板调用下的耗时与停窗。
8. 确认拍照 LUT 与取景 LUT 同时开启时的资源冲突。

---

## 7. 风险

- **X 方向未知**：横屏分支必须做，且不能破坏竖屏路径。
- **字体/库缺失**：freetype、libjpeg、原厂 TTF 任一缺失都要有回退。
- **焦点竞争**：面板是原厂窗口的子窗口，拿焦点可能影响原厂按键；上游用 `RevertToParent` 处理，NX300 需实测。
- **LUT 双 loader 协调**：拍照 LUT 与取景 LUT 是两条独立链，面板的"开/关"要同时管两条，避免只关一条。
- **看门狗**：`hot-apply` 仍走 ptrace，0.3–0.6 秒冻结；连续调强度要节流。
- **许可**：Metol 是 AGPL-3.0，衍生作品需保持 AGPL。

---

## 8. 结论

**菜单/LUT 面板是当前性价比最高的移植目标**：它不依赖 `LD_PRELOAD`，启动链在 NX300 上已经被 autoexec 验证过，剩下的只是"构建 + 屏幕方向 + 字体 + LUT 适配"四件事。先把它跑起来，NX300 就从"命令行注入 LUT"变成"机内菜单选 LUT"，这是用户能直接感知的一步。

参数类 `.so` 是第二阶段的问题，核心是回答"autoexec 能不能把 `LD_PRELOAD` 传给随后启动的 `di-camera-app`"。这一个实验决定它们是"重编译即可"还是"要改写成 blob"。

---

### 附：本地路径

```
src/nx300m-mod/                                  # 上游源码（918c916）
work/nx300/nx300-lut-port/                       # NX300 工程（51c38b2）
work/nx300/nx300-lut-port/smartfilter-s2/stock/  # 8 个 NX300 原厂库样本
work/nx300/artifacts/                            # 迁移过来的诊断/构建中间物
```

---

## 9. 上机进展（本轮实测）

### 9.1 M1 菜单 / LUT 面板 — 已完成

Custom 长按唤起 Metol 菜单、LUT 页列表、风格切换全部实机可用。面板跑在
`/tmp/nx300m-mfw/runtime`（RAM staging），数据根靠 `mfw-panel.sh` 的
`NX300M_MOD_SOURCE_ROOT=/mnt/mmc/nx300m-mod` 指回 SD。

### 9.2 拍照 LUT — 已接进菜单，待一次成片确认

诊断出的关键事实：

| 事实 | 证据 |
|---|---|
| 拍照 LUT 与取景 LUT 打的是**不同库** | 拍照 → `libiq-fw-slpcam.so` 的 `ipcs_3d_lut` GOT；取景 → `libcapture-fw-slpcam-nx300.so` 的 SmartFilter 链 |
| 两条链**共用同一个选择文件** | `/var/run/nx300m-lut-selection`，格式 `<代次> <table.d4lut> <强度>` |
| 两者共存**不会**导致重启 | 同时驻留后 uptime 连续 1294→1565s，`sf-loader fault=0`、`lut.arm ready=true` |
| 之前重启的真实原因 | 旧 shim 在**每次**菜单切换都重跑 `lut.arm apply`，每次都触发 0.3–0.6s 全线程冻结，叠加看门狗 |

因此新 shim（`work/nx300/panel/shims/lut_engine.arm`）的设计是：

1. `sf-loader hot-apply` 照旧处理取景（`stop_windows=0`，无冻结）；
2. 拍照钩子**每个相机进程只装一次**，幂等标记用 `pid + /proc/PID/stat 第 22 字段（starttime）`。
   只用 pid 不可靠 —— 这台机器 `di-camera-app-nx300` 两次开机都是 pid 265；
3. 之后换风格只 bump 代次，两条链各自在下次 `Update` / 下一帧自动读到新表。

注入实测：`EXIT rc=0 stage=slot-commit`、`hooks_installed:true`、`ready:true`、
停窗 0.556s、`slot_update/slot_lut` 已指向 blob 区域。

成片判定的历史基准：`SAM_0693.JPG`（11-29，用 `lut.arm` 直接注入时拍摄）
通道离散度 0.00、灰像素 100% —— 纯黑白。而今天菜单切换期间的
`SAM_0694~0700` 离散度 12~20、灰像素 6~16% —— 彩色，说明当时拍照链没接上。

### 9.3 M2 网页遥控 — 部分可用，MJPEG 需重建后端

实测可用（`/api/v1/camera/info` 的 capability 矩阵）：

| 能力 | 状态 |
|---|---|
| 网页 UI（`http://<ip>:8781/`） | 可用：13 KB `index.html`，中文标题「NX 远程控制器」 |
| 相册 / 预览 / 回写 / 原图备份 | 可用 |
| 按键注入 `/api/v1/input/inject` | 可用 |
| keep-alive / OSD / 诊断 | 可用 |
| **MJPEG 取景流** | 不可用：`capabilities.liveview=false` |

根因：**卡上部署的 `nx-remote-controller.arm`（705,216 B，`service_revision=20261031-fn-evdev`）
是上游 NX300M 的旧预编译产物**，二进制里根本没有 `/liveview.mjpg` 路由
（`strings` 只有 `screen_video` / `screen_opaque`，无 `x-mixed-replace`）。
当前源码 `mod/metol/remote/remote.c:1163` 已有该路由，重编即可。

重建所需：mongoose 单文件、`nx-remote-controller-daemon` 的
`nx_model.c/status.c/util.c/command.c`、`metol/test_server/nxui/nxui_model.c`、
以及从相机只读拉取的 `libX11.so.6 / libXtst.so.6 / libjpeg.so.8 / libpthread.so.0 / librt.so.1`。
构建机 `192.168.1.119` 已确认可联网（GitHub 返回 200）。

另注：网页入口是 `/`，不是早期假设的 `/remote/`。

### 9.4 M3 参数类 `.so` — 架构问题已定论：必须走 ptrace

只读实验结论：

- `di-camera-app-nx300` 的 **ppid = 1（init）**，环境在开机时即固定；
- `autoexec.sh` 是独立分支，且在启动 mod 服务前显式
  `unset LD_PRELOAD LD_AUDIT LD_LIBRARY_PATH`；
- `/proc/265/environ` 26 个变量中**没有任何 `LD_*`**。

所以上游「启动包装器 → `LD_PRELOAD` `.so`」在 NX300 上**不可能**成立，
不存在"重编译即可"的捷径。曝光 / ISO / 快门限制 / 色彩风格 / 手动镜头
必须改写为 ptrace 注入的 in-process agent：

1. 复用已验证的 ptrace 机制（远程 `mmap2` + GOT/虚表槽改写，停窗 0.3–0.6s）；
2. 把 `runtime/exposure_controls.c` 的**逻辑**编成位置无关 blob，注入后常驻；
3. 与相机原生 setter 的连接改为运行时符号解析，而不是链接期符号。

这是剩余工作量最大的一块，建议单独立项。

### 9.5 其他已确认

- `custom_key` 在 NX300 上是 `context-unavailable / accessor-mismatch`（原厂 accessor 偏移不同），
  但 `menu_key` 路径 `ready`、`helper_pid` 有效，Custom 长按唤起面板可用。
- `x11.helper_running=false`，屏幕镜像的 X11 helper 未拉起，与 MJPEG 缺失一致。
- `/var/run` 在这台相机上是**可写分区、重启不清**，所以
  `nx300m-lut-selection` 会跨重启保留 —— 但开机后不会自动重新注入，
  需要一次菜单操作或手动 apply。
