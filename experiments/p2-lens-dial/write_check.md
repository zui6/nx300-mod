# NX300 P2 上机记录：手动镜头「无镜头释放」+ 模式拨盘解锁 + fw-mode-lock

- 日期：2026-12-19（Asia/Shanghai）
- 范围：仅相机 `/tmp/p2-lens-dial`、SD 新目录 `/mnt/mmc/nx300m-lens-release/`、`/mnt/mmc/nx300m-mod/.state/fw-mode-lock`（用户已授权）。未改系统分区、`autoexec.sh`、仓库；未 `prefman save`；未拍照；未用 `st key`；未占用/并发访问 `:8081`。
- 结论：**A（手动镜头）与 B（拨盘解锁 + fw-mode-lock=0）均按预期完成并读回验证**。随后 C 阶段相机异常重启，`/mnt/mmc` 出现 exFAT 目录损坏，详见 §3 与 `..\m-mode-write-draft\write_check.md`。

## 0. 上机前基线（只读）

- uptime `513.24s`；sysfs `mode=9`（M）；电量 sysfs `1530`；`/tmp/p2-lens-dial`、`/tmp/mmode`、`/tmp/p2probe`、`/mnt/mmc/nx300m-lens-release` 均不存在；`.state/fw-mode-lock=1`。
- `prefman get 1 0x30c l` = `0 (0x00000000)`；`0x64` = `6`；`0x6c` = `16`。
- `/api/v1/params`：`iso=3200, iso_max=3200, shutter_num=1, shutter_den=60, aperture10=35, tv16=96, av16=58, quality=0(超精细)`；`camera/status.mode="M"`、`battery_level=4`。
- LISTEN：`80 / 23 / 8081 / 8082 / 8781`（另有 21）。

## 1. A. 手动镜头单步（低风险）

### 1.1 上传与校验

- 用 `tools/pipe.py deploy`（本机 8098 HTTP → 相机 wget，逐个串行）上传 6 个文件到 `/tmp/p2-lens-dial/`；注意本机 Git Bash 需 `MSYS_NO_PATHCONV=1`，否则 `/tmp` 会被转成 Windows 路径（首次尝试因路径转换失败，相机端未落任何文件，已用 `ls` 确认无 `/C:`、无 `/tmp/p2-lens-dial`）。
- 相机侧 `cd /tmp/p2-lens-dial && md5sum -c MD5SUMS`：`manual_lens_release.sh`、`probe_p2_readonly.sh`、`mode_dial_ctl.sh`、`rollback_p2.sh`、`deploy_p2.sh` 全部 `OK`；`MD5SUMS` md5 `fdbccb964a115c6a331d287c4dad7c19`。
- 本机 8098：部署后无 LISTEN（仅 TIME_WAIT），HTTP 已停止。

### 1.2 只读 probe（`probe_p2_readonly.sh`）

- 版本 `1.45 / NX300 / SR1_F1412081`；内核 `3.5.0+ armv7l`；`uptime 601.99s`；sysfs `mode=9`。
- `prefman`/`libprefman.so` md5 `aa445514f21db7a26e8ac007fae238c9` / `6476b906050bb5a79a9e902d4ef66b1e`。
- `timeout_style=-t (old BusyBox style)`；`offset_0x30c_name=OK (APPPREF_B_ENABLE_NO_LENS_RELEASE, size 4)`；`prefman get 1 0x30c l` = `0 (0x00000000)`。
- `/mnt/mmc/nx300m-lens-release: absent`；`/mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm` 68616 B，md5 `0150194061e63fd1d13b3b5be5ec4bda`；`.state/fw-mode-lock=1`；`/var/run/nx300m-mode-dial-x11.lock` 0 字节（21:13）。
- X11：`xmodmap` keycodes 67..76 全空；root 属性 `_NX300M_MODE_DIAL_ORIGINAL_V1` 存在（magic `0x4E584431`, version 6, 65470..65479 = F1..F10）；helper `status` 输出 `1`、rc=0（与既有只读记录一致：当时已是 locked）。

### 1.3 部署到 SD 新目录（`deploy_p2.sh`）

