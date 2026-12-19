# NX300（固件 1.45）上游 nx300m-mod 移植剩余清单（Backlog）

- 日期：2026-12-19（离线更新：纳入最新 `m-mode-prefman-design.md` 与 QView P2 进展）
- 范围：**只读核对 + 离线草稿 + 最新进展归并**。18:2x 仅做 `ls`/`md5sum`/读 `/proc`/PC 侧只读 GET；18:31 设计文档记录了 `prefman get` 实机只读事实；之后相机电量偏低（`battery_level 1`，可能随时关机），未再连接相机，未写相机、未启停服务、未 kill、未占 `:8081` 取景流、未本地编译。
- 上游参考：`D:\nx300work\nx300m-mod`（本地克隆 `7a82f91`；仓库内 submodule `upstream/nx300m-mod` 同文件）与 `docs/legacy/NX300_PORT_ANALYSIS.md`（#0–#13 矩阵 + 第 9 节上机进展）。
- 最新进展文档：`D:\nx300work\out\m-mode-prefman-design.md`（M 档 prefman 主设计 + `m-mode-draft/` 模块/脚本草稿）、`D:\nx300work\out\qview-next-steps.md` + `D:\nx300work\out\qview-draft\`（QView P1/P2 草稿与报告；用户口径：**已推进到 P2，功能通过、性能待优化**）。
- 历史规划：`D:\nx300work\out\m-mode-remote-plan.md`（A/B/C 路线）、`D:\nx300work\out\multi-nx-camera-control-analysis.md`（路线 D：prefman + st key）。
- 最高性价比草稿：`D:\nx300work\out\nx300-porting-draft\`（`nx-expctl`：不重编 daemon 的 M 档 prefman 独立进程版）+ `D:\nx300work\out\m-mode-draft\`（设计文档的 daemon 模块版：`prefman_ctl.c/.h`、`api_server_prefman.c.patch`、`prefman_tune.py`）。

---

## 0. 结论摘要

1. **已真正可用**：Custom 长按 MOD 面板、LUT 核心（拍照 + 取景 S2 + 面板选风格/预览/关闭）、Custom 菜单键唤起（8781 `menu_key ready`，helper_pid 有效）、网页取景（`:8081` hwjpeg 50fps + `:8082` UI overlay + `:80` 参数/注入/相册）、按键注入、快门/对焦/触控、`:8781` 相册/预览/回写/原图备份。
   **最新进展**：① M 档 prefman 远程调参已完成离线主设计 + 两套代码草稿（`m-mode-prefman-design.md`/`m-mode-draft/` 的 daemon 模块版与 `nx300-porting-draft/` 的独立工具版），实测 `0x08=58 / 0x10=91 / 0x18=18 / 0x64=6 / 0x6c=16` 与 `/api/v1/params` 编码吻合；**尚未上机写验证**。② QView 快速预览已推进到 **P2 功能通过、性能待优化**（`out/qview-draft/` 的 in-place CPU 软 3D LUT + GOT `Publish` hook + `qview_live_loader.c`；报告 `out/qview-next-steps.md`）。
2. **“部分可用/用不了”的根因不是单一，分四类**：
   - **缺机制**：上游 `LD_PRELOAD` `.so` 全家桶在 NX300 已定论不成立（`di-camera-app` ppid=1、环境开机固定、autoexec 显式 `unset LD_PRELOAD LD_AUDIT LD_LIBRARY_PATH`，第 9.4 节）。曝光增强/快门上限/色彩风格/拨盘动画/无镜头无线/Quick Share 菜单必须改写成 **ptrace 注入 agent**（或放弃）。
   - **缺启动入口（仅重启后）**：`:8082` OSD 与 `:8081` hwjpeg 当前是重启后**手动**拉起的；autoexec 不能改，但 `/mnt/mmc/remote/start.sh`（autoexec 已调用、SD 上的自有脚本）可作为合法 hook 点（§4 P0）。
   - **缺库/缺二进制**：Quick Share 的原生服务 `nx-quickshare-armv7` 不在相机运行目录，公开仓库也没有其源码/构建；8781 旧二进制缺 `/liveview.mjpg` 等新路由（需重编上游 controller）。
   - **单纯没搬代码/没部署**：手动镜头“无镜头释放”（上游 `manual_lens_release.sh`，纯 prefman，未复制到 SD）；`fn-panel/lenses.txt` 未部署导致面板镜头预设为空；NX300 定制脚本/`lut_engine.arm` shim 只在 SD、未入库；LUT 开机自动恢复未接通。
3. **推荐顺序（详见 §4）**：**P0 重启持久化 + 资产备份/入库（最低风险、立即见效；需先充电）→ P1 M 档远程调参 prefman 草稿上机（Phase 0 只读→Phase 1 bounce→Phase 2 单字段；先在独立工具版与 daemon 实验版中选一条）→ P2 手动镜头无镜头释放 + `mode_dial_x11` 拨盘锁定试探 → P3 需 ptrace 的单点实验（建议先快门上限）→ P4 QView 性能优化与共存复验（P1/P2 功能已通过）→ P5 重建 8781/热点/NXConnect**。Quick Share、原厂菜单 NXMOD 入口、切档动画、换镜偏绿不建议当前投入。
4. **最高性价比项**：**M 档远程曝光调参（prefman + st key 路线 D，独立进程）**——用户价值最高且不需要 LD_PRELOAD/ptrace，不碰生产 daemon/系统分区，可回滚；已备好两套离线草稿：`out\nx300-porting-draft\`（不重编 daemon 的 `nx-expctl`，详见 README/verify-plan）与 `out\m-mode-draft\`（设计文档 §12 的 daemon 模块/脚本版）。**注意**：设计与草稿均未上机写；先充电、只读 Phase 0、按单字段渐进验证，且测后先回滚再关机（防 `prefman.sh --stop` flush，设计 §11.1）。

---

## 1. 2026-12-19 相机只读快照（判断依据）

### 1.1 运行状态

| 项 | 观测 |
|---|---|
| 模式 | 转盘 M（`:8082/api/v1/camera/status` 的 `mode:"M"`；`d4keys-polled/mode=9`） |
| `:8082` 参数 | 18:2x 快照：`iso=3200, iso_max=3200, shutter=1/60, tv16=96, aperture10=35, av16=58`；设计文档 18:31 记录：`iso=3200, shutter=1/50, tv16=91, aperture10=35, av16=58`（用户设置可能变化，以当场为准） |
| prefman 只读实测（18:31 设计文档） | `get 1 0x08=58`（F3.5）、`0x10=91`（1/50）、`0x18=18`（EV 索引，OSD 映射待确认）、`0x64=6`（ISO 3200 整档）、`0x6c=16`（ISO 1/3 档索引，3200）；`:8082 /api/v1/fields`：`ev=18@0x4df5c8, iso_idx=6@0x4df648, iso_idx_max=16@0x4df64c`（后者实为 1/3 档索引） |
| 电量 | 18:2x 之后用户反馈 `battery_level 1`、图标红（可能随时关机）；上机验证前先充电/稳定供电 |
| `:80` | PID 370 `/mnt/mmc/remote/nx-remote-controller-daemon`（旧 0.9 构建，2456868 B） |
| `:8781` | PID 753 `/tmp/nx300m-mfw/runtime/bin/nx-remote-controller.arm --listen 0.0.0.0:8781 --web-root /tmp/nx300m-mfw/runtime/web_root ...`，`service_revision=20261031-fn-evdev`（705,216 B 旧 NX300M 预编译） |
| `:8781` capabilities | `osd/input/gallery/gallery_preview/gallery_writeback/gallery_original_backup/screen_mirroring/key_input/keep_alive = true`；**`liveview/sensor_liveview/lcd/lcd_control/silent_shutter/time_sync/quickshare_native/exposure_status/iso_controls/shutter_limit/color_style/chroma_style/contrast_style/sharpness_style/source_rgb_style/picture_wizard/dial_lock/looks/lut_selection/recipes/recipe_style = false`** |
| `:8081` | PID 1483 `./hwjpeg_proxy.arm 8081 1 70 50 80 --settle-ms 12 --log /tmp/hwjpeg_proxy.log`（md5 `60f574d4...`，50fps 版；重启后手动拉起，日志有帧率输出） |
| `:8082` | PID 1494 `./nx-daemon-ui`（md5 `2b45355b...`；重启后手动拉起，`/api/v1/params`、`/api/v1/camera/status` 正常，响应带 `Access-Control-Allow-Origin: *`） |
| `:23`/`:21` | inetd（telnet root 可用） |
| 其它 | 8781 的 `menu-key` helper 等子进程；未发现 `nx-quickshare`、X11 helper |
| 开机链 | `/mnt/mmc/autoexec.sh`（未改）→ `/mnt/mmc/remote/start.sh`（相机 SD 版 md5 `c3175f8e...`；注意与仓库 `remote/camera/start.sh` 的 `1be8cbe7...` **不同**，勿直接用仓库文件覆盖）→ `:80`；`inetd`；mfw-service-entry → `:8781` + mfw 服务；4 s 后旧 `./mjpeg_proxy 8081 3 70 0 80`。**`:8082`、`hwjpeg_proxy`、LUT 注入均不在开机链内** |

### 1.2 SD 部署清单（只读）

| 路径 | 关键内容 / md5 | 状态 |
|---|---|---|
| `/mnt/mmc/nx300m-mod/` | 上游 NX300M bundle + NX300 定制：`mfw-panel.sh`（`036b9274...`）、`lut-load.sh`（`77da0feb...`）、`bin/lut_engine.arm`（`ffb94229...`，4,852 B）、`bin/lut_engine.arm.nx300-orig`/`.nx300-compiled`、`bin/mode_dial_x11.arm`（`01501940...`，68,616 B 上游预编译）、`bin/nx-remote-controller.arm`（`c75706a0...`）、`bin/nxui.arm`（`38c5bdea...`）、`fn-panel/`（**无 `lenses.txt`**，无 `gui_exposure/gui_controls` 等旧菜单）；`gui_looks.NX300M` 为 NX300 修改版（739 B） | 运行中（`:8781` 从 `/tmp/nx300m-mfw/runtime` staging 跑） |
| `/mnt/mmc/nx-t/` | `lut.arm`（47,388 B，Dec 5 NX300 版）、`blob.bin`（106,496 B）、`sf-loader.arm`（78,288 B）、`sf-ram.bin`（126,976 B）、`sf-lut.bin`（4,380 B）、`.nx300m-orig` 备份与历史日志 | NX300 LUT loader，手动/面板调用 |
| `/mnt/mmc/nx300-lut/` | `boot-apply.sh`、`look.conf=nx300-hard-mono`、`lut_live_loader.arm`、`lut_ram_blob.bin`、`state/nx300-hard-mono`、**`DISABLED`（存在）** | 旧 NX300 配方/备份；未接入当前 mfw 启动链 |
| `/mnt/mmc/nx300-panel/` | `bin/nxui.arm`、`panel/gui_* + mfw-panel-actions.sh`、`run-panel.sh`（只读 bring-up 测试）、`probe_env.sh` | 早期 NX300 面板测试目录 |
| `/mnt/mmc/nx-t-ui2/` | `hwjpeg_proxy.arm`（`60f574d4...`）、`nx-daemon-ui`（`2b45355b...`）、`start-hw-proxy.sh`（`0298f21a...`）、`start-ui.sh`（`6f9767ee...`） | 当前 :8081/:8082 部署 |
| `/mnt/mmc/remote/` | `nx-remote-controller-daemon`（2,456,868 B）、`start.sh`、`connect.sh`、`mjpeg_proxy`（旧软件代理，保留）、`inetd.conf`、多个 `.bak/.prev` | `:80` + 旧软件代理 |
| `/var/run` | 仅有 `nx300m-mode-dial-x11.lock`（空）、`nx300m-lut-engine.lock`；**无 `nx300m-lut-selection`** | 当前未注入 LUT（重启后需面板/手动重新 apply） |
| `/tmp/nx300m-mfw/runtime/` | `web_root`（`js/controller.js 2e05...`、`osd.js 3dff...`、`viewfinder.js 1e26...` 与本地仓库 `webroot/js/` **md5 完全一致**）；`bin` 6 个文件（`lut_engine.arm` shim、`mode_dial_x11.arm`、`nxui.arm`、`nx-remote-controller.arm`、`manual-lens-probe.arm`、`nx-quickshare-armv7` **不存在**） | 8781 实际服务根 |

> **资产风险**：`mfw-panel.sh`、`lut-load.sh`、`bin/lut_engine.arm`（NX300 shim）与 `/mnt/mmc/nx300-lut/boot-apply.sh` 的源码/副本在 `D:\nx300work` 与仓库中**找不到**（`lut-port/docs` 只记录了设计）；一旦 SD 卡损坏无法复现。建议 P0 顺手从 SD 只读拉回到 `out/`（不改仓库，除非用户要求入库）。

---

## 2. 逐项状态（按“用户可感知价值 × 风险”排序）

状态图例：✅ 已可用 / ⚠️ 部分可用（缺什么见列）/ ❌ 未移植 / ⛔ 不建议

| # | 功能 | NX300 实际状态 | 缺什么（归类） | 上游机制/证据 | 下一步 |
|---|---|---|---|---|---|
| 1 | **重启后服务持久化** | ⚠️ 部分：`:80`、`:8781`、旧软件 `:8081` 自启；**`:8082` OSD、`hwjpeg` 50fps、LUT 注入均需手动**；当前 hwjpeg/OSD 是重启后 ~2 分钟手动拉起的；`/mnt/mmc/nx300-lut/DISABLED` 存在、`/var/run` 无 select | **缺启动入口**（不是缺机制）；`autoexec.sh` 禁改，但 `remote/start.sh`/`nx300m-mod/mfw-service-entry.sh` 是 SD 自有脚本、已被 autoexec 调用 | `docs/hwjpeg-proxy.md` 已记录“重启后手动 `start-hw-proxy.sh hw`/`start-ui.sh`”；`docs/legacy/NX300_PORT_ANALYSIS.md` §9.5 | **P0**：在 `remote/start.sh` 末尾加带标志位的后台 hook（见 §5），备份 md5；`:8082` 默认自启，hwjpeg 用 `AUTO_HW` 标志显式开启（拍照共用 `/dev/d4_jpeg` 风险）；LUT 自动恢复另行验收 |
| 2 | **曝光 / ISO 远程调参（含 M 档）** | ⚠️ 部分：`/api/v1/params` 只读（`:80`/`:8082`）；按键注入可用；**M 档设值尚未上机验证**——已完成离线主设计+两套草稿：`m-mode-prefman-design.md` + `m-mode-draft/`（`prefman_ctl.c/.h`、`api_server_prefman.c.patch`、`prefman_tune.py`；daemon 实验版 :8084，未编译/未上机）与 `nx300-porting-draft/`（`nx-expctl.c` 独立工具 :8085，未编译/未上机）；prefman 实测 `0x08=58/0x10=91/0x18=18/0x64=6/0x6c=16` 与 `/api/v1/params`、`fields` 编码吻合；8781 `exposure_status/iso_controls/shutter_limit=false`；面板“曝光增强”页（Auto ISO/扩展上限）依赖 `fw-*` bridge，点按无效果 | ① M 档直接设值 = **已写代码、待上机验证**（prefman 独立机制，非 LD_PRELOAD/ptrace；缺的是上机 Phase 0/1/2）；② 面板 `fw-auto-iso*`（上游 `exposure_controls.so`）= **缺机制**（LD_PRELOAD 不成立→需 ptrace） | 上游 `runtime/exposure_controls.c`、`remote/exposure.h`；实测 prefman 映射与 `/api/v1/fields`（`m-mode-prefman-design.md` §3）；MultiNX `NX300.pde`；`m-mode-remote-plan.md` 路线 A/B/C；`multi-nx-...md` 路线 D | **P1**：先充电 → 远程构建机编译 `nx-expctl`（或改走 daemon 实验版）→ 按 `verify-plan.md`/设计 §10 从 **Phase 0 只读**开始：首轮 ISO 3200→1600→3200（索引 6→5→6，≤`iso_max=3200`），观察 `0x6c` 是否同步；再快门 91→112、光圈 58→64；每次测后先 rollback 再关机；面板曝光增强项留 P3 ptrace |
| 3 | **MOD 面板 + LUT 核心联动** | ✅ 核心可用：Custom 长按面板、LUT 页选风格/拍照 LUT/取景 S2/预览开关/关闭；**⚠️ 细节未验收**：8 项微调/强度/配方/主题/轮播/参考样图依赖 `nxui → lut_engine` 的其它子命令，NX300 4.8 KB shim 只实现已验证子集；**LUT 开机自动恢复不可用**（§1.1 `/var/run` 无选择，shim `boot` 未验；`nx300-lut/boot-apply.sh` 未接入当前 mfw 链）；**远程选 LUT 未接通**：`GET :8781/api/v1/looks` 返回 `native_service:true`、5 个 looks、`selectable:false`、`hook:{"ready":false,"root_matches":false}`、`status.stage:"hook-unavailable"`；**shim 源码未入库** | 主要是**没搬全/没验收**（shim 子集 + 8781 hook marker），不是缺库；`mfw lut-boot.sh` 只认上游 `.state/lut-choice`，NX300 用的是 `/var/run` selection + 旧脚本 | `NX300_PORT_ANALYSIS.md` §9.1/9.2；`mfw-services.sh` 调用 `lut-boot.sh`；`docs/qview-plan.md`；本轮 `:8781/api/v1/looks` 只读实测 | P0 备份/入库 shim；P2 明确 shim 支持命令矩阵、确认 `lut-load.sh` 是否创建 8781 期望的 hook marker（打通远程选 LUT）；LUT 开机恢复作为 P0/P2 子项单独验收（先手动跑 `restore-selection`） |
| 4 | **手动镜头（无镜头释放）** | ❌ 未部署/未上机：上游 `manual_lens_release.sh` **不在相机 SD**；机制是纯 prefman（`0x30c`），NX300 `libprefman` 布局与 NX300M/NX2000 一致，独立脚本可直接用 | **没搬代码/没部署**（脚本没复制到 SD） | `upstream/mod/deployment/manual_lens_release.sh`（status/enable/disable，读回校验，不 `save`）；`docs/MANUAL_LENSES.md` | **P2（低成本高确定性）**：复制脚本到新路径 → 先 `status` 只读 → `enable/disable` 单步验证；只写偏好不落盘，回滚=disable/重启 |
| 5 | **手动镜头（焦距/型号记录）** | ⚠️ 面板有 UI 但**无预设**：`fn-panel/lenses.txt` 未部署（`fn-panel/` 只 ls 到 4 个 gui + actions + bin），镜头页显示“暂无预设”；记录用途主要是 NXConnect 写 EXIF 副本；相机内成片 EXIF 不写入 | **缺部署文件**（`lenses.txt`）+ **NXConnect 未移植** | `nxui_feature_pages.h:555+`（lens-select/lens-focal/lens-clear）；`nxconnect PhotoMetadataEditor`（仅改副本 EXIF） | P5 随 NXConnect；或先拷 `lenses.txt` 验证菜单可选（低价值） |
| 6 | **手动镜头（无镜头无线）** | ❌ 未移植；`autoexec` 会尝试 `/mnt/mmc/nx300m-lens-debug/autoexec-wifi.sh`，但那是 NX300M 运行模块，NX300 上无线入口限制补丁需重做 | **缺机制**（上游 `manual_lens_wifi_patch.h`/`camera_firmware_mod` 为 LD_PRELOAD 改 RAM 2 字节 → NX300 需 ptrace 改写或放弃）+ 版本核验 | `docs/MANUAL_LENSES.md`“无镜头无线”；`runtime/manual_lens_wifi_patch.h`、`manual_lens_wifi_mem.c` | P3 备选（先用 `manual_lens_probe` 思路只读确认 NX300 限制点）；否则不做 |
| 7 | **手动镜头（换镜偏绿）** | ⛔ 上游也未进正式菜单，仅“桥接+夹具通过，实拍时序待验” | 缺实拍验证 + 机制 | `docs/MANUAL_LENSES.md` 末节 | 不做 |
| 8 | **快门限制 / 切档动画 / 模式拨盘锁定 / 软件切档 / 菜单键** | 菜单键 Custom 长按唤起 ✅（8781 `menu_key ready`）。**快门上限**（`shutter_limit.so` hook `libiq-fw-slpcam.so` `CAeInfoIF::calcTvMaxCapture`）❌；**拨盘锁定**：面板 `fw-mode-lock` ❌（依赖 firmware-mod bridge），但 SD 已有独立 X11 方案 `bin/mode_dial_x11.arm`（改 X 键盘映射，不碰相机内存）**未在 NX300 验证**；**切档动画** ❌（`camera_firmware_mod.so`）；**软件切档**：底层 `st key mode m/smart/p/a/s` 现成可用（草稿 bounce 即用它），面板入口显示“未加载” | 快门上限/动画/面板锁定 = **缺机制**（LD_PRELOAD→ptrace）；拨盘 X11 = **缺验证/缺键码适配**（独立进程候选）；软件切档 = **没接 UI** | `runtime/shutter_limit.c`；`mod/metol/mode_dial_x11.c`（`/var/run/nx300m-mode-dial-x11.lock`、X 属性+`XChangeKeyboardMapping`）；`camera_firmware_mod.c`；`mod/deployment/mode-dial-restore.sh` | **P2 试探 `mode_dial_x11.arm status`**（只读）→ 需要时 `on`/`off` 并验证原厂转盘/键码；不通过就放弃 X11 方案。快门上限/动画放 P3 |
| 9 | **色彩风格（Picture Wizard/RGB/对比度等）** | ❌ 未移植；8781 `color_style*/picture_wizard=false`；面板无对应可用入口；网页只能通过原生菜单按键改原厂白平衡/风格 | **缺机制**（`color_style.so` hook IPCS/色彩设置，需 ptrace 改写）；也可能用 prefman/按键注入部分替代但未研究 | 上游 `runtime/color_style.c`；`remote/exposure.h`（`ex_ready` 1..7）；`remote.c` capabilities | P3（优先级低于快门上限，除非用户明确要） |
| 10 | **QView（拍后快速预览带 LUT）** | ⚠️ **P2 功能通过、性能待优化**（用户最新口径）：`out/qview-draft/` 已完成 in-place CPU 软 3D LUT（`qview_lut_core.h`，去 540KB scratch）、blob（`blob/qview_blob.c`）、GOT `Publish` hook loader（`loader/qview_live_loader.c`，`status/apply/restore`，38,448 B 构建产物）、`scripts/build_on_box.sh`/`camera_p1.sh`、PC 对照测试；报告/后续优化见 `out/qview-next-steps.md`。**剩余**：ARM 单帧耗时/背压（待优化，可能需 NEON 或先确认每拍触发次数）、与 S2/拍照 LUT 同时加载复测、长时间稳定性与收尾清理；`out/qview/` 旧产物已过期不要用 | **缺性能优化与共存复验**（不再是缺机制；GOT 槽可写/无 RELRO 障碍已静态核实）；`qview-next-steps.md` 的布局/色彩矩阵假设仍需以实机日志/目视为准 | `out/qview-draft/`、`out/qview-next-steps.md`、`docs/qview-plan.md`（路线 B：CPU 软 3D LUT；`Publish` 挂载 `0x1fda4c`/`0x30148c`、pool 8 就地写） | **P4**：先按报告补齐性能基线（`ms`/触发次数/是否多帧）→ NEON/缓存优化或调阈值 → 与 S2 同载 20+ 张复测 → 再决定是否纳入默认/开机恢复；不急于改动现有可用行为 |
| 11 | **Quick Share** | ❌ 未移植；8781 `quickshare_native=false`；运行目录缺 `nx-quickshare-armv7`；面板/相册无入口 | **缺机制**（`gallery_share.so` LD_PRELOAD 需 ptrace）+ **缺库/缺源码**（原生服务二进制不在仓库/相机）+ 依赖 Wi-Fi P2P/热点栈 | 上游 `runtime/gallery_share.c`、`tools/build_gallery_share.py`（产出 `gallery-share.so` 与 `nx-remote-controller.arm`，但 `nx-quickshare-armv7` 未在源码树给出构建）、`remote/quickshare.h` | ⛔ 不建议当前投入（除非拿到原生服务源码/二进制并完成热点） |
| 12 | **NXConnect（Android 客户端）** | ❌ 未移植/未适配；App 源码在 `upstream/mod/nxconnect/`（v0.23.2），但依赖 8781 新能力（`liveview.mjpg`、looks/lut_selection、exposure、quickshare、hotspot）；当前旧 8781 这些能力均 false；相机连机方式也不同（NX300 用 E-Mail Wi-Fi/路由器，无 MOD 热点） | **缺后端能力**（8781 旧二进制）+ **缺热点/连接适配**；App 本身独立客户端无需相机机制 | 上游 `mod/nxconnect`、`docs/NXCONNECT.md`；`multi-nx-...md`（热点/无线） | P5：先把 8781 后端重建并验证 `/liveview.mjpg`/`looks`，再评估 NXConnect；短期网页已覆盖取景/OSD/按键/相册 |
| 13 | **MOD 面板非 LUT 页面（曝光增强/控制/镜头/无线/系统调试）** | ⚠️ 面板能开、页面能画，但**多数动作无效果/显示未加载**：`fw-auto-iso`/`fw-auto-iso-max`/`fw-mode-lock`/`fw-animation`/`fw-mode` 依赖 `/var/run/nx300m-*-ready`/firmware-mod bridge；`lens-*` 因无 `lenses.txt` 为空；无线/热点页依赖 `hotspot.sh`（NX300 未验证）；“开机自动启用 MOD”依赖 firmware-mod settings | 混合：缺 bridge（机制）+ 缺配置/脚本部署 + 上游脚本未适配 NX300 | `nxui_feature_pages.h`（page 3/4/5/6/7）、`mfw-panel-actions.sh`、`upstream/mod/deployment/mfw/hotspot.sh` | P2 隐藏/标注无效项避免误解；热点/无线页单独做只读探针（`wlan.sh` 是否存在、能否启热点）；不要批量盲点 |
| 14 | **独立热点 / 无线安全（WPA2/二维码/HTTP 鉴权）** | ❌ 未验证/未移植；`hotspot.sh` 在 SD（上游 NX300M 版），NX300 的 Wi-Fi 服务若不同需适配；当前相机通过 `remote/connect.sh` 连路由器 | **缺验证/适配**（独立 shell，可能改动 Wi-Fi 配置，中等风险）；二维码/HTTP 鉴权在 8781 侧 | `docs/README`（上游功能）；上游 `mod/deployment/mfw/hotspot.sh`；`remote/connect.sh` | P5 低优先：只读确认 `/usr/bin/wlan.sh` 等工具存在后再评估；回滚靠重启/重连路由器 |
| 15 | **网页端 / 客户端体验** | ⚠️ 已可用：8781 首页/相册/预览/回写/原图备份/按键注入/OSD；取景 `:8081` 50fps + `:8082` overlay；参数只读轮询 `:80`；本地 `webroot/js/*` 与相机 runtime md5 一致。**缺**：M 档远程设值（草稿补）、EV 数值显示（params 无 EV 字段，可用草稿 status 的 `0x18`）、LUT 远程选择（8781 capabilities `looks/lut_selection/recipes=false`；`/api/v1/looks` 端点存在但 `selectable:false`/`hook-unavailable`，需先接通 hook marker 或重编新后端）、`/liveview.mjpg`（8781 旧二进制无此路由）、静音快门/时间同步（caps false） | 前端已同步；主要是**后端旧二进制**（需重建 8781）或**新端点未接**（草稿 :8085 独立页） | 8781 `camera/info` caps；`docs/hwjpeg-proxy.md`；`NX300_PORT_ANALYSIS.md` §9.3 | P1 草稿网页先满足 M 档调参；P5 再决定是否重编 8781（mongoose+相机库）接入 NXConnect/looks |
| 16 | **原厂设置菜单 `NXMOD` 入口 / settings_runtime / settings_animation** | ❌ 未移植；当前用 Custom 长按唤起面板已满足需求 | 缺机制：上游 `settings_runtime.c`/`settings_animation.c` 本身是 **ptrace 安装器**，但硬编码 NX300M 1.15 菜单表偏移；NX300 需重新定位菜单表 | `upstream/runtime/settings_runtime.c`、`settings_animation.c`、`tools/build_service_loader.py`、`service-loader.so` | ⛔ 低价值：Custom 长按已可用，不建议投入 |
| 17 | **Windows 安装器 / SD 打包 / 工作台** | ❌ 未做（NX300 版 SD 布局与 NX300M 不同） | 纯 PC 工具，非相机机制 | `tools/nx300m_installer.py`、`WINDOWS_INSTALLER_PUBLIC.md` | 最后再考虑；不影响功能 |
| 18 | **屏幕镜像 / LCD 采集 / 取景** | ✅ 已用更适合 NX300 的方案替代：`:8081` hwjpeg（`/dev/mem` NV12 + DRIMe4 `/dev/d4_jpeg` 50fps）+ `:8082` UI framebuffer 叠加；上游 `lcd_capture.so` 不再需要 | 无（替代完成） | `docs/hwjpeg-proxy.md`、`docs/osd-composite.md` | 保持；注意拍照与 hwjpeg 共用 `/dev/d4_jpeg` 的竞态风险（先 `sw` 回滚再拍照） |
| 19 | **静音快门 / 时间同步 / LED / 更多按键** | ⚠️ 部分：`/api/v1/input/inject`、`/api/v1/shutter/*`（正常静音开关走 `st cap capdtm`）、`lcd/on|off` 在 `:80` daemon 已有源码；8781 caps 里 `silent_shutter/time_sync/lcd*` false；网页端部分按钮依赖 `:80`（已工作） | 取决于走 `:80` 还是 8781；8781 旧二进制缺 | `remote/daemon/shutter.c`、`api_server.c` | 无紧急项；若重建 8781 自动补齐 |

---

## 3. 机制归类：哪些需要 LD_PRELOAD 实验、哪些独立进程可直接上

### 3.1 关于 LD_PRELOAD

**不需要再做“autoexec 能否传 LD_PRELOAD”实验**：`NX300_PORT_ANALYSIS.md` §9.4 已用只读证据定论——`di-camera-app-nx300` ppid=1、`/proc/265/environ` 无 `LD_*`、`autoexec.sh` 显式 unset；**上游 9 个 `.so` 全部不能靠重编加载**。需要改写成 **ptrace 注入 agent（RAM blob）**的项：

1. `exposure_controls.so` → ISO 步长/扩展/Auto ISO 上限（面板 `fw-auto-iso*`）
2. `shutter_limit.so` → 最快快门上限（`libiq-fw-slpcam.so` `calcTvMaxCapture`）
3. `color_style.so` + `exposure.h` 色彩 7 项 → 色彩风格/对比度/锐化/Picture Wizard
4. `camera_firmware_mod.so` → 拨盘锁定、切档动画、软件切档、自定义键、ISO 锁、无镜头无线补丁（2 字节 patch）
5. `gallery_share.so` → Quick Share 菜单（且缺原生服务）
6. `lcd_capture.so` → 不需要（已由 hwjpeg 替代）
7. `lut_port.so` → 已由 NX300 ptrace LUT loader 替代完成
8. `service_loader.so` / `settings_runtime.c` / `settings_animation.c` → 原厂设置菜单 NXMOD、动画（低价值；且这两个 `.c` 本身是 NX300M 1.15 地址的 ptrace 安装器，需重新定位）

> 若只选一个 ptrace 垂直切片做验证，建议 **快门上限（shutter_limit）**：边界清晰（单个函数 hook + 一个上限值），比 exposure 的 UserData 桥/色彩链小；但仍需先离线定位 1.45 符号与调用点，并复用 LUT loader 的 pid+starttime、停窗 0.3–0.6 s、指纹/回读护栏。**QView 已推进到 P2（功能通过、性能待优化），可把快门上限作为下一个 ptrace 垂直切片评估；但一次只做一个相机内存实验，并先完成 QView 的性能优化与共存复验。**

### 3.2 独立进程（不需要改相机内存/不需要 preload），可直接排期

- **prefman/st 路线**：M 档 ISO/快门/光圈写入（`nx300-porting-draft/nx-expctl.c` 独立工具版、`m-mode-draft/prefman_ctl.c` + `api_server_prefman.c.patch` + `prefman_tune.py` daemon 模块版）、`no-lens-release`（`manual_lens_release.sh`）、按键/模式切换（`/api/v1/input/inject` 或 `st key`）。
- **X11 独立小工具**：`mode_dial_x11.arm`（拨盘锁定候选，待验证）；`nxui.arm` 面板（已用）；`hwjpeg_proxy`、`nx-daemon-ui`（已用，可重编增强）；`nx-remote-controller`（重编可加 `/liveview.mjpg`、looks 等，不改相机进程）。
- **纯脚本/配置**：重启持久化 hook（`remote/start.sh`）、LUT boot 恢复流程、`lenses.txt`、热点/无线脚本（需验证）。
- **PC/App 侧**：NXConnect（依赖后端）、安装器。

---

## 4. 推荐实施顺序（收益 / 风险 / 前置条件 / 验收）

| 顺序 | 项 | 收益 | 风险 | 前置条件 | 验收方法 |
|---|---|---|---|---|---|
| **P0** | ① 重启持久化 hook（不改 autoexec）② 备份 SD 定制脚本/shim 到 `out/`（或经批准入库）③ 验证 LUT 重启恢复 | 每次开机自动回到 hwjpeg 50fps + OSD overlay（当前需手动两步）；消除单点资产丢失；LUT 选一次即自动恢复 | 极低：仅改 `/mnt/mmc/remote/start.sh`（备份 md5 `c3175f8e...`）；`AUTO_HW` 默认关（避免开机自动占 `/dev/d4_jpeg` 影响拍照）；只读拉文件 | 用户批准；**相机先充电/稳定供电**（当前 battery_level 1）；`start-hw-proxy.sh hw`/`start-ui.sh` 已验证可用 | 改后重启相机（换电池/重启命令）：`:8082` 自动监听；若放 `AUTO_HW` 标志则 `:8081` 为 hwjpeg 50fps 且日志 `mode=hardware`、无 `sw` 帧；回滚恢复 `start.sh.bak` 后重启即原状；低电期间只做离线备份/脚本评审 |
| **P1** | **M 档远程调参 prefman**（两套草稿：`out\nx300-porting-draft\` 独立工具 `nx-expctl`；`out\m-mode-draft\` + `m-mode-prefman-design.md` daemon 模块版） | 网页/CLI 直接设 ISO/快门/光圈（补上最大功能空缺）；EV/`0x6c` 可读诊断；数据可交叉校验（daemon 版可读 `prefman`/`params` 一致性） | 低–中：仅 prefman 共享内存偏好；无内存写/无 save；bounce 有 2–3 s 模式切换与副作用未知；写后可能需自动/手动回滚；**关机可能 flush（先回滚再关机）** | P0 资产备份；**相机充电**；用户批准上机；远程构建机编译（`nx-expctl.arm` 或 daemon 实验版 `nx-daemon-pref-exp`，新端口 :8085/:8084）；相机 M 档空闲；回滚路径已知 | Phase 0：5 偏移（`0x08/0x10/0x18/0x64/0x6c`）与 `:8082/api/v1/params`+`fields` 对应、记录 EV 映射、只读 set 403；Phase 1：`st key mode smart→m` 安全回 M 且 params/OSD 正常；Phase 2：ISO 3200→1600→3200（6→5→6，≤iso_max）优先，再快门 91→112、光圈 58→64；每步 params+OSD+EXIF 一致、`0x6c` 同步观察、rollback 复原；全程 uptime 连续 |
| **P2** | ① `manual_lens_release.sh` 部署到新路径并验证 ② `mode_dial_x11.arm status` 只读 → 必要时 on/off 试探 ③ 面板无效项标注/隐藏（可选） | 老镜头/转接环无镜头释放可用；若 X11 方案通过则获拨盘锁定且零内存写 | ① 极低（prefman `0x30c`，单布尔，回滚 disable/重启；同样注册“测后先回写再关机”）② 低–中（改 X11 键盘映射，失败可 `off` 或重启；NX300 键码可能不同） | P0 备份；**相机充电/空闲、M/S 档**；脚本复制到新文件名不覆盖；先读后写 | ① `status` 读到 0/1 → enable → 机身换手动镜头可释放快门 → disable 复原；② `status` 返回 0/1 不崩；`on` 后拨转盘不换档、`off` 后原厂映射恢复；失败即放弃 |
| **P3** | ptrace 单点实验（建议先 **快门上限**；备选 Auto ISO 上限/曝光增强/色彩） | 解锁面板“机身增强”核心项；复用 LUT loader / QView loader 的成熟注入骨架 | 高：ptrace 停窗 0.3–0.6 s、单核/低内存、需先离线定位 NX300 1.45 符号与安全 hook、可能触发看门狗/重启 | 独立 loader/blob 草稿 + 离线反汇编证据 + `docs/legacy` 护栏；先只读/失败返回夹具；用户明确批准高风险实验；**先完成 QView 性能/共存收尾再开新内存实验** | 先离线静态校验 + host 单测；再只读探针确认 hook/窗口；最后单开关最小实现：功能生效、uptime 连续 30+ min、恢复后原厂行为正常、成片/取景无异常 |
| **P4** | QView 性能优化与共存复验（P1/P2 功能已通过；`out\qview-draft\`、`out\qview-next-steps.md`） | 让拍后快速预览也带 3D LUT；补齐 LUT 最后一块的体验闭环 | 中：ARM 标量耗时/背压、连拍多帧、与 S2/拍照 LUT 同载冲突、布局/色彩矩阵校准；改动仅运行时内存，`restore`/重启回滚 | P0 备份；报告 `qview-next-steps.md` 的待核实清单；实机日志 `ms`/触发次数；单独加载→再同载 | 记录单张/连拍 `ms` 与每拍触发行数；`ms` ≤150 ms 目标（>250 ms 需 NEON/阈值）；hard-mono QView 黑白正确、彩色表观感校准；与 S2/拍照 LUT 同载 20+ 张稳定；`restore` 后与原厂一致；长时间热稳定/内存余量正常 |
| **P5** | 重编 8781 后端（`/liveview.mjpg`、looks 选择）、热点脚本验证、NXConnect 适配 | 网页/LUT 远程选择/手机端完整化 | 中：mongoose+libX11/libjpeg 交叉编译；热点可能断网；NXConnect 需真机 | P1–P2 稳定；构建机能拉齐 mongoose/库；相机库只读拉取；热点先只读确认工具 | `/liveview.mjpg` 可与 hwjpeg 对比但不再必需；`/api/v1/looks` 选择生效；热点可逆（断热点恢复原连接/重启）；NXConnect 扫码/取景/相册/LUT 切换实机通过 |
| 不做 | Quick Share；原厂设置菜单 NXMOD；切档动画；换镜偏绿；Windows 安装器（除非后期） | — | 高/缺源码/收益低 | — | — |

---

## 5. 附录：P0 重启持久化 hook 草案（仅计划，未写相机）

约束：**不改 `/mnt/mmc/autoexec.sh`**；只改 autoexec 已调用的 SD 脚本 `/mnt/mmc/remote/start.sh`（当前 md5 `c3175f8ea34a5458637036b889a4af98`，备份为 `start.sh.bak-<时间戳>`）。注意 `start.sh` 会 `killall` 旧 daemon 并起 `:80`，之后 autoexec 才会在 4 s 后起旧 `mjpeg_proxy`，所以 hook 要延迟到 ≥8 s 再切 hwjpeg，避免与旧代理启动竞态。

在 `remote/start.sh` 末尾（`exit 0` 之前）追加：

```sh
# --- NX300 boot extras (kept out of autoexec.sh; removable) ---
(
    sleep 8
    # 1) safe default: start :8082 OSD overlay daemon if not listening
    if [ -x /mnt/mmc/nx-t-ui2/start-ui.sh ]; then
        sh /mnt/mmc/nx-t-ui2/start-ui.sh
    fi
    # 2) opt-in: switch :8081 to hwjpeg only when marker exists
    #    (拍照共用 /dev/d4_jpeg，默认不开；需要时 touch 该文件)
    if [ -e /mnt/mmc/nx-t-ui2/AUTO_HW ] && [ -x /mnt/mmc/nx-t-ui2/start-hw-proxy.sh ]; then
        sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh hw
    fi
) >> /tmp/nx-boot-extras.log 2>&1 < /dev/null &
```

- 回滚：`cp -p /mnt/mmc/remote/start.sh.bak-<时间戳> /mnt/mmc/remote/start.sh && sync`，重启即可。
- 验收：重启后 10–15 s `netstat -ltnp | grep -E ':(8081|8082) '`；`/tmp/nx-boot-extras.log`；若开 `AUTO_HW`，看 `/tmp/hwjpeg_proxy.log` 启动行 `mode=hardware direct=1`；**仍可用 `sw` 手动回滚**。
- 若要自动恢复 LUT：等 `nx300-lut/boot-apply.sh` 或 shim `boot` 子命令验收后，再在同一个 subshell 里调用（等 `di-camera-app-nx300` + `videosrc` 就绪，自带重试/失败保留偏好）；当前不启用（`/mnt/mmc/nx300-lut/DISABLED` 存在，且 `/var/run` 无 selection）。

---

## 6. 建议下一步

1. **先给相机充电并做 P0**：电量低（battery_level 1）期间只做离线工作——拉回 SD 定制件到 `out/` 留底、评审 `start.sh` hook；充好电并获批准后再应用 hook（只加 `:8082`，`AUTO_HW` 先不放）并重启验收。
2. **推进 P1（M 档 prefman）**：先在 `m-mode-prefman-design.md` / `m-mode-draft/`（daemon 模块版，护栏更全）与 `out\nx300-porting-draft\`（`nx-expctl` 独立工具版，零 daemon 改动）之间选定一条上机路线（不要同时写）；远程构建机编译后，严格按 `verify-plan.md`/设计 §10 从 **Phase 0 只读**开始，首轮 ISO 3200→1600→3200 并观察 `0x6c`，再快门/光圈；**每次测后先 rollback 再关机**。
3. **P2 并行低成本项**：`manual_lens_release.sh status`（先把脚本复制到新文件名）与 `mode_dial_x11.arm status` 只读试探；两者都不需要新机制，但同样要等电量恢复。
4. **P4 QView 收尾**：按 `out/qview-next-steps.md` 补齐 ARM 性能基线并做 NEON/阈值优化与 S2 同载复验（P2 功能已通过，先稳住再谈默认启用）。
5. **P3 单独立项**：QView 收尾后再选 ptrace 最小切片（建议快门上限）；一次只做一个改相机进程的实验，保留统一护栏/回滚。
