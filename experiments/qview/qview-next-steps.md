# NX300 QView 快速预览：下一步可执行方案（P1 上机 + CPU 软 3D LUT 草稿）

> 日期：2026-12-19
> 范围与纪律：**纯离线**。未连接/操作相机（无 telnet/wget/ftp 写相机）、未在本地或远程编译、未修改仓库 `D:\nx300work\nx300-mod`、未提交 git。
> 输入材料：`D:\nx300work\out\qview-plan.md`、`D:\nx300work\out\qview\`（已有逆向/原型）、`nx300-mod/docs/legacy/NX300_PORT_ANALYSIS.md`、`out/wifi-remote-analysis.md`、仓库 `lut-port/` 现有照片 LUT / S2 取景实现。
> 本文新增的离线复核：从本地原厂样本 `libcapture-fw-slpcam-nx300.so`（sha256 `c8daff58…059030f2`）反汇编了 `CCapImage`/`CCapBuffer` 的全部小 getter 并核对了 GOT 所在段与 RELRO 状态（见 §1.2）。

---

## 0. 结论速览

1. **逆向与核心算法已完成，但现有原型还不能直接上机**：`D:\nx300work\out\qview\` 里只有 blob 源码/旧产物 + 公共 loader 头 + 指纹头，**没有 `qview_live_loader.c`（真正做 ptrace 注入/GOT 改写/恢复的 loader 程序）**，也没有构建/部署/P1 脚本；而且已编出的 `blob/out/qview_blob.bin`（build tag `2360044948`）与当前 `qview_blob.c` 源码（按同算法算得 tag `2545209450`）**不一致，是过期产物**。
2. **新增的离线静态事实**（本轮复核）：
   - `libcapture-fw-slpcam-nx300.so` **没有 `PT_GNU_RELRO` 段，`.dynamic` 也没有 `DT_BIND_NOW/DT_FLAGS/DT_FLAGS_1/DT_TEXTREL`**；`0x48ed78` 位于第二个 `PT_LOAD`（`vaddr=0x37f000, memsz=0x12cdac, flags=6=RW`）内 → **GOT 槽运行时是可写的**，GOT 方案在写保护层面没有障碍（仍需 loader 运行时校验 mapping 可写/属主 inode）。
   - GOT 槽文件初值 `0x132c3c`（= `STOCK_PLT0`，未懒绑定），首次调用后为 `base+0x30148c`；loader 对两种值都接受，blob 的 `original_publish` 始终填 `base+0x30148c` 直接调用真函数。
   - `CCapImage` 字段偏移（由 getter 反汇编逐条确认）：`GWidth@0x00, GHeight@0x04, Width@0x08, Height@0x0c, OffsetX@0x10, OffsetY@0x14, ImageFormat@0x20, YccFormat@0x24, YccPackType@0x28, Buffer@0x58`；`CCapBuffer`：`AddressType@0x00, TopAddress@0x04, TopVirtAddress@0x14, BufferId@0x24`。与原型 blob 中常量一致。
3. **推荐路线不变：CPU 软 3D LUT（9³ 原生 D4 表 + 三线性）**，挂在 `CCapturePublisher::Publish(ulong,long,CCapImage*)` 的 PLT GOT 槽，仅当调用方 `LR == libcapture + 0x1fda50`（`CCallbackQViewReady::onExecute` 内调用点返回地址）时处理 `r3` 指向的 image，其余调用点原样转发。**不碰 IPCS/IPCM 硬件会话**。
4. **草稿已补全并放在 `D:\nx300work\out\qview-draft\`**：`qview_lut_core.h`（新增零额外帧内存的**就地处理** `qv_process_image_inplace`）、`blob/`（去掉 540 KB 临时帧缓冲、探针扩展、构建脚本）、`loader/qview_live_loader.c`（新建，`status/apply/restore`，风格照搬已验证的 `lut_live_loader.c`）、`pc/`（对照测试）、`scripts/build_on_box.sh`（远程构建机用）、`scripts/camera_p1.sh`（相机侧 P1 助手）、`testdata/table.d4lut`。草稿**未本地编译**，编译命令见 §4。
5. **推荐下一步**：按 §4 把 `qview-draft` 推到构建机 `zui@192.168.1.119` 编译 → 按 §2 的 P1 顺序先 `status`（只读）再 `apply --mode probe`（不改像素）→ 用日志确定 layout（UV 偏移/UV 顺序/GHeight 语义）与触发次数/耗时 → `restore`。P1 通过后再用 `--mode lut` 做 P2 目视与耗时验收。
6. **2026-12-19 P1/P2b 实测与新进展（详见 §6、§7）**：P1/P2 功能已通过；**约束：保持原生 9³（729 节点）表与 9³ 三线性插值，不做 17³ 重采样**。标量 P2 warm 430–462 ms（冷首帧 658 ms）；NEON 首版 393 ms；**NEON v2（2×2 块 4 像素并行 + 转置角点 + Q15 同序插值）** 上机实测：**3:2 冷首帧 344 / warm 286 ms、16:9 268 ms、1:1 136 ms**（qemu-arm bench 约 96 ms 仅参考）。**未全部达到 ≤150ms 目标（仅 1:1 达标；3:2/16:9 仍 ~1.8–1.9×）**。安全加固后最终产物：loader `928530cd…5c68f10`、blob `e7c293ec…94d055`（53,248 B）；新增 guard-page/极端表/ASan 测试通过。**卡死事件审查与上机新规见 §7**。

---

## 1. 盘点：已有 QView 逆向/原型进度

### 1.1 已完成

| 项目 | 位置 | 状态/证据 |
|---|---|---|
| QView 调用链与关键符号（createQViewRecipe / setFastQView / IPCM / QViewReady / Publish / FreeAddress / 尺寸与格式 / GetAddrFromCapImage） | `out/qview-plan.md` §1、`out/issue-qview-body.md` | ✅ 静态反汇编已复核；节点 98/102(pathValue 17, pre=QViewBufferGet)、节点 99(pathValue 49/56, done=QViewReady)；Publish 事件 `0x02010006`；Publish 后立即 `FreeAddress(bufferId, topVirt)` |
| GOT 槽 & 调用点静态验证脚本与报告 | `out/qview/verify_qview_static.py`、`verify_static.txt`、`verify_static_full.txt` | ✅ `0x1fda4c: BL 0x13670c(PLT)`、返回点 `0x1fda50`、GOT `0x48ed78` 属于 `Publish(ulong,long,CCapImage*)`；PLT 桩字节、Publish 序言字节已生成指纹常量 |
| QView 辅助函数反汇编（GetQViewImage/GetQViewDispImage/GetAddrFromCapImage/createQViewRecipe/QViewReady/QViewBufferGet） | `out/qview/helpers_resolved.txt`、`disasm_extra.txt`、`disasm_qview_helpers.py` | ✅ 带 PLT 符号解析 |
| CCapImage/CCapBuffer getter 字段偏移 | 本机样本离线反汇编（本轮补充，见 §0 第 2 条） | ✅ 与 blob 常量一致 |
| P0：CPU 软 3D LUT 参考核心（scratch 原子版）+ PC 测试 | `out/qview/qview_lut_core.h`、`pc/qview_pc_test.c`、`pc/qview_pc_test_results.txt`、`pc/preview_{before,after}.ppm` | ✅ 已跑通：`nx300-hard-mono` strength=100 时 720×480 色度均值 23.07→0.000、changed=311600、mean_diff=9.31；NV21 等价输入结果 byte-identical；超时注入返回 `why=4` 且缓冲 untouched；宿主机耗时 13.05/13.60/8.15 ms/帧（720×480/800×450/480×480） |
| Blob 原型源码（GOT 包装、只在 QViewReady 调用点生效、selection/表校验与 stamp 缓存、probe 模式、日志） | `out/qview/blob/qview_blob.c/.h/.ld`、`build_qview_blob.py` | ⚠️ 源码可参考，但非最新产物、占 540 KB 静态 scratch（见 §1.2） |
| 共享 loader 核心（原厂 ELF 准入/指纹、ptrace 全线程 attach/分离、远程 mmap2/cacheflush/mprotect/munmap、超时恢复） | `out/qview/loader/live_loader_core.h`（与仓库 `lut-port/build/live_loader_core.h` 逐字节相同） | ✅ 已在照片 LUT loader 实机验证 |
| 原厂指纹头与生成脚本 | `out/qview/loader/qview_stock.h`、`gen_qview_stock.py` | ✅ 含 libcapture/libc/app sha256、关键调用点/Publish/PLT/GOT 偏移与 32 字节指纹 |

### 1.2 缺什么 / 问题

| 缺口/问题 | 影响 | 草稿中的处理 |
|---|---|---|
| **没有 QView loader 主程序**（`loader/` 只有公共头、指纹头、`crt0_arm.S`、生成脚本） | 无法注入、无法恢复、无法只读 status → **不能直接上机** | 新建 `loader/qview_live_loader.c`（照搬 `lut_live_loader.c` 的准入/attach/远程 syscall/回滚骨架，替换为 QView 的 GOT 槽/校验/状态） |
| 已构建 `blob/out/qview_blob.bin` 的 tag `2360044948` ≠ 当前源码 tag `2545209450`（`qview_blob.c` mtime 17:15 晚于产物 16:57） | 产物与源码不对应，不能直接拿来部署 | 草稿为独立目录，重编后由 `build_qview_blob.py` 生成 `loader/qview_blob_build.h`，loader 强校验 build tag |
| Blob 把 `scratch[540000]` 放静态区 → 常驻 VMA 560 KB | 相机空闲内存仅 5–9 MB、mod 已占 ~1.5 MB 工作区，应尽量省 | 改为**就地处理**（每 2×2 块先读寄存器再写回，块间无依赖），去掉 scratch；状态区约 9.6 KB，整体 blob 预计约 24–28 KB（页对齐后，以构建结果为准） |
| 原型 `load_fields` 直接解引用目标堆上的 `image` 指针 | 若指针失效/异常会当场段错误（相机进程崩溃重启） | 解引用前用 `mincore` 做 `range_mapped(image, 0x80)` 检查 |
| 探针候选 UV 偏移只有 5 个且未避免“跳过时留下前导逗号”问题 | P1 可能漏掉真实 UV 平面位置或生成坏 JSON | 扩到 8 个候选（含 4 KiB 对齐的 Y 平面尾、`gw*(gh+4)`），用 `emitted` 计数保证 JSON 合法；另记录时间戳 `t` |
| selection 路径未拦截 `table-stock3d.d4lut` | 若选择文件指向组合表，预览会二次叠加原厂风格 | `valid_path` 明确拒绝以 `table-stock3d.d4lut` 结尾的路径（与 S2 预览一致，只用直接预览表） |
| 没有构建/部署/P1 脚本 | 上机全靠手敲，易错 | `scripts/build_on_box.sh`、`scripts/camera_p1.sh`；本文 §4 给完整命令 |
| PC 测试未覆盖就地版/带 stride 布局 | 就地版与 scratch 版一致性未验证 | 草稿 `pc/qview_pc_test.c` 增加逐字节对比、NV21、超时、stride 布局对照（`all_inplace_equal=1` 为通过判据） |

其它注意事项（不是阻塞项）：
- 旧 `pc/qview_pc_test_results.txt` 里 `37.8 cycles/px at 1GHz equivalent` 实际是按宿主耗时折算的 ns/px，**不能当 ARM cycles 用**；ARM 实际耗时只能靠 P1/P2 上机日志 `ms` 字段校准。
- 旧 `pc` 测试中“identity 表 round-trip”并非零误差（mean 0.45/255、max 26，来源是 BT.601 整数近似与 2×2 UV 平均）；实际 LUT 模式对 `strength=0` 直接跳过处理，不会走 round-trip。hard-mono 输出色度归零、视觉黑白，判读正常。
- 已知上游 `mod/metol/nxui_live_frame.h` 的 BT.601 整数矩阵只是“预览参考值”，QView 实际 YCC 矩阵/量化是否一致需 P2 目视与成片对比校准（见 §3.2 与 §5）。

### 1.3 能不能直接上机？

**不能。** 现有 `out/qview/` 没有可执行的 loader，且 blob 产物过期。补齐后的 `out/qview-draft/` 需要先经构建机编译出 `qview_live_loader.arm` + `qview_blob.bin`（并核对 sha256 / build tag），才能按 §2 上机；上机第一步是只读 `status`，第二步是修改运行时内存但**不改像素**的 `probe`。

---

## 2. P1 上机分步验证计划（只读优先）

> 通用边界：所有上机产物只放 `/tmp/qview/`（tmpfs）与 `/var/run`（tmpfs）；日志写 `/tmp/qview-probe.log`（tmpfs，避免 exFAT 卡顿干扰时序结论，测完立刻读回并转存 SD/PC）；**不写 `/usr /etc /lib /bin`，不改 `/mnt/mmc/autoexec.sh`，不写 NAND/bootloader，不 git 提交**。相机 `192.168.1.142`，root telnet；构建机 `zui@192.168.1.119` 工作区 `/home/zui/nx300build`。
> 角色约定：`PID` 为 `di-camera-app-nx300` 进程（历史为 265，loader 不硬编码，由 `/proc/*/cmdline` 查找）；loader 自己会做进程/可执行文件/库 sha256 准入、全线程 ptrace attach（约 0.3 s 冻结）、恢复与 detach。

### 步骤总览

| 步骤 | 操作 | 验收标准 | 风险 / 回滚 |
|---|---|---|---|
| P1-0 | 上传草稿→构建机编译→回传产物（§4），本地核对 PC 测试 `all_inplace_equal=1` | 生成 `qview_live_loader.arm`、`qview_blob.bin`、`qview_blob.json`（`problems: []`、`no_dynamic_or_relocations: true`），记录 sha256 | 纯离线；不改相机 |
| P1-1 | 只读基线 `camera_p1.sh precheck` | 记录：`MemFree/MemAvailable`、`/proc/$PID/task` 线程数、`/proc/$PID/maps` 中 libcapture/libc 基址、相关设备节点、当前 `/var/run/nx300m-lut-selection` 内容并备份到 `/tmp/qview-selection.backup`；**手动拍一张确认当前 QView 正常**（记录现象） | 全部只读（备份是拷贝到 `/tmp`）；拍一张会按正常流程在 SD 新增一张照片，属正常使用 |
| P1-2 | 上传两个产物到 `/tmp/qview/`（`pipe.py deploy`），`chmod 755` loader | `ls -l`/`md5sum` 与本地一致；`/tmp` 为 tmpfs（`df -h /tmp`） | 只写 `/tmp` |
| P1-3 | 只读准入：`camera_p1.sh status` | 输出 JSON：`camera_name:true`、`stock_capture_sha256:true`、`stock_libc_sha256:true`、`code_bytes:true`、`slot_publish` = `base+0x30148c` 或 `base+0x132c3c`、`slot_original:true`、`qview_hook_active:false`、`state_valid:false`、`target_writes:0`；退出码 0。**任何 false 立即停止**（只用静态方法复查，不上机写） | 只读 `/proc` + 文件哈希（在相机运行中完成，不 attach）；内存/CPU 短时开销可忽略 |
| P1-4 | 注入只读探针：`camera_p1.sh apply-probe`（`--mode probe`，不改像素） | 末尾 `EXIT rc=0 stage=state-and-slot-commit errno=0`；JSON `hooks_installed:true, mapping_reused:false, mode:1, layout:0`；`status` 显示 `qview_hook_active:true`、`config_mode:1`、`state_valid:true`、`ready:false`（`status.ready` 仅当 hook 生效且 `config_mode==2`(lut) 才为 true，probe 为 false 属正常） | **本步开始写目标进程内存**：短时冻结全部线程（~0.3–0.6 s）可能触发看门狗重启（重启即恢复原厂）；GOT 槽写错/偏移不符 → 相机可能崩溃重启，不写系统分区、不变砖。若失败：`restore`，仍异常则正常关机/拔电池 |
| P1-5 | 触发最小快速预览：手动单张拍摄（3:2）1 张 → 观察是否正常显示 + `camera_p1.sh log` 读日志；随后各拍 1 张 16:9、1:1，再试 1 组连拍（2–3 张） | 每张照片至少出现 1 行 `{"qview":1,"mode":1,...}`；字段：`loaded:1`、`valid:1`、`fmt:2`、`ycc:2`、`pack:0`、`atype:7`、`bid:8`（连拍可能为 `bid:65542`=`0x00010006`）；尺寸对应 `w/h`=720/480、800/450、480/480；`gh` 记录为 480/450/480（若为 484 等说明 GHeight 修正时序与预期不同，也要如实记录）；`samples` 数组按候选偏移列出 16 字节 hex；相机 UI/拍照/回放无异常 | 只读像素+采样，不改 QView 缓冲；日志写 `/tmp` tmpfs 不刷 SD。若某次 `loaded:0`/`bad` 非空：先看 `bad` 原因（`image-unmapped` 说明 image 指针在 hook 前已释放或非预期，需停用 probe 并静态复查） |
| P1-6 | 分析日志（离线）：确定 layout、触发次数、线程上下文 | ① 候选偏移里，哪一处 16 字节表现为“平滑、数值聚集在 128 附近、相邻字节成对交替” → 即 UV 平面起点；Y 平面在偏移 0 处通常跨度大（暗部接近 16–40、高光 180–235）。若 `w*h` 与 `gw*gh` 相同且命中，则 layout=0 可用；若 UV 落在 `gw*h` 则置 `layout bit0=1`(stride=GWidth)；若落在 `gw*(gh+4)`/对齐值等其它候选，则要按候选语义临时评估（P2 前先在 `validate_view`/`layout` 语义里确认，不能盲改）。② UV 顺序：`samples` 中成对字节谁先谁后，单靠 hex 不一定能分辨 U/V；用一张明显偏红/偏蓝的实拍场景，对比相机保存 JPEG 解码后的 Cb/Cr 符号方向，或用 P2 hard-mono/彩色表观感验证；默认按 NV12(U,V)，即 `layout bit2=0`，NV21 才置 1。③ 每张单拍出现行数（预期 1 行；若多行记录 `t` 间隔与总次数）→ 决定 50–125 ms 处理是否会造成背压。④ 线程 `tid` 与 `t`：确认同一线程/每张时序 | 纯离线分析；不确定时保持 probe 不加 LUT，先补探针或静态复查 |
| P1-7 | 恢复：`camera_p1.sh restore` | 输出 `{"command":"restore",...,"restored":true,"mapping_retained":true}`；`status` 显示 `slot_original:true`、`qview_hook_active:false`；再拍一张确认相机行为与原厂一致 | 只写回原 GOT 字 + 把 config.mode 置 0；blob 映射保留在进程内（约 24–28 KB，不再被调用），**不 munmap**（避免回调仍在栈上时 use-after-free）。重启后彻底消失 |
| P1-8 | 清理/复验：`rm -f /tmp/qview/* /tmp/qview-probe.log`（保留需要转存的日志），必要时正常关机重启 | 重启后 `/var/run/nx300m-qview-live-*.state` 不存在、`status` 显示原厂槽位；可选择再 `status` 只读确认 `slot_original:true` | 无 |

### P1-6 的字段判读表

| 字段 | 期望（普通 3:2 单拍） | 说明 |
|---|---|---|
| `w/h` | 720/480（16:9→800/450；1:1→480/480） | `GetQViewImage/GetQViewDispImage` 设定；`GHeight=height+4` 后在 QViewReady 中 `-4` |
| `gw/gh` | 720/480 | 若 `gh` 大于 `h` 4，说明 hook 时 `GHeight-4` 未生效/顺序不同，需按实际值确认 UV 偏移假设 |
| `ox/oy` | 0/0 | 非 0 时需 `layout bit3=1` 且确认 stride/偏移公式 |
| `fmt/ycc/pack/atype` | 2/2/0/7 | 任一不符 → LUT 模式会 `skip`（fail-open），不要强行处理 |
| `bid` | 8（Burst 可能是 0x00010006=65542） | `FreeAddress` 也按这两个值判断 |
| `ystride/uvoff/uvstride/span` | 当前 config.layout=0 下按 `w*h` 推算：720→`ystride=720, uvoff=345600, span=518400` | 这是“按配置推算的预期”，真实偏移看 `samples` 的 `o` 字段 |
| `samples[*].o/hex` | `0`：Y 首行 16 字节；`w*h`：若为 UV 起点则约 128 附近、成对变化 | 探针对每个候选先做 `mincore` 映射检查再只读 |

### 异常停止与恢复方式（按优先级）

1. **常规停止**：`camera_p1.sh restore`（loader 内部先 `config.mode=0` 失效开关，再把 GOT 槽写回保存的原值并回读校验，删除 `/var/run/nx300m-qview-live-<pid>.state`）。
2. **Loader 报错/超时**：`supervised_mutate` 的 worker 日志在 `/mnt/mmc/nx300m-qview-worker-<workerpid>.log`（`O_SYNC`，失败优先查它），超时 120 s。**不要手杀仍在收尾的 worker**：它可能正在把被 ptrace 停住的线程恢复并 detach；等它退出，或保持相机通电。
3. **相机无响应/疑似看门狗**：等待 10–15 s 看是否自行重启；不行则**拔电池/正常断电重启**。所有注入都在运行时内存里，重启即完全恢复原厂；SD 上只有草稿/日志文件，不参与启动。
4. **残留状态保护**：若 `/var/run/nx300m-qview-live-*.state` 存在但槽位/映射校验不符，loader 会拒绝 `apply`（`Invalid existing live state` / `Saved live state does not match` / `Unrecognized resident Publish hook`）→ 重启相机清空内存与 tmpfs 再试，**不要手工 dd 改 GOT**。
5. **清理**：`/tmp/qview/` 可随时 `rm -rf`；`/var/run/nx300m-qview-status.json` 可删；`/mnt/mmc/nx300m-qview-worker-*.log` 仅失败时产生，可留证或删除。

### 上机风险清单

| 风险 | 触发条件 | 表现 | 缓解 |
|---|---|---|---|
| ptrace 冻结触发看门狗 | attach 71 线程约 0.3–0.6 s | 注入后相机重启 | 已知照片/S2 loader 同样存在；重启即恢复；避免连续快速重复 apply |
| GOT 槽/代码指纹与实机不符 | 固件/库不是 1.45 原厂 sha256 | 准入阶段 `goto done`，不写任何槽位 | `status` 先确认 3 个 sha256 与 `code_bytes` 全 true |
| QViewReady 中处理耗时过长 | LUT 标量慢/首帧读卡 | 快速预览出图变慢、连拍背压 | 先 probe 测触发次数；P2 记录 `ms`；`--max-ms` 兜底；需要时 NEON 优化（相机端已有 `-mcpu=cortex_a9 -mfpu=neon` 的工具链先例） |
| 布局假设错误 | UV 偏移/顺序判错 | P2 花屏/颜色错（只影响该帧缓冲，不写文件） | P1 `samples` 先判；`--mode probe` 不写像素；LUT 模式每帧都做格式/跨度/映射校验，不符直接 passthrough |
| 首次 LUT 帧在回调内读 SD（selection/表） | 开机后第一张 QView | 单帧额外几十 ms（exFAT） | 只读 4,380 B + 小文本，且按 stamp 缓存；观测日志 `ms`；若不可接受，P2 可改为预热读取或允许首帧跳过 |
| 与 mod/S2 共存冲突 | 同时加载 S2 加载器 | 静态上无共享（不碰 IPCS、不碰 mod 选择标记），但未实机共存 | P1/P2 先独立测；P2 再与照片 LUT/S2 同载复测；遇到异常先 `restore` QView |

---

## 3. LUT 在 QView 上的实现建议

### 3.1 路线确认：CPU 软 3D LUT（不走 IPCS）

维持 `qview-plan.md` 的结论：QView 走 IPCM（`ipcm_*` 只有 1D LUT，无 3D LUT），3D LUT 在 IPCS；另开 IPCS 会话需要构造 `ADE_Image`、抢 S2 的 5 个信号量、并在 Still 编码/参数窗口做 `reset+IQ_IPC_Initialize/Process` 恢复，存在硬件状态机/成片颜色竞态且必须在同步的 QViewReady 内完成。**P1 不评估路线 A**；只有 CPU 方案实测无法满足（例如 QView 实际是多帧连续刷新、标量/NEON 都不够）再回头。

### 3.2 算法（已实现于 `qview-draft/qview_lut_core.h`）

1. 输入：QView 的 `CCapImage`（`YccFormat=2` 即 YCC420、`YccPackType=0`、`AddrType=7`、`ImageFormat=2`），按 P1 确定的布局取 Y 平面与交错 UV 平面（`y_stride/y_offset/uv_offset/uv_stride/uv_order`）。
2. 按 2×2 块遍历，每块共享一组 UV：
   - 4 个像素各自 `YUV→RGB`（full-range BT.601 定点：`r=y+(359*cr)>>8`，`g=y-((88*cb+183*cr)>>8)`，`b=y+(454*cb)>>8`，clamp 0..255）；
   - `RGB→9³ 三线性`：`r,g,b` 映射到 `0..8` 网格坐标（8 位小数定点），查表 `index=(r*9+g)*9+b`（blue fastest），三通道各做一次三线性，10-bit 输出 `(v+2)>>2` 转为 8-bit；
   - `RGB→YUV`（BT.601 逆矩阵定点/256，四舍五入+clamp）；
   - 写回 4 个 `y'`；4 个像素的 `u',v'` 取平均后写回 1 组 UV。
3. 表：读取 `/var/run/nx300m-lut-selection` 指向的 `table.d4lut`（4,380 B = 3×730 LE u16；值 ≤1023，每平面第 730 字为 0；`index=(r*9+g)*9+b`）；强度混合与 S2 预览一致：`id = coord*1023/8; mixed = (id*(100-s) + value*s + 50)/100`，`strength=0` 直接跳过不改像素；`strength` 省略默认 100。
4. **就地处理（草稿新增）**：`qv_process_image_inplace()` 不分配/不复制整帧；每个 2×2 块先把 4 个 Y 与 UV 读入局部变量，算完再写回同一块的位置，块与块之间没有数据依赖，因此与 scratch 版输出逐字节相同（`pc/qview_pc_test.c` 用 `all_inplace_equal=1` 验证）。代价：`--max-ms` 中途触发时已处理行保留、其余行保持原样（半帧效果，仅紧急刹车；默认 250 ms，可传 `--max-ms 0` 关闭）。旧 scratch 版保留在 core 里作参考/对照，blob 不再使用。
5. 色彩假设：full-range BT.601；如 P2 目视发现偏色，优先在 `qv_yuv2rgb/qv_rgb2yuv` 系数上校准（或按 P1/P2 证据改用 limited range / 其他矩阵），不影响表/挂载结构。

### 3.3 内存预算（草稿）

| 项 | 旧原型 | 草稿 | 说明 |
|---|---:|---:|---|
| 帧处理临时缓冲 | 540,000 B（scratch） | **0 B** | 就地处理 |
| selection/表缓存（raw 4380 + blended 4374 + 路径/时间戳/计数） | ~9.6 KB | ~9.6 KB | 均在 blob `.bss`，无堆分配 |
| config | 300 B | 300 B | `.config` 段，loader 填充 |
| 代码 + 头 | 页对齐 | 页对齐 | zig/clang `-O2` 标量；以构建报告为准 |
| **目标进程常驻 VMA 合计** | 573,440 B（560 KB） | **预计约 24–28 KB** | `blob.qview_blob.json` 的 `size` 为准 |
| Loader 进程瞬时内存 | — | 小 | 只 `malloc` blob 大小（~24–28 KB）用于 poke，不再有 560 KB |

### 3.4 耗时估算（均为估算，必须用 P1/P2 日志 `ms` 校准）

- 既有实测参考：相机为**单核 ARMv7（约 700–800 MHz；`lut_live_loader.c` 注释记录 800 MHz、71 线程）**，`di-camera-app` 常驻约 75% 单核，空闲内存 6–10 MB；`800×480` 软件 JPEG 编码约 35 ms/帧（47–61 ms 含合成）；`800×480` 逐像素 YUV→RGB→混合→RGB→YUV 曾估 15–25 ms（推断未实测）。NEON 可用（daemon 构建已用 `-mcpu=cortex_a9 -mfpu=neon`，libjpeg-turbo SIMD 与 NEON 块哈希已实机验证）。
- QView 每个像素要做 1 次 YUV→RGB + 1 次 9³ 三线性（3 通道 × 7 次 lerp + 8 次查表）+ 1 次 RGB→YUV，指令数明显高于单纯颜色换算；按逐个 2×2 块标量定点 C `-O2` 估 **150–250 cycles/px**：

| 分辨率 | 像素 | 150 cycles/px | 200 cycles/px | 250 cycles/px |
|---|---:|---:|---:|---:|
| 720×480（3:2） | 345,600 | 74 ms | 99 ms | 123 ms |
| 800×450（16:9） | 360,000 | 77 ms | 103 ms | 129 ms |
| 480×480（1:1） | 230,400 | 49 ms | 66 ms | 82 ms |

- 宿主机（zig `-O2`）对照 13 ms/帧（720×480）只能说明算法常数不算离谱，不能换算 ARM cycles。
- **判定阈值建议**：单帧日志 `ms` ≤ 150 ms 可接受（普通单拍一次性出图延迟约 0.1 s）；> 250 ms 或每拍触发多帧导致背压 → 先看是否触发次数误解，再做 NEON 化（按 40–80 cycles/px 估 20–45 ms/帧，需另写并实机测）；若仍不够再重评估路线 A。P1-6 先确认每张照片 QViewReady 触发次数是决定性输入。
- 首帧另有 SD 读表开销（4,380 B + selection 文本，exFAT 上可能数十 ms），按 stamp 缓存后续帧只做 `stat`（/var/run 与 SD 路径各一次）；`ms` 日志会把这段算进去，便于判断。

### 3.5 接入点与安全护栏（草稿已实现）

- **挂载**：loader 把 `libcapture + 0x48ed78`（`.rel.plt` 中 `Publish(ulong,long,CCapImage*)` 的 `JUMP_SLOT`）改写为 `region + blob.entry`（`qview_publish_hook`）；映射经 `mmap2`（RW、匿名）→ `poke` → `cacheflush` → `mprotect(R-X)`，与照片 LUT/S2 loader 同一套纯 syscall 方案。
- **精确过滤**：包装函数只处理 `__builtin_return_address(0) == libcapture + 0x1fda50 && event == 0x02010006 && image != NULL`；同库另外两个 `Publish(0x02010006,0,image)` 调用点（`0x245574/0x245984`，LR 为 `base+0x245578/0x245988`）直接原样尾调 `original_publish = base+0x30148c`。
- **时序**：处理发生在 `QViewReady::onExecute` 调 `Publish` 之前、`Publish` 同步返回后的 `FreeAddress` 之前；只就地改 `dst` image 当前有效像素（Y+UV），不替换 buffer 指针、不分配/释放（`qv_lock` 为纯用户态原子，无内核锁），不调用 IPCM/IPCS。
- **Fail-open 护栏**：`image` 指针先 `mincore` 映射检查；校验 `w/h` 偶数且在 64..1024、`w*h≤1e6`、`gw≥w`、`gh≥h`、`fmt=2/ycc=2/pack=0/atype=7`、`bid∈{8,0x00010006}`、`virt` 非 0 且偶、stride ≤4096、Y 区结束 ≤ UV 起点、总跨度 ≤ `max_span`（默认 1 MiB）、UV 区实际映射；任一项失败 → 不改像素直接原流程；`strength=0`/selection 缺失/表校验失败 → 不改像素。
- **状态与回滚**：`status` 永远只读（不 attach）；`apply` 失败自动回滚 GOT/释放新映射/删除 state；`restore` 先 disarm（`config.mode=0`）再回写保存的原 GOT 字并回读校验；映射不 unmap（保留至重启）；blob 的 build tag 与 loader 编译期常量不一致拒绝加载。

### 3.6 与现有 LUT 引擎 / 网页协议如何衔接

- **复用同一个选择文件**：QView blob 只读 `/var/run/nx300m-lut-selection`（`<代次> <绝对表路径> [strength 0-100]`），解析/校验/缓存规则与 `lut_ram_blob.c`、S2 预览一致；路径必须位于 `<root>/looks/` 下且以 `table.d4lut` 效果为准，草稿额外拒绝 `table-stock3d.d4lut`。因此现有着色/风格面板或 `lut_engine.arm` 只要更新该文件，**下一次 QView 自动生效**，无需新协议、无需重放 loader、无需重启相机；`strength` 同步生效（0 = 不改像素）。
- **选择语义**：采用“已提交/仍出片使用的” `nx300m-lut-selection`，使 QView 与保存的 JPEG 外观一致。上游 mod 的 HUD 热预览用另一个文件 `/var/run/nx300m-lut-preview-selection`（`NX_HUD_RAM_SELECTION`，`lut_engine.c:178`），本方案**不读**它；若未来希望“拨盘热预览中的临时表也反映到 QView”，只需在 blob 中加一个可选回退路径，不影响当前架构。
- **与 S2/照片引擎独立**：不共享内存、不挂钩同库其它 GOT/虚表；照片 LUT（libiq/libudd）与 S2（20 个 hook/信号量）可同时存在；`--root /mnt/mmc/nx300m-mod` 与仓库/现有 mod 目录一致。
- **可选可观测性（非必需）**：`apply` 写 `/var/run/nx300m-qview-status.json`（mode/layout/region/build）；QView 日志 `/tmp/qview-probe.log`（或 `--log` 指定）为 JSONL。网页/daemon 以后若要显示 QView LUT 状态，可加只读端点读这两个文件；不影响现有 API。
- **选择文件变更测试注意**：P2 若要临时改 selection 验证效果，先备份原文件内容（P1-1 已备份到 `/tmp/qview-selection.backup`），测完写回；不要删除用户选择。

---

## 4. `qview-draft/` 草稿清单与编译/部署命令

### 4.1 目录与文件

```
D:\nx300work\out\qview-draft\
├─ qview_lut_core.h                 参考核心 + 新增就地处理（qv_process_image_inplace）
├─ blob\
│  ├─ qview_blob.c / .h / .ld       去 scratch 的 ARM RAM blob（probe/lut/passthrough）
│  └─ build_qview_blob.py           zig/clang 编译 + 重定位审计 + 生成 loader/qview_blob_build.h
├─ loader\
│  ├─ qview_live_loader.c           新建：status/apply/restore（ptrace 注入 + GOT 补丁 + 恢复）
│  ├─ qview_blob_build.h            生成物（当前源码 build tag = 3142279018，重编会自动刷新）
│  ├─ qview_stock.h / gen_qview_stock.py   原厂 1.45 sha256 与关键字节指纹
│  ├─ live_loader_core.h / crt0_arm.S      与仓库 lut-port 逐字节相同的共享骨架
├─ pc\qview_pc_test.c               核心对照测试（scratch vs 就地、NV21、超时、stride、bench）
├─ scripts\build_on_box.sh          在构建机编译 blob + loader + PC 测试
├─ scripts\camera_p1.sh             相机侧 P1 助手（precheck/status/apply-probe/apply-lut/restore/log）
└─ testdata\table.d4lut             nx300-hard-mono 测试表（4,380 B）
```

> 说明：草稿尚未编译；本轮未运行任何本地/远程编译器。`qview_blob_build.h` 的 tag 是按 `build_qview_blob.py` 相同算法对草稿源码预计算的；若你改动了 `blob/qview_blob.c|h`、`qview_lut_core.h`、`blob/qview_blob.ld` 或 `build_qview_blob.py`，重跑构建脚本会自动改写它。

### 4.2 编译命令（只在远程构建机 `zui@192.168.1.119` 执行）

准备：构建机已有 `/home/zui/nx300build/zigwheel/ziglang/zig`（zig 0.13，见 `out/tear-fix/build_remote.sh`）、`/home/zui/nx300build/sysroot/lib/libc-2.13.so`、`arm-linux-gnueabi-gcc`、`qemu-arm`；`build_qview_blob.py` 需要 `python3` 的 `pyelftools` 与 `capstone`（脚本第 0 步会自检）。

```powershell
# 1) Windows 本机：把草稿推到构建机（repo tools，SFTP）
python D:\nx300work\nx300-mod\tools\push.py `
    D:\nx300work\out\qview-draft /home/zui/nx300build/qview-draft

# 2) 让构建机执行编译脚本（脚本内先编 blob，再写 loader/qview_blob_build.h，再编 loader，最后跑 PC 测试）
python D:\nx300work\nx300-mod\tools\ssh.py -f D:\nx300work\out\qview-draft\scripts\build_on_box.sh
#    或：ssh zui@192.168.1.119 'bash /home/zui/nx300build/qview-draft/scripts/build_on_box.sh'
```

脚本实际执行的核心命令（如需手工在同一构建机复现）：

```bash
# --- blob（无 libc 的 ARM RAM blob；PATH 里要有 zig 或 clang+ld.lld）---
cd /home/zui/nx300build/qview-draft
PATH=/home/zui/nx300build/zigwheel/ziglang:$PATH \
  python3 blob/build_qview_blob.py --out out/blob
# 期望输出 JSON: "problems": [], "no_dynamic_or_relocations": true, "size": 约 24–28 KB

# --- loader（相机 glibc 2.13 ABI；-nostdlib + crt0_arm.S + 相机 libc）---
arm-linux-gnueabi-gcc \
  -std=gnu99 -O2 -Wall -Wextra \
  -march=armv7-a -mfloat-abi=soft \
  -D_TIME_BITS=32 -D_FILE_OFFSET_BITS=64 \
  -fno-stack-protector -fno-pic -no-pie \
  -nostdlib -nostartfiles -Wl,-e,_start \
  -Wl,--dynamic-linker=/lib/ld-linux.so.3 \
  -Wl,-z,defs \
  -Iloader -Iblob \
  loader/qview_live_loader.c loader/crt0_arm.S \
  /home/zui/nx300build/sysroot/lib/libc-2.13.so -lgcc \
  -o out/qview_live_loader.arm

# --- PC 对照测试（宿主 + qemu-arm 功能对照）---
gcc -O2 -std=c99 pc/qview_pc_test.c -o out/qview_pc_test
./out/qview_pc_test testdata/table.d4lut 100 out/preview
# 判读：all_inplace_equal=1；scratch/inplace 输出一致；NV21 diff=0；
#       scratch timeout untouched=1；inplace timeout partial=1；strided layout equal=1
arm-linux-gnueabi-gcc -O2 -std=c99 -static pc/qview_pc_test.c -o out/qview_pc_test.arm
qemu-arm out/qview_pc_test.arm testdata/table.d4lut 100   # 只作功能对照，不作真实耗时依据
```

回传产物到本地（示例）：

```powershell
python D:\nx300work\nx300-mod\tools\pull.py `
    /home/zui/nx300build/qview-draft/out/qview_live_loader.arm `
    D:\nx300work\out\qview-draft\out\qview_live_loader.arm
python D:\nx300work\nx300-mod\tools\pull.py `
    /home/zui/nx300build/qview-draft/out/blob/qview_blob.bin `
    D:\nx300work\out\qview-draft\out\blob\qview_blob.bin
```

### 4.3 相机上传与 P1 执行命令（参考；只写 `/tmp/qview/`）

```powershell
# Windows：部署到相机 /tmp/qview（repo pipe.py 只允许 /tmp 或 /mnt/mmc，自动 md5 + 备份）
python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\qview-draft\out\qview_live_loader.arm --dest /tmp/qview/qview_live_loader.arm
python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\qview-draft\out\blob\qview_blob.bin --dest /tmp/qview/qview_blob.bin
python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\qview-draft\scripts\camera_p1.sh --dest /tmp/qview/camera_p1.sh
```

相机侧（telnet root 或 `tools/cam.py`）：

```sh
chmod 755 /tmp/qview/qview_live_loader.arm
sh /tmp/qview/camera_p1.sh precheck      # 只读基线 + 备份现有 selection 到 /tmp
sh /tmp/qview/camera_p1.sh status        # 只读准入；必须全部 true / target_writes:0
sh /tmp/qview/camera_p1.sh apply-probe   # 只读像素探针（probe 模式）
#   → 手动单拍 3:2 一张；再看日志
sh /tmp/qview/camera_p1.sh log
#   → 再分别拍 16:9、1:1、连拍；每次 log 后记录
sh /tmp/qview/camera_p1.sh restore       # 恢复原 GOT、删除 state
sh /tmp/qview/camera_p1.sh status        # 确认 slot_original:true / qview_hook_active:false
```

P2（P1 通过后）最小 LUT 验证示例（`LAYOUT` 用 P1-6 结论；默认 0）：

```sh
# 现有 /var/run/nx300m-lut-selection 已是某个 table.d4lut 时可直接测；否则先备份再临时写入（测完恢复）
sh /tmp/qview/camera_p1.sh apply-lut 0 250 200   # mode=lut, layout=0, max_ms=250, max_log=200
#   → 单拍一张 3:2，观察快速预览是否呈 hard-mono 黑白；log 看 {"event":"applied",...,"ms":..}
sh /tmp/qview/camera_p1.sh restore
```

（`apply-lut` 的可选参数对应 loader 的 `--layout/--max-ms/--max-log`；其它选项可直接调 loader：`--mode probe|lut|off`、`--log PATH`、`--max-span N`。P1 只做 probe，不改 selection。）

### 4.4 部署/回滚边界（再次强调）

- 只写 `/tmp`（tmpfs）、`/var/run`（tmpfs，state/status）和目标进程运行时内存；日志默认 `/tmp/qview-probe.log`；失败 worker 日志落 `/mnt/mmc/nx300m-qview-worker-*.log`（仅异常时，`O_SYNC`）。
- 不写 `/usr /etc /lib /bin /boot`；不动 `/mnt/mmc/autoexec.sh`；不碰 NAND/bootloader；不提交 git、不改仓库其它文件。
- 回滚：`restore` → 重启相机（彻底清空内存/tmpfs 改动）→ `rm -rf /tmp/qview /tmp/qview-probe.log`（按需保留日志证据）→ 如需恢复用户 LUT 选择：`cp /tmp/qview-selection.backup /var/run/nx300m-lut-selection`（仅当 P2 临时改过）。

---

## 5. 尚未验证的事项（P1/P2 必须确认后再写死）

1. **布局**：UV 平面精确起点（`w*h` / `gw*h` / `gw*gh` / 对齐值）、stride 是否等于 `GWidth`、UV 字节序 NV12 vs NV21、`gh` 在 hook 时是否已 `-4`（P1-6）。
2. **线程与频率**：QViewReady 所在线程/TID、每张单拍/连拍触发次数与间隔、首帧读表耗时、是否连续刷新（决定标量/NEON/路线选择）。
3. **色彩矩阵**：full-range BT.601 整数近似与 QView 实际 YCC 是否一致（P2 用彩色表/实拍对比；`nxui_live_frame.h` 自身也标注需校准）。
4. **`FreeAddress` 窗口与 pool 8 槽位数**：处理延长约 50–125 ms 是否造成连拍背压；`bid=0x00010006` 的触发场景。
5. **build 产物**：草稿尚未编译；`qview_blob.ld` 去掉了 scratch 预留，若链接器/诊断输出与预期不符（例如 code_size 跨页、audit 报禁止重定位）需按 `out/blob/build.log` 修正后再上机。
6. **与照片 LUT / S2 同载**：静态上无冲突（不碰 IPCS），但需 P2 与现有 loader 同载复验；若冲突先退回独立模式。
7. **看门狗**：与照片/S2 注入一样，attach 冻结期间可能触发重启；按已知经验关闭看门狗或缩短窗口，最坏重启恢复。

---

## 6. 2026-12-19 实测与 NEON 优化记录（P1 → P2 → P2b）

> 安全/约束：全程保持 `:8081` 硬件 `hwjpeg_proxy` 50fps（未切 sw），不改 `/mnt/mmc/autoexec.sh` 与 `/mnt/mmc/nx-t-ui2/*`，不写系统分区，不手工 dd/GOT，仅用本仓库 loader/blob；P2b 相机重启后由 autoexec 自动拉起 `:8081` hw 50fps 与 `:8082`（已确认 md5 `60f574d4ab597a0ed524418ddbaa0abf`）。**用户明确要求：保持原生 9³ LUT 表（729 节点）与 9³ 网格三线性插值，不做 17³ 或更大的重采样表。**

### 6.1 P1/P2 功能与 layout 结论（已完成）

- **layout（已实拍对照确认）**：`y_stride = GWidth`；Y 可见窗口 `oy*GWidth + ox`（h 行）；**UV 平面基址 `GWidth*(GHeight+4)`**；UV 可见窗口 `uv_base + (oy/2)*GWidth + ox`，chroma 行数 `h/2`、`uv_stride = GWidth`。3:2 `720×480/gh480/ox0/oy0` UV=348480；16:9 `800×450/gh530/oy42` UV=427200；1:1 `480×480、画布720宽、ox120/gh480` UV=348480。`gh` 已含 `-4` 语义（16:9 的 530=534-4 含上下 margin）。仅改可见窗口、不碰 margin/padding；`validate_view` 已加 span/映射校验。
- **触发**：每张单拍 1 次（`tid=282`，`bid=8`）；一般连拍 8 张 = 8 行、间隔 229–237 ms；`bid=0x00010006` 尚未触发覆盖。`/tmp/qview-probe.log` 已修为严格 JSON。
- **UV 顺序**：现场为中性白墙（UV≈0x80），NV12/NV21 无法由 P1/P2 区分；当前默认 **NV12（layout=0）**，待彩色场景确认。
- **P2 标量结果**：hard-mono（`1 /mnt/mmc/nx300m-mod/looks/nx300-hard-mono/table.d4lut 100`）3:2/16:9/1:1 均 `applied`；warm `ms`：3:2 430–462、16:9 368、1:1 335；冷首帧 658（SD 读表+建表约 +200）。保存的成片 JPEG 不受 QView LUT 影响（色度统计与对照一致，QView 仅改预览缓冲）。
- **读表优化**：新增 tmpfs 原始表缓存 `/tmp/nx300m-qview-table.cache`（存已验证 4380B raw 表 + table 路径/fstat64 时间戳；用 ARM EABI `fstat64=197` 直接 open+fstat+read，避免多余 stat/open 路径调用）；首次读 SD 后写缓存，后续新映射/restore 后首帧可只做一次 stat + tmpfs 读。**实测冷首帧 658→457 ms（省约 200 ms）；注意该缓存让“新映射首帧”不再是 SD 冷读，若要测真实 SD 冷读需先删缓存文件。** 构建数据中删除 `raw[]` 常驻缓存，改 512 cell 表（24,576B）。

### 6.2 性能诊断证据（NEON 首版为何只有 393 ms）

- **CPU 与负载**：`/proc/cpuinfo` BogoMIPS 1396（约 700 MHz）；`/proc/loadavg` 约 1.65–1.91；1 s `/proc/stat` 采样总 tick 106，其中 idle 仅 18（约 17%）；背景（hwjpeg 50fps、daemon、camera 其它线程）占用高。
- **QView 线程**：`tid=282`，comm `CBackEndQView10`，`nice=-14`（高优先级）；建有耗时日志 `ms` 基本是该线程自己的 CPU 时间，CPU 主频低 + 大指令数/依赖停顿是主因，不是主要被抢占。
- **向量指令确认**：blob `arm-linux-gnueabi-objdump -d` 确认生成 `vld2.16/vuzp/vqrdmulh.s16/vext/vdup` 等；v1 热点 `qv_pixel_y_cell` 为独立函数（0x240 B ≈144 条指令/像素，call/stack 传参+结果指针 + 标量 wrapper ~94 条 + NEON ~48 条），且 4 像素逐次调用，NEON 依赖链未并行。**v2 的循环体（0x3294–0x3670）反汇编为 247 条指令/2×2 块（≈61.8 条/像素），较 v1（144 条/像素 + 块开销）减少约 2.5–3×**；内层循环仅少量 stack reload，3 通道/4 像素由编译器高度交错。
- 结论：v1（24 KB cell 表逐像素）相对标量（4.4KB raw 逐像素）仅 ~10% 提升；**必须把 4 个像素并行化 + 向量化标量 wrapper，并消除函数调用/栈溢出**。

### 6.3 NEON 优化迭代与 bench

**方案（保持 9³ 表/效果完全不变）**：
1. **cell 表保持原生 9³**：由混合后的 9³ 节点展开 512 个 8 角点 cell（16B/通道/单元，共 24,576B），顺序 `[000,001,010,011,100,101,110,111]`；仍为原始 10-bit 0..1023 + Q15 分数，逐级 `VQRDMULH.S16`（b→g→r，与标量/旧版相同顺序与舍入）。
2. **4 像素并行**：每次处理一个 2×2 块；4 像素的 RGB/YUV 转换、轴索引/分数、cell 索引全部在 4-lane NEON 中完成；4 个 cell 的 8 角点各用 `VLD1.16 (Q)` 加载，用 `VTRN.16 + VZIP.32` 做 4×8 u16 转置得到 8 个“跨 4 像素角点向量”，再做 7 次 Q15 三线性 lerp（21 条 D 指令/通道处理 4 像素）。
3. **16-bit 精确 RGB↔YUV**：RGB→YUV 用 u16/s16 向量乘加（Y 和 <65280+128 不溢出 u16；U/V raw 范围 ±32640 fits s16；`VQADD.S16(raw,128)` 饱和仅发生在原公式最终 clamp 到 255 的边界，输出逐字节一致）。YUV→RGB 共享 `dr,dg,db` 4-lane 向量加 + clamp。
4. **输出**：4 像素 Y 用 `VQMOVUN.S16` 打包一个 u32 写回两行；U/V 用 4-lane 水平求和 + `(sum+2)>>2`；仅写可见窗口；超时检查仍每 2 行一次。
5. **节点输出 255 clip**：修正 `(v+2)>>2` 在 v=1023 时可能得 256 的边界（scalar/NEON 同步 clip 至 255；与旧 legacy 参考差 max 1）。

**构建/测试（构建机 `ZIG=/home/zui/nx300build/tear-fix/zigwheel/ziglang/zig`，`build_on_box.sh`）**：
- 新 loader sha256：`ca5fdaa5467df28b0c2d09a3287be83942330a67d0d65d754dd8f85e22c83090`
- 新 blob sha256：`6c4aec7c0cd18bc7671091121fe21a5b8057350a30b67f26367e63143212d856`
  （以上为安全加固前的 v2 构建；经 §7 审查加固后的最终产物为 loader `928530cd…` / blob `e7c293ec…`，测试均通过）
- blob size **53,248 B**（header：code 24,576 + data 28,672；`problems: []`，`no_dynamic_or_relocations: true`，build_tag 81786075）。较 P1 32KB 大 20KB（cell 表 24.5KB）；**9³ 数据未扩容**。
- 测试输出：`all_inplace_equal=1`、`strided layout rc=1/1 equal=1`、`crop_layout_ok=1`（3:2/16:9/1:1 `margins_ok=1 equal=1`）、`nv21 equivalent rc=1 diff=0`、`scratch timeout rc=0 why=4 untouched=1`、`inplace timeout rc=0 why=4 partial=1`、`hard-mono chroma_after=0.000`、`legacy_compare changed=8928 max_diff=1 mean_diff=0.0172`（518,400 bytes；即 1.72% 字节差 1，最大 1）。
- **bench（宿主机/qemu，仅参考，非相机实测）**：
  - 宿主 x86 scalar cell：720×480 26.15 ms
  - qemu-arm NEON v1（逐像素）：193.8 ms
  - qemu-arm scalar cell（4-pixel? 注意 qemu scalar 测试用非 NEON 编译）：720×480 128.1 ms
  - **qemu-arm NEON v2（4px 并行）：720×480 97.45 ms、800×450 101.5 ms、480×480 64.95 ms、640×480 86.65 ms**
  - 反汇编：新 kernel 内联进 `qview_publish_hook`（0x3728→含整个 hook 13.4KB？实际函数符号 0x3728 字节），NEON 静态指令 223 条，循环体由编译器大量交错 3 通道/4 像素，未见明显栈溢出。

### 6.4 P2b 上机（NEON 首版已完成，v2 待相机恢复）

- **v1 上机结果（旧产物 loader `8e836cc6…23c3` / blob `646f2eea…bef6`）**：`apply-lut 0 0 200` 成功（同时验证 `--layout 0|4` 与 `--max-ms 0` 解析修复；`--layout` 支持 `0=NV12/4=NV21`）；冻结窗口 0.297 s；3:2 首帧冷读表 `ms=457`（含缓存未建立前的 SD 读+建表，比 P2 658 省 200ms），warm 3:2 `ms=393`（另一次 420）；无重启、uptime 连续、`:8081` hw 保持；保存照片 `/mnt/mmc/DCIM/100PHOTO/SAM_0725+`（视现场命名）。
- **v2 上机未完成（阻塞）**：完成 v2 编译并将产物回传 `build_out/` 后，尝试先 restore 旧 hook 时发现相机 192.168.1.142 的 23/80/8081/8082/8781 全部不可达、ping 超时、ARP 无记录；持续等待 >3 分钟未恢复（疑似相机自动关机/掉电，无法远端唤醒）。**尚未上传 v2、尚未 restore 旧 hook、未测 v2 相机 ms。** 若相机已断电，`/var/run` 与 `/tmp` 为内存文件系统，重启后旧 hook/selection/`/tmp/qview` 自然清空（无残留）；若只是网络中断且进程仍在，则旧 v1 hook 仍可能存在，重连后必须先 `status` → `restore` 再更新。
- **重连后的 P2b v2 步骤（命令清单）**：
  ```sh
  # 本机：启动临时 HTTP（D:\nx300work\out\qview-draft）
  python -m http.server 8098 --bind 0.0.0.0 --directory D:/nx300work/out/qview-draft
  # 相机：上传并校验（若旧 hook 存在，先 restore/status）
  mkdir -p /tmp/qview && cd /tmp/qview
  wget -q -O qview_live_loader.arm http://192.168.1.175:8098/build_out/qview_live_loader.arm
  wget -q -O qview_blob.bin http://192.168.1.175:8098/build_out/blob/qview_blob.bin
  wget -q -O camera_p1.sh http://192.168.1.175:8098/scripts/camera_p1.sh
  chmod 755 qview_live_loader.arm camera_p1.sh
  sha256sum qview_live_loader.arm qview_blob.bin camera_p1.sh
  sh camera_p1.sh status           # 全 true、target_writes:0；若 qview_hook_active:true 先 restore
  sh camera_p1.sh restore; sh camera_p1.sh status
  rm -f /tmp/nx300m-qview-table.cache /tmp/qview-probe.log   # 测真实 SD 冷首帧时删；想测缓存命中则保留
  printf '1 /mnt/mmc/nx300m-mod/looks/nx300-hard-mono/table.d4lut 100\n' > /var/run/nx300m-lut-selection
  sh camera_p1.sh apply-lut 0 0 200      # max-ms 0 = 不限时；冻结窗口应 <0.4s
  # 自动拍照（保持 :8081 hw；st key s1/s2 或 daemon HTTP inject）：
  # 3:2、16:9（Fn→画幅）、1:1 各至少一张单拍；每张后 cat /tmp/qview-probe.log 记录 ms/帧数
  sh camera_p1.sh restore; sh camera_p1.sh status
  rm -rf /tmp/qview /tmp/qview-probe.log /tmp/nx300m-qview-table.cache /var/run/nx300m-qview* /var/run/nx300m-lut-selection
  # 校验 :8081 hw 50fps(PID/命令行)、:8082、:8781、md5、uptime 连续、相机 M 档 20M 3:2 单张 ISO3200 1/60 F3.5
  ```
- **若 v2 上机仍 >150 ms**：优先考虑再减少 wrapper/轴索引指令（8 像素 Q 向量化需权衡 8×8 转置成本）、cell 表三通道交错以单条 VLD3 装载减少地址计算、或把 24.5KB cell 表换 8-bit cell（12–16KB，降低 L1 压力，但节点量化误差需重新用 legacy 对比评估）；也可评估把表缓存到 L2/预取。若实测最优仍明显 >150ms，需向用户报告瓶颈归因（700MHz 单核 + 高背景负载、9³ 三线性固有 21 次 lerp/像素）再决定是否接受更高延迟或换路线。

### 6.5 相机状态/清理注意

- 最后一次只读确认（离线前）：相机在线、换新电池后电量 level 4、M 档 20M 3:2 单张 ISO3200 1/60 F3.5、`:8081` hw 50fps PID 809、`:8082/:8781/:80` 正常、md5 一致。
- 离线疑似自动关机发生在 v2 编译完成前；未执行任何 v2 注入/GOT 改写。恢复连接后按 §6.4 检查 `status`。
- 相机端遗留（若未断电）：旧 v1 hook（state `/var/run/nx300m-qview-live-265.state`、status json、selection hard-mono 100、`/tmp/qview` v1、`/tmp/qview-probe.log`、`/tmp/nx300m-qview-table.cache`）。若断电重启则 tmpfs 全清、软件恢复原厂；SD 未写任何文件（仅相机拍照新增 JPG，属正常测试产物）。

---

## 7. 卡死事件、离线安全审查与加固后的 P2b v2 实测（2026-12-19 晚）

### 7.1 卡死事件与最可能原因

- 事件：19:35 注入 NEON 首版（v1）hook 后未立即 restore；19:48 左右相机整机失联（ping/ARP 无响应），用户强制断电恢复。断电前最后正常日志为 3:2 帧 `ms=457`（冷）、`393`、`420`。此前标量 P2 每次拍完立即 restore，没有长时间驻留。
- 证据限制：断电清空了 RAM/tmpfs，`/tmp/qview-probe.log`、`/var/run` 状态与 worker 日志均未留存，无法确认唯一根因。
- **最可能原因排序（离线审查判断）**：
  1. **未经验证的 `bid=0x00010006` 路径被触发**：v1 `validate_view` 接受 `bid==8` 与 `bid==0x00010006`，但 P1/P2 只观测过 `bid=8`。0x00010006 的缓冲区尺寸/布局/所有者从未验证，若在长时间驻留期间（回放/其它 QView 路径/用户操作）出现，可能按错误 layout 写内存 → 堆/显示缓冲破坏 → 整机无响应。**已修复：只接受 bid=8。**
  2. **nice=-14 高优先级 QView 线程长时间/重复阻塞**：标量/v1 约 0.4s/帧的忙等在高优先级线程上，若长时间驻留遇到连续 QView 回调，可能造成 watchdog/缓冲池背压。v2 较快（但仍 136–286ms）；上机新规要求短驻留、立即 restore。
  3. loader restore 版本不匹配挂起：审查代码后未发现 restore 在不匹配时会改写目标（见 §7.2），且当时 `restore` 尚未执行（telnet 已不可达）；概率较低。
- **无法确认 100%**；因此 v2 仍按“实验性 hook、短时驻留”处理，不长期启用。

### 7.2 离线安全审查结论与修复

- **NEON v2/标量 cell 路径边界审查**：2×2 块循环 `by=0..h-2`、`bx=0..w-2`（w/h 必须偶数），只写可见窗口；`uv_offset` 已含 `ox/oy` 裁切；Y 可见末字节 `y_end <= uv_plane = gw*(gh+4)`；UV 可见末字节覆盖在 `canvas_total = uv_plane + uv_plane/2` 内（新增硬上界）；`gh` 偶数检查（新增）；cell index `0..511`、角点读取 16B 在表内；Q15 分数 0..256→32767；输出 `(v+2)>>2` 后 clip 255（scalar/NEON 同步）；`uv_order` NV12/NV21 读写索引一致。**未发现 kernel 越界写。**
- **blob 修复 1（关键）**：`validate_view` 仅允许 `bid==8`；拒绝 `0x00010006`（原因见 §7.1）。
- **blob 修复 2**：增加 `gh` 偶校验、`uv_end <= uv_plane + uv_plane/2` 理论画布大小检查（防止异常元数据使可见 UV 超出分配）。
- **loader 审查**：`restore` 在落到 `attach` 后先做 resident blob header shape/身份/映射检查（magic/abi/code_size/data/config/entry/MAP），不匹配时 `goto done`，不改 config/GOT；`existing` re-apply 在 blob code 不一致时拒绝；`detach_all` 对已 stop 线程始终 `PTRACE_DETACH(...,0)`（避免 SIGRTMIN+10 杀死进程）；`syscall_stop` 对未真正 stop 的情况保留 recovery worker 等待真实 stop（设计如此，不贸然 detach 运行中上下文）；`--max-ms 0`、`--layout 0|4` 解析已回归验证。本次 apply 冻结 0.370s、restore 0.150s，均无失败。
- **新增测试（`pc/qview_pc_test.c`）**：
  - **guard-page 测试**：mmap + 前后 PROT_NONE 页，让 buffer 末尾紧贴 guard page；覆盖 3:2、16:9、16:9-NV21、1:1、tiny 2×2、tiny oy/ox 裁切、tiny NV21；同时验证 margin 不变、结果与紧凑参考一致、以及 fake-clock 超时注入下 margin 不变且不触发 guard page。结果 **全部 `margins_ok=1 equal=1 timeout_margins_ok=1`**。
  - **极端表测试**：全 0 / 全 1023 节点 + 极值 YUV 帧，验证轴索引 0/8、分数 256、输出 clip 255、U/V=128；`edge_table_ok=1`。
  - **ASan/UBSan**：宿主机 `gcc -fsanitize=address,undefined` 跑全测试 `RC=0`，无报告。
- **最终加固产物**：
  - loader sha256 `928530cd19bd5abeeb56c8088884efdf95ed0f43184a18d9a2572e5395c68f10`
  - blob sha256 `e7c293ecd06e921ecce4957f1524785f500cba5d5e7f4ca4f32153ec69e4d055`
  - blob 53,248 B（code 24,576 + data 28,672；`problems: []`、build_tag 1432366535；仍为原生 9³ 表，未换 17³）。
  - 测试摘要：`all_inplace_equal=1`、`crop_layout_ok=1`、`guard_layout_ok=1`、`edge_table_ok=1`、`nv21 equivalent diff=0`、`legacy_compare max_diff=1 mean_diff=0.0172`、hard-mono `chroma_after=0.000`、超时 untouched/partial 语义通过；qemu-arm NEON bench 720×480 `96.35 ms`（仅参考，与相机实测差异大）。

### 7.3 加固后 v2 短时上机实测（P2b）

- 流程：强制断电后相机自动恢复原厂（`:8081 hw 50fps`/`:8082`/`:8781`/`:80`/`:23` 正常，md5 正确，电量 1500/level4）。先启动本机 4s 间隔连通性监控（`qview_r2/camera_monitor.log`），上传并 sha256 校验（loader `928530cd…`、blob `e7c293ec…`、script 17f75029…），precheck/status 全 true、target_writes:0；删除 table cache/probe log 后写临时 selection（hard-mono 100）；`apply-lut 0 0 200` → `rc=0`（`hooks_installed:true, mapping_reused:false, mode:2, layout:0`，冻结窗口 **0.370s**）。保持 hw 代理（全程未切 sw，未并发测流）。
- **实测帧日志**（完整 4 行保存在 `C:\Users\30128\Documents\Trae-CN\temp_20261211_01\qview_r2\p2b_v2_probe.log`）：

| 顺序 | 画幅 | 条件 | w×h | 日志 `ms` | 对比 |
|---|---|---|---:|---:|---|
| 1 | 3:2 | 冷首帧（无 tmpfs 表缓存，SD 读表+建 cell 表+处理） | 720×480 | **344** | P2 标量 658；v1 457 |
| 2 | 3:2 | warm | 720×480 | **286** | P2 标量 430–462；v1 393 |
| 3 | 16:9 | warm（16.9M 16:9） | 800×450 | **268** | P2 标量 368 |
| 4 | 1:1 | warm（3.3M 1:1） | 480×480 | **136** | P2 标量 335；**≤150 达标** |

- 每张单拍 1 行、`tid=282`、`bid=8`、`gen=1, strength=100`，无 timeout/skip；照片新增 `/mnt/mmc/DCIM/100PHOTO/SAM_0734.JPG`（3:2 冷）、`SAM_0735.JPG`（3:2 warm）、`SAM_0736.JPG`（16:9）、`SAM_0737.JPG`（1:1）。
- **是否达标**：1:1 136ms 达标；**3:2 286ms / 16:9 268ms 未达 ≤150ms**（较标量约 -27%~-38%，较 v1 3:2 -27%；冷首帧较 P2 658 降到 344 主要来自读表优化+NEON v2）。与 qemu bench 96ms 差约 3×，说明 qemu 不能作为相机时间预测。
- **驻留与恢复**：hook 驻留约 2.8 分钟（20:07 注入→20:10 restore），期间监控正常、无重启/无失联；拍完立即 `restore` → `rc=0`，冻结窗口 0.150s；随后 `status`：`slot_original:true`、`qview_hook_active:false`、`state_valid:false`、`config_mode:0`、`target_writes:0`。未复现卡死。
- **清理与最终状态**：已删除 `/tmp/qview`、`/tmp/qview-probe.log`、`/tmp/nx300m-qview-table.cache`、`/var/run/nx300m-qview*`、临时 selection；无 worker 日志残留；`:8081 hwjpeg_proxy`（PID 847，50fps）、`:8082`、`:8781`、`:80` 正常；hwjpeg md5 `60f574d4…`、start-hw-proxy md5 `aac3e3c7…`；uptime 连续（约 600→858s，无重启）；相机恢复 **M 档、20M 3:2、单张、ISO3200、1/60、F3.5**（通过菜单选回 20M 3:2、jog 调到 1/60，params+截图确认）。

### 7.4 结论、遗留与后续上机新规

- **结论**：加固 v2 在短时上机中稳定、无卡死；3:2/16:9 性能仍未达到 150ms 目标。当前可安全作为**短时实验性功能**（拍完立即 restore），不建议长期驻留启用；若要日常使用，需先进一步优化或用户接受 ~0.27s 的单拍快速预览延迟。
- **优化方向（若继续追 ≤150ms）**：8 像素 Q 向量化（需权衡 8×8 转置）、cell 表三通道交错减少地址/load、降低 axis/RGB↔YUV wrapper 指令；当前 247 指令/块（≈61.8/像素）在 700MHz 单核上实测 286ms 说明每指令平均周期很高，访存/依赖停顿是下一步重点（可考虑更紧凑 8-bit cell 表或分块表布局）。
- **仍待验证**：UV 顺序（NV12/NV21 需彩色场景）；`bid=0x00010006` 的真实布局与是否支持（当前安全起见拒绝）；与照片 LUT/S2 取景同载；`valid`/selection 变更在 hook 驻留期间的行为；连拍/burst 下多帧背压。
- **后续上机新规（强制）**：① 每次上机前启动本机连通性监控（3–5s），连续 2 次失败立即停止；② 全程 hw 代理、不切 sw、不并发占用 :8081；③ 注入后仅在分钟级内完成单拍 3:2/16:9/1:1，**拍完立即 restore**，绝不长时间保留 hook；④ 发现 10s 无响应/异常立刻停手，等待用户断电恢复；⑤ 恢复后按 status 复核原厂并清理 `/tmp/qview*`、`/var/run/nx300m-qview*`、selection 与缓存。

---

## 8. 第三轮离线性能优化记录（2026-12-19 晚，只离线/未上机）

### 8.1 热点测量与瓶颈

- v2 基线（加固后、上机 3:2 warm 286ms / 16:9 268ms / 1:1 136ms）：内层循环反汇编 **248 条指令 / 2×2 块**（NEON 185、ALU 38、MEM 20）；其中插值 21×`vqrdmulh.s16`（3 通道 ×7 级）、12×`vld1.64`、6×`vtrn.16`、6×`vzip.32`、vadd/vsub/vmin/vmax 大量。
- 实测指令数与相机 `ms` 不呈线性：v2 在 700MHz 单核约 248 指令/块却耗 286ms（≈200M 周期/86400 块 ≈2317 周期/块，CPI≈9），说明除指令数外还有明显的 NEON 依赖停顿/访存/目标机非 qemu 可建模因素；qemu-arm bench 只能作为改动前后相对参考。
- 原生 9³（729 节点）+ 三线性约束下，每 4 像素至少需 21 次 Q15 lerp（三次插值 7 次），是主要固定成本；在不改变插值算法/精度前提下大幅削减（2×）空间有限。

### 8.2 尝试的变体与结果（均为 qemu-arm NEON 720×480 bench，仅参考）

| 变体 | 热循环指令/块 | qemu 720×480 | blob 大小 | legacy 对照 | 结论 |
|---|---:|---:|---:|---|---|
| v2（上轮） | 248 | 96.35 ms | 53,248 B | max1 mean0.0172 | 基线 |
| **第三轮 A：10-bit cell + 微优化** | **235** | **90.60 ms** | **53,248 B** | max1 mean0.0172 | **最终采用** |
| 变体 B：8-bit cell channel-major（12KB 表） | ≈265 | 93.70 ms | 40,960 B | max1 mean0.0171 | 指令更多；仅作备选（若实机 L1 压力大再试） |
| 变体 C：8-bit cell corner-major + VLD3.8 | — | 105.40 ms | 40,960 B | max1 mean0.0171 | 寄存器压力/VLD3 开销，放弃 |
| 变体 D：8-bit cell padded 32B（VLD1Q R+G） | — | 95.20 ms | 45,056 B | max1 mean0.0171 | 比 B 慢且更大，放弃 |
| -O3 编译（10-bit） | — | 98.80 ms | 53,248 B | 同 A | 比 -O2 慢，回退 -O2 |

**A 版具体改动**：
1. **轴索引简化**：`i=min((pr>>8),7); frac=pr-(i<<8)`（`pr=8v+((8v+128)>>8)`），不再需要 compare/select（v=255 时自动得 `i=7, frac=256`）；省 ~3 指令/块和若干常量寄存器。
2. **去掉冗余 0..1023 输出 clamp**：Q15 凸组合插值结果数学上必在 [0,1023]，省 6 条 `vmin/vmax`（标量路径仍保留 clamp，结果一致；边界/全 0/全 1023 表测试通过）。
3. **UV 4 像素水平求和改 `vpadd_u16`**：`vpadd(U,V)` + 再 `vpadd` 直接在 lane0/1 得到 USum/VSum，取代 `vrev64+vadd+vext+vadd` 双份，省 ~6 条 NEON。
4. 内层循环 248→**235 条/块（-5.2%）**，qemu 96.35→**90.60 ms（-6.0%）**；800×450 94.35ms、480×480 60.35ms、640×480 80.50ms。
5. 8-bit 表实验确认：表减半（12KB）且 legacy 精度不变（`max_diff=1, mean=0.0171`），blob 可降到 40,960B；但每像素多 3 条 `vmovl.u8` 且循环指令升至约 265，qemu 反慢 3%，本轮未采用；若后续实机确认 L1/缓存是主因，可快速切换/对比该布局。

### 8.3 最终产物与测试

- **loader sha256**：`0fd901e760a290b7dd89eb445319b71f24dddd8db0cd85d4c2977d9eb2a5ccf8`
- **blob sha256**：`f2c279ff37627e46d6d5cd2c6a4f2921ddbbd8e87fb61ba2692a9b9f7891bf38`
- blob 大小 **53,248 B**（code 24,576 + data 28,672；build_tag 597800694；`problems: []`、`no_dynamic_or_relocations: true`）；仍为原生 9³ 表，未引入 17³。
- 安全加固保持：仅 `bid=8`、`gh` 偶数、UV/画布范围、可见窗口/(ox,oy)、NV12/NV21、超时软刹车、guard-page 测试。
- 测试全部通过：`all_inplace_equal=1`、`crop_layout_ok=1`、`guard_layout_ok=1`、`edge_table_ok=1`、NV21 `diff=0`、`legacy_compare changed=8928 max_diff=1 mean_diff=0.0172`、hard-mono `chroma_after=0.000`；宿主 ASan+UBSan `RC=0` 无报告；`build_out/` 已回传覆盖。

### 8.4 结论、预计实机效果与下轮短测步骤

- **结论**：第三轮在保持原生 9³/三线性与全部安全护栏下，指令数 -5.2%、qemu -6.0%，属于微优化提升；**预计相机实机 3:2 约 270 ms 左右**（v2 286ms），**无法达到 ≤150ms**。要达到 ≤150ms 需要约 2× 提升，在精确 9³ 三线性下需更激进重构（8 像素 Q 向量化 + 通道配对 Q + 更紧凑表/布局，理论收益约 15–25%）或改变插值/分辨率近似（会改变效果/精度，需用户明确同意）；建议先把本轮 A 版上机测实值，再决定是否继续投入。
- **下轮上机短测步骤（等 M 档子代理释放相机后，严格短驻留）**：
  1. 上传 `build_out/qview_live_loader.arm`（`0fd901e7…`）、`build_out/blob/qview_blob.bin`（`f2c279ff…`）、`scripts/camera_p1.sh` 到 `/tmp/qview/`，sha256 校验；`precheck` → `status`（全 true、target_writes:0）。
  2. 启动本机 4s 连通性监控；`rm -f /tmp/nx300m-qview-table.cache /tmp/qview-probe.log`；写临时 selection `1 /mnt/mmc/nx300m-mod/looks/nx300-hard-mono/table.d4lut 100`；`apply-lut 0 0 200`（确认 rc=0、冻结窗口 <0.5s）。
  3. 保持 `:8081` hw 50fps、不切 sw；依次单拍 3:2、16:9、1:1（长半按 S1 1s 更稳），每张读 `/tmp/qview-probe.log` 记录 `ms`、w/h、bid；与 v2（冷344/暖286、268、136）对比。
  4. 拍完立即 `restore` → `status` 复核原厂（slot_original:true、hook:false）→ 清理 `/tmp/qview`、`/tmp/qview-probe.log`、`/tmp/nx300m-qview-table.cache`、`/var/run/nx300m-qview*`、selection；校验服务/md5/uptime/相机设置（M 档 20M 3:2 单张 ISO3200 1/60 F3.5）。异常处理按 §7 新规。

---

## 9. 第四轮离线性能优化记录（2026-12-19 深夜，只离线/未上机）

### 9.1 方案：8 像素（两个相邻 2×2 块）Q 向量化

- 在 A 版（4 像素/2×2 块，235 条/块，90.60ms）基础上，将内层循环改为每次处理 **8 像素 = 水平相邻两个 2×2 块**（`bx += 4`）：
  - Y/UV→RGB、轴索引/分数、`(v+2)>>2`、RGB→YUV、UV 求和全部改 8-lane Q（`qv_axis8_neon`、`qv_rgb2yuv8_neon`、`qv_lerp8_neon`）。
  - 每通道一次 `qv_interp8_neon`：8 个像素的 cell 各用 1 条 Q 加载，再做两组 4×8 转置并用 `qv_join_lo/hi` 合成跨 8 像素的 8 个角点 Q 向量，随后 7 次 Q15 Q 插值（3 通道共 21 次 `vqrdmulhq.s16`）。
  - 尾列处理：当 `w % 4 == 2` 时 `bx1 = bx` 复制块 A（结果与写回同一地址，不越界；guard/tiny 测试通过）。
  - UV 指针外提：`pu = puv + u_idx`、`pv = puv + v_idx`，去掉内层每块动态索引/eor 切换。
  - 标量/非 NEON 路径同步用 `pu/pv` 指针；其余安全护栏（只 bid=8、gh 偶数、UV/画布上界、可见窗口裁切、NV12/NV21、超时软刹车）完全保留。

### 9.2 指令数与 bench 对比

| 版本 | 内层指令/批 | 每像素指令 | qemu 720×480 | 相对 A 版 | blob |
|---|---:|---:|---:|---:|---:|
| A（第三轮，4 像素） | 235 / 4px | 58.75 | 90.60 ms | — | 53,248 B |
| **第四轮（8 像素 Q）** | **387 / 8px** | **48.375** | **76.15 ms** | **-17.7% 指令/像素，-15.9% qemu** | **53,248 B** |

- 其它尺寸 qemu：800×450 `79.75ms`、480×480 `51.10ms`、640×480 `68.10ms`（A 版分别 94.35/60.35/80.50）。
- 反汇编热点分类（387 条/8 像素）：`add 42, vorr 36, vadd.i16 34, vld1.64 24, ldr 21, vsub.i16 21, vqrdmulh.s16 21, vshl 13, vtrn 12, vzip 12, vmov.u16 12, lsr 11, vmov.i16 11, strb 10, vmin 9 …`。
- 仍存在的开销：`vorr 36`（`qv_join_lo/hi`/vcombine 配对寄存器拷贝）、`vstmia 4 + vldmia 4`（内层 NEON 寄存器溢出到栈）、`ldr 21`（标量/指针栈重载）。这些是下一步继续压缩的主要目标（如直接 8×8 转置避免 join 拷贝、降低活跃 Q 寄存器数量消除溢出）。

### 9.3 构建/测试/产物

- 构建机 `build_on_box.sh`：`RC=0`、`problems: []`、`no_dynamic_or_relocations: true`。
- **loader sha256**：`ab2506583c1672edf1dbca18c0c73b61f20412288250b5894f5f89632a59a689`
- **blob sha256**：`cdc7469539a659faa9069227c5e7d9a2b98859718669aa3a99b9866588e5746e`
- blob 大小 **53,248 B**（code 24,576 + data 28,672；未膨胀；仍为原生 9³ u16 10-bit cell 表，未用 17³）；`build_out/` 已回传覆盖。
- 测试全部通过：
  - `all_inplace_equal=1`、`crop_layout_ok=1`、`guard_layout_ok=1`（3:2/16:9/16:9-NV21/1:1/tiny 2×2/tiny oy/ox/tiny NV21 全部 `margins_ok=1 equal=1 timeout_margins_ok=1`）、`edge_table_ok=1`；
  - `nv21 equivalent diff=0`、hard-mono `chroma_after=0.000`、超时 untouched/partial 语义通过；
  - `legacy_compare changed=8928/518400 max_diff=1 mean_diff=0.0172`；
  - 宿主 ASan+UBSan `RC=0` 无报告；本机未连接/操作相机。

### 9.4 预计实机效果与下一步

- 按指令/像素 -17.7% 与 qemu -15.9% 估计，相机 v2 的 3:2 warm 286ms 有望降到 **约 235–250ms**（16:9 约 220–230ms、1:1 约 110–120ms），但**仍未达到 ≤150ms**。qemu 与相机实测比例不线性，必须上机短测确认。
- 若继续追 ≤150ms，优先处理 §9.2 指出的 `vorr 36` 与 8 条内层 NEON 溢出（`vstmia/vldmia`）：目标是把 387 条/8px 再降到 ~300 以下，同时保持 9³ 精确三线性；否则需用户同意放宽插值/精度（如近似/降阶），单纯微调已接近边际。

---

## 9. 第四轮离线优化：8 像素 Q 向量化（2026-12-19，仅离线/未上机）

### 9.1 方案

- **一次处理 8 像素**（横向两块 2×2：2 行 ×4 列，lane 顺序 `[块A 4 像素, 块B 4 像素]`），全部计算在 128-bit Q（8×u16/s16）上进行：
  1. **Q 版 8 像素插值**：每个通道对两组 4 像素 cell（`[3][512][8]` 10-bit u16，layout 不变）做两次 4×8 转置，再把两半 D 拼成 Q 角点向量；每通道 7 级 Q15 `vqrdmulhq_s16`，3 通道共 21 条 Q 乘法处理 8 像素（v3 为 21 条 D 处理 4 像素 → 每像素插值指令减半）。
  2. **Q 版 wrapper**：YUV→RGB（add/max/min）、axis 索引/分数、cell index、`(v+2)>>2`/clip、RGB→YUV（`vmulq_n/vmlaq_n/vqaddq`）全部 8 通道一次完成；UV 平均按低/高 4 通道分别 `vpadd`；8 个 Y 输出用 `vqmovun_s16` 一次压低。
  3. **Y 字节组装优化**：由两条 4 字节 `__builtin_memcpy` 加载上下行（对齐/非对齐由 ARMv7 unaligned LDR 支持）→ `vdup_n_u32` + `vzip_u16` 得 8 像素字节 → `vmovl_u8`；替代原先 vcreate_u64 被编译器展开的大量标量移位/插入指令。
  4. **宽度模 4 余 2 处理**：`bx` 步长 4，若最后不足 4 列（`bx+2>=w`）则块 B 复制块 A 的加载/计算/写回（重复写同值，不越可见窗口/margin），**无需第二套代码路径**；guard-page 测试覆盖 w=2/w=4/16:9/1:1/NV21。
  5. 保持原生 9³ 精确三线性、10-bit cell、可见窗口/(ox,oy)、NV12/NV21、仅 `bid=8`、`gh` 偶数、UV/画布上界、超时软刹车。

### 9.2 结果对比（qemu-arm NEON，仅参考）

| 版本 | 热循环指令 | qemu 720×480 | 800×450 | 480×480 | blob |
|---|---:|---:|---:|---:|---:|
| v2（第2轮） | 248 / 4px 块 | 96.35 ms | — | — | 53,248 B |
| v3（第3轮微优化） | 235 / 4px 块 | 90.60 ms | 94.35 ms | 60.35 ms | 53,248 B |
| **v4（第4轮 8px Q，-O2）** | **410 / 8px ≈205/块** | **75.7–76.6 ms** | **79.6 ms** | **50.95 ms** | **53,248 B** |
| v4 + `-O3` | — | 76.15 ms | — | — | 53,248 B |

- 热循环 235→205 指令/块（**-12.8%**）；qemu 90.60→~76ms（**-16%**）；host x86 720×480 26.3ms。
- 反汇编仍见约 36 条 `vorr`（vcombine 拼 Q 角点的寄存器搬移）、约 22 条栈标量重载及少量 Q spill（`vstmia/vldmia`），是后续可继续优化点（真正 8×8 单级转置或 helper 拆分）。

### 9.3 最终产物与验证

- **loader sha256**：`bef0849ae6fac514b34f6de411e3736a6c0b3c344cd30ea49e2bdab65b39968d`
- **blob sha256**：`b00b835600d0be17b267d0ab8a1938682f9ea2c699cfc26cdcbe0df26cf881a2`
- blob 大小 **53,248 B**（code 24,576 + data 28,672；build_tag 3131637855；`problems: []`、`no_dynamic_or_relocations: true`）；`build_out/` 已回传覆盖。
- 测试全过：`all_inplace_equal=1`、`crop_layout_ok=1`、`guard_layout_ok=1`、`edge_table_ok=1`、NV21 `diff=0`、`legacy_compare changed=8928 max_diff=1 mean_diff=0.0172`、hard-mono `chroma_after=0.000`、超时语义通过；宿主 ASan+UBSan `RC=0`。
- 预计实机：v3 实测未做；按 v2（3:2 286ms）及 v4 指令/qemu -16% 估算，**3:2 约 230–240ms**，仍高于 150ms 目标但比 v2 改善明显；需上机短测确认（相机当前由 M 档子代理串行使用）。上机步骤同 §8.4，使用本 §9.3 新 sha256。

---

### 附：关键偏移速查（`libcapture-fw-slpcam-nx300.so`，文件/虚拟偏移；运行时 = base + 偏移）

| 符号/位置 | 偏移 | 说明 |
|---|---:|---|
| `CCapturePublisher::Publish(ulong,long,CCapImage*)` | `0x30148c` | `original_publish` |
| `Publish` PLT 桩 / GOT 槽 | `0x13670c` / `0x48ed78` | `.rel.plt` JUMP_SLOT；初值 `0x132c3c`(PLT0)，解析后 `base+0x30148c` |
| `CCallbackQViewReady::onExecute` | `0x1fd80c` | done callback；内部 `0x1fda4c` 调 Publish，返回点 `0x1fda50`（`qview_return`）；`0x1fdb00` 调 FreeAddress |
| QView 事件号 | `0x02010006` | `Publish(0x02010006, 0, dst)` |
| 其它同事件调用点返回地址 | `base+0x245578` / `base+0x245988` | 非 QView 路径；靠 LR 过滤放行 |
| `CCapImage` getter 偏移 | 见 §0 第 2 条 | `getGWidth 0x158e4c`、`getGHeight 0x158e74`、`getWidth 0x15e200`、`getHeight 0x15e228`、`getOffsetX 0x15e250`、`getOffsetY 0x15e278`、`getImageFormat 0x15e2a0`、`getYccFormat 0x158ec4`、`getYccPackType 0x197da8`、`getBuffer 0x15e390`；`CCapBuffer`: `getAddressType 0x158df8`、`getTopAddress 0x1596a4`、`getTopVirtAddress 0x159758`、`getBufferId 0x1fea0c` |
| 选择文件 | `/var/run/nx300m-lut-selection` | `<代次> <root>/looks/<look>/table.d4lut [0-100]` |
| 原厂样本 sha256 | `libcapture c8daff58…059030f2`、`libc-2.13 a3605b6e…d284bb13`、`app 05fe6c9e…fbe8f78` | 见 `loader/qview_stock.h` |

---

## 10. 第五轮：v4 实机测量、v5 变体实验与 v6（cpu_ms 诊断，2026-12-19 夜）

### 10.1 上机结论与工具发现

- **v4 实机实测（3:2 720×480，单拍 1 帧，tid=282，bid=8，无 timeout）**：`ms=226`（v2 同场景 286 ms，**-21%**；qemu 75.7–76.6 ms → 实机/qemu ≈ 2.95×，与 v2 的 2.97× 一致）。
- **缩放规律**：v2（248 条/4px 块，62 条/px）→ 286 ms；v4（387 条/8px，48.4 条/px）→ 226 ms。**实机耗时与热循环指令数近似线性（≈13.5 ns/指令 ≈ 9.5 cycles@700MHz）**。这解释了 qemu 只能做相对参考，也说明降低指令数是唯一杠杆；同时尚未排除“被抢占/nice 份额”占比（下一节诊断）。
- **上机触发方式（重要）**：daemon 的 `/api/v1/input/inject?keydown=Super_L` 返回 200 但**无效**（OSD 不变、不拍照）；`/usr/bin/st key push|release|click s1|s2`（原厂 XTest 工具，需 `DISPLAY=:0`）**有效**——21:49–21:50 成功拍摄 SAM_0744/0745 并触发 v4 QView 日志。半按 s1 **不会改变 :8082 ui_pair 画面**（不能当注入生效判据）。
- **SD 卡仍损坏**：`/mnt/mmc/nx300m-mod` 等大量目录丢失（`ls` 报 No such file，dmesg `FAT_cache_get buf_bh is null`），`:8781` 未起；`autoexec.sh`（md5 `00d2f73e…`）、`nx-t-ui2`、`:8081` hw、`:8082` 正常。**测试表改放 `/tmp/nxq/looks/nx300-hard-mono/table.d4lut`（tmpfs），`QVIEW_ROOT=/tmp/nxq`，selection=`1 /tmp/nxq/looks/nx300-hard-mono/table.d4lut 100`，不依赖 SD mod 目录。**
- **相机断电**：约 22:10 用户反馈“相机没电关机了”。断电后 tmpfs（/tmp、/var/run）清空、GOT hook 随进程消失（无残留、无需 restore）。另一次 22:02 左右的重启/断电清空了 21:42 部署的 /tmp 文件。低电期间 `st key` 返回 0 但拍照无反应（dmesg 无新 FAT 错误、DCIM 无新文件），充电后需复测。

### 10.2 离线变体实验（全部保持原生 9³ 精确三线性；PC/qemu 测试全过）

| 版本 | 改动 | 热循环指令/8px | qemu 720×480 | 结论 |
|---|---|---:|---:|---|
| v4（第 4 轮） | 8px Q 向量化基线（channel-major cell 表 `cell[3][512][8]`） | **387** | 75.7–76.6 ms | **保持最快，实机 226 ms** |
| v5b | cell-major 48B 布局 + vtrn.16/32 转置（`cp[8]` 指针数组）+ 向量 offsets | 432 | ~76（波动 75.6–77.9） | 更差：`cp[8]` 引发大量 `vstmia/vldmia`/栈溢出；转置指令没减少（vorr 仍 36）。同时发现并修复转置映射错误（Q 寄存器 `vtrn.16` 是奇偶分道：`val0=[c0,c2,c4,c6]`、`val1=[c1,c3,c5,c7]`，`vtrn.32` 同理；修正后 all_inplace_equal=1、nv21 diff=0、legacy max_diff=1） |
| v5c | 回退 channel-major + 保持向量 offsets + 2 字节 Y/UV 写 | 403 | 74.35 ms | NQ +19（向量 offsets 反而多 13 条 Q 指令、常量重载 +4），更差 |
| v5d | v4 内核 + uv4 4 字节读 + 2 字节写（回退标量 offsets） | 397 | 76.25 ms | ARM +10（移位/掩码），不如 v4 的逐字节读写 |
| **v6（最终归档）** | **v4 内核原样 + blob 增加线程 CPU 时间诊断** | **387**（内核不变） | **76.60 ms** | 测试全过，作为下次上机候选 |

- 指令数统计工具注意：capstone 遇到非法/数据字会提前停止，必须 `md.skipdata=True` 才能完整解码（v5 首次分析因此误判“无 NEON”）。
- **cpu_ms 诊断（v6 blob 新增）**：`qview_handle()` 用 ARM EABI `clock_gettime(263, CLOCK_THREAD_CPUTIME_ID=3)` 记录处理前后线程 CPU 时间，日志新增 `"cpu_ms"` 字段（与 `ms` 并列）。用于区分：`cpu_ms ≈ ms` = 纯计算/缓存瓶颈；`cpu_ms << ms` = 被高优先级线程/中断抢占，可通过调度优先级优化。

### 10.3 v6 产物（build_on_box 全通过）

- **loader sha256**：`e5f7f2b5aa2bc4026e033c7b1ddf0ba91e751d9ab98eed0b8303e3fbb6fd226e`
- **blob sha256**：`0fa04d8321763db732d7c0bc2d364cb1aadc657b801c50ee3597d5f5ec73d051`
- blob 53,248 B（build_tag 3748385157；`problems: []`、`no_dynamic_or_relocations: true`；linear sweep 5448 = v4 5340 + cpu_ms 代码）。
- 测试：`all_inplace_equal=1`、`crop_layout_ok=1`、`guard_layout_ok=1`、`edge_table_ok=1`、`nv21 equivalent diff=0`、`legacy_compare changed=8928 max_diff=1 mean_diff=0.0172`；qemu NEON 720×480 76.60 ms、800×450 79.70 ms、480×480 51.05 ms、640×480 68.00 ms。
- 本地 `qview-draft/build_out/` 已覆盖为 v6（`qview_live_loader.arm`、`blob/qview_blob.bin`）；先前 v4/v5 的测试产物仅留作对照（`build_out/blob/qview_blob_v*.elf` 等，归档实验分支时已排除）。

### 10.4 相机恢复后的 v6 上机步骤（严格短驻留）

1. 先确认电池充足、uptime 正常；只读查看相机线程 nice 值（了解抢占来源）：
   `for t in /proc/$(pidof di-camera-app-nx300)/task/*; do echo "$(basename $t) $(awk '{print $2,$3,$19}' $t/stat 2>/dev/null)"; done | head -80`（取 CMD/nice/prio；注意 busybox 可能无 pidof，用 `/proc/*/cmdline` 找 pid）。
2. 部署（Git Bash 记得 `export MSYS_NO_PATHCONV=1`）：`pipe.py deploy` 上传 `build_out/qview_live_loader.arm`、`build_out/blob/qview_blob.bin` 到 `/tmp/qview/`；`scripts/camera_p1.sh` 到 `/tmp/qview/`；`testdata/table.d4lut` 到 `/tmp/nxq/looks/nx300-hard-mono/table.d4lut`。
3. 写 `/var/run/nx300m-lut-selection`：`1 /tmp/nxq/looks/nx300-hard-mono/table.d4lut 100`；`QVIEW_ROOT=/tmp/nxq`；`rm -f /tmp/nx300m-qview-table.cache /tmp/qview-probe.log`。
4. 启动 4s 连通性监控 → `apply-lut 0 0 200`（确认 rc=0）→ `DISPLAY=:0 /usr/bin/st key push s1` → sleep 1 → `push s2` → sleep 1 → `release s2` → sleep 1 → `release s1` → sleep 3 → `cat /tmp/qview-probe.log` → **立刻 restore + status**（详见 §7.4 新规）。
5. 判读：3:2 期望 `ms≈226`；看 `cpu_ms`：
   - 若 `cpu_ms` 接近 `ms`（≥85%）：纯计算/缓存受限 → 下一步只能手写汇编（预期 ~320 条/8px → 实机 ~185 ms）或与用户讨论放宽精度/效果；
   - 若 `cpu_ms << ms`（如 <70%）：抢占明显 → 评估处理期间将 QView 线程（tid=282）临时提到 nice -20 或 SCHED_FIFO（注意看门狗/卡死风险，需用户同意并短测）。
6. 清理（同 §7.4）；每次断电/重启后 /tmp、/var/run 全清，需重新部署。

### 10.5 遗留/风险

- 相机 SD exFAT 目录仍损坏：任何依赖 SD 上 `nx300m-mod` 的功能（`:8781` remote、`looks/` 仓库、P2 部署目录）暂不可用；建议 PC 上 `chkdsk X: /f`（勿格式化）后再复核。
- 150 ms 目标：在 700 MHz 单核 + 保持原生 9³ 精确三线性 + 现有 C 代码生成下，v4 226 ms 距离 150 ms 仍有 1.5× 差距；若 cpu_ms 显示非抢占主导，仅靠微优化无法达标，需要用户决策（接受 ~200 ms、允许近似插值如四面体/降精、或放行其他非常规手段）。
