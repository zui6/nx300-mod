# NX300 M 档远程调参：方案对比、推荐路线与离线草稿

- 日期：2026-12-19
- 范围：**本轮只做本地离线分析、方案与代码草稿**；未连接相机、未注入、未运行草稿、未写任何设备或系统分区。
- 目标：在“取景 / OSD / 快门 / 按键注入已可用”的基础上，把“M 档远程调 ISO / 快门 / 光圈 / EV”往前推进一步，给出**安全可执行的下一步**。

---

## 0. 结论摘要（先看这里）

1. **现有能力边界与记录一致**：daemon 只有只读 `/api/v1/params`、`/api/v1/fields` 和输入注入，没有参数写入端点（`remote/daemon/api_server.c:999-1038`、`830-923`；`out/wifi-remote-analysis.md:314-317`、`353-365`）。
2. **三条路线中，短线最稳的是“A：按键注入 + 闭环读回”**：不改相机内存，复用现有 `/api/v1/input/inject`；但它是“按相机 UI”，不是直接设值，且 **NX300 M 档的具体按键手势在仓库里没有已确认记录**，需要先在机上用只读 `/api/v1/params` + UI 流做一次按键映射实验。
3. **中线可试的是“B：`process_vm_writev` 写 `di-camera-app` 字段”**，但必须先做只读确认再单字段试写：
   - 只读地址稳定性有实机证据（快门/光圈/Tv/Av/ISO 当前值；`remote/docs/nx300-params-reverse-engineering.md:24-58`）。
   - **本轮离线反汇编发现一个重要修正**：`EV 补偿 0x4df5c8` 只是 Ghidra 调用点推导，未做写入实验；`set_ev(int)`（`0x91fbc`）会把参数钳制到 `0..18`，并且末尾写的是全局 `0x338654`，而它读 `UI_Get_Value(4)` 后又钳制到 `0..2`。**在只读差分确认前，不能直接把 `0x4df5c8` 当作 EV 值写入**（可能是 EV 步进/模式或另一种编码）。
   - `UI_Set_Value_Capture_Menu`（`0x154834`）的语义是 `*(GetSettingPtr(id)) = v` **然后** `UI_Set_DB_Value_Capture_Menu(db_id, v)`（`0x159584`）。直接写内存只改了字段，**跳过了 DB 同步、UI 刷新和 setter 的边界/副作用逻辑**，因此“写进去了”不等于“实际曝光生效/不会被覆盖”。
4. **C（ptrace / 进程内 agent）** 在 NX300 上 `LD_PRELOAD` 不成立（`docs/legacy/NX300_PORT_ANALYSIS.md:360-377`；`remote/camera/autoexec.sh:23`），且上游 `nx300m-mod` 的曝光桥是 NX300M 1.15 的 `CDataManagementService UserData` 进程内桥，只覆盖 ISO 步进/扩展/自动 ISO 上限/快门下限/色彩等偏好，**并不提供 M 档快门/光圈/ISO 直接设定**（`upstream/nx300m-mod/runtime/exposure_controls.c:2`、`128-237`；`mod/metol/remote/exposure.h:394-411`；`mod/metol/remote/remote.c:1400-1441`）。成本/风险最高，作为后备，不先做。
5. **推荐落地顺序**：
   - **Phase 1（只读）**：用 PC 侧 `probe_params.py` + 相机侧 `nx-param-probe.c` 做“前/后快照 diff”，确认 EV/快门/光圈/ISO 各自对应哪个地址、值编码、是否写入 `0x338654` 等；不写任何东西。
   - **Phase 1.5（低风险可用）**：把 M 档按键手势映射清楚，客户端用“按键 + 轮询 `/api/v1/params` + UI 流”闭环调参；这是当前就能交付的“M 档远程调参”。
   - **Phase 2（实验性写入）**：在**非生产端口/新文件名**起实验 daemon，打开草稿里的单字段白名单（先只考虑 EV，且只在 Phase 1 确认编码后），按“写前读校验 → 单次写 → 双回读 → 失败回滚”的护栏验证；确认 OSD 与实拍照片都一致后，再逐个扩展 ISO/快门/光圈。
   - **Phase 3（后备）**：若 B 被证明“字段变了但实际曝光不跟”，再考虑 C 的 ptrace 进程内 agent（可借鉴上游 `exposure_controls.c` 的桥身份、文件锁、超时、回读不一致即报错、只读模式等设计）。

---

## 1. 现有事实与证据核对

### 1.1 现有 daemon 与接口

| 事实 | 证据 |
|---|---|
| 输入注入入口：`/api/v1/input/inject?key=...`，命令经 `input_inject()` 写入 `nx-input-injector` 管道 | `remote/daemon/api_server.c:830-923`、`934-942`、`1077-1080`；`remote/daemon/input.c:116-158` |
| 注入后 daemon 会调用 `ui_overlay_invalidate()`，下一帧 UI 层失效重抓 | `remote/daemon/api_server.c:853-856`、`912-917` |
| 参数只读：`/api/v1/params` 返回 iso/shutter_num/shutter_den/aperture10/tv16/av16 及中文名等 | `remote/daemon/api_server.c:999-1038`；`remote/daemon/params.c:109-184`；`remote/docs/nx300-params-reverse-engineering.md:60-70` |
| 字段表只读：`/api/v1/fields` 读 `0x156c38` 的 203 项指针表，再逐项 `process_vm_readv` | `remote/daemon/fields.c:20-23`、`79-112`；`remote/docs/nx300-params-reverse-engineering.md:125-164` |
| 没有 `/api/v1/params/set` 之类写接口 | 全仓 `api_server.c` 检索；`out/wifi-remote-analysis.md:314-317` |
| 模型/固件/模式状态：`/api/v1/camera/status` 返回 `"mode":"M"` 等 | `remote/daemon/api_server.c:69-96`；`remote/daemon/status.c:248-333` |
| NX300 转盘模式来源：`/sys/devices/platform/d4keys-polled/mode`，`9 -> MODE_M` | `remote/daemon/status.c:259-288`；`out/wifi-remote-analysis.md:311`、`413` |
| 注意：`get_dial_mode()` 会缓存 `s_mode`，只有 `MODE_UNKNOWN` 才读 sysfs；`input.c` 的 xev 事件也会 `set_dial_mode()` | `remote/daemon/status.c:243-293`；`remote/daemon/input.c:18-63`。**写入护栏不要用这个缓存，直接读 sysfs 更可靠** |

