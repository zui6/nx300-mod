# NX300 M 档远程调参草稿：`nx-expctl`（prefman + st key 路线 D，独立进程版）

- 日期：2026-12-19
- 状态：**纯离线草稿**。未编译、未上传、未在相机运行、未改动仓库与相机任何文件。
- 对应移植项：曝光 / ISO 远程调参（含 M 档 prefman 路线）。
- 依据与平行产物：
  - `D:\nx300work\out\m-mode-prefman-design.md`（最新主设计：prefman 路线、实测偏移、护栏、reload=auto/bounce/none、`m-mode-draft/prefman_ctl.c` + `api_server_prefman.c.patch` + `prefman_tune.py` 的 daemon 集成版；**推荐作为完整方案评审**）
  - `D:\nx300work\out\m-mode-remote-plan.md`（A/B/C 旧路线评估与护栏）
  - `D:\nx300work\out\multi-nx-camera-control-analysis.md`（MultiNX 路线 D 逆向与 NX300 偏移）
  - 本草稿 `out\nx300-porting-draft\`：**不重编 daemon 的独立小工具**（单文件 C，自带 CLI 与只读默认网页 `:8085`），用于“先离线备好、不碰 `:80`/`:81`/`:82`/`:8781` 现有服务”的最小可用路径；与设计文档共享同一组 prefman 不变量与偏移表。
- 许可：与仓库一致 AGPL-3.0（草稿放仓库外 `out/`，入库前再走评审）。

## 0. 为什么选它做“最高性价比”草稿

| 维度 | 说明 |
|---|---|
| 用户价值 | 补上“网页/远程只能看参数、不能改 M 档 ISO/快门/光圈”的最大空缺；现有 `:8781` 的 exposure/iso/shutter 能力全为 false，`:8082` 只有只读 `/api/v1/params` |
| 机制风险 | **不需要 LD_PRELOAD，也不需要 ptrace 写相机内存**：只调用原厂 `/usr/bin/prefman`（共享内存偏好库，带锁）和可选的 `/usr/bin/st key mode`；独立小进程，不碰 `:80`/`:8081`/`:8082`/`autoexec.sh`/系统分区 |
| 可回滚 | 永不调用 `prefman save`（不写 MTD/Flash）；每次写入前把原值记到 `/tmp/nx-expctl-last`，支持一键 `rollback`。注意：设计文档 §11.1 指出正常关机流程若调用 `prefman.sh --stop` 可能把内存偏好 flush 到 MTD，**测试后必须先 `rollback` 或把字段设回原值再关机/重启**，不要依赖“重启自动恢复” |
| 离线可备 | 单文件 C（约 1,590 行），用仓库既有 `nxbuild.sh`（远程构建机 `arm-linux-gnueabi-gcc` + `libc-2.13.so`）即可产出；无需新库、无需仓库改动、无需重编 daemon |
| 已验证事实 | `m-mode-prefman-design.md` 已记录 2026-12-19 实测：`prefman get 1 0x08=58`（F3.5）、`0x10=91`（1/50）、`0x18=18`、`0x64=6`（ISO 3200）、`0x6c=16`（1/3 档 ISO 索引）；与 `/api/v1/params`（`av16=58,tv16=91,iso=3200`）及 `/api/v1/fields` 一致 |
| 残余未知 | `prefman set` 后相机是否自动应用（还是必须 mode bounce）、bounce 副作用、只写 `0x64` 时 `0x6c` 是否同步、`0x18` 与 OSD EV 的对应关系、正常关机是否 flush 偏好；均需按 `verify-plan.md` / 设计 §10 上机确认 |

> 对比：`LD_PRELOAD` 路线已被证明在 NX300 不成立（`di-camera-app` ppid=1、环境开机固定、autoexec `unset LD_PRELOAD`），同批上游 `exposure_controls.so` 只能改写为 ptrace agent（大工程、高风险）。prefman 是原厂共享内存偏好库，绕开写进程私有内存的 DB 同步硬伤；独立工具与 daemon 模块两条路都能走，本草稿保持“零 daemon 改动”以降低上机风险。

## 1. 2026-12-19 核对得到的现状（与草稿前置条件相关）

- 相机只读核对（18:2x，uptime 约 700 s，18:17 左右重启）：转盘 **M 档**；`:8082/api/v1/params` 当时为 `iso=3200, shutter=1/60, tv16=96, aperture10=35 (F3.5), av16=58`。
- 设计文档 18:31 记录的实机只读事实（**更新**）：`prefman get 1 0x08=58`、`0x10=91`、`0x18=18`、`0x64=6`、`0x6c=16`；`/api/v1/params` 为 `iso=3200, shutter=1/50, aperture10=35, tv16=91, av16=58`；用户设置可能已变化——**每次上机前以当场 Phase 0 快照为准**，不要把 91/96 写死。
- 正在运行：`:80` 生产 daemon、`:8781` 旧控制器（`service_revision=20261031-fn-evdev`，capabilities 中 liveview/looks/exposure/shutter_limit/color_style/dial_lock 均为 false）、`:8081` `hwjpeg_proxy.arm`（50fps 版，md5 `60f574d4...`）、`:8082` `nx-daemon-ui`、`inetd`（telnet 23）。`:8085` 未占用（`:8084` 预留给设计文档的 daemon 实验实例）。
- 开机自启仍来自未改动的 `/mnt/mmc/autoexec.sh`：`:80`、`:8781`、mfw 服务与 4 s 后的旧 `mjpeg_proxy`；`:8082` 与 `hwjpeg_proxy` 是重启后手动拉起的（见待办清单“重启持久化”）。
- `:8781` 的 `web_root` JS（`controller.js`/`osd.js`/`viewfinder.js`）md5 与本地仓库 `webroot/js/` 完全一致；网页取景实际走 `:8081` + `:8082` overlay，参数轮询走 `:80`（非 8781）。
- 部署在 SD 的 NX300 定制件（`mfw-panel.sh` md5 `036b9274...`、`lut-load.sh` md5 `77da0feb...`、`bin/lut_engine.arm` md5 `ffb94229...` 4,852 B）**只存在于相机 SD，不在仓库/`out/`**（见清单“资产风险”）。
- `/mnt/mmc/nx300-lut/DISABLED` 存在；当前开机后 `/var/run` 无 `nx300m-lut-selection`（即当前无 LUT 注入）；面板操作后可恢复。
- 相机后续电量偏低（`battery_level 1`，可能随时关机）；上机前请先充电/稳定供电，不要在低电期间做写入与 bounce 实验。

## 2. 交付物

```
D:\nx300work\out\nx300-porting-draft\
  README.md                 本文件：设计、安全边界、构建、部署计划、回滚
  src\nx-expctl.c           单文件 C：CLI + 只读默认的迷你 HTTP/网页（:8085）
  scripts\build_remote.sh   在远程构建机用 /home/zui/nx300build/nxbuild.sh 编译
  verify-plan.md            Phase 0/1/2 上机验证步骤、期望值、判定与回滚
