# NX300 / 8781 远程选 LUT（`hook-unavailable`）根因与最小接入方案

- 日期：2026-12-19
- 范围：**纯离线分析与草稿**。本轮未连接相机、未发 HTTP、未 telnet、未改仓库、未提交 git；只读取本地源码/二进制样本/文档，只在 `D:\nx300work\out\` 下产出。
- 目标：解释 `GET :8781/api/v1/looks` 的 `selectable:false` / `hook:{"ready":false,"root_matches":false}` / `status.stage:"hook-unavailable"`，给出优先**不重编 8781** 的最小接入方案。
- 草稿目录：`D:\nx300work\out\remote-lut-hook-draft\`

---

## 0. 结论摘要

1. **`hook.ready:false` / `root_matches:false` 的直接原因（当前开机状态）**：
   - 8781 的 `GET /api/v1/looks` 走 `looks.h` 的 `lk_hook()`：读 `/var/run/nx300m-lut-hook`，**文件不存在就直接返回 0**，此时 `root_matches` 保持初始值 `false`（`nx300m-mod/mod/metol/remote/looks.h:8-17`）。
   - 相机重启后 `/var/run` 只有 `nx300m-mode-dial-x11.lock`、`nx300m-lut-engine.lock`，**没有 `nx300m-lut-hook`、也没有 `nx300m-lut-selection`**（说明 LUT 尚未注入）。所以这不是 8781 路由坏了：GET 已走到 `lk_response()`，只因 `ready=false`，所有 `looks[].selectable = ready && table_valid` 都是 `false`，`status.stage` 落到 `"hook-unavailable"`（`looks.h:96,111`）。
2. **即使通过面板/手动把 NX300 LUT 注入起来，旧 8781 仍然不会 ready**：
   - NX300 的 RAM loader 在 `apply` 成功后会**同时写三个 marker**（`nx300-mod/lut-port/build/lut_live_loader.c:152-171`，本地二进制样本 `out/lut_live_loader.arm`/`nx300-mod/lut-port/build/lut_live_loader.arm` 均含这三个字符串）：
     - `/var/run/nx300m-lut-hook` → `<camera_pid> <root>`
     - `/var/run/nx300m-lut-strength` → `<camera_pid> <root> 1`
     - `/var/run/nx300m-lut-ram-hook` → `<pid> <starttime> <root> <region> <length>`
   - 旧 8781 的 `nx_lut_hook_binding_ready()` 只要看到 `/var/run/nx300m-lut-ram-hook` 存在，就按**上游 NX300M 的 RAM blob 校验**（`lib_engine_shared.h:1382-1464` → `1466-1470`）：
     - 第一道：`h.reserved[3] != NX_LUT_BLOB_BUILD`（`lut_engine_shared.h:1409`）。NX300 blob 的 build tag 是 **3954925226**（`nx300-mod/lut-port/build/lut_ram_blob_build.h:2`，本地 blob 头部实测 `reserved[3]=0xebbb5eaa`）；而 8781 旧二进制对应的上游源码 build tag 是 `3718674890`（f5fda7a/4cb34a7）或 `20261031`（bfbcbec）或 `1308312441`（当前 HEAD），**没有一个等于 3954925226** → 直接报 `resident-code-build` 失败。
     - 第二道（就算忽略 build tag）：上游按 NX300M 常量反推 `iq = config.original_update - 0x350dc0`，再要求 `lut_vptr == iq+0x3bfd08`、`factory_red == iq+0x36b184`；NX300 实际是 `original_update=iq+0x350a88`、`lut_vptr=iq+0x3bed08`、`factory_red=iq+0x36aec8`（`nx300-mod/lut-port/build/lut_live_loader.c:332-333`、`lut_live_stock.h:2-9`）。两者 delta 分别是 `0x6e280` vs `0x6ef48`（差 `0xcc8`）、`0x1a440` vs `0x1a3c4`（差 `-0x7c`）→ `config-offsets` 失败。
     - 第三道：`/proc/<pid>/maps` 的 `seen==63` 还要求 `libiq-fw-slpcam.so` 的 rw 段覆盖 `iq+0x3bfd08..iq+0x3c2ab8` 等 NX300M 区间（`lut_engine_shared.h:1432-1451`），NX300 地址布局不同，也不保证满足。
   - 所以“只补一个 marker 文件”在 LUT 真正生效时**还不够**：只要 NX300 loader 写了 `nx300m-lut-ram-hook`，旧 8781 就必然走严格上游校验并失败（通常表现为 `root_matches:true, ready:false`）。
3. **最小可行接入（无需重编 8781）**：
   - 关键点：旧 8781 的 `nx_lut_hook_binding_ready()` 在**没有** `/var/run/nx300m-lut-ram-hook` 时直接 `return errno==ENOENT`（即返回 1，沿用“旧 preload hook 协议”分支，`lut_engine_shared.h:1466-1470`）。
   - 因此只要在 NX300 LUT 已注入（hook 活跃）时，让 8781 看到：
     1. `/var/run/nx300m-lut-hook` 内容 = `<当前 di-camera-app-nx300 pid> <8781 配置的 root>`（NX300 loader 本来就会写，root 需匹配）；
     2. `/var/run/nx300m-lut-strength` 内容 = `<pid> <root> 1`（loader 本来就会写，协议 1 正好满足 8781 的强度判定）；
     3. **`/var/run/nx300m-lut-ram-hook` 对 8781 不可见**（运行时 rename 到同分区 hold 文件）；
     4. 相机进程身份校验 `ex_ready_pid(pid)` 能通过（NX300 的 `di-camera-app-nx300` 单进程，`/proc/<pid>/exe`/cmdline/ns 都满足 `exposure.h:34-98`）。
   - 之后 8781 的 `POST /api/v1/looks/select` 会直接写 `/var/run/nx300m-lut-generation` 与 `/var/run/nx300m-lut-selection`（`<gen> <root>/looks/<id>/table.d4lut <strength>`，`f5fda7a` 版 `looks.h`/`lut_engine_shared.h:308-325`），**格式与 NX300 blob 读取的 selection 完全一致**（`nx300-mod/lut-port/blob/lut_ram_blob.c:206-249`，也见 `lut-port/docs/05-photo-lut-working.md:72-85`）。
   - **取景 S2 需要额外一步**：NX300 的 S2 loader 不是自己读 selection，而是要求调用方带 `--table/--look/--strength` 调 `hot-apply`（`smartfilter-s2/runtime/smartfilter_loader.c:522-639, 1216`）。因此草稿附带一个轻量 watcher：发现 selection 变化时调用 `sf-loader.arm hot-apply ...` 热刷新取景（无 ptrace 停窗）；不想启用可 `S2_STOCK_MODE=none` 只让拍照 LUT 生效。
   - **已知表现限制**：NX300 blob 的 `/var/run/nx300m-lut-status.json` 带有嵌套 `"stats":{...}`（`lut_ram_blob.c:323-340`），旧 8781 的 `lk_observe()` 是扁平解析器（`looks.h:40-79`），遇到嵌套对象会解析失败。结果：远程选 LUT 功能本身（`selectable`、POST、selection 写入、photo LUT）可用，但 8781 GET 的 `status.current_camera/selection_matches/forwarded` 会是 `false`、`stage` 停在 `"staged-awaiting-stock-call"`（只是状态显示不准，不影响选择）。重编 8781 时可顺带修。
4. **何时必须重编/改其它东西**：
   - 若只读确认发现 `GET /api/v1/looks` 的 `root` 不是 `/mnt/mmc/nx300m-mod`（例如是 `/tmp/nx300m-mfw/runtime` 或 `/mod`），则无重编方案不可行（marker root 匹配失败、selection 路径也不在 NX300 blob 的 `config.root` 下）→ 需重编 8781 或让 8781 带 `NX300M_MOD_SOURCE_ROOT=/mnt/mmc/nx300m-mod`+`NX300M_MOD_SOURCE_ID` 重新拉起（这属于启动入口调整，不一定要重编）。
   - 若只读确认发现 NX300 `lut_engine.arm` shim 依赖 `/var/run/nx300m-lut-ram-hook` 存在（比如据此判断 hooks 已装、否则重跑 ptrace apply）→ 不能简单隐藏 marker，需要走方案 B（重编 8781，草稿补丁 `8781-nx300-ram-hook.patch`）或改 NX300 loader/shim（方案 C，风险更高）。

---

## 1. 判定逻辑源码证据

### 1.1 8781 侧（上游 `D:\nx300work\nx300m-mod`；`upstream/nx300m-mod` 同文件）

路由与 capability：
- `mod/metol/remote/remote.c:1451-1457`：`/api/v1/looks`、`/api/v1/looks/select`、`/api/v1/looks/stock` 等全部指向 `lk_request()`。
- `mod/metol/remote/remote.c:1409-1422`：`/api/v1/camera/info` 里 `lut_ready=lk_ready()`（= `lk_hook`）、`lut_available=lut_ready && lk_library_available()`，输出 `looks` 与 `lut_selection`。cap 为 false 只是因为 `lk_hook` 返回 0。

`lk_hook()`（`mod/metol/remote/looks.h:8-17`）：

```c
static int lk_hook(int *camera_pid,int *root_matches) {
    *camera_pid=0;*root_matches=0;
    FILE *file=fopen("/var/run/nx300m-lut-hook","r");if (!file) return 0;      // ← 当前状态在此返回
    int guest=0;char root[161],extra;int fields=fscanf(file,"%d %160s %c",&guest,root,&extra);fclose(file);
    const char *configured=nx_lut_data_root();
    if (fields!=2 || !nx_mod_root_valid(root) || !configured) return 0;
    *root_matches=!strcmp(root,configured);
    int host=0;if (!ex_ready_pid(guest,&host)) return 0;
    *camera_pid=guest;return *root_matches && nx_lut_hook_binding_ready(guest,host,configured);
}
```

判定条件逐项：

| # | 条件 | 源码位置 | 失败时 GET 表现 |
|---|---|---|---|
| 1 | `/var/run/nx300m-lut-hook` 可读 | `looks.h:10` | `ready:false, root_matches:false`（当前即此） |
| 2 | 正好 2 个字段：`<pid> <root>`（尾随空白被 `%c` 前的空格吃掉，多余 token 会失败） | `looks.h:11,13` | 同上（root_matches 仍 false） |
| 3 | `root` 合法：绝对路径、`[A-Za-z0-9/_\-.]`、无 `.`/`..`、长度<160、无尾斜杠 | `looks.h:13` + `mod_paths.h:8-25` | 同上 |
| 4 | 8781 能解析出 `configured = nx_lut_data_root()` 且与 marker root 相同 | `looks.h:12,14` + `lut_engine_shared.h:159-167`、`mod_paths.h:27-31` | `root_matches:false` |
| 5 | `ex_ready_pid(guest)`：`/proc/<pid>/exe`、`cmdline` 基名为 `di-camera-app-nx300`（或 `di-camera-app`），`NSpid` 最后一级等于 guest，mnt namespace 相同 | `looks.h:15` + `exposure.h:34-98` | `camera_pid:null`、`ready:false` |
| 6 | `nx_lut_hook_binding_ready(guest,host,configured)` | `lut_engine_shared.h:1466-1470` | 见下 |

`nx_lut_data_root()`（`lut_engine_shared.h:159-167`）：
- 若环境里 `NX300M_MOD_SOURCE_ROOT` 与 `NX300M_MOD_SOURCE_ID` **都未设置** → 返回 `nx_mod_root()` = `getenv("NX300M_MOD_ROOT")`（不合法则 NULL），默认 `/mod`；
- 若两者都设置且 `source` 通过 `nx_mod_root_valid`、`realpath(source)==source`、`stat(source)` 的 `dev:ino` 等于 `SOURCE_ID` → 返回 `source`；
- 其它情况（只设其一、空 ID、身份变化、源目录不可用）→ **返回 NULL**（GET 直接 503）。

按 NX300 现有启动链（`out/autoexec-deployed-20261219.sh:32-33` → `NX300M_MOD_ROOT=/mnt/mmc/nx300m-mod` 调 `mfw-service-entry.sh`，实际服务在 `/tmp/nx300m-mfw/runtime` 展开；上游 `mod/deployment/mfw/ram-stage.sh:39-40` 会导出 `NX300M_MOD_SOURCE_ROOT=<SD source> NX300M_MOD_SOURCE_ID=<dev:ino> NX300M_MOD_ROOT=/tmp/nx300m-mfw/runtime`），**最可能** 8781 的 `configured` 是 `/mnt/mmc/nx300m-mod`（与 NX300 loader 一致）。**必须只读核对 `GET /api/v1/looks` 返回里的 `"root"` 字段与 `/proc/<8781pid>/environ`**，不能假定。

`nx_lut_hook_binding_ready()`（`lut_engine_shared.h:1466-1470`，f5fda7a..HEAD 逻辑一致）：

```c
static inline int nx_lut_hook_binding_ready(int camera_pid,int host_pid,const char *root) {
    struct stat state;
    if (!lstat(NX_LUT_RAM_MARKER,&state)) return nx_lut_ram_hook_ready(camera_pid,host_pid,root);
    return errno==ENOENT; /* Existing preload hook protocol is unchanged. */
}
```

- `/var/run/nx300m-lut-ram-hook` **不存在** → 返回 `errno==ENOENT` = 真（“preload hook 协议”，只凭 marker + 进程身份）。
- `/var/run/nx300m-lut-ram-hook` **存在** → 进入 `nx_lut_ram_hook_ready()`（`lut_engine_shared.h:1382-1464`），对 NX300 必挂：
  - `1409`: `h.reserved[3]!=NX_LUT_BLOB_BUILD` → `resident-code-build`（NX300 build=3954925226；上游候选 3718674890 / 20261031 / 1308312441，均不等）。
  - `1425-1428`: 要求 `original_update>=0x350dc0`、`iq=original_update-0x350dc0`、`original_reset==iq+0x350e0c`、`lut_vptr==iq+0x3bfd08`、`factory_red==iq+0x36b184`。NX300：`original_update=iq_bias+0x350a88`、`original_reset=iq_bias+0x350ad4`（差 0x4c，恰好同上）、`lut_vptr=iq_bias+0x3bed08`（delta 0x6e280 ≠ 0x6ef48）、`factory_red=iq_bias+0x36aec8`（delta 0x1a440 ≠ 0x1a3c4）→ `config-offsets`。
  - `1432-1451`: 要求 `libiq-fw-slpcam.so` r-x/rw/r 映射覆盖 `original_update..original_reset+12`、`iq+0x3bfd08..iq+0x3c2ab8`、`factory_red..+1460`，`libudd.so.3.1` r-x 覆盖 `original_ipcs..+240`，加上匿名 r-x/rw-p 共 `seen==63`；NX300 区间不同，不保证满足。
  - `1453`: starttime 校验（NX300 ram-hook 第二字段同样是 starttime，格式一致）。

响应字段（`looks.h:96,100-133`）：
- `stage = !ready ? "hook-unavailable" : ...`（96）
- `hook:{ready, root_matches, camera_pid}`（105-106）
- `looks[i].selectable = ready && table_valid`（111）
- 因此当前 `hook-unavailable` + 全 `selectable:false` 完全对应 `lk_hook()==0`，没有其它隐藏判定（如 looks.txt 缺失会 503；这里返回了 5 个 looks，说明 catalog 正常、root 可读）。

旧二进制版本核对：
- 8781 `service_revision="20261031-fn-evdev"` 见 `mod/metol/remote/remote.c` 常量；该常量自 `bfbcbec`/`f5fda7a`（2026-10-31）起就存在。
- 对应快照的 `looks.h` 字段为 `native_service / strength_supported / persistent / image_verified / operation / root / hook / looks / selection / status`（无后期 `manage_supported/order_supported/tune_supported/persistence_supported`），与本次观察到的 JSON 风格一致。
- 关键逻辑 `lk_hook` / `nx_lut_hook_binding_ready` 在 `bfbcbec`、`f5fda7a`、`4cb34a7`、HEAD 均一致；`NX_LUT_BLOB_BUILD` 分别为 `20261031`（bfbcbec）、`3718674890`（f5fda7a、4cb34a7）、`1308312441`（HEAD），**均不等于 NX300 的 3954925226**。结论不依赖旧二进制到底是哪一天编的。

### 1.2 NX300 侧实际协议与文件（本地源码/样本）

| 项 | 事实 | 证据 |
|---|---|---|
| marker 写入者 | NX300 loader `apply` 成功 → `publish_markers()` 写三个 marker；`restore` 时 `clear_markers()` 清掉 | `nx300-mod/lut-port/build/lut_live_loader.c:152-171, 411-412, 405-409` |
| hook marker | `/var/run/nx300m-lut-hook` = `<pid> <root>\n` | 同上 `170` |
| strength marker | `/var/run/nx300m-lut-strength` = `<pid> <root> 1\n`（协议 1，正好满足 8781 `lk_strength_ready`） | 同上 `169`；`looks.h:22-33` |
| ram-hook marker | `/var/run/nx300m-lut-ram-hook` = `<pid> <starttime> <root> <region> <length>\n` | 同上 `167-168` |
| 二进制字符串 | 本地样本 `out/lut_live_loader.arm`（md5 `a36468f4...`）与 `nx300-mod/lut-port/build/lut_live_loader.arm`（`66a114b8...`）都含 `nx300m-lut-hook` / `nx300m-lut-ram-hook` / `nx300m-lut-strength` | 本轮离线 strings 扫描 |
| NX300 blob build tag | `3954925226U`；本地 `lut_ram_blob.bin` 头 `reserved[3]=0xebbb5eaa` | `lut-port/build/lut_ram_blob_build.h:2`；头部解析 |
| NX300 blob 偏移 | `cfg.original_update=iq+0x350a88`、`original_reset=iq+0x350ad4`、`original_ipcs=udd+0x955c8`、`lut_vptr=iq+0x3bed08`、`factory_red=iq+0x36aec8` | `lut_live_loader.c:332-333`、`lut_live_stock.h:2-9` |
| selection 读取 | 读 `/var/run/nx300m-lut-selection`：`<generation> <path> [strength]`，路径必须以 `<config.root>/looks/` 开头、字符集受限、表文件 4380 B；按 `stat` stamp 缓存；每次 `CIpcParameterNode::Update` 读取 | `lut-port/blob/lut_ram_blob.c:194-249`；`docs/05-photo-lut-working.md:72-94` |
| 状态 JSON | blob `publish()` 写 `/var/run/nx300m-lut-status.json`，含 `guest_pid/root/selection_path/generation/strength/active/forwarded_mask=7/stage/composition`，**并附嵌套 `stats:{...}`** | `lut_ram_blob.c:295-350` |
| S2 取景 | `sf-loader.arm hot-apply --pid P --blob ... --table <table.d4lut> --look <id> --strength <n>` 把表拷入常驻 mailbox（无停窗）；`stock` 恢复原厂；loader 自己**不读** selection | `smartfilter-s2/runtime/smartfilter_loader.c:522-639, 641-691, 1216`；`tools/cam_control.py:580-581` |
| NX300 `lut-load.sh` / `mfw-panel.sh` / `lut_engine.arm` shim | **仅存在于相机 SD，不在本地仓库/out**；内容与 `--root` 实参、是否读 ram-hook marker 必须上机只读确认（见 §6） | 盘点 `out/nx300-porting-backlog.md:58`、`out/nx300-porting-draft/README.md:33` |
| shim 设计（文档） | 新 shim：`sf-loader hot-apply` 管取景；拍照钩子每个进程只装一次；换风格 bump 代次，两条链下次 Update/帧自动读新表（原文；“自动读新表”对 S2 需由 shim 调 hot-apply 下发，见上表） | `docs/legacy/NX300_PORT_ANALYSIS.md:322-330` |

### 1.3 8781 `lk_observe` 与 NX300 status JSON 的兼容性细节

旧/新 `looks.h` 的 `lk_observe()`（`looks.h:40-79`）逐 token 解析顶层 `{...}`，只认 9 个键名，遇到未知键仍按“值 token 到 `,` 或 `}` 为止”处理。NX300 blob 在末尾写了 `"stats":{...}` 嵌套对象（`lut_ram_blob.c:333-340`），解析器会在 `stats` 内层键/值的闭合 `}` 处提前 `break`，导致 `!*p` 检查失败（残留外层 `}`），从而 `observed_valid=false`。结论：
- **不影响** `hook.ready`、`selectable`、`POST /api/v1/looks/select`、`POST /api/v1/looks/stock`、selection 写入；
- **影响** GET 状态展示：`selection_matches` / `forwarded` / `observed_*` 显示为 false/null，`stage` 显示 `"staged-awaiting-stock-call"`。
- 可选修复：重编 8781 时让 `lk_observe` 跳过嵌套对象/对象值；或前端/人工验证以 `/var/run/nx300m-lut-status.json` 原始内容与成片为准。

---

## 2. 最小接入方案（优先“不重编 8781”）

### 2.1 方案 A：Hook 可见性适配器 + S2 热刷新 watcher（推荐，不改仓库/不重编）

核心思路：**不在未注入时假装 hook；只在 NX300 LUT 真正处于已注入状态时，把 8781 的“视野”调整为它认可的 preload 协议**。

适配器 `lut-hook-adapter.sh` 做三件事：
1. **只读身份校验**：
   - 找到 `di-camera-app-nx300` 的 pid，读 `/proc/<pid>/stat` starttime；
   - 解析 `/var/run/nx300m-lut-ram-hook` 的 5 字段，要求 `owner==camera_pid`、`starttime==当前相机 starttime`、`root` 合法；否则拒绝 enable（防止开机后 `/var/run` 残留的 stale marker 骗过 8781）。
2. **enable**：
   - 解析 8781 期望 root：优先 `LUT_ROOT` 环境/参数；否则从 `/proc/<8781pid>/environ` 按 `nx_lut_data_root()` 的 C 逻辑模拟（有 `NX300M_MOD_SOURCE_ROOT`+`NX300M_MOD_SOURCE_ID` 且 realpath/dev:ino 匹配 → source root；两者都无 → `NX300M_MOD_ROOT` 或 `/mod`；其它 → 无解报错）；再与 ram-hook/loader root 比较，必须相等。
   - 确保 `/var/run/nx300m-lut-hook` 内容为 `<camera_pid> <root>`、`/var/run/nx300m-lut-strength` 为 `<camera_pid> <root> 1`（正常情况下 loader 已写好，只有不一致时才备份原文件并原子重写）。
   - **`mv /var/run/nx300m-lut-ram-hook /var/run/nx300m-lut-ram-hook.adapter-hold`**（同分区原子 rename，对 8781 表现为 `lstat → ENOENT`）。
   - 记录 `/var/run/nx300m-lut-hook-adapter.state`。
3. **watch（可选，但建议）**：
   - 轮询 `/var/run/nx300m-lut-selection`，变化时：
     - 活跃 look：调 `/mnt/mmc/nx-t/sf-loader.arm hot-apply --pid <pid> --blob /mnt/mmc/nx-t/sf-ram.bin --table <table.d4lut> --look <id> --strength <n>` 更新取景 S2；
     - selection 被 8781 `/stock` 删除：按 `S2_STOCK_MODE=stock|restore|none` 调 `sf-loader stock|restore --pid <pid> --blob ...`（默认 `stock`；上机前可用 `S2_STOCK_MODE=none` 保守关闭）；
     - `sf-loader` 返回 3（control lock busy）不推进 last_sig，下轮重试；返回 76（hot pending）视为已下发；输出日志到 `/tmp/nx300m-lut-hook-adapter.log`。
   - 守护期间若 camera pid 变化 / hook marker 消失（loader restore 或相机重启）：自动释放 hold（丢弃 stale marker），不再让 8781 误判 ready。
   - 若 loader 在 hold 期间重新发布 ram-hook（例如面板重新 apply）：watcher 再次把它移入 hold，保持 8781 ready。

8781 端行为（现有旧二进制即可）：
- `GET /api/v1/camera/info` → `capabilities.looks=true`、`lut_selection=true`（`lk_ready()` 变真）。
- `GET /api/v1/looks` → `hook.ready=true`、`root_matches=true`、`looks[].selectable=true`（表有效者）、`strength_supported=true`。
- `POST /api/v1/looks/select` `{"id":"<look>","strength":100}` → 校验 `lk_hook` 两次通过 → 写 `/var/run/nx300m-lut-generation` 与 `/var/run/nx300m-lut-selection`（原子 rename）→ 202 返回。
- `POST /api/v1/looks/stock` `{}` → 删除 `/var/run/nx300m-lut-selection` → blob 下次 Update 视作 stock。
- Photo 链：NX300 photo blob 下次 `CIpcParameterNode::Update` 读到新 selection 自动生效（`lut_ram_blob.c:206-249`）；与面板/loader 的 `--root` 一致性通过 selection 路径校验保证。
- S2 链：由 watcher 调用 `sf-loader hot-apply` 生效（无停窗）。

#### 2.1.1 前置只读确认（必须先做，任一不满足则转方案 B/C）

1. `GET :8781/api/v1/looks` 的 `root` 字段与 NX300 loader root 一致（预期 `/mnt/mmc/nx300m-mod`）。
2. `/proc/<8781pid>/environ` 与上述 `nx_lut_data_root()` 推导一致。
3. SD 上 `mnt/mmc/nx300m-mod/bin/lut_engine.arm`（shim）、`lut-load.sh`、`mfw-panel.sh` **不依赖 `/var/run/nx300m-lut-ram-hook`** 做“是否已注入”的判断（只读 `strings`/读脚本）。若依赖，转方案 B 或 C。
4. SD 上 `/mnt/mmc/nx-t/sf-loader.arm` 支持 `hot-apply`（strings 中有 `hot-apply` 或旧脚本 `lut-load.sh`/`mfw-panel.sh` 中已有该调用示例）；且 `sf-ram.bin` 与其版本匹配（shim 原本就在用）。
5. `GET`/`POST` 的 8781 进程是带 `-fn-evdev` 的旧二进制（已确认），无需新增参数。

#### 2.1.2 实施步骤（等相机空闲/充电后，按阶段；详见草稿 README）

- **Step 0（只读）**：上机跑 `sh probe_readonly.sh`（草稿）采集 marker、environ、root、SD 脚本/二进制字符串；把 `lut-load.sh`/`mfw-panel.sh`/shim 原文备份到 `out/`（只读拉取，不改相机）。
- **Step 1（不影响相机的本地评审）**：把 `lut-hook-adapter.sh`、`looks-client-example.js` 放到 `/mnt/mmc/nx300m-mod/` 下（新文件名，不覆盖既有文件）或 `/tmp`（tmpfs，重启即清）。先用 `sh lut-hook-adapter.sh status` 只读看判断；用 `DRY_RUN=1 sh lut-hook-adapter.sh watch` 看 selection 解析。
- **Step 2（需要一次面板选 LUT 让 hook 活跃）**：在相机面板选一个 look（或按现有已验证的手动 apply 流程）。随后立刻只读 `cat /var/run/nx300m-lut-{hook,strength,ram-hook}`、`GET :8781/api/v1/looks`——预期此时看到 `root_matches:true, ready:false`（验证 §0 第 2 点）。
- **Step 3（enable）**：`sh lut-hook-adapter.sh enable`（隐藏 ram-hook、确保 hook/strength）；立即只读 `GET :8781/api/v1/looks`：预期 `hook.ready:true, root_matches:true`、`looks[].selectable:true`；`GET /api/v1/camera/info` 的 `looks/lut_selection` 变 true。
- **Step 4（photo 远程选 LUT）**：`curl -s -X POST -H 'Content-Type: application/json' -d '{"id":"<id>","strength":100}' http://<cam>:8781/api/v1/looks/select`（或网页按钮）；核对 `/var/run/nx300m-lut-selection` 内容 `gen /mnt/mmc/nx300m-mod/looks/<id>/table.d4lut 100`；拍一张确认成片变化；核对 `cat /var/run/nx300m-lut-status.json`（应有 `active:1`、`selection_path`、`stage:"forwarded-to-stock-api"`；注意 8781 GET 的 `status` 因嵌套 stats 仍显示 staged，这是已知限制）。可选 `POST /api/v1/looks/stock` 恢复原厂并确认成片复原。
- **Step 5（S2 取景，可选）**：`DRY_RUN=1` 验证后启动 `sh lut-hook-adapter.sh start-watch`；再远程切换 look，观察取景变化与 `/tmp/nx300m-lut-hook-adapter.log`（`hot-apply rc=0` 或 `76`）；若 `sf-loader` 报用法/拒绝，立即 `stop-watch` 并保持 `S2_STOCK_MODE=none`，不强行改参数。
- **Step 6（收尾）**：测试结束 `sh lut-hook-adapter.sh disable` 恢复 ram-hook（或相机重启自动全清）；把报告写入 out。

