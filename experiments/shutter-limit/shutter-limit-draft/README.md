# NX300 1.45 快门上限（shutter limit）ptrace 草稿

> **2026-12-19 已远程构建机编译并通过 PC 单测；尚未上机（相机暂停操作）**。
> 主设计/证据/风险/测试结果见 `D:\nx300work\out\shutter-limit-plan.md`。
> 构建产物与日志已回传到 `build_out/`（不覆盖源码）。
> 本目录只复用 `out/qview-draft` 的成熟 loader 骨架（pid+starttime、指纹、
> GOT 改写/恢复、停窗预算、失败不写、supervisor），把 hook 目标换成 NX300
> 1.45 `libiq-fw-slpcam.so` 的 `CAeInfoIF::calcTvMaxCapture` PLT GOT 槽。

## 目录

```
shutter_limit_core.h        纯逻辑（stock 200/208 语义 + 10 档上限表 + hook body），blob 与 PC 测试共用
blob/shutter_blob.c/.h/.ld  freestanding ARM blob（入口 shutter_calc_tv_max_hook，config 68 B）
blob/build_shutter_blob.py  构建 + 重定位审计 + build tag；--prepare-only 只写头文件
loader/shutter_live_loader.c  status（只读）/ apply --select N / restore
loader/live_loader_core.h   从 qview-draft 原样复用（ELF 准入、ptrace 纯 syscall 后端、全线程停窗）
loader/crt0_arm.S           从 qview-draft 原样复用（glibc 2.13 入口）
loader/gen_shutter_stock.py 从本地 NX300 1.45 样本生成 loader/shutter_stock.h
loader/shutter_stock.h      已生成（libiq/app/libc SHA-256、符号/PLT/GOT/调用点偏移、32B 指纹）
loader/shutter_blob_build.h 已生成（build tag；构建机重跑会自动刷新）
pc/shutter_pc_test.c        host/ARM 单测（布局、表、stock 契约、模式/选择矩阵、hook body/计数器）
scripts/build_on_box.sh     构建机编译/测试脚本（zui@192.168.1.119: /home/zui/nx300build）
scripts/camera_shutter.sh   相机端 precheck/status/apply/restore 包装（busybox ash）
build_out/                  构建机回传产物与日志（loader/blob/PC 测试二进制/SHA256SUMS/log）
```

## 关键常量（均 base-relative，支持 ASLR）

样本 `libiq-fw-slpcam.so`：3,993,368 B，md5 `add0a4cda3aea79005a4a25cc64af4c7`，
sha256 `430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76`。

| 项 | libiq 相对偏移 | 说明 |
|---|---|---|
| `CAeInfoIF::calcTvMaxCapture` | `+0x2f8518`（20 B） | 5 条指令：`ldrsh r0,[r0,#0xc8]; cmp r0,#0; movne r0,#0xd0; moveq r0,#0xc8; bx lr` → flag≠0 返回 208，否则 200 |
| PLT stub | `+0x5b79c` | 唯一加载 GOT 槽 `+0x3c08cc` 的桩 |
| GOT 槽（R_ARM_JUMP_SLOT） | `+0x3c08cc` | 文件初值 `0x57300`（PLT0）；已解析后为 `base+0x2f8518`；所在段 RW、无 RELRO |
| 调用点 | `+0x2fa668` | `CAeInfoIF::AeUpdateProgramLineInfo`（`+0x2fa628`，748 B）内 `bl 0x5b79c` |
| 上层 | `+0x2faafc` | `CAeInfoIF::AeUpdateSystemInfo`（`+0x2fa9a0`，800 B）尾跳 `AeUpdateProgramLineInfo` |

## 构建机编译（不在本地/相机编译）

```bat
python D:\nx300work\nx300-mod\tools\push.py ^
    D:\nx300work\out\shutter-limit-draft /home/zui/nx300build/shutter-limit-draft
python D:\nx300work\nx300-mod\tools\ssh.py -f D:\nx300work\out\shutter-limit-draft\scripts\build_on_box.sh
```

或直接 ssh：

