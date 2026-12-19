# NX300 M 档写入路线：相机只读探针记录

- 日期：2026-12-19（相机重启后首次只读验证）
- 性质：**纯只读**。仅上传到 `/tmp` 并执行 `mmode_probe.arm`（`process_vm_readv` 只读）与 `mmode_inject.arm --iso 1600`（dry-run，无 `--peek`、无 `--confirm`、无 ptrace attach、无写入）；未改 SD、系统分区、`autoexec.sh`；未按键/拍照/占用 `:8081`；未提交 git。
- 探针来源：`D:\nx300work\out\m-mode-write-draft\mmode_probe.arm`、`mmode_inject.arm`

## 1. 重启后只读基线（通过）

| 项 | 实测 | 预期/备注 |
|---|---|---|
| uptime | 首次 120.10s → 探针时 153.52s → P2 时 284.13s → 收尾 309.32s | 刚重启，命中 |
| `autoexec.sh` | md5 `00d2f73eacc8d11d1e7fa8ab88937979`（/mnt/mmc/autoexec.sh，2129 B） | 前缀 `00d2f73e…` 一致 |
| `hwjpeg_proxy.arm` | md5 `60f574d4ab597a0ed524418ddbaa0abf`（/mnt/mmc/nx-t-ui2/hwjpeg_proxy.arm，41312 B） | 前缀 `60f574d4…` 一致 |
| LISTEN 端口 | `:8081`、`:8082`、`:8781`、`:80`、`:23` 均 LISTEN | 全部命中 |
| 电量 | sysfs `1540`；`/api/v1/camera/status` `battery_level=4`、`battery_percent=-1`、`battery_charging=false` | 与用户口径 1550 一致（API percent 不可用） |
| 档位/曝光 | 拨盘 sysfs `mode=9`（M）；`/api/v1/params`: `iso=3200, iso_max=3200, shutter_num=1, shutter_den=60, aperture10=35, tv16=96, av16=58`；`camera/status.mode="M"` | M 档 ISO3200 1/60 F3.5 一致 |
| `/tmp` 残留 | `/tmp/mmode*` 初始为空 | 仅本次上传后清理 |

## 2. 上传与校验

本机 HTTP（8098，`pipe.py deploy` 内置服务）→ 相机 `wget` 到 `/tmp`，md5 一致后落盘，部署结束 HTTP 自动关闭。

| 文件 | 大小 | 本机 md5 / sha256 | 相机 md5 / sha256 |
|---|---|---|---|
| `/tmp/mmode_probe.arm` | 903796 | `f53ca3e7edb7e2d3cfd1a869508f7621` / `b4908e7030f4c3130188065562d2c2b64daf5679a3b066563121b6269a6ebf49` | 一致 |
| `/tmp/mmode_inject.arm` | 1046512 | `d39e9604997064aed67ef52a51baec1a` / `58fa76182e411a89110d070bb90ffc27b133f3e409fc71e64035022e0c137e3d` | 一致 |

## 3. `mmode_probe.arm` 输出（pid=265，dial_mode=9）

```
pid=265
dial_mode=9 (expect 9 = M)
# fields (direct read, READ-ONLY):
av_actual_or_ae@0x4df5b4=1 (0x1)
tv_actual@0x4df5b8=96 (0x60)
shutter_packed@0x4df5dc=65596 (0x1003c)
fno@0x4df5e0=2293770 (0x23000a)
aperture10@0x4df5e2=35 (0x23)
av16_user@0x4df5e4=58 (0x3a)
tv16_user@0x4df5e8=96 (0x60)
ev_index@0x4df5c4=15 (0xf)
ev_aux@0x4df5c8=1 (0x1)
iso_whole_idx@0x4df648=6 (0x6)
iso_third_idx@0x4df64c=16 (0x10)
iso_step@0x4df72c=1 (0x1)
mode_3f0@0x4dfbac=5 (0x5)
iso_actual@0x5c3890=3200 (0xc80)
iso_max_actual@0x5c3894=3200 (0xc80)
ev_global_338654@0x338654=15 (0xf)
# summary:
# iso_whole_idx=6 -> 3200 ; iso_third_idx=16 -> 3200 ; actual_iso=3200
# pair_consistent=true
# mode_3f0=5 -> normal_db_mapping(0x10/0x12/1/3)=true
# ev_index=15 -> valid EV (9=0.0, 1/3 steps; OSD ref only)
# threads: ... (count=70)
# maps (relevant):
# 00008000-00295000 r-xp ... /usr/bin/di-camera-app-nx300
# 0029c000-00322000 rw-p ... /usr/bin/di-camera-app-nx300
# 00322000-00504000 rw-p ... [heap]
# 00504000-0089b000 rw-p ... [heap]
# be940000-be961000 rwxp ... [stack]
```