### 1.2 地址 / 字段核对表

**已实机只读验证过、可用于读回校验的地址：**

| 地址 | 类型 | 含义 | 实测变化 | 证据 |
|---|---|---|---|---|
| `0x5c3890` | u32 | 当前 ISO | 800 → 3200 ✓ | `remote/docs/nx300-params-reverse-engineering.md:28` |
| `0x5c3894` | u32 | ISO 上限 | 3200 → 3200 | 同上 `:29` |
| `0x4df5dc` | u16 | 快门分母 | 8 → 500 ✓ | 同上 `:30` |
| `0x4df5de` | u16 | 快门分子 | 1 → 1 | 同上 `:31` |
| `0x4df5e2` | u16 | 光圈 ×10 | 80 → 56（F8.0→F5.6）✓ | 同上 `:32` |
| `0x4df5b8` | u32 | Tv ×16 | 48 → 144 ✓ | 同上 `:33` |
| `0x4df5e4` | u32 | Av ×16 | 96 → 80 ✓ | 同上 `:34` |
| `0x4df650` / `0x2b9b44` | u32 | WB 主/镜像 | 实验确认 | 同上 `:91`、`:99-102` |
| `0x4df6cc` / `0x4df720` / `0x4df68c` | u32 | 驱动/测光/AF 区 | 实验确认 | 同上 `:271-273`；`remote/docs/nx300-field-map.md:42,48,32` |

**Ghidra 语义推导、但不是“写入已验证”的候选字段：**

| 候选 | 地址 | 推导依据 | 当前状态 |
|---|---|---|---|
| EV 补偿 | `0x4df5c8`（field index 4）；另 `0x4df8cc`（index `0xb3`） | `remote/docs/nx300-field-map.md:7`、`107`；`nx300-params-reverse-engineering.md:279` | **未实验确认值编码，见 §1.3 反汇编发现** |
| ISO 索引（整档） | `0x4df648`（index `0x1a`） | `nx300-field-map.md:21`；`nx300-params-reverse-engineering.md:281`、`393-396`：0=AUTO, 1=100 … 9=25600 | 枚举来自逆向推导；未做写入实验 |
| ISO 索引（1/3 档） | `0x4df64c`（index `0x1b`） | 同上 `:395` | 0=AUTO, 1=100, 2=125, 3=160 …；上限待确认 |
| ISO 步进 | `0x4df72c`（index `0x57`） | `nx300-field-map.md:58` | 未做写入实验 |
| 光圈 | `0x4df5e2`（u16） | `nx300-params-reverse-engineering.md:32` | 只读值已实测；写入值/派生字段关系未验证 |
| 快门 | `0x4df5dc/5de`（u16×2），关联 `0x4df5b8` tv16、`0x4df5e8` shutter_info | `nx300-params-reverse-engineering.md:30-34`；`nx300-field-map.md:9-12` | 写入需多字段一致，未验证 |
| 模式字段 | `0x4df8c0`（index `0xb2`，`set_mode`） | `nx300-field-map.md:106` | 值编码未确认；**不要用它判断 M 档，用 sysfs** |

### 1.3 本轮新增的离线反汇编发现（重要）

对象：`D:\nx300work\camroot\usr\bin\di-camera-app-nx300`（3,217,720 字节，ELF32 ARM，非 PIE `ET_EXEC`；程序头 `LOAD vaddr=0x8000 offset=0` 与 `LOAD vaddr=0x29c8ec offset=0x28c8ec`；用本地 capstone 5.0.7 按虚拟地址离线反汇编，未运行目标程序）。

1. **`set_ev(int)` @ `0x91fbc`（vaddr）**
   - 入口保存 `r0`（EV 参数）到 `[fp,#-0x70]`；
   - 在 `0x92064-0x92084` 对参数做钳制：`arg < 0 -> 0`，`arg >= 0x12(18) -> 18`，即只接受 `0..18`（19 个档位，9 大概率为 0 EV；对应 ±3 EV / 1/3 步长，但未实机确认）；
   - `0x920ac: mov r0,#4; bl UI_Get_Value(0x168618)`，`0x920bc-0x920dc` 把返回值钳制到 `0..2` 并用作 3 项表的下标；**说明 `UI_Get_Value(4)`（对应字段表 index 4，即 `0x4df5c8`）的取值语义更像 0..2 的枚举/步进，而不是 0..18 的 EV 值**；
   - 末尾 `0x9229c-0x922a8`: `movw/movt r3,#0x338654; str r2,[r3]`，即把参数写入全局 `0x338654`；
   - 结论：**`0x4df5c8` 可能不是 EV 值本身，或者需要与 `0x338654`/`0x4df8cc` 协同；直接往 `0x4df5c8` 写 0..18 有语义写错的风险**。必须先做只读差分。

2. **`UI_Set_Value_Capture_Menu(id, v)` @ `0x154834`**
   - `0x15484c: bl UI_Get_Value_Pointer_Capture_Menu(0x15623c)` 得到字段指针；
   - `0x15487c: str r2,[r3]` 直接把 `v` 写入字段；
   - `0x15488c-0x1548ac: bl 0x156f64` 取 db_id，再 `bl UI_Set_DB_Value_Capture_Menu(0x159584)` 同步 DB；
   - 结论：**相机自己的 setter 写字段后会同步 DB**；`process_vm_writev` 只做前半步，跳过 DB 同步与调用方逻辑（UI 刷新、AE/镜头通知、边界处理等）。这解释了为什么“写内存”必须配回读 + 实拍校验，也提示相机可能在菜单/模式切换后从 DB/状态重新覆盖字段。

