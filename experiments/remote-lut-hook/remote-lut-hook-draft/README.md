# remote-lut-hook-draft（NX300 / 8781 远程选 LUT 草稿）

配套方案文档：`D:\nx300work\out\remote-lut-hook-plan.md`
状态：**纯离线草稿，未上机、未在相机编译/运行**。本轮没有改仓库、没有提交 git。

| 文件 | 用途 |
|---|---|
| `probe_readonly.sh` | 上机只读采集（不写相机文件），先跑它确认前置条件 |
| `lut-hook-adapter.sh` | 不重编 8781 的 marker 可见性适配器 + 可选 S2 热刷新 watcher |
| `looks-client-example.js` | 前端调用示例（`GET /api/v1/looks`、`POST select`、`POST stock`） |
| `8781-nx300-ram-hook.patch` | 方案 B：重编 8781 时让 `nx_lut_hook_binding_ready` 接受 NX300 blob 的补丁草稿 |

## 0. 为什么需要适配器（一行版）

旧 8781 的 `lk_hook()` 读 `/var/run/nx300m-lut-hook`（缺失 → `hook-unavailable`）；一旦 LUT 注入，NX300 loader 会额外写 `/var/run/nx300m-lut-ram-hook`，旧 8781 看到它就按 NX300M blob（build tag/偏移不同）校验并失败。适配器在 LUT 活跃时把 ram-hook 原子 rename 到 hold 文件，让 8781 走“preload hook 协议”分支（`errno==ENOENT` 即认可），同时保留 NX300 的 hook/strength marker 不变。

## 1. 上机前置（只读，必须先做）

```sh
# 把脚本放到相机 /tmp（tmpfs，重启即清）或 /mnt/mmc/nx300m-mod/ 下新文件名，不覆盖既有文件
sh /tmp/probe_readonly.sh            # 只读；把输出复制回 PC 保存，不要在相机重定向到 SD
```

确认 `remote-lut-hook-plan.md` §2.1.1 五项，尤其是：
1. `GET :8781/api/v1/looks` 的 `root` 是 `/mnt/mmc/nx300m-mod`（或与 loader `--root` 相同）；可由 `LUT_ROOT=<该值>` 显式指定。
2. `/mnt/mmc/nx300m-mod/bin/lut_engine.arm`（shim）与 `lut-load.sh`/`mfw-panel.sh` **不依赖** `/var/run/nx300m-lut-ram-hook` 判断“已注入”；若依赖 → 不要 enable，转方案 B/C。
3. `/mnt/mmc/nx-t/sf-loader.arm` 支持 `hot-apply`（才启用 `S2_MODE=hot`；否则 `S2_MODE=off`）。

## 2. 使用

### 2.1 只读状态

```sh
sh /tmp/lut-hook-adapter.sh status
# 输出：camera_pid/starttime、8781 server pid、推导的 expected_root、各 marker 内容、hook_active_for_current_camera
```

### 2.2 先让 NX300 LUT hook 活跃

适配器**不会伪造** hook。先用已验证的面板路径选一次 LUT（或按现有手动 apply 流程），确认 `/var/run/nx300m-lut-ram-hook` 存在且内容为 `<cam_pid> <starttime> /mnt/mmc/nx300m-mod <region> <len>`。
此时 `GET :8781/api/v1/looks` 预期 `root_matches:true, ready:false`（验证根因判断）。

### 2.3 enable（隐藏 ram-hook）

```sh
LUT_ROOT=/mnt/mmc/nx300m-mod sh /tmp/lut-hook-adapter.sh enable
# 或省略 LUT_ROOT：脚本从 /proc/<8781pid>/environ 按 nx_lut_data_root() 逻辑推导
```

成功条件：脚本校验 `ram_owner==camera_pid`、`ram_start==/proc/<cam>/stat starttime`、`ram_root==8781 root`；把 `nx300m-lut-ram-hook` rename 为 `/var/run/nx300m-lut-ram-hook.adapter-hold`；写 `/var/run/nx300m-lut-hook-adapter.state`。不满足会拒绝并说明原因。

