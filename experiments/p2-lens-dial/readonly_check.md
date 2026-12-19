# NX300 P2（手动镜头无镜头释放 + 模式拨盘 X11）：只读上机检查记录

- 日期：2026-12-19（相机重启后；探针运行时 uptime 284.13s，收尾复核 295.86→309.32s）
- 性质：**纯只读**。仅把 `probe_p2_readonly.sh` 上传到 `/tmp/p2probe/` 执行（`prefman get`/`info`、`xmodmap`、`xprop`、`mode_dial_x11.arm status`），未执行 `prefman set/save`、未 enable/disable、未执行 `mode_dial_x11.arm on/off`、未改 SD/`.state`/`autoexec.sh`、未按键/拍照/占 `:8081`；未提交 git。
- 脚本来源：`D:\nx300work\out\p2-lens-dial-draft\probe_p2_readonly.sh`，md5 `bc24d5306528be523f9500c47d87c88d`（本机=相机一致，pipe.py 上传校验通过）。

## 1. 原始输出要点

```
== identity ==
1.45
NX300
SR1_F1412081
NX300_DSP_X_SR1_F1412081
Linux nx300 3.5.0+ #1 PREEMPT Mon Dec 8 17:01:49 KST 2014 armv7l GNU/Linux
uptime: 284.13 37.12
dial mode sysfs: 9
== prefman files ==
-rwxr-xr-x 16480 /usr/bin/prefman
-rw-r--r-- 5376176 /usr/lib/libprefman.so
aa445514f21db7a26e8ac007fae238c9  /usr/bin/prefman
6476b906050bb5a79a9e902d4ef66b1e  /usr/lib/libprefman.so
== timeout syntax probe ==
timeout_style=-t (old BusyBox style)
== prefman info 1 ==
 0x00000308    0004    APPPREF_B_DISABLE_MOVIE_REC_LIMIT
 0x0000030c    0004    APPPREF_B_ENABLE_NO_LENS_RELEASE
 0x00000310    0004    APPPREF_B_ENABLE_INT_ERROR_POWER_OFF
 0x00000314    0004    APPPREF_B_DISABLE_WATCH_DOG
== preferred offset name check ==
offset_0x30c_name=OK (APPPREF_B_ENABLE_NO_LENS_RELEASE, size 4)
== prefman get 1 0x30c l ==
[application] in memory:
 value = 0 (0x00000000)
== SD / tmpfs paths ==
/mnt/mmc/nx300m-lens-release: absent (expected before deploy)
... /mnt/mmc/nx300m-mod/bin/ 中 mode_dial_x11.arm: -rwxr-xr-x 68616 Nov 21 22:42
0150194061e63fd1d13b3b5be5ec4bda  /mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm
-rwxr-xr-x 963 /mnt/mmc/nx300m-mod/mode-dial-restore.sh
/mnt/mmc/nx300m-mod/.state 存在（含 fw-mode-lock 等）
fw-mode-lock=1
-rw------- 1 root root 0 Dec 19 21:13 /var/run/nx300m-mode-dial-x11.lock
/var/run/nx300m-firmware-mod-ready: No such file or directory
-r-x------ 1 root root 69944 Dec 19 21:12 /tmp/nx300m-mfw/runtime/bin/manual-lens-probe.arm
== X11 read-only map (DISPLAY=:0) ==
srwxrwxrwx /tmp/.X11-unix/X0
-- xmodmap -pke keycodes 67..76 --
keycode  67 =
keycode  68 =
keycode  69 =
keycode  70 =
keycode  71 =
keycode  72 =
keycode  73 =
keycode  74 =
keycode  75 =
keycode  76 =
-- root property _NX300M_MODE_DIAL_ORIGINAL_V1 --
_NX300M_MODE_DIAL_ORIGINAL_V1(CARDINAL) = 1314407473, 6, 65470, 0, 65470, 0, 0, 0, 65471, 0, 65471, 0, 0, 0, 65472, 0, 65472, 0, 0, 0, 65473, 0, 65473, 0, 0, 0, 65474, 0, 65474, 0, 0, 0, 65475, 0, 65475, 0, 0, 0, 65476, 0, 65476, 0, 0, 0, 65477, 0, 65477, 0, 0, 0, 65478, 0, 65478, 0, 0, 0, 65479, 0, 65479, 0, 0, 0
== mode_dial_x11.arm status ==
(read-only X mapping query; creates /var/run/nx300m-mode-dial-x11.lock only if absent)
1
mode_dial_status_rc=0
```