3. **`UI_Set_Value` @ `0x168758`**
   - 按 `id` 区间分发：`0..0xd9` → `UI_Set_Value_Capture_Menu(0x154834)`；`0x1f4..0x294` → `0x160514`；`0x384..0x3b6` → `0x15de90`；`0x3e8..0x42e` → `0x15d244`（`UI_Set_Value_Control`）；`0x578..0x5a3` → `0x168d74`；`0x71a` → `0x1636a4`。与字段表索引关系一致（EV=4、ISO=0x1a/0x1b 都落在 capture menu 区间）。

> 以上函数地址为 vaddr（文档/符号表口径）；`D:\nx300work\camroot\usr\bin\di-camera-app-nx300` 是只读副本，可直接复现。

### 1.4 `process_vm_writev` 的可行性边界

- 读取已经实机验证：`process_vm_readv` 只读、不停顿目标，连续 180 次无异常（`remote/docs/nx300-params-reverse-engineering.md:14-22`、`60-70`）；`params.c:94-107` 即此实现。
- `process_vm_writev` 与 `readv` 同一套权限检查（`PTRACE_MODE_ATTACH_REALCREDS`），内核 3.5 已支持（`process_vm_readv/writev` 自 3.2 引入）。**推断**：既然 daemon 已能读，同一 uid/root 下写大概率被允许；但本轮未在相机上验证。草稿在 `SYS_process_vm_writev` 不可用时直接返回错误，不做 ptrace 回退。
- 地址稳定性：主程序非 PIE，`.bss` 字段固定在 `0x4df5c0 - 0x4df900`，重启后地址不变（`nx300-params-reverse-engineering.md:56`、`127-139`）。但**每次请求仍必须检查 pid / comm / starttime / maps 可写映射**，防止 pid 复用或进程重启。
- 草稿默认全部字段锁定（`PARAMS_WRITE_*` 宏全 0），只有显式改宏并重编实验实例后才可能写入；见 §4。

---

## 2. 三条路线评估

### 2.1 路线 A：现有按键注入模拟 M 档 UI

**机制**：`GET/POST /api/v1/input/inject?key=<keysym>` → daemon `input_inject()` → `nx-input-injector`（libxdo/XTest）→ 相机 UI（`remote/daemon/api_server.c:830-858`；`remote/daemon/input.c:151-158`；`docs/legacy/NX300_PORT_ANALYSIS.md:336-350` 记录该注入链路可用）。

**已有按键映射参考**（来自原版网页 `out/keyinput.js:12-136`；注入接口实际接收 keysym，可直接用映射表右列）：

| 逻辑键 | keysym | 备注 |
|---|---|---|
| Fn | `XF86HomePage` | 打开 Fn 快捷菜单候选 |
| EV | `XF86Reload`（NX300）/ `XF86WWW`（NX1） | 专门的 EV 键候选 |
| ISO | `XF86Launch7` | 专门的 ISO 键候选（NX300 是否响应需实测） |
| WB / AF_MODE | `XF86Launch6` / `XF86TaskPane` | 其他快捷项 |
| OK / UP / DOWN / LEFT / RIGHT | `KP_Enter` / `KP_Up` / `KP_Down` / `KP_Left` / `KP_Right` | 菜单导航 |
| JOG_CW / JOG_CCW | `XF86AudioNext` / `XF86AudioPrev` | 后拨轮候选 |
| JOG1_CW/CCW、JOG2_CW/CCW | `XF86ScrollUp/Down`、`parenleft/parenright` | 其他拨轮/变焦候选 |
| WHEEL_CW / WHEEL_CCW | `Left` / `Right` | 另一组拨轮映射 |
| MENU / PB | `Menu` / `XF86Tools` | 返回/回放 |
| S1 / S2 | `Super_L` / `Super_R` | 半按/全按快门（已有） |
| REC | `XF86WebCam` | 录像（写入护栏应避让） |

**如何映射 ISO / 快门 / 光圈档位**：
- 仓库里没有“NX300 M 档下按哪个键 + 转几格能改 ISO/快门/光圈”的已确认记录（`docs/osd-composite.md` 只记录 MENU 点击/按键后约 0.4 s 菜单出现与 UI 流刷新，`65-68`、`250-255`；`out/wifi-remote-analysis.md:358-364` 只说可注入按键，未给出 M 档调参手势）。所以**不能凭空写死菜单路径**。
- 可行做法是“闭环映射实验”：先用 `:8082` 的 UI 流/`/api/v1/osd/snap` 看当前界面，逐个发候选键（从 Fn、EV、ISO、JOG、WHEEL 开始），每一步后用 `/api/v1/params` 读 ISO/快门/光圈变化，记录“按键 → 参数变化”的最小宏；客户端用“读当前值 → 计算步数 → 发键 → 等 300~600 ms → 读回确认；未变化/超时则发 MENU 退出”的闭环。
- 一旦映射确定，档位就是“相机 UI 自身的档位序列”：例如 ISO 从 800→3200 需要按整档 2 次或 1/3 档 6 次，客户端只需根据 `/api/v1/params` 的当前值计算步数，不需要知道内部编码。
- **优点**：零内存写入风险；现有接口即可用；相机自己的 setter/DB/UI/AE 全部走原路径，状态一致；失败最多停在菜单，按 MENU/返回或重启恢复。
- **缺点/风险**：不是直接设值；速度和体验取决于 UI 动画（按键后约 0.4 s 菜单出现，OSD 最慢 2 s 跟上，`docs/osd-composite.md:65-68`、`211-215`）；依赖当前 UI 状态（菜单若已开/在回放/正在录像会误操作）；需要逐机验证手势；对“精确跳到一个值”要靠闭环步进，可能慢且会经过中间值。
- **结论**：**推荐立刻作为 Phase 1.5 / 短期交付路线**；同时也是 Phase 2 写入实验的“视觉/状态校验工具”（UI 流 + `/api/v1/params`）。

