# NX300（固件 1.45）M 档调参写入路径分析（离线）

- 日期：2026-12-19
- 性质：**纯离线分析**；未连接/未操作相机（不 telnet/HTTP 写、不按键、不 ptrace 实机）。
- 样本：`D:\nx300work\camroot\usr\bin\di-camera-app-nx300`
  - 与 `D:\nx300work\nx300-lut-port\stock\di-camera-app-nx300` 相同，md5 `87d09dce457fb07fb5b1f8cc8831f9f7`
  - ELF32 ARM EABI5，`ET_EXEC`（非 PIE，vaddr == 运行时地址），stripped，`.dynsym` 5553/5548 个导出符号（含 C++ 修饰名）
  - `.text` 0x6d058..0x2120ac，`.bss` 0x321368..0x4e32c8
- 工具：Python 3.12 + pyelftools + capstone 5.0.7（`disasm_re.py`）；交叉编译 zig 0.13 `arm-linux-musleabi -mcpu=cortex_a9 -static`
- 相关旧资料已核对：`nx300-remote/docs/nx300-params-reverse-engineering.md`、`nx300-field-map.md`、`daemon/*.c`、以及本任务实测 `out/m-mode-draft/write_test_log.md`。

---

## 0. 结论速览

1. **旧库地址全部命中本地样本**：`UI_Set_Value @ 0x168758`、`UI_Set_DB_Value_Capture_Menu @ 0x159584`、`UI_Get_Value @ 0x168618`、`UI_Get_Value_Pointer_Capture_Menu @ 0x15623c`、`UI_Get_DB_ID_Capture_Menu @ 0x156f64`、`set_iso @ 0x92394`、`set_ev @ 0x91fbc`、`UpdateDiskIsoStep @ 0xb4cbc / 0xc61c8`。
2. **ID 语义是 `eUI_VALUE_ITEM` 枚举（不是内存地址）**：0..0xd9 属于 Capture 菜单。ISO/Av/Tv/EV 对应：
   - **EV 补偿 = id `0x03` → 字段 `0x4df5c4`（prefman `0x18`）**（旧库把 `0x4df5c8` 当 EV 字段是误判）
   - **Av = id `0x09` → `0x4df5e4`（prefman `0x08`）**
   - **Tv 用户设定 = id `0x0a` → `0x4df5e8`（prefman `0x10`）**；`/api/v1/params.tv16` 读的 `0x4df5b8` 是**相机回读的实际 Tv**（由 `CAPPGUIPreviewView` 从 CCaptureAeInfo 写回），不是 UI 设定字段
   - **ISO 整档 = id `0x1a` → `0x4df648`（prefman `0x64`）**；**ISO 1/3 档 = id `0x1b` → `0x4df64c`（prefman `0x6c`）**
   - ISO 步进 = id `0x57` → `0x4df72c`（0=1/3 档，1=整档，实测推断）
   - 当前模式 = Control id `0x3f0` → `0x4dfbac`（`UI_Get_Value(0x3f0)`，用于 DB id 选择）
3. **`set_iso / set_av / set_tv / set_ev` 不是 setter**：它们只被 `CAPPGUIPreviewView::ShowBottomBar` 调用，读取当前 UI 字段、选图标/字符串并调用 `osd_set_text` / `osd_set_image`，**不写字段、不下发相机**。`UpdateDiskIsoStep` 是 I/Fn/SmartPanel 菜单行列表构建函数，也不写曝光。
4. **真正让设置生效的路径**：
   ```
   UI_Set_Value(id, v)  (或直接写字段)
       ├─ 写字段指针表指向的 .bss 字段
       └─ UI_Get_DB_ID_Capture_Menu(id, UI_Get_Value(0x3f0)) → UI_Set_DB_Value_Capture_Menu(db, v)
              └─ pref_set_long(1, pref_off, v)   // 仅同步 prefman 共享内存
   ［单靠 UI_Set_Value 仍不生效］
   UI_Set_Attributes(id, v)  → 0x1b43e8 内层分发 → 各 apply 函数
       ├─ ISO(id 0x1a/0x1b)：索引→ISO 数值 → 0x1b934c(4, iso)
       │        → mm_camera_set_usr_attributes(handle, 4, iso)
       │        + 0x1b8bd0() 更新 ISO 相关 usr/var 属性
       ├─ Av(id 0x09)：UI_Set_Camera_Variable_Int_Attribute(0x100, av16)
       │        → mm_camera_set_var_attributes(handle, 0x100, av16, 4)
       ├─ Tv(id 0x0a)：变量属性 0x101 → mm_camera_set_var_attributes
       ├─ EV(id 0x03)：索引→(deciEV<<16)|0x0a → 变量属性 0x103 → mm_camera_set_var_attributes
       └─ id 0x04 / 0x57 等：无属性处理（0x1b43e8 默认直接返回）
   UI_Change_Menu_Value(id, v, 1) = UI_Set_Value + UI_Set_Exceptional_Value_And_Dim_On_Item_Change
                                    + UI_Set_Attributes(id, UI_Get_Value(id)) + UI_Calculate_Remain(0)
   ```
   （`mm_camera_set_usr_attributes` PLT 0x6a82c，`mm_camera_set_var_attributes` PLT 0x6ca40；handle 取自 `*(0x4e0048+4)`。）
5. **prefman 单写 `0x64=5` 无效的原因**：`prefman set` 只改 libprefman 共享内存，没有任何通知；`di-camera-app` 不在后台轮询它。它只在一部分“变量加载”路径（`UI_Load_Variable` @0x165b60，被 `UI_Load_Variable_Current_Mode @0x165780` 等调用）里通过 `UI_Get_DB_Value_Capture_Menu(db)` 把 prefman 值读回字段并 `UI_Set_Value`，随后 `UI_Set_All_Attributes(0)` 才下发相机。实测的 `st key mode smart; st key mode m` bounce 并未把 `pref 0x64=5` 读回字段 `0x4df648`（仍为 6），说明该按键 bounce 路径没有走这个加载器，或 `0x3f0` 模式值走了非 normal 的 DB 分支；所以单写乃至成对写 prefman + bounce **不能断言可行**（见 §6）。
6. **推荐写入路径（方案 A′）**：在相机进程 UI 主线程上，暂停该线程 → 直接写 `0x4df648`/`0x4df64c` 成对字段 → 在进程内调用官方 helper：
   `UI_Set_DB_Value_Capture_Menu(0x10, whole)`、`UI_Set_DB_Value_Capture_Menu(0x12, third)`（强制写 prefman `0x64/0x6c`，不依赖 `0x3f0` 分支）→ `UI_Set_Exceptional_Value_And_Dim_On_Item_Change(0x1a)` → `UI_Set_Attributes(0x1a, whole)`、`UI_Set_Attributes(0x1b, third)` → 恢复寄存器/栈并 detach。预计附加冻结 **约 20–200 ms（仅 UI 线程，最坏超时 3 s）**。
