# NX300（固件 1.45）P2 离线草稿：手动镜头「无镜头释放」+ 模式拨盘 X11 锁定

- 状态：**纯离线准备稿**。本任务**未连接相机、未 telnet/HTTP 访问相机、未写相机、未编译（本地/构建机均未编译）、未改仓库、未提交 git**。
- 对应用户约束：相机刚连续卡死两次，暂停一切相机按键/写入；本目录全部命令均为**待充电、待批准后**的上机计划。
- 盘点依据：`D:\nx300work\out\nx300-porting-backlog.md`（P2 项、SD 快照、电量 1 等）；离线静态核对依据：本地 NX300 1.45 rootfs 解包 `D:\nx300work\camroot`（`etc/version.info` = `1.45` / `NX300`，2026-12-18 `camdump` 解包）与上游 `D:\nx300work\nx300m-mod`（`7a82f91`）。
- **本地没有相机 SD 备份**：`camroot` 是机内 rootfs 解包，不是 SD。SD 上的 `mode_dial_x11.arm`、`manual-lens-probe.arm`、`/var/run` 状态仅依据盘点快照，上机时用只读命令再确认。

---

## 1. 上游位置与兼容性核对

### 1.1 手动镜头（无镜头释放）

| 项 | 上游位置 / 事实 | NX300 1.45 核对结论 |
|---|---|---|
| 脚本 | `D:\nx300work\nx300m-mod\mod\deployment\manual_lens_release.sh`（同 `nx300-mod\upstream\nx300m-mod\...`；2,016 B 纯 sh） | 机制可直接用，已做适配版：`manual_lens_release.sh` |
| 文档 | `nx300m-mod\docs\MANUAL_LENSES.md`：读写原厂偏好 `APPPREF_B_ENABLE_NO_LENS_RELEASE`；NX300M M/S 档实拍验证；只改共享偏好，不碰镜头型号/校准/快门算法 | NX300 实拍尚未验证，只做只读静态确认 |
| prefman 路径/语法 | 硬编码 `/usr/bin/prefman`；`get 1 0x30c l` / `set 1 0x30c l 0|1`；`l` = long（4 字节） | **一致**：NX300 rootfs 存在 `/usr/bin/prefman`（16,480 B），其字符串含 `get [ID] [offset] [type]`、`set [ID] [offset] [type] [value]`、`b: byte / s: short / l: long`；`camroot/etc/version.info` 为 `1.45` / `NX300` |
| 偏移/名称/大小 | NX300M：`0x30c` = `APPPREF_B_ENABLE_NO_LENS_RELEASE` | **一致**：`camroot/usr/lib/libprefman.so`（5,376,176 B，md5 `6476b906050bb5a79a9e902d4ef66b1e`）内嵌元数据表为 `name[80] + offset(u32) + size(u32)`；解析结果 `APPPREF_B_ENABLE_NO_LENS_RELEASE` `offset=0x30c` `size=4`。同方法反查已实测字段：`APPPREF_FNO_INDEX=0x08`、`APPPREF_SHUTTER_SPEED_INDEX=0x10`、`APPPREF_EVC=0x18`、`APPPREF_ISO_PAS=0x64`、`APPPREF_ISO_PAS_1_3=0x6c`、`APPPREF_IFN_EV=0x248`、`APPPREF_VAR_EVC=0x448`，与 2026-12-19 `m-mode-draft/readonly_check.md` 的 `prefman info/get` 实测完全吻合（解析方法已交叉验证）。<br>邻近项：`0x2f8 APPPREF_I_OFF_TEMPERATURE`、`0x2fc APPPREF_B_DISABLE_CHINESE_LANGUAGE`、`0x300 APPPREF_B_DISABLE_DISPLAY_SAVE`、`0x304 APPPREF_B_DISABLE_POWER_SAVE`、`0x308 APPPREF_B_DISABLE_MOVIE_REC_LIMIT`、**`0x30c APPPREF_B_ENABLE_NO_LENS_RELEASE`**、`0x310 APPPREF_B_ENABLE_INT_ERROR_POWER_OFF`、`0x314 APPPREF_B_DISABLE_WATCH_DOG`、`0x318 APPPREF_UI_CAPTURE_RELEASE_COUNT` |
| 输出格式/解析 | 上游 `read_value` 用 sed 匹配 `value = 0 (0x0)` / `value = 1 (0x1)` | NX300 `libprefman` 的 long 格式为 ` value = %d (0x%08x) `（`readonly_check.md` 实测 `value = 58 (0x0000003a)`）；上游正则对 `0x00000000` / `0x00000001` **仍匹配**（本地 sed 已验证输出 `0`/`1`）。`prefman info 1` 行格式为 ` 0x%08x    %04d    %s ` → 期望行 ` 0x0000030c    0004    APPPREF_B_ENABLE_NO_LENS_RELEASE ` |
| 相机名/品牌/环境变量依赖 | 上游脚本**无**相机名/品牌/`NX300M` 环境变量/专用路径判断（只注释写 NX300M 1.15） | 无需去品牌化；但上游硬编码 `timeout -t 3` 与注释，需适配（见下） |
| 关机落盘 | `prefman set` 只改共享内存；但 NX300 rootfs `/usr/bin/prefman.sh --stop` 内容为 `/usr/bin/prefman save; sync; /usr/bin/prefman deinit` | **测后必须先 `disable` 并回读 0，再关机/重启**；不要依赖“重启自动恢复” |

