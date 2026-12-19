# `nx-expctl` 上机验证计划（Phase 0 / 1 / 2）与回滚

> 本文是**未来执行计划**，本轮未在相机执行任何步骤（本轮仅 ls/md5sum/ps/读 `/proc` 的只读核对，未执行 `prefman get`/`set`，未编译、未上传）。
> 每步都要在用户明确批准后、相机 **M 档 + 空闲（不拍照/不录像/不回放）+ 电量充足/稳定供电** 时执行；当前相机电量低（battery_level 1），**先充电再上机**。
> 只用 telnet 单条命令 + PC 侧 curl；不占 `:8081` 取景流；不 kill/重启任何既有服务；不改 `autoexec.sh`；不 `prefman save`。
> 与完整设计 `D:\nx300work\out\m-mode-prefman-design.md`（§10 上机清单、`m-mode-draft/prefman_tune.py`、`prefman_ctl.c` daemon 实验版 `:8084`）并行；本文对应独立工具 `nx-expctl.arm`（`:8085`），两者不混用同一时刻写入。

## 0. 上机前检查表

- [ ] 相机在线、电量充足：`ping 192.168.1.142`，telnet root 可登录；如电量仍低（`curl -s http://192.168.1.142:8082/api/v1/camera/status` 的 `battery_level`），先充电，不做写入/bounce。
- [ ] 转盘在 **M**：`cat /sys/devices/platform/d4keys-polled/mode` 输出 `9`；`:8082/api/v1/camera/status` 的 `mode` 为 `"M"`。
- [ ] 记录当场基线到 PC：`curl -s http://192.168.1.142:8082/api/v1/params > baseline_params.json`（18:2x 只读快照曾为 `iso=3200, shutter=1/60, tv16=96, aperture10=35, av16=58`；设计文档 18:31 记录为 `shutter=1/50, tv16=91`；**以当场为准**）。
- [ ] 确认无录像/无拍照；提醒用户测试期间不要按机身按键改参数/拍照。
- [ ] `netstat -ltnp 2>/dev/null | grep -E ':(8084|8085) '` 无本工具监听（被占用则换端口；不要碰 `:8084` 设计文档实验实例）。
- [ ] 已用远程构建机编出 `nx-expctl.arm` 并核对 sha256；本地 `out/nx300-porting-draft/dist/nx-expctl.arm` 存在。
- [ ] 准备回滚：知道如何停 `:8085`、如何 `rollback`、记住**先回滚再关机**（防 `prefman.sh --stop` flush，见设计 §11.1）。

---

## Phase 0：只读确认 prefman 语义（零写入，先做）

### 0.1 相机侧只读

逐条执行（全部只读）：

```sh
cat /sys/devices/platform/d4keys-polled/mode
/usr/bin/prefman get 1 0x08 l
/usr/bin/prefman get 1 0x10 l
/usr/bin/prefman get 1 0x18 l
/usr/bin/prefman get 1 0x64 l
/usr/bin/prefman get 1 0x6c l
/usr/bin/prefman info 1 | head -40
```

期望（**以当场实测为准**；下值来自设计文档 2026-12-19 实机只读事实）：

| 偏移 | 含义 | 实测参考 | 交叉校验 |
|---|---|---|---|
| `0x08` | Av×16（APPPREF_FNO_INDEX） | `58`（F3.5） | `:8082/api/v1/params` 的 `av16=58`、`aperture10=35` |
| `0x10` | Tv×16（APPPREF_SHUTTER_SPEED_INDEX） | `91`（1/50） | `:8082/api/v1/params` 的 `tv16=91`、`shutter=1/50` |
| `0x18` | EV 档位索引（APPPREF_EVC，只读诊断） | `18` | `/api/v1/fields` 的 `ev=18@0x4df5c8`；**18 对应 OSD 哪个 EV 值未确认** |
| `0x64` | ISO 整档索引（APPPREF_ISO_PAS） | `6`（ISO 3200） | `:8082/api/v1/params` 的 `iso=3200` |
| `0x6c` | ISO 1/3 档索引（APPPREF_ISO_PAS_1_3） | `16`（3200） | `/api/v1/fields` 的 `iso_idx_max=16@0x4df64c`（历史误名，实为 1/3 档索引） |

判定与注意：

1. **是否实时对应**：请用户在机身 M 档依次改 ISO（如 3200→800）、快门（1/50→1/125 或 1/4）、光圈（如 F3.5→F4.0，若镜头允许）、EV，每改一次重跑上面 5 条 `prefman get`，记录前后值。
   - 若偏移实时跟随 ⇒ prefman 可作实时读/写层，路线 D 成立。
   - 若只反映“上次保存偏好”、不随手动变化 ⇒ prefman 仍可能可写，但只能靠 `prefman get` 回读 + `:8082/api/v1/params`/OSD/EXIF 验证，不能当实时读数。