### 2.2 方案 B：重编 8781（当方案 A 被 root 不匹配/shim 依赖阻塞，或要完整状态显示时）

- 草稿补丁 `remote-lut-hook-draft/8781-nx300-ram-hook.patch`：在 `mod/metol/lut_engine_shared.h` 增加 `nx_lut_ram_hook_ready_nx300()`：
  - 解析 5 字段 marker，校验 pid==camera_pid、starttime==`/proc/<host>/stat`、root==configured；
  - 读 `/proc/<host>/mem`：`magic=NX_LUT_RAM_MAGIC`、`abi=1`、`reserved[3]==3954925226`、布局字段合理（同上游 1408-1422）；
  - `config.abi/size/enabled/root` 校验 + NX300 偏移关系：`original_reset-original_update==0x4c`、`lut_vptr-original_update==0x6e280`、`factory_red-original_update==0x1a440`；
  - `/proc/<host>/maps` 校验匿名 r-x/rw-p 覆盖 marker 指定的 `base..base+code_size`、`base+data_offset..base+size`（不套用 NX300M 库偏移区间）。
  - `nx_lut_hook_binding_ready()` 先跑上游校验，失败再尝试 NX300 校验（兼容 NX300M 与 NX300）。
- 可选：修 `looks.h` `lk_observe()` 跳过嵌套 `stats` 对象，使 `status.forwarded=true`、`selection_matches=true`。
- 风险/成本：要重新编译整个 `nx-remote-controller.arm`（mongoose + remote.c + compat + 相机库；`docs/legacy/NX300_PORT_ANALYSIS.md:348-356`；本仓库 `nx300-mod/tools/box/nxbuild.sh` 是 NX300 ABI 构建配方；上游 `nx300m-mod/tools/build_lut_mod.py`/`build_gallery_share.py:88-107` 给出源码清单/编译flag）。新二进制还带来 `liveview.mjpg`、新版 looks 管理接口等行为差异，需重新验证 `:8781` 现有功能；因此仅在方案 A 不可行/要做 P5 时上。**不推荐对旧二进制做常量级 patch**（需同时改 build tag、偏移关系、maps 区间等，极易错且无源码级校验）。