```sh
ssh zui@192.168.1.119 'bash /home/zui/nx300build/shutter-limit-draft/scripts/build_on_box.sh'
```

脚本流程：`build_shutter_blob.py`（zig/clang + lld `--no-relax`，重定位审计，必须无
ABS32/MOVW/MOVT）→ `arm-linux-gnueabi-gcc -nostdlib` 链接 loader（glibc 2.13 ABI）→
`readelf/sha256sum` → host `gcc` 编译并运行 `pc/shutter_pc_test.c`（可选 qemu-arm 再跑一遍）。
产物：

```
/home/zui/nx300build/shutter-limit-draft/out/shutter_live_loader.arm
/home/zui/nx300build/shutter-limit-draft/out/blob/shutter_blob.bin
```

环境变量可覆盖：`HERE`、`OUT`、`ZIG`、`LIBC`、`HOSTCC`。
注意：本构建机 zig 实际在 `/home/zui/nx300build/tear-fix/zigwheel/ziglang/zig`（脚本默认已改为此路径）。

## 构建与测试结果（2026-12-19，远程构建机）

环境：`zui@192.168.1.119`（Debian 12 x86_64，gcc 12.2.0，`arm-linux-gnueabi-gcc 12.2.0`，
zig 0.13.0，qemu-arm 7.2.22；相机 sysroot `sysroot/lib/libc-2.13.so`）。
本地 Windows 无 gcc，但用本机 zig 0.13.0 `zig cc` 编译并运行了同一份 PC 单测（见下表/日志）。

| 产物 | 大小 | sha256 | md5 |
|---|---|---|---|
| `build_out/shutter_live_loader.arm` | 34,116 B | `228ba6df8f0e6567898cb72ffe284faef8445e34b0ad4f2a3f7da4ae5cdf775e` | `ee0307d4ef96a22ada9d31d6a9231ee7` |
| `build_out/blob/shutter_blob.bin` | 8,192 B | `70b82af05f19f0703eb6932b8780374790886a9c583386730559e0f28bdc7af4` | `b1a9e193ac7615ba03de0fbdbd27cb14` |
| `build_out/shutter_pc_test` (x86) | 20,752 B | `961971ee20d28d916427fcbde7f653e11da51b553b36461a97b9a5ceeeda6c88` | — |
| `build_out/shutter_pc_test.arm` | 600,448 B | `ee899aa627a2c8ff6a8d75200443991c1ac21c684f8bd9e813c858448ce0a5a4` | — |
| `build_out/shutter_pc_test_win64.exe`（本地 zig cc） | 162,816 B | `6c647b9a8594ab554fc95e627e687a26b1119ffb20129a687706c0755388e147` | — |

- blob 自检：`problems: []`、`no_dynamic_or_relocations: true`、`build_tag: 1494860099`、
  `blob_size/code_size/data_offset 8192/4096/4096`、`config_offset/config_size 4096/68`、`entry 64`；
  对象重定位仅 `.text:3:R_ARM_REL32 × 3`，`movw/movt = 0`。
- loader 自检：ELF32 ARM EABI5 soft-float，`NEEDED libc.so.6`，无编译/链接警告（已修
  `crt0_arm.S` 的 `.note.GNU-stack`，消除 ld 可执行栈警告）。
- PC 单测：构建机 host gcc、qemu-arm、本地 Windows zig cc 三者均 `1168 checks / 0 failures / pass`；
  覆盖 stock 200/208 复刻、上限表 0..9、模式/越界保护、config 计数/校验、blob header 准入、
  restore 决策与事务模型。
- loader qemu smoke（无相机）：无参数 usage `rc=64`；`status --pid 999999` `rc=2`。
- 日志/校验和：`build_out/build_on_box.log`、`build_out/smoke.log`、`build_out/pc_test_*.log`、
  `build_out/SHA256SUMS`。

## 相机端部署与分阶段验证（只读 → 单开关 → 回滚）

上传（仅写 `/tmp/shutter/`，不写系统分区）：

