# 远程选 LUT（8781 `hook-unavailable`）——相机只读核实与补充方案

- 日期：2026-12-19（21:19–21:25 只读查询；约 21:24 相机重启一次，之后不再查询）
- 性质：**只读核实 + 补充草稿**。仅做了 `GET :8781`（`/api/v1/looks`、`/api/v1/camera/info`、`/api/v1/looks/{order,tune,rename,select}`）与 telnet 只读命令（`ls/cat/stat/md5sum/strings/ps/pidof/tr`）；**未写相机任何文件、未注入、未按键、未占 `:8081`、未改仓库、未提交 git**。
- 与主方案文档 `D:\nx300work\out\remote-lut-hook-plan.md`（离线版）的关系：主文档的根因链和“隐藏 ram-hook + hook/strength marker”方向**经实测成立**；本文补上实测值、修正主文档中少量因离线未能确认/写错的点，并补充一条更贴近 8781 现有代码的 **S2 取景同步路径**（利用 8781 自带 `nx_lut_sync_preview_ex()`，可少写 watcher）。
- 草稿目录：`D:\nx300work\out\remote-lut-hook-draft\`（主文档已有 5 个文件；本文新增 `lut_engine.arm.*`、`smartfilter-preview.sh.*`、`optional-blob-status-flat.patch`）

---

## 1. 只读实测事实（本轮相机侧证据）

### 1.1 `GET :8781/api/v1/looks`（21:19 左右，重启前）

```json
{"native_service":true,"strength_supported":false,"persistence_supported":true,"persistent":true,
 "image_verified":false,"operation":"read","root":"/mnt/mmc/nx300m-mod",
 "hook":{"ready":false,"root_matches":false,"camera_pid":null},
 "looks":[
  {"id":"nx300-hard-mono","label":"硬调黑白","table_valid":true,"composed_table_available":false,"selectable":false},
  {"id":"nx-original-sunlight","label":"暖阳","table_valid":true,"composed_table_available":false,"selectable":false},
  {"id":"nx-original-clearblue","label":"晴蓝","table_valid":true,"composed_table_available":false,"selectable":false},
  {"id":"nx-original-softcolor","label":"柔彩","table_valid":true,"composed_table_available":false,"selectable":false},
  {"id":"nx-original-coolnight","label":"冷夜","table_valid":true,"composed_table_available":false,"selectable":false}],
 "selection":{"stock":true,"valid":true,"id":null,"generation":null,"strength":100},
 "status":{"stage":"hook-unavailable","current_camera":false,"selection_matches":false,"forwarded":false,
  "forwarded_mask":null,"observed_stage":null,"observed_strength":null,"composition":null}}