7. 产物：
   - 文档：`D:\nx300work\out\m-mode-write-path.md`
   - 草稿目录：`D:\nx300work\out\m-mode-write-draft\`（离线校验、逻辑表、只读探针 C 与 ARM 二进制、ptrace 注入器 C 与 ARM 二进制、反汇编映射表）
8. **遗留不确定项**见 §10；当前任务未在相机上执行任何一步。

---

## 1. 如何从本地样本核实地址

1. 读 ELF：`pyelftools` 解析 `.dynsym`（5548 个带地址的 STT_FUNC，名字为真实导出名），确认非 PIE `ET_EXEC`，`PT_LOAD` 映射 vaddr→文件偏移（`disasm_re.py:v2o`）。
2. 对每个符号名搜索得到地址/大小：
   - `_Z12UI_Set_Value14eUI_VALUE_ITEMi @ 0x168758`（284 B）
   - `_Z25UI_Set_Value_Capture_Menu14eUI_VALUE_ITEMi @ 0x154834`（168 B）
   - `_Z12UI_Get_Value14eUI_VALUE_ITEM @ 0x168618`（320 B）
   - `_Z25UI_Get_Value_Capture_Menu14eUI_VALUE_ITEM @ 0x1547e8`（76 B）
   - `_Z33UI_Get_Value_Pointer_Capture_Menu14eUI_VALUE_ITEM @ 0x15623c`（3368 B）
   - `_Z25UI_Get_DB_ID_Capture_Menu14eUI_VALUE_ITEMi @ 0x156f64`（2012 B）
   - `_Z28UI_Set_DB_Value_Capture_Menu15eDB_SYSTEM_MENUi @ 0x159584`（4836 B）
   - `_Z28UI_Get_DB_Value_Capture_Menu15eDB_SYSTEM_MENU @ 0x157fe4`（5536 B）
   - `_Z20UI_Change_Menu_Value14eUI_VALUE_ITEMib @ 0x15ae98`（544 B）
   - `_Z17UI_Set_Attributes14eUI_VALUE_ITEMi @ 0x1b3ff0`（1016 B）
   - `_Z21UI_Set_All_Attributes13eUI_ALL_ATTR @ 0x1b3a68`（1416 B）
   - `_Z7set_isoi @ 0x92394`、`_Z6set_evi @ 0x91fbc`、`_Z6set_avi @ 0x91afc`、`_Z6set_tvi @ 0x91d60`
   - `_ZN14CAPPGUIIfnView17UpdateDiskIsoStepEi @ 0xb4cbc`、`_ZN21CAPPGUISmartPanelView17UpdateDiskIsoStepEi @ 0xc61c8`
   - `_Z27UI_Manange_Lens_Information19eUI_LENS_INFO_CHECK @ 0x1657d4`（大函数，含 0x4df5b4/0x4df5b8 回写）
3. 反汇编用 capstone ARM 模式；对 PLT（`.plt` 0x6a278..0x6d058）用小模拟器解析 `add ip,pc; add ip,ip; ldr pc,[ip,#x]`，结合 `.rel.plt` 得到 `pref_set_long / pref_get_long / mm_camera_set_var_attributes / mm_camera_set_usr_attributes` 等真实调用名。
4. 对巨型 switch（`ldrls pc,[pc,r3,lsl #2]`）直接读跳表数组并反汇编每个 case 块，提取返回常量/所调用 helper/所设置偏移（脚本：`offline_verify.py` 自动复现并断言）。
5. 直接写字段的代码极少（编译器把 0x4df5xx 地址放进字面量池，只有 `UI_Get_Value_Pointer_Capture_Menu` 的跳表体引用）；绝大部分访问经 `UI_Get_Value(id)/UI_Set_Value(id)` 索引间接访问——这解释了为什么字符串里找不到字段地址。

**旧文档核对**：`UI_Set_Value/Get_Value` 地址完全一致；`set_iso/set_ev/UpdateDiskIsoStep` 名称地址一致但**语义不是 setter**（见 §2/§4）。

---

## 2. `UI_Set_Value` / `UI_Get_Value` 的 ID 语义与字段映射

### 2.1 `UI_Set_Value(id, v)` @ 0x168758（`UI_Get_Value` 同构）

按 `id` 分发到 6 个菜单域（比较链，见 `offline_verify.py`）：

| 条件 | 目标函数 |
|---|---|
| `0 <= id <= 0xd9` | `UI_Set_Value_Capture_Menu` @0x154834（本文关注域） |
| `0x1f3 < id <= 0x294` | `UI_Set_Value_PB_Menu` @0x160514 |
| `0x383 < id <= 0x3b6` | `UI_Set_Value_Common_Menu` @0x15de90 |
| `0x3e7 < id <= 0x42e` | `UI_Set_Value_Control` @0x15d244（`0x3f0` 在此域） |
| `0x577 < id <= 0x5a3` | `UI_Set_Value_Development_Menu` @0x168d74 |
| `id == 0x71a` | `UI_Set_Value_WiFi_Info` @0x1636a4 |

因此 **ISO/Av/Tv/EV 的 id 是 `eUI_VALUE_ITEM` 常量，不是地址**。

### 2.2 `UI_Get_Value_Pointer_Capture_Menu(id)` @ 0x15623c

- `r3 = id - 1`，`cmp r3, #0xd7`，`ldrls pc, [pc, r3, lsl #2]`；跳表在 **0x156260**（216 项，覆盖 id 1..0xd8；id 0/0xd9 返回 NULL）。
- 每个 case 块返回字段地址（`movw/movt` 或 `ldr r3,[pc,#lit]`，字面量池 0x156c38 起；`fields.c` 的“203 项指针表”就是这段池子）。
- `UI_Get_Value_Capture_Menu(id)` = `p = UI_Get_Value_Pointer_Capture_Menu(id); return p ? *p : 0`。

已验证的相关 ID（全表见 `m-mode-write-draft/value_item_map.txt`）：

| eUI_VALUE_ITEM | 字段地址 | 旧命名/说明 | 备注 |
|---|---|---|---|
| `0x03` | `0x4df5c4` | EV 补偿索引 | **真正的 EV 补偿字段**；9=0.0EV，步进 1/3；实测 prefman `0x18` 随它同步（14→10） |
| `0x04` | `0x4df5c8` | 旧误标为 ev | `set_ev` 读它并钳到 0..2 作 OSD 图标选择；无 DB 映射（db=0）、无 `UI_Set_Attributes` 处理分支；**不是曝光补偿字段，不要写** |
| `0x05` | `0x4df5cc` | av_tv_sel | |
| `0x07` | `0x4df5dc` | shutter den/num（u16 对） | `UI_Get_Value` 返回 32 位打包 |
| `0x08` | `0x4df5e0` | fno | |
| `0x09` | `0x4df5e4` | **Av ×16 用户设定** | `/api/v1/params.av16` 读此地址；对应 prefman `0x08` |
| `0x0a` | `0x4df5e8` | **Tv ×16 用户设定**（旧名 shutter_info） | 实测等于 `tv16`；对应 prefman `0x10` |
| `0x1a` | `0x4df648` | **ISO 整档索引** | 0=AUTO,1=100,2=200,3=400,4=800,5=1600,6=3200,7=6400,8=12800,9=25600 |
| `0x1b` | `0x4df64c` | **ISO 1/3 档索引** | 0=AUTO,1=100,2=125,3=160,4=200,...,13=1600,...,16=3200,...,25=25600 |
| `0x1c` | `0x4df650` | WB | |
| `0x57` | `0x4df72c` | ISO 步进 | 0=1/3 档，1=整档（实测：整档/1/3 档逻辑多处按 ==1 / ==0 分支） |
| `0x3f0`（Control） | `0x4dfbac` | 当前 eUI_MODE | `UI_Change_Liveview_Mode` 用 `UI_Set_Value(0x3f0, mode)` 写入；`UI_Get_Value(0x3f0)` 被 `UI_Get_DB_ID_Capture_Menu` 当作默认参数 |

**未在表内但重要的邻近字段**：
- `0x4df5b8`（`/api/v1/params.tv16`）：`UI_Manange_Lens_Information`（0x167154/0x167180）用捕获信息 `[info+0x20]` 与它比较/回写，是**相机上报的实际 Tv**；`0x4df5b4` 同类（实际 Av/相关，0x167304/0x167400）。
- `0x4df5dc/0x4df5de`（den/num）、`0x4df5e2`（光圈×10）由实际曝光更新。
- `0x5c3890`（当前 ISO）/`0x5c3894`（ISO 上限）位于堆/其他映射，不在 ELF `.bss`，代码通过指针访问；`/api/v1/params.iso` 读它。

---

## 3. DB ID 与 prefman 偏移映射

### 3.1 `UI_Set_Value_Capture_Menu(id, v)` @ 0x154834 的反汇编等价

```c
void UI_Set_Value_Capture_Menu(int id, int v) {
    int *p = UI_Get_Value_Pointer_Capture_Menu(id);
    if (p) *p = v;                                  // 0x15486c..0x15487c 直接写字段
    int db = UI_Get_DB_ID_Capture_Menu(id, -1);     // 0x154888
    if (db != 0) UI_Set_DB_Value_Capture_Menu(db, v); // 0x1548a0..0x1548ac
    if (id == 0x7d && v != -1) UI_Set_Attributes(0x7d, v); // 0x1548b4..0x1548d0
}
```
- 先写字段，再写 prefman DB；**不调用 `UI_Set_Attributes`（除 id==0x7d）**。
- `UI_Set_DB_Value_Capture_Menu` @0x159584 是大 switch（db 1..0xcc，跳表 0x1595ac，204 项），192 个 case 直接 `pref_set_long(1, off, v)`；db 6/0x13/0xb4.. 等为 no-op（直接返回）。

### 3.2 `UI_Get_DB_ID_Capture_Menu(id, arg1)` @ 0x156f64

- 若 `arg1 == -1`：`arg1 = UI_Get_Value(0x3f0)`（0x156f84：`mov r0,#0x3f0; bl UI_Get_Value`）。
- 按 id 分发（跳表 0x156fa8，id 3..0xd2，208 项）。多数返回常量 db；**我们关心的字段走 helper 函数**：

| item id | helper | 语义 | `mode=0x3f0` 条件 |
|---|---|---|---|
| `0x1a` | 0x15c950 | ISO 整档 | mode≤0x1c 且 `1<<mode` 命中 `0x1000007c`（bit 2,3,4,5,6,28）→ **db 0x10**；否则 → db 0x11 |
| `0x1b` | 0x15c9a4 | ISO 1/3 档 | 同上条件 → **db 0x12**；否则 → db 0x13 |
| `0x09` | 0x15d158 | Av | mode ∈ {3,5,6} → **db 1**；否则 db 2 |
| `0x0a` | 0x15d1a8 | Tv | mode ∈ {4,5,6} → **db 3**；否则 db 4 |
| `0x03` | 0x15d0c8 | EV | mode≤0x1f 且 `1<<mode` 只落在被清零位集合 `{0,2,3,4,5,23..29,30}` 且非 bit28 → **db 5**；bit28(0x1c) 再判 `UI_Get_Value(0xb3)==1`；其余 → db 6(no-op) |
| `0x04` | — | — | 常量 **db 0**（无 DB 写入） |

### 3.3 DB ID ↔ prefman（application 1）偏移

Set 侧（`UI_Set_DB_Value_Capture_Menu`，跳表 0x1595ac）与 Get 侧（`UI_Get_DB_Value_Capture_Menu`，跳表 0x158010）已逐项核对：

| db id | 含义（与 item 对应） | Set `pref_set_long(1,off)` | Get `pref_get_long(1,off)` |
|---|---|---|---|
| 1 | Av（id 9 正常） | `0x08` | `0x08` |
| 2 | Av 备用 | `0x0c` | `0x0c` |
| 3 | Tv（id 0x0a 正常） | `0x10` | `0x10` |
| 4 | Tv 备用 | `0x14` | `0x14` |
| 5 | EV（id 3 正常） | `0x18` | `0x18` |
| 7 / 8 | 其它（WB/色彩等） | `0x1c` / `0x20` | `0x1c` / `0x20` |
| **0x10** | **ISO 整档（正常）** | **`0x64`** | **`0x64`** |
| 0x11 | ISO 整档（备用） | `0x68` | `0x68` |
| **0x12** | **ISO 1/3 档（正常）** | **`0x6c`** | **`0x6c`** |
| 0x13 | ISO 1/3 档（备用） | **no-op**（不写） | `0x70` |
| 0x14 | 其它 | `0x74` | `0x74` |
| 0x81 / 0x8d | 其它（iso step 等） | `0x214` / `0x220` | `0x214` / `0x220` |

**推断：M 档运行时 `UI_Get_Value(0x3f0)`（字段 `0x4dfbac`）应为 5**。
依据：实测 prefman `0x08=av16`（需 mode∈{3,5,6}）、`0x10=tv16`（需 mode∈{4,5,6}）、`0x18` 随 EV/ISO 变化（需 mode=5，mode=6 时 helper 对 EV 返回 no-op db 6），交集为 **mode=5**，且 mode=5 命中 ISO 正常分支（0x10/0x12）。上机只读读 `0x4dfbac` 即可确认。即使它不是 5，本文推荐序列会**显式调用 DB 0x10/0x12**，不依赖该分支。

---

## 4. 各字段“真正生效”的调用链

### 4.1 下游 apply：`UI_Set_Attributes(id, v)` @ 0x1b3ff0

- 若 id ∈ [0x16, 0xc1]：跳表 0x1b4018（id-0x16，172 项）；否则直接走默认 `0x1b43e8(id, v)`。
- 我们的 id（3, 4, 9, 0x0a, 0x1a, 0x1b, 0x57）都走 `0x1b43e8`（比较链分发到内联块）：

| id | `0x1b43e8` 块 | 调用 | 最终相机调用/行为 |
|---|---|---|---|
| `0x03` EV | 0x1b46d4 | `0x1b6bb4(v)` | 索引 0..18 → deci-EV：`[-30,-26,-23,-20,-16,-13,-10,-6,-3,0,3,6,10,13,16,20,23,26,30]`（9=0.0，步进 1/3；与实测 `0x18=14 ↔ OSD +1.7EV` 完全吻合）→ `r1=(deciEV<<16)|0x0a` → `UI_Set_Camera_Variable_Int_Attribute(0x103, r1)` → `mm_camera_set_var_attributes(handle,0x103,val,4)`；随后还有 OSD/UI 调用（未逐条展开） |
| `0x04` | 无分支 | — | 默认返回，**无任何动作** |
| `0x09` Av | 0x1b46f0 | `0x1b6b90(v)` | `UI_Set_Camera_Variable_Int_Attribute(0x100, v)` → `mm_camera_set_var_attributes(handle,0x100,v,4)` |
| `0x0a` Tv | 0x1b46e4 | `0x1b6b6c(v)` | `UI_Set_Camera_Variable_Int_Attribute(0x101, v)` → `mm_camera_set_var_attributes(handle,0x101,v,4)` |
| `0x1a` ISO 整档 | 0x1b47ac | `0x1b60d0(v)` + `0x1b8bd0()` | `0x1b60d0`：索引 0..9 → ISO 数值（0,100,200,400,800,1600,3200,6400,12800,25600）→ `0x1b934c(4, iso)`；`0x1b934c` @0x1b934c：`mm_camera_set_usr_attributes(*(0x4e0048+4), 4, iso)`；随后 `0x1b8bd0()` 按 `iso_step/0x1a/0x1b/0x3f0/0xcf/0xd0` 继续下发 `UI_Set_Camera_Variable_Int_Attribute(0x12e, ...)` 与 `0x1b934c(0x44, ...)` 等 ISO 相关属性 |
| `0x1b` ISO 1/3 档 | 0x1b47c0 | `0x1b61e0(v)` + `0x1b8bd0()` | `0x1b61e0`：索引 0..25 → ISO 数值（0,100,125,160,200,250,320,400,500,640,800,1000,1250,1600,2000,2500,3200,4000,5000,6400,8000,10000,12800,16000,20000,25600）→ 同一个 `0x1b934c(4, iso)`；随后 `0x1b8bd0()` |
| `0x57` iso_step | 0x1b43e8 里另分支 | — | 处理 iso_step 变化（重算/下发），本次未展开 |

- `UI_Set_Camera_Variable_Int_Attribute` @0x1b99ac → `mm_camera_set_var_attributes`（PLT 0x6ca40），参数布局 `(handle, var_id, value, 4)`。
- **旧库说 `set_iso` 写 `0x4df648` 是错的**：`set_iso`（0x92394，1088 B）只做 OSD 文本：读取 `UI_Get_Value(0x1a)`（arg==1 时）或 `UI_Get_Value(0x1b)`（否则），查字符串表，`snprintf` 后 `osd_set_text(0x290, ...)`；不写任何字段/不调用相机接口。`set_av/set_tv/set_ev` 同理（`set_ev` 末尾写的是 `*(0x338654)` 指向的 OSD 全局，不是 EV 字段）。四个函数的唯一调用者都是 `CAPPGUIPreviewView::ShowBottomBar`（0x9ae50/0x9ae64/0x9ae78/0x9ae8c）。

### 4.2 `UI_Set_Exceptional_Value_And_Dim_On_Item_Change(id)` @ 0x16dbd8

- id `0x1a`/`0x1b` → 0x16d190：
  - 读 `UI_Get_Value(0x57)` 存 `0x4e0060`；
  - 按 `iso_step` 选择有效 ISO 字段（==1 用 `0x1a`，否则用 `0x1b`），读其值；
  - 调 `0x16c4bc(*(0x4e00b0), value)`（复制/更新内部 ISO 相关表，内部也读 `0x1a/0x1b` 做循环比对）；
  - 调 `0x1699ec()`：把 `0x1a→0x4e0058`、`0x1b→0x4e00b8`、`0x57→0x4e0060`、`0x37→0x4e005c`、`0x4e→0x4e010c` 缓存；
  - 调 `0x169850()`。
- 最后调用 `UI_Excute_Apex_On_Item_Change(id)` @0x168128：id 0x1a/0x1b → mask `0x3002` → `CApexInterface::OnItemChange` → `CApex::OnItemChange(0x11f4f4)` 对 `0x3002` 落到 `CApex::onISOChange` @0x11d648，而该函数**是空函数（直接返回）**——即这里的 APEX 通知对 ISO 实际无效。
- 因此该函数的作用是**刷新 UI 侧缓存/内部表**，属于官方“改值后一致性维护”；是否必须调用未实测，但建议保留以贴近真实 UI 行为。

### 4.3 `UI_Change_Menu_Value(id, v, apply)` @ 0x15ae98（官方“改值并应用”）

```
if flag: UI_Set_Value(id, v); UI_Set_Exceptional_Value_And_Dim_On_Item_Change(id);
x = UI_Get_Value(id);
UI_Set_Attributes(id, x);
UI_Calculate_Remain(0);
```
- `UI_Set_Capture_Menu_Info_By_GUI`（0x1c1e00、0x1c1eec 等处）对菜单事件内联了同样的“Set_Value + Exceptional + Set_Attributes(Get)”序列。
- 这说明官方确认：**“Set_Value（字段+prefman）+ Exceptional + Set_Attributes（下发相机）”三者合起来才是一次完整生效写入。**

### 4.4 重新应用全部属性：`UI_Set_All_Attributes(all)` @ 0x1b3a68

- 遍历所有字段调用 `0x1b43e8(id, UI_Get_Value(id))`；对 ISO 部分（0x1b3c38 起）：
  - `UI_Get_Value(0x57)`（iso_step）；**若 ==0（1/3 档）→ 处理 `0x1b`（并带 `0x5a`）；否则 → 处理 `0x1a`（并带 `0x59`）**。
- 即：**任何时刻真正驱动相机的是 `0x1a` 或 `0x1b` 中由 `iso_step` 选中的那一个**；但真实 UI 改 ISO 时两个字段与 prefman 两个偏移都同步更新（实测 3200→1600：6→5、16→13、0x64 6→5、0x6c 16→13），所以编程写入必须**成对写**，否则切步进/重载/后续 UI 操作会把值改回去或造成不一致。

### 4.5 prefman → UI 字段的加载器：`UI_Load_Variable` @ 0x165b60

- 调用者：`0x165570`（`UI_Load_Variable_From_Rvf_To_Current_Mode+0x24`）、`0x1655a8`（`UI_Load_Variable_Pre_Smart_Pro_Mode+0x24`）、`0x1657a0`（`UI_Load_Variable_Current_Mode+0x28`）。
- 逻辑（0x165c14..0x165cb8）：`for (i = 0x16; i <= 0xd9; i++)`（flag 非 0 时跳过 i==0x16）：
  ```
  db = UI_Get_DB_ID_Capture_Menu(i, -1);   // 默认取 UI_Get_Value(0x3f0)
  if (db != 0) {
      v = UI_Get_DB_Value_Capture_Menu(db); // pref_get_long 对应偏移
      UI_Set_Value(i, v);                    // 写回字段 + 回写同偏移 prefman
  }
  ```
  循环后 `UI_Set_Exceptional_Value_And_Dim_Initialize` 等。
- `UI_Load_Variable_Current_Mode(mode, type)` @0x165780：先 `UI_Load_Variable(mode, 0, type)`，再 `UI_Set_All_Attributes(0)`（并把 ISO 下发相机），最后 `UI_Calculate_Remain`。

这证明 **静态上确实存在 “prefman → 字段 → 相机” 的整链**；但它是否被 `st key mode smart/m` 的按键 bounce 触发，实测是否定的（见 §6）。

---

## 5. 旧结论与本轮实测事件的对照

| 事项 | 旧资料/旧假设 | 本轮离线核实 |
|---|---|---|
| `set_iso` / `set_ev` / `UpdateDiskIsoStep` | 被当作 setter/重算函数 | ❌ 实为 OSD 文本/图标显示函数与菜单列表构建函数（`ShowBottomBar` / `UpdateDisk` 唯一调用者） |
| EV 字段 | `0x4df5c8`（旧 fields.c 命名 ev） | ❌ 真正 EV 补偿是 `id 0x03 → 0x4df5c4`（DB 5→pref `0x18`；apply 走 var attr `0x103`）；`0x4df5c8` 是 id 0x04 的辅助选择值 0..2，无 DB 映射、无 apply |
| `0x4df5c4` | “未命名，与 prefman 0x18 同变，语义待定” | ✅ 就是 EV 补偿索引（0..18，9=0，步进 1/3）；与实测 `0x18=14↔OSD +1.7EV`、`14→10↔+1.7→+0.3` 完全一致 |
| Tv 字段 | `0x4df5e8` 名为 shutter_info；`0x4df5b8` 叫 Tv16 | ✅ `0x4df5e8` 是 **UI Tv 设定值（id 0x0a，pref 0x10）**；`0x4df5b8` 是**相机上报的实际 Tv**（AE 回读），M 档稳态两者通常相等 |
| ISO 写路径 | 单写 prefman 0x64 或单写字段 0x4df648 | ❌ 都不生效；需 **字段 0x4df648+0x4df64c 成对写 + UI_Set_Attributes 下发相机 + prefman 0x64/0x6c 同步** |
| `UI_Set_Value` | “同时写 prefman DB” | ✅ 确认；但写 prefman 偏移依赖 `UI_Get_Value(0x3f0)`（M 档推断=5 → 0x10/0x12 → 0x64/0x6c），且**不调用相机 apply** |

---

## 6. 为什么 prefman 单写无效？成对写 + bounce 是否可行？

### 6.1 单写 `prefman set 1 0x64 l 5` 无效的原因（有证据）

1. `prefman` 工具通过 `libprefman.so` 用 `shmget/shmat` 写 **application 1 偏好共享内存**（`pref_set_long(1, off, v)`），不改 `di-camera-app` 私有 `.bss`，也没有给相机进程发信号/事件/ioctl 通知（旧 prefman 设计文档 + `prefman`/`libprefman` 字符串/导入表已确认）。
2. `di-camera-app` **没有轮询** prefman；它只在特定加载路径（§4.5 `UI_Load_Variable` 等）里调用 `UI_Get_DB_Value_Capture_Menu` 读回。
3. 即便读回字段，仍需 `UI_Set_All_Attributes(0)`/`UI_Set_Attributes` 才会调用 `mm_camera_set_usr_attributes` 让实际 ISO（`0x5c3890`）变化；**`prefman set` 本身完全不会触发这条链**。
4. 实测 Phase 2：写 `0x64=5` → bounce smart/m → `0x4df648` 仍 6、`0x4df64c` 仍 16、`params.iso` 仍 3200。`0x6c` 未随 0x64 变化是必然的（prefman 层没有任何“整档→1/3 档”联动逻辑；两者只在 UI 层 ISO 菜单里成对写入）。
5. 结论：**prefman 不是权威写入口，只是偏好持久化/恢复存储的副本之一。** 权威运行时状态在 `di-camera-app` 的字段（`0x4df648/0x4df64c` 等）+ 相机服务属性。

### 6.2 成对写 prefman `0x64`+`0x6c` + bounce 的可行性判断

- **静态支持的一面**：`UI_Load_Variable`（§4.5）确实按 DB id 读取 prefman 并 `UI_Set_Value` 回字段，再由 `UI_Set_All_Attributes` 下发；若某条模式切换路径调用 `UI_Load_Variable_Current_Mode/From_Rvf/Pre_Smart_Pro`，成对写 `0x64=5`+`0x6c=13` 理论上会被读成 `0x1a=5,0x1b=13` 并应用。
- **实测否证的一面**：本任务 Phase 2 的 `st key mode smart; sleep 1; st key mode m` 之后 `0x4df648` 仍为 6（若该 bounce 走了 `UI_Load_Variable` 且 `0x3f0` 为 5，应变成 5）。可能原因（未逐一证实）：
  1. `st key mode` 注入走的不是 `UI_Change_Liveview_Mode → UI_Load_Variable_Current_Mode` 这条链，而是另一套“按键改转盘”状态机（可能只做模式切换而不从 prefman 重载 ISO，或从内存里的每模式变量快照恢复）；
  2. 或 bounce 期间 `UI_Get_Value(0x3f0)` 不是 normal 值，导致 DB 读写落在 0x68/0x70 而非 0x64/0x6c；
  3. 或 `UI_Load_Variable` 的入口 flag/模式条件使部分项未加载。
- **判断**：**成对 prefman + bounce 不能视为可行方案**，只能作为待验证的备选；而且 `st key mode` bounce 历史上与相机卡死/失联时间线相关，风险高于收益。
- **若将来一定要验证**（仅在有断电恢复条件时）：
  1. 只读读 `0x4dfbac`（0x3f0）确认数值；同时读 `0x4df72c`、`0x4df648`、`0x4df64c`；
  2. 只读方式触发一次 `st key mode m`（不写任何值），观察 `0x4dfbac` 是否变化、是否进入 `UI_Load_Variable`（可通过是否发生 `prefman` 读回导致的字段回写判断：先临时把 prefman 0x64 设成与字段不同的值再 bounce 属于写实验，需要单独评审）；
  3. 只有证明 bounce 确实走加载器后，才考虑“成对写 pref 0x64=5、0x6c=13（并处理 0x68/0x70 是否被读）+ 一次 bounce + 立即回读 + 失败成对写回原值”。

---

## 7. 方案对比

| 方案 | 做法 | 生效链路 | 优点 | 风险 | 预计冻结 | 结论 |
|---|---|---|---|---|---|---|
| **A** | ptrace 调用 `UI_Change_Menu_Value(0x1a, whole, 1)` 和/或 `(0x1b, third, 1)`（最贴近真实 UI） | 完整：字段+prefman+Exceptional+Attributes(相机)+Calculate_Remain | 官方整链；代码最少 | `UI_Set_Value` 的 DB 偏移依赖 `0x3f0`（非 5 时可能写 0x68/0x70）；`UI_Calculate_Remain`/菜单副作用多；两次调用重复 apply | 约 30–300 ms（仅 UI 线程） | 可用；需先只读确认 `0x4dfbac=5` 并接受多余 UI 副作用 |
| **A′（推荐）** | ptrace 写字段 `0x4df648=whole`、`0x4df64c=third`；进程内调用 `UI_Set_DB_Value_Capture_Menu(0x10, whole)`、`(0x12, third)`、`UI_Set_Exceptional...(0x1a)`、`UI_Set_Attributes(0x1a, whole)`、`UI_Set_Attributes(0x1b, third)` | 完整且确定：字段成对 + prefman 固定 0x64/0x6c + 官方 apply（`mm_camera_set_usr_attributes`+`0x1b8bd0`） | 不依赖 `0x3f0` 分支；不写错 0x68/0x70；只调用与 ISO 直接相关的函数；仍走官方相机接口 | ptrace 线程上下文/重入；若主线程不在 UI 事件循环或正持锁调用 `mm_camera_*` 可能死锁；异常信号/超时处理需谨慎；`UI_Set_Attributes` 两次 apply（同值幂等但仍有两次相机调用） | 约 20–200 ms（仅 attach 的线程；最坏 3 s 超时） | **推荐**（先用 `--peek` 只读确认线程 PC/LR，再单次 3200→1600→回滚） |
| **B** | ptrace 直接写字段，再调 `set_iso/set_av/set_tv/set_ev` 或 `UpdateDiskIsoStep`；或只写字段 | ❌ 链路不完整：`set_*` 是 OSD 显示函数，不下发相机；`UpdateDiskIsoStep` 是菜单列表 | 简单 | **不会生效**；只改字段会让 UI 与相机状态不一致（OSD 重绘后可能被覆盖），且 prefman 不同步 | — | 不可行（除“写字段 + 调 `UI_Set_Attributes`”，那等价于 A′/B′） |
| **B′** | 直接写字段 + `UI_Set_Attributes`（不调 DB/Exceptional） | 相机生效，但 prefman 不变、UI 缓存不刷新 | 少调用 | 下次 UI 菜单/重启/模式切换可能回到旧值；UI 缓存（`0x4e0058/0xb8`）过期 | 约 10–100 ms | 不推荐（仅作失败后诊断对照） |
| **C** | 成对写 prefman `0x64=whole`、`0x6c=third` + `st key mode smart/m` bounce | 依赖尚未证实的加载路径；实测单写 bounce 未加载 | 不碰进程内存/ptrace | 无效概率高；`st key mode` bounce 与卡死/失联史相关；即便生效也只是整档重载，仍可能走 UI 全量刷新 | bounce 约 1.5–2 s（全 UI 重建） | 不推荐（仅列为待验证备选，见 §6.2） |
| **D** | 按键注入：现成 `st key click down/left/ok`，或直接写 `/dev/input/eventX`（EV_KEY/EV_SYN） | 真实 UI ISO 菜单路径 | 实测有效；无需逆向 | 依赖菜单状态/焦点/动画时序；`st key click` 曾触发相机卡死/失联两次；`/dev/input` 写事件本质仍是同一 UI 状态机，时序错误同样可能卡死；难以自动化确认 | 1–2 s（菜单交互） | 不推荐做自动化主路径；仅作人工兜底 |

**冻结时间说明**：A′ 只 `PTRACE_ATTACH` 一个线程（默认主线程 TID==PID），其余线程（相机管线、OSD 服务等）继续运行。attach 停顿 <5 ms；每次 `pref_set_long` 约 1–10 ms；`UI_Set_Attributes` 内 `mm_camera_set_usr_attributes` + `0x1b8bd0` 的若干次属性调用估计 5–50 ms；整个 5 调用序列预计 **20–200 ms**，最坏超时设为 3000 ms。真实 UI 改 ISO 后 OSD/取景刷新肉眼在 ~0.2–1 s 内稳定（现有日志等待用了 1.2–1.8 s 是保守观察窗，不是函数耗时）。

---

## 8. 推荐路线 A′ 的实施细节

### 8.1 线程与 ABI

- 目标：ARM EABI5（`ET_EXEC`，非 PIE，固定地址，代码 ARM 模式，无 Thumb 位）。
- 调用约定 AAPCS：参数 r0–r3，返回 r0，栈 8 字节对齐；被调函数自行分配栈帧（最深调用链 `UI_Set_Attributes → 0x1b43e8 → 0x1b60d0 → 0x1b934c → mm_camera_set_usr_attributes` 各帧约 0x10–0x130 B，加 libc 余量 < 0x2000 B）。
- 线程：优先主线程（TID==PID），它是 UI/ISAF 事件循环所在（`UI_Event_Key_Manager`、`UI_Manage_*` 等都在此上下文）；用 `--peek --confirm` 先只读看 PC/LR：PC 在 UI `.text`（约 0x8e000–0x1d0000）或阻塞在 libc/poll 时说明空闲；若 PC 落在 `mm_camera_*`/`pref_set_long` 等内部调用栈中间，应等待下一次机会，避免重入。
- 只 attach 一个线程；不要 `PTRACE_ATTACH` 整个线程组（会冻结整个相机管线，没有收益）。
- 注入调用：保存 18 个 ARM 寄存器（r0–r15、cpsr、orig_r0，用 `PTRACE_GETREGSET/NT_PRSTATUS`，回退 `PTRACE_GETREGS`）；把 SP 移到同一线程栈映射内、当前 SP 下方 0x6000 处（8 对齐，且高于 stack_start+0x2000），保存该区域 0x2000 B 内容；每次调用设 r0–r3、SP=scratch、LR=0（未映射哨兵）、PC=func、清 CPSR Thumb 位；`PTRACE_CONT` 后等待停在 `SIGSEGV 且 PC<0x1000` 即返回，读 r0；其他异步信号按原信号转发继续等（SIGSTOP 抑制），最多 8 次；结束恢复 scratch 栈内容 + 原寄存器 + `PTRACE_DETACH(0)`。
- 超时：单次调用 3000 ms 看门狗；超时后不再做任何 ptrace 操作，打印错误并退出（不要重复尝试；若相机失联由用户断电恢复）。
- 指纹校验：调用前读 `0x159584/0x1b3ff0/0x16dbd8` 首字，必须等于 `0xe92d4800`（`push {fp, lr}`），并确认函数地址在可执行映射；防固件不匹配。

### 8.2 推荐注入序列（ISO，单字段往返）

1. 写前只读快照 + 写 `/tmp/nx300_mmode_backup.txt`（pid/starttime/原 whole/third/pref64/pref6c）。
2. attach 主线程、检查栈映射、准备 scratch。
3. 直接写字段（`PTRACE_POKEDATA`/`process_vm_writev`，线程已停）：`0x4df648 = whole_idx`，`0x4df64c = third_idx`。
4. 调用 `UI_Set_DB_Value_Capture_Menu(0x10, whole_idx)`（→ `pref_set_long(1, 0x64, whole_idx)`）。
5. 调用 `UI_Set_DB_Value_Capture_Menu(0x12, third_idx)`（→ `pref_set_long(1, 0x6c, third_idx)`）。
6. 调用 `UI_Set_Exceptional_Value_And_Dim_On_Item_Change(0x1a)`（刷新 0x4e0058/0xb8/0x60 等缓存与内部 ISO 表）。
7. 调用 `UI_Set_Attributes(0x1a, whole_idx)`（→ `0x1b60d0` → ISO 数值 → `mm_camera_set_usr_attributes(handle,4,iso)` + `0x1b8bd0`）。
8. 调用 `UI_Set_Attributes(0x1b, third_idx)`（同一 ISO 数值，冗余确保 1/3 分支/缓存一致；幂等）。
9. 恢复 scratch/寄存器、detach；`usleep(400ms)`。
10. 只读回读：`0x4df648==whole`、`0x4df64c==third`、`prefman 0x64==whole`、`0x6c==third`、`0x5c3890==target_iso`、pid/starttime 未变、sysfs mode 仍 9。
11. 失败则用保存的原值执行同一序列一次作为回滚，再回读；仍不完整则报错要求人工检查/断电重启（不 `prefman save`）。

**注意**：`UI_Set_Attributes(0x1a)` 与 `(0x1b)` 中 `0x1b8bd0()` 会按 `iso_step/0x3f0` 下发额外 ISO 相关属性（`0x12e`、usr attr 0x44 等）。这是官方逻辑；若未来实测发现其中某次调用异常/耗时，可先只保留与 `iso_step` 对应的一项（整档模式用 0x1a；1/3 档用 0x1b），但首版按“全做”以贴近 UI。

### 8.3 之后扩展到 Av / Tv / EV（待 ISO 验证通过再做）

| 项 | id | 字段 | prefman DB/偏移 | apply 调用（`UI_Set_Attributes(id, val)` 内） | 写前/写后校验 |
|---|---|---|---|---|---|
| Av | `0x09` | `0x4df5e4` = av16（F2.4..F22 表） | DB 1 → `0x08`（M 档 0x3f0=5 时） | `mm_camera_set_var_attributes(handle, 0x100, av16, 4)` | 回读 `0x4df5e4`、`pref 0x08`、实际 `0x4df5b4`/`aperture10` |
| Tv | `0x0a` | `0x4df5e8` = tv16 用户值 | DB 3 → `0x10` | `mm_camera_set_var_attributes(handle, 0x101, tv16, 4)` | 回读 `0x4df5e8`、`pref 0x10`、**实际 `0x4df5b8`**/`0x4df5dc` |
| EV | `0x03` | `0x4df5c4` = EV 索引 0..18 | DB 5 → `0x18`（依赖 0x3f0，mode=5 成立；否则 helper 返回 db 6 no-op） | 索引→deci-EV → `mm_camera_set_var_attributes(handle, 0x103, (deciEV<<16)|0x0a, 4)` + 后续 | 回读 `0x4df5c4`、`pref 0x18`、OSD EV 指针（谨慎：实测 ISO 变化时 `0x18` 会联动，EV 语义/联动未完全解释，放最后单独实验） |

Av/Tv 与 ISO 类似：成对维护的只有 ISO；Av/Tv 单字段即可，但仍建议 `写字段 + UI_Set_DB_Value_Capture_Menu(正确 db) + UI_Set_Attributes` 三步。

### 8.4 风险与缓解清单

| 风险 | 触发条件 | 缓解 |
|---|---|---|
| 线程上下文不对/重入死锁 | 主线程正在 `mm_camera_*`/锁内；或 UI 实际不在主线程 | 先 `--peek` 看 PC/LR/SP；仅在 UI 空闲/事件循环时做；单线程 attach；超时退出 |
| 相机/媒体服务阻塞 | `mm_camera_set_usr_attributes` 同步等待服务响应，而服务等待 UI 线程回调 | 其他线程保持运行；若超时不做任何重试，报告用户断电恢复 |
| 异步信号干扰 | 计时器/系统信号打断注入函数 | 转发信号并继续等待；失败即恢复寄存器/栈 |
| 写错固件地址 | 非 1.45 | dynsym 不存在/指纹首字不等于 `0xe92d4800` → 拒绝 |
| 值不一致 | 基线 whole/third/actual 不自洽 | 强制校验 `ISO_WHOLE[whole]==ISO_THIRD[third]` 且 in range；否则拒绝 |
| 非 M 档/录制/菜单中 | 用户转动转盘或正在录像 | 写前/写中检查 sysfs mode==9；要求人工确认空闲预览、无菜单/录像；不可在 `st key` 菜单操作后立即跑 |
| prefman 不落盘/重启回退 | 未 `prefman save` | 任务约束：禁用 `prefman save`；重启后若回退，重新以受控方式写入或由用户手动确认；不要误以为故障 |
| 断电/卡死 | 最坏情况 | 单次操作、单字段、写前备份、失败自动回滚；不批量、不重试；要求用户可随时断电恢复 |

**禁止事项**：`prefman save/save_file/reset/load/deinit`、`prefman.sh --stop`、`st key click` 菜单导航、录像/拍照期间写入、一次写入多个参数、`/dev/mem` 大范围读。

---

## 9. 上机只读探测与分阶段验证计划（相机恢复可用后执行）

> 当前阶段（相机多次卡死后）禁止任何相机操作；以下仅为计划与脚本。

### Phase 0 — 只读基线（不 attach、不写）

1. 现有接口（只读）：`/api/v1/params`、`/api/v1/fields`、`/api/v1/camera/status`；telnet 只读：`cat /proc/uptime`、`/sys/devices/platform/d4keys-polled/mode`、`/usr/bin/prefman get 1 0x08/0x10/0x18/0x64/0x6c l`、`prefman info 1`。**不执行 `prefman set/save`**。
2. 将 `mmode_probe.arm` 以只读方式放到相机 `/tmp/mmode_probe`（tmpfs，不写 SD/系统分区），运行 `./mmode_probe`（只用 `process_vm_readv`，无 ptrace、无写）。确认：
   - `mode_3f0`（`0x4dfbac`）== 5（若不同记录实际值；推荐序列仍强制 DB 0x10/0x12，不依赖它）
   - `iso_whole_idx`/`iso_third_idx`/`iso_actual` 自洽（当前 3200 应为 6/16/3200；若已是 1600 则 5/13/1600）
   - `iso_step`（`0x4df72c`）值（0/1）
   - `av16`、`tv16_user`、`tv16_actual`、`ev_index` 与既有基线一致
   - 记录线程列表与 `[stack]` 映射范围，供注入器使用
3. 运行 `mmode_inject`（无 `--iso` 或加 `--iso 1600` 但不加 `--confirm`）：只读 dry-run，应只读 `/proc`+字段+`prefman get`，打印计划，**不 attach、不写**。
4. 可选 `mmode_inject --peek --confirm`：短暂 attach 主线程，`GETREGS` 后立即 detach（无写），记录 PC/LR/SP 是否在 UI 代码段/空闲状态；若 PC 可疑（如深在 `mm_camera_*`、`pref_set_long` 或非 UI 线程），等下一次再 peek 或改 `--tid` 到实际 UI 线程。

**通过标准**：所有只读值与上一轮基线一致；`0x4dfbac==5`；线程与栈信息记录完整；peek 的 PC/LR 不在相机调用内部。

### Phase 1 — 单字段 ISO 往返（`3200 → 1600 → 3200`）

1. 确认：M 档、空闲预览、无菜单/录像/拍照、无正在进行的参数操作；记录 uptime/pid/starttime。
2. 执行 `./mmode_inject --iso 1600 --confirm`（内部先写基线快照备份到 `/tmp/nx300_mmode_backup.txt`；写前再次核对 pid/starttime/mode；单次注入；400 ms 后回读；失败自动回滚一次）。
3. 读回判定（全部满足才算成功）：
   - `0x4df648==5`、`0x4df64c==13`
   - `prefman 0x64==5`、`0x6c==13`
   - `0x5c3890==1600`（`/api/v1/params.iso==1600`）
   - `0x4df5c4`/`0x4df5c8`/`0x4df5e4`/`0x4df5e8`/`0x4df5b8`/`0x4df5dc` 与写前一致（除 ISO 相关）
   - sysfs `mode=9`、pid/starttime 未变；OSD 只读单帧（如已有 `:8082/api/v1/liveview/ui_rgb`）显示 ISO 1600（只取一帧，不连续抓）。
4. 若失败但自动回滚完整：停止，不重试，保留日志与备份，回报失败现象。
5. 成功则执行 `./mmode_inject --rollback /tmp/nx300_mmode_backup.txt --confirm` 恢复 3200（6/16、pref 6/16），再用 Phase 0 探针确认全部回基线。
6. 稳定性（可选）：重复一次 `1600`→回滚，确认每次一致、无卡顿/OSD 异常；中途不碰任何按键/菜单。

### Phase 2 — 可选扩展（仅在 ISO 往返稳定后）

- 先只读观察自动生效时长（写入后 0、100、200、400、800 ms 的 `0x4df5b8/0x5c3890`；只读 `params`/探针，不要连续抓图），确定 400 ms 是否足够。
- 再分别给 `mmode_inject` 增加 `--av`/`--tv`/`--ev`（按 §8.3 表，一次只加一个、同样备份+回滚+只读确认）；EV 最后，且需先解释“ISO 改变时 prefman 0x18/0x4df5c4 联动（14→10）”的现象。

### 停止/回滚规则

- 单次操作超过 3 s 未返回、或任何只读请求 >10 s 超时、或相机失联：**立即停止，不重试、不发任何按键**，等待用户断电恢复；记录最后成功的只读状态。
- 每次写前必须保存原值（备份文件 + 日志）；每次写后必须回读；失败立即单次回滚并回读确认。
- 全程不调用 `prefman save`、不执行 `prefman.sh --stop`、不改 `/mnt/mmc/autoexec.sh`、不写 `/usr /etc /lib /bin`。
- 不用 `st key click` 做菜单导航。

---

## 10. 遗留不确定项

1. **`0x3f0` 运行时值**：推断 M 档为 5（由 prefman 偏移反推），需只读读 `0x4dfbac` 确认；未确认前推荐序列不依赖它。
2. **`UI_Set_Exceptional_Value_And_Dim_On_Item_Change` 是否必需**：它对 ISO 的 APEX 通知最终是空函数（`onISOChange` 空），主要作用在 UI 缓存（`0x4e0058/0xb8/0x60`、`0x16c4bc`）。不调用是否会立即影响相机生效未知；首版保留。
3. **`0x1b8bd0()` 在 M 档的完整副作用**：只分析了前半与尾部（会下发 `0x12e` var attr 与 usr attr 0x44 等 ISO 相关属性）；未逐分支验证 M 档下每次调用的参数值。它属于官方函数，预期安全。
4. **`UI_Set_Attributes(0x1a)` 与 `(0x1b)` 是否只调一次更稳**：两次 apply 同一 ISO 数值理论幂等；需上机确认没有额外 OSD/图标闪烁或重复请求副作用。
5. **EV 补偿 `0x4df5c8`（id 0x04）的真实含义**：只知 `set_ev` 把它钳到 0..2 用于选图标、无 DB/apply；待后续只读/反汇编确认（可能是 EV 步进/显示模式）。
6. **`0x18/0x4df5c4` 随 ISO 菜单变化（14→10）的原因**：按现在的 ID 映射，它应是 EV 补偿索引，但实测按键改 ISO 时它同步变化；可能是 M 档程序偏移（P-shift）或测试序列中的按键副作用，未完全解释。**在任何情况下不要盲目写 `0x18`/`0x4df5c4`，除非单独做 EV 专项验证。**
7. **`UI_Load_Variable` 的真实触发点**：`UI_Load_Variable_Current_Mode` 等的上层调用链未完全追完（事件状态机很大）；`st key mode` bounce 为什么没重载 prefman ISO 未最终定位。因此方案 C 仍为未证实。
8. **`UI_Set_Value(0x1a)` 隐式 DB 偏移**：如果未来用 `UI_Change_Menu_Value`（方案 A），必须先读 `0x4dfbac` 确认在 normal 集合，否则会写 prefman `0x68`/`0x70` 并可能污染其它偏好；方案 A′ 已规避。
9. **实际 ISO 结构 `0x5c3890` 的权威来源**：位于可执行文件 `.bss` 之外的映射（堆/库结构），代码通过指针更新；我们通过 `mm_camera_set_usr_attributes` 间接触发，未追到写 `0x5c3890` 的具体指令。
10. **多线程竞争**：仅 attach UI 主线程；其他线程（AE/回调）可能在注入期间读字段。官方 UI 改值也非原子，预期可接受；未实测。
11. **重启持久化**：不调用 `prefman save`，重启后设置可能回退；这是预期行为，不是写入失败。
12. **冻结时间**：20–200 ms 为静态/经验估计，未实机测量；最坏 3 s 超时保护。

---

## 11. 产物与复现命令

目录 `D:\nx300work\out\m-mode-write-draft\`：

| 文件 | 说明 |
|---|---|
| `disasm_re.py` | 离线反汇编/符号/PLT 解析器（读本地 stock binary） |
| `offline_verify.py` | **160 项静态断言**：函数地址、跳表映射、DB→prefman 偏移、apply 调用链、`0x3f0→0x4dfbac` 等（`python offline_verify.py` → ALL PASSED） |
| `mmode_logic.py` | ISO/EV 表、DB id 选择、写入计划；`python mmode_logic.py --selftest` → ALL PASSED；`--plan-iso 1600 5` 输出计划 JSON |
| `check_deliverables.py` | 校验 C 草稿中的硬编码地址/指纹字/禁止字符串/探针无 ptrace（`python check_deliverables.py` → ALL PASSED） |
| `mmode_probe.c` / `mmode_probe.arm` | **只读**探针（仅 `process_vm_readv`）；zig ARM 静态编译通过（未上机） |
| `mmode_inject.c` / `mmode_inject.arm` | **草稿** ptrace 注入器（默认 dry-run；`--confirm` 才 attach/写；含 `--peek`、`--rollback`、备份、守卫、单次回滚）；zig ARM 静态编译通过（未上机） |
| `value_item_map.txt` | eUI_VALUE_ITEM id → 字段地址全表（id 1..0xd8，含 NULL 项） |
| `db_id_map.txt` | id → DB id 映射（常量或 helper 地址） |
| `db_to_prefoff.txt` / `get_db_to_prefoff.txt` | DB id ↔ prefman 偏移（Set/Get 全表） |
| `control_id_map.txt` | Control id 0x3e9..0x42d → 字段地址（含 0x3f0→0x4dfbac） |
| `ptr_capture_menu.txt` / `set_db_capture.txt` / `set_attributes.txt` / `set_iso.txt` / `set_ev.txt` / `get_db_id.txt` / `exceptional_item_change.txt` | 关键函数完整反汇编存档 |

PC 复现：
```sh
cd D:\nx300work\out\m-mode-write-draft
python offline_verify.py
python mmode_logic.py --selftest
python check_deliverables.py
# 重新交叉编译（Zig 0.13；无需上机）：
"D:\AndroidSdk\zig\zig-windows-x86_64-0.13.0\zig.exe" cc -target arm-linux-musleabi -mcpu=cortex_a9 -O2 -static -o mmode_probe.arm mmode_probe.c
"D:\AndroidSdk\zig\zig-windows-x86_64-0.13.0\zig.exe" cc -target arm-linux-musleabi -mcpu=cortex_a9 -O2 -static -o mmode_inject.arm mmode_inject.c
```
（已在本机完成的验证：三个 Python 检查全部通过；两个 C 程序交叉编译通过、无警告；**未在相机上运行任何文件**。）

---

## 12. 关键反汇编摘录（证据）

`UI_Set_Value_Capture_Menu @ 0x154834`：
```
0x15484c bl UI_Get_Value_Pointer_Capture_Menu
0x15487c str r2, [r3]                         ; *field = v
0x154888 bl UI_Get_DB_ID_Capture_Menu(id, -1)
0x1548ac bl UI_Set_DB_Value_Capture_Menu(db, v)
0x1548b4 cmp id, #0x7d ; 0x1548d0 bl UI_Set_Attributes(0x7d, v)  ; 仅 id==0x7d 才 apply
```

`UI_Set_Attributes @ 0x1b43e8` 内层块（经 `offline_verify.py` 验证）：
```
id 0x03 -> blk 0x1b46d4 -> bl 0x1b6bb4 -> ... movw r0,#0x103 ; bl 0x1b99ac -> mm_camera_set_var_attributes
id 0x09 -> blk 0x1b46f0 -> bl 0x1b6b90 ->   mov  r0,#0x100 ; bl 0x1b99ac -> mm_camera_set_var_attributes
id 0x0a -> blk 0x1b46e4 -> bl 0x1b6b6c ->  movw r0,#0x101 ; bl 0x1b99ac -> mm_camera_set_var_attributes
id 0x1a -> blk 0x1b47ac -> bl 0x1b60d0 -> bl 0x1b934c(4, iso) -> mm_camera_set_usr_attributes ; bl 0x1b8bd0
id 0x1b -> blk 0x1b47c0 -> bl 0x1b61e0 -> bl 0x1b934c(4, iso) -> mm_camera_set_usr_attributes ; bl 0x1b8bd0
```

`UI_Set_DB_Value_Capture_Menu @ 0x159584`（示例 case）：
```
db 0x10 -> case 0x159aa8: mov r0,#1 ; movw r1,#0x64 ; ldr r2,[fp,#-0xc] ; bl pref_set_long
db 0x12 -> case 0x159ad0: mov r0,#1 ; mov r1,#0x6c   ; ldr r2,[fp,#-0xc] ; bl pref_set_long
db 0x13 -> case 0x15a85c: (epilogue, no-op)
```

`UI_Get_DB_ID_Capture_Menu @ 0x156f64`：
```
0x156f78 if (arg1 == -1) arg1 = UI_Get_Value(0x3f0)
id 0x1a -> 0x15c950(arg1): mode in {2,3,4,5,6,0x1c} ? 0x10 : 0x11
id 0x1b -> 0x15c9a4(arg1): mode in {2,3,4,5,6,0x1c} ? 0x12 : 0x13
id 0x09 -> 0x15d158(arg1): mode in {3,5,6} ? 1 : 2
id 0x0a -> 0x15d1a8(arg1): mode in {4,5,6} ? 3 : 4
id 0x03 -> 0x15d0c8(arg1): mode bits -> 5 或 6(no-op)
id 0x04 -> 0 (no DB)
```

`UI_Get_Value_Pointer_Capture_Menu @ 0x15623c`：
```
0x156250 r3 = id - 1 ; 0x156254 cmp r3,#0xd7 ; 0x156258 ldrls pc,[pc,r3,lsl #2]  ; table @0x156260
id 0x03 -> 0x4df5c4 ; 0x04 -> 0x4df5c8 ; 0x09 -> 0x4df5e4 ; 0x0a -> 0x4df5e8
0x1a -> 0x4df648 ; 0x1b -> 0x4df64c ; 0x57 -> 0x4df72c
```

`UI_Set_All_Attributes` ISO 选择（0x1b3c38）：
```
if (UI_Get_Value(0x57) == 0) 0x1b43e8(0x1b, UI_Get_Value(0x1b))
else                         0x1b43e8(0x1a, UI_Get_Value(0x1a))
```

`UI_Change_Liveview_Mode @ 0x1cb684`：
```
0x1cb6e8 mov r0,#0x3f0 ; mov r1, mode ; bl UI_Set_Value   ; 当前模式写入 0x4dfbac
0x1cb6fc bl UI_Load_Variable_Current_Mode(mode, 0)
```

---

*本文档所有地址/偏移/调用链均可用 `offline_verify.py` 对本地 stock 1.45 样本复现；未在相机上执行任何写操作。*
