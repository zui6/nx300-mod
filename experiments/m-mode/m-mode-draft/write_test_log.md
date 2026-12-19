# NX300 M 档 prefman 上机试写记录（2026-12-19）

- 性质：**内存级 prefman 上机验证**；未写系统分区/SD/autoexec、未 `prefman save`/`prefman.sh --stop`/`save_file`、未占用 `:8081` 流、未拍照、未做 QView 操作。
- 相机：`NX300` 固件 `1.45`，`di-camera-app-n` pid=265，M 档（sysfs `mode=9`、`/api/v1/camera/status.mode="M"`）。

## 0. 中断现场判断与时间线

| 阶段 | 相机 uptime | 操作 | 结果 |
|---|---:|---|---|
| 中断前只读基线（本轮首次连接，写操作前） | 990.99 s | HTTP GET + `prefman get` | M 档；`iso=3200`, `shutter=1/100 (tv16=107)`, `av16=58`, `aperture10=35`；`prefman 0x08=58, 0x10=107, 0x18=14, 0x64=6, 0x6c=16`；fields 见 §1；OSD 见 §1 |
| Phase 1 bounce（中断前最后一条完成命令） | ≈1000 s | `/usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m`（耗时 1.81 s） | 命令正常结束，无报错；随后的读回被中断 |
| 恢复后续只读确认 | 1182.10 s | 只读重查 | 仍为 M 档；所有参数/prefman/fields 与 bounce 前基线一致（未发生变化） |
| Phase 2 ISO 试写 | 1210.86 s | 见 §2 | 仅 prefman 共享内存 `0x64=5`，生效值/fields/`0x6c` 均未同步 → 立即回滚 |
| 回滚确认 | 1235.52 s | 见 §3 | 全部恢复基线 |

**现场判断**：
- 主代理提示“断电重启后曾是 `0x10=96(1/60)`、`0x18=17`，现在变为 `107(1/100)`、`14`”。核对本轮带 uptime 的记录：**本轮第一次只读基线（uptime 990.99 s，在任何写/bounce 之前）已经是 `0x10=107 (1/100)`、`0x18=14`**；因此该变化发生在本轮实验开始之前（在只读核验 uptime≈232 s 之后、QView 子代理结束前后），**不是本轮 bounce 造成的**。本轮 Phase 1 bounce 后（uptime 1182.10 s）各值未变。
- 中断前没有执行过 ISO 试写（`write_test_log.md` 未生成）；本轮只补做了基线读回与 Phase 2。

## 1. 本轮基线（uptime 990.99 s，写操作前；及 1182.10 s 复核一致）

- `/api/v1/params`：`iso=3200, iso_max=3200, shutter_num=1, shutter_den=100, tv16=107, aperture10=35, av16=58, af_area=2, flash=3`。
- `prefman get 1 <off> l`（格式：`[application] in memory:` + 空行 + ` value = %d (0x%08x)`）：
  - `0x08=58`（F3.5）、`0x10=107`（1/100）、`0x18=14`（EV）、`0x64=6`（ISO 3200 整档）、`0x6c=16`（ISO 1/3 档 3200）；
  - 诊断：`0x448=0`、`0x248=1`、`0x0c=58`、`0x14=82`。
- `/api/v1/fields`（pid=265, count=203）：
  - `0x4df5c4`（未命名）=**14**（与 `0x18` 相等）
  - `0x4df5c8`（ev）=**1**
  - `0x4df5dc`（shutter）=65636（低16位 den=100，高16位 num=1）
  - `0x4df5e4`（av16）=58
  - `0x4df5e8`（shutter_info）=107
  - `0x4df648`（iso_idx）=6
  - `0x4df64c`（iso_idx_max，实为 1/3 档索引）=16
  - `0x4df8cc`（未命名）=1