```

- `root:"/mnt/mmc/nx300m-mod"` → 主文档 §2.1.1 第 1 项的不确定性**已确认**：8781 的 `nx_lut_data_root()` 就是 SD 数据目录。
- `persistence_supported:true`、`persistent:true` → 二进制**不是** bfbcbec/f5fda7a（那是 `"persistent":false` 且无 `persistence_supported`）；见 §1.4 版本定位。

其他只读路由探测：
- `GET /api/v1/looks/select` → `405 {"error":"unsupported LUT method"}`（路由存在）。
- `GET /api/v1/looks/order`、`/tune`、`/rename` → `501 {"error":"capability not connected"}`（**旧二进制没有这些路由**；上游 HEAD 才加入）。
- `GET /api/v1/camera/info` → `service_revision:"20261031-fn-evdev"`，`capabilities.looks:false`、`lut_selection:false`（其余如 backlog 所记；`menu_key.state:"ready"`）。

### 1.2 8781 进程与环境（重启前）

- pid 来自 `/tmp/nx300m-mfw/state/remote.pid` 第 1 行：**738**（backlog 的 753 是上一次启动）。
- cmdline：`/tmp/nx300m-mfw/runtime/bin/nx-remote-controller.arm --listen 0.0.0.0:8781 --web-root /tmp/nx300m-mfw/runtime/web_root --media-root /mnt/mmc/DCIM --quickshare-binary /tmp/nx300m-mfw/runtime/bin/nx-quickshare-armv7`
- `/proc/738/environ` 关键变量：
  - `NX300M_MOD_SOURCE_ROOT=/mnt/mmc/nx300m-mod`
  - `NX300M_MOD_SOURCE_ID=45824:163`
  - `NX300M_MOD_ROOT=/tmp/nx300m-mfw/runtime`（`NX_MOD_ROOT` 同）
  - `NX300M_MFW_RAM_BASE=/tmp/nx300m-mfw`
  - `NX_STATE_DIR=/tmp/nx300m-mfw/state`
  - `NX_REMOTE_LISTEN=0.0.0.0:8781`、`NX_REMOTE_PANEL_KEY=custom`、`DISPLAY=:0` 等
- 由 `nx_lut_data_root()`（`lut_engine_shared.h:159-167`）逻辑可得：`source`/`identity` 都设且 `realpath(source)==source`、`stat(dev:ino)==45824:163` → 返回 `/mnt/mmc/nx300m-mod`；与 GET 的 `root` 一致。**若 SD 卡在 8781 启动后被拔出/重新挂载导致 dev:ino 变化，8781 会直接 503**（脚本/文档需保留此假设）。

### 1.3 相机进程与 `/var/run`（重启前）

- `pidof di-camera-app-nx300` = **265**；`/proc/265/status`：`Name: di-camera-app-n`、`Pid: 265`、`PPid: 1`、`Uid: 0`；**无 `NSpid:` 行**（`exposure.h:76-83` 会保留 host_pid=265 == guest，可通过）；`/proc/265/exe` → `/usr/bin/di-camera-app-nx300`（原生，无 qemu）；`readlink /proc/265/ns/mnt` 与 `/proc/738/ns/mnt` 均无输出（旧内核可能无 ns 链接）→ `exposure.h:41-46` 走 `stat("/")` vs `stat("/proc/265/root")` 的 dev:ino 比较，两者同为宿主 rootfs，应通过。
- `ls -la /var/run`（重启前）：只有 `nx300m-lut-engine.lock`（0 字节，GET 进入 `nx_lut_lock` 后留下的 tmpfs 锁文件）、`nx300m-mode-dial-x11.lock` 与系统文件；**没有** `nx300m-lut-hook`、`nx300m-lut-strength`、`nx300m-lut-ram-hook`、`nx300m-lut-selection`、`nx300m-lut-status.json`、`nx300m-preview-backend`、`nx300m-photo-hook.stamp`。
- 开机日志：
  - `/tmp/nx300m-mfw/state/lut-boot.log`：`2026-12-19T21:13:00Z LUT_BOOT begin` / `2026-12-19T21:13:00Z LUT_BOOT failed rc=2; preference retained`
  - `/tmp/nx300-lut-engine.log`：`=== Sat Dec 19 21:13:00 UTC 2026 op=boot ===`（shim 对未知子命令 `boot` 落到 `*) exit 2`）。
- `/mnt/mmc/nx300m-mod/.state`：`lut-choice.0` = `NXCH1 1 27ed7bbf 0`（19 B，`lut_choice_store.h` 解码：checksum 覆盖 body `0\n` → **合法的“刻意 Off/原厂”记录**）；无 `lut-choice.1`、无 `lut-tune-*`；`.state/lut-preview` = `0`。

### 1.4 旧 8781 二进制版本定位（只读 `strings`）

`strings /tmp/nx300m-mfw/runtime/bin/nx-remote-controller.arm` 关键字符串（节选）：
- `{"native_service":true,"strength_supported":%s,"persistence_supported":true,"persistent":%s,"image_verified":false,"operation":"`
- `"hook":{"ready":%s,"root_matches":%s,"camera_pid":`
- `hook-unavailable`
- `{"error":"current camera has no matching LUT hook and root"}`
- `{"error":"provide a valid id and optional integer strength from 0 to 100, or use the separate stock action"}`
- `{"error":"current camera LUT hook does not support adjustable strength"}`
- `{"error":"camera LUT hook changed while staging","mutation_may_have_been_applied":true}`
- `PERSIST-WARNING choice visible but durability unconfirmed` / `PERSIST-WARNING selection staged but not saved to card` / `LUT_CONTROL phase=card-persist elapsed_ms=%llu`
- `looks/%s/tune.txt`、`/looks/nx-tune-`、`%s/.state/lut-tune-%s`、`nx_lut_ram_hook_ready`、`lk_strength_ready`、`observed_strength`

对照本地 git 历史（`D:\nx300work\nx300m-mod`）：
- `ee8a844`（2026-11-11）引入 choice store（`NXCH1`）；`looks.h` 在 `ee8a844..9f2bce6`（2026-12-06）之间**完全未改**；`/api/v1/looks/order|rename|delete|tune` 与 `nx_lut_catalog_available` 直到 `b1d4d1b`（2026-12-10）才加入。
- 因此相机上 705,216 B 二进制落在 `ee8a844..9f2bce6` 区间；SD 上 bundle 文件时间 `Nov 21 22:42`，最接近 `adcf8f1`(11-18)/`4a750f0`(11-19)。用 `4a750f0` 的 `looks.h` 与 `lut_engine_shared.h` 作为引用基线（与工作区 HEAD 的 `lk_hook`/`lk_response`/`lk_observe`/`nx_lut_stage*`/`restore`/`stock` 逻辑一致，只是无 order/tune/manage 路由）。
- 该区间 `nx_lut_stage_with_strength()`（4a750f0 的 `lut_engine_shared.h:760-792`）除了写 generation/selection/session、持久化 choice，还会调用 `nx_lut_sync_preview_ex(1)`（`586-738`）——这是本次新增方案的关键，见 §3。

### 1.5 主文档离线结论的实测确认/修正

| 主文档说法 | 实测 | 结论 |
|---|---|---|
| root 可能不是 `/mnt/mmc/nx300m-mod`，需只读确认（§0.4、§2.1.1） | GET `root:"/mnt/mmc/nx300m-mod"`；8781 env `NX300M_MOD_SOURCE_ROOT=/mnt/mmc/nx300m-mod`、`ID=45824:163` | **确认一致**，无需改 8781 启动参数 |
| SD `lut-load.sh`/`mfw-panel.sh`/`lut_engine.arm` 不在本地，是否依赖 ram-hook 未知（§2.1.1 #3） | 相机只读读出三者内容（见 §2） | **shim 不引用 ram-hook**；`lut-load.sh` 是未被调用的 NX300 旧入口（会写 hook marker）；`mfw-panel.sh` 与 LUT marker 无关 |
| 旧快照无 `persistence_supported`（§1.1 末） | GET 返回 `persistence_supported:true`；strings 含 tune/choice store | 修正：二进制是 11-11 之后、12-10 之前的版本；不影响 `lk_hook` 结论 |
| 隐藏 ram-hook 后 S2 需自写 watcher 轮询调用 `sf-loader hot-apply`（§2.1.3） | 8781 stage 自带 `nx_lut_sync_preview_ex` → `smartfilter-preview.sh sync`；NX300 该脚本已支持 `sync` 并调用 `/mnt/mmc/nx-t-session/sf-loader.arm hot-apply` | 新增**选项 A2**：给 shim 补 1 行写 `nx300m-preview-backend`，让 8781 自己同步 S2（可替代 watcher） |
| `/var/run` 重启是否保留 | `stat -f -c %T /var/run` 未直接查，但本轮 reboot 后之前（21:13 启动）的文件已全部消失 | 与 loader 要求 tmpfs 一致；重启即清（adapter 的 starttime 校验仍应保留） |

---

## 2. NX300 实际脚本内容（本轮只读读出，摘要）

| 文件（相机 SD） | 大小/md5 | 关键行为 |
|---|---|---|
| `/mnt/mmc/nx300m-mod/bin/lut_engine.arm` | 4,852 B；md5 `ffb94229b090e1d99184fa8bef112afa`；**是 sh 脚本**（不是 ELF） | `ROOT=${NX300M_MOD_ROOT:-/mnt/mmc/nx300m-mod}`；`SF=/mnt/mmc/nx-t-session/sf-loader.arm`、`BLOB=/mnt/mmc/nx-t-session/sf-ram.bin`、`LUTLOAD=/mnt/mmc/nx-t/lut.arm`、`LUTBLOB=/mnt/mmc/nx-t/blob.bin`；`apply_table`：`$SF hot-apply --pid $PID --blob $BLOB --table ... --look ... --strength ... --session 1` → 写 `/var/run/nx300m-lut-generation` 与 `/var/run/nx300m-lut-selection`（`gen table strength\n`）→ `ensure_photo_hook`（按 `/var/run/nx300m-photo-hook.stamp` 去重，调 `lut.arm apply --pid --blob /mnt/mmc/nx-t/blob.bin --root $ROOT`）；**从不写** `/var/run/nx300m-lut-hook`、`nx300m-lut-strength`、`nx300m-lut-ram-hook`、`nx300m-preview-backend`；`disable|off|stock`：`$SF restore` + `rm -f SEL RAMTAB`；**无 `boot`/`save-preview` 子命令**（`boot`→exit 2，`save-preview`→exit 2） |
| `/mnt/mmc/nx300m-mod/lut-load.sh` | 1,265 B（NX300 改版；原版 `lut-load.sh.nx300m-orig` 9,072 B） | `apply`：`/mnt/mmc/nx-t/lut.arm apply --pid $PID --blob /mnt/mmc/nx-t/blob.bin --root $ROOT` **然后 `printf '%s %s\n' "$PID" "$ROOT" > /var/run/nx300m-lut-hook`**；`restore`：`lut.arm restore` + `rm -f` marker；`status`：cat marker。**当前 shim 不调用它** → 开机/面板 apply 都不会产生 hook marker |
| `/mnt/mmc/nx300m-mod/smartfilter-preview.sh` | 2,369 B | `SF/BLOB/IDENT` 均在 `/mnt/mmc/nx-t-session/`；`sync`：读 `/var/run/nx300m-lut-selection` → `apply_table`（`$SF hot-apply ... --session 1`，成功后写 `/var/run/nx300m-preview-backend` = `smartfilter\n`）；`sync` 在 SEL 不存在时**直接 exit 0（不撤 S2）**；`stop|restore`：`$SF restore` + `rm -f` marker；`enable-s2`：有 SEL 用 SEL，否则用 `sf-identity.bin` |
| `/mnt/mmc/nx300m-mod/lut-boot.sh` | 4,231 B（上游 NX300M 版） | 开机由 `mfw-services.sh:73-74` 后台调用；有保存 choice 时执行 `NX300M_LUT_SKIP_PREVIEW_SYNC=1 "$HERE/bin/lut_engine.arm" boot` → NX300 shim 返回 2 → 日志 `LUT_BOOT failed rc=2; preference retained` |
| `/mnt/mmc/nx300m-mod/mfw-panel.sh` | 2,053 B | `NX300M_MOD_ROOT="$PANEL"`（`fn-panel`）启动 `nxui.arm --mfw-services`；与 LUT marker 无关 |
| `/mnt/mmc/nx300m-mod/looks.txt` | 214 B | 5 行 `id\|label\|0\|0\|0\|0\|0\|0\|0`（即 GET 返回的 5 个；`looks/` 下另有 `nx300-adjust-base` 未列入 catalog） |
| `/mnt/mmc/nx300m-mod/mfw-panel-actions.sh` | 25,960 B | `preview-toggle` 读 `/var/run/nx300m-preview-backend`：`smartfilter` → `stop`；空 → `enable-s2`；预览相关操作直接调用 `$ROOT/smartfilter-preview.sh`；`preview-sync` → `sync` |

`lut_engine.arm` 与 `lut-load.sh` 的 md5：`lut_engine.arm` 已核对 `ffb94229...`；`lut-load.sh` 本轮未取 md5（上机只读补）。

**`/mnt/mmc/nx-t-session` 需复查**：本轮在 21:24 相机重启瞬间查询时该目录 `No such file or directory`（同时刚复位的 `/tmp/nx300m-mfw` 尚未展开完），而 `/mnt/mmc/nx-t/sf-loader.arm`（md5 `8e6e20b3cf14430e7710017c5000307e`，78,288 B）与 `sf-ram.bin`（`b6a2d7273d1b47b49cfb5b62033996f0`，126,976 B）存在。shim 与 `smartfilter-preview.sh` 都依赖 `/mnt/mmc/nx-t-session/`，因此必须在上机只读清单里确认：该目录是否在完整开机后被某脚本创建（`grep -rl nx-t-session /mnt/mmc`），或只是本次重启窗口的暂时缺失。**主文档 adapter 默认 `SF_LOADER=/mnt/mmc/nx-t/sf-loader.arm`，与 shim 实际路径不一致；若启用 adapter watcher，应设为 `SF_LOADER=/mnt/mmc/nx-t-session/sf-loader.arm SF_BLOB=/mnt/mmc/nx-t-session/sf-ram.bin`（或按现场确认）。**

---

## 3. 根因复核（两层）与新增方案 A2（利用 8781 自带 sync）

### 3.1 根因两层（均已证实）

1. **当前状态（重启后未注入 LUT）**：`/var/run/nx300m-lut-hook` 不存在 → `lk_hook()` 第 10 行 `if (!file) return 0;` → `root_matches:false`、`camera_pid:null`、`ready:false` → `stage:"hook-unavailable"`、`selectable:false`。开机链里 `lut-boot.sh` 调 shim `boot` 返回 2；面板未操作 → 三个 marker 全无。
2. **即使面板 apply 让 LUT 活跃**：`lut_live_loader.c` `publish_markers()`（152-171 行）会写 `nx300m-lut-ram-hook`（5 字段 `<pid> <starttime> <root> <region> <length>`）、`nx300m-lut-strength`（`<pid> <root> 1`）、`nx300m-lut-hook`（`<pid> <root>`）。8781 `nx_lut_hook_binding_ready()`（4a750f0 `lut_engine_shared.h:422-426`）看到 ram-hook 即进入 `nx_lut_ram_hook_ready()`（同文件 `338-420`）：`h.reserved[3] != NX_LUT_BLOB_BUILD`（NX300 blob 的 build tag = `3954925226U`，见 `nx300-mod/lut-port/build/lut_ram_blob_build.h:2`）以及 NX300M 偏移/映射区间校验必失败 → `root_matches:true, ready:false`。所以只用 loader 原生 marker **不够**，必须让 8781 看不到 ram-hook（或在 8781 重编时加 NX300 校验分支，见主文档方案 B 的 `8781-nx300-ram-hook.patch`）。
3. **主文档方案 A（adapter）为什么现在安全**：实测 NX300 shim **不引用 ram-hook**；`ensure_photo_hook` 用 `PHOTO_STAMP`（pid+starttime）去重；`lut.arm` 的 `clear_markers/restore` 只处理规范名，adapter 把 hold 文件保存/还原即可。`lut-load.sh status` 读 hook marker、`lut.arm status` 读 ram-hook（仅诊断用），无脚本用 ram-hook 决定是否重新注入。

### 3.2 新增选项 A2：不写 watcher，让 8781 自己同步 S2（推荐与 A 搭配）

8781 旧二进制 `POST /api/v1/looks/select` 在 `nx_lut_stage_with_strength()` 成功写 SEL 后会调用 `nx_lut_sync_preview_ex(1)`（4a750f0 `lut_engine_shared.h:586-738`）：

1. `NX300M_LUT_SKIP_PREVIEW_SYNC` 未设；
2. 读 `/var/run/nx300m-preview-backend`，仅当内容为 `smartfilter\n` 时 `have_backend=1`；
3. 否则读 `.state/lut-preview`（当前 `0`）：`!have_backend && preference!=1` → **直接 return 0**（只写 SEL + 持久化 choice，不碰 S2）；若 `preference==1` 且无 marker → 会 fork `$runtime/lut-boot.sh`（NX300 上又会在 shim `boot` rc=2 失败，**所以上机期间保持 `.state/lut-preview=0`**，直到 `lut-boot.sh`/shim `boot` 修复）；
4. `have_backend=1` 时：检查 `root`/`runtime`（`NX300M_MOD_ROOT=/tmp/nx300m-mfw/runtime`，tmpfs 且 `realpath` 一致，满足）→ `$runtime/smartfilter-preview.sh sync`；当前 NX300 `smartfilter-preview.sh` 存在（staged 到 runtime）且支持 `sync`：读新 SEL → `$SF hot-apply --pid --blob /mnt/mmc/nx-t-session/sf-ram.bin --table ... --look <id> --strength <n> --session 1` → 写 `smartfilter` marker。
   - 若 liveview 未就绪（无 `videosrc` 线程），`allow_defer=1` 会 fork 一个 detached worker 轮询到 liveview 就绪后同样执行 `sh smartfilter-preview.sh sync`；参数兼容。
   - 若 `smartfilter-preview.sh` 返回非 0（如 `sf-loader` rc=76 pending 或 rc=3 busy），8781 返回 **HTTP 500** `{"error":"could not stage LUT selection","mutation_may_have_been_applied":true}`——**selection 已写入/已持久化**，GET 仍显示新选择；前端/调用方应把它当作“暂存成功但 S2 同步未确认”，重新 GET 确认，不要重复狂点。
5. 实测阻塞点：NX300 shim `apply_table` 调 `$SF hot-apply` 成功后**没有写** `/var/run/nx300m-preview-backend`（NX300 `smartfilter-preview.sh` 才写）。所以用户从面板（shim 路径）应用 LUT 后，8781 看不到 backend，远程 select 不会同步 S2。

**补丁（草稿，无重编）**：`lut_engine.arm.remote-sync`（相对相机原文件 md5 `ffb94229...` 的精确补丁 `lut_engine.arm.remote-sync.patch`）：
- `apply_table` 在 `$SF hot-apply` 成功、写完 SEL 后：`printf 'smartfilter\n' > /var/run/nx300m-preview-backend 2>/dev/null || :`；
- `disable|off|stock`：`rm -f "$SEL" "$RAMTAB" /var/run/nx300m-preview-backend`。

效果：
- 面板 shim apply 后 marker 与 S2 实际状态一致 → 8781 的 select 自动调 `smartfilter-preview.sh sync` 刷新取景，**无需 adapter watcher**；
- `POST /api/v1/looks/stock` 时：8781 先 `unlink SEL`，再 `nx_lut_sync_preview()` → `smartfilter-preview.sh sync`；原 NX300 `sync` 在无 SEL 时直接 `exit 0`，**不会撤 S2**（旧表仍留在取景）。可选补丁 `smartfilter-preview.sh.remote-stock`（相对 2,369 B 原文件）把 `sync` 无 SEL 分支改为 `$SF restore` + `rm -f "$MARKER"`，使远程“恢复原厂”同时撤取景；不改时请用面板关闭/`smartfilter-preview.sh stop` 或接受“远程 stock 只还原照片、取景需面板关一次”。
- 两条路线不冲突：如已启用 adapter watcher（轮询 SEL 调 sf-loader），加上本补丁后 8781 也会调 sync；`sf-loader` 自带 control lock，重复 hot-apply 返回 3/幂等，但建议**二选一**：优先用 A2（少一个常驻进程），watcher 仅作 A2 失败时的后备。

### 3.3 推荐最终最小组合（按阶段）

- **Phase 0（只读）**：
  1. 等相机完整开机后跑 `probe_readonly.sh` + 本文 §4 的补项；
  2. 确认 `/mnt/mmc/nx-t-session/` 存在与 md5；确认 `/var/run` 无 `nx300m-lut-ram-hook`；确认 GET `root=/mnt/mmc/nx300m-mod`、8781 env 身份仍 `45824:163`（`stat -c %d:%i /mnt/mmc/nx300m-mod`）；
  3. 确认 `.state/lut-preview=0`、`.state/lut-choice.0` 仍为 Off 或备份之；确认 `nx300m-lut-engine.lock` 之外无 marker。
- **Phase 1（不改 SD、不重编）**：面板选一次 LUT（现有已验证路径）→ 只读看：`nx300m-lut-hook`/`strength`/`ram-hook` 均在，8781 GET 预期 `root_matches:true, ready:false`（证实第二层）。随后跑主文档 `lut-hook-adapter.sh enable`（或等价操作：备份并 `mv ram-hook → hold`，确保 hook marker 内容=`<cam_pid> /mnt/mmc/nx300m-mod`、strength=`<cam_pid> /mnt/mmc/nx300m-mod 1`）→ GET 预期 `hook.ready:true, root_matches:true, camera_pid:<pid>`, `selectable:true`, `strength_supported:true`; `/api/v1/camera/info` 的 `looks/lut_selection` 变 `true`。
- **Phase 2（远程选择，照片）**：`POST /api/v1/looks/select {"id":"nx-original-sunlight","strength":100}`（或网页）；核对 SEL=`<gen> /mnt/mmc/nx300m-mod/looks/nx-original-sunlight/table.d4lut 100`；拍一张看照片变化；`cat /var/run/nx300m-lut-status.json` 应有 `active:1/forwarded_mask:7/stage:forwarded-to-stock-api`；GET `status.*` 仍可能是 staged（已知嵌套 stats 限制）。
- **Phase 3（S2 取景）**：二选一：
  - **A2（推荐）**：备份 `/mnt/mmc/nx300m-mod/bin/lut_engine.arm`（md5 `ffb94229...`）→ 用 `lut_engine.arm.remote-sync` 替换 → 重启相机（或确认 runtime 重新 staged）→ 面板 apply → `cat /var/run/nx300m-preview-backend` 应为 `smartfilter` → POST select 观察取景随动；观察 `/tmp/nx300-lut-engine.log` 与取景。若出现 500 但 SEL/GET 已更新，按“已暂存、S2 待确认”处理。
  - **B（不改 SD）**：主文档 adapter `start-watch`（注意 `SF_LOADER`/`SF_BLOB` 指向 `/mnt/mmc/nx-t-session/...` 或现场实际路径），先 `DRY_RUN=1`。
  - 若要远程 stock 同时撤 S2：在 A2 上再选装 `smartfilter-preview.sh.remote-stock`（同样先备份）。
- **Phase 4（可选）**：`optional-blob-status-flat.patch` 需在构建机重编 blob（clang/lld + `python3 tools/build_lut_ram_blob.py --output-dir out`，见 `blob/blob.yml`；会改 build tag，需重验照片链），仅当需要 GET `status.forwarded=true` 时做；不建议与 Phase 1–3 同批。

### 3.4 回滚

- adapter：`lut-hook-adapter.sh disable`（还原 ram-hook、清 hold/state；详见主文档 README）。
- shim/preview 补丁：替换前备份 `*.remote-bak-<ts>`，回滚 `cp -p` 回原文件后重启；或直接用本目录 `*.nx300-orig`（md5 校验后）覆盖。
- 选择状态：Phase 2 前备份 `/var/run/nx300m-lut-selection`（若有）与 `/mnt/mmc/nx300m-mod/.state/lut-choice.0`、`lut-ch-tune` 不涉及；测试结束用面板重选/关闭，或 `POST stock`（配合 remote-stock 补丁）；重启清 `/var/run` 但 `.state/lut-choice.0/.1` 会保留 8781 写的选择（choice 是 SD 持久数据），如需完全恢复测试前的 Off 记录，用备份文件覆盖 `.state/lut-choice.0` 并删除 `.state/lut-choice.1`、`lut-choice.lock` 可重建。
- 8781 本身无任何修改（未重编、未改二进制/环境）。

---

## 4. 上机只读第一步（更新后清单，替代/补充主文档 §5）

先做（约 30 秒，全部只读）：

```sh
# 0) 等 uptime 稳定、:8781 已 LISTEN 后再跑；不要重定向到 SD
uptime; ls -la /var/run/nx300m-lut* /var/run/nx300m-preview* /var/run/nx300m-photo-hook.stamp 2>&1
ls -la /mnt/mmc/nx-t-session /mnt/mmc/nx-t 2>&1
md5sum /mnt/mmc/nx300m-mod/bin/lut_engine.arm /mnt/mmc/nx300m-mod/lut-load.sh \
       /mnt/mmc/nx300m-mod/smartfilter-preview.sh /mnt/mmc/nx-t-session/sf-loader.arm \
       /mnt/mmc/nx-t-session/sf-ram.bin /mnt/mmc/nx-t/sf-loader.arm /mnt/mmc/nx-t/sf-ram.bin 2>&1
cat /mnt/mmc/nx300m-mod/.state/lut-preview /mnt/mmc/nx300m-mod/.state/lut-choice.0 2>&1
cat /tmp/nx300m-mfw/state/lut-boot.log 2>&1
p=$(sed -n 1p /tmp/nx300m-mfw/state/remote.pid); echo remote=$p; \
  tr '\0' '\n' < /proc/$p/environ | grep -E 'NX300M_|NX_STATE|NX_REMOTE_LISTEN'; \
  c=$(pidof di-camera-app-nx300); echo cam=$c; readlink /proc/$c/exe; \
  stat -c '%d:%i' /mnt/mmc/nx300m-mod; grep -E '^(Name|Pid|PPid|NSpid)' /proc/$c/status
```

PC 端只读：
```sh
curl -s http://192.168.1.142:8781/api/v1/looks
curl -s http://192.168.1.142:8781/api/v1/camera/info
```

判定：
- GET `root` 仍 `/mnt/mmc/nx300m-mod`、`hook:{ready:false,root_matches:false,camera_pid:null}`；8781 env 身份 == `stat` 的 `dev:ino`；相机 pid == `pidof`；
- `/var/run` 无 `nx300m-lut-hook`/`ram-hook`/`preview-backend`；
- `/mnt/mmc/nx-t-session` 若仍不存在 → 说明 shim/smartfilter-preview 的 S2 路径现场缺目录（需查 `grep -rl nx-t-session /mnt/mmc` 找创建者，或把 adapter 路径改回实际可用目录；**先不要做任何写操作**，报告给用户）。

可选只读定位二进制精确版本（确认 `stage_with_strength` 是否含 deferred 路径，与本方案无关但可留证）：
```sh
strings /tmp/nx300m-mfw/runtime/bin/nx-remote-controller.arm | grep -E 'LUT_PREVIEW_DEFERRED|LUT_PREVIEW_BUSY_PENDING|order_supported|tune_supported' | head
```

---

## 5. 风险与注意事项（增量）

1. **不要写 `.state/lut-preview=1`**（当前为 0）：旧 8781 在无 preview-backend marker 且偏好=1 时会 fork `lut-boot.sh`，NX300 上 `lut_engine.arm boot` 未实现（rc=2），会留下重复失败日志；应先把 shim `boot` 或保存的 choice 恢复流程修好。
2. **远程选择与面板同时操作**：8781 用 `/var/run/nx300m-lut-engine.lock` 的 flock；NX300 shim **不获取该锁** → 同时操作可能互相覆盖 `nx300m-lut-generation`/`selection`（概率低，一次只做一边）。
3. **上传补丁前校验基准 md5**：`lut_engine.arm` 期望 `ffb94229b090e1d99184fa8bef112afa`（4,852 B），`smartfilter-preview.sh` 期望 2,369 B；不符时不要套用，先只读拉回比对。
4. **`POST select` 可能返回 500**：当 preview-backend=smartfilter 且 `smartfilter-preview.sh sync` 失败/`sf-loader` pending(76)/busy(3) 时，8781 返回 500 但 `mutation_may_have_been_applied:true`；selection 已暂存；先 GET 核对再决定重试。
5. **隐藏 ram-hook 期间 loader 重新发布 marker**：若面板 apply 触发 `lut.arm apply`（新相机 pid 或 stamp 不匹配），会重新创建规范名 `nx300m-lut-ram-hook`，8781 立刻回到 `ready:false`；adapter watcher 会再次 hold；A2 补丁不处理这一点——Phase 1 后避免在 adapter 已 enable 时再重新 apply 照片 hook（或由 watcher 重新 hide）。
6. **`/var/run` 中 `nx300m-lut-engine.lock`**：仅 0 字节 flock 文件；GET 会留下它，无害。
7. **相机在 21:24 左右重启过一次**：本文所有相机实测来自重启前（21:19–21:23）；重启后 PID 会变（历史上相机 pid 可能再次为 265，8781 pid 变了），所有脚本/校验均须按现场 `pidof`/`remote.pid` 动态取，不能硬编码。
8. **未做任何相机写入**：只读 GET 中 `GET /api/v1/looks` 会执行 `nx_lut_lock` 并在 `/var/run` 留下 0 字节锁文件（tmpfs，重启已清）。

---

## 6. 本轮新增草稿文件（均在 `D:\nx300work\out\remote-lut-hook-draft\`）

| 文件 | 说明 |
|---|---|
| `lut_engine.arm.nx300-orig` | 相机原 shim 的只读转录（4,852 B，md5 **等于**相机 `ffb94229b090e1d99184fa8bef112afa`，可用作回滚/基准） |
| `lut_engine.arm.remote-sync` | 补丁后 shim：apply 成功写 `/var/run/nx300m-preview-backend=smartfilter`；disable/stock 删除之 |
| `lut_engine.arm.remote-sync.patch` | 相对原 shim 的 unified diff（2 个 hunk） |
| `smartfilter-preview.sh.nx300-orig` | 相机原脚本转录（2,369 B，与相机 `ls -l` 大小一致） |
| `smartfilter-preview.sh.remote-stock` | 可选：`sync` 无 SEL 时 `$SF restore` + 删 marker，使远程 stock 同时撤 S2 |
| `smartfilter-preview.sh.remote-stock.patch` | 上述可选补丁 |
| `optional-blob-status-flat.patch` | 可选：NX300 blob 的 `status.json` 去掉嵌套 `stats`，使旧 8781 `lk_observe` 能解析（需构建机重编 blob，非必需） |

主文档已有的 `probe_readonly.sh` / `lut-hook-adapter.sh` / `looks-client-example.js` / `8781-nx300-ram-hook.patch` / `README.md` 保持原样；本补丁与 adapter **可选二选一**（A2 推荐；使用 A2 时 adapter 仅用于 hide/restore ram-hook，不必开 watcher）。