### 2.2 路线 B：daemon 用 `process_vm_writev` 直接写字段

**机制**：在 daemon 增加受护栏写入模块（草稿 `params_write.c`），用 `process_vm_writev` 对 `di-camera-app` 主程序 `.bss` 的字段做单次宽度写入。

**有利证据**：
- 地址固定、只读验证充分（§1.2）；进程非 PIE，重启后字段地址不变（`nx300-params-reverse-engineering.md:56`、`127-139`）。
- 字段是相机自己读写的那块 `GetSettingPtr(index)` 内存（`nx300-field-map.md` 表；`nx300-params-reverse-engineering.md:216-232`），相机下一次读取会看到新值；`UI_Set_Value_Capture_Menu` 本身也是直接 `*(ptr)=v`（§1.3）。
- 不改系统分区/固件；字段在 `.bss`，**重启即恢复**（写入是易失的）。

**风险（必须正视）**：
1. **语义/编码未确认**：EV 候选 `0x4df5c8` 反汇编更像 0..2 枚举，`set_ev` 实际写 `0x338654`；ISO 索引 0x4df648/64c 的整档/1/3 档关系、哪个是权威字段未做写入实验。
2. **多副本/派生字段一致性**：快门有 `0x4df5dc/5de`（u16 分子分母）、`0x4df5b8`（tv16）、`0x4df5e8`（shutter_info）；光圈有 `0x4df5e2`（u16 非 4 字节对齐）、`0x4df5e4`（av16）、`0x4df5e0`（fno）；ISO 有 `0x4df648/64c`、`0x4df72c`、`0x5c3890`（当前值）。只写其中一份可能造成 OSD/实际曝光/内部状态不一致，或被相机其他代码覆盖。
3. **跳过 setter 副作用**：`UI_Set_Value_Capture_Menu` 之后还有 `UI_Set_DB_Value_Capture_Menu`（DB 同步）；直接写内存没有 DB/UI/AE/镜头通知，可能“字段值对了但照片没变”或“OSD 变了但曝光没变”。
4. **并发/崩溃风险**：相机单核忙碌；`process_vm_writev` 写入与相机线程读取之间没有锁；多字段非原子；越界/非法值（如快门分子 0、非法档位）可能让相机查表越界/除零/卡死。最坏相机重启（重启后内存改动消失，不会变砖）。
5. **状态变化**：转盘离开 M、进入回放/录像、拍照瞬间、pid 变化等都可能让写入无意义或危险。
6. **部署风险**：现有生产 daemon `:80` 是长期稳定实例；`RESUME.md:43-55` 记录过重编 daemon 的 JPEG 挂死历史；`docs/osd-composite.md:151-158`、`204-209` 要求实验实例不要碰生产端口、FTP 传新文件名不覆盖。写入实验必须用独立端口/新文件名。

**结论**：技术上有依据，但**只能作为实验性 Phase 2**，且必须先过 Phase 1 只读确认；在草稿中落实 §4 的全部护栏，默认全部字段锁定（无任何可直接写入的字段）。

### 2.3 路线 C：ptrace 注入 agent / 调用相机内部函数

**证据与现状**：
- NX300 上 `LD_PRELOAD` 不成立：`di-camera-app` ppid=1、环境开机固定；`autoexec.sh` 显式 `unset LD_PRELOAD LD_AUDIT LD_LIBRARY_PATH`；`/proc/265/environ` 无 `LD_*`（`docs/legacy/NX300_PORT_ANALYSIS.md:360-377`；`remote/camera/autoexec.sh:23`）。
- 上游 `nx300m-mod` 的 `exposure_controls.c` 是 **NX300M 1.15** 的进程内 Ecore 定时器桥（`exposure_controls.c:2`、`128-237`、`268-291`），通过 `CDataManagementService::GetUserData/SetUserData`（`exposure_controls.c:152-155`）改 UserData，再用 `/var/run/...-request/-response` 文件与 daemon 通信；只覆盖 `iso_step`/`iso_expansion`/`auto_iso_max`/`shutter limit`/Picture Wizard/色彩等（`exposure.h:4-10`、`407-486`；`remote.c:1400-1441`），**没有 M 档手动快门/光圈/ISO 直接设值**。
- NX300 要用同样的逻辑必须走 ptrace 注入（远程 `mmap2` + GOT/虚表槽改写，停窗 0.3-0.6 s，`NX300_PORT_ANALYSIS.md:371-377`；LUT loader 先例 `NX300_PORT_ANALYSIS.md:325-327` 还提醒 pid 不可靠、用 `/proc/PID/stat` 第 22 字段 starttime），且要针对 1.45 重新解析符号/偏移。
- 在 daemon 进程里直接调用 `UI_Set_Value`/`UI_Set_DB_Value_Capture_Menu` 不可行：它们是 `di-camera-app` 进程内函数，跨进程只能注入执行或 ptrace 远程调用；后者同样需要暂停线程、构造寄存器/栈，风险与 ptrace agent 同量级。
- **结论**：工作量和风险最大，且上游现成逻辑不解决“直接设快门/光圈”；**不作为首选**。只有 B 被实拍证明“写字段不生效”且 A 的体验不够时，才立项 C。若做 C，必须复用上游的护栏设计：桥身份校验（pid/namespace/starttime）、请求超时、`flock` 互斥、回读不一致返回 502、只读模式（`exposure.h:105-110`、`394-411`）。

### 2.4 路线对比表