```

## 3. 工具行为与安全护栏

### 3.1 功能

| 命令 | 作用 | 是否写 |
|---|---|---|
| `nx-expctl.arm status` | 读 sysfs 模式、相机进程身份、`prefman get 1 0x08/0x10/0x18/0x64/0x6c l`、上次写入记录，输出 JSON | 否 |
| `nx-expctl.arm get <field>` | 打印原始值（aperture/shutter/iso/iso_third/ev） | 否 |
| `nx-expctl.arm set <field> <raw>` | 默认 **dry-run**（只打印计划与合法性），不调用 prefman set | 否 |
| `nx-expctl.arm set <field> <raw> --apply [--bounce]` | 单字段 `prefman set` + 立即 `prefman get` 回读；`--bounce` 追加 `st key mode smart; sleep 1; st key mode m` | 是 |
| `nx-expctl.arm rollback [--bounce]` | 把 `/tmp/nx-expctl-last` 记录的原值写回并回读 | 是 |
| `nx-expctl.arm serve [--port 8085] [--bind 127.0.0.1] [--allow-write] [--allow-bounce] [--log PATH]` | 迷你 HTTP + 内嵌网页（`GET /exp`）；默认只读、默认仅本机 | 取决于 flags |

HTTP 端点（相对路径，自带 CORS `*`）：

- `GET /exp` 或 `/`：内嵌操作页（下拉选 ISO/快门/光圈；灰显只读；显示 `:8082/api/v1/params` 交叉校验与 prefman 原始值；回滚按钮）。
- `GET /api/v1/exp/status`：服务状态、`writable`/`bounce_allowed`、sysfs 模式、相机 pid/exe、五个 prefman 原始值与标签（`iso_third`/`ev` 只读诊断）、`last_write`。
- `GET /api/v1/exp/health`：存活检查。
- `POST /api/v1/exp/set?field=iso|shutter|aperture&value=<raw>&confirm=1&bounce=0|1`：需 `--allow-write`；`bounce=1` 还需 `--allow-bounce`。
- `POST /api/v1/exp/rollback?confirm=1&bounce=0|1`：需 `--allow-write`。

### 3.2 白名单与取值（来自 `MultiNX/NX300.pde` 与 `m-mode-prefman-design.md`）

| 字段 | prefman 偏移/类型 | 写入编码 | 允许值 | 说明 |
|---|---|---|---|---|
| aperture | `1 0x08 l` | Av×16 | `41,48,53,58,64,69,75,80,85,91,96,101,107,112,117,123,128,133,139,144`（F2.4…F22） | 仅表内值 |
| shutter | `1 0x10 l` | Tv×16 | `-75…202` 表内值（25"…1/6000） | **故意排除 -80（Bulb/30" 共用，语义歧义）** |
| iso | `1 0x64 l` | 整档索引 | `1…9`（100…25600） | **排除 0（AUTO）**；1/3 档 ISO（`0x6c`）只读诊断、未实现写入 |
| iso_third | `1 0x6c l` | 1/3 档索引 0…25 | 只读 | 写后用 `status` 看 `0x6c` 是否与 `0x64` 同步（如 3200=16） |
| ev | `1 0x18 l` | OSD 映射**未确认**（实测 raw=18） | 只读 | 写入直接 403 `field_read_only`；EV 继续走按键注入（`st key click ev`/`jog`） |

> 与设计文档的差异说明：独立版不读取 `di-camera-app` 内存做 `prefman`/`params` 一致性预检，也不自动检查 `iso_max`（设计 §4.1）。因此首轮请只用不高于当前 `iso_max` 的档位（实测 `iso_max=3200`：先 `3200→1600→3200`，即索引 `6→5→6`），并在写前用 `status` + `:8082/api/v1/params` 人工确认一致。若需要完整护栏（一致性强校验、`iso_max` 拒绝、reload=auto 两段预读、输入冷却、写失败自动回滚），请改用/评审 `m-mode-prefman-design.md` 与 `out\m-mode-draft\` 的 daemon 模块版。

### 3.3 每次写入的强制检查顺序（任一失败即返回，不重试）

1. `serve` 必须带 `--allow-write`；请求必须 `POST` 且 `confirm=1`。
2. 字段名白名单（`aperture`/`shutter`/`iso`）、取值必须在 NX300 表内；EV/`iso_third`/未知字段拒绝。
3. 运行用户必须 `geteuid()==0`；`/usr/bin/prefman` 可执行。
4. 直接读 `/sys/devices/platform/d4keys-polled/mode` 必须为 `9`（M 档；不走 daemon 缓存）。
5. `/proc` 中必须**恰好一个** `comm` 以 `di-camera-app` 开头且 `exe` 精确等于 `/usr/bin/di-camera-app-nx300` 的进程。
6. 距上次写入至少 2.5 s（`/tmp/nx-expctl-last` 的 `ts`，按 3 s 整数秒判定）；`flock /tmp/nx-expctl.lock` 互斥，防 CLI 与 HTTP 并发；bounce 期间锁一直持有（期间 sysfs 仍显示 9，不能只靠 sysfs 判忙）。
7. 读 before（`prefman get`，兼容 `value = N (0x...)` 与仅十六进制兜底）；同值直接返回 `changed:false`，不写。
8. `prefman set 1 <off> l <value>` → 立即 `prefman get` 回读必须等于请求值。
9. 成功写入后先把 `field/offset/before/after/ts` 落盘 `/tmp/nx-expctl-last`，再执行可选 bounce。
10. `--allow-bounce` 才允许 `st key mode smart` → 1 s → `st key mode m`（返回 M 失败会再重试 2 次，避免停在 SMART）；bounce 后复查 sysfs==9、再读 prefman 未被覆盖。
11. **代码里没有任何 `prefman save`/`save_file`/`load_file`/`reset` 调用，也没有 ptrace/内存写入/系统分区写入。**
12. 所有外部命令用 `fork()+execv()` 传固定 argv（不经过 shell，不拼接用户输入）；3 s 超时强杀；`prefman` 输出含 fail/error 视为失败（上游 `main.c` 忽略 `SIGCHLD`，退出码不可靠，所以一律以回读为准）。

### 3.4 风险与已知限制（上机前需接受）

- **是否立即生效未知**：`prefman set` 只改共享内存偏好；相机是否自动应用未验证（设计 §6.1 分 (a)/(b)/(c) 三种可能）。草稿把 `--bounce` 做成显式第二开关，Phase 2 先验证“不 bounce”再验证“bounce”；若都不生效且参数不匹配，必须回滚。
- **bounce 副作用**：切到 SMART 再回 M 期间约 2–3 s 画面/OSD 闪烁，可能触发镜头/AE/设置重算；只允许 M 档空闲时做；设计文档建议 bounce 前/后都复查 sysfs，若用户中途物理转盘离开 M 停止操作；若 Phase 1 副作用不可接受，禁用 `--allow-bounce`，退回按键注入或设计文档的 `reload=none` 验证路径。
- **关机 flush 风险（重要）**：`prefman set` 是内存偏好；但本地 rootfs 的 `/usr/bin/prefman.sh --stop` 会执行 `prefman save; sync; prefman deinit`（设计 §11.1）。若相机正常关机/重启流程触发它，测试值可能被写回 MTD 并在重启后保留。**测试后必须先 `rollback`（或设回原值并回读），再关机/重启**；测完建议核对一次 `prefman get` 与 `/api/v1/params` 是否回到原值。
- **`0x64` 与 `0x6c` 同步未知**：只写 `0x64` 后需看 `0x6c` 是否跟随（设计 §4.2）；若不跟随，先写回 `0x64` 原值恢复，再评审成对写方案（本草稿不自动写 `0x6c`）。
- **仅整档 ISO**：`0x64` 是整档索引（100/200/…/25600），1/3 档另测；不写 0（AUTO）。
- **多字段**：每次只允许一个字段；ISO+快门+光圈组合（MultiNX 一次串三条）需各字段通过后再评估，草稿不提供批量写。
- **物理按键并发**：无法感知用户正在机身上转拨盘/拍照/录像；由操作者保证相机空闲、未在拍照/录像/回放时调用。
- **非 root / 无 DISPLAY**：CLI/serve 需 root；bounce 需环境 `DISPLAY=:0`（启动时显式设置）。
- **网页仅内嵌最小页**：未改 `:8781` 的 `web_root` JS；如后续要并入主网页 UI 或 daemon 实验实例，再单独评审前端改动。
- **无鉴权**：`confirm=1` 只防误触，不是安全认证；`--allow-write`/`--allow-bounce` 只应在可信局域网按需短期开启，测完即停掉 `:8085`。
- **电量**：当前相机电池电量低（battery_level 1）；上机前请充电/稳定供电，避免写到一半掉电。

## 4. 构建（只允许远程构建机）

> 硬约束：不在本地 Windows 编译，不上机编译。构建机用户按环境为 `zui@192.168.1.119`（`tools/README.md` 里记录为 `zui6@`，以现场为准），工作区 `/home/zui/nx300build`，配方 `/home/zui/nx300build/nxbuild.sh`。

在仓库工具目录执行（`tools/` 在 `D:\nx300work\nx300-mod\tools`）：

```powershell
cd D:\nx300work\nx300-mod\tools
python push.py D:\nx300work\out\nx300-porting-draft\src\nx-expctl.c /home/zui/nx300build/nx-expctl-draft/nx-expctl.c
python push.py D:\nx300work\out\nx300-porting-draft\scripts\build_remote.sh /home/zui/nx300build/nx-expctl-draft/build_remote.sh
python ssh.py "bash /home/zui/nx300build/nx-expctl-draft/build_remote.sh"
python pull.py /home/zui/nx300build/nx-expctl-draft/nx-expctl.arm D:\nx300work\out\nx300-porting-draft\dist\nx-expctl.arm
```

`build_remote.sh` 实际调用：

```sh
bash /home/zui/nx300build/nxbuild.sh \
  /home/zui/nx300build/nx-expctl-draft/nx-expctl.arm \
  /home/zui/nx300build/nx-expctl-draft/nx-expctl.c