### 2.3 方案 C：改 NX300 loader/shim（备选，仅当确认 shim 依赖 ram-hook）

- 若 shim 用 `/var/run/nx300m-lut-ram-hook` 判断“已注入，否则重跑 ptrace apply”，隐藏它会触发重复注入（有看门狗复位风险，`05-photo-lut-working.md:193-200`）。
- 可考虑：在 build 机对 `nx300-mod/lut-port/build/lut_live_loader.c` 打小补丁，让 `publish_markers()` 不写 ram-hook（只写 hook+strength），并把 `inspect()` 的 `ready` 判据改为基于 live-state 校验；同时确认 shim 只用 hook/strength 或 `status` 的其它字段。**改动涉及重编三件套（loader+blob+shim 配套）并重新验证已有拍照/取景 LUT，风险高于方案 A/B**；只在方案 A 被 shim 阻塞且暂不重编 8781 时考虑。

---

## 3. 验证与回滚

### 3.1 分阶段通过标准

| 阶段 | 操作 | 通过标准 | 失败即停条件 |
|---|---|---|---|
| P0 只读 | `probe_readonly.sh` + `GET /api/v1/looks` + `GET /api/v1/camera/info` | 拿到 `root`、`/proc/<8781pid>/environ`、marker 现状、shim/sf-loader 字符串；确认 §2.1.1 五项 | 任一前置不满足 → 不改 marker，转方案 B/C |
| P1 基线 | 面板选 LUT（现有已验证路径）后只读查 marker + GET | `/var/run/nx300m-lut-hook`=`265 /mnt/mmc/nx300m-mod`（pid 以实际为准），ram-hook 存在；GET `root_matches:true, ready:false` | 若 GET `root_matches:false` → root 不一致，停止并转方案 B |
| P2 适配 enable | `lut-hook-adapter.sh enable` 后只读 GET | `hook.ready:true, root_matches:true`，`selectable:true`，`camera/info` caps `looks/lut_selection=true`；相机 uptime 连续、取景/面板正常 | 8781 报 503/500、相机卡顿或重启 → `disable` |
| P3 远程 photo 选择 | POST select → 查 selection/status → 拍白/灰测试卡或普通场景看 LUT 变化 | selection 内容正确；`status.json` `active:1/forwarded_mask:7/stage:forwarded-to-stock-api`；成片外观变化与面板选择一致；POST stock 后恢复原厂 | 成片无变化/selection 被拒（blob 校验失败）→ 查路径与 root；立即 POST stock |
| P4 S2 取景 | `DRY_RUN=1` → `start-watch` → 远程切换 look | `/tmp/nx300m-lut-hook-adapter.log` 出现 `hot-apply rc=0` 或 `rc=76`；取景外观随切换变化；无 10s 无响应 | rc=64/3 连续或取景异常 → `stop-watch`，`S2_STOCK_MODE=none` |
| P5 回滚 | `disable`；或重启相机 | `ram-hook` 回到原位/无 stale marker；GET 恢复 `hook-unavailable`（若未注入）或按面板原有状态；`/var/run/nx300m-lut-hook-adapter.*` 清理 | — |

