# NX300 M 档 prefman 路线：断电恢复后只读核验记录

> **后续更新（离线修正）**：已离线修正 `prefman_tune.py` 与 `m-mode-prefman-design.md`（未再连接相机）：EV 改为 info/PENDING（`status` 输出 `core consistent: true (iso/av/tv)` + `ev: PENDING` + `consistent: false`，不再假报一致）；`FIELD_ADDRS` 移除不存在于 `/api/v1/fields` 的 `0x4DF5B8`/`0x5C3890` 并标注 `fields-not-exposed`；文档/脚本基线更新为当前 `1/60 (tv16=96)`，旧 `1/50 (91)` 标为历史数据；设计文档 §3.1/§10.1/§10.3/§10.5/§15 已修正 fields 地址与 EV 现场证据、后续建议（先 Phase 1 bounce 不写，再 ISO 3200→1600→3200 试写）。详见 `m-mode-prefman-design.md` §15。

- 时间：2026-12-19（相机强断电恢复后）
- 性质：**只读核验**。仅执行 HTTP GET、telnet 只读命令（`cat`、`prefman get`、`prefman info`）；未执行任何 `prefman set` / `st key` / `prefman save` / 文件或服务变更；未占用 `:8081`。仅对 `:8082` 做了一次单帧 `ui_rgb` GET 用于确认 OSD。
- 相机：`NX300` 固件 `1.45`，MAC `18:3f:47:f3:29:3c`，`di-camera-app-n` pid=265，检测时 uptime≈232 s。

## 1. 当前模式与生效参数（HTTP GET，:80）

- `GET /api/v1/camera/status`：`mode="M"`，`battery_level=4`，`battery_percent=-1`，`battery_charging=false`。
- telnet `cat /sys/devices/platform/d4keys-polled/mode` → `9`（M）。
- `GET /api/v1/params`：
  `iso=3200, iso_max=3200, shutter_num=1, shutter_den=60, aperture10=35, tv16=96, av16=58, af_area=2, flash=3, ...`
- `GET /api/v1/fields`：pid=265，count=203。相关项：

| 地址 | 名称 | 值 | 说明 |
|---|---|---:|---|
| `0x4df5c0` | ae_lock | 0 | |
| `0x4df5c4` | （未命名，i=1） | **17** | **与 `prefman 0x18=17` 一致** |
| `0x4df5c8` | ev | **1** | 与设计文档旧实测 18 不同，也不等于 `prefman 0x18` |
| `0x4df5cc` | av_tv_sel | 3 | |
| `0x4df5dc` | shutter | 65596 | 0x0001003C：den=60，num=1 |
| `0x4df5e0` | fno | 2293770 | |
| `0x4df5e4` | av16 | 58 | |
| `0x4df5e8` | shutter_info | **96** | 数值等于 tv16 |
| `0x4df648` | iso_idx | 6 | |
| `0x4df64c` | iso_idx_max | 16 | 实为 1/3 档 ISO 索引 |
| `0x4df8cc` | （未命名，i=177） | 1 | |

- **`0x4df5b8`（params.c 读取 tv16 的地址）不在 `/api/v1/fields` 输出中**；`0x5c3890`（iso actual）也不在 fields 输出中（仅能通过 `/api/v1/params.iso` 得到）。

## 2. `prefman get` / `prefman info` 原始输出

`prefman get 1 <offset> l` 输出格式（每条均带前后空行）：

```
[application] in memory: 


 value = 58 (0x0000003a) 
```

实测值（同一轮 `prefman_tune.py status` 之前/之后多次读取）：

| 偏移 | 名称（`prefman info 1`） | 值 | 解码/说明 |
|---|---|---:|---|
| `0x08` | APPPREF_FNO_INDEX | 58 (0x3a) | av16=58 → F3.5 |
| `0x10` | APPPREF_SHUTTER_SPEED_INDEX | 96 (0x60) | tv16=96 → 1/60 |
| `0x18` | APPPREF_EVC | 17 (0x11) | 首次手工读曾见 16，随后 `status` 与连续 4 次读均为 17 |
| `0x64` | APPPREF_ISO_PAS | 6 (0x06) | 整档 ISO 索引 6 → 3200 |
| `0x6c` | APPPREF_ISO_PAS_1_3 | 16 (0x10) | 1/3 档索引 16 → 3200 |
| `0x448` | APPPREF_VAR_EVC | 0 | 只读诊断 |
| `0x248` | APPPREF_IFN_EV | 1 | 只读诊断 |
| `0x0c` | APPPREF_FNO_INDEX_OTHER_MODE | 58 | 其他模式副本 |
| `0x14` | APPPREF_SHUTTER_SPEED_INDEX_OTHER_MODE | 82 | 其他模式副本（≠ 0x10） |