**适配版相对上游的改动**（`manual_lens_release.sh`）：
1. 注释改为 NX300 1.45，并记录 `libprefman.so` 元数据核对结果。
2. `timeout` 运行时探测：NX300 为 BusyBox v1.20.2（`camroot/bin/busybox`，916,748 B），`/usr/bin/timeout` 符号链接存在；脚本先试 `timeout -t 1 true`（旧 BusyBox 风格），再试 `timeout 1 true`（新风格），都不行则不带 timeout 直接调用；选中的风格用于 `get/set/info`（3 s）。未在本地/相机实际执行 BusyBox `timeout`，由首轮只读 `probe_p2_readonly.sh` 报告实际风格。
3. **新增写前护栏 `confirm_pref_name`**：任何 `status/enable/disable` 先跑 `prefman info 1`，要求出现 `0x0000030c  0004  APPPREF_B_ENABLE_NO_LENS_RELEASE`，否则退出 70 且不写。注意不能复用 `run_prefman` 的 fail/error 文本过滤，因为 info 全表含 `APPPREF_AF_FAILED_RELEASE_ENABLE`。
4. 其余语义与上游一致：先读 `before`；同值不写；`set` 后强制回读校验；`status` 只读；永不调用 `prefman save`。

**预期读回（待上机确认）**：
- 初始 `status`：`no_lens_release=0`（若为 1 先记录，勿盲目 disable；回滚脚本可传原始值）。
- 原始 `prefman get 1 0x30c l`：`[application] in memory:` + 空行 + ` value = 0 (0x00000000) `（或 1 时 `0x00000001`）。
- `enable`：`no_lens_release=1 previous=0 readback=verified`；随后 `prefman get` 应为 `value = 1 (0x00000001)`。
- `disable`：`no_lens_release=0 previous=1 readback=verified`；随后 `prefman get` 应为 `value = 0 (0x00000000)`。
- 若出现 `invalid no-lens preference response:`、`readback differs`、exit 69/70 → 停止，不改别的字段，不调用 `prefman save`。