| 维度 | A：按键注入模拟 UI | B：`process_vm_writev` 写字段 | C：ptrace 进程内 agent |
|---|---|---|---|
| 直接设值 | 否（步进/菜单） | 是（实验确认后） | 是（可调内部 setter） |
| 新相机端机制 | 不需要（现有注入） | 需要新增写入模块（草稿已写） | 需要 ptrace 注入 + NX300 1.45 适配 |
| 对相机状态一致性 | 最好（走原生 setter/DB/UI） | 差（跳过 DB/通知，多副本风险） | 好（若调到原生 setter） |
| 写入紧跟风险 | 无内存写入 | 中高（可回滚/重启恢复） | 高（停窗、看门狗、可能崩） |
| 当前可交付性 | 现在就能做手势映射 | 需 Phase 1 只读确认后单字段试写 | 需单独立项逆向/移植 |
| 速度/体验 | 慢（约 0.4s/步） | 快（一次写入） | 快（一次请求） |
| 推荐阶段 | **Phase 1.5** | **Phase 2（默认锁定）** | 后备 Phase 3 |

---

## 3. 推荐方案（分阶段）

### Phase 1：只读确认（零风险，先在机上做）

目标：把“候选地址 → 参数语义/编码”钉死，特别是 EV。产出：每个参数的前后快照 diff 记录。

工具：
- PC 侧 `D:\nx300work\out\m-mode-draft\probe_params.py`（只用 GET `/api/v1/params`、`/api/v1/fields`、`/api/v1/camera/status`；若实验实例有 `/api/v1/params/candidates` 也顺带读）。
- 相机侧 `D:\nx300work\out\m-mode-draft\nx-param-probe.c`（仅 `process_vm_readv`，额外覆盖 `0x338654`、`0x4df8cc`、`0x4df8c0`、`0x5c3890` 等不在 `/api/v1/fields` 输出中的地址；需用户后续自行编译上传，本轮未编译产物/未部署）。

执行思路（详见 §5）：
1. 相机转盘置 M，确认 `/api/v1/camera/status` 返回 `"mode":"M"`，同时以 `cat /sys/devices/platform/d4keys-polled/mode` 读到 `9` 为准。
2. 依次对 EV、快门、光圈、ISO 做“手动改前快照 → 相机上改一个参数 → 改后快照 → diff”，每个参数至少做“0→+1→0”或“A→B→A”两次，确认地址可逆、同一地址变化。
3. EV 重点看：`0x4df5c8`、`0x338654`、`0x4df8cc` 中哪些随 EV 改变、值从多少变到多少；如果 `0x4df5c8` 只在 0..2 变化而 `0x338654` 随 ±3 EV 变化，则写入目标要改为 `0x338654`（或说明需写多处），**不要盲写 `0x4df5c8`**。

### Phase 1.5：按键注入闭环（可立即用的低风险路线）

目标：先实现“能远程调 M 参数”的用户价值，不碰内存。
1. 用现有 `:8082` 的 `/api/v1/liveview/ui_stream` 或 `/api/v1/osd/snap` 观察相机界面（`docs/osd-composite.md:23-40`、`224-255`）。
2. 用人工/脚本方式试发候选键（`Fn`=`XF86HomePage`、`EV`=`XF86Reload`、`ISO`=`XF86Launch7`、`JOG_CW/CCW`=`XF86AudioNext/Prev`、`WHEEL_CW/CCW`=`Left/Right`、`OK`=`KP_Enter`、方向键=`KP_Up/Down/Left/Right`、`MENU`=`Menu`），每次发完读 `/api/v1/params`，记录哪些键/序列能改 EV/ISO/快门/光圈。
3. 把确认后的序列固化成客户端宏/服务端辅助函数（仍走现有 `/api/v1/input/inject`，无需改 daemon）；闭环逻辑：读当前值 → 计算步数 → 逐步发键 → 每步后读回/看 UI → 超时就发 `MENU` 退出并报错；录像/回放状态拒绝执行。

### Phase 2：受护栏单字段写入实验（仅在 Phase 1 通过后）

目标：验证 `process_vm_writev` 是否能让实际曝光生效。建议先只试 **EV**（前提：Phase 1 已确定 EV 的字段地址、编码、范围；若 Phase 1 发现需要改 `0x338654`，则把 `params_write.c` 的 EV 表项地址/范围改成实测目标，且每次仍只写一个地址）。
1. 在 PC 上把 `params_write.c`/`.h` 放进 `remote/daemon/`，应用 `api_server.c.patch`，把 `params_write.c` 加进 `build-neon.ps1` 的 daemon 源文件列表；**编译到新名字**（如 `nx-daemon-pwtest`）。
2. 将草稿里的 `PARAMS_WRITE_ENABLE_EV` 临时改为 `1`（或 `-DPARAMS_WRITE_ENABLE_EV=1`），并按 Phase 1 结果修正 `s_candidates` 中 `ev` 的地址/范围/名称；**其他字段开关保持 0**。
3. 部署到相机**新目录/新文件名**（如 `/mnt/mmc/nx-pw-exp/`），用 `NX_HTTP_PORT=8084` 起实验实例（`DISPLAY=:0`，`setsid ... < /dev/null &`），**不碰 `:80` 生产 daemon、`:8081` 取景代理、`:8082` UI 实验实例**（`docs/osd-composite.md:151-158`、`204-209`；`remote/docs/RESUME.md:43-55`、`90-95`）。
4. 先只读验证实验实例：`GET :8084/api/v1/params/candidates` 看候选值/解锁状态；确认 `pid` 与 `/proc/<pid>/comm` 一致。
5. 按 §5.3 做单字段写入 + 回读 + 实拍验证；失败即停、回滚；不要批量/多字段。

---

## 4. 草稿与安全护栏说明

### 4.1 草稿文件位置