- 先在 `/tmp` 再次 `md5sum -c MD5SUMS` 全 OK，再逐个 `installed` 到 `/mnt/mmc/nx300m-lens-release/`（新目录，无覆盖）：
  - `manual_lens_release.sh` `f0ba6f2ad9823c91c66e60e9d4ac78f1`
  - `probe_p2_readonly.sh` `bc24d5306528be523f9500c47d87c88d`
  - `mode_dial_ctl.sh` `a3a13aa92fe479131f036805b95bcc60`
  - `rollback_p2.sh` `e3a6da3a9054a1c5c6456cfc571a21fe`
  - `deploy_p2.sh` `f7709beab3143addbf1b6bab04dfed28`
  - `MD5SUMS` `fdbccb964a115c6a331d287c4dad7c19`
- 末尾 `sync` 与 `ls -l` 正常。

### 1.4 status → enable → 复核 → disable → 复核

| 步骤 | 命令 | 实测输出 |
|---|---|---|
| status | `sh /mnt/mmc/nx300m-lens-release/manual_lens_release.sh status` | `no_lens_release=0`；`prefman get 1 0x30c l` = `0 (0x00000000)` |
| enable | `... manual_lens_release.sh enable` | `no_lens_release=1 previous=0 readback=verified` |
| enable 复核 | `prefman get 1 0x30c l` | `value = 1 (0x00000001)` |
| enable 时相机状态 | 只读 HTTP/telnet | sysfs `mode=9`；uptime `622.92s`（连续）；`/api/v1/camera/status.mode="M"`、`battery_level=4`；`/api/v1/params` 仍 `iso=3200 / 1/60 / F3.5 / tv16=96 / av16=58`；`:8082/api/v1/liveview/ui_rgb` HTTP 200（22037 B）；`8781/80/8081/8082/23` 均 LISTEN。未拍照。 |
| disable | `... manual_lens_release.sh disable` | `no_lens_release=0 previous=1 readback=verified` |
| disable 复核 | `prefman get 1 0x30c l`、`status` | `value = 0 (0x00000000)`；`no_lens_release=0` |
| 收尾只读 | sysfs / uptime | `mode=9`；uptime `636.03s`（连续） |

- 结论：`0x30c` 写 1→回读 1→写回 0→回读 0 全部成功；**关机前为 0**。未调用 `prefman save`。

## 2. B. 解除模式拨盘锁（用户已授权）

### 2.1 status → off 验证

| 步骤 | 实测 |
|---|---|
| off 前 `mode_dial_ctl.sh status` | `helper_rc=0`，helper 输出 `1`；`xmodmap` keycodes 67..76 为空；`xprop` 属性 `_NX300M_MODE_DIAL_ORIGINAL_V1(CARDINAL) = 1314407473, 6, 65470..65479...` 存在 |
| `mode_dial_ctl.sh off`（DISPLAY=:0） | `helper_rc=0`，helper 输出 `0`；after `xmodmap`: `keycode 67 = F1 NoSymbol F1` … `keycode 76 = F10 NoSymbol F10`；`xprop`: `_NX300M_MODE_DIAL_ORIGINAL_V1:  not found.` |
| 复核 helper `status` | `0`，`rc=0` |
| 复核 `xmodmap -pke` 67..76 | `F1..F10`（`keycode 67 = F1 NoSymbol F1` … `76 = F10 NoSymbol F10`） |
| 复核 root 属性 | `_NX300M_MODE_DIAL_ORIGINAL_V1:  not found.` |
| 锁文件/进程 | `/var/run/nx300m-mode-dial-x11.lock` 仍为旧 0 字节文件（21:13）；`ps | grep -i mode_dial` 无匹配（`ps_grep_rc=1`），无活跃 helper 进程持有 flock |
| 相机状态 | sysfs `mode=9`；uptime `655.61s`（连续） |

### 2.2 `.state/fw-mode-lock` 备份与改写