2. **EV 映射**：在 UI 上把 EV 从 0.0 调到 +1.0 再回 0.0，记录 `0x18`、`0x448`、`0x248`（可选 `prefman get 1 0x448 l` / `0x248 l`）与 OSD 显示，先建立对应关系；**在关系确认前不要尝试写 `0x18`**（本草稿本来就拒绝写 EV）。
3. **负 Tv 输出格式**：把快门调到 `1` 秒以上（如 `2"`/`4"`）后再 `prefman get 1 0x10 l`，确认输出是带符号十进制（如 `value = -16 (0x...`）。草稿解析器按十进制解析，失败时回退解析 `(0x...)` 十六进制并做 32 位有符号转换；若仍不符，需先改 `prefman_get()` 再测负 Tv 写入。
4. **原始 dump 备份**：在 PC 的 telnet 会话里执行 `/usr/bin/prefman dump 1 > /tmp/prefman_app_before.hex`，把内容拉回 PC 留底（`/tmp` 是 RAM，重启即清；**不要写 SD 或系统分区**）。**不要执行 `prefman save`、`prefman save_file`、`prefman load`、`prefman load_file`、`prefman reset`、`prefman deinit`、`prefman.sh --stop`。**

### 0.2 只读部署后核对（可选，仍在 Phase 0）

按 README §5 上传到新目录 `/mnt/mmc/nx-expctl/`，先只读 CLI：

```sh
/mnt/mmc/nx-expctl/nx-expctl.arm status
```

期望 JSON 要点：

- `"mode_sysfs":9,"mode":"M"`
- `"camera":{"ok":true,"pid":<数字>,"comm":"di-camera-app-n","exe":"/usr/bin/di-camera-app-nx300"}`
- `"prefman"` 五字段（`aperture`/`shutter`/`iso`/`iso_third`/`ev`）`ok:true`，`raw` 与 0.1 的五条一致；`ev.label` 固定为 `unverified-index`（不臆测 EV 数值）；`iso_third` 标签如 `3200` 应等于 `iso` 对应值（当前 3200）。
- `"last_write":null`。

再启动**只读** HTTP（不带 `--allow-write`）：

```sh
cd /mnt/mmc/nx-expctl
DISPLAY=:0 setsid nohup ./nx-expctl.arm serve --port 8085 --bind 0.0.0.0 --log /tmp/nx-expctl.log > /tmp/nx-expctl.out 2>&1 < /dev/null &
```

PC 侧：

```sh
curl -s http://192.168.1.142:8085/api/v1/exp/status
curl -s http://192.168.1.142:8085/api/v1/exp/health
curl -s -X POST "http://192.168.1.142:8085/api/v1/exp/set?field=iso&value=5&confirm=1"
# 期望 HTTP 403 + {"ok":false,"error":"read_only",...}（只读拦截生效）
```

浏览器打开 `http://192.168.1.142:8085/exp`：按钮灰显、提示“只读”。

**Phase 0 通过标准**：五个偏移与当前参数/fields 对应关系确认（`0x08/0x10/0x64` 与 params 一致，`0x6c` 与整档 ISO 对应，`0x18` 原始值与 fields 一致且已记录 OSD 对照）；只读服务/网页可用；只读时 set 被 403 拒绝。

---

## Phase 1：只验证 mode bounce 本身（不写 prefman）

前置：Phase 0 通过；电量充足；无录像/拍照；用户知情画面会切到 SMART 再回 M。若设计文档团队已做过 Phase 1（`st key mode smart/m`），可直接复用结论，避免重复切模式。

1. 记录基线：`curl -s http://192.168.1.142:8082/api/v1/params > before_bounce.json`。
2. 相机 telnet（**不碰 prefman**）：

   ```sh
   DISPLAY=:0 /usr/bin/st key mode smart; sleep 1; DISPLAY=:0 /usr/bin/st key mode m
   ```

3. 等 3–5 s 后检查：

   ```sh
   cat /sys/devices/platform/d4keys-polled/mode     # 期望仍为 9（物理转盘未动，bounce 期间也可能一直为 9）
   cat /proc/uptime                                   # 应连续增长，未重启
   ```

   PC 侧：

   ```sh
   curl -s http://192.168.1.142:8082/api/v1/camera/status   # mode == "M"
   curl -s http://192.168.1.142:8082/api/v1/params > after_bounce.json
   ```

   同时用浏览器看取景/OSD（:8081 + :8082）是否恢复，观察是否出现异常（模式未回 M、黑屏、OSD 不刷新、相机重启、参数被重置等）。

判定：