`/usr/bin/prefman info 1`（只读）输出表头 `Offset / Size / Name / [application]`，确认偏移与大小：
`0x08`(4) `APPPREF_FNO_INDEX`、`0x10`(4) `APPPREF_SHUTTER_SPEED_INDEX`、`0x18`(4) `APPPREF_EVC`、`0x64`(4) `APPPREF_ISO_PAS`、`0x6c`(4) `APPPREF_ISO_PAS_1_3`、`0x448`(4) `APPPREF_VAR_EVC`、`0x248`(4) `APPPREF_IFN_EV`。与设计文档偏移一致；`prefman get` 输出为单行 `value = %d (0x%08x)`，脚本正则 `value\s*=\s*(-?\d+)` 可正确解析。

## 3. 与设计文档映射表对照

| 字段 | prefman | /api/v1/params | /api/v1/fields | OSD（:8082 单帧 `ui_rgb`） | 结论 |
|---|---:|---|---|---|---|
| 光圈 `0x08` | 58 | `av16=58`, `aperture10=35` | `0x4df5e4=58` | `F3.5` | ✅ 一致 |
| 快门 `0x10` | 96 | `tv16=96`, `shutter=1/60` | `0x4df5e8=96`（地址与文档写的 `0x4df5b8` 不同；`0x4df5b8` 未暴露） | `1/60` | ✅ 值一致；文档/脚本地址备注需修正 |
| EV `0x18` | 17 | 无对应字段 | `0x4df5c8(ev)=1` ❌；`0x4df5c4(未命名)=17` ✅ | EV 刻度 `-3..+3`，红色指针位于 `+2.7`（+3 左侧 1/3 档） | ⚠️ 编码可解释：17 ≈ +2.67 EV（MultiNX 表 9=0.0、每档 1/3 EV），但**与 `0x4df5c8` 映射不成立**，需进一步确认 |
| ISO 整档 `0x64` | 6 | `iso=3200`, `iso_max=3200` | `0x4df648=6` | `ISO | 3200` | ✅ 一致 |
| ISO 1/3 档 `0x6c` | 16 | `iso=3200` | `0x4df64c=16` | — | ✅ 一致（3200 的 1/3 索引 16） |

### 与断电前基线相比的变化（仅记录，未改动）

- 快门：`prefman 0x10 / params.tv16` 由 91（1/50）变为 **96（1/60）**；OSD 也是 1/60。
- EV：`prefman 0x18` 由 18 变为 **17**；`fields ev@0x4df5c8` 由 18 变为 **1**；OSD 当前显示 EV 指针在 **+2.7 EV**（+3 左一格，1/3 步进）。
- 光圈、ISO、iso_max、mode 未变（58 / 3200 / 3200 / M）。

### OSD 获取方式

对 `http://192.168.1.142:8082/api/v1/liveview/ui_rgb` 发一次 GET（单帧 JPEG，22075 B），未连接 `:8081` 视频流。图中：`M`、`16 mm`、`1/60`、`F3.5`、`ISO 3200`，EV 刻度 `-3 / 0 / +3`，刻度间距约 7 px（1/3 EV），红色指针在 x≈463.5，位于 0（x≈407.5）与 +3（x≈470.5）之间、距 +3 一格，即 **+2.67 EV**。

## 4. 脚本只读性检查与实跑

- `prefman_tune.py status`：仅执行 telnet `cat /sys/devices/platform/d4keys-polled/mode`、5 条 `/usr/bin/prefman get 1 0x.. l`，加 HTTP GET `/api/v1/camera/info|camera/status|params|fields`；不写文件、不执行 `prefman set`。实跑成功，输出：