## 2. 逐项核对表

| 检查项 | 预期/通过条件（README §3.2） | 实测 | 结论 |
|---|---|---|---|
| `/etc/version.info` | `1.45` / `NX300` | `1.45` / `NX300` / `SR1_F1412081` | 通过 |
| 内核 / 拨盘 sysfs | — / `9`（M） | Linux 3.5.0+ armv7l；`mode=9` | 通过（M 档） |
| `/usr/bin/prefman`、`libprefman.so` | 记录现场 md5 | `aa445514f21db7a26e8ac007fae238c9` / `6476b906050bb5a79a9e902d4ef66b1e` | 与参考一致 |
| `timeout` 风格 | `-t` / positional / none | `timeout_style=-t (old BusyBox style)` | 通过（`timeout -t` 可用） |
| `prefman info 1` 的 0x30c 行 | `0x0000030c 0004 APPPREF_B_ENABLE_NO_LENS_RELEASE` → `offset_0x30c_name=OK` | 输出 `0x0000030c    0004    APPPREF_B_ENABLE_NO_LENS_RELEASE`；`offset_0x30c_name=OK` | **通过** |
| `prefman get 1 0x30c l` 初始值 | `value = 0 (0x00000000)` | `value = 0 (0x00000000)` | **通过（初始 0）** |
| `/mnt/mmc/nx300m-lens-release` | 首次 `absent` | `absent` | 通过 |
| `bin/mode_dial_x11.arm` | 存在、非符号链接、可执行、68,616 B、md5 前缀 `01501940…` | 68,616 B、`-rwxr-xr-x`、md5 `0150194061e63fd1d13b3b5be5ec4bda` | 通过 |
| `.state/fw-mode-lock` | `absent`（记录实际；若存在且为 1 记录，P2 不改） | **`fw-mode-lock=1`**（文件存在） | **记录：非 absent，值为 1** |
| `/var/run/nx300m-mode-dial-x11.lock` | 记录（0 字节存在；不代表 on） | `-rw------- root root 0 Dec 19 21:13` | 存在（0 字节；时间接近开机，见 §3） |
| `/var/run/nx300m-firmware-mod-ready` | 记录 | 不存在 | 记录 |
| `/tmp/nx300m-mfw/runtime/bin/manual-lens-probe.arm` | 可选只读 ls，不执行 | 存在（69944 B，`-r-x------`，Dec 19 21:12） | 记录（未执行） |
| X11 socket | 记录 | `/tmp/.X11-unix/X0` 存在 | 通过 |
| `xmodmap -pke` keycodes 67..76 | 记录原厂输出（期望 F1..F10） | **全部为空**（`keycode 67 =` … `keycode 76 =`，无 keysym） | **非原厂态**：当前为已锁定映射（见 §3）；root 属性保存的原映射为 65470..65479 = F1..F10 |
| `xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1` | 正常应 `not found` | **存在**：CARDINAL `1314407473 (0x4E584431), 6, 65470..65479…`（即 F1..F10 原映射已保存） | **非原厂态**：属性存在，说明锁已应用 |
| helper `status` | 理想 `stdout 0`、rc=0；`1`=已锁记录 | **stdout `1`**、`mode_dial_status_rc=0` | **当前处于“已锁（locked with saved original）”状态** |
| `manual-lens-probe.arm` 缺失 | 可选，忽略 | 存在但未运行（NX300M 1.15 绑定，非判据） | 通过 |

## 3. 异常/关键发现：模式拨盘 X11 锁**当前已生效**

三项只读证据互相印证当前是 **locked（不是 stock 0）** 状态：

1. `mode_dial_x11.arm status` → stdout `1`（README：`1` = locked with saved original）、rc=0；
2. `xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1` 存在且合法：magic `1314407473 = 0x4E584431`、版本 `6`，随后每键 6 列数据中 `65470..65479`（`0xFFBE..0xFFC8` = XK_F1..XK_F10）成对出现在第 0/2 列 —— 即保存的原厂映射是 keycode 67..76 = F1..F10；
3. 当前 `xmodmap -pke` 的 keycode 67..76 全为 `NoSymbol`（空），符合 `on` 后的映射。