```bat
python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\shutter-limit-draft\build_out\shutter_live_loader.arm --dest /tmp/shutter/shutter_live_loader.arm
python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\shutter-limit-draft\build_out\blob\shutter_blob.bin --dest /tmp/shutter/shutter_blob.bin
python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\shutter-limit-draft\scripts\camera_shutter.sh --dest /tmp/shutter/camera_shutter.sh
```

（构建机上的原始产物在 `/home/zui/nx300build/shutter-limit-draft/out/`；本地用回传的
`build_out/` 副本，sha256 见上表。）

> 前置：相机稳定供电（当前曾 battery_level 1），**QView / S2 / 拍照 LUT 均处于
> restore 状态**，一次只做一个相机内存实验；先读 `out/shutter-limit-plan.md`
> §6 的共存/冻结说明。

### Phase 0 只读确认（不 attach、不写内存）

```sh
sh /tmp/shutter/camera_shutter.sh precheck
sh /tmp/shutter/camera_shutter.sh status
```

必须看到：

- `/proc/<pid>/maps` 有 `libiq-fw-slpcam.so`（r-xp 文本段 + rw-p 数据段）；
- `md5sum /usr/lib/libiq-fw-slpcam.so` = `add0a4cda3aea79005a4a25cc64af4c7`（或 sha256 与上表一致）；
- `status` 的 `camera_name=true`、`thread_identity_stable=true`、`maps_read=true`、
  `stock_iq_sha256=true`、`stock_libc_sha256=true`、`code_bytes=true`；
- `slot_calc_tv_max` 为 `libiq_base+0x2f8518`（`got_resolved=true`）或
  `libiq_base+0x57300`（`got_lazy=true`），`slot_in_stock_range=true`；
- 尚未 apply 时 `shutter_hook_active=false`、`state_valid=false`。

任一不满足 → **停止**，不要 apply；把设备实际 `libiq-fw-slpcam.so` 只读拉回，离线重算偏移/指纹。

### Phase 1 单开关试写 A：安装 hook 但零行为改变（`--select 0`）

```sh
sh /tmp/shutter/camera_shutter.sh apply 0
sh /tmp/shutter/camera_shutter.sh status
```

保存 `apply` 输出的 `EXIT rc=0`、`Shutter target stop window: ... ms`（预期 0.3–0.6 s 量级）。
随后取景/半按/拍一张，再 `status`：

- `shutter_hook_active=true`、`state_valid=true`、`config_selection=0`、`ready=false`；
- `call_count > 0`（证明 `AeUpdateSystemInfo → AeUpdateProgramLineInfo → calcTvMaxCapture` 在实机路径被调用）；
- `last_stock` 为 200 或 208、`last_result == last_stock`、`capped_count == 0`；
- uptime 连续、取景/拍照/OSD 与原厂一致。

若 `call_count` 一直为 0（取景、半按、A/S/P 模式、拍照后仍为 0）→ 说明该静态调用点在
NX300 运行时未被走到，先 `restore`，不要继续 Phase 2；按 `shutter-limit-plan.md`
§5 备选方案重新离线分析。

### Phase 2 单开关试写 B：启用上限（首选 `--select 5` = 1/1000）

```sh
sh /tmp/shutter/camera_shutter.sh apply 5
sh /tmp/shutter/camera_shutter.sh status
```

- `apply` 复用已驻留 blob 映射（`mapping_reused=true`），只原子改写 config（先 disarm 再写
  `mode=1, selection=5`），不重新 mmap、不替换代码；
- 在**明亮场景、A/S/P 模式**（自动曝光会尝试更快快门）半按/拍照后 `status`：
  `config_selection=5`、`ready=true`、`call_count>0`、`capped_count>0`、`last_stock` 为 200/208、
  `last_result=159`；
- 成片 EXIF/OSD 快门速度 ≤ 1/1000 s；机身响应、取景、拍照正常；`/proc/uptime` 连续；
- 可继续 `apply 7`（1/4000，tv16 191）或 `apply 9`（1/8000，tv16 207）观察档位切换；
- 观察 30+ min，无重启、无看门狗、无异常日志。