### 3.2 回滚

```sh
# 适配器回滚
sh /mnt/mmc/nx300m-mod/lut-hook-adapter.sh disable
rm -f /tmp/nx300m-lut-hook-adapter.log /tmp/nx300m-lut-hook-adapter.pid
# 若此前备份了原有 marker 原文件（.adapter-orig），disable 已尝试还原；必要时手动：
# mv /var/run/nx300m-lut-ram-hook.adapter-hold /var/run/nx300m-lut-ram-hook
# 彻底回滚：重启相机（内存/tmpfs 改动全清；/var/run 上若残留 marker 由 loader/适配器清理）
# 恢复用户 LUT 选择：如测试前备份过 /var/run/nx300m-lut-selection，写回即可（或面板重选）
```

- 若只跑了 `enable` 没跑 watch：disable 会把 hold 的 ram-hook 放回（前提 hook marker 仍在且 ram-hook 仍缺失）；若 loader 已重新发布 ram-hook，则丢弃陈旧 hold。
- 远端未授权情况下不改 `/mnt/mmc/remote/start.sh` / `autoexec.sh`；草稿脚本放新文件名，不覆盖既有文件。

---

## 4. 风险清单与护栏

| 风险 | 说明 | 护栏 |
|---|---|---|
| shim 依赖 ram-hook marker | 隐藏 marker 可能导致 `lut_engine.arm` 面板操作时误判“未注入”而重跑 ptrace apply，触发 0.3–0.6 s 冻结/看门狗复位 | **Step 0 必须先只读检查 shim 与 `lut-load.sh`/`mfw-panel.sh` 是否引用 `nx300m-lut-ram-hook`**；若引用则不启用方案 A 的 rename，转方案 B/C |
| stale marker（重启/pid 复用） | NX300 相机两次开机都可能 pid=265；若 `/var/run` 残留 hook ram-hook 会骗过 8781，远程 select 写的 selection 无人消费 | 适配器 enable/status 校验 ram-hook 的 `starttime == /proc/<pid>/stat` 且 pid 是当前相机；watcher 检测 hook marker 消失即释放 hold；不伪造 marker |
| root 不一致 | 8781 `root` 与 loader `--root` 不同 → root_matches false 或 selection 路径被 blob `valid_path()` 拒绝 | 只读核对 GET `root` 与 `/proc/<8781pid>/environ`、marker root；不一致不启用方案 A，转方案 B/重启 8781 带正确 env |
| S2 刷新竞争/误用参数 | `sf-loader hot-apply` 与面板/shim 并发：loader 内部 control lock 会返回 3（busy）；参数错误返回 64，不会写目标 | watcher 不绕过 lock、不强行重试 64、rc=3 下轮重试；先 `DRY_RUN=1`；失败即停并 `S2_STOCK_MODE=none` |
| 8781 状态显示不准 | `lk_observe` 遇到 NX300 status JSON 的嵌套 `stats` 解析失败 → `stage` 显示 staged、`forwarded:false` | 文档明确这是显示限制；验证以 `cat /var/run/nx300m-lut-status.json`+成片为准；可选重编修解析 |
| 选 look 后取景/成片不立即变 | photo blob 只在下次 `CIpcParameterNode::Update` 读 selection；旧 8781 不会触发相机 Update | 提醒用户拍一张/进出回放或切换风格触发；或在面板做一次无害操作；不要写相机内存 |
| `/var/run` 重启保留说法不一 | 文档 §9.5 称 `/var/run` 重启不清，但 loader 源码要求 `/var/run` 为 tmpfs/ramfs；若真残留则 stale marker 风险 | 适配器启动/每次 status 都做 starttime/pid 校验，只信当前进程证据 |
| 断电/低电 | 任何相机内存/面板注入实验在低电时风险高 | 上机前充电/稳供；本轮保持离线 |