## 4. 交叉核对（探针 vs `/api/v1/params` vs `prefman get` vs `/api/v1/fields`）

| 字段 / 地址 | probe 读数 | `/api/v1/params`（:80/:8082） | `prefman get 1 ... l` | `/api/v1/fields` | 结论 |
|---|---|---|---|---|---|
| 当前模式 `0x4dfbac`（control 0x3f0） | `5` | —（`camera/status.mode="M"`，sysfs `mode=9`） | — | — | **确认 M=5**（normal DB 分支 0x10/0x12 成立） |
| ISO 步进 `0x4df72c` | `1` | — | — | — | 1 = 整档（按文档推断；仅记录） |
| ISO 整档 `0x4df648` | `6`（→3200） | `iso=3200, iso_max=3200` | `0x64 = 6 (0x00000006)` | i=24 a=0x4df648 v=6（iso_idx） | 一致 |
| ISO 1/3 档 `0x4df64c` | `16`（→3200） | 同上 | `0x6c = 16 (0x00000010)` | i=25 a=0x4df64c v=16（iso_idx_max） | 一致，`pair_consistent=true` |
| 实际 ISO `0x5c3890` | `3200` | `iso=3200` | — | — | 一致 |
| ISO 上限 `0x5c3894` | `3200` | `iso_max=3200` | — | — | 一致 |
| 实际 Tv `0x4df5b8` | `96` | `tv16=96` | — | — | 一致（0x4df5b8 为相机回读实际 Tv） |
| 实际 Av 邻近 `0x4df5b4` | `1` | — | — | — | 仅记录 |
| 快门打包 `0x4df5dc` | `65596 = 0x1003c`（lo16=den 60，hi16=num 1） | `shutter_num=1, shutter_den=60` | — | — | 一致（1/60） |
| 光圈字段 `0x4df5e0/e2` | `0x23000a`；`aperture10=35` | `aperture10=35`（F3.5） | — | — | 一致 |
| Av 用户设定 `0x4df5e4` | `58` | `av16=58` | `0x08 = 58 (0x0000003a)` | i=7 a=0x4df5e4 v=58（av16） | 一致 |
| Tv 用户设定 `0x4df5e8` | `96` | —（`tv16` 读的是 0x4df5b8 实际值，同为 96） | `0x10 = 96 (0x00000060)` | i=8 a=0x4df5e8 v=96（shutter_info） | 一致 |
| EV 索引 `0x4df5c4` | `15` | — | `0x18 = 15 (0x0000000f)` | i=1 a=0x4df5c4 v=15 | 三处一致；**实际值为 15 而非 9**（9=0.0EV，按 1/3 档推为 +2.0EV；与旧记录 14→10 的“随 ISO 联动/未解释”待查，本轮不写该字段） |
| EV 辅助 `0x4df5c8` | `1` | — | — | i=2 a=0x4df5c8 v=1（ev） | 一致（仅记录） |
| OSD 全局指针值 `0x338654` | `15` | — | — | — | 与 EV 索引一致 |

补充：`/api/v1/fields` 返回 `pid=265`、`count=203`，与探针一致；`/api/v1/params` 在 `:80` 与 `:8082` 返回相同。

## 5. `mmode_inject --iso 1600` 纯 dry-run（无 `--confirm`）