- OSD（`:8082/api/v1/liveview/ui_rgb` 单帧只读，22217 B）：`M`、`16 mm`、`1/100`、`F3.5`、`ISO 3200`；EV 刻度 `-3..+3`、每格 1/3 EV，红指针在 0 与 +3 之间约 **+1.7 EV**，与 `0x18=14`（按 MultiNX 9=0.0、步进 1/3：14→+1.67 EV）吻合。
- 无 QView 残留：`/tmp/qview*`、`/var/run/nx300m-qview*`、`/var/run/nx300m-lut-selection` 均不存在。
- 服务/md5（基线时）：`:8081` hwjpeg_proxy.arm（pid 847，cmdline `8081 1 70 50 80 --settle-ms 12`，md5 `60f574d4ab597a0ed524418ddbaa0abf`，日志 hw frames / sw=0）；`:8082` nx-daemon-ui（pid 858）；`:8781` nx-remote-controller（pid 748）；`:80` nx-remote-controller-daemon（pid 369）。

## 2. Phase 1：mode bounce 验证（不写 prefman）

- 命令：`/usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m`
- 耗时：**1.81 s**（含内部 sleep 1 s）；telnet 无错误输出。
- 读回（中断后 uptime 1182.10 s）：sysfs `mode=9`；`/api/v1/camera/status.mode="M"`；`/api/v1/params` 与 `prefman` 五字段、fields 与 §1 完全一致（`iso=3200, tv16=107, av16=58, 0x64=6, 0x6c=16, 0x18=14`）；pid 仍为 265。
- **结论：Phase 1 通过**（稳定回 M、无副作用、参数未变）。未重复执行无谓 bounce。

## 3. Phase 2：ISO 单字段试写（3200 → 1600）

### 3.1 写入与读回

1. 写前原值：`prefman 0x64=6`、`0x6c=16`；`/api/v1/params.iso=3200`；`fields 0x4df648=6`、`0x4df64c=16`。
2. 执行：`/usr/bin/prefman set 1 0x64 l 5`（耗时 0.33 s）。输出：
   ```
   [application] in memory:
   value = 5 (0x00000005)
   ```
3. 执行 bounce：`/usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m`（耗时 1.47 s），再等待 1.8 s。
4. 读回（uptime 1210.86 s）：

| 项 | 写前/基线 | 写入后读回 | 期望（成功） | 判定 |
|---|---:|---:|---:|---|
| `prefman 0x64` | 6 | **5** | 5 | 共享内存已写 |
| `prefman 0x6c` | 16 | **16** | 13 | ❌ 未同步 |
| `prefman 0x18` | 14 | 14 | 14 | 未变 |
| `prefman 0x10 / 0x08` | 107 / 58 | 107 / 58 | 不变 | 未变 |
| `/api/v1/params.iso` | 3200 | **3200** | 1600 | ❌ 未生效 |
| `/api/v1/params.iso_max` | 3200 | 3200 | — | — |
| `/api/v1/params` 快门/光圈 | 1/100 / F3.5 | 1/100 / F3.5 | 不变 | 未变 |
| `fields 0x4df648 (iso_idx)` | 6 | **6** | 5 | ❌ 未变 |
| `fields 0x4df64c (iso_idx_max)` | 16 | **16** | 13 | ❌ 未变 |
| sysfs mode | 9 | 9 | 9 | 保持 M |
| pid | 265 | 265 | 265 | 未重启 |

- **结论：ISO 单字段试写未生效且不自洽**（仅 `prefman 0x64` 共享内存变为 5；相机生效值、fields、`0x6c` 均保持 3200 状态；`0x6c=16` 未按 3n-2 变成 13）。按规则立即停止推进并回滚，未再重试。
- OSD 未再单独抓图（有效参数未变，OSD 仍为 ISO 3200；最终帧见 §4）。

### 3.2 立即回滚与确认

1. 执行：`/usr/bin/prefman set 1 0x64 l 6`（耗时 0.34 s）。输出 `value = 6 (0x00000006)`。
2. 执行 bounce（耗时 1.72 s），等待 1.8 s。
3. 读回（uptime 1235.52 s）：
   - `prefman get 1 0x08/0x10/0x18/0x64/0x6c l` → `58 / 107 / 14 / 6 / 16`（全部恢复基线）；
   - `/api/v1/params` → `iso=3200, iso_max=3200, shutter_num=1, shutter_den=100, tv16=107, aperture10=35, av16=58`；
   - `/api/v1/fields` → `0x4df5c4=14, 0x4df5c8=1, 0x4df5dc=65636, 0x4df5e4=58, 0x4df5e8=107, 0x4df648=6, 0x4df64c=16, 0x4df8cc=1`；
   - `/api/v1/camera/status.mode="M"`，sysfs `mode=9`，pid=265。
