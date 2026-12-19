# NX300 M 档受控试写上机记录（C 阶段）

- 日期：2026-12-19（Asia/Shanghai）
- 性质：按用户授权执行 `mmode_inject.arm` 的 `--peek --confirm` 与单字段 `--iso 1600 --confirm`；仅写入相机 `/tmp/mmode/`（tmpfs），未写 SD/系统分区/autoexec，未 `prefman save`，未拍照，未用 `st key`，未占用 `:8081`。
- **结果：失败并中止。** `--peek --confirm` 正常；`--iso 1600 --confirm` 在 attach 主线程后无任何后续输出（>90s 无响应），随后相机重启，`/mnt/mmc` exFAT 出现目录损坏。按用户停止规则：未 kill、未重试、未手动写内存、未继续 rollback；未执行清理写操作（重启已清空 `/tmp`）。

## 0. 前置状态（A/B 完成后）

- uptime `702.82s`；sysfs `mode=9`（M）；电量 sysfs `1530`；`/api/v1/params`：`iso=3200, iso_max=3200, shutter_num=1, shutter_den=60, aperture10=35, tv16=96, av16=58, quality=0`；`camera/status.mode="M"`、`battery_level=4`。
- `prefman get 1`：`0x30c=0`、`0x64=6`、`0x6c=16`；`:80/:8081/:8082/:8781/:23` 均 LISTEN；拨盘 helper `status=0`（已解锁，keymap F1..F10，无 root 属性）；`.state/fw-mode-lock=0`。

## 1. 上传与校验

- 本机 `D:\nx300work\out\m-mode-write-draft\mmode_inject.arm`：1046512 B，md5 `d39e9604997064aed67ef52a51baec1a`，sha256 `58fa76182e411a89110d070bb90ffc27b133f3e409fc71e64035022e0c137e3d`。
- 通过 `tools/pipe.py deploy`（8098 HTTP → 相机 wget）上传到 `/tmp/mmode/mmode_inject.arm`；相机侧 md5 `d39e9604997064aed67ef52a51baec1a`、sha256 `58fa76182e411a89110d070bb90ffc27b133f3e409fc71e64035022e0c137e3d`，**一致**；`-rwxr-xr-x`，1046512 B。
- 上传后本机 8098 无 LISTEN；相机 `/tmp/nx300_mmode_backup.txt` 当时不存在。

## 2. `--peek --confirm`（只读，成功）

命令：`cd /tmp/mmode && ./mmode_inject.arm --peek --confirm; echo rc=$?`

```
# pid=265
# starttime=2101 dial_mode=9 (expect 9=M)
# baseline: iso_whole=6 iso_third=16 actual_iso=3200 iso_max=3200 mode_3f0=5 iso_step=1
# baseline: pref64=6 pref6c=16 av16=58 tv16_user=96 tv16_actual=96 ev_idx=15
# mapping: mode_3f0=5 -> normal (ISO db 0x10/0x12 vs fallback 0x11/0x13)
# PEEK tid=265 (attach + GETREGS + detach, no writes)
  r0=0x12 r1=0xbe960880 r2=0xbe960800 r3=0xbe960780
  r4=0xbe960900 r5=0x11 r6=0xbe960800 r7=0x8e
  sp=0xbe9604a8 lr=0xb55bb740 pc=0xb55a71ec cpsr=0x80000010
  pc_in_range: ui_text(0x70000..0x210000)=no  libc(0xb55a71ec)=n/a
  scratch_sp_plan=0xbe95a4a8
rc=0
```

- 只读核对 `/proc/265/maps`：PC `0xb55a71ec` 与 LR `0xb55bb740` 均落在 `/lib/libc-2.13.so` 可执行映射 `b54e9000-b560a000 r-xp`；PC 文件偏移 `0xbe1ec` 位于 libc `select`（`0xbe180`, size 0x74）内部；SP `0xbe9604a8` 在 `[stack]`（`be940000-be961000`）；`scratch_sp_plan=0xbe95a4a8` 位于栈内且高于 `stack_start+0x2000`。
- 判定：主线程处于 libc `select()` 阻塞等待（事件循环空闲路径），寄存器/栈正常 → 允许进入写入步骤。

## 3. `--iso 1600 --confirm`（无响应 → 中止）

命令：`cd /tmp/mmode && ./mmode_inject.arm --iso 1600 --confirm; echo rc=$?`

实际输出（此后无任何输出，等待 90s，整体 elapsed 92.0s，marker/rc 未返回）：

```
# pid=265
# starttime=2101 dial_mode=9 (expect 9=M)
# baseline: iso_whole=6 iso_third=16 actual_iso=3200 iso_max=3200 mode_3f0=5 iso_step=1
# baseline: pref64=6 pref6c=16 av16=58 tv16_user=96 tv16_actual=96 ev_idx=15
# mapping: mode_3f0=5 -> normal (ISO db 0x10/0x12 vs fallback 0x11/0x13)
# PLAN: ISO 3200 -> 1600 (whole 6 -> 5, third 16 -> 13)
# backup saved to /tmp/nx300_mmode_backup.txt
# attached tid=265 sp=0xbe9604a8 scratch=0xbe9584a8+0x2000
```

- 停在 `# attached tid=265 ...` 之后：没有任何 `write32`/`call ... ret=` 行，也没有 3s 看门狗超时/失败/回滚输出。
- 按停止规则（>10s 无响应）：立即停止；**未 kill、未重试、未手动写内存、未执行 `--rollback --confirm`**。