| 文件（绝对路径） | 作用 | 本轮状态 |
|---|---|---|
| `D:\nx300work\out\m-mode-draft\probe_params.py` | PC 侧只读探针：`snapshot` / `diff` / `watch`，只发 GET，高亮候选地址变化 | 已写；`python -m py_compile` 通过；**未连接相机** |
| `D:\nx300work\out\m-mode-draft\nx-param-probe.c` | 相机侧只读探针：`process_vm_readv` 读取字段 + `0x338654`/`0x5c3890` 等诊断地址 | 已写；zig arm 静态编译本地通过；**未部署、未运行** |
| `D:\nx300work\out\m-mode-draft\params_write.h` | 受护栏写入模块接口（结果结构/候选只读 JSON） | 已写 |
| `D:\nx300work\out\m-mode-draft\params_write.c` | 受护栏写入实现；默认所有字段 `enabled=0`；`process_vm_writev` 单次写 + 双回读 + 回滚 | 已写；zig `-c` 编译通过；**未集成、未运行** |
| `D:\nx300work\out\m-mode-draft\api_server.c.patch` | 对 `remote/daemon/api_server.c` 的统一 diff：加 `params_write.h`、`POST /api/v1/params/set`、`GET /api/v1/params/candidates`、注入捕获冷却钩子 | 已生成；`git apply --check` 通过；应用后的 `api_server.c` zig `-c` 编译通过；**仓库未改动** |

> 本轮验证：`git -C D:\nx300work\nx300-mod status --porcelain=v1` 为空（仓库干净）；临时编译产物已清理，草稿目录只留源码/补丁。

### 4.2 `params_write.c` 已实现的护栏

`POST /api/v1/params/set?field=<name>&value=<int>&confirm=1` 内部顺序（任一失败立即返回，不重试、不批量）：

1. **仅 POST**（API 层；GET 返回 405）且 `confirm=1`（模块层也检查，缺失返回 403）。
2. **机型/固件**：`get_nx_model()==NX_MODEL_NX300` 且 `get_nx_model_version()` 含 `"1.45"`，否则 403。
3. **字段白名单 + 默认锁定**：未知字段 400；诊断字段/未解锁字段 403；`PARAMS_WRITE_*` 默认全为 `0`，必须改宏重编实验实例才能解锁。
4. **范围白名单**：写入值必须在表项 `min..max` 内，否则 400；**写前读到的原值也必须在同一合理范围**，否则 409 拒绝（防止地址/状态漂移时误写）。
5. **仅 M 档**：直接读 `/sys/devices/platform/d4keys-polled/mode`（不走 `status.c` 缓存），必须 `== 9`；写前再查一次，写后复查一次，任一不符则拒绝/回滚。
6. **避让快门/录像**：`api_server.c` 在 `/api/v1/input/inject` 后调用 `params_write_note_input(command)`；若 5 秒内注入过 `S1`/`S2`/`Super_L`/`Super_R`/`XF86WebCam`，返回 409。
7. **pid/身份**：`params_find_pid()` 得到 pid 后检查 `/proc/<pid>/comm` 是 `di-camera-app-n` 或 `di-camera-app`；读 `/proc/<pid>/stat` 第 22 字段 starttime；写前/写后都必须一致。
8. **地址可写映射**：解析 `/proc/<pid>/maps`，要求目标地址落在 `rw` 映射内，否则 503。
9. **单字写**：每次只写 `width` 字节（候选为 4 或 2 字节；`process_vm_writev` 必须返回值等于 width）；不循环重试。
10. **双回读 + 身份复查**：写后 20 ms、100 ms 各读一次，值都必须等于请求值，且模式仍为 M、starttime/comm 不变，才返回 `ok:true, verified:true`。
11. **失败回滚**：任何校验失败，若进程仍在，单次尝试写回 `before` 并回读；回读等于 before 报 `rolled_back:true`；否则报 502 `rollback failed; reboot to restore`。
12. **限速**：两次写入至少间隔 500 ms（409）。
13. **只读诊断端点**：`GET /api/v1/params/candidates` 只读列出候选地址/值/是否解锁，无写副作用。

### 4.3 草稿未覆盖 / 残留风险

- **物理快门/录像无法完全感知**：只能追踪经 daemon 注入的 S1/S2/REC；用户直接按机身快门或相机自动进入回放/录像无法在 daemon 内可靠检测。因此仍要求操作者确认“未在拍照/录像”，且建议写入前先看 UI 流/OSD。
- **回读窗口有限**：只验证 120 ms 内未被覆盖；相机之后（例如菜单切换、模式变化）仍可能覆盖字段，客户端需延迟再读一次 `/api/v1/params`/`/api/v1/fields` 确认。
- **单字段不能保证实拍生效**：`params_write.c` 不写 DB、不发通知；EV/ISO 是否真正影响实际曝光必须用照片/EXIF/亮度验证，不能只看字段回读。
- **多副本字段**：快门/光圈/ISO 涉及派生/镜像字段，草稿明确不建议首轮写；如要扩展，必须先写清字段协调方案并重新评审（很可能需要走 C）。
- **生产影响**：任何新 daemon 必须独立端口/独立文件名；不要覆盖 `:80` 生产实例；同时只允许一个 writer。
- **运行时权限**：草稿假设 daemon 以 root/与 `di-camera-app` 同 uid 运行（现有只读已成立）；若 `process_vm_writev` 返回 EPERM，不降级 ptrace，直接报错。
- **JSON 错误字段**：`params_write_set` 返回静态英文错误串，API 原样嵌入（无双引号转义问题来自静态表；`field` 已在 API 层限制为 `[a-z0-9_]`）。

---

## 5. 最小实机验证步骤（供后续上机，本轮未执行）

### 5.0 上机前检查表（逐项勾选）

- [ ] 确认相机 modem/网络可达，PC 与相机同一局域网；记录相机 IP。
- [ ] 确认相机转盘在 **M**：`GET /api/v1/camera/status` 的 `mode` 为 `M`，且 `cat /sys/devices/platform/d4keys-polled/mode` 输出 `9`。
- [ ] 确认当前不在拍照/录像/回放，相机空闲内存足够（参考历史只余 5–9 MB；不要同时跑新的重进程）。
- [ ] 确认 `:80` 生产 daemon 与 `:8081` 代理、`:8082` UI 实验实例状态；**不在生产实例上做写实验**。
- [ ] 记录当前 `/api/v1/params`、`/api/v1/fields` 快照到 PC。
- [ ] 检查 SD 卡/FTP 规则：只传新文件名，不覆盖已有文件；不写系统分区；后台进程用 `setsid ... < /dev/null &`（`docs/osd-composite.md:204-209`；`RESUME.md:90-95`）。
- [ ] 想好恢复路径：停实验实例；相机重启可清除本次 `.bss` 写入；必要时 `reboot`（约 30 秒恢复，重启后地址不变但值回到存储/默认状态）。
- [ ] 准备一台能发 HTTP 的 PC 跑 `probe_params.py`（只 GET）；准备通过 telnet/串口看相机 shell 输出以便异常时止损。