注意：改上限只可能让自动曝光选择更慢的快门，不会让快门更快；极亮场景可能出现轻微过曝，
属预期。若成片/取景异常或重启：直接走回滚。

### Phase 3 回滚

```sh
sh /tmp/shutter/camera_shutter.sh restore
sh /tmp/shutter/camera_shutter.sh status
```

验收：`restore` 输出 `"restored":true,"mapping_retained":true`；`status` 显示
`slot_calc_tv_max` 回到 `base+0x2f8518` 或 `base+0x57300`（`slot_in_stock_range=true`）、
`shutter_hook_active=false`、`state_valid=false`；原厂行为恢复。blob 映射保留到重启，
不再被调用；重启后自然清除。

回滚兜底：若 loader/state 丢失，**重启相机**即恢复原厂（GOT 槽与内存映射全部重建）；
不要 kill 正在 restore 的 worker（见下）。

## 护栏与注意事项（摘要）

- 仅 `apply/restore` 会 ptrace（`PTRACE_SEIZE` 全线程，停窗预算与 qview/lut 一致）；`status/precheck` 不 attach、不写。
- 写前完成：exe=di-camera-app-nx300 + SHA-256、libc SHA-256、libiq SHA-256、三处代码字节指纹、
  GOT 槽必须位于 libiq 自己的 rw-p 映射、blob header/build_tag、pid+starttime+线程稳定性。
- 失败不写：任何准入/系统调用/回读失败都回滚 GOT 槽并尝试 munmap 未使用映射；状态文件记账。
- `restore` 先 disarm config（mode/selection=0）再写回原 GOT 字，并回读校验；blob 映射不 unmap（避免返回路径悬空）。
- supervisor 120 s 截止；超时会通知 worker 收尾并提示**不要杀该 worker**，等它恢复上下文。
- 全部线程 detach 使用 signal 0（NX300 1.45 上真实时钟信号若被重新注入会杀进程，qview 已验证）。
- 与 QView/S2/LUT 共存：三者都改相机进程内存（QView 改 libcapture `Publish` GOT；LUT 改
  libiq `ipcs_3d_lut` GOT；本方案改 libiq `calcTvMaxCapture` GOT），**一次只做一个实验**，
  切换前先 restore 并确认 `status`；不要同时叠加停窗。

## 尚未验证 / 已知不确定项