验证（PC 端只读）：
```sh
curl -s http://<cam>:8781/api/v1/looks        # 期望 hook.ready=true, root_matches=true, looks[].selectable=true
curl -s http://<cam>:8781/api/v1/camera/info  # 期望 capabilities.looks=true, lut_selection=true
```

### 2.4 远程选 LUT（photo 链）

```sh
curl -s -X POST -H 'Content-Type: application/json' \
     -d '{"id":"nx300-hard-mono","strength":100}' \
     http://<cam>:8781/api/v1/looks/select
cat /var/run/nx300m-lut-selection              # 期望: <gen> /mnt/mmc/nx300m-mod/looks/nx300-hard-mono/table.d4lut 100
cat /var/run/nx300m-lut-status.json            # 拍照触发 Update 后应有 active:1, selection_path, stage:"forwarded-to-stock-api"
curl -s -X POST -H 'Content-Type: application/json' -d '{}' http://<cam>:8781/api/v1/looks/stock
```

注意：
- **拍照 LUT** 在相机下一次 `CIpcParameterNode::Update` 读取新 selection（拍一张 / 进出回放 / 切换照片风格触发）。旧 8781 不会主动触发相机 Update。
- **已选 look 的 `select` 返回 202 但 8781 GET 的 `status.stage` 仍显示 `staged-awaiting-stock-call`、`forwarded:false`**：已知显示限制（NX300 blob 的 status.json 带嵌套 `stats`，旧 8781 `lk_observe()` 扁平解析失败），不影响选择与成片；以 `cat /var/run/nx300m-lut-status.json` 和成片为准。
- 强度：`strength` 100 始终允许；0–99 需要 `nx300m-lut-strength` 协议 1（NX300 loader 写入的正是 `pid root 1`，正常情况下支持）。

### 2.5 S2 取景热刷新（可选）

```sh
# 先干跑看解析（不调用 sf-loader）
DRY_RUN=1 SLEEP_SEC=1 sh /tmp/lut-hook-adapter.sh watch
# 另开终端远程 select/stock，观察 /tmp/nx300m-lut-hook-adapter.log 里的 dry-run 命令行是否正确
# 确认后后台启动：
S2_MODE=hot S2_STOCK_MODE=stock sh /tmp/lut-hook-adapter.sh start-watch
tail -f /tmp/nx300m-lut-hook-adapter.log
```

watcher 行为：
- 只在 `/var/run/nx300m-smartfilter-<cam>.state` 存在（S2 已常驻）时才调用 `sf-loader.arm hot-apply --pid <cam> --blob /mnt/mmc/nx-t/sf-ram.bin --table <table.d4lut> --look <id> --strength <n>`；
- `strength=0` 跳过（`hot_transaction` 不接受 0，回退会走停线程 full apply）；
- 没有常驻 S2 state 时跳过（避免 `hot-apply` 回退到停线程 apply 造成 0.3–0.6 s 冻结）；
- `rc=3`（control lock busy）不推进 last_sig，下轮重试；`rc=76`（pending）按已下发处理；`rc=64` 用法错误只记日志不重试；
- selection 被删（stock）时按 `S2_STOCK_MODE` 调 `stock`/`restore`/`none`；
- 检测到相机 pid/starttime 变化或 hook marker 消失（loader restore/重启）时自动丢弃 hold/state，避免 stale marker。
- 若 `S2_STOCK_MODE=stock` 在相机上报错，改 `S2_STOCK_MODE=none`（仅拍照链生效）或 `restore`。

### 2.6 回滚

```sh
sh /tmp/lut-hook-adapter.sh disable
# 行为：停 watcher；若 hook marker 仍有效且 ram-hook 缺失 → 把 hold rename 回 /var/run/nx300m-lut-ram-hook；
#       否则丢弃陈旧 hold；恢复被脚本改写前的 hook/strength marker；删除 state/orig 备份。
# 彻底回滚：重启相机（内存/tmpfs 改动全清；SD/系统分区未被脚本写入）。
# 如脚本不在 /tmp 而在 SD：rm -f 删除新增脚本文件即可（不要覆盖原 mfw-panel.sh / lut-load.sh）。
```