- **通过**：回 M、参数与基线一致、取景/OSD 正常、uptime 连续、无重启/卡死 ⇒ 可在 Phase 2 使用 `--bounce`。
- **失败**：停在其它模式/黑屏/重启/参数丢失 ⇒ **停止路线 D 的 bounce**；先发一次 `DISPLAY=:0 /usr/bin/st key mode m` 尝试回 M；必要时重启相机。之后可只测“不 bounce 的 prefman set 是否被相机自行应用”（设计文档 `reload=none` 路径），或退回按键注入闭环/受护栏写内存实验。

---

## Phase 2：单字段 prefman 写入（从 ISO 开始，逐字段）

前置：Phase 0 通过；Phase 1 已通过（若要做 bounce）；**电量充足**；同一时间只做**一个**字段。所有写入用草稿 CLI（或 `--allow-write` 服务），每次写后必须做 **prefman 回读（含 `0x6c` 同步观察）+ `:8082/api/v1/params` + OSD/屏幕 + 实拍 EXIF** 多重确认。两次写至少间隔 2.5 s；草稿限制 1 个字段/次，不自动回滚（失败需手动 `rollback`/设回原值）。

### 2.0 dry-run 与只读拦截

```sh
/mnt/mmc/nx-expctl/nx-expctl.arm set iso 5
# 期望 dry_run:true, ok:true, will_write:true, offset:"0x64"，且不改变任何东西
/mnt/mmc/nx-expctl/nx-expctl.arm set ev 10
# 期望 dry_run:true, ok:false, error:"field_read_only"
/mnt/mmc/nx-expctl/nx-expctl.arm set shutter -80
# 期望 dry_run:true, ok:false, error:"value_not_allowed"（Bulb/30" 被拒）
```

### 2.1 ISO（风险最低，先做；首轮不升过 iso_max）

实测 `iso_max=3200`，所以首轮做 **ISO 3200 → 1600 → 3200**（整档索引 `6 → 5 → 6`）；不要先升 6400（设计 §4.1 对 `iso_max` 护栏）。若当场 `iso_max` 更高，可再选更高档并先确认。

1. **不 bounce**：
   ```sh
   /mnt/mmc/nx-expctl/nx-expctl.arm set iso 5 --apply
   ```
   期望响应 `ok:true, before:6, requested:5, after:5, bounced:false, mode_after:9`。
   立即与 5 s 后检查：
   ```sh
   /mnt/mmc/nx-expctl/nx-expctl.arm status
   curl -s http://192.168.1.142:8082/api/v1/params
   ```
   看 `:8082` 的 `iso` 是否变为 1600、OSD 是否显示 1600、屏幕曝光是否变化；同时看 `status` 的 `iso_third`（`0x6c`）是否从 `16` 变为 `13`（1600 的 1/3 档索引）——若 `0x64` 已变而 `0x6c` 未变，记录“两副本不同步”现象并停止后续写入。
   - 若 `:8082` 已变化 ⇒ 相机能自行感知偏好变化，记录“无需 bounce”。
   - 若参数仍是 3200 ⇒ 记录“不 bounce 未生效”，进入下一步（先 `rollback` 再试 bounce，或直接带 bounce 覆盖）。
2. **带 bounce**（若上一步未生效，或专门验证）：
   ```sh
   /mnt/mmc/nx-expctl/nx-expctl.arm set iso 5 --apply --bounce
   ```
   期望：`bounced:true, mode_after:9, after:5`，`iso_third` 同步变为 `13`。检查 `:8082/api/v1/params` 的 `iso=1600`、OSD；**拍一张测试照**，检查 JPEG EXIF ISO 是否 1600（可在相机回放信息或电脑 EXIF 查看）。
3. **回滚验证**：
   ```sh
   /mnt/mmc/nx-expctl/nx-expctl.arm rollback --bounce
   ```
   期望回到 `6`（ISO 3200）、`iso_third` 回到 `16`，`/api/v1/params` 与 OSD 一致；`/tmp/nx-expctl-last` 被清除。
   （若 rollback 返回失败，用 `set iso 6 --apply --bounce` 设回原值并回读；若仍异常按“停止条件”处理，必要时重启相机恢复。）

ISO 成功判据：参数、OSD、实拍 EXIF 三者与设定一致；`0x64`/`0x6c` 同步；相机不重启、取景不断流；可逆。

### 2.2 快门（先只用正值 1/25…1/6000）

实测当前 1/50 = `91`（若当场不同，按表选相邻目标）。目标：1/125 = `112`（或 1/60 = `96`）。

```sh
/mnt/mmc/nx-expctl/nx-expctl.arm set shutter 112 --apply
# 若参数未变，先 rollback 再用：
/mnt/mmc/nx-expctl/nx-expctl.arm set shutter 112 --apply --bounce
```

检查 `:8082/api/v1/params`：`tv16=112, shutter_num/shutter_den=1/125`；OSD 显示 1/125；拍一张测试照查 EXIF 快门。回滚：