**`manual-lens-probe.arm` 说明（仅基于盘点报告，未运行）**：
- 盘点快照：`/mnt/mmc/nx300m-mod/bin/` 只列出 `lut_engine.arm`、`mode_dial_x11.arm`、`nx-remote-controller.arm`、`nxui.arm`；`manual-lens-probe.arm` 只记录在 tmpfs `/tmp/nx300m-mfw/runtime/bin/`（重启即失），**SD 持久目录是否也有需只读 `ls` 确认**。
- 源码 `nx300m-mod/runtime/manual_lens_probe.c` 会核验可执行文件头与 NX300M 1.15 stock 字节（`manual_lens_probe_stock.h`），并 O_RDONLY 读 `/proc/PID/mem`；在 NX300 上预计 `ok:false / executable_header_mismatch`，**不能作为 NX300 前置判据**，也不作为本项依赖。本方案前置只读核对用：`prefman info 1` 的 0x30c 行、`prefman get 1 0x30c l`、`md5sum /usr/bin/prefman /usr/lib/libprefman.so`、`ls` 上述探针路径。

### 1.2 模式拨盘锁定 X11 方案

| 项 | 上游位置 / 事实 | NX300 核对 |
|---|---|---|
| 源码 | `nx300m-mod\mod\metol\mode_dial_x11.c` + `mode_dial_x11.h`（同 `nx300-mod\upstream\nx300m-mod`；`nx300-mod` 无独立副本） | 已通读；未编译 |
| 启动恢复脚本 | `nx300m-mod\mod\deployment\mode-dial-restore.sh`：默认 `NX300M_MOD_ROOT=/mnt/mmc/nx300m-mod`，读 `$data/.state/fw-mode-lock`（`0`→`off`、`1`→`on`、无文件→`status`），最多 5 次调用 `bin/mode_dial_x11.arm` | 若 SD 存在 `.state/fw-mode-lock=1` 且 `mfw/services.sh` 调用 restore，开机可能自动锁；P2 只读检查，**不写 `.state/fw-mode-lock`** |
| 面板入口 | `mod/deployment/mfw/panel-actions.sh` `fw-mode-lock-on/off`：若 `bin/mode_dial_x11.arm` 可执行则直接调用 `on/off` 并写 `.state/fw-mode-lock`；`mod/metol/nxui_feature_pages.h` 会 `nx_mode_dial_status(display)` 并把 `<0` 视为未就绪 | **P2 不走面板**，只用 CLI，避免写持久偏好 |
| SD 现有二进制 | `/mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm`（盘点：68,616 B，md5 `01501940...` 仅前缀，上游预编译） | 不复制、不覆盖；由 `mode_dial_ctl.sh` 直接调用；上机先 `ls -l` + `md5sum` 确认存在和长度 |
| 运行机制 | 仅 X11：`open("/var/run/nx300m-mode-dial-x11.lock", O_RDONLY\|O_CREAT\|O_NOFOLLOW, 0600)` + `flock(LOCK_EX\|LOCK_NB)`（忙→exit 75）；`XOpenDisplay(NULL)`（需 `DISPLAY=:0`，失败 exit 69）；`alarm(3)`（超时 exit 124）。<br>`status`：读 keycodes **67..76**（10 个拨盘位置）第一列 symbols；全为 `XK_F1..XK_F10` → 输出 `0`（stock）；全 `NoSymbol` 且 root 属性 `_NX300M_MODE_DIAL_ORIGINAL_V1`（magic `0x4e584431`）合法 → 输出 `1`（locked）；否则 rc=70/无 stdout。<br>`on`：要求当前 `0`；把原映射写入 root 属性后 `XChangeKeyboardMapping(67, columns, NoSymbol×10)`，再校验状态=1；失败回写原映射、保留属性，rc=70。<br>`off`：要求属性合法；恢复原映射并逐列比对相等，再 `XDeleteProperty`，输出 `0`；失败回滚为请求前映射，rc=70。 | 不写相机内存/AE/固件、不抓键；仅 X server keymap + root 属性（都在 RAM）。NX300 rootfs 有 `libX11.so.6.3.0`（1,131,708 B）、`libc-2.13.so`、`xmodmap`、`xprop`、`xev`；`/etc/init.d/rcS` 与 `/etc/profile` 导出 `DISPLAY=:0`。<br>预编译二进制能否在 NX300 运行、NX300 原厂键码是否同为 67..76=F1..F10、固件是否真的经由 X keymap 读拨盘 → **全部待 `status` + `xmodmap -pke` 只读确认** |