```

- 只用默认库（相机 `sysroot/lib/libc-2.13.so` + `-lgcc`），不需要额外 `--lib`；脚本打印 `file`、大小、sha256、`NEEDED`（期望仅 `libc.so.6` / 对应 `arm-linux-gnueabi` 的 `ld-linux`，不出现构建机新版 glibc 符号）。
- 若链接报未定义符号（例如 `fsync`/`poll` 不在 2.13？二者都在 glibc 2.13），按 `nxbuild.sh` 说明检查 `SYSROOT/lib/libc-2.13.so` 与 `crt0_arm.S`；**不要**改用本机 gcc 或 zig。
- 编译产物留在 `out/nx300-porting-draft/dist/`（不入库，`out/` 在仓库外）。

## 5. 部署计划（**本轮未执行；需用户明确批准、相机充好电后按 verify-plan.md 分阶段**）

只部署到**新目录** `/mnt/mmc/nx-expctl/`（SD 卡），只写 `/tmp` 运行文件，不覆盖任何现有文件：

```sh
# 1) 相机上建新目录（telnet root）
mkdir -p /mnt/mmc/nx-expctl
# 2) 用 tools/pipe.py deploy 或匿名 FTP 把 nx-expctl.arm 传到 /mnt/mmc/nx-expctl/nx-expctl.arm
chmod +x /mnt/mmc/nx-expctl/nx-expctl.arm
sync
# 3) 先只读试跑 CLI（不写任何偏好）
/mnt/mmc/nx-expctl/nx-expctl.arm status
# 4) 只读网页服务（默认只读；:8085 当前空闲）
cd /mnt/mmc/nx-expctl
DISPLAY=:0 setsid nohup ./nx-expctl.arm serve --port 8085 --bind 0.0.0.0 --log /tmp/nx-expctl.log > /tmp/nx-expctl.out 2>&1 < /dev/null &
# 5) PC 侧核对
curl -s http://192.168.1.142:8085/api/v1/exp/status
# 浏览器打开 http://192.168.1.142:8085/exp
```

写入能力必须等到 `verify-plan.md` 的 Phase 0/1 通过后再单独重启为：

```sh
cd /mnt/mmc/nx-expctl
DISPLAY=:0 setsid nohup ./nx-expctl.arm serve --port 8085 --bind 0.0.0.0 \
  --allow-write --log /tmp/nx-expctl.log > /tmp/nx-expctl.out 2>&1 < /dev/null &