## 4. 停止后只读诊断与异常

### 4.1 第一个只读窗口（telnet 连接已关闭后）

- 本机 ping 192.168.1.142：通（2/2，13ms）。
- `GET :80/api/v1/params`：HTTP 200，`{"iso":3200,"iso_max":3200,"shutter_num":1,"shutter_den":60,"aperture10":35,"tv16":96,"av16":58,...,"quality":4,"quality_name":"RAW+超精细"}`（ISO/快门/光圈与写前一致；`quality` 由基线 0 变为 4）。
- `GET :80/api/v1/camera/status`：HTTP 200，`mode="M"`、`battery_level=4`。
- `GET :80/api/v1/fields`：`pid=265, count=203`；`0x4df648 (iso_idx)=6`、`0x4df64c (iso_idx_max)=16`、`0x4df5dc/shutter=65596`、`0x4df5e0/fno=2293770`、`av16=58`、`tv16_user=96`、`ev=15`（均与基线一致、自洽 3200）。
- `/proc/265/status`：`Name: di-camera-app-n`、`State: S (sleeping)`、`TracerPid: 0`；`ps` 未见 `mmode` 进程。

### 4.2 发现重启（uptime 归零）

- 第二次只读诊断时 `/proc/uptime` = `131.84s`（此前 A/B 期间为 702.82s），随后 `145.24s`、`168.70s` 正常递增 → **相机在 inject 无响应后发生过重启**。
- 重启后 RAM 状态（全部回到写前基线）：
  - `prefman get 1 0x30c l` = `0`；`0x64` = `6`；`0x6c` = `16`；`0x08` = `58`；`0x10` = `96`；`0x18` = `15`。
  - `/api/v1/params`：`iso=3200, iso_max=3200, shutter_num=1, shutter_den=60, aperture10=35, tv16=96, av16=58, quality=4`；`camera/status.mode="M"`、`battery_level=4`；sysfs `mode=9`；电量 sysfs `1510`。
  - `/api/v1/fields`（重启后窗口）`0x4df648=6`、`0x4df64c=16`（自洽 3200）。
  - `/tmp/mmode`、`/tmp/p2-lens-dial`、`/tmp/nx300_mmode_backup.txt`、`/tmp/fw-mode-lock.new` 均已不存在（tmpfs 被重启清空）→ **无 `/tmp` 残留需要清理**。
  - X11：keycodes 67..76 = `F1..F10`；`_NX300M_MODE_DIAL_ORIGINAL_V1` not found（未再锁定，符合 `fw-mode-lock=0`）。
  - 端口：`80 / 8081 / 8082 / 21 / 23` LISTEN；`:8781` 未监听（A/B 期间有）；`/tmp` 中未见 `nx300m-mfw`、`nx300-lut-engine.log` 等。

### 4.3 `/mnt/mmc` exFAT 读取异常（重启后）

- `mount`：`/dev/mmcblk0 on /mnt/mmc type exfat (rw,...)` 已挂载；`df` 14.8G / 6.5G used。
- `ls /mnt/mmc` 对大量既有条目报 `No such file or directory`（如 `nx300m-mod`、`nx300m-lens-release`、`nx300m-lens-debug`、`wifi-guard.log`、`autoexec.sh.bak-*` 等）；`autoexec.sh`（2129 B）与 `nx-t-ui2` 可访问；`.state` 内 A/B 阶段已见 `fw-mode-lock` 等 11 个重复目录项（同 inode 264）。
- `dmesg`：`FAT_cache_get: buf_bh is null`、`buf_cache_get: buf_bh is null`、`convert_uni_to_ch: fail to use nls` 大量重复；`grep panic/watchdog/reset` 未见内核 panic 字样。
- 未执行任何 fsck/修复/删除/重挂载；`nx300m-mod` 与 `nx300m-lens-release`（含本轮 P2 脚本/`.state/fw-mode-lock` 备份）在该窗口不可访问。

## 5. C 结论与建议

- `--peek --confirm`：通过（主线程阻塞在 libc `select()`，栈/寄存器正常，pid=265/starttime=2101/mode=9）。
- `--iso 1600 --confirm`：**失败/异常**。attach 后卡住超过 90s（工具 3s 看门狗未触发或未输出），未见任何写入/调用回显；随后相机重启；重启后 ISO 等全部回到写前基线（3200 / 6 / 16 / pref 6 / 16），**无 ISO 1600 成功读回**，故未执行 `--rollback --confirm`。
- 相机当前在线、HTTP/telnet 可读、M 档 ISO 3200 1/60 F3.5、电量 1510（battery_level 4）；但 SD `/mnt/mmc` 存在 exFAT 目录损坏、`:8781` 未监听，须先断电处理 SD。
- 下一步（需用户操作/批准）：
  1. 断电，将 SD 卡插到 PC 备份并运行 exFAT 检查修复（`chkdsk`），恢复 `nx300m-mod`、`nx300m-lens-release`、`.state/fw-mode-lock`（应保持 `0`，备份 `fw-mode-lock.bak-20261219` 为 `1`）。
  2. 查清本次 `mmode_inject` attach 后卡死与重启原因（检查 `ctx_attach`/watchdog 代码路径与 UI 线程被停时的系统看门狗行为），修复/加保护并在本文档评审后再考虑重试；在原因明确前不要再次执行任何 M 档注入。