- **回滚成功，全部回到本轮基线**。

## 4. EV 行为观察

- 全程（基线、Phase 1 bounce 后、ISO 写入/回滚后）`prefman 0x18=14` 未变；`fields 0x4df5c4=14` 与之一致；`fields ev@0x4df5c8=1`、`0x4df8cc=1` 未变；`0x448=0`、`0x248=1`。
- OSD 红指针始终在 0 与 +3 之间的 ~+1.7 EV 位置（与 `0x18=14` 吻合）；ISO 写入尝试未影响 EV。
- EV 仍只读、未写 `0x18`；`0x18 ↔ 0x4df5c4` 现象在本次保持成立，`0x4df5c8` 仍不匹配，语义待确认。

## 5. 快门（Tv）处理说明

- 本轮实验前（第一次基线）快门即为 **1/100（tv16=107, `prefman 0x10=107`）**，实验后仍是 1/100，**无需也不应做 Tv 写入恢复**。
- `1/60(96)` / `0x18=17` 是更早的断电后只读基线（readonly_check.md）状态；本轮开始前已变为 `1/100(107)` / `0x18=14`（原因未确认，非本轮 bounce 造成）。未对 `0x10` 执行任何写操作。

## 6. 最终状态与收尾校验（恢复后）

- 模式/参数：M 档；`iso=3200`、`shutter=1/100 (tv16=107)`、`F3.5 (av16=58, aperture10=35)`；与实验前基线一致。
- `prefman`：`0x08=58, 0x10=107, 0x18=14, 0x64=6, 0x6c=16`；未执行 `prefman save` / `prefman.sh --stop`。
- 服务：`:80`（pid 369）、`:8081` hwjpeg_proxy（pid 847，cmdline 含 `50`，md5 `60f574d4ab597a0ed524418ddbaa0abf`，日志 `hw=... sw=0`，fps≈45.99 为客户端连接期内表现）、`:8082`（pid 858，`ui_rgb` GET 200，22217 B）、`:8781`（pid 748，GET `/` 200）均正常。
- uptime 连续：990.99 → 1182.10 → 1210.86 → 1235.52 s（无重启）；`di-camera-app-n` pid 265 未变。
- 无 QView/临时残留：`/tmp/qview*`、`/var/run/nx300m-qview*`、`/var/run/nx300m-lut-selection` 均不存在。
- OSD 最终帧：`M / 1/100 / F3.5 / ISO 3200`，EV 指针 ~+1.7。

## 7. 结论与后续建议

1. **Phase 1 通过**：`st key mode smart; sleep 1; st key mode m` 约 1.5–1.8 s 内稳定回 M，本次未造成参数变化/重启/副作用。
2. **Phase 2 ISO 单字段（仅 `0x64`）失败**：`prefman set 1 0x64 l 5` 只改了共享内存，bounce 后 `/api/v1/params.iso` 仍 3200、`fields iso_idx` 仍 6、`0x6c` 仍 16（未按期望变 13），整体不自洽；已写回 `0x64=6` 并 bounce，确认完全恢复。**当前不应继续 Av/Tv 单字段试写**。
3. **原因待查（不猜测为唯一原因）**：
   - 相机 `di-camera-app` 可能并不在 mode bounce 时从 prefman 共享内存读取 `0x64` 作为当前 ISO；或当前 ISO 实际以 `0x6c`（1/3 档）为准，需同时写 `0x6c=13`（成对写）才可能生效；或需要其它 UI/菜单/按键触发路径（而非模式键 bounce）。
   - 也可能 prefman `set` 的目标 ID/偏移在运行态仅被某些路径读取；需结合反汇编/只读实验核对 `0x4df648/0x4df64c` 与 `0x5c3890` 的更新路径。