### 5.1 Phase 1：只读确认（不写内存）

1. **基线**：
   ```powershell
   python D:\nx300work\out\m-mode-draft\probe_params.py snapshot `
     --base http://192.168.1.142 --out D:\nx300work\out\m-mode-probe\base.json
   ```
2. **EV 实验**：在相机 M 档手动把 EV 从 0 调到 +1（或 +0.3），等 OSD 稳定，做 `snapshot ev_p1.json`；再调回 0 做 `snapshot ev_0b.json`；分别 `diff base.json ev_p1.json`、`diff ev_p1.json ev_0b.json`。观察 `0x4df5c8`、`0x4df8cc`、`0x338654`（后者需实验实例 candidates 或 `nx-param-probe`）哪个变化、变化幅度；记录 EV 显示值与原始值的映射关系。
3. **快门 / 光圈 / ISO 实验**：同样做“改前/改后/恢复”三次快照：
   - 快门：M 档把快门从 1/8 调到 1/500（参考文档实测 8→500）；确认 `0x4df5dc/5de`、`0x4df5b8`、`0x4df5e8` 的变化；
   - 光圈：调 F8.0→F5.6（如果镜头可变光圈；`aperture10` 80→56、`av16` 96→80）；
   - ISO：800→3200（`0x5c3890` 800→3200；同时看 `0x4df648/64c`、`0x4df72c` 的变化）。
4. **EV 的判定分支**（决定 Phase 2 是否能写 EV）：
   - 若 `0x4df5c8` 随 EV 显示值在 0..18 变化且与 OSD 可逆对应，并且 `0x338654` 与其同步：写入候选可先按实测地址/范围修正后试；
   - 若 `0x4df5c8` 仅在 0..2 变化（像步进/显示模式），而 `0x338654` 才随 EV 档位变化：**不要把 0x4df5c8 当 EV 值写**；要么把草稿 EV 候选改为 `0x338654`（需确认它写后相机是否重算 AE），要么暂停 EV 写入、先做 A；
   - 若都不变或变化不可逆：停止 B 路线，回到 A 或转 C 调研。
5. （可选，若在相机上有 root shell）运行只读 `nx-param-probe` 在 `base/改后/恢复` 三个时刻各存一份文本做 diff；它只读，不写磁盘/进程内存。

### 5.2 Phase 1.5：按键注入映射（不写内存）

1. 用 `probe_params.py watch --base http://192.168.1.142 --seconds 60` 在 PC 上实时看参数变化；同时打开 UI 流（现有 `:8082` 的 `/api/v1/liveview/ui_stream` 或网页取景）。
2. 依次测试候选键（每个键后等 ≥0.6 s；若弹出菜单，观察 UI 流/抓图）：
   - `XF86HomePage`（Fn）、`XF86Reload`（EV）、`XF86Launch7`（ISO）、`XF86AudioNext/Prev`（JOG）、`Left/Right`（WHEEL）、`KP_Enter`（OK）、`KP_Up/Down/Left/Right`、`Menu`。
3. 记录每个参数（EV / ISO / 快门 / 光圈）的“打开菜单 → 选择项 → 调一格 → 确认 → 退出”的最短序列；验证连续调多档不误触其他项；把宏交给客户端做闭环。

### 5.3 Phase 2：单字段试写（以 EV 为例，条件：Phase 1 已确认 EV 地址/编码；默认锁定，需显式启用）

1. **本地构建实验二进制**（不改生产）：
   - 复制 `remote/daemon/` 到构建目录或工作副本；放入 `params_write.c`/`params_write.h`；应用 `api_server.c.patch`；在 `build-neon.ps1` 的 `$daemon` 数组加入 `'params_write.c'`；
   - 在 `params_write.c` 中按 §5.1 结果修正 `ev` 候选的地址/范围/名称，并把 `PARAMS_WRITE_ENABLE_EV` 设为 `1`（其他宏保持 0）；编译输出如 `nx-daemon-pwtest`。
2. **上传/启动实验实例**（不覆盖旧文件；新目录如 `/mnt/mmc/nx-pw-exp/`；不 kill `:80` daemon）：
   ```sh
   cd /mnt/mmc/nx-pw-exp && DISPLAY=:0 NX_HTTP_PORT=8084 \
     setsid ./nx-daemon-pwtest > /tmp/nx-daemon-pwtest.log 2>&1 < /dev/null &
   ```
   确认 `curl -s http://127.0.0.1:8084/api/v1/params/candidates` 返回 `mode:9`、`pid` 正确、`enabled:false/true` 与编译一致。**先只读**：确认 `curl http://127.0.0.1:8084/api/v1/params` 与生产 `:80` 读到的一致。
3. **单字段试写**：
   - 记录 `GET /api/v1/params` 与 `GET /api/v1/fields` 基线；
   - 发 `POST http://<cam>:8084/api/v1/params/set?field=ev&value=<按实测编码的目标值>&confirm=1`（注意：即使客户端用 GET 习惯，此接口**只接受 POST**）；
   - 期望响应：`ok:true, verified:true, before:<原值>, after:<目标值>, rolled_back:false, rollback_needed:true`。