**锁文件说明**：盘点时 `/var/run/nx300m-mode-dial-x11.lock` 已存在（0 字节）。该文件只是 `flock` 互斥用的普通文件，**任何一次 helper 调用（包括只读 `status`）都会创建它**；`nxui` 面板查询也可能触发。0 字节 = 正常，不代表 `on` 状态；真实状态看 `status` 输出、`xmodmap -pke` 和 `xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1`。

**NX300 键码差异风险与只读确认方法**：
1. `DISPLAY=:0 xmodmap -pke | grep -E '^keycode +(6[7-9]|7[0-6]) '`：记录原厂 keycodes 67..76 的 symbols 是否 `F1..F10`（或其它）。
2. `DISPLAY=:0 xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1`：确认无残留属性（正常应为 `not found`）。
3. `DISPLAY=:0 /mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm status; echo rc=$?`：`0` = stock 可测；`1` = 已锁（需查明来源，不直接继续 `on`）；rc 70 = 键码/符号与上游假设不符 → **放弃 X11 方案，不执行 `on`**；75 = 锁被占用（可能有面板/其它实例）；69 = X 连接失败。
4. `on` 后除 `xmodmap`/`xprop` 外，还要**物理转拨盘**并用只读 `cat /sys/devices/platform/d4keys-polled/mode` + OSD 验证模式是否真的不变（若仍变档，说明固件不经 X keymap 读拨盘，该方案对 NX300 无效，立即 `off`）。
5. 若需重编（仅当 SD 预编译无法运行时）：上游公开仓库**没有** `outputs/controls/mode-dial-x11/mode_dial_x11.arm` 的独立构建脚本（`tools/build_sd_bundle.py` 只引用该产物）。**本任务未编译**。远程构建机（`zui@192.168.1.119`，`/home/zui/nx300build/nxbuild.sh`，工具链 `/opt/nx300m-toolchain/usr/bin/arm-linux-gnueabi-gcc`）可参考 `tools/build_metol.py` 的 nxui 命令（`mod/metol/crt0_arm.S` + 相机 glibc 2.13/libX11）编译 `mod/metol/mode_dial_x11.c`，例如草稿（未验证）：
   ```sh
   tc=/opt/nx300m-toolchain/usr; rf=/opt/nx300m-lab/stock-1.15
   "$tc/bin/arm-linux-gnueabi-gcc" -B"$tc/lib/gcc-cross/arm-linux-gnueabi/14/" \
     -std=c99 -O2 -Wall -Wextra -I"$tc/include" -I mod/metol \
     -U_TIME_BITS -D_TIME_BITS=32 -U_FILE_OFFSET_BITS -D_FILE_OFFSET_BITS=32 \
     -march=armv7-a -mtune=cortex-a9 -mfpu=vfpv3-d16 -mfloat-abi=softfp \
     -fno-pic -no-pie -fno-stack-protector \
     -nostdlib -nostartfiles -Wl,-e,_start -Wl,--dynamic-linker=/lib/ld-linux.so.3 \
     -Wl,--allow-shlib-undefined -Wl,-rpath-link,"$rf/usr/lib" -Wl,-rpath-link,"$rf/lib" \
     mod/metol/mode_dial_x11.c mod/metol/crt0_arm.S \
     "$rf/usr/lib/libX11.so.6" "$rf/lib/libc-2.13.so" -lgcc -o mode_dial_x11.arm
   ```
   该命令需在构建机核实头文件/链接选项后才可产出；优先用 SD 现有二进制只读试探。

---

## 2. 本目录产物