来源判断（只读推断，未验证）：SD 上 `/mnt/mmc/nx300m-mod/.state/fw-mode-lock` 为 `1`，且 `/mnt/mmc/nx300m-mod/mode-dial-restore.sh` 存在；`/var/run/nx300m-mode-dial-x11.lock` 时间戳 `Dec 19 21:13` 与开机时间吻合。因此**开机时 `mode-dial-restore.sh` 很可能按 `fw-mode-lock=1` 自动调用了 `mode_dial_x11.arm on`**，把拨盘锁定恢复为开启。本轮未运行 on/off，未改 `.state`，未物理转拨盘（无按键/拍照）。

对 P2 计划的影响：
- README 要求 `status==0`（stock）才可安全执行 `on` 做对比测试；现在 `status==1`，**不能直接继续 `on`**（helper 的 `on` 也会因要求当前 `0` 而拒绝/rc=70）。
- 若要做受控的 on/off 试验，需先由用户决定如何处理启动自动锁：例如显式执行 `mode_dial_ctl.sh off`（把 X keymap 恢复为 F1..F10 并删除 root 属性，属于 X11 RAM 写入，非本轮授权），确认 `status=0`、`xmodmap` 恢复 F1..F10、`xprop` not found 后，再执行 `on` 验证“物理拨盘不变档”；或保留现状（已是锁生效，可直接让用户物理转拨盘观察 sysfs mode 是否不变，但这不是本轮只读范围）。
- 不要修改或删除 `.state/fw-mode-lock`（README 约束）；若执行 `off`，下次重启仍会因 `fw-mode-lock=1` 自动恢复锁定，这属于既有用户配置，需如实告知用户。

## 4. 手动镜头「无镜头释放」核对结论

- `prefman info 1` 名称/大小护栏通过：`0x0000030c 0004 APPPREF_B_ENABLE_NO_LENS_RELEASE`。
- 初始 `prefman get 1 0x30c l` = `0 (0x00000000)`，与 README 预期一致；`timeout -t` 可用；`prefman`/`libprefman.so` md5 与参考资料一致；`/mnt/mmc/nx300m-lens-release` 尚不存在。
- **前置条件全部满足**；本轮未写 0x30c，收尾复核仍为 0。

## 5. 清理与收尾

- 已删除相机 `/tmp/p2probe`；`ls -ld /tmp/p2probe` → `No such file or directory`；`/tmp/mmode*` 亦为空。
- 本机 8098 HTTP 已停止（无 LISTEN/无 http.server 进程）；未改 SD、系统分区、`autoexec.sh`；未提交 git。
- 收尾只读复核（uptime 309.32s）：拨盘 sysfs `9`，`prefman 0x30c=0`，`0x18=15`、`0x64=6`、`0x6c=16`（均未变）；`:8081/:8082/:8781/:80/:23` 均 LISTEN；`/api/v1/params` 仍 `iso=3200`、1/60、F3.5；`/api/v1/camera/status.mode="M"`。

## 6. 下一步建议

1. **P2 手动镜头（enable 可行性）**：只读门禁全部通过（名称 OK、初始 0、timeout `-t`、脚本/锁路径正常），可在用户批准后按 README §3.3–§3.4 开始：先 `deploy_p2.sh` 落 SD 新目录（不覆盖）→ `manual_lens_release.sh status` 确认 0 → `enable`（期望 `no_lens_release=1 previous=0 readback=verified`，`prefman get` = 1）→ 单次无镜头实拍验证 → **关机前必须 `disable` 并回读 0**（不调用 `prefman save`）。
2. **P2 模式拨盘**：**暂不要执行 `on`**（当前已锁，status=1；且开机自动锁来源指向 `fw-mode-lock=1`）。请用户先确认：是否需要先 `off` 回到 stock 再做 on/off 对比测试，以及是否接受“重启后仍会被 `fw-mode-lock=1` 自动锁回”的现状。未获确认前仅保持只读。
3. **M 档**：与 `probe_readonly.md` 结论一致，受控试写可在批准后从 `--peek --confirm` → `--iso 1600 --confirm` 开始（先备份/回读/可回滚）。