---

## 5. 需要上机只读确认的项（第一步清单）

命令均只读；可执行草稿 `probe_readonly.sh`（在相机 telnet 上 `sh probe_readonly.sh`，输出贴回或重定向到 PC 端保存，**不在相机落盘**）。

1. `GET http://<cam>:8781/api/v1/looks`：记录 `root`、`hook`、`status.stage`、`looks[]`（确认 `root` 是否 `/mnt/mmc/nx300m-mod`）。
2. `GET http://<cam>:8781/api/v1/camera/info`：记录 `capabilities.looks`、`lut_selection`、`service_revision`。
3. 找 8781 pid：`for p in /proc/[0-9]*; do tr '\0' ' ' < $p/cmdline 2>/dev/null | grep -q 'nx-remote-controller' && echo $p; done`；读 `/proc/<pid>/environ`（`tr '\0' '\n'`）记录 `NX300M_MOD_ROOT`/`NX300M_MOD_SOURCE_ROOT`/`NX300M_MOD_SOURCE_ID`/`NX_REMOTE_*`。
4. `ls -la /var/run/nx300m-lut-*` 及 `cat`：`nx300m-lut-hook`、`nx300m-lut-strength`、`nx300m-lut-ram-hook`、`nx300m-lut-status.json`、`nx300m-lut-selection`、`nx300m-lut-generation`、`nx300m-lut-live-*.state`（当前应多为不存在；面板选 LUT 后复读一次可选）。
5. 相机进程：`cat /proc/<cam>/exe` 指向、`readlink /proc/<cam>/ns/mnt` 与 `/proc/<8781pid>/ns/mnt` 是否同一字符串；`/proc/<cam>/stat` 的 starttime。
6. SD 资产 md5 与内容只读核对：
   - `md5sum /mnt/mmc/nx300m-mod/bin/lut_engine.arm /mnt/mmc/nx300m-mod/lut-load.sh /mnt/mmc/nx300m-mod/mfw-panel.sh /mnt/mmc/nx-t/lut.arm /mnt/mmc/nx-t/blob.bin /mnt/mmc/nx-t/sf-loader.arm /mnt/mmc/nx-t/sf-ram.bin /mnt/mmc/nx300-lut/lut_live_loader.arm /mnt/mmc/nx300-lut/lut_ram_blob.bin`
   - `cat /mnt/mmc/nx300m-mod/lut-load.sh`、`cat /mnt/mmc/nx300m-mod/mfw-panel.sh`（确认 `--root` 实参与 marker 逻辑；只读拉回 `out/` 留底）
   - shim 字符串：`tr -c '[:print:]' '\n' < /mnt/mmc/nx300m-mod/bin/lut_engine.arm | grep -E 'nx300m-lut|ram-hook|hook|status|hot-apply|sf-loader|lut\.arm|restore-selection|--root|--table|--look|--strength|apply|stock|boot' | sort -u`
   - `sf-loader` 字符串：`tr -c '[:print:]' '\n' < /mnt/mmc/nx-t/sf-loader.arm | grep -E 'hot-apply|usage:|--table|--look|--strength' | sort -u`
   - `ls -l /mnt/mmc/nx300m-mod/looks/` 与 `cat /mnt/mmc/nx300m-mod/looks.txt`（确认 5 个 look id 与表大小 4380）。