| 文件 | 用途 | 运行位置 | md5 |
|---|---|---|---|
| `manual_lens_release.sh` | NX300 适配版 status/enable/disable（prefman `0x30c`，读回校验，不 save） | 相机 | `f0ba6f2ad9823c91c66e60e9d4ac78f1` |
| `probe_p2_readonly.sh` | 只读探测：版本、prefman 文件/信息/0x30c 行、timeout 风格、路径、锁文件、xmodmap/xprop、helper status | 相机 | `bc24d5306528be523f9500c47d87c88d` |
| `mode_dial_ctl.sh` | 调 `mode_dial_x11.arm status/on/off` 并打印前后 keymap/property | 相机 | `a3a13aa92fe479131f036805b95bcc60` |
| `deploy_p2.sh` | 校验 `/tmp/p2-lens-dial/MD5SUMS` 后复制到 SD 新目录，拒绝覆盖不同内容 | 相机 | `f7709beab3143addbf1b6bab04dfed28` |
| `rollback_p2.sh` | 顺序回滚：拨盘 `off` → 无镜头偏好回原值；打印原始 `prefman get` | 相机 | `e3a6da3a9054a1c5c6456cfc571a21fe` |
| `MD5SUMS` | 上述 5 个脚本的 md5 清单（LF） | 上传/复制 | — |
| `README.md` | 本计划 | PC | — |

所有相机侧脚本均为 LF、BusyBox ash 兼容写法，仅用 `/bin/sh`、`grep`、`sed`、`md5sum`、`awk`、`ls`、`cat`、`cp`、`chmod`、`sync` 等 NX300 rootfs 已有工具。

---

## 3. 上机验证与回滚计划（待相机充电 + 用户批准后执行）

### 3.0 前置条件与边界

- **先充电/稳定供电**：盘点末电量低（后续只读记录曾见 `battery_level=4`，以现场为准）；电量不稳定时不写入、不启停服务、不占 `:8081`。
- 相机空闲、**M 档或 S 档**（无镜头释放上游在 M/S 验证）；测试期间不运行其他 P1/P3/ptrace/QView 实验，不在面板里点 `fw-mode-lock`。
- 不修改 `/mnt/mmc/autoexec.sh`、`/mnt/mmc/nx300m-mod/` 现有文件、`/mnt/mmc/remote/`、`/usr /lib /etc /bin`、NAND/bootloader；不提交 git；不调用 `prefman save/reset/deinit` 或 `prefman.sh --stop`。
- 目标新目录：`/mnt/mmc/nx300m-lens-release/`（默认；不改上游 `/mnt/mmc/nx300m-mod/`，也不碰 `nx300m-lens-debug/`）。临时目录：`/tmp/p2-lens-dial/`。
- 不改 `.state/fw-mode-lock`；拨盘只做 RAM 内 X keymap；手动镜头只做 RAM 共享偏好。

### 3.1 第 1 步：HTTP 传到 `/tmp`（PC 侧，仅写入相机 `/tmp`）

沿用仓库既有 `D:\nx300work\tools\pipe.py deploy`（本地起 8098 HTTP，相机 `wget` 到 `/tmp/pipe_*` 并比对 md5 后落到目标；只写 `/tmp` 或 `/mnt/mmc`）。**以下命令本轮未执行**：

```powershell
$D = "D:\nx300work\out\p2-lens-dial-draft"
foreach ($f in "manual_lens_release.sh","probe_p2_readonly.sh","mode_dial_ctl.sh","rollback_p2.sh","deploy_p2.sh","MD5SUMS") {
    python D:\nx300work\tools\pipe.py deploy --file "$D\$f" --dest "/tmp/p2-lens-dial/$f"
}
```

相机侧再核对一次（只读）：

```sh
ls -l /tmp/p2-lens-dial
( cd /tmp/p2-lens-dial && md5sum -c MD5SUMS )
```

> 说明：`pipe.py deploy` 每次只做单个文件 md5；`deploy_p2.sh` 落 SD 前会再整体校验 `MD5SUMS`，任何不一致即中止，SD 目标保持不动。