命令：`/tmp/mmode_inject.arm --iso 1600`

```
# pid=265
# starttime=2101 dial_mode=9 (expect 9=M)
# baseline: iso_whole=6 iso_third=16 actual_iso=3200 iso_max=3200 mode_3f0=5 iso_step=1
# baseline: pref64=6 pref6c=16 av16=58 tv16_user=96 tv16_actual=96 ev_idx=15
# mapping: mode_3f0=5 -> normal (ISO db 0x10/0x12 vs fallback 0x11/0x13)
# PLAN: ISO 3200 -> 1600 (whole 6 -> 5, third 16 -> 13)
# DRY-RUN (no ptrace attach): planned sequence for ISO whole=5 third=13
  write32 0x4df648 = 5
  write32 0x4df64c = 13
  call 0x159584(0x10, 5)   # UI_Set_DB_Value_Capture_Menu -> prefman 0x64
  call 0x159584(0x12, 13)   # UI_Set_DB_Value_Capture_Menu -> prefman 0x6c
  call 0x16dbd8(0x1a, 0)    # UI_Set_Exceptional_Value_And_Dim_On_Item_Change
  call 0x1b3ff0(0x1a, 5)   # UI_Set_Attributes -> mm_camera_set_usr_attributes(handle,4,1600)
  call 0x1b3ff0(0x1b, 13)   # UI_Set_Attributes (same ISO value, safety)
# dry-run only; re-run with --confirm to actually inject (UNTESTED on hardware)
```

- 预检/主键：pid=265、starttime=2101、dial_mode=9、mode_3f0=5→normal 分支、ISO 3200→1600（6→5、16→13）；`write32` 目标 `0x4df648/0x4df64c` 与 `call` 地址 `0x159584/0x16dbd8/0x1b3ff0` 与 `m-mode-write-path.md` 方案 A′ 一致。
- 因未带 `--confirm` 且未带 `--peek`：**无 ptrace attach、无任何写入**；执行后 params 仍 `iso=3200`，prefman `0x64=6/0x6c=16` 未变。
- 本轮按要求**未执行** `--peek --confirm`、`--iso 1600 --confirm` 或任何写入。

## 6. 清理与收尾状态

- 已删除相机 `/tmp/mmode_probe.arm`、`/tmp/mmode_inject.arm`；`ls /tmp/mmode*` → `No such file or directory`。
- 本机 8098 HTTP 已停止：无 LISTEN 项、无 `http.server` 进程（仅剩 TIME_WAIT）。
- 收尾只读复核（uptime 309.32s）：拨盘 sysfs `9`、prefman `0x18=15`、`0x64=6`、`0x6c=16`、`0x30c=0`；`:8081/:8082/:8781/:80/:23` 均 LISTEN；`/api/v1/params` 仍为 ISO 3200 / 1/60 / F3.5 / tv16=96 / av16=58。

## 7. 结论与建议

- **无异常**：相机重启后基线正常；探针与 `/api/v1/params`、`/api/v1/fields`、`prefman get` 全部自洽；`0x4dfbac=5`（M）已由只读实测确认（原“待确认”项关闭）；ISO 整档/1/3 档 6/16 映射 3200 自洽；`0x4df72c=1`。
- 待留意：EV 索引 `0x4df5c4` 与 prefman `0x18` 当前同为 15（不是 9），该值在 ISO 变化时的联动原因仍未解释；按文档建议，**不要顺手写 `0x18`/`0x4df5c4`**。
- **下一步建议**：M 档受控试写可以在用户批准后开始——先单独做一次 `--peek --confirm`（只读 GETREGS/detach，确认 UI 线程 PC/LR/SP），无异常后再按文档 Phase 1 做单字段 `--iso 1600 --confirm`（备份→写入→400ms 回读→失败自动回滚一次→`--rollback --confirm` 回 3200），并复核 `0x4df648/0x4df64c`、`prefman 0x64/0x6c`、`0x5c3890`、`params.iso` 与其余字段不变。本轮未做任何 attach/写入，未触碰 SD/autoexec。