4. **写后确认**（至少做以下全部）：
   - 立即和 10 秒后各读一次 `GET :8084/api/v1/params`、`/api/v1/fields`，确认目标字段仍为请求值且派生读数符合预期（EV 的 OSD 显示、曝光条等；ISO 则看 `iso` 是否变化）；
   - 通过 UI 流/截图确认相机界面显示与参数一致（`docs/osd-composite.md` 的 `ui_stream`/`ui_pair` 或网页取景）；
   - 拍一张测试照片：检查 EXIF 的曝光补偿/ISO/快门/光圈是否与设定一致；EV 可对比同场景亮度变化；确认拍照过程相机正常、不重启；
   - 进入 MENU/Fn 再退出、换一下参数再读回，观察相机是否把字段覆盖回旧值（验证 DB/内部状态是否同步）。
5. **回滚与收尾**：
   - 用同接口把 `value` 设回 `before` 原值，确认回读一致；
   - 停掉 8084 实验实例（不要影响 8081/8082/80）；若任何异常（返回非 200/502、回读不一致、相机无响应、重启、实拍未变化）：**停止后续所有写入**；若 `rolled_back:false` 或相机异常，重启相机（约 30 s，内存写入随重启清除）。
6. **只有在 EV 成功且实拍/回读均一致后**，才考虑：
   - ISO：优先用 Phase 1 确认的权威字段（`0x4df64c` 或 `0x4df648`，先只试一个），观察 `0x5c3890` 实际 ISO 是否同步；
   - 快门/光圈：因涉及多字段/非对齐/派生 Tv/Av，**不要用当前单字段草稿直接写**；需要先设计多字段原子性/或走 Phase 3 ptrace 调用原生 setter（`set_tv`/`set_av`/`set_iso`）。

---

## 6. 证据索引（路径与行号）

- `D:\nx300work\nx300-mod\remote\daemon\params.c:1-19`（地址注释）、`:32-33`（EXPO/ISO 区间）、`:94-107`（`process_vm_readv`）、`:109-184`（读取/合理性校验）
- `D:\nx300work\nx300-mod\remote\daemon\fields.c:20-23`（字段表区间）、`:41-78`（已知名字）、`:79-112`（读 203 项）
- `D:\nx300work\nx300-mod\remote\daemon\api_server.c:69-96`（camera/status）、`:830-923`（输入注入/触摸/对焦）、`:931-936`（前缀）、`:999-1038`（/api/v1/params）、`:1060-1098`（分发）、`:1110-1115`（NX_HTTP_PORT）
- `D:\nx300work\nx300-mod\remote\daemon\input.c:116-158`（注入管道）、`:160-175`（keep-alive）
- `D:\nx300work\nx300-mod\remote\daemon\status.c:243-293`（模式缓存与 sysfs）、`:259-288`（case 9=M）
- `D:\nx300work\nx300-mod\remote\daemon\shutter.c:6-14`（静音快门 `st` 命令，仅背景）
- `D:\nx300work\nx300-mod\remote\docs\nx300-params-reverse-engineering.md:14-22`（只读方式）、`:24-40`（已验证地址）、`:56`（重启地址不变）、`:60-70`（HTTP 延迟/成功率）、`:127-139`（非 PIE/字段表）、`:142-164`（/api/v1/fields）、`:216-232`（GetSettingPtr）、`:279-281`（EV/ISO 索引）、`:393-396`（set_iso 枚举）
- `D:\nx300work\nx300-mod\remote\docs\nx300-field-map.md:7`（0x04 EV）、`:9-12`（0x07-0x0a 快门/光圈）、`:21-22`（ISO 索引）、`:107`（0xb3 EV）
- `D:\nx300work\nx300-mod\docs\osd-composite.md:23-40`（:8082 接口）、`:65-68`（菜单/抓屏时延）、`:151-158`（实验实例不碰 :80）、`:204-209`（SD 卡新文件名与回滚）、`:224-255`（ui_stream 增量推流）
- `D:\nx300work\nx300-mod\remote\docs\RESUME.md:43-55`（daemon 重编历史硬约束）、`:90-95`（FTP/后台/重启注意）
- `D:\nx300work\nx300-mod\docs\legacy\NX300_PORT_ANALYSIS.md:325-327`（pid 复用与 starttime）、`:360-377`（LD_PRELOAD 不成立、必须 ptrace、停窗 0.3-0.6s）
- `D:\nx300work\nx300-mod\remote\camera\autoexec.sh:23`（unset LD_*）
- `D:\nx300work\out\wifi-remote-analysis.md:311`（dial=9）、`:314-317`（现有接口与写入机制候选）、`:353-365`（§5.3 M 模式结论）、`:383`（daemon 只读端点盘点）、`:413`（只读 sysfs 命令）
- 上游参考：`D:\nx300work\nx300-mod\upstream\nx300m-mod\runtime\exposure_controls.c:2`（NX300M 1.15）、`:128-237`（request/response 桥）、`:152-155`（UserData API）、`:248-291`（ready/Ecore 定时器）；`...\mod\metol\remote\exposure.h:105-110`（只读模式）、`:394-411`（回读不一致报错/只读拒绝）；`...\mod\metol\remote\remote.c:1314`、`:1400-1441`（/api/v1/exposure 路由）
- 离线反汇编对象：`D:\nx300work\camroot\usr\bin\di-camera-app-nx300`（3,217,720 B）；本轮函数：`set_ev @0x91fbc`、`set_iso @0x92394`、`UI_Set_Value @0x168758`、`UI_Set_Value_Capture_Menu @0x154834`、`UI_Set_Value_Control @0x15d244`、`UI_Get_Value @0x168618`、`UI_Get_Value_Pointer_Capture_Menu @0x15623c`、`UI_Set_DB_Value_Capture_Menu @0x159584`。

---

## 7. 一句话给下一步的执行者

**先不要写相机内存**：先跑 Phase 1 只读快照/差分，把 EV（重点 `0x4df5c8` vs `0x338654`）与快门/光圈/ISO 的地址和编码钉死；同时把 M 档按键手势映射出来（Phase 1.5）作为可立即使用的低风险远程调参；只有只读证据齐了，再用 `out/m-mode-draft/` 的实验实例在非生产端口单字段试写 EV，并通过 `/api/v1/params` + UI 流 + 实拍照片三重验证。