### 3.2 第 2 步：只读探测（不写任何偏好/不改映射/不复制到 SD）

```sh
sh /tmp/p2-lens-dial/probe_p2_readonly.sh
```

逐项检查并留档（**任何一项不符都不要进入写步骤**）：

| 检查 | 预期/通过条件 | 不符时处理 |
|---|---|---|
| `/etc/version.info` | `1.45` / `NX300` | 停止，记录版本 |
| `/usr/bin/prefman`、`/usr/lib/libprefman.so` | 存在；md5 参考 `aa445514f21db7a26e8ac007fae238c9` / `6476b906050bb5a79a9e902d4ef66b1e`（不同固件构建可能不同，记录现场值） | 记录；若 `prefman info` 名称检查不符则停止 |
| `timeout_style` | `-t` 或 `positional`（`none` 也可运行但无超时保护，记录后谨慎） | 记录现场风格 |
| `prefman info 1` 0x30c 行 | `offset_0x30c_name=OK`：`0x0000030c 0004 APPPREF_B_ENABLE_NO_LENS_RELEASE` | `MISMATCH` → 不得写 0x30c，停止本项 |
| `prefman get 1 0x30c l` | 原始行 ` value = 0 (0x00000000) `（记下实际值；若为 1 记录初始=1） | 格式异常/含 fail/error → 停止；先不改 |
| `/mnt/mmc/nx300m-lens-release` | 首次应 `absent` | 已存在：先 `ls -l`，由 `deploy_p2.sh` 判断同/异，不盲覆盖 |
| `/mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm` | 存在、非符号链接、可执行、68,616 B（md5 前缀 `01501940...`） | 缺失/长度不符 → 不用 X11 `on`，先查明或走远程重编评估 |
| `/mnt/mmc/nx300m-mod/.state/fw-mode-lock` | `absent`（记录实际） | 若存在且为 `1`：记录；可能开机被 restore 锁定，P2 不修改它 |
| `/var/run/nx300m-mode-dial-x11.lock` | 0 字节存在（盘点已知） | 仅记录；不是 `on` 证据 |
| `xmodmap -pke` keycodes 67..76 | 记录原厂输出（期望 `F1..F10` 等） | 用于对比 `on/off`；若与 67..76 无关见下一行 |
| `xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1` | `not found`（正常） | 若存在，说明之前有 `on` 属性；结合 `status` 判断 |
| helper `status` | **rc=0 且 stdout `0`**（stock）最理想；`1`=已锁（记录，先不 `on`）；rc 70=未知映射→**不执行 `on`**；75=锁忙；69=X 连接失败；124=超时 | 非 `0` 时不进入 `on` |
| `manual-lens-probe.arm` | 只在 `/tmp/nx300m-mfw/runtime/bin/` 可能看到；可选只读 `ls`，**不执行/不作为判据**（NX300M stock 绑定） | 忽略其缺失 |

### 3.3 第 3 步：部署复制到 SD 新目录（不覆盖）

```sh
sh /tmp/p2-lens-dial/deploy_p2.sh
```

预期：`md5sum -c` 全 `OK`；逐项 `installed: /mnt/mmc/nx300m-lens-release/<file> (md5 ...)`；若目标已有同名同 md5 文件打印 `unchanged`；若同名不同内容则 `REFUSE overwrite` 并退出 73，不改动该文件；最后 `sync` 与 `ls -l`。再只读验证：

```sh
md5sum /mnt/mmc/nx300m-lens-release/*.sh /mnt/mmc/nx300m-lens-release/MD5SUMS
sh /mnt/mmc/nx300m-lens-release/manual_lens_release.sh status
# 预期：no_lens_release=0（与 3.2 记录一致）
```

### 3.4 第 4 步：手动镜头「无镜头释放」（status → enable → 验证 → disable 回滚）

建议装无电子触点的手动镜头/转接环，M 或 S 档，相机空闲：