4. **建议下一步**（需再确认后执行）：
   - 先做只读/低风险实验：在机身上手动把 ISO 从 3200 调到 1600，分别读取 `prefman 0x64/0x6c`、`params.iso`、`fields 0x4df648/0x4df64c/0x5c3890`，确认哪个字段是“权威输入”、`0x6c` 是否随动；再评估 prefman 路线是否需要成对写 `0x64+0x6c` 或改用其它触发。
   - Av/Tv 与 EV 在新机制确认前保持只读；EV 的 `0x18=14 ↔ OSD +1.7 EV` 与 `0x4df5c4=14` 现象可继续只读积累。
   - 全程继续保持单字段、写前备份、失败即回滚、不 `prefman save`。

---

## 8. 按键改 ISO 采样（2026-12-19，只读采样 + 仅按键注入；未写 prefman）

> 本轮未执行 `prefman set/save`、未 bounce、未重启、未写 SD/系统分区、未占用 `:8081`、未拍照。仅用 `st key click ...` 操作相机 ISO 菜单并在前后只读采样。

### 8.1 按键序列与方法

- `/api/v1/input/inject?key=XF86Launch7`（原网页 ISO 键候选）：注入后 OSD/参数无变化，NX300 1.45 当前未响应/无效。
- 有效路径（`st key`，单步确认）：
  1. `/usr/bin/st key click down` → 打开 ISO 选择界面（OSD：`ISO : ISO 3200`，列表 800/1600/3200/6400/12800，底部 `MENU 返回` / `OK 设置`）。
  2. `/usr/bin/st key click left` → 顶部变为 `ISO : ISO 1600`，红指针指向 1600。
  3. `/usr/bin/st key click ok` → 应用；等待约 1.2 s 后读回。
- 该手势可修改相机真实 ISO（非 prefman 写入）。

### 8.2 ISO 3200 → 1600 前后只读采样

| 项 | 变更前（ISO 3200） | 变更后（ISO 1600） | 变化 |
|---|---:|---:|---|
| `/api/v1/params.iso` | 3200 | **1600** | ✅ 实际生效 |
| `/api/v1/params.iso_max` | 3200 | 3200 | 不变 |
| `/api/v1/params.shutter` | 1/100 (tv16=107) | 1/100 (tv16=107) | 不变 |
| `/api/v1/params.av16 / aperture10` | 58 / 35 | 58 / 35 | 不变 |
| `prefman 0x64` | 6 | **5** | ✅ 随实际 ISO 变化（整档 5=1600） |
| `prefman 0x6c` | 16 | **13** | ✅ 同步随动（1/3 档 13=1600） |
| `prefman 0x18` | 14 | **10** | 意外同步变化（见 §8.4） |
| `prefman 0x08 / 0x10` | 58 / 107 | 58 / 107 | 不变 |
| `fields 0x4df648 (iso_idx)` | 6 | **5** | ✅ 与 0x64 一致 |
| `fields 0x4df64c (iso_idx_max)` | 16 | **13** | ✅ 与 0x6c 一致 |
| `fields 0x4df5c4`（未命名） | 14 | **10** | 与 `prefman 0x18` 同步变化 |
| `fields 0x4df5c8 (ev)` | 1 | 1 | 不变 |
| `fields 0x4df8cc` | 1 | 1 | 不变 |
| `fields 0x4df5e4 (av16)` | 58 | 58 | 不变 |
| `fields 0x4df5dc (shutter)` | 65636 (den=100,num=1) | 65636 | 不变 |
| `fields 0x4df5e8 (shutter_info)` | 107 | 107 | 不变 |
| sysfs mode / status.mode | 9 / M | 9 / M | 不变 |
| OSD | `M 1/100 F3.5 ISO 3200`，EV 指针 ~+1.7 | `M 1/100 F3.5 ISO 1600`，EV 指针 ~+0.3 | ISO 变化；EV 指针同步变 |

- `params.c` 的 `0x5c3890`（当前 ISO）/`0x5c3894`（ISO 上限）即 `/api/v1/params.iso` / `iso_max`：本次实测 `iso` 3200→1600、`iso_max` 保持 3200；`0x4df5b8`（Tv）不在 `/api/v1/fields` 输出，已由 `params.tv16=107` 与 `0x4df5e8=107` 确认未变。
- 与用户补充的 `nx300-remote` 逆向资料一致：真实 UI 修改 ISO 时，`0x4df648`（整档索引）与 `0x4df64c`（1/3 档索引）**同时变化**；prefman 侧 `0x64` 与 `0x6c` 也**成对同步**（6/16 → 5/13）。

