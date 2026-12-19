# NX300（固件 1.45）快门上限（shutter limit）ptrace 单点方案

- 日期：2026-12-19（更新：远程构建机编译 + PC 单测通过；只读 `precheck`/`status` 通过；`apply 0` pass-through 通过；**`apply 5`（1/1000）实际限速通过并已 restore**，见 §11/§12）
- 范围：离线分析 + 草稿 + 构建机编译/单测，**未上机写、未占用 :8081、未改仓库其他文件、未提交 git**。
- 草稿目录：`D:\nx300work\out\shutter-limit-draft\`（`README.md` 有构建/上机命令；`build_out/` 有回传产物与日志）
- 上游参考：`D:\nx300work\nx300m-mod\runtime\shutter_limit.c`、`tools/build_shutter_limit.py`、`out/qview-draft/`（ptrace 骨架）
- 盘点依据：`out/nx300-porting-backlog.md` §2 #8、§3.1、§4 P3；`nx300-mod/docs/legacy/NX300_PORT_ANALYSIS.md` §9.4（LD_PRELOAD 不成立）

---

## 1. 结论摘要

1. **符号在 NX300 1.45 原厂库中存在且边界清晰**：`libiq-fw-slpcam.so` 导出
   `_ZN9CAeInfoIF16calcTvMaxCaptureEv`，base-relative `+0x2f8518`（20 B，5 条 ARM 指令），
   逻辑与上游 NX300M 的 stock 契约一致：`*(int16_t *)(this+0xc8) != 0 ? 208 : 200`（tv16）。
2. **唯一调用点**：`libiq + 0x2fa668`（`CAeInfoIF::AeUpdateProgramLineInfo`，`+0x2fa628`，748 B）里
   `bl 0x5b79c`；`0x5b79c` 是加载 GOT 槽 `libiq + 0x3c08cc` 的 PLT 桩。该 GOT 槽位于 libiq 的
   **rw-p PT_LOAD 段、无 RELRO**，文件初值为 `0x57300`（PLT0），解析后为 `base+0x2f8518`。
3. **推荐注入点 = GOT 槽改写**：把 `libiq + 0x3c08cc` 从 `base+0x2f8518`（或未解析的 `base+0x57300`）
   改写为注入 blob 的入口地址。**不写代码段、不需要 mprotect 文本页/清 icache**，恢复只需写回
   保存的原始 32 位字；blob 映射保留到重启，返回路径不会悬空。备选是函数头 8 B 绝对跳（需文本页
   `mprotect`/COW），仅在 GOT 路线实机异常时考虑。
4. **可行性判断：可行，推荐作为 P3 首个 ptrace 垂直切片**。移植骨架全部来自已验证的
   `out/qview-draft`（pid+starttime、ELF SHA-256、运行时字节指纹、全线程停窗、纯 syscall 远程
   `mmap2/cacheflush/mprotect`、失败回滚、restore 回读、120 s supervisor）。剩余最大不确定项是
   **运行时调用频率/生效时机**（Phase 1 `--select 0` 用只读计数器无行为改变地确认）与**设备库
   与本地样本是否逐字节一致**（Phase 0 只读确认）。
5. 产物：`out/shutter-limit-draft/`（核心逻辑头、blob、loader、PC 单测、构建/相机脚本、README）
   与本文件。

---

## 2. 证据链（NX300 1.45 本地样本）

样本来源（本地已有，未从相机拉取）：

| 文件 | 路径 | 大小 | 指纹 |
|---|---|---|---|
| `libiq-fw-slpcam.so` | `nx300work/camroot/usr/lib/libiq-fw-slpcam.so`（与 `nx300-lut-port/stock/`、`nx300-lut-port/smartfilter-s2/stock/` 同 md5） | 3,993,368 B | md5 `add0a4cda3aea79005a4a25cc64af4c7`<br>sha256 `430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76`<br>BuildID `bf50521cf70573a10a00ae938b78bf77f1847bea` |
| `di-camera-app-nx300` | `nx300work/camroot/usr/bin/di-camera-app-nx300` | 3,217,720 B | md5 `87d09dce457fb07fb5b1f8cc8831f9f7`<br>sha256 `05fe6c9e9bb95160567944fb01354b66f6b8a856f29cf5e2ec1b58d24fbe8f78` |
| `libc-2.13.so` | `nx300work/nx300-lut-port/stock/libc-2.13.so` | 1,197,388 B | sha256 `a3605b6ea309ef9fd5db3c30f85482a1fca4b38393e9c98a3be8a2bad284bb13` |

- 架构：`libiq-fw-slpcam.so` = ELF 32-bit LSB shared object, **ARM, EABI5, ET_DYN**, stripped，
  带 `.ARM.exidx`；所有偏移均为 **load bias 相对值**（ASLR 下由运行时 `/proc/pid/maps` 求 base）。
- 加载关系：`di-camera-app-nx300` 的 `DT_NEEDED` 含 `libcapture-fw-slpcam.so`（symlink →
  `libcapture-fw-slpcam-nx300.so`）；后者 `DT_NEEDED` 含 `libiq-fw-slpcam.so`；`libmm-photo.so`
  也 `NEEDED libiq-fw-slpcam.so`。因此相机进程启动后 libiq 必然已映射（实机仍由 Phase 0 的
  `/proc/<pid>/maps` 只读确认）。

### 2.1 符号与函数体

`.dynsym` 直接给出（stripped 但动态符号在）：

```
_ZN9CAeInfoIF16calcTvMaxCaptureEv   st_value 0x2f8518  st_size 20  STT_FUNC  (dynsym idx 1755)
_ZN9CAeInfoIF23AeUpdateProgramLineInfoEv  0x2fa628  size 748
_ZN9CAeInfoIF18AeUpdateSystemInfoEv       0x2fa9a0  size 800
_ZN3CAE14AeGetTvMaxCaptEv                 0x306344  size 16   (facade: GetInstance + AeProgramLine_GetMaxTv)
_ZN14CAeProgramLine22AeProgramLine_GetMaxTvEv 0x303734 size 12 (ldrsh [r0+0xf64])
_ZN11CAeSensorIF23AeChangeTvalue256ToUsecEi 0x2faf34 size 52 (tv16<<4 -> usec，上游探针同款)
```

反汇编 `libiq + 0x2f8518`（capstone ARM）：

```
002f8518: e1d00cf8  ldrsh r0, [r0, #0xc8]
002f851c: e3500000  cmp   r0, #0
002f8520: 13a000d0  movne r0, #0xd0      ; 208
002f8524: 03a000c8  moveq r0, #0xc8      ; 200
002f8528: e12fff1e  bx    lr
```

文件字节（20 B）：`f8 0c d0 e1 00 00 50 e3 d0 00 a0 13 c8 00 a0 03 1e ff 2f e1`。

语义核对：

- 单位 `tv16 = 16 * APEX Tv`（`Tv = log2(1/t)`）。上游 `shutter_limit.c` 的表
  `limits_tv16 = {0,94,111,127,143,159,175,191,200,207}` 对应 1/60…1/8000；
  `limits_us = {0,17039,8158,4079,2039,1019,509,254,172,127}`；
  `tv16=200 → 1e6/2^(200/16) ≈ 172.6 us ≈ 1/5792`，`tv16=208 → 122 us ≈ 1/8192`。
- 上游 `tools/build_shutter_limit.py` 的探针明确校验
  `raw == (flag ? 208 : 200)`，并验证 `AeChangeTvalue256ToUsec(tv16 << 4)` 与分母阈值；
  NX300 1.45 的该函数体与之逐条对应（同 `this+0xc8` 标志、同 0/c8/d0 常量）。
- 说明：NX300 的 `AeGetTvMaxCapt` 走的是 `CAeProgramLine::AeProgramLine_GetMaxTv`（读
  `[this+0xf64]`），不是本函数；本函数结果落在 `AeProgramLineInfo` 结构里（见下）。上游 hook
  的正是本函数，故沿用它作为“实际拍摄 AE program-line Tv 上限”的单点。

### 2.2 调用点（唯一）

对 `libiq` `.text` 做全量 `BL/B/BLX` 扫描：到 `0x2f8518` 的直接分支为 0；到 PLT 桩
`0x5b79c` 的 `bl` 只有 1 处：`0x2fa668`。

- `.rel.plt`：`r_offset = 0x3c08cc`，`R_ARM_JUMP_SLOT(22)`，symbol =
  `_ZN9CAeInfoIF16calcTvMaxCaptureEv` → GOT 槽 `0x3c08cc`。
- PLT 桩 `0x5b79c`：

```
0005b79c: e28fc603  add ip, pc, #0x300000
0005b7a0: e28cca65  add ip, ip, #0x65000
0005b7a4: e5bcf128  ldr pc, [ip, #0x128]!     ; ip+0x128 = 0x3c08cc
```

（校验：`0x5b7a4 + 0x300000 + 0x65000 + 0x128 = 0x3c08cc`。）

- 调用点反汇编（`0x2fa628` `CAeInfoIF::AeUpdateProgramLineInfo`）：

```
002fa658: mov r0, r4
002fa65c: strh r3, [r5]                  ; AeProgramLineInfo + 0
002fa660: strh r3, [r4, #0x46]
002fa664: strh r3, [r5, #2]
002fa668: ebf5844b  bl 0x5b79c           ; calcTvMaxCapture(this)
002fa66c: e6ff3070  uxth r3, r0
002fa670: mov r0, r4
002fa674: e1c434b8  strh r3, [r4, #0x48] ; CAeInfoIF + 0x48
002fa678: e1c530b4  strh r3, [r5, #4]    ; AeProgramLineInfo + 4
```

- 调用链（均在 libiq 内部，直接/尾跳）：

```
CAeInfoIF::AeUpdateSystemInfo  (0x2fa9a0, 800 B)
   0x2faafc: b 0x5aec0 (PLT stub of AeUpdateProgramLineInfo)      ; 尾调用
CAeInfoIF::AeUpdateProgramLineInfo (0x2fa628, 748 B)
   0x2fa668: bl 0x5b79c (PLT stub of calcTvMaxCapture)
CAeInfoIF::calcTvMaxCapture (0x2f8518, 20 B)
```

- `AeUpdateSystemInfo` 的上层调用者（libiq 内 BL 扫描）：

| 调用点 | 所在函数（dynsym） |
|---|---|
| `0x2f5340` | `CAeParamSet::AeParamSetInitSet(short)` `0x2f5328`（456 B） |
| `0x305b20` | `CAE::PushAe()` `0x305a40`（260 B） |
| `0x306cf8` | `CAE::aeLock()` `0x306cd4`（124 B） |
| `0x307100` | `CAE::aePreFlash()` `0x3070f4`（44 B） |
| `0x307518` | `CAE::aeCompControl()` `0x307498`（364 B） |

**静态取证边界（如实说明）**：在 `camroot/usr/lib`、`camroot/usr/bin` 全部 1,375 个 ELF 的
符号/字符串中，除 libiq 自身外没有按名称引用 `AeUpdateSystemInfo`、`AeUpdateProgramLineInfo`、
`AeGetTvMaxCapt`、`CAE::PushAe` 等符号的外部库；这些 `CAE::` 入口在 libiq 内被谁触发（可能经
函数指针/接口表、或由运行期 `dlsym`/回调触发）未能静态闭环。因此：

- 静态层面已确证“若 `AeUpdateProgramLineInfo` 被调用，则唯一经过 `calcTvMaxCapture`”；
- **运行时是否被调用、何时被调用**必须靠上机 Phase 1 的 blob 计数器（`--select 0` 零行为改变）
  确认；这也是把 Phase 1 设为“装 hook 但 pass-through”的原因。

### 2.3 GOT 槽属性（可写性）

程序头：

```
PT_LOAD off 0x0       vaddr 0x0       filesz 0x3b5834 memsz 0x3b5834 flags 5 (R-X)
PT_LOAD off 0x3b6000  vaddr 0x3be000  filesz 0x18974  memsz 0xa7820  flags 6 (RW)
PT_DYNAMIC off 0x3b70e8 vaddr 0x3bf0e8 ...
```

- 无 `PT_GNU_RELRO`，无 `BIND_NOW`；`0x3c08cc` 落在 RW 段 `[0x3be000, 0x465820)` 内。
- 文件偏移映射：`vaddr 0x3c08cc → file 0x3b88cc`（因 RW 段 `p_offset 0x3b6000 / p_vaddr 0x3be000`），
  文件内 4 字节为 `00 73 05 00` = `0x57300`（PLT0 地址，懒绑定初值）。
- 解析后（首次调用后）GOT 槽 = `libiq_base + 0x2f8518`。
- 运行时 loader 仍会校验：`/proc/<pid>/maps` 中该地址必须是 libiq 同一 inode/dev 的 `rw-p` 映射，
  且当前值只能是 `base+0x2f8518` 或 `base+0x57300`，否则拒绝替换。

### 2.4 代码字节指纹（loader/status 会校验）

| 校验点 | libiq 偏移 | 32 B 指纹（stock） |
|---|---|---|
| 函数体 | `0x2f8518` | `f8 0c d0 e1 00 00 50 e3 d0 00 a0 13 c8 00 a0 03 1e ff 2f e1 fc 06 d0 e1 1c 00 50 e3 90 00 a0 03` |
| PLT 桩 | `0x5b79c` | `03 c6 8f e2 65 ca 8c e2 28 f1 bc e5 03 c6 8f e2 65 ca 8c e2 20 f1 bc e5 03 c6 8f e2 65 ca 8c e2` |
| 调用点 | `0x2fa668` | `4b 84 f5 eb 70 30 ff e6 04 00 a0 e1 b8 34 c4 e1 b4 30 c5 e1 78 30 a0 e3 ba 34 c4 e1 b6 30 c5 e1` |
| libc SVC gadget | `libc.bias + 0xc12dc` | `00 00 00 ef f0 00 bd e8 01 0a 70 e3 1e ff 2f 31 43 51 fd ea f0 40 2d e9 6c d0 4d e2 00 96 a0 e1` |

（前 32 B 校验是 qview/lut loader 的既有惯例；`shutter_stock.h` 由
`loader/gen_shutter_stock.py` 从本地样本生成，已生成本地头文件。）

---

## 3. 方案

### 3.1 注入方式：GOT 槽改写（首选）

- 目标进程：`di-camera-app-nx300`（单一 PID；所有线程纳入停窗）。
- 注入物：freestanding ARM blob（header 64 B + text/rodata 映射 r-x + data/config 页 rw），
  完全由 loader 用远程 `mmap2(number 192, anon|private)` + `POKEDATA` 复制 + `cacheflush(0xf0002)`
  + `mprotect(125, PROT_READ|PROT_EXEC)` 写入匿名页；不触碰 `/usr`、NAND、autoexec。
- hook：`poke(libiq.bias + 0x3c08cc, blob_entry_addr)`；保存原 32 位 GOT 字到 tmpfs 状态文件。
- blob 入口 `shutter_calc_tv_max_hook(void *self)`（AAPCS 普通函数，`bx lr` 返回）：
  - `flag = self ? *(int16_t *)((char*)self + 0xc8) : 0`
  - `stock = flag ? 208 : 200`（逐条复刻 stock 语义）
  - `selection = config.selection; mode = config.mode`
  - `result = (mode==1 && 1<=selection<=9 && stock > limits_tv16[selection]) ? limits_tv16[selection] : stock`
  - 更新 config 中的诊断字段 `last_stock/last_result/last_selection/call_count/capped_count`
  - 返回 `result`。
- 为什么 GOT 而不是改函数头：
  - 唯一调用者经该 PLT 桩（已证），GOT 槽在 RW 段，无需改文本页/COW/清 icache；
  - 恢复只写回原始字，天然幂等；解析前后两种初值都兼容；
  - 缺点：若将来存在非 PLT 的间接调用（直接取函数地址调用），不会命中；当前静态证据
    表明只有 PLT 调用，且 `status` 的 `call_count` 会暴露问题。备选见 §5。

### 3.2 上限值来源（单开关）

- `apply --pid PID --blob FILE --select N`，`N ∈ {0..9}`：
  - `0` = hook 已装但 pass-through（返回 stock；计数器仍工作）——Phase 1 零行为改变验证；
  - `1..9` = 上游档位 `limits_tv16 = {0,94,111,127,143,159,175,191,200,207}`
    （1/60、1/125、1/250、1/500、1/1000、1/2000、1/4000、1/6000、1/8000；源 offsets 对应上游
    `shutter_limit.c` 与探针）。
- 落点：blob 的 config（`struct nx_shutter_config`，68 B，在 blob RW 数据页，init 由 loader 在
  复制 blob 前写入）。`apply` 已驻留时只原子改 config：先整结构写 disarm（mode=0,selection=0）
  回读，再 8 B 写 `{mode=1, selection=N}` 回读；不重新 mmap、不替换代码。
- 未来接入：网页 API/8781 或 `/var/run/nx300m-shutter-limit-request` 协议需另加“周期性刷新
  config”的小进程或 blob 轮询（本轮不做；本轮仅 CLI 单开关，保持最小垂直切片）。注意上游
  `/var/run/nx300m-shutter-limit-*` 桥依赖 ecore timer + `.so` 环境，不适用于 NX300；若要复用
  其协议，可让 8781/独立小工具收到请求后调用 `shutter_live_loader.arm apply ... --select N`。

### 3.3 护栏（全部落在 loader，沿用 qview 骨架）

| 护栏 | 实现 |
|---|---|
| pid + starttime | `task_identity` 读 `/proc/pid/stat` 第 22 字段；attach 前后与每线程 TID/starttime 比对；不一致失败 |
| 版本/指纹 | exe basename=`di-camera-app-nx300` + SHA-256（3,217,720 B）；libc-2.13.so SHA-256；libiq-fw-slpcam.so SHA-256（3,993,368 B）；blob header magic/abi/size/config_size/build_tag（源码 sha256 前 4 B） |
| 运行时映射校验 | `/proc/pid/maps` 内 libiq 基址由 offset 0 映射算 bias；GOT 槽必须覆盖在 libiq 同 inode/dev 的 rw-p 映射；blob 匿名页需 cover(rw)、code 需 cover(r-x) |
| 代码字节校验 | `libiq+0x2f8518`、`+0x5b79c`、`+0x2fa668`、libc SVC 四处 32 B 与 stock 比对；不匹配拒绝 |
| 槽现状校验 | 仅接受 `base+0x2f8518`（resolved）或 `base+0x57300`（lazy PLT0）；已驻留重入只接受 `state.entry` 或 `state.original_slot` |
| 状态一致性 | tmpfs `/var/run/nx300m-shutter-live-<pid>.state`（magic/abi/pid/start/bias/region/entry/config_offset/original_slot）；重入前校验驻留 blob 字节与 header 与当前 build 一致，不一致要求先 restore+重启 |
| 单开关 | 唯一可调参数 `selection`（0..9）+ `mode`（0/1）；非法值拒绝；blob 对越界 selection 视为 0 |
| 失败不写/回滚 | 准入全部在 attach 前完成（文件哈希不在停窗内）；任何失败：若已改 GOT 槽则写回 `prev_slot` 回读，若已 mmap 且未 hook 则远程 `munmap(91)`，已写 state 则 unlink（munmap 成功时） |
| restore 校验 | 先 disarm config（mode/selection=0）回读，再写回 `original_slot` 并回读相等；不接受未知槽值；删除 state；blob 映射保留（返回安全，重启清理） |
| 超时/冻结预算 | 父进程 `supervised_mutate` fork worker + 120 s deadline，超时发 SIGUSR1 让 worker 收尾并明确提示**不要杀 worker**；worker 内每次 `wait_stop` 1.5 s、`PTRACE_INTERRUPT` 回收；attach 采用 `PTRACE_SEIZE`+`INTERRUPT`，只接受 `PTRACE_EVENT_STOP`；detach 用 signal 0（避免 NX300 真实时钟信号重注入杀进程）；停窗 ms 与 EXIT rc/stage 全量写 SD worker 日志 |
| 不持久化 | 只写 `/tmp`、`/var/run`、SD worker log 与目标内存；不改 autoexec、系统分区；重启全部复原 |

---

## 4. 风险分析

### 4.1 看门狗 / 冻结 / 崩溃

- **停窗**：apply/restore 用 `attach_all` 暂停 di-camera-app 全部线程（qview/LUT loader 实机
  0.3–0.6 s 量级），本 loader 与之同构。所有 NAND 哈希（exe/libc/libiq 共 ~8.4 MB）在 attach
  **之前**完成；停窗内只做：读 maps、读 `/proc/pid/mem` 校验几处字节、几次 POKEDATA（几十~几百
  字节）、远程 mmap2/cacheflush/mprotect（仅首次 apply）。预计与现有 loader 同量级。
- **看门狗**：最大风险是停窗过长或 tracer 被中断时线程长停。由 supervisor 120 s 兜底 + worker
  不自杀机制处理；一旦超时，worker 会继续完成 restore/detach，**不要 kill**，否则相机可能冻结。
- **崩溃面**：
  - blob 只读 `self+0xc8`（stock 本身也读它）并写自己的 config；无 syscall、无文件 I/O、无
    堆/栈大对象；`self==NULL` 时退化为 flag=0 返回，不 deref。
  - 恢复路径安全：restore 不改代码、不 unmap blob 映射；即使某线程正从 blob 返回，映射与代码
    仍在，返回后下一调用走原 GOT 目标。
  - 首次 apply 失败在写 GOT 槽之前仅可能留下匿名映射，会尝试 munmap；写 slot 后回读失败会
    写回 prev_slot。
  - GOT 槽在懒绑定未解析时被改写：PLT 桩直接跳到 blob，不再触发 resolver；restore 写回
    `0x57300` 恢复懒绑定初值，后续首次调用由动态链接器正常解析。
- **行为副作用**：上限只会把最快快门变慢（result ≤ stock），不会加快；极亮场景可能过曝，属
  预期可逆；不改变测光、ISO、光圈与其他 AE 字段。

### 4.2 语义/定位风险

- 若实机 `libiq-fw-slpcam.so` 与本地样本不同（md5/sha 或字节指纹不符）→ loader 拒绝；
  需只读拉取设备库离线重算。**这是 Phase 0 的首要检查。**
- 若 `AeUpdateProgramLineInfo` 在 NX300 运行时不走（Phase 1 `call_count==0`）→ hook 无效果但
  无害；restore 即可。按 §5 重新定位（备选 hook 点）。
- 上限生效时机可能是下次 AE 程序线刷新（半按/切模式/重开取景/拍照前），不是瞬时；验收以
  `status` 计数器/`last_result` 为主，EXIF/OSD 为辅助。
- tv16 200/208 对应的实际机身档位显示（1/6000 vs 1/4000 等）以实机 EXIF 为准；上限档位表与
  上游一致，Phase 2 首选 `--select 5`（1/1000）差异明显、易观察。

### 4.3 与 QView / S2 / 拍照 LUT 并存

- QView：hook `libcapture-fw-slpcam-nx300.so` 的 `Publish` GOT 槽（`+0x48ed78`），有常驻 blob。
- 拍照 LUT：hook `libiq-fw-slpcam.so` 的 `ipcs_3d_lut` GOT（见 `NX300_PORT_ANALYSIS.md` §9.2）；
  取景 S2 LUT：hook `libcapture-fw-slpcam-nx300.so` 的 SmartFilter 链。
- 本方案：hook `libiq-fw-slpcam.so` 的 `calcTvMaxCapture` GOT 槽（`+0x3c08cc`）。
- 注意：
  1. 三者都依赖全线程 ptrace 停窗与相机内存驻留，**一次只做一个内存实验**；切换前先把上一个
     `restore` 并 `status` 确认。
  2. 本方案与拍照 LUT 同库不同 GOT 槽，理论上可共存，但 QView/拍照 LUT 有运行时 blob/性能
     开销与已知背压待优化（P4），本轮不与它们叠加，避免干扰定位与看门狗预算。
  3. 本 loader 的 state 文件名/日志/状态文件均用 `nx300m-shutter-*`，不与 qview/lut 冲突；
     restore 只恢复自己的 GOT 槽与 state。**不要**在 QView/S2 已加载且未 restore 时执行本方案。

---

## 5. 备选/回退方案（若 GOT 路线或调用点不成立）

1. **函数头改写（备选 1）**：在 `libiq+0x2f8518` 写 8 B 绝对跳（`ldr pc,[pc,#-4]` + blob 地址），
   先 `mprotect` 文本页 RWX、写完清 icache 再恢复 RX（或 `PTRACE_POKETEXT` 触发 COW，风险更高）。
   可覆盖任何方式进入该函数的调用，但需文本页写与指令缓存维护；仅当 GOT 路线异常或需要覆盖
   非 PLT 调用时使用；恢复需回写 8 B 原指令并清 cache。
2. **调用点/字段改写（备选 2）**：在 `AeUpdateProgramLineInfo` 的 `strh`（`0x2fa674`/`0x2fa678`）
   之后或参数检查点改写存储寄存器/字段（`r4+0x48` / `r5+4`）。更侵入、依赖寄存器上下文，
   不如 GOT/函数头干净，仅作调研。
3. **若 `call_count` 始终为 0（调用点未走）**：离线追查 `CAE::PushAe/aeCompControl/aePreFlash/
   AeParamSetInitSet` 的运行期调用者（接口表/函数指针），或用只读 ptrace 探针在
   `AeUpdateSystemInfo` 入口做一次性断点计数（会短暂停窗，需单独批准），确认真正的拍摄路径
   后再选 hook 点；也可改查 `CAeProgramLine::AeProgramLine_GetMaxTv` 字段（`[this+0xf64]`）
   的写入者作为替代上限点。

---

## 6. 上机步骤（只读 → 单开关试写 → 回滚）

### 6.1 只读确认（Phase 0，不 attach、不写）

1. 上传 loader/blob/脚本到 `/tmp/shutter/`（命令见 `out/shutter-limit-draft/README.md`，仅写 `/tmp`）。
2. `sh /tmp/shutter/camera_shutter.sh precheck`：
   - 记录 `/proc/uptime`、`/proc/<pid>/maps` 中 `libiq-fw-slpcam.so`、`libcapture-fw-slpcam*`、libc 行；
   - `md5sum /usr/lib/libiq-fw-slpcam.so` 应为 `add0a4cda3aea79005a4a25cc64af4c7`（sha256 同 §2）；
   - 确认 `/var/run/nx300m-shutter-live-*.state` 不存在（无残留）。
3. `sh /tmp/shutter/camera_shutter.sh status`（只读，不 ptrace）：
   - 必须满足 `camera_name=true`、`thread_identity_stable=true`、`maps_read=true`、
     `stock_iq_sha256=true`、`stock_libc_sha256=true`、`code_bytes=true`、
     `slot_in_stock_range=true`，`target_writes:0`；
   - 记录 `slot_calc_tv_max`（应为 `libiq_base+0x2f8518` 或 `+0x57300`）以及 `got_resolved/got_lazy`。
4. 任一不满足 → 不上机写，离线重算/拉库比对。

### 6.2 单开关试写（Phase 1：零行为改变；Phase 2：上限；需用户明确批准高风险实验）

1. **Phase 1 `apply 0`**（hook 安装但返回 stock）：
   `sh /tmp/shutter/camera_shutter.sh apply 0` → 记录 `EXIT rc=0`、`stop window ms`；
   `status` → `shutter_hook_active=true`、`state_valid=true`、`config_selection=0`、`ready=false`。
   取景/半按/A/S/P/拍一张后 `status`：
   - 期望 `call_count>0`、`last_stock∈{200,208}`、`last_result==last_stock`、`capped_count==0`；
   - 机身与原厂行为一致、uptime 连续。
   - 若 `call_count==0`：`restore` 并停止（按 §5 继续只读取证）。
2. **Phase 2 `apply 5`**（1/1000 上限；复用驻留映射，仅改 config）：
   `sh /tmp/shutter/camera_shutter.sh apply 5`；
   明亮场景 A/S/P 半按+拍照后 `status`：`mapping_reused=true`、`config_selection=5`、`ready=true`、
   `capped_count>0`、`last_stock=200 或 208`、`last_result=159`、`last_selection=5`；
   成片 EXIF/OSD 快门 ≤ 1/1000 s；取景/拍照/连接正常；`/proc/uptime` 连续；观察 30+ min。
   可选 `apply 7/9` 观察档位切换（`last_result=191/207`，具体是否被 stock 200/208 截断见计数器）。
3. 任何异常（重启/卡死/崩溃/取景异常/图片异常）→ 立即 6.3 回滚。

### 6.3 回滚

1. 正常回滚：`sh /tmp/shutter/camera_shutter.sh restore`；
   `status` 确认 `slot_in_stock_range=true`、`shutter_hook_active=false`、`state_valid=false`，
   GOT 槽回到 `base+0x2f8518` 或 `base+0x57300`。
2. 兜底：重启相机（所有 GOT/匿名映射复原；不持久化任何改动）。
3. 不要在 `restore` worker 运行期间 kill 它；若 `apply/restore` 超时，按提示保留 worker 等其
   恢复/卸载所有线程。
4. 测后如需关机/换电池：先 `restore` 再关机（状态文件在 `/var/run`，重启不保留，但保持
   “先回滚再关机”的统一实验纪律）。

---

## 7. 产物清单

```
D:\nx300work\out\shutter-limit-plan.md                 本文件（证据链/方案/风险/步骤）
D:\nx300work\out\shutter-limit-draft\
    README.md                                          构建/上机命令与分阶段验证
    shutter_limit_core.h                               共享决策逻辑/config 布局/hook body
    blob\shutter_blob.c .h .ld                          freestanding RAM blob（entry + .config）
    blob\build_shutter_blob.py                         blob 构建 + 重定位审计 + build_tag
    loader\shutter_live_loader.c                       status/apply/restore（GOT 改写）
    loader\live_loader_core.h                          从 qview-draft 原样复用
    loader\crt0_arm.S                                  从 qview-draft 原样复用
    loader\gen_shutter_stock.py + shutter_stock.h      本地样本指纹/偏移/字节常量生成器与结果
    loader\shutter_blob_build.h                        已生成 build tag（构建机重跑会刷新）
    pc\shutter_pc_test.c                               host/ARM 单测
    scripts\build_on_box.sh                            构建机编译/测试命令
    scripts\camera_shutter.sh                          相机端 precheck/status/apply/restore
    build_out\                                         构建机回传产物+日志（不覆盖源码）：
      shutter_live_loader.arm (34116 B)                  sha256 228ba6df…cdf775e
      blob\shutter_blob.bin (8192 B)                     sha256 70b82af0…f28bdc7af4 + .elf/.json/.o/build.log
      shutter_pc_test (x86, 20752 B) / shutter_pc_test.arm (600448 B)
      shutter_pc_test_win64.exe (162816 B, 本地 zig cc) / pc_test_local_win64.log
      build_on_box.log / pc_test_host.log / pc_test_qemu_arm.log / smoke.log / SHA256SUMS
```

ARM 产物在构建机 `zui@192.168.1.119` `/home/zui/nx300build/shutter-limit-draft` 编译（见 §9）；
本地用本机 zig 0.13.0 `zig cc` 编了 Windows x64 版 PC 单测并运行通过，另对回传的 ARM 产物做
sha256/md5 复核与 blob ELF 反汇编核验；本地未重新编译 ARM 产物。

---

## 8. 剩余不确定项与建议上机第一步

### 剩余不确定项

> 相机刚连续卡死两次，**暂停一切上机操作**；以下第 1–5 项全部待相机恢复/批准后再做。

1. 设备现场 `/usr/lib/libiq-fw-slpcam.so` 与本地样本是否逐字节一致（Phase 0 只读 md5/sha + loader
   `status` 的 `stock_iq_sha256`/`code_bytes`）。
2. `AeUpdateProgramLineInfo` 在 NX300 运行时是否被走到、触发频率与生效时机（Phase 1 `call_count`）。
3. 实际机身最快快门档位与 tv16 200/208 的 OSD/EXIF 对应；`--select 5` 成片与 EXIF 实测。
4. ~~C 草稿首次在构建机编译是否零告警/零错误~~ → **已通过（零错误/零警告，见 §9）**；仍待
   设备上验证 loader 的 `/proc` 准入、ptrace 附加、远程 syscall/GOT 读写、state/restore 实路径
   （目前仅 qemu 无相机 smoke 过启动/usage/不存在 pid）。
5. 首次 apply 真实停窗 ms 与 30+ min 热稳定/内存余量。

### 建议上机第一步（只读）

> 先确认相机已恢复稳定（不再卡死）且用户明确允许上机；本轮未接触相机。

1. 相机充电/稳定供电、空闲；确认 QView/S2/LUT 均已 restore（无 `qview-live`/LUT 注入状态）；
   不占用 `:8081`，不做重操作。
2. 上传 `/tmp/shutter/` 三件（loader/blob/脚本），执行
   `sh /tmp/shutter/camera_shutter.sh precheck` 与 `status`；
   验收 `md5sum /usr/lib/libiq-fw-slpcam.so` 与 `status` 的 `stock_iq_sha256=true`、`code_bytes=true`、
   `slot_in_stock_range=true`，记录 `libiq` base、`slot_calc_tv_max`、`got_resolved/got_lazy` 与 uptime。
3. 只读通过后，等用户明确批准再做 Phase 1 `apply 0`（零行为改变的 hook 验证）；任何一项只读
   检查不符则停止并拉库离线比对。

---

## 9. 构建与测试结果（2026-12-19 远程构建机，未操作相机）

### 9.1 环境与流程

- 上传：`out/shutter-limit-draft` → 构建机 `/home/zui/nx300build/shutter-limit-draft`
  （paramiko/SFTP，15 个源文件，117,064 B）。
- 构建机：`zui@192.168.1.119`，Debian 12 x86_64，`gcc 12.2.0`（host），
  `arm-linux-gnueabi-gcc 12.2.0`，zig `0.13.0`（`/home/zui/nx300build/tear-fix/zigwheel/ziglang/zig`），
  qemu-arm `7.2.22`，相机 sysroot `sysroot/lib/libc-2.13.so`。
- 命令：`bash scripts/build_on_box.sh`（完整输出 `build_out/build_on_box.log`）。
- 本地 Windows 无 gcc，但本机有 zig 0.13.0：用 `zig cc -O2 -std=c99 -Wall -Wextra -I. pc/shutter_pc_test.c`
  编译 Windows x64 版并运行（`build_out/shutter_pc_test_win64.exe` / `pc_test_local_win64.log`）；
  另对回传文件做 sha256/md5 复核与 blob ELF 反汇编核验。

### 9.2 编译/修正记录

1. `scripts/build_on_box.sh` 的默认 `ZIG` 改为实际路径
   `/home/zui/nx300build/tear-fix/zigwheel/ziglang/zig`。
2. 首次构建：blob 构建/审计通过；loader 链接出现 1 条警告
   `missing .note.GNU-stack section implies executable stack`（来自 `crt0_arm.S`）。在
   `loader/crt0_arm.S` 末尾追加 `.section .note.GNU-stack,"",%progbits`；重建后**零编译/链接警告**。
3. 增补“校验/restore 逻辑”共享纯函数并接入 loader（只改草稿）：
   - `shutter_limit_core.h`：`nx_shutter_restore_decision`（entry→写回原槽 / 已原槽→no-op /
     其他→拒绝）、`nx_shutter_config_armed_ok`（abi/size/lib_base/original_slot/mode/selection/
     max_selection/计数归零）、`nx_shutter_config_disarmed_ok`。
   - `blob/shutter_blob.h`：`shutter_blob_header_valid`（magic/abi/build_tag/尺寸/偏移/对齐/
     config/entry/reserved 全量准入），loader `read_blob` 改用它。
   - `loader/shutter_live_loader.c`：restore 走 `nx_shutter_restore_decision`；existing re-apply
     校验走 `nx_shutter_config_armed_ok`。
   - `pc/shutter_pc_test.c`：新增 blob header 全字段非法用例、armed/disarmed 校验、restore 决策、
     apply→re-apply→restore 事务模型、未知槽拒绝、失败配置 no-op 等；checks 1109 → 1168。
4. 构建首轮 PC 测试即通过（1109/0）；增补后仍 1168 checks / 0 failures。

### 9.3 产物（回传至 `out/shutter-limit-draft/build_out/`）

| 产物 | 大小 | sha256 | md5 |
|---|---|---|---|
| `shutter_live_loader.arm` | 34,116 B | `228ba6df8f0e6567898cb72ffe284faef8445e34b0ad4f2a3f7da4ae5cdf775e` | `ee0307d4ef96a22ada9d31d6a9231ee7` |
| `blob/shutter_blob.bin` | 8,192 B | `70b82af05f19f0703eb6932b8780374790886a9c583386730559e0f28bdc7af4` | `b1a9e193ac7615ba03de0fbdbd27cb14` |
| `shutter_pc_test`（x86 host） | 20,752 B | `961971ee20d28d916427fcbde7f653e11da51b553b36461a97b9a5ceeeda6c88` | — |
| `shutter_pc_test.arm`（qemu） | 600,448 B | `ee899aa627a2c8ff6a8d75200443991c1ac21c684f8bd9e813c858448ce0a5a4` | — |
| `shutter_pc_test_win64.exe`（本地 zig cc） | 162,816 B | `6c647b9a8594ab554fc95e627e687a26b1119ffb20129a687706c0755388e147` | — |

- blob header/审计（`build_out/blob/shutter_blob.json`）：`magic=0x53484231`、`abi=1`、
  `build_tag=1494860099`、`blob_size=8192`、`code_size=data_offset=4096`、`data_size=4096`、
  `entry=64`、`config_offset=4096`、`config_size=68`、`no_dynamic_or_relocations=true`、
  `problems=[]`、`instructions_linear_sweep=45`、`movw_count=movt_count=0`、对象重定位仅
  `.text:3:R_ARM_REL32 × 3`。
- loader（`build_out/shutter_live_loader.arm`）：ELF32 ARM EABI5 soft-float，入口 `0x15580`，
  `NEEDED libc.so.6`，BuildID `4176842b3b56833e7a78db5590893ed3364949bd`。
- 本地反汇编核验 blob（`build_out/blob/shutter_blob.elf`）：入口 `0x40`；入口按 `r0==0`/非零
  读取 `[r0+0xc8]` 返回 0xc8/0xd0；校验 `cfg.abi==1`、`cfg.size==0x44`、`mode==1`、
  `selection<=9` 后查 `.rodata` 的 `limits_tv16` 取 `min(limit, stock)`；写计数/回读字段
  `+0x30/+0x34/+0x38/+0x3c/+0x40`，`bx lr` 返回；与设计一致。

### 9.4 PC 单测与 smoke 结果

- host x86（Debian gcc 12.2.0）：`{"test":"shutter_pc_test","checks":1168,"failures":0,"result":"pass"}`
  （`build_out/pc_test_host.log`，rc=0）。
- qemu-arm（cortex-a8，静态 ARM 构建）：同样 `1168 checks / 0 failures / pass`
  （`build_out/pc_test_qemu_arm.log`，rc=0）。
- 本地 Windows x64（本机 zig 0.13.0 `zig cc`，`-Wall -Wextra` 无告警）：同样
  `1168 checks / 0 failures / pass`（`build_out/pc_test_local_win64.log`，rc=0）。
- 覆盖内容：
  - 结构与偏移：config 68 B / header 64 B 全字段 offset，mode/selection 连续 8 B 约定；
  - 上限表 0..9 与 limits_us 数值/单调性；stock 契约（flag=0→200、1/-1/非零→208）；
  - 全矩阵（mode 0/1/2/UINT_MAX × selection 0..12 × 7 种 stock）：仅 mode1+1..9 才截断、
    结果 ≤ stock、pass-through 恒等；
  - hook body 计数器（`call_count/capped_count/last_stock/last_result/last_selection`）、
    selection 0/10/UINT_MAX、mode 0/2、坏 abi/size、NULL self 防御路径；
  - blob header 准入（magic/abi/build_tag/file_size/data_offset 对齐/data_size/config_size/
    config_offset/entry/reserved 各非法用例）；
  - armed/disarmed 校验、restore 决策（PATCH_BACK/ALREADY_STOCK/UNKNOWN_SLOT，entry==orig 优先级）、
    apply→re-apply→restore 事务模型、未知槽不改写、失败配置 no-op。
- loader qemu smoke（`build_out/smoke.log`，无相机）：无参数 usage `rc=64`；
  `status --pid 999999` `rc=2`（无法打开目标进程 exe/maps，未写任何内容）。

### 9.5 未覆盖 / 遗留待验

1. 真实相机上的 `/proc` 准入、ptrace attach/停窗、远程 `mmap2/cacheflush/mprotect/POKEDATA`、
   GOT 槽改写/回读、state 文件、restore 等 loader 实路径（需要相机，当前暂停）。
2. 设备库指纹（`md5sum /usr/lib/libiq-fw-slpcam.so` / `status` 的 `stock_iq_sha256`/`code_bytes`）。
3. `apply 0` 的 `call_count`（是否被调用/触发频率）、停窗 ms、Phase 2 `--select 5` 的
   `last_result=159`/EXIF/OSD；30+ min 稳定性。
4. host 单测不可能覆盖 `live_loader_core.h` 的 ELF 准入/ptrace 后端（原样复用 qview 已验证代码，
   但本 loader 的地址常量/流程只在 qemu smoke 级验证过）。
5. 本地复现已用本机 zig 0.13.0 `zig cc` 完成（Windows x64 二进制，1168/0 pass）；该二进制依赖
   本机 C 运行时环境，其他机器复现需重新编译：`zig cc -I. pc/shutter_pc_test.c` 或
   `gcc -I. pc/shutter_pc_test.c`。

---

## 10. 上机只读记录（2026-12-19，仅 precheck/status，未 apply/restore）

> 相机刚重启恢复在线（M 档，电量 1580 满，`:8081` hw 50fps/`:8082`/`:8781`/`:80`/`:23` 正常）。
> 本轮**严格只读**：仅上传 3 个文件到 `/tmp/shutter/`、执行 `precheck` 与 `status`、清理 `/tmp/shutter`；
> **未执行 `apply`/`restore`，未写 `/proc/*/mem`，未改 GOT/映射，未发按键/拍照，未占 `:8081` 流，
> 未改 SD/系统分区，未重启。**

### 10.1 上传与校验

- 本机 HTTP 8098（`nx300-mod/tools/pipe.py deploy`，临时服务随进程退出，已确认 8098 仅 TIME_WAIT、
  无 LISTEN）→ 相机 `wget` 到 `/tmp/shutter/`（无 `/tmp/pipe_*` 残留）：

| 文件（/tmp/shutter/） | 大小 | md5（本机=相机） | sha256（本机=相机） |
|---|---|---|---|
| `shutter_live_loader.arm` | 34,116 B | `ee0307d4ef96a22ada9d31d6a9231ee7` | `228ba6df8f0e6567898cb72ffe284faef8445e34b0ad4f2a3f7da4ae5cdf775e` |
| `shutter_blob.bin` | 8,192 B | `b1a9e193ac7615ba03de0fbdbd27cb14` | `70b82af05f19f0703eb6932b8780374790886a9c583386730559e0f28bdc7af4` |
| `camera_shutter.sh` | 3,557 B | `c593264f7accbb74fc10d86883fa72a5` | `50a7f6552caa45fb9e782e5db4f9cb90edd58d1f575650b9d2915237a678060f` |

（相机 busybox 有 `sha256sum`，三文件 md5/sha256 均与本地/构建机记录逐字一致。）

### 10.2 `precheck`（只读）关键输出

命令：`sh /tmp/shutter/camera_shutter.sh precheck`

- 身份/内核：`uid=0(root)`；`Linux nx300 3.5.0+ #1 PREEMPT Mon Dec 8 17:01:49 KST 2014 armv7l`；
  脚本内 `nproc: not found`（busybox 无该 applet，只读脚本警告，不影响结果）。
- 内存：`MemTotal 512092 kB / MemFree 11368 kB / Buffers 3008 kB / Cached 46008 kB`；
  `/tmp` tmpfs 250.0M（用 5.7M），`/var/run` tmpfs 250.0M（用 316.0K）。
- 相机进程：`pid=265`，`threads=70`；`/proc/265/stat`：`comm=(di-camera-app-n) state=S starttime=2101`。
- `/proc/265/maps`（libiq / libc / libcapture 关键行）：

```
b4472000-b4828000 r-xp 00000000 00:0b 3995  /usr/lib/libiq-fw-slpcam.so
b4828000-b4830000 ---p 003b6000 00:0b 3995  /usr/lib/libiq-fw-slpcam.so
b4830000-b4849000 rw-p 003b6000 00:0b 3995  /usr/lib/libiq-fw-slpcam.so
b54e9000-b560a000 r-xp 00000000 00:0b 17834 /lib/libc-2.13.so
b560a000-b5611000 ---p 00121000 00:0b 17834 /lib/libc-2.13.so
b5611000-b5613000 r--p 00120000 00:0b 17834 /lib/libc-2.13.so
b5613000-b5614000 rw-p 00122000 00:0b 17834 /lib/libc-2.13.so
b652a000-b68a1000 r-xp 00000000 00:0b 2563  /usr/lib/libcapture-fw-slpcam-nx300.so
b68a1000-b68a9000 ---p 00377000 00:0b 2563  /usr/lib/libcapture-fw-slpcam-nx300.so
b68a9000-b69c4000 rw-p 00377000 00:0b 2563  /usr/lib/libcapture-fw-slpcam-nx300.so
```

- 设备库指纹（只读）：
  - `/usr/lib/libiq-fw-slpcam.so` 3,993,368 B；md5 `add0a4cda3aea79005a4a25cc64af4c7` ✅
    与本地样本一致；sha256 `430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76` ✅。
  - `/usr/lib/libcapture-fw-slpcam-nx300.so` 4,791,652 B；md5 `c5b37c02a3391dead67783e0ddd7e440`。
- 既有状态标记：`/var/run/nx300m-shutter-live-*.state`、`nx300m-shutter-status.json` 均不存在。
- uptime：`129.69` → `130.35`（连续）。

### 10.3 `status`（只读准入，不 attach、不写）

命令：`sh /tmp/shutter/camera_shutter.sh status`

原始 JSON：

```json
{"command":"status","pid":265,"executable":"/usr/bin/di-camera-app-nx300","camera_name":true,"thread_identity_stable":true,"threads":70,"maps_read":true,"stock_iq_sha256":true,"stock_libc_sha256":true,"memory_errno":0,"code_bytes":true,"slot_calc_tv_max":3027674392,"slot_in_stock_range":true,"got_resolved":true,"got_lazy":false,"shutter_hook_active":false,"state_valid":false,"region":0,"config_mode":0,"config_selection":0,"call_count":0,"capped_count":0,"last_stock":0,"last_result":0,"last_selection":0,"ready":false,"target_writes":0}
```

解读/校验：

| 项 | 值 | 判定 |
|---|---|---|
| pid / starttime | 265 / 2101 | 与后续一致 |
| 线程数 | 70 | thread_identity_stable=true |
| libiq base | `0xb4472000`（offset 0 r-xp 起始） | rw-p 数据段 `0xb4830000..0xb4849000`（file off 0x3b6000） |
| GOT 槽地址 | `base+0x3c08cc = 0xb48328cc` | 落在 rw-p 数据段 |
| `slot_calc_tv_max` | 3027674392 = `0xb476a518` | = `0xb4472000 + 0x2f8518` = 已解析的 `calcTvMaxCapture` ✅ |
| got 状态 | `got_resolved=true, got_lazy=false` | 槽值 = `base+0x2f8518`；`slot_in_stock_range=true` ✅ |
| libiq/libc/exe 指纹 | `stock_iq_sha256=true`、`stock_libc_sha256=true`、`camera_name=true` | ✅ |
| 运行时字节指纹 | `code_bytes=true`（0x2f8518 函数体 / 0x5b79c PLT / 0x2fa668 调用点 / libc SVC 32B） | ✅ |
| 内存读取 | `memory_errno=0`、`maps_read=true` | ✅ |
| 状态/开关 | `shutter_hook_active=false`、`state_valid=false`、`config_mode=0`、`config_selection=0`、`ready=false`、计数全 0 | 未注入、原厂态 ✅ |
| 写保护 | `target_writes:0` | 只读 ✅ |

结论：**precheck 与 status 全部通过**；设备库与本地样本逐字节一致（md5/sha256 同），libiq base /
GOT 槽 / 函数体偏移与离线分析完全吻合；无 QView/快门注入残留，相机处于原厂只读态。

### 10.4 清理与收尾（只读复核）

- 清理前已记录三文件 md5（见 10.1）；执行 `rm -rf /tmp/shutter`，确认 `/tmp/shutter` 不存在、
  `/tmp/pipe_*` 无残留；本机 8098 无 LISTEN（仅 TIME_WAIT/已关闭）。
- 清理后只读复核：
  - uptime `161.81 19.01`（自开机约 65s 连续增长，**无重启**；pid 仍 265，starttime 2101，state=S）。
  - 端口监听：`0.0.0.0:80` pid 369（`nx-remote-contr…`）、`0.0.0.0:8081` pid 839
    （`hwjpeg_proxy.ar…`）、`0.0.0.0:8082` pid 898（`nx-daemon-ui`）、`0.0.0.0:8781` pid 736
    （`nx-remote-contr…`）、`0.0.0.0:23` pid 362（`inetd`）——全部正常。
  - `/tmp/hwjpeg_proxy.log` 末行：`:8081 default scale=1 q=70 fps=50 daemon=80 ui=0 mode=hardware
    direct=1 hw_timeout=2000 settle_ms=12 sig_bands=8 sig_words=128 pace_ms=20 sndbuf_kb=256`
    → `:8081` 为 hw 50fps（未打开取景流，仅读日志）。
  - `/var/run/nx300m-*` 仅有 `nx300m-mode-dial-x11.lock`（0 B，既有）；无 QView/shutter/LUT 注入标记。
- 本轮无异常、无超时、无重启、无卡死。

### 10.5 下一步建议

- 只读门槛已全部满足：**可以进入 `apply 0`（装入 hook 但 pass-through、零行为改变）**，但建议：
  1. 等相机空载稳定一段时间（刚重启恢复，避免与其他实验/高负载同时进行），确认用户批准；
  2. 确保仍无 QView/S2/LUT 注入（`/var/run` 无对应 marker），一次只做一个内存实验；
  3. `apply 0` 仍会 ptrace 全线程停窗（qview/lut 经验 0.3–0.6s）+ 远程 mmap2/GOT 槽写入，
     存在看门狗/冻结/重启风险；执行时观察 `EXIT rc/stage`、`Shutter target stop window`、
     `/tmp/uptime` 连续性，以及 `/mnt/mmc/nx300m-shutter-worker-*.log`；
  4. 若超时不要 kill worker；异常立即 `restore`，兜底重启相机；测后先 restore 再关机。
- 首轮 `apply 0` 验收：`status` 的 `shutter_hook_active=true`、`state_valid=true`、
  `config_selection=0`、`ready=false`，取景/半按/拍照后 `call_count>0`、
  `last_stock∈{200,208}`、`last_result==last_stock`、`capped_count==0`，uptime 连续。
  若 `call_count` 始终 0 则先 restore 并回到离线重新定位调用路径。

---

## 11. `apply 0`（pass-through）上机实测记录（2026-12-19）

> 用户确认空载稳定并批准。按安全短时流程执行：仅 `/tmp/shutter/` 操作、结束清理；不占 `:8081` 流、
> 不做 QView/S2/LUT 注入、不切 sw、不改 SD/系统分区；**未做按键注入/拍照**（取景 AE 自然触发已足够）。
> 本地起 4s 间隔监控（ping + TCP:23 + `cam.py` 读 `/proc/uptime`，`build_out/monitor_camera.py`，
> 日志 `build_out/apply0_monitor.log`）；33 个周期全部 OK，无 MONITOR_FAIL、无连续失败。
> 原始日志：`build_out/apply0_*.log`。

### 11.1 前置（`precheck` + `status` 复核）

- 同一 boot：pid 265 / starttime 2101 / state S / 70 线程；`libiq base=0xb4472000`；
  libiq rw-p 数据段 `0xb4830000..0xb4849000`；GOT 槽 `0xb48328cc`。
- 设备库未变：`md5sum /usr/lib/libiq-fw-slpcam.so = add0a4cda3aea79005a4a25cc64af4c7`。
- `status`：`shutter_hook_active=false`、`state_valid=false`、`slot_calc_tv_max=3027674392 (0xb476a518=base+0x2f8518)`、
  `got_resolved=true`、`got_lazy=false`、`slot_in_stock_range=true`、`stock_iq_sha256=true`、
  `stock_libc_sha256=true`、`code_bytes=true`、`memory_errno=0`、`target_writes:0`。
- `/var/run/nx300m-shutter*` 不存在；上传三文件 md5/sha256 与本机一致
  （loader `ee0307d4…` / `228ba6df…`，blob `b1a9e193…` / `70b82af0…`，script `c593264f…`）。

### 11.2 `apply 0`（零行为改变 hook 安装）

命令：`sh /tmp/shutter/camera_shutter.sh apply 0`（`build_out/apply0_apply.log`）

```
camera pid=265
camera uptime before: 550.63 74.02
Shutter admission: elapsed_ms=1.639s; camera running
STAGE mmap2
STAGE private-map-copy
STAGE cacheflush
STAGE mprotect
STAGE state-and-slot-commit
Shutter target stop window: 0.271s ms; file verification ran before attach.
EXIT rc=0 stage=state-and-slot-commit errno=0
{"command":"apply","pid":265,"hooks_installed":true,"region":2221395968,"mapping_reused":false,"selection":0}
camera uptime after:  554.11 74.02
```

- 成功：`hooks_installed=true`，`region=2221395968 = 0x8467d000`（8 KB 匿名映射），entry=`0x8467d040`（region+0x40）。
- **停窗：0.271 s**（`file verification` 在 attach 前完成 1.639 s）；uptime 550.63→554.11 连续，无重启。

### 11.3 hook 期间读数（取景自然触发，未按键/拍照）

`status`（`build_out/apply0_status_after.log`，apply 后首次读取）：

```json
{"command":"status","pid":265,"executable":"/usr/bin/di-camera-app-nx300","camera_name":true,"thread_identity_stable":true,"threads":70,"maps_read":true,"stock_iq_sha256":true,"stock_libc_sha256":true,"memory_errno":0,"code_bytes":true,"slot_calc_tv_max":2221396032,"slot_in_stock_range":false,"got_resolved":false,"got_lazy":false,"shutter_hook_active":true,"state_valid":true,"region":2221395968,"config_mode":1,"config_selection":0,"call_count":139,"capped_count":0,"last_stock":200,"last_result":200,"last_selection":0,"ready":false,"target_writes":0}
```

等待约 10 s 后再次 `status`（`build_out/apply0_status_progress.log`）：

- `call_count`: **139 → 382**（约 24 次/秒），`capped_count=0`，`last_stock=200`，`last_result=200`，
  `last_selection=0`，`config_mode=1`，`config_selection=0`，`ready=false`，`shutter_hook_active=true`，
  `state_valid=true`。
- `slot_calc_tv_max=2221396032 = 0x8467d040` = blob 入口（region+0x40），故 `slot_in_stock_range=false`、
  `got_resolved=false` 为 hook 命中后的预期；`target_writes:0`（status 只读）。
- **结论**：`AeUpdateSystemInfo → AeUpdateProgramLineInfo → calcTvMaxCapture` 在 NX300 实机取景 AE
  路径被持续调用（无需半按/拍照/按键注入）；`--select 0` 下 `last_result == last_stock == 200`、
  `capped_count == 0`，证明 pass-through 零行为改变。

### 11.4 `restore` 与回滚复核

命令：`sh /tmp/shutter/camera_shutter.sh restore`（`build_out/apply0_restore.log`）

```
camera pid=265
Shutter admission: elapsed_ms=1.057s; camera running
Shutter target stop window: 0.114s ms; file verification ran before attach.
EXIT rc=0 stage=restore errno=0
{"command":"restore","pid":265,"restored":true,"mapping_retained":true,"ready":false}
camera uptime after:  584.46 78.19
```

- **停窗 0.114 s**，`restored=true`、`mapping_retained=true`（匿名 8 KB blob 映射按设计保留至重启，
  不再被调用；`/var/run/nx300m-shutter-live-265.state` 已由 restore 删除）。
- `status` 复核（`build_out/apply0_status_after_restore.log`）：
  `slot_calc_tv_max=3027674392 (0xb476a518=base+0x2f8518)`、`slot_in_stock_range=true`、
  `got_resolved=true`、`got_lazy=false`、`shutter_hook_active=false`、`state_valid=false`、
  `region=0`、`config_mode=0`、`config_selection=0`、计数全 0、`ready=false`、`target_writes:0`。
- 清理：删除 `/tmp/shutter` 与 `/var/run/nx300m-shutter-status.json`；`/var/run/nx300m-shutter*`
  无残留（仅既有 `nx300m-mode-dial-x11.lock` 0 B）；`/mnt/mmc/nx300m-shutter*` 无残留；
  `/tmp/pipe_*` 无残留；本机 8098 无 LISTEN；本地监控已停止（33 周期全 OK）。

### 11.5 收尾状态（无异常/无重启）

- uptime：`550.63 → 554.11 → 584.46 → 604.22 → 614.58` 连续（与只读阶段同一 boot：~488 s 起）；
  pid 仍 265、starttime 2101、state S、70 线程。
- 设备库 md5 未变：`add0a4cda3aea79005a4a25cc64af4c7`。
- 服务：`0.0.0.0:80` pid 369、`:8081` pid 839（`hwjpeg_proxy`）、`:8082` pid 898（`nx-daemon-ui`）、
  `:8781` pid 736、`:23` pid 362 全部 LISTEN；`/tmp/hwjpeg_proxy.log` 末行仍为
  `mode=hardware direct=1 fps=50 ...`（未打开取景流，仅读日志）。
- 相机设置/模式（`GET :8082/api/v1/camera/status`、`:8082`/`:80` `/api/v1/params` 只读）：
  `mode=M`、`iso=3200/iso_max=3200`、`shutter=1/60`、`tv16=96`、`av16=58`、`aperture10=35`
  （F3.5）、`battery_level=4`——与试验前一致。
- 全程无异常、无超时、无卡死、无重启；hook 驻留约 30 s（apply 到 restore）。

### 11.6 下一步建议（`apply 5` 实际上限）

- `apply 0` 已证明：加载器准入/停窗/GOT 改写/回读/state/restore 全链路可靠；`calcTvMaxCapture`
  在取景 AE 路径持续调用；pass-through 无行为改变。
- 可建议在用户批准后做一次短时 **`apply 5`（1/1000，limit tv16=159）**：
  - 由于 `call_count` 在取景中持续增长，`apply` 后几秒内 `status` 即应看到
    `last_result=159`、`last_stock` 仍 200/208、`capped_count>0`、`last_selection=5`、`ready=true`；
    无需按键/拍照即可先验证计数器，再按需拍照看 EXIF/OSD 快门 ≤ 1/1000；测后立即 `restore`。
  - 风险：`apply` 仍会全线程 ptrace 停窗（本次 apply 0.271 s / restore 0.114 s；re-apply 复用映射，
    但仍有 attach/停窗与 config 改写）；实际限制会改变 AE 上限，明亮场景可能变慢门/过曝，属预期
    且可逆；仍存在低概率看门狗/冻结/重启风险，须保持监控、短时驻留、异常即 restore/等待恢复，
    不 kill worker、不反复重试。暂不建议叠加 QView/S2/LUT 或长时间驻留。

---

## 12. `apply 5`（1/1000 实际限速，tv16=159）上机实测记录（2026-12-19）

> 用户指示“保持进度推进”，在 `apply 0` 通过后执行短时 `apply 5`；仍按短驻留/可回滚规则：
> 仅 `/tmp/shutter/` 操作并清理、不占 `:8081` 流、不做 QView/S2/LUT 注入、不切 sw、不改 SD/系统分区；
> **未按键注入、未拍照**（取景 AE 持续调用已足够）。本地 4 s 监控（ping+TCP:23+uptime）26 周期
> 全 OK（21:04:22 uptime 711.24 → 21:06:02 uptime 809.51），无 MONITOR_FAIL/无连续失败。
> 原始日志：`build_out/apply5_*.log`。

### 12.1 前置复核

- 上传三文件到 `/tmp/shutter/`，md5/sha256 与构建记录一致（loader `ee0307d4…`/`228ba6df…`，
  blob `b1a9e193…`/`70b82af0…`，script `c593264f…`）。
- `precheck`（`apply5_precheck.log`）：同一 boot、pid 265 / starttime 2101 / 70 线程；
  `libiq base=0xb4472000`；`md5sum /usr/lib/libiq-fw-slpcam.so = add0a4cda3aea79005a4a25cc64af4c7`；
  `/var/run/nx300m-shutter*` 无状态；uptime 756.77→757.29 连续；`MemFree 5356 kB`。
- `status`（`apply5_status_before.log`）：`slot_calc_tv_max=3027674392 (0xb476a518=base+0x2f8518)`、
  `got_resolved=true`、`got_lazy=false`、`slot_in_stock_range=true`、`shutter_hook_active=false`、
  `state_valid=false`、`stock_iq_sha256=true`、`stock_libc_sha256=true`、`code_bytes=true`、
  `memory_errno=0`、`target_writes:0`。

### 12.2 `apply 5`（实际限速 1/1000）

命令：`sh /tmp/shutter/camera_shutter.sh apply 5`（`build_out/apply5_apply.log`）

```
camera pid=265
camera uptime before: 771.52 104.66
Shutter admission: elapsed_ms=1.055s; camera running
STAGE mmap2
STAGE private-map-copy
STAGE cacheflush
STAGE mprotect
STAGE state-and-slot-commit
Shutter target stop window: 0.227s ms; file verification ran before attach.
EXIT rc=0 stage=state-and-slot-commit errno=0
{"command":"apply","pid":265,"hooks_installed":true,"region":2220900352,"mapping_reused":false,"selection":5}
camera uptime after:  772.87 104.68
```

- 成功：`hooks_installed=true`、`selection=5`；`region=2220900352 = 0x84604000`（8 KB 匿名映射），
  entry=`0x84604040`（region+0x40）；**停窗 0.227 s**（admission 1.055 s，校验在 attach 前）；
  uptime 771.52→772.87→773.63 连续，无重启。
- （`mapping_reused=false`：上一次 restore 已删除 state 文件，故本次为全新匿名映射；第一次 `apply 5`
  执行的是 fresh-apply 路径而非 existing-config-update 路径。）

### 12.3 限速读数（apply 后约 2 s 读取 `status`）

`build_out/apply5_status_after.log`：

```json
{"command":"status","pid":265,"executable":"/usr/bin/di-camera-app-nx300","camera_name":true,"thread_identity_stable":true,"threads":70,"maps_read":true,"stock_iq_sha256":true,"stock_libc_sha256":true,"memory_errno":0,"code_bytes":true,"slot_calc_tv_max":2220900416,"slot_in_stock_range":false,"got_resolved":false,"got_lazy":false,"shutter_hook_active":true,"state_valid":true,"region":2220900352,"config_mode":1,"config_selection":5,"call_count":154,"capped_count":154,"last_stock":200,"last_result":159,"last_selection":5,"ready":true,"target_writes":0}
```

| 项 | 观测 | 判定 |
|---|---|---|
| `shutter_hook_active` / `state_valid` | true / true | hook 生效 |
| `config_mode` / `config_selection` | 1 / **5** | 已切到档位 5（上限表 tv16=159，即 1/1000） |
| `ready` | **true** | 实际限速 armed |
| `slot_calc_tv_max` | 2220900416 = `0x84604040` | = blob 入口（region+0x40） |
| `call_count` | **154** | 取景 AE 持续调用（apply 后约 2 s 内） |
| `capped_count` | **154** | 每次调用均被截断（154/154） |
| `last_stock` | **200** | 原厂 getter 返回 0xc8（flag=0） |
| `last_result` | **159** | 被截断为 `limits_tv16[5]=159`（1/1000） |
| `last_selection` | **5** | 生效档位 5 |
| `target_writes` | 0 | status 只读 |

**结论**：**实际限速成功**——在取景自动 AE 路径中，原厂 `calcTvMaxCapture` 的 200 被稳定限制为 159，
`capped_count == call_count == 154`；未按键/未拍照/未占用 `:8081` 流。

### 12.4 `restore` 与回滚复核

命令：`sh /tmp/shutter/camera_shutter.sh restore`（`build_out/apply5_restore.log`）

```
camera pid=265
Shutter admission: elapsed_ms=1.216s; camera running
Shutter target stop window: 0.107s ms; file verification ran before attach.
EXIT rc=0 stage=restore errno=0
{"command":"restore","pid":265,"restored":true,"mapping_retained":true,"ready":false}
camera uptime after:  790.17 106.80
```

- **停窗 0.107 s**；`restored=true`、`mapping_retained=true`；限速驻留约 18.5 s（uptime 771.5→790.2）。
- `status` 复核（`apply5_status_after_restore.log`）：
  `slot_calc_tv_max=3027674392 (0xb476a518=base+0x2f8518)`、`slot_in_stock_range=true`、
  `got_resolved=true`、`got_lazy=false`、`shutter_hook_active=false`、`state_valid=false`、
  `region=0`、`config_mode=0`、`config_selection=0`、计数全 0、`ready=false`、`target_writes:0`。
- 清理（`apply5_cleanup_final.log`）：删除 `/tmp/shutter` 与 `/var/run/nx300m-shutter-status.json`；
  `/var/run/nx300m-shutter*` 无残留（仅既有 `mode-dial-x11.lock`）；`/mnt/mmc/nx300m-shutter*` 无残留；
  `/tmp/pipe_*` 无残留；本机 8098 无 LISTEN；监控正常停止（26 周期全 OK）。
- 记忆备注：`apply 0` 与 `apply 5` 各自的 8 KB 匿名 blob 映射（`0x8467d000`、`0x84604000`）
  按设计保留在进程地址空间但已不再被调用（GOT 槽已回原厂）；重启即清除，不影响行为。

### 12.5 收尾状态（无异常/无重启）

- 同一 boot，无重启/无卡死/无超时：uptime 711.24→771.52→772.87→790.17→798.59→806.29→809.51 连续；
  pid 265 / starttime 2101 / state S / 70 线程。
- 设备库 md5 未变：`add0a4cda3aea79005a4a25cc64af4c7`。
- 服务正常：`:80` pid 369、`:8081` pid 839（`hwjpeg_proxy`，`mode=hardware direct=1 fps=50`）、
  `:8082` pid 898（`nx-daemon-ui`）、`:8781` pid 736、`:23` pid 362 全部 LISTEN。
- 相机设置/模式（只读 GET `:8082/api/v1/camera/status` + `/api/v1/params`）：
  `mode=M`、`iso=3200/iso_max=3200`、`shutter=1/60`、`tv16=96`、`av16=58`、`aperture10=35`（F3.5）、
  `battery_level=4`——与试验前一致。

### 12.6 P3 结论与后续建议

- **P3 快门上限垂直切片在“hook 生效 + 限速数值 + 回滚”层面验证完成**：
  - 定位/指纹/准入：设备库 md5/sha256 与本地一致，代码字节指纹全过；
  - hook 路径：GOT 槽改写成功，取景 AE 持续调用（`call_count` 自然增长）；
  - pass-through：`apply 0` → `last_result==last_stock==200`、`capped_count=0`；
  - 实际限速：`apply 5` → `last_result=159`、`last_selection=5`、`capped_count==call_count==154`；
  - 回滚：`restore` 后槽位回 `base+0x2f8518`、`shutter_hook_active=false`、`state_valid=false`、
    参数/服务/uptime 全正常；全程无重启/异常。
- 尚未覆盖（非阻塞）：实拍成片的 EXIF/OSD 快门档位与画质目视（本轮未拍照）；其他档位（6/7/9）
  的实机数值（表逻辑已由 PC 单测覆盖，可按需再抽测 1 档）；产品化接入（8781 API / `/var/run` 请求
  协议 / 开机自动加载）与 LUT/QView 共存测试。
- 后续收尾建议：
  1. 若用户要看“实拍档位”，可在批准后短时 `apply 5`，在明亮场景用正常拍照（或由用户按快门）拍 1 张，
     核对 EXIF/OSD 快门 ≤ 1/1000，随后立即 `restore`；否则可视为 P3 验证完成。
  2. 多次试验会在 `di-camera-app` 留下未引用的 8 KB 匿名映射（本次共 2 个，已不再调用），建议在
     结束本轮上机/切换其他内存实验前正常重启一次相机以清理（由主代理/用户决定）。
  3. 文档/脚本收尾：把 `out/shutter-limit-draft/` 与 `out/shutter-limit-plan.md` 作为该垂直切片的
     资料归档；如后续要接入 8781/面板，再另开任务做控制面与默认/持久化，不在本轮范围。
  4. 与 QView/S2/LUT 仍保持“一次只做一个内存实验”；本次已 restore 且 GOT 槽回原厂，未叠加任何其他注入。