```sh
sh /mnt/mmc/nx300m-lens-release/manual_lens_release.sh status
# 预期：no_lens_release=0（若初始=1，先记录；enable 会直接 verified，回滚目标为 1）
/usr/bin/prefman get 1 0x30c l
# 预期原始输出： value = 0 (0x00000000)

sh /mnt/mmc/nx300m-lens-release/manual_lens_release.sh enable
# 预期：no_lens_release=1 previous=0 readback=verified
/usr/bin/prefman get 1 0x30c l
# 预期： value = 1 (0x00000001)
```

**功能验证**：保持当前 M/S 档，半按/全按快门/尝试拍摄——预期无镜头时不再被原厂拦截，可释放快门并成像（上游 NX300M 已在 M/S 实拍验证；NX300 首次验证仅做一次单拍确认，观察 OSD/曝光/成片是否正常；若出现异常曝光/卡死立即停止并回滚）。同时记录 `/api/v1/camera/status` 或 OSD 是否正常。

**回滚（必须，关机前）**：

```sh
sh /mnt/mmc/nx300m-lens-release/manual_lens_release.sh disable
# 预期：no_lens_release=0 previous=1 readback=verified
/usr/bin/prefman get 1 0x30c l
# 预期恢复： value = 0 (0x00000000)
```

验证无镜头时恢复原厂拦截（至少确认读回=0 且相机仍可正常操作）。**风险**：`prefman set` 只改共享内存；若带电子镜头测试 enable，行为/曝光可能变化，故优先用无镜头测试并立即回滚；**关机/重启流程若运行 `/usr/bin/prefman.sh --stop` 会把内存偏好 `save` 到 MTD**，所以无论成败都先 `disable` 回读 0 再断电。若 enable 报错/读回异常：不再重试，执行 disable（或把 0x30c 写回原值）并回读；若仍异常，先读 `prefman get` 记录，重启后再只读核对，不执行 `prefman save`。

### 3.5 第 5 步：模式拨盘锁定 X11（status → on → 验证 → off 回滚）

前提：3.2 中 `status` 为 `0`（或 `1` 先记录并确认来源）；`status` 为 70 或 helper 不可执行→跳过。

```sh
# 记录当前拨盘模式（只读）
cat /sys/devices/platform/d4keys-polled/mode

sh /mnt/mmc/nx300m-lens-release/mode_dial_ctl.sh status
# 预期：helper_rc=0，helper 输出 "0"；xmodmap 显示 keycode 67..76 = F1..F10；xprop 属性 not found

sh /mnt/mmc/nx300m-lens-release/mode_dial_ctl.sh on
# 预期：helper_rc=0，helper 输出 "1"；xmodmap 的 keycode 67..76 全为 NoSymbol；
#       xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1 出现 CARDINAL 数组属性
```

**功能验证**：物理旋转模式拨盘（在 M/S 等档之间），同时只读观察 `cat /sys/devices/platform/d4keys-polled/mode` 与 OSD 模式指示：**预期不变档**（锁定生效）。若仍变档/出现异常：说明 NX300 固件不经该 X keymap 读拨盘或其它限制，记录后立即执行下方 `off`，X11 路线判为不适用，不再尝试。

**回滚（必须）**：

```sh
sh /mnt/mmc/nx300m-lens-release/mode_dial_ctl.sh off
# 预期：helper_rc=0，helper 输出 "0"；xmodmap 恢复原厂 F1..F10；xprop 属性 not found
# 再物理转拨盘：应恢复原厂变档行为，cat mode 随档位变化
```

失败回滚：若 `off` 非 0（rc 70/69/124/75 等）或 keymap 未恢复：**立即重启相机**（X server 重建 keymap，root 属性与 `/var/run` 锁文件清空；不会碰固件），重启后只读确认 `mode_dial_ctl.sh status` 为 `0`、`xmodmap` 为原厂、拨盘可原厂变档。`on/off` 不写 `.state/fw-mode-lock`，不持久化，重启自动还原。注意锁文件 `flock`：测试期间不要同时打开 nxui 面板操作 `fw-mode-lock`，否则 helper 可能 rc=75。