7. 如确认 `lut-load.sh`/shim 调用了 loader `--root`，记录其值；与第 1/3 项比对。

---

## 6. 草稿产物清单（`D:\nx300work\out\remote-lut-hook-draft\`）

| 文件 | 作用 |
|---|---|
| `README.md` | 部署/使用/验证/回滚/构建说明 |
| `probe_readonly.sh` | 上机只读采集脚本（不写相机文件；先看再动） |
| `lut-hook-adapter.sh` | 方案 A 适配器：`status / enable / disable / watch / start-watch / stop-watch` |
| `looks-client-example.js` | 前端调用示例（GET /api/v1/looks、POST select、POST stock；兼容旧响应字段） |
| `8781-nx300-ram-hook.patch` | 方案 B 8781 源码补丁草稿（未本地编译；注明构建机命令位置） |

---

## 7. 关键文件/行号索引

- 8781：`D:\nx300work\nx300m-mod\mod\metol\remote\looks.h:8-17,22-33,40-79,80-134,341-343,403-460`
- 8781：`D:\nx300work\nx300m-mod\mod\metol\lut_engine_shared.h:29-35,159-167,1382-1464,1466-1470,1955-1997`；`mod/metol/remote/exposure.h:34-98`；`mod/metol/mod_paths.h:8-31`
- 8781 路由：`D:\nx300work\nx300m-mod\mod\metol\remote\remote.c:1409-1422,1451-1457`
- 旧快照（f5fda7a）证据：`git -C D:\nx300work\nx300m-mod show f5fda7a:mod/metol/remote/looks.h`、`...:runtime/lut_ram_blob_build.h`
- NX300 loader/markers：`D:\nx300work\nx300-mod\lut-port\build\lut_live_loader.c:152-171,411-412,506-510`；`lut_live_stock.h:2-9`；`build/lut_ram_blob_build.h:2`
- NX300 blob：`D:\nx300work\nx300-mod\lut-port\blob\lut_ram_blob.c:194-249,295-350`
- NX300 文档：`D:\nx300work\nx300-mod\lut-port\docs\05-photo-lut-working.md:38-95,130-166`；`D:\nx300work\nx300-mod\docs\legacy\NX300_PORT_ANALYSIS.md:305-335,379-386`
- S2 loader：`D:\nx300work\nx300-mod\lut-port\smartfilter-s2\runtime\smartfilter_loader.c:522-639,641-691,1216`
- 启动链：`D:\nx300work\out\autoexec-deployed-20261219.sh:17-37`；`D:\nx300work\nx300m-mod\mod\deployment\mfw\ram-stage.sh:31-46`