```

`--allow-bounce` 只在 Phase 1 证明 mode bounce 安全后再加。

### 停止与回滚（任一时刻可执行）

```sh
# 只停本工具（按端口/命令行精确匹配，不用 killall；不要碰 :80/:8081/:8082）
pid=$(netstat -ltnp 2>/dev/null | awk '$4 ~ /:8085$/ && $6=="LISTEN" {print $7}' | cut -d/ -f1)
[ -n "$pid" ] && tr '\0' ' ' < /proc/$pid/cmdline && echo && kill "$pid"

# 偏好恢复：优先用工具自身；确认回读与 /api/v1/params 回到原值后再关机
/mnt/mmc/nx-expctl/nx-expctl.arm rollback
# 若 rollback 不可用：按 verify-plan 用 set 把字段设回原值并回读；仍异常再考虑重启相机

# 卸载草稿（仅删新目录与 /tmp 文件）
rm -rf /mnt/mmc/nx-expctl
rm -f /tmp/nx-expctl-last /tmp/nx-expctl.lock /tmp/nx-expctl.log /tmp/nx-expctl.out
```

若通过 `pipe.py deploy` 部署，它会把旧文件备份成 `.bak-<时间戳>`；本草稿全是新文件，回滚只需删除新目录。

## 6. 与仓库/既有服务的关系

- **不修改仓库任何文件**；草稿全部在 `D:\nx300work\out\nx300-porting-draft\`。
- 不修改 `/mnt/mmc/autoexec.sh`、不写 `/usr` `/etc` `/lib` `/bin`、不改 bootloader/NAND。
- 不启动/停止 `:80`、`:8081`、`:8082`、`:8781`（若 `:8085` 被占用，换端口；`:8084` 留给设计文档的 daemon 实验实例）。
- 网页只读交叉校验直接 GET `:8082/api/v1/params`（现有只读接口）；不占用 `:8081` 取景流。
- 若后续把该能力并入生产 `:80` daemon 或重编 `:8781`，属于另一次评审/实验实例（见 `m-mode-prefman-design.md` §7/§12），不在本草稿范围。