- 现场观察：`/mnt/mmc/nx300m-mod/.state` 目录列出 59 项，其中 `fw-mode-lock` 有 **11 个同名目录项但全部指向同一 inode 264**（`ls -li` 均相同；exFAT 目录项异常，属于本机既有现象，不是本轮新建）。文件名解析唯一，`cat`/`wc` 正常。
- 原内容：2 字节 `"1\n"`，md5 `b026324c6904b2a9cb4b88d6d61c81d1`，inode 264，`Nov 21 22:59`（确认原值为 `1`）。
- 备份：`cp -p .../fw-mode-lock .../fw-mode-lock.bak-20261219 && sync` → 新 inode 1432，2 字节 `"1\n"`，md5 `b026324c6904b2a9cb4b88d6d61c81d1`（与原件一致）；原 `.bak-20261219` 不存在，无需另加后缀。
- 写入：`printf '0\n' > /tmp/fw-mode-lock.new`（2 字节，md5 `897316929176464ebc9ad085f31e7284`）→ `cp /tmp/fw-mode-lock.new /mnt/mmc/nx300m-mod/.state/fw-mode-lock && sync`（`write_rc=0`）；随后删除 `/tmp/fw-mode-lock.new`。
- 两次复核（间隔 1s + sync）：
  - READ1：inode 1433，2 字节，`cat` = `0`，md5 `897316929176464ebc9ad085f31e7284`
  - READ2：inode 1433，2 字节，`cat` = `0`，md5 `897316929176464ebc9ad085f31e7284`
  - 备份文件：`"1\n"`，md5 `b026324c6904b2a9cb4b88d6d61c81d1`（未被改动）
- 复核相机：`/api/v1/params` 仍 `iso=3200 / 1/60 / F3.5 / tv16=96 / av16=58`；`camera/status.mode="M"`；sysfs `mode=9`；uptime `702.82s`（连续）；电量 `1530`；端口 `8781/80/8081/8082/23` LISTEN；helper `status` = `0`、属性 not found。

## 3. C 阶段异常对 A/B 之后环境的影响（重要）

- C 阶段执行 `mmode_inject.arm --iso 1600 --confirm` 时，相机在输出 `# attached tid=265 ...` 后无响应 90s，随后**相机重启**（`/proc/uptime` 从 A/B 时的 702.82s 变为 131.84s，`/tmp` 全部清空）。详见 `D:\nx300work\out\m-mode-write-draft\write_check.md`。
- 重启后 `/mnt/mmc`（exFAT）出现目录读取异常（`dmesg` 多次 `FAT_cache_get: buf_bh is null` / `buf_cache_get: buf_bh is null` / `convert_uni_to_ch`）：`/mnt/mmc/nx300m-mod` 与 `/mnt/mmc/nx300m-lens-release`（含本轮部署的 P2 脚本与 `.state/fw-mode-lock`、`.bak-20261219`）以及很多原有条目 `ls` 报 `No such file or directory`；`autoexec.sh`（2129 B）与 `nx-t-ui2` 仍可见。未做任何 fsck/修复/删除，等待用户断电后处理。
- 重启后 RAM 偏好已回到基线：`prefman get 1 0x30c l` = `0`、`0x64` = `6`、`0x6c` = `16`、`0x08` = `58`、`0x10` = `96`、`0x18` = `15`；`/api/v1/params` 仍 M 档 ISO 3200 / 1/60 / F3.5；X keymap 67..76 = F1..F10（无 root 属性）；`/tmp/p2-lens-dial`、`/tmp/mmode`、`/tmp/nx300_mmode_backup.txt` 已随重启消失。
- 重启后端口：`80 / 8081 / 8082 / 21 / 23` LISTEN；`:8781` 未见 LISTEN（原先有，疑与 SD 读取异常/启动项未完整加载有关）。`/tmp` 下未见 `nx300m-mfw`、`nx300-lut-engine.log` 等。

## 4. 下一步建议

1. **先断电**，把 SD 卡插到 PC 上备份并用系统工具检查/修复 exFAT（`chkdsk`）；此前已观察到 `.state` 同名目录项重复，建议修复后重新核对 `/mnt/mmc/nx300m-mod/.state/fw-mode-lock` 与 `fw-mode-lock.bak-20261219`；不要继续在异常 SD 上写入。
2. 恢复 SD 后复核：`fw-mode-lock` 应为 `0`（重启不再自动锁拨盘）；若目录项损坏导致文件不可用，可用备份恢复为 `1` 或重新写入。确认 `nx300m-mod`、`nx300m-lens-release`、`:8781` 服务恢复正常。
3. C 阶段（M 档写入）在相机与 SD 状态稳定、用户重新批准后再评估；本次 `mmode_inject --iso 1600 --confirm` 在 attach 后卡死并伴随重启，原因待查（工具 3s 看门狗未生效/未输出、UI 线程被停或系统看门狗复位），在未查明前不要重复执行。