```
camera: 'NX300' fw='1.45'  dial_mode=9 (9=M)
prefman: fno=58 (F3.5) shutter=96 (1/60) evc=17 iso=6 (3200) iso_third=16 (3200)
active:  iso=3200 iso_max=3200 shutter=1/60 aperture10=35 tv16=96 av16=58
fields:  tv16=0x4df5b8:None, ev=0x4df5c8:1, av16=0x4df5e4:58, iso_idx=0x4df648:6, iso_idx_third=0x4df64c:16, iso_actual=0x5c3890:None
  consistent: true
```

- `prefman_tune.py` 的 `set` 子命令代码检查：未加 `--commit` 时在构造 `set_cmd` 打印计划后、写备份前直接返回（dry-run，不发 telnet 写命令）；未运行该子命令（按任务要求不尝试任何 set）。
- `probe_params.py`：源码仅 `urllib GET` + 本地 JSON 读写；本轮未运行（避免在本地写临时快照文件），代码审查确认无相机侧写入。
- 运行发现的问题：
  1. **`prefman_tune.py status` 在 `prefman 0x18=17` 与 `fields ev@0x4df5c8=1` 明显不一致时仍报 `consistent: true`**：`check_consistent()` 未比对 `evc` 与 `ev@0x4df5c8`（也未比对 `0x4df8cc`/`0x4df5c4`），与设计文档 §10.1 Phase 0 通过标准“`0x18 == fields ev@0x4df5c8`”不符。建议修正脚本（或将该检查标为 EV 待确认）后再把 `status` 作为写前门禁。
  2. `FIELD_ADDRS` 中的 `0x4DF5B8`、`0x5C3890` 不在 `/api/v1/fields` 输出中，status 固定打印 `None`；设计文档 §3.1/§10.5 写“`/api/v1/fields 0x4df5b8==96`”不成立，实际 `tv16` 值可在 `0x4df5e8`（`shutter_info`）看到，或直接用 `/api/v1/params.tv16`。
  3. 当前生产 `:80` 对 `/api/v1/params/candidates`、`/api/v1/params/pref` 的 GET 均 5 s 超时（端点不存在/未实现；超时后 `:80` 其他接口仍正常返回 200）。后续验证 pref 端点需等实验实例（:8084）。
  4. `prefman 0x18` 手工读取曾出现一次 `16`，随后稳定为 `17`；可能是相机启动后 EV 状态尚未稳定或短时刷新，记录备查。

## 5. 结论与下一步建议

- **模式与主映射**：相机当前在 M 档；ISO（`0x64=6`、`0x6c=16`、`iso_idx=6`、`iso_idx_max=16`、`iso=3200`）、Av（`0x08=58`、`av16=58`、`aperture10=35`、`0x4df5e4=58`）、Tv（`0x10=96`、`tv16=96`、`1/60`、`0x4df5e8=96`）三组完全自洽，OSD 与 params 一致。
- **EV 未闭环**：`0x18=17` 与 OSD `+2.7 EV` 符合 MultiNX 编码（9=0.0，步进 1/3），但 `fields ev@0x4df5c8=1` 不再对应；邻近 `0x4df5c4=17` 倒是对得上。`0x448=0`、`0x248=1`。EV 仍保持只读、不写入；需人工在机身上做 0 → +1 → 0 并同时采样 `0x18 / 0x4df5c4 / 0x4df5c8 / 0x4df8cc / 0x338654`（或 `nx-param-probe`）确认后再谈写 `0x18`。
- **是否可进入 M 档 ISO 单字段试写**：从映射自洽性看 ISO/Av/Tv 已满足；但严格按设计文档 Phase 0 的 5 字段通过标准，EV 当前存在不一致，且 `status` 脚本的 `consistent` 未覆盖 EV。建议先由用户确认：
  1. 是否接受“EV 待确认、不影响 ISO 单字段”并进入 Phase 2a（ISO 3200→1600→3200，需先过 Phase 1 的 bounce 验证）；或
  2. 先补齐 EV 只读映射（人工在机身调 EV 采样）并修正 `prefman_tune.py` 的 EV 校验/文档地址说明，再开始写。
- 若进入 ISO 试写：当前生效快门是 **1/60（96）**（不是旧基线 1/50/91），恢复/比对应以现场快照为准；全程仍禁止 `prefman save`、`st key` 由本轮以外的受控实验执行。