> **2026-12-19 上机只读第一步已通过（§10）**：设备 `libiq-fw-slpcam.so` md5
> `add0a4cda3aea79005a4a25cc64af4c7` 与 sha256 均与本地一致；pid=265/starttime=2101/70 线程；
> `libiq base=0xb4472000`；GOT 槽 `base+0x3c08cc=0xb48328cc`；`slot_calc_tv_max=0xb476a518`
> (`base+0x2f8518`)；`got_resolved=true`、`slot_in_stock_range=true`、`stock_iq_sha256=true`、
> `code_bytes=true` 等全通过；`shutter_hook_active=false`、`state_valid=false`、`target_writes:0`。
>
> **2026-12-19 `apply 0`（pass-through）已实测通过并已 restore（§11）**：
> - `apply 0`：`EXIT rc=0 stage=state-and-slot-commit`，**停窗 0.271 s**，admission 1.639 s；
>   `hooks_installed=true`、`region=0x8467d000`（8 KB 匿名映射）、`selection=0`；uptime 550.63→554.11 连续。
> - `status`（hook 期间）：`shutter_hook_active=true`、`state_valid=true`、`config_mode=1`、
>   `config_selection=0`、`ready=false`、`target_writes:0`；`slot_calc_tv_max=0x8467d040`（region+0x40）。
>   **`call_count` 自然增长 139 → 382（约 10s 内，取景自动 AE 更新触发，无需按键/拍照）**；
>   `capped_count=0`、`last_stock=200`、`last_result=200`（相等）、`last_selection=0` → pass-through 零行为改变。
> - `restore`：`EXIT rc=0 stage=restore`，**停窗 0.114 s**，`restored=true`、`mapping_retained=true`；
>   `status` 复核 `slot_calc_tv_max=3027674392(0xb476a518=base+0x2f8518)`、`got_resolved=true`、
>   `shutter_hook_active=false`、`state_valid=false`、`target_writes:0`。
> - 清理：`/tmp/shutter`、`/var/run/nx300m-shutter-status.json` 已删（`.state` 由 restore 删除），
>   无 SD 残留；设备库 md5 未变；uptime 604→614 连续、pid 265/starttime 2101 未重启；
>   `:80/:8081(hw 50fps)/:8082/:8781/:23` 正常；M 档 ISO3200 1/60 F3.5 未变。
> - 本地 4s 监控 33 周期全 OK，无卡死/重启/异常。匿名 8 KB blob 映射按设计保留到重启（不再被调用）。
>   详见 `out/shutter-limit-plan.md` §11。
>
> **2026-12-19 `apply 5`（1/1000 实际限速，tv16=159）已实测成功并已 restore（§12）**：
> - `apply 5`：`EXIT rc=0 stage=state-and-slot-commit`，**停窗 0.227 s**，admission 1.055 s；
>   `hooks_installed=true`、`region=0x84604000`（8 KB）、`selection=5`；uptime 771.52→772.87 连续。
> - `status`（apply 后约 2 s，取景 AE 自然触发，未按键/未拍照）：`shutter_hook_active=true`、
>   `state_valid=true`、`config_mode=1`、`config_selection=5`、`ready=true`、
>   `slot_calc_tv_max=0x84604040`（region+0x40）；**`call_count=154`、`capped_count=154`**、
>   `last_stock=200`、**`last_result=159`**、`last_selection=5`、`target_writes:0` →
>   **每次调用均被截断为 159（1/1000），实际限速成功**。
> - `restore`：`EXIT rc=0 stage=restore`，**停窗 0.107 s**，`restored=true`、`mapping_retained=true`；
>   `status` 复核 `slot_calc_tv_max=3027674392(0xb476a518=base+0x2f8518)`、`slot_in_stock_range=true`、
>   `got_resolved=true`、`shutter_hook_active=false`、`state_valid=false`、`target_writes:0`。
> - 清理：`/tmp/shutter`、`/var/run/nx300m-shutter-status.json` 已删（`.state` 由 restore 删除），
>   无 SD 残留；设备库 md5 未变；uptime 连续至 809.51、pid 265/starttime 2101 未重启；
>   `:80/:8081(hw 50fps)/:8082/:8781/:23` 正常；M 档 ISO3200 1/60 F3.5 未变。
> - 本地 4s 监控 26 周期全 OK，无卡死/重启/异常；限速驻留约 18.5 s。详见 `out/shutter-limit-plan.md` §12。
>   **P3 快门上限在 hook/限速数值/回滚层面验证完成**；实拍 EXIF/OSD 目视与产品化接入留待后续。

1. 设备实际 `/usr/lib/libiq-fw-slpcam.so` 是否与本地样本逐字节一致（Phase 0 只读确认；不一致即停）。
2. ~~运行时是否被走到~~ → **已由 `apply 0` 的 `call_count` 证实**：取景自动 AE 更新即持续调用
   `calcTvMaxCapture`（约 10s 内 139→382 次），无需按键/拍照。
3. ~~缩短上限后实际生效~~ → **已由 `apply 5` 证实**：取景 AE 持续调用，`last_result` 由 200 截断为
   159（`capped_count==call_count==154`）、`last_selection=5`、`ready=true`；实拍成片的 EXIF/OSD
   显示档位与画质目视仍未覆盖（本轮未拍照）。
4. 停窗已实测：`apply 0` 0.271 s / `restore` 0.114 s；`apply 5` 0.227 s / `restore` 0.107 s。
   长期运行（30+ min）稳定性仍待测；本轮均为 18–30 s 短驻留。
5. loader 的 `/proc` 准入、ptrace 附加/停窗、远程 syscall/GOT 读写、state/restore 实路径已在
   `apply 0` 与 `apply 5` 上跑通；两次试验各保留 1 个未引用的 8 KB 匿名映射（`0x8467d000`、
   `0x84604000`，不再被调用，重启清除）。