### 8.3 恢复 3200 尝试与相机失联（异常，已停止）

- 为恢复 3200 依次执行：
  1. `/usr/bin/st key click down`（打开 ISO 菜单，telnet 返回正常）；
  2. `/usr/bin/st key click right`（telnet 返回正常；意图把选择从 1600 移到 3200；未及确认 OSD）；
  3. 紧接着只读抓 `:8082/api/v1/liveview/ui_rgb` 时 **超时（20 s）**；随后 `:80/api/v1/camera/status` 6 s 超时；telnet `cat /proc/uptime`/mode 等待 >40 s 无响应（后台等待命令已停止）。
- 按“异常/卡死 >10 s 立即停止、不反复重试”规则，已停止所有操作，**未再发送 `ok` 或任何按键**。
- **最后确认状态（失联前最后一次成功读回）**：`params.iso=1600`、`iso_max=3200`、`shutter=1/100 (tv16=107)`、`av16=58 (F3.5)`、M 档；`prefman 0x64=5, 0x6c=13, 0x18=10, 0x08=58, 0x10=107`；`fields 0x4df648=5, 0x4df64c=13`。**恢复 3200 未确认**（ISO 菜单可能停在 3200 选择态但未按 OK；相机需用户断电/检查）。
- 断电恢复建议：未执行 `prefman save`，prefman 内存态不应落盘；但相机 UI 改 ISO 是否被其内部持久化未知。请用户断电重启后只读确认 `params.iso=3200`、`shutter=1/100`、`av16=58`、M 档；若仍为 1600，用相同按键序列 `down; right; ok`（或机身手动）改回 3200 并只读确认。

### 8.4 结论：权威字段与 prefman set 0x64 不生效的原因

1. **真实 UI 改 ISO 时 `0x64`（整档）与 `0x6c`（1/3 档）成对同步变化**：3200→1600 时 6→5、16→13；`fields 0x4df648/0x4df64c` 同步 6→5、16→13；`params.iso` 3200→1600。两者都被维护，**不能只改一个**；仅写 `0x64=5` 而 `0x6c` 留 16 会造成偏好内部不一致，这正是 Phase 2 失败时的状态。
2. 本次未捕捉到变化瞬间的先后顺序，不能断言哪一个是唯一权威输入；但结合 `nx300-remote` 逆向说明（`set_iso` 同时写 `0x4df648` 整档与 `0x4df64c` 1/3 档）及本次成对变化，**最可能 prefman 路线需要成对写 `0x64`+`0x6c`**（如 1600：`0x64=5` + `0x6c=13`）再配合重载/触发；单独写 `0x64` 不被相机接受。
3. `0x18` / `fields 0x4df5c4` 随 ISO 3200→1600 从 14 变 10，OSD EV 指针也从约 +1.7 移到约 +0.3；`ev@0x4df5c8` 仍为 1。说明 `0x18`/`0x4df5c4` 并非独立静态 EV 补偿（可能与 M 档曝光/测光联动，或菜单按键操作影响了内部 EV 索引）；其语义需重新评估，**更不应直接写 `0x18`**。
4. 按键注入 ISO 的有效方式：`st key click down` 打开 ISO 菜单 → `left/right` 选择 → `ok` 应用；`/api/v1/input/inject?key=XF86Launch7` 在本机无效。
5. 下一步（需用户断电恢复并确认状态后）：
   - 先做一次只读时序实验（打开 ISO 菜单选值按 OK 前后 100 ms 级采样 `prefman 0x64/0x6c` 与 `fields 0x4df648/0x4df64c`）确认是否有先后；
   - 若确认成对关系，再在用户确认后做受控“成对写”实验（写前备份 6/16，先写 `0x6c=13` 再 `0x64=5`（或相反），bounce，回读 `params.iso/fields/prefman`；失败立即把两字段写回 6/16 并读回确认）；Av/Tv/EV 写入继续暂停。