```sh
/mnt/mmc/nx-expctl/nx-expctl.arm rollback --bounce
# 或 set shutter 91 --apply --bounce 设回实测原值
```

负 Tv（慢门 >1 s）只在 Phase 0.1 确认格式正确后再单独测试（例如 `-16` = `2"`），并确认回读解析正确。

### 2.3 光圈（只在当前镜头允许的范围内）

实测当前 F3.5 = `58`（套头在广角端的最小 f 值）。选择更小光圈（数值更大，任何变焦位置都应可用），例如 F4.0 = `64`：

```sh
/mnt/mmc/nx-expctl/nx-expctl.arm set aperture 64 --apply
# 若未生效再（先 rollback）：
/mnt/mmc/nx-expctl/nx-expctl.arm set aperture 64 --apply --bounce
```

检查 `:8082/api/v1/params`：`av16=64, aperture10≈40`；OSD 显示 F4.0；实拍 EXIF 光圈一致。回滚：

```sh
/mnt/mmc/nx-expctl/nx-expctl.arm rollback --bounce
```

> 不要设到小于当前镜头实际最小光圈的档位（如转接/变焦末端限制），否则可能出现镜头报错或数值被相机拒绝覆盖。

### 2.4 组合与 HTTP 服务（各自单字段通过后再做）

1. 重启只写服务（Phase 2 通过单字段后才允许加 `--allow-write`；`--allow-bounce` 仅在 Phase 1 通过后才加）：
   ```sh
   # 先停旧 8085（按端口精确匹配），再起
   cd /mnt/mmc/nx-expctl
   DISPLAY=:0 setsid nohup ./nx-expctl.arm serve --port 8085 --bind 0.0.0.0 \
     --allow-write --log /tmp/nx-expctl.log > /tmp/nx-expctl.out 2>&1 < /dev/null &
   ```
2. 浏览器 `http://192.168.1.142:8085/exp`：分别点 ISO/快门/光圈“写入”，确认响应与页面状态、`:8082` 交叉校验同步；确认 `bounce` 复选框在未带 `--allow-bounce` 时灰显、强行带 `bounce=1` 被 403 拒绝。
3. 组合（可选，最后）：一次只改一个字段，错开 ≥2.5 s；观察是否互相覆盖。MultiNX 的“一次串三条 + bounce”**不在首轮范围**；若需要，先记录单字段路径稳定后再单独评审。若已采用设计文档 daemon 模块版（`:8084`），不要与本草稿同时写。

---

## 停止条件（任一即停，不再继续写入）

- 相机重启、卡死、取景黑屏/停流、OSD 不刷新、掉电。
- sysfs 模式不是 `9` 或 bounce 回不到 M。
- `prefman get` 回读与请求不一致、或 5 s 后值被相机覆盖。
- `0x64` 与 `0x6c` 不同步，或写后 `status` 的 `iso_third` 语义异常。
- `:8082/api/v1/params` 与 OSD/实拍 EXIF 不一致（说明只改了偏好层，未真正生效）。
- 出现镜头/曝光异常、错误提示、MemFree 异常下降（参考历史余量 5–9 MB）。

处置：先尝试 `rollback`（或把字段 `set` 回原值并回读）；仍异常则先把能读到的字段恢复原值，再考虑重启相机（约 30 s）。**重启后**再跑一次 `prefman get` 与 `/api/v1/params` 确认测试值已消失；若仍存在，记录现象并停止后续写入，说明固件在关机时把偏好 flush 到了 MTD（设计 §11.1 风险）。

## 记录模板

| 步骤 | 时间 | before | 请求 | 回读（含 0x6c） | :8082 params | OSD | 实拍 EXIF | mode_after | 结论 |
|---|---|---|---|---|---|---|---|---|---|
| Phase 0 prefman 5 偏移 | | | | | | | | | |
| Phase 1 bounce only | | | | | | | | | |
| ISO no-bounce（6→5） | | | | | | | | | |
| ISO bounce | | | | | | | | | |
| ISO rollback（5→6） | | | | | | | | | |
| Shutter（91→112） | | | | | | | | | |
| Aperture（58→64） | | | | | | | | | |

## 收尾清理

```sh
# 确认已回滚到原值（prefman get + :8082 params 一致）后，停 :8085（按端口精确匹配，不要 killall）
pid=$(netstat -ltnp 2>/dev/null | awk '$4 ~ /:8085$/ && $6=="LISTEN" {print $7}' | cut -d/ -f1)
[ -n "$pid" ] && kill "$pid"
rm -f /tmp/nx-expctl-last /tmp/nx-expctl.lock /tmp/nx-expctl.log /tmp/nx-expctl.out /tmp/prefman_app_before.hex
# 若决定不保留草稿：
rm -rf /mnt/mmc/nx-expctl
```