## 3. 已知限制与风险提示

1. **不要跳过 §1 第 2 项**：若 shim 依赖 `nx300m-lut-ram-hook`，隐藏它可能导致面板再次触发 ptrace 注入；本草稿不自动判断 shim 行为，需上机只读确认。
2. **root 必须一致**：`8781 root` ≠ loader `--root` 时 `enable` 会直接拒绝（`root mismatch`）。不要绕过；走方案 B（重编 8781）或调整 8781 启动环境。
3. **stale marker 防护**：脚本只信 `ram-hook` 的 pid+starttime，且要求与当前相机进程一致；相机重启后若 `/var/run` 残留旧 marker，`enable` 会拒绝。
4. `sf-loader hot-apply` 的调用参数来自上游 `smartfilter-s2/runtime/smartfilter_loader.c:1216` 与 `tools/cam_control.py:580-581`；NX300 SD 上的实际版本/路径需按 probe 输出核对（`SF_LOADER`/`SF_BLOB` 可覆盖）。
5. 不改 `/mnt/mmc/autoexec.sh`、`/mnt/mmc/remote/start.sh`、系统分区；低电时不上机。

## 4. 方案 B：重编 8781（草稿补丁的构建说明）

补丁 `8781-nx300-ram-hook.patch` 相对上游 `mod/metol/lut_engine_shared.h`（HEAD）：
- 新增 `nx_lut_ram_hook_ready_nx300()`：校验 marker 5 字段（pid/starttime/root/region/size）、`/proc/<pid>/mem` 中 blob header（magic/abi/build `3954925226`/布局）、config（root/enabled/NX300 偏移 delta `0x4c`/`0x6e280`/`0x1a440`）、匿名 `r-xp`/`rw-p` 映射覆盖；
- `nx_lut_hook_binding_ready()` 先跑上游校验，失败再尝试 NX300 校验。

本地未编译；构建机（Debian，`arm-linux-gnueabi-gcc`，相机 libc-2.13 sysroot）：
- NX300 仓库已有配方：`D:\nx300work\nx300-mod\tools\box\nxbuild.sh`（用法 `nxbuild.sh <out> <src...> --lib ...`）与 `tools\pipe.py build/deploy/rollback`；
- 上游源码清单/编译参数参考：`nx300m-mod/tools/build_gallery_share.py:88-107`（remote.c + mongoose + compat + nx_model/status/util/command + 相机 libs）与 `nx300m-mod/tools/build_lut_mod.py:22-37`；NX300 侧需先 `python tools\fetch_stock.py` 准备原厂库。
- 建议命令形态（示意，按构建机实际路径调整）：
  ```sh
  # 构建机 ~/nx300build
  /d/nx300work/nx300-mod/tools/box/nxbuild.sh nx-remote-controller.arm \
      mod/metol/remote/remote.c mod/metol/remote/compat.c \
      remote/daemon/nx_model.c remote/daemon/status.c remote/daemon/util.c remote/daemon/command.c \
      mod/metol/remote/mongoose.c mod/metol/crt0_arm.S \
      --lib "$SYSROOT/usr/lib/libX11.so.6" --lib "$SYSROOT/usr/lib/libXtst.so.6" \
      --lib "$SYSROOT/usr/lib/libjpeg.so.8" ...
  ```
  （以仓库 `tools/README.md` / 上游 `build_gallery_share.py` 为准；不要用示意命令直接覆盖相机上现有 8781，先备份 md5 并在相机空闲时替换、验证后再决定是否保留。）
- 风险：新版 8781 行为/路由与旧 705,216 B 二进制不同（新增/变化的接口、web_root 资源、内存占用），需完整回归现有 :8781 相册/预览/回写/按键/OSD；因此优先方案 A，方案 B 留给 P5 或方案 A 被阻塞时。