### 3.6 第 6 步：统一收尾

```sh
sh /mnt/mmc/nx300m-lens-release/rollback_p2.sh 0
# （若初始 no_lens_release=1，则用 rollback_p2.sh 1 恢复为 1）
sh /mnt/mmc/nx300m-lens-release/manual_lens_release.sh status   # 期望 no_lens_release=0
sh /mnt/mmc/nx300m-lens-release/mode_dial_ctl.sh status          # 期望 helper 输出 0、属性 not found
```

两项均回到原厂后再正常关机/重启；重启后只读复验一次 `manual_lens_release.sh status` 仍为 `0`（确认未被 flush 成 1）。如需清理，`/tmp/p2-lens-dial` 为 tmpfs 重启自动消失；SD 新目录可保留供下次，若删除需用户确认。

---

## 4. 风险与待确认项

1. **手动镜头**
   - 仅改 RAM 共享偏好，不调用 `save`；但 `/usr/bin/prefman.sh --stop`（NX300 rootfs）会 `prefman save; sync; prefman deinit`——若关机链路触发，测试值可能落 MTD。**规则：先 disable 回读 0，再关机/重启**。
   - NX300 固件是否真的响应 `APPPREF_B_ENABLE_NO_LENS_RELEASE`（上游只在 NX300M 实拍验证）——待 enable 后实拍确认；若不生效，disable 复原即可，不投入 P3。
   - 初始值可能非 0（需按 3.2 记录，`disable` 前确认原始值；回滚脚本可传 0/1）。
   - 脚本已用 `prefman info 1` 名称/大小护栏防止偏移错写；若固件差异导致护栏失败会拒绝执行。
2. **模式拨盘 X11**
   - NX300 原厂键码/符号可能不是 67..76=F1..F10：`status` rc=70 会安全拒绝；先只读 `xmodmap` 记录。
   - 若 NX300 固件不经 X keymap 读取拨盘，`on` 后物理拨盘仍会变档（X11 方案无效），应 `off` 并记录，不改走内存补丁（需 ptrace 属 P3）。
   - 预编译 `mode_dial_x11.arm` 面向 NX300M 1.15：NX300 rootfs 为 glibc 2.13 + libX11.so.6，但二进制实际依赖需上机 `ls/ldd` 行为确认（只读 `status` 首先验证能否启动）。
   - `on` 失败/异常时 helper 会尝试回写请求前映射并保留属性；最坏情况 `off` 失败→重启兜底。
   - 锁文件 0 字节是普通 `flock` 文件，任何 helper 调用（含 status）都会创建；存在≠已锁。
3. **流程**
   - 电量低/相机刚卡死：所有步骤等待充电与批准；一旦相机无响应 >10 s 停止，不重试、不连发命令。
   - 两项可独立执行/独立回滚；建议先手动镜头（风险更低、纯 prefman），通过并回滚后再做拨盘 `status→on→off`；或两者均只做只读 `status` 先留档。
4. **待确认清单**
   - `prefman info 1` 在 NX300 现场对 0x30c 的实际行（本稿由 rootfs `libprefman.so` 静态解析得出，未在线跑 `info`）。
   - `timeout` 实际接受的风格（`-t`/positional/none）。
   - `prefman get 1 0x30c l` 初始值。
   - SD `/mnt/mmc/nx300m-mod/bin/` 是否含 `manual-lens-probe.arm` 持久文件；`mode_dial_x11.arm` 现场 md5。
   - `xmodmap -pke` 67..76 原厂映射、`status` 返回值；物理拨盘在 `on`/`off` 下的 sysfs mode 行为。
   - `.state/fw-mode-lock` 是否存在及 `mode-dial-restore.sh` 是否在 SD。
