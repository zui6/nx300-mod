# NX300（固件 1.45）M 档远程调参：prefman 主路线设计

- 日期：2026-12-19
- 范围：**离线设计 + 代码/脚本草稿**。本子任务未连接相机、未 telnet/wget/ftp 写相机、未在本地或远程编译；所有 C 代码/补丁/脚本均为草稿，需按 §10 上机清单分阶段验证。
- 依据材料：
  - `D:\nx300work\out\m-mode-remote-plan.md`（A 按键注入 / B `process_vm_writev` / C ptrace 路线评估）
  - `D:\nx300work\out\multi-nx-camera-control-analysis.md`（Multi-NX-Camera-Control 逆向、prefman 用法与 NX300 偏移校正证据）
  - `D:\nx300work\third_party\Multi-NX-Camera-Control\`（`NX300.pde`、`Camera.pde`、`notes/NX2000/PlatformDocs.txt`、`prefman_dump_1.txt`）
  - `D:\nx300work\nx300-mod\remote\daemon\`（`api_server.c`、`params.c/.h`、`fields.c`、`status.c`、`input.c`、`shutter.c`）与 `remote\docs\*`、`docs\osd-composite.md`、`docs\legacy\NX300_PORT_ANALYSIS.md`、`tools\README.md`
  - 本地只读 rootfs 副本 `D:\nx300work\camroot\usr\bin\prefman`、`usr\bin\prefman.sh`、`usr\lib\libprefman.so` 的离线字符串/布局分析
  - 2026-12-19 只读实机事实（**当前基线，强断电恢复后，M 档**）：`prefman get 1 0x08=58`、`0x10=96`、`0x18=17`、`0x64=6`、`0x6c=16`；`/api/v1/params`：`iso=3200, iso_max=3200, shutter_num=1, shutter_den=60, aperture10=35, tv16=96, av16=58`；`/api/v1/fields`：`ev=1@0x4df5c8`、`0x4df5c4=17`、`shutter_info=96@0x4df5e8`、`iso_idx=6@0x4df648`、`iso_idx_max=16@0x4df64c`；转盘 M 档（`d4keys-polled/mode=9`）。断电前历史数据（旧基线，仅存档）：`0x10=91`、`0x18=18`、`shutter_den=50/tv16=91`、`ev=18@0x4df5c8`。

---

## 0. 结论摘要（先看这里）

1. **首选路线改为“prefman（D）”：调用相机原厂 `/usr/bin/prefman` 写 application 偏好共享内存 + 必要时 `st key mode smart; sleep 1; st key mode m` 触发重载。**
   - 它写的是相机自己的偏好库（`libprefman.so`：`shmget/shmat` 共享内存 + `sem_open` 互斥锁），不是 `di-camera-app` 进程私有 `.bss`；绕开了旧路线 B“直接写字段、跳过 `UI_Set_DB_Value_Capture_Menu` 的 DB 同步”的硬伤。
   - 编码与内存字段实测吻合（当前基线快门 1/60）：`0x08(58)=av16(58)=F3.5`、`0x10(96)=tv16(96)=1/60`、`0x64(6)=iso_idx(6)=3200`、`0x6c(16)=1/3 ISO 索引(16)=3200`；EV `0x18(17)` 与 OSD `+2.7 EV` 吻合，但 `fields ev@0x4df5c8=1`、邻近 `0x4df5c4=17`，EV 语义待确认（旧 `0x10(91)=1/50`、`0x18(18)=0x4df5c8(18)` 仅为断电前历史数据）。
   - **只写 `prefman set`，绝不调用 `prefman save` / `prefman.sh --stop`**；同时保留“每轮实验结束前把原值写回并回读确认”的硬规则（见 §11 关于关机脚本可能 flush 的提醒）。
2. **旧路线 B（`process_vm_writev`，`params_write.c` + `api_server.c.patch`）降级为后备/诊断，不再默认集成**：
   - 保留 `params_write.c/.h` 仅用于 Phase 1 只读差分与万不得已的对照实验；默认所有字段锁定；与 prefman 的新 `/api/v1/params/set` 路由不共存（二选一编译）。
   - 旧 `api_server.c.patch` 已被新的 `api_server_prefman.c.patch` 取代（同路径 `/api/v1/params/set`，不要同时应用）。
3. **字段写入分批开放**：
   - 第一优先 **ISO 整档索引 `0x64`**（单字段、语义最确定），先做 `3200(6) → 1600(5) → 3200(6)` 回环；
   - 再 **Av `0x08`**（先当前镜头范围内小步，如 `58(F3.5) → 64(F4.0) → 58`）；
   - 再 **Tv `0x10`**（当前基线 `96(1/60)`；小步 `96(1/60) → 101(1/80) → 96` 或稳定后试 `112(1/125)`；旧 `91(1/50)` 仅为历史数据）；
   - **EV 暂不走 prefman 写**：`0x18` 只读，先用 `st key`/按键注入实验（`st key click ev` / `push ev`+`jog`+`release ev` / 现有 `XF86Reload` 注入），并先确认 `0x18=17` 与 OSD 显示（当前 +2.7 EV）的对应关系（另见 `fields 0x4df5c4=17`、`0x4df5c8=1`，EV 语义未定）。
4. **所有写操作都是内存级、单字段、可回滚**：
   - 写前读全量快照（prefman 5 字段 + `/api/v1/params` + `/api/v1/fields` + sysfs mode + 进程身份），校验 prefman 与生效值一致；
   - 单次 `prefman set` → 立即回读 prefman → 观察是否已被相机自动应用 → 必要时一次 mode bounce → 回读 prefman + `/api/v1/params`（+ `/api/v1/fields`）验证 → 失败单次写回原值（必要时再 bounce 一次）并回报 `rolled_back`；
   - 串行互斥（bounce 期间 `busy`，sysfs 仍显示 9，不能只靠 sysfs 判忙）、限速、快门/录像注入冷却。
5. **不碰系统分区的约束**：只使用相机已有 `/usr/bin/prefman`、`/usr/bin/st`；所有脚本/二进制只放 `/mnt/mmc` 或 `/tmp`；禁止 `/usr /etc /lib /bin` 写入、禁止改 `/mnt/mmc/autoexec.sh`、禁止 bootloader/NAND/MTD 写入（因此禁止 `prefman save`/`save_file`/`reset`/`load_file`、禁止 `prefman.sh --stop`）。

---

## 1. 目标、范围与安全不变量

### 1.1 目标

在 NX300 1.45、转盘 M 档、相机空闲时，提供远程设置 M 档曝光参数的能力：

| 参数 | 首选机制 | 说明 |
|---|---|---|
| ISO | `prefman set 1 0x64 l <整档索引>` + 重载 | 1/3 档 `0x6c` 留作后续实验 |
| 光圈 | `prefman set 1 0x08 l <Av×16>` + 重载 | 步进表 20 档（F2.4–F22） |
| 快门 | `prefman set 1 0x10 l <Tv×16>` + 重载 | 步进表 55 项（30"–1/6000，-80 暂禁） |
| EV | **先按键注入**（`st key`/XTest） | `prefman 0x18` 只读诊断；确认编码后再评估写入 |

### 1.2 硬安全不变量（设计、代码、脚本都必须满足）

1. **零系统分区写入**：不改 `/usr`、`/etc`、`/lib`、`/bin`、`/boot`；不改 `/mnt/mmc/autoexec.sh`；不碰 bootloader/NAND/MTD。
2. **不落盘偏好**：禁止 `prefman save`、`prefman save_file`、`prefman reset`、`prefman load_file`、`prefman load`（避免用 flash 覆盖当前内存状态）、`prefman deinit`、`prefman.sh --stop`；只允许 `prefman get`、`prefman info`、`prefman dump`（只读）和实验阶段的单字段 `prefman set`。
3. **仅 M 档、仅空闲**：写前直接读 `/sys/devices/platform/d4keys-polled/mode == 9`（不用 `status.c` 的 `s_mode` 缓存）；写前/写后复查；最近 5 秒内无快门/录像输入；`bounce` 期间串行互斥。
4. **单字段 + 限速 + 不重试**：一次请求只写一个偏好字段；两次操作至少间隔 2.5 秒；失败只回滚一次。
5. **可回滚**：任何一步验证失败都尝试把目标字段恢复为写前原值并回读确认；把 `rolled_back:false` 作为严重告警返回。
6. **低资源占用**：不新增长驻进程；只在请求时 `popen` 短命的 `prefman`/`st`；daemon 新增静态缓冲控制在 ~2–4 KB；单次请求阻塞约 0.4–3.5 秒（含 bounce），实验实例独立端口/新文件名，不碰 `:80` 生产 daemon 与 `:8081/:8082`。
7. **失败即停**：相机无响应、返回 502、回读不一致、相机重启、OSD/EXIF 不一致 → 停止后续所有写入，先恢复原值/排查。

---

## 2. prefman 协议、命令格式与本地实现事实

### 2.1 本地 rootfs 证据（只读字符串/布局）

对 `D:\nx300work\camroot\usr\bin\prefman`（16,480 B，ELF32 ARM）与 `usr\lib\libprefman.so`（5.38 MB）离线提取字符串，确认：

- `prefman` 链接 `libprefman.so`，调用 `pref_init / pref_deinit / pref_load / pref_save / pref_reset / pref_get_* / pref_set_* / pref_get_addr / pref_dump / pref_show_info / pref_get_name / pref_load_from_file / pref_save_to_file`。
- `libprefman.so` 用 **SysV 共享内存 + POSIX 信号量**：`shmget/shmctl/shmat`、`sem_open/sem_timedwait/sem_post/sem_close/sem_unlink`，函数 `pref_create_shm / pref_create_sync / pref_lock_sync / pref_unlock_sync`；数据文件 `/pref/app_pref.bin` 等位于 NVD/MTD 层（`nvd_load/nvd_save`、`nvd_load_from_file/nvd_save_to_file`）。
- CLI 支持命令（来自二进制字符串）：
  - `load {ID...}` / `save {ID...}` / `reset {ID...}` / `dump [ID]` / `info [ID]`
  - `get [ID] [offset] [type]`
  - `set [ID] [offset] [type] [value]`
  - `set_string` / `get_string` / `addr` / `load_file` / `save_file`
  - 隐藏命令 `init` / `deinit`（`prefman.sh --start/--stop` 使用；**禁止**）
- 类型：`b`=byte、`s`=short、`l`=long、`v=len`=变长；本设计只使用 `l`（小端 32 位有符号/无符号长，值均落在 0..202 或 -80..202）。
- 输出格式（字符串常量）：
  - `get`：`[%s] in memory:` 后跟 ` value = %d (0x%02x)` / `(0x%04x)` / `(0x%08x)`；
  - `set`：成功打印 `%s %s done!`，失败打印 `setting failed`；但 **`pclose()` 退出码在 daemon 里不可靠**（见 §2.4），不能作为唯一判据。
- `prefman.sh --stop` 内容为 `/usr/bin/prefman save; sync; /usr/bin/prefman deinit`（`prefman.sh:41-45`）。
- 进程环境：`main.c:17` 设置 `signal(SIGCHLD, SIG_IGN)`；现有 `status.c` 用 `popen("prefman get ...")`、`shutter.c` 用 `system("/usr/bin/st ...")` 均可工作。因此封装里**不依赖 `pclose`/`system` 退出码**，一律以回读值判定成功。

### 2.2 命令格式

```sh
# 只读
/usr/bin/prefman get 1 0x08 l        # 光圈 Av×16 (APPPREF_FNO_INDEX)
/usr/bin/prefman get 1 0x10 l        # 快门 Tv×16 (APPPREF_SHUTTER_SPEED_INDEX)
/usr/bin/prefman get 1 0x18 l        # EV 档位索引 (APPPREF_EVC，只读)
/usr/bin/prefman get 1 0x64 l        # ISO 整档索引 (APPPREF_ISO_PAS)
/usr/bin/prefman get 1 0x6c l        # ISO 1/3 档索引 (APPPREF_ISO_PAS_1_3)
/usr/bin/prefman get 1 0x448 l       # APPPREF_VAR_EVC（EV 诊断，只读）
/usr/bin/prefman get 1 0x248 l       # APPPREF_IFN_EV（EV 诊断，只读）
/usr/bin/prefman info 1              # 只读列出 offset/size/name（核实表偏移）
/usr/bin/prefman dump 1              # 只读十六进制 dump（留存基线/排查）

# 写入（实验阶段，单字段）
/usr/bin/prefman set 1 0x64 l 5      # ISO 3200(6) → 1600(5)
/usr/bin/prefman set 1 0x08 l 64     # F3.5(58) → F4.0(64)
/usr/bin/prefman set 1 0x10 l 112    # 1/60(96) → 1/125(112)（当前基线 1/60；旧 1/50 为历史数据）

# 触发重新加载（MultiNX 的做法；仅在需要时）
/usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m
```

- ID：`0=system`、`1=application`、`2=line`、`3=system_rw`；本设计只用 `1`。
- 输出解析：读取命令 stdout，查找 `value =`，按 `strtol(..., 10)` 解析；若失败再查找 `(0x` 按 16 进制解析；解析不到即视为读取失败（不写）。
- 参数全部由白名单表/整数格式化进固定字符串，不接受外部拼接的 shell 片段。

### 2.3 写入模型

```
PC/daemon ──(prefman set 1 0x64 l 5)──> /usr/bin/prefman
   └─ libprefman.so: shmat(共享内存段) + sem_open 锁 ──> app_pref 共享内存（内存态）
di-camera-app ──(读偏好/UI_Set_DB_Value_Capture_Menu 等)──> 同一共享内存段
```

- `prefman set` 只改**共享内存**，不写 `/pref/data/*.bin`；相机 `di-camera-app` 何时重新读取该共享内存取决于它自己的逻辑（可能只在模式切换/菜单刷新时）。
- `prefman get` 读的也是共享内存，因此写入后立刻 `get` 能看到新值，**但这只证明共享内存已改，不证明实际曝光已生效**。
- 实际生效以 `/api/v1/params`（`process_vm_readv` 读 `di-camera-app` 内存）为准，交叉参考 OSD 与照片 EXIF。

### 2.4 封装/环境注意点

| 事项 | 结论 |
|---|---|
| 子进程退出码 | `main.c` 忽略 `SIGCHLD`，`pclose/system` 状态不可靠；**以 `prefman get` 与 `params_read` 回读为准** |
| 进程开销 | 每次 `prefman` 是短命进程（约几十 KB 内存、几十 ms），用完即退；不做常驻 |
| 锁/并发 | `libprefman` 自带信号量；daemon 侧再加串行 `busy`，避免与相机自身/多次请求撞车 |
| `prefman` 输出可能带提示 | 解析要同时兼容 `value = 58 (0x0000003a)` 与带前缀 `[application] in memory:`；空输出/`setting failed` 视为失败 |
| 禁止误用 | 不调用 `save`/`save_file`/`reset`/`load*`/`addr`/`set_string`/`deinit`；不执行 `prefman.sh --stop` |

---

## 3. 字段映射表与编码推导

### 3.1 映射总表（NX300 1.45，ID=1）

| prefman 偏移 | 名称（`prefman info 1`） | 类型 | 内存字段（`di-camera-app`） | `/api/v1/params` / `/api/v1/fields` | 编码 | 2026-12-19 实测 |
|---|---|---|---|---|---|---|
| `0x08` | `APPPREF_FNO_INDEX` | l | `0x4df5e4` `av16`（u32） | `params.av16` | **Av×16 = 32·log2(N)** | `58` ↔ `av16=58`、`aperture10=35`（F3.5） |
| `0x0c` | `APPPREF_FNO_INDEX_OTHER_MODE` | l | 未确认 | — | 其他模式用，不写 | — |
| `0x10` | `APPPREF_SHUTTER_SPEED_INDEX` | l | `0x4df5b8` `tv16`（u32，**仅 `params.c` 内部读取，不在 `/api/v1/fields` 输出**）；派生 `0x4df5dc/5de`（den/num）；`fields 0x4df5e8` 名为 `shutter_info`，实测值同 `tv16` | `params.tv16`、`shutter_num/den`；`fields 0x4df5e8(shutter_info)` | **Tv×16 = 16·log2(1/t) = -16·log2(t秒)** | 当前基线 `96` ↔ `tv16=96`、`1/60`、`shutter_info@0x4df5e8=96`、`0x4df5dc=65596(den=60,num=1)`；旧 `91/1/50` 仅为断电前历史数据 |
| `0x14` | `APPPREF_SHUTTER_SPEED_INDEX_OTHER_MODE` | l | 未确认 | — | 其他模式用，不写 | 实测 `82`（≠ `0x10`，不写） |
| `0x18` | `APPPREF_EVC` | l | `0x4df5c4`（未命名邻近字段，当前=17）与 `0x4df5c8`（`fields ev`，当前=1）；另 `0x4df8cc`（b3，当前=1）、全局 `0x338654` | `fields` 中 `ev@0x4df5c8`（与 0x18 不一致）；`params` 无 EV 字段 | **待验证**（MultiNX 表 0..18，9=0.0；17≈+2.67 EV / 18=+3.0 EV） | 当前 `17` ↔ OSD `+2.7 EV`（+3 左一格）、`0x4df5c4=17`；与 `0x4df5c8=1` **不一致**（见 §9/§15） |
| `0x64` | `APPPREF_ISO_PAS` | l | `0x4df648` `iso_idx`（u32） | `fields` 中 `iso_idx` | 整档索引 0..9 | `6` ↔ `0x4df648=6` ↔ `iso=3200` |
| `0x6c` | `APPPREF_ISO_PAS_1_3` | l | `0x4df64c`（u32；`fields.c` 误命名为 `iso_idx_max`） | `fields` 中 `iso_idx_max` | 1/3 档索引 0..25 | `16` ↔ `0x4df64c=16` ↔ `iso=3200`（第 16 档） |
| `0x448` | `APPPREF_VAR_EVC` | l | 未知 | — | 只读诊断 | 实测 `0` |
| `0x248` | `APPPREF_IFN_EV` | l | 未知 | — | 只读诊断 | 实测 `1` |
| `0x74/0x78` | `APPPREF_WB_TYPE` / `WB_K_VALUE` | l | `0x4df650/654` 等 | `params.wb` | 本设计不写 | — |
| `0x220` 附近 | `APPPREF_ISO_STEP` / `ISO_EXPANSION` 等 | l | `0x4df72c` 等 | `fields` | 本设计不写（偏移以 `prefman info 1` 为准） | — |

> 说明：`fields.c` 把 `0x4df64c` 命名为 `iso_idx_max` 是历史遗留；实测 `16` 正好等于 ISO 3200 的 1/3 档索引，且与 `prefman 0x6c=16` 一致；真正的 `iso_max` 在 `0x5c3894`（`params.c` 读取）。本设计与草稿按“`0x4df64c` = 1/3 档 ISO 索引”处理，不再把它当上限。

### 3.2 编码推导（与实测一致）

- **Av**：APEX `Av = 2·log2(N)`；`av16 = 16·Av = 32·log2(N)`。
  - F3.5：`32·log2(3.5)=58.1 → 58` ✓；F5.6：`80.2 → 80`（文档实测 F8→F5.6 时 `av16 96→80`）；F8.0：`96` ✓。
  - `aperture10 = round(N×10)`：F3.5→35、F5.6→56、F8.0→80（`params.c` 读 `0x4df5e2` u16，实测吻合）。
- **Tv**：APEX `Tv = -log2(t秒)`；`tv16 = 16·Tv = -16·log2(t秒)`。
  - 1/50：`16·log2(50)=90.3 → 91` ✓；1/8：`48` ✓；1/500：`144` ✓；1 秒：`0`。
  - 派生：`shutter_den/num` 由 `0x4df5dc/5de` 给出，`params.c` 还会做自洽检查（`tv16/16 ≈ log2(den)`）。
- **ISO 整档**：`idx 1..9` 对应 `100·2^(idx-1)`；`0=AUTO`。
- **ISO 1/3 档**：`idx 1..25` 对应固定表；与整档满足 `third_idx = 3·whole_idx - 2`（如 3200：whole 6 → third 16 ✓；100：1→1；25600：9→25）。

---

## 4. ISO 索引与实际 ISO 映射

### 4.1 整档索引（`0x64`，本设计第一阶段只写这个）

| 索引 | 实际 ISO | 名称 |
|---:|---:|---|
| 0 | — | AUTO（**初版禁止写入**） |
| 1 | 100 | 100 |
| 2 | 200 | 200 |
| 3 | 400 | 400 |
| 4 | 800 | 800 |
| 5 | 1600 | 1600 |
| 6 | 3200 | 3200 |
| 7 | 6400 | 6400 |
| 8 | 12800 | 12800 |
| 9 | 25600 | 25600 |

- 写入白名单：索引 `1..9`（实际 ISO ∈ {100,200,400,800,1600,3200,6400,12800,25600}）。
- **上限护栏**：写前读取 `/api/v1/params` 的 `iso_max`（`0x5c3894`）；若 `iso_max` 在合理范围（50..51200）且目标 ISO > `iso_max`，返回 409 拒绝。第一轮实测 `iso_max=3200`，因此首轮只做 3200→1600→3200（索引 6→5→6），与“只降不升”一致。
- `0=AUTO` 暂不允许：M 档 AUTO 时 `0x5c3890` 可能是自动计算值，回读校验语义不同；待固定档稳定后再评估。

### 4.2 1/3 档索引（`0x6c`，第二阶段评估）

| idx | ISO | idx | ISO | idx | ISO |
|---:|---:|---:|---:|---:|---:|
| 0 | AUTO | 9 | 640 | 18 | 5000 |
| 1 | 100 | 10 | 800 | 19 | 6400 |
| 2 | 125 | 11 | 1000 | 20 | 8000 |
| 3 | 160 | 12 | 1250 | 21 | 10000 |
| 4 | 200 | 13 | 1600 | 22 | 12800 |
| 5 | 250 | 14 | 2000 | 23 | 16000 |
| 6 | 320 | 15 | 2500 | 24 | 20000 |
| 7 | 400 | 16 | 3200 | 25 | 25600 |
| 8 | 500 | 17 | 4000 | | |

- 写前一致性校验同时比对 `0x64` 与 `0x6c`：整档 ISO（如 3200）期望 `0x64=6` 且 `0x6c=16`；若当前是 1/3 档（如 125 → 只有 `0x6c=2`），`0x64` 的语义（是否取整档/上一个整档）未知，此时拒绝写入或只做只读观察。
- 若整档 ISO 写入后 `0x6c` 没跟着变（需要在 Phase 2 读回确认）：说明只写 `0x64` 可能导致两个副本不一致；处理顺序是先把 `0x64` 写回原值恢复，再评审“`0x64`+`0x6c` 同一请求成对写”的方案（属于两字段原子性问题，不在首版开放）。MultiNX 只写 `0x64`，暗示 `0x64` 可能权威；以实测为准。
- 1/3 档写入需要 `0x6c` 单独/成对写，属于后续实验，不进首版白名单。

---

## 5. Av / Tv 档位步进与边界

### 5.1 光圈 Av（`0x08`，来自 `NX300.pde:39-47`）

| idx | 名称 | av16 | 备注 |
|---:|---|---:|---|
| 0 | F2.4 | 41 | 部分镜头不可用 |
| 1 | F2.8 | 48 | 部分镜头不可用 |
| 2 | F3.2 | 53 | 部分镜头不可用 |
| 3 | **F3.5** | **58** | **当前值**（套头最小光圈） |
| 4 | F4.0 | 64 | 首轮小步目标候选 |
| 5 | F4.5 | 69 | |
| 6 | F5.0 | 75 | |
| 7 | F5.6 | 80 | |
| 8 | F6.3 | 85 | |
| 9 | F7.1 | 91 | |
| 10 | F8.0 | 96 | |
| 11 | F9.0 | 101 | |
| 12 | F10 | 107 | |
| 13 | F11 | 112 | |
| 14 | F13 | 117 | |
| 15 | F14 | 123 | |
| 16 | F16 | 128 | |
| 17 | F18 | 133 | |
| 18 | F20 | 139 | |
| 19 | F22 | 144 | 常见最大边界 |

- 步进：相邻项 Δ≈5/6（1/3 EV/1/3 档 APEX×16，舍入取整）；最后 F20→F22 为 5。
- 边界/约束：
  - 只接受表中 20 个离散值；非表值 400 拒绝。
  - **镜头限制**：当前 `av16=58` 说明镜头最小 F3.5；F2.4–F3.2 可能在当前镜头上被相机钳制/拒绝。设计允许整表，但以“写后回读必须等于目标”为闸门：若相机钳制/不变，验证失败 → 自动回滚原值。首轮只选 `[58,144]` 内且 `F4.0(64)` 这样的小步目标。
  - 跨镜头/换镜头后当前值可能不同；写前从 `params_read` 对比，若 prefman 与生效值不一致直接拒绝。

### 5.2 快门 Tv（`0x10`，来自 `NX300.pde:24-37`）

| idx | 名称 | tv16 | idx | 名称 | tv16 | idx | 名称 | tv16 |
|---:|---|---:|---:|---|---:|---:|---|---:|
| 0 | Bulb? | -80 | 19 | 0.5" | 16 | 38 | 1/200 | 123 |
| 1 | 30" | -80 | 20 | 0.4" | 21 | 39 | 1/250 | 128 |
| 2 | 25" | -75 | 21 | 0.3" | 27 | 40 | 1/320 | 133 |
| 3 | 20" | -69 | 22 | 1/4 | 32 | 41 | 1/400 | 139 |
| 4 | 15" | -64 | 23 | 1/5 | 37 | 42 | 1/500 | 144 |
| 5 | 13" | -59 | 24 | 1/6 | 43 | 43 | 1/640 | 149 |
| 6 | 10" | -53 | 25 | 1/8 | 48 | 44 | 1/800 | 155 |
| 7 | 8" | -48 | 26 | 1/10 | 53 | 45 | 1/1000 | 160 |
| 8 | 6" | -43 | 27 | 1/13 | 59 | 46 | 1/1250 | 165 |
| 9 | 5" | -37 | 28 | 1/15 | 64 | 47 | 1/1600 | 171 |
| 10 | 4" | -32 | 29 | 1/20 | 69 | 48 | 1/2000 | 176 |
| 11 | 3" | -27 | 30 | 1/25 | 75 | 49 | 1/2500 | 181 |
| 12 | 2.5" | -21 | 31 | **1/30** | 80 | 50 | 1/3200 | 187 |
| 13 | 2" | -16 | 32 | 1/40 | 85 | 51 | 1/4000 | 192 |
| 14 | 1.6" | -11 | 33 | 1/50 | **91** | 52 | 1/5000 | 197 |
| 15 | 1.3" | -5 | 34 | 1/60 | 96 | 53 | 1/6000 | 202 |
| 16 | 1" | 0 | 35 | 1/80 | 101 | | | |
| 17 | 0.8" | 5 | 36 | 1/100 | 107 | | | |
| 18 | 0.6" | 11 | 37 | 1/125 | 112 | | | |

- 步进：相邻有效档 Δ=5/6（1/3 档 APEX×16，舍入）。
- 边界/约束：
  - **`-80` 暂禁**：表里 Bulb 与 30" 共用 -80，语义不明确；首版拒绝 -80，避免误触 Bulb（快门常开风险）。
  - 有效白名单为 `-75..202` 表值（25" 到 1/6000）。
  - NX300 规格最高 1/4000（MultiNX 表列出 1/6000，可能为通用表）；1/5000(197)、1/6000(202) 是否被 NX300 接受未实测；若相机钳制/拒绝，回读不一致会自动回滚。当前基线为 1/60(96)，首轮优先 1/60(96) ↔ 1/80(101) 或 1/125(112)（旧 1/50(91) 仅为历史数据）。
  - 长曝光（≥1"、尤其 30"）会带来明显曝光/耗时与闪光同步限制；首轮避开。
  - 与 `shutter_den/num` 的关系：`params.c` 有自洽检查；回读时以 `cp.tv16 == target` 为主判据（若 `params.c` 因自洽检查把 `tv16` 清 0，则视为验证失败并回滚）。

### 5.3 验证用解码函数

- `tv16 -> 秒`：`t = 2^(-tv16/16)`；显示优先用上表名称（避免浮点误差）。
- `av16 -> F`：`N = 2^(av16/32)`；显示优先用上表名称。
- `iso_idx -> ISO`：`100·2^(idx-1)`（1..9）；`iso_third_idx` 用 §4.2 表。

---

## 6. 重载时序与竞态

### 6.1 写入后相机是否自动应用？（未知，分两段处理）

`prefman set` 只改共享内存；相机可能：
- (a) 自己在下次轮询/UI 刷新时从偏好库读取 → **无需 bounce**；
- (b) 只有在模式切换/菜单刷新时才重新加载 → 需要 MultiNX 的 `st key mode smart; sleep 1; st key mode m`；
- (c) 根本不从该字段读取当前模式参数 → 回读失败，回滚并停止该字段。

因此设计采用 `reload=auto`：

1. `prefman set`；
2. 等 400 ms 读 `/api/v1/params` 一次；若已是目标值 → 完成（`reloaded:false`）；
3. 否则等 400 ms 再读一次；仍不是 → 执行一次 mode bounce；
4. bounce 后等 1800 ms（保守，含相机模式切换/预览重建/UI 刷新）再读 prefman + params + fields + sysfs + 进程身份；
5. 仍不匹配 → 回滚。

可选 `reload` 参数（供受控实验）：
- `auto`（默认）：上述逻辑；
- `bounce`：不做两次预读，直接写后 bounce；
- `none`：只写+短等+读回，不 bounce；用于 Phase 2 判断“是否自动应用”。若未应用，脚本/模块仍会回滚 prefman 原值并返回失败（保留实验结论）。

### 6.2 mode bounce 的细节与竞态

```
[写 prefman 0x64=5] → (400ms 检查未生效) → [st key mode smart] → sleep 1000ms → [st key mode m] → sleep 1800ms → [回读]
```

- `st key mode smart/m` 是 XTest 注入的“模式键”事件（与物理转盘无关）；**sysfs `/sys/devices/platform/d4keys-polled/mode` 在整个 bounce 期间仍为 9**（物理转盘没动）。因此：
  - 写前检查 sysfs=9 只能防“用户物理转盘离开 M”；
  - **bounce 期间必须靠模块内 `busy` 标志串行化**，禁止并发请求（mongoose 单线程 + 显式 `s_busy` 双保险）；
  - bounce 前再次确认 sysfs=9；bounce 后再次确认 sysfs=9；若用户中途转动转盘导致 sysfs != 9，立即停止并（若可能）回滚，不强行再发 `st key mode m`。
- `status.c` 的 `s_mode` 缓存会因注入按键的 `xev` 事件变化（`input.c` 监听到 keyup 改缓存），但本设计不依赖它；以 sysfs 为准。
- **bounce 副作用未知**：可能造成画面/OSD 闪烁、镜头重初始化、短暂 CPU 升高、其他偏好被重算。Phase 1 必须先做“只 bounce 不写”验证；若 bounce 本身有不可接受副作用或不回 M，应改用 `reload=none` 验证是否自动生效，或考虑更轻的触发（见 §10.1 的备选：只发 `st key mode m`、打开/关闭 Fn/MENU、按键刷新等），不可直接上量。
- **CAPTURE 避让**：复用旧草稿思路，在 `/api/v1/input/inject` 注入路径调用 `prefman_ctl_note_input(command)`，记录 `S1/S2/Super_L/Super_R/XF86WebCam/rec` 注入时间；5 秒内拒绝写入/回滚操作。物理快门/机内录像无法在 daemon 内感知，仍要求操作者确认相机空闲。
- **单次请求耗时**：`auto` 未触发 bounce 约 0.5–0.8 s；触发 bounce 约 3.2–3.8 s；期间 mongoose 事件循环阻塞，liveview/UI 请求会暂时排队。实验实例独立端口，可接受；控制页需给出“处理中”状态并延后轮询。
- **失败分支时序**：
  1. `prefman set` 后 `prefman get` 不等于目标 → 立即把原值 `set` 回去并回读；返回 502。
  2. 生效值不等于目标 → 先 `prefman set` 回原值，再按需 bounce 一次恢复生效值，回读两者；返回 502 + `rolled_back` 状态。
  3. 中途相机进程 pid/starttime 变化或重启 → 不再写入；若 pid 仍可用则尝试回滚 prefman 原值，否则报错要求人工检查/重启（注意 §11 关机 flush 风险）。

---

## 7. 与现有 `/api/v1/params` 及控制页的整合

### 7.1 后端接口设计（新实验实例；不改生产 `:80`）

保留现有只读接口不变：

- `GET /api/v1/params`：仍是 `process_vm_readv` 实时值，作为“实际生效”权威读数（延迟 ~34 ms）。
- `GET /api/v1/fields`：203 项字段表（可用于交叉验证 `0x4df648/64c/5e4/5b8/5c8`）。
- `GET /api/v1/camera/status`：模式/电量等（模式缓存不作为写护栏）。

新增（在实验 daemon 中，由 `prefman_ctl.c` + 新 patch 提供）：

#### (1) `GET /api/v1/params/pref`（只读，无副作用）

读取 `prefman get` 5 个字段 + `params_read` + sysfs mode，返回：

```json
{
  "mode": 9,
  "pref": {
    "fno": 58, "shutter": 96, "evc": 17,
    "iso": 6, "iso_third": 16,
    "av_name": "F3.5", "tv_name": "1/60",
    "iso_name": "3200", "iso_third_name": "3200"
  },
  "active": {
    "iso": 3200, "iso_max": 3200,
    "shutter_num": 1, "shutter_den": 60,
    "aperture10": 35, "tv16": 96, "av16": 58
  },
  "consistent": true
}
```

> 上例为当前 1/60 基线（旧 1/50 为断电前历史数据）。`consistent` 只覆盖 ISO/Av/Tv；EV 语义待确认（`0x18=17`、`0x4df5c4=17`、`0x4df5c8=1`），不计入该字段。

- `consistent` 判定：`pref.fno == active.av16`、`pref.shutter == active.tv16`、`pref.iso == whole_idx(active.iso)`（1..9）；若 `active.iso` 是 1/3 档则只校验 `pref.iso_third == third_idx(active.iso)`。
- 任何 `prefman get` 失败：`pref` 对应值为 `null`、`consistent:false`，HTTP 仍 200 便于排查（草稿 `prefman_ctl_status_json()` 把 JSON 构造失败/缓冲不足返回 503）。

#### (2) `POST /api/v1/params/set`（唯一写入口；兼容旧草稿路径但实现替换为 prefman）

- 方法：仅 `POST`（`GET` 返回 405）。
- 查询参数：
  - `field`：`iso` | `av16` | `tv16`（首版白名单；`ev`/`evc`/`iso_idx_third`/`aperture10` 不在可写列表，返回 400/403）。
  - `value`：十进制整数，语义与 `/api/v1/params` 对齐：
    - `iso`：实际 ISO 数值（100..25600 的整档值）；
    - `av16`：Av×16（如 64）；
    - `tv16`：Tv×16（如 96）。
  - `confirm=1`：必需；缺失/非 1 → 403。
  - `reload`：`auto`（默认）| `bounce` | `none`。
- 响应（成功 200）：

```json
{
  "ok": true, "route": "prefman",
  "field": "iso", "requested": 1600, "raw_requested": 5,
  "before": 3200, "raw_before": 6,
  "after": 1600, "pref_after": 5,
  "verified": true, "reloaded": true,
  "rollback_needed": false, "rolled_back": false,
  "mode": 9, "error": ""
}
```

- 错误码：
  - `400`：参数格式/非表值/字段不支持；
  - `403`：缺 `confirm=1`、非 NX300 1.45、非 M 档；
  - `405`：非 POST；
  - `409`：限速/`busy`/最近快门录像冷却/prefman 与生效值不一致/ISO 超过 `iso_max`/pid 身份变化；
  - `502`：写入回读失败或验证失败（附 `rolled_back`）；
  - `503`：进程/映射/prefman 不可用。

### 7.2 与现有 `/api/v1/params` 字段的对应（前端展示）

| 前端概念 | 当前只读字段 | 写入字段 API |
|---|---|---|
| ISO | `params.iso`（实际值） | `field=iso&value=<实际ISO>` |
| 光圈 | `params.aperture10` / `av16` | `field=av16&value=<av16>` |
| 快门 | `params.shutter_num/den` / `tv16` | `field=tv16&value=<tv16>` |
| EV | `fields` 中 `ev` / `params/pref.evc` | 暂只读；按键注入 |

前端可用 `av16`/`tv16` 查表显示 `F3.5`/`1/60`（当前基线；旧 1/50 为历史数据），写时反查表。

### 7.3 控制页整合建议（`webroot/js/*`、`remote/viewer/mjpeg_view.html`）

当前 `webroot/js/viewfinder.js:493-509` 只轮询 `/api/v1/params` 画 AF 框；`controller.js` 提供模式/按键/快门等控制。建议分三步、尽量少改：

1. **参数面板（可选新增，不改现有取景路径）**：
   - 轮询 `/api/v1/params`（已有 1500 ms 超时、AF 轮询频率较高）时顺带低频（≥1 s）拉 `/api/v1/params/pref` 或仅在 M 档显示面板；
   - 控件：
     - ISO 下拉：AUTO 禁用，列 100..25600；当前值来自 `params.iso`；
     - 光圈下拉：名称来自 Av 表，当前 `params.av16`；
     - 快门下啦：名称来自 Tv 表，当前 `params.tv16`；
     - EV：显示只读 `pref.evc`（并标注“待确认”），调节按钮走现有按键注入（`/api/v1/input/inject?key=XF86Reload` 或后续语义接口）；
   - 仅当 `camera/status.mode == "M"` 且 `params/pref.consistent == true` 且非 busy 时启用下拉；非 M 档禁用并提示“切回 M 档”。
   - 提交时：`POST /api/v1/params/set?field=...&value=...&confirm=1`；前端显示 `处理中（可能切一次模式，约 3–4 秒）`；请求完成后 `ui_overlay_invalidate` 之外，页面应主动刷新 UI 流（已有输入后重取逻辑；参数变更也应触发一次 `/api/v1/liveview/ui_boost` 或 `ui_ver` 重新拉取），并重新拉 `/api/v1/params` + `/api/v1/params/pref` 确认；
   - 失败时显示 `error`；若 `rolled_back=false`，红色警告“相机可能被修改，请勿断电，联系维护者”。
   - 防误触：写操作二次确认（或在 UI 上用“应用”按钮）；禁止并发提交（button disable + 后端 busy）。
2. **EV 控件**：
   - 先用现有注入接口试 `XF86Reload`（现有 `input.c:170` 的 keep-alive 就用它）或新增语义命令映射到 `/usr/bin/st key click ev` / `push ev`+`jog cw/ccw`+`release ev`；
   - 闭环：读 `params/pref.evc` / OSD → 发一次 → 等 400–600 ms → 读回；不变化则停止。
   - 在 `pref.evc=18` 未与 OSD 对齐前，页面只显示数值不提供“设置 EV=某值”的输入框。
3. **不修改生产 daemon 的现有行为**：新接口只存在于新实验实例（如 `NX_HTTP_PORT=8084`，新文件名 `nx-daemon-pref-exp`），验证稳定后再评估是否合并到生产二进制。生产二进制 `nx-remote-controller-daemon.bak3` 不覆盖（`RESUME.md:43-55` 的重编挂死问题未解决）。

---

## 8. 写入校验与回滚（模块级护栏）

草稿 `prefman_ctl.c` 中 `prefman_ctl_set()` 的检查顺序（任一失败立即返回，不重试、不批量）：

1. `confirm == 1`；`out` 非空。
2. 机型 `get_nx_model()==NX_MODEL_NX300` 且 `get_nx_model_version()` 含 `"1.45"`，否则 403。
3. 字段白名单：`iso` / `av16` / `tv16`，未知 400。
4. 值校验：
   - `iso`：必须是 {100,200,400,800,1600,3200,6400,12800,25600} 之一，映射到整档索引 1..9；
   - `av16`：必须在 §5.1 表中；
   - `tv16`：必须在 §5.2 表中且 `!= -80`；
   非表值 400。
5. 冷却/限速：`busy` → 409；距上次操作完成 < 2500 ms → 409；距最近快门/录像注入 < 5000 ms → 409。
6. sysfs 转盘 `== 9`，否则 403。
7. 读取 prefman 状态（5 字段）与 `params_read()`；任何读取失败 → 503。
8. 一致性校验：prefman 与生效值匹配（规则同 §7.1 `consistent`），不一致 → 409（避免在偏好库与相机状态不同步时盲写）。
9. ISO 上限：目标 ISO > `iso_max`（合理范围内）→ 409。
10. 写前读到的 before 必须在白名单范围内；若 `before == target` → 直接返回 `ok:true, verified:true`（无写操作）。
11. 身份/模式复查：草稿记录 `params_read().pid`（`params_read` 内部已做 `di-camera-app(-n)` 进程识别），写后比对 pid 未变化；`/proc/<pid>/comm`/starttime 的额外校验留作后续加固（旧 `params_write.c` 已有实现可借鉴）；再读 sysfs mode==9。
12. **单字段写**：`/usr/bin/prefman set 1 <offset> l <raw>`；立即 `prefman get` 回读，必须等于 raw；不等 → 尝试写回 raw_before 并回读，返回 502。
13. 应用/重载：按 `reload` 模式执行 §6.1；`bounce` 时检查 sysfs=9 → `st key mode smart` → 1000 ms → `st key mode m` → 1800 ms。
14. 写后验证：
    - `prefman get` 目标 == raw；
    - `params_read()` 的生效值 == requested（iso 比对 `cp.iso==requested`；av16 比对 `cp.av16`；tv16 比对 `cp.tv16`）；
    - sysfs mode == 9；
    - pid（`params_read().pid`）未变化（若变化说明相机重启，报告并停止）。
    - **整体自洽**：`pf_consistent(&ps_after, &cp1)` 为真（例如写 ISO 后 `0x64` 与 `0x6c`、生效 ISO 必须同步；若 `0x6c` 仍为旧值则视为失败并回滚，错误信息为 `post-write prefman/active inconsistent; rolled back...`）。
    - 其他 prefman 字段（fno/shutter/iso）与 before 快照一致（检测 bounce 是否意外改了别项）。
15. 成功：返回 200、`verified:true`、`reloaded`、before/after 等；更新限速时间。
16. 失败回滚（只一次）：
    - `prefman set` 目标回 `raw_before`；`prefman get` 回读 == `raw_before`；
    - 若生效值仍不等于 `before` 且 mode==9，按同样的 bounce 序列再触发一次（最多一次）；再读 `params_read`；
    - `rolled_back = (pref 回读 == raw_before) && (生效值 == before 或未发生过生效变更)`；
    - 返回 502，`error` 明确是“回读不一致已回滚”还是“回滚失败，请勿断电，人工检查”。

> 说明：模块不调用 `process_vm_writev`，不写 `di-camera-app` 私有内存，因此不会出现“字段被改写但 DB 未同步”的问题；同时也不需要旧的 `maps` 可写映射检查。

---

## 9. EV 方案与待验证点

### 9.1 为什么暂不写 `prefman 0x18`

1. MultiNX（实机 NX300 作者）只 `get` EV、不 `set`；其真正调 EV 靠按键 `st key click ev` / `push ev` + `jog cw/ccw` + `release ev`（`NX300.pde:126-149`、`Camera.pde:455-492`）。
2. 我们旧反汇编（`m-mode-remote-plan.md` §1.3）发现 `set_ev(int)` @ `0x91fbc` 把参数钳制到 `0..18`、读取 `UI_Get_Value(4)` 后钳制到 `0..2`、末尾写全局 `0x338654`；`0x4df5c8`（field 4）可能不是完整 EV 值，或需要与 `0x338654`/`0x4df8cc` 协同。
3. **当前只读值仍存在歧义**：断电前曾见 `prefman 0x18=18` 且 `0x4df5c8=18`；断电复测（§15）为 `0x18=17`、未命名 `0x4df5c4=17`、`fields ev@0x4df5c8=1`、`0x448=0`、`0x248=1`、`0x0c=58`、`0x14=82`，OSD 指针在 `+2.7 EV`（+3 左一格）。按 MultiNX `EV_NAME` 表（19 项，索引 9=0.0、步进 1/3）`17≈+2.67 EV` 与 OSD 吻合，说明 `0x18` 编码可能成立；但 `0x4df5c8` 映射不成立（`0x4df5c4=17` 才与 0x18 相等），EV 语义仍未确认。**在明确映射前不能写 `0x18`**。
4. 写错 EV 可能造成曝光补偿异常/菜单显示错乱/后续模式切换重算；风险/收益不如 ISO/Av/Tv 明确。

### 9.2 只读验证步骤（Phase 3a）

在 M 档，且不做任何写入：

1. 用 OSD 流/抓图记录当前 EV 显示（`/api/v1/liveview/ui_stream` 或 `:8082` 的 `ui_pair`/抓屏；见 `docs/osd-composite.md`）。
2. 读只读值：
   ```sh
   prefman get 1 0x18 l
   prefman get 1 0x448 l     # VAR_EVC
   prefman get 1 0x248 l     # IFN_EV
   cat /sys/devices/platform/d4keys-polled/mode
   ```
   并抓取 `/api/v1/fields` 中 `0x4df5c8`（ev）、`0x4df8cc`、`0x338654`（需 `nx-param-probe` 或实验 daemon 诊断端点）。
3. 在相机 UI 手动把 EV 调到 0.0（确认 OSD 显示 0.0），记录上述全部值；再手动改到 +1.0（或 +0.3），记录；再回 0.0 记录。建议做 0 → +1.0 → 0 与 0 → -1.0 → 0 两次可逆实验。
4. 判定：
   - 若 `0x18` 随 EV 显示在 0..18 线性变化且 9=0.0、`0x4df5c8` 同步：记录编码，评估 prefman `0x18` 是否可作为写入候选（仍需单字段实验，且先确认 `0x338654` 是否需同步）；
   - 若 `0x18` 与 OSD 刻度明显不符（例如读到非 0 索引却对应 OSD 0.0）：说明编码/偏移与 MultiNX 表不同，必须先重新建表，禁止写；
   - 若 `0x4df5c8` 只在 0..2 变化而 `0x338654` 随 ±3EV 变化：不要写 `0x4df5c8`，以按键注入为主。

### 9.3 EV 按键注入方案（Phase 3b，低风险）

相机已有 `/usr/bin/st key`（XTest 注入），NX300 支持 `ev/ok/down/up/left/right/...` 与 `jog cw/ccw`、`mode smart/m`（见 `libslp-shell-command.so` 字符串分析；`notes/NX2000/PlatformDocs.txt:36-58`）。

候选手势（需实机验证，可能因当前 UI 状态不同而不同）：
- `st key click ev`：单击 EV 键，可能进入 EV 调节/弹出条；
- `st key push ev; (st key jog cw|ccw)×N; st key release ev`：按住 EV + 后拨轮（MultiNX `NX300.pde:126-149` 的 `updateFn` 用手势改 Fn 项；EV 类似）；
- `st key click ev` 后用方向键/`jog` 调整、`ok` 确认、`menu`/`ev` 退出；
- 现有 `/api/v1/input/inject?key=XF86Reload`（`input.c:170` 用作 EV 键 keep-alive）等价路径，但 keysym→keycode 与菜单行为需实测；直接 `/usr/bin/st key click ev` 更可控。

闭环操作（客户端/脚本）：
1. 读当前 `prefman 0x18` / `0x4df5c8` 与 OSD；
2. 发一次最小手势；
3. 等 400–600 ms，读回 `0x18` 与 `/api/v1/params`/OSD；若弹出菜单未退出，发 `st key click menu`/`ev`/`ok` 退出并记录失败；
4. 成功后再写回原 EV（反向手势）；
5. 全程不调用 `prefman set 1 0x18`。

### 9.4 若未来要写 prefman EV（仅条件满足后）

- 前提：Phase 3a 确认 `0x18` 编码、与 `0x4df5c8`/`0x338654` 关系；单字段实验；先记录 OSD/EXIF；先恢复原值。
- 写前需确认是否还要同步 `0x338654`（进程内存，不能通过 prefman 写）——若需要同步，则 prefman 路线无法单独完成 EV，应保留按键注入。

---

## 10. 上机验证清单与通过标准

> 总原则：先只读 → 单字段 → 每次一写一验 → 失败即停；全程不 `prefman save`；不碰 `/usr /etc /lib /bin`、不改 `autoexec.sh`、不改 bootloader/NAND；实验实例独立端口/新文件名；每轮结束前恢复原值。

### 10.0 上机前检查表

- [ ] 相机在线（`192.168.1.142`），PC/相机同网；确认相机当前转盘在 **M**：`cat /sys/devices/platform/d4keys-polled/mode` == `9`；`GET /api/v1/camera/status` `mode=="M"`（仅参考）。
- [ ] 记录 `/api/v1/camera/info`：模型 NX300、固件含 `1.45`。
- [ ] 相机空闲、未拍照/未录像/未回放；空闲内存 ≥ 5 MB（`cat /proc/meminfo` 只读）。
- [ ] 记录只读基线：
  - `GET /api/v1/params`、`GET /api/v1/fields` 存盘；
  - telnet 只读：`prefman get 1 0x08/0x10/0x18/0x64/0x6c l`、`prefman info 1`、`prefman dump 1`（输出存本地）；
  - OSD/取景拍一张当前界面（可选）。
- [ ] 确认 `:80` 生产 daemon、`:8081` 代理、`:8082` UI 实验实例状态；**不在生产实例上做写实验**；实验 daemon 用 `NX_HTTP_PORT=8084`、新文件名 `nx-daemon-pref-exp`，目录 `/mnt/mmc/nx-pref-exp/`（新目录，不覆盖旧文件；部署到 SD 用 FTP 新文件名或 `wget` 到 `/tmp`）。
- [ ] 备份/恢复预案：知道如何停止实验实例；知道首轮不要依赖重启回滚（§11）；准备本地脚本日志目录。
- [ ] 确认不执行 `prefman save` / `prefman.sh --stop`；所有 shell 命令只使用绝对路径 `/usr/bin/prefman`、`/usr/bin/st`。

### 10.1 Phase 0：只读交叉校验（零风险）

**操作**：

1. 执行 `python D:\nx300work\out\m-mode-draft\prefman_tune.py status --host 192.168.1.142 --http-port 80`（只读；或手工执行 §2.2 只读命令）。
2. 对照 §3.1 表，确认：
   - `prefman 0x08 == /api/v1/params.av16` 且解码 `aperture10` 一致；
   - `prefman 0x10 == /api/v1/params.tv16` 且 `shutter_num/den` 一致；`/api/v1/fields` 不输出 `0x4df5b8`，可交叉看 `0x4df5e8(shutter_info)`（实测等于 tv16）与 `params.tv16`；
   - `prefman 0x64 == /api/v1/fields` 的 `iso_idx@0x4df648` == 整档索引(`params.iso`)；
   - `prefman 0x6c == /api/v1/fields` 的 `iso_idx_max@0x4df64c` == 三分之一索引(`params.iso`)；
   - EV（信息/待确认项）：当前 `prefman 0x18=17`（未命名 `0x4df5c4=17`），`fields ev@0x4df5c8=1` 不一致；OSD 指针 `+2.7 EV`（+3 左一格）；与 OSD 一起记录（§9.2 / §15）。**EV 不一致不阻塞 ISO/Av/Tv，但不得写 `0x18`；`status` 应显示 `core consistent: true (iso/av/tv)`、`ev: PENDING`、`consistent: false`。**
3. 手动改一次相机参数（如 ISO 3200→1600，在机身上转轮/菜单），重跑 `status`，确认 prefman 与 `/api/v1/params` 同步更新；再改回 3200。
4. `prefman info 1` 输出与 §3.1 偏移核对；`prefman dump 1` 存档（用于事后比对/判断是否被 flush）。

**通过标准**：可写字段 ISO/Av/Tv 的映射/编码/值全部自洽；手动改参数后 prefman 即时同步；`/api/v1/params` 与 `prefman get` 无矛盾；EV 作为“信息/待确认”单独记录（当前未闭环），不假报 overall 一致。若 ISO/Av/Tv 不一致 → 停止，不进入写入；EV 不一致时只禁止写 `0x18`。

### 10.2 Phase 1：mode bounce 单独验证（不写任何偏好）

**操作**：

1. 记录基线（params/fields/prefman dump/OSD 截图）。
2. 仅执行：
   ```sh
   /usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m
   ```
   （建议经 telnet 前台执行，逐条观察输出；不要用实验 daemon 的写接口。）
3. 等 2 秒后检查：
   - `/sys/devices/platform/d4keys-polled/mode` 仍为 `9`；
   - `/api/v1/camera/status` `mode` 回到 M；
   - `/api/v1/params`、`/api/v1/fields`、`prefman get` 与基线一致（或确认哪些被相机自身合法重算）；
   - 取景流/UI 流恢复；相机未卡死/未重启（pid 未变、uptime 连续）；
   - 观察 OSD 是否闪烁/菜单是否自动弹出/镜头是否重新初始化。

**通过标准**：bounce 后稳定回到 M，参数/取景正常，无重启/卡死/不可逆副作用。若 bounce 有严重副作用或回不到 M：停止 prefman 写入实验，改用 `reload=none` 观测“prefman set 是否自动生效”；若仍不可用，则该路线暂停（考虑仅按键注入）。

### 10.3 Phase 2a：ISO 单字段试写（首选）

**目标**：`ISO 3200 → 1600`（`prefman 0x64: 6 → 5`；`0x6c` 期望 `16 → 13`）。
> 当前基线说明（2026-12-19 断电恢复后）：ISO=3200（`0x64=6`/`0x6c=16`）、快门=`1/60`（`tv16=96`）、光圈 F3.5（`0x08=58`）；旧 `1/50(91)` 仅为历史数据。ISO 试写目标不变：3200 → 1600 → 恢复 3200。

**操作**（二选一；推荐先用 PC 脚本 dry-run，再 commit）：

```powershell
# 1) 只读预览（默认 dry-run，不写）
python D:\nx300work\out\m-mode-draft\prefman_tune.py set --host 192.168.1.142 `
  --field iso --value 1600 --reload auto

# 2) 实际执行（需要 --commit --confirm）
python D:\nx300work\out\m-mode-draft\prefman_tune.py set --host 192.168.1.142 `
  --field iso --value 1600 --reload auto --commit --confirm
```

或经实验 daemon：

```sh
curl -s -X POST "http://192.168.1.142:8084/api/v1/params/set?field=iso&value=1600&confirm=1&reload=auto"
```

**写后验证（全部满足才算通过）**：

1. 响应 `ok:true, verified:true`，`before:3200, after:1600`，`reloaded` 记录是否发生 bounce；
2. 立即与 5 秒后各读一次 `/api/v1/params`：`iso==1600`；
3. `/api/v1/params/pref` 或手工 `prefman get 1 0x64 l == 5`，`0x6c` 是否为 `13`（若仍为 16：`prefman_ctl.c` 与 `prefman_tune.py` 会把它判为“写后整体不自洽”并**自动恢复原值**，失败日志中保留 `pref_after_snapshot` 供分析；此时停止 ISO 写入评估，先与维护者讨论是否采用 `0x64`+`0x6c` 成对写；如需人工恢复，可用 `prefman_tune.py restore --backup <backup.json> --commit --confirm`）；
4. `/api/v1/fields`：`0x4df648==5`、`0x4df64c==13`（若 0x6c 同步）；`0x5c3890` 不在 fields 输出，改看 `/api/v1/params.iso==1600`；
5. OSD/UI 流显示 ISO 1600；
6. **实拍一张**：检查 JPG EXIF 的 ISO 为 1600，画面亮度较 3200 明显变暗（同场景）；相机不重启、不卡死；
7. 进入 MENU/Fn 再退出、或切换一次模式后再读 `params`/`pref`，确认未被相机覆盖回旧值（若被覆盖，说明 DB/内部状态不同步，需评估）。

**接受标准（Pass）**：2–6 全满足且相机稳定。

**恢复/回滚**：

- 用同接口 `field=iso&value=3200&confirm=1`（脚本：`--field iso --value 3200 --commit --confirm`）；确认 `prefman 0x64==6`、`0x6c==16`、`params.iso==3200`、OSD/EXIF 恢复。
- 若当前状态已不自洽、普通 `set` 因写前一致性检查拒绝，用备份恢复命令绕过一致性门槛（仍只写单字段并回读）：`python D:\nx300work\out\m-mode-draft\prefman_tune.py restore --host 192.168.1.142 --backup <backup_..._iso.json> --commit --confirm`（默认 dry-run）。
- 若任一写后验证失败：模块/脚本自动回滚并返回 `rolled_back`；无论是否自动回滚，人工再读一次 `prefman get 1 0x64 l` 与 `/api/v1/params.iso` 确认为 6/3200；若回滚失败 → **停止所有后续写入**，不要执行 `prefman save`，按 §11 人工处理。
- 若 `reload=auto` 未触发 bounce 就生效，记录该事实；若触发 bounce 才生效，记录实际耗时。

### 10.4 Phase 2b：光圈单字段试写

**目标**：`F3.5(58) → F4.0(64)`（当前镜头范围内一步）。

```powershell
python D:\nx300work\out\m-mode-draft\prefman_tune.py set --host 192.168.1.142 --field av16 --value 64 --reload auto   # dry-run
python D:\nx300work\out\m-mode-draft\prefman_tune.py set --host 192.168.1.142 --field av16 --value 64 --reload auto --commit --confirm
```

**验证**：响应 `before:58, after:64`；`prefman 0x08==64`；`/api/v1/params.av16==64`、`aperture10==40`（F4.0，允许 ±1）；`/api/v1/fields 0x4df5e4==64`；OSD 显示 F4.0；实拍 EXIF 光圈 F4.0；相机稳定。然后恢复到 `58` 并回读确认。

> 注意：若当前镜头最小光圈不是 F3.5，或目标值被镜头限制，相机可能钳制 → 回读不一致 → 自动回滚；不要重复尝试非表值。F2.4/F2.8/F3.2 需在明确镜头支持后再试。

### 10.5 Phase 2c：快门单字段试写

**目标**：当前基线为 `1/60(96)`；先小步 `1/60(96) → 1/80(101)`（稳定后再试 `1/125(112)`）。旧 `1/50(91) → 1/60(96)` 仅适用于断电前历史基线。

```powershell
python D:\nx300work\out\m-mode-draft\prefman_tune.py set --host 192.168.1.142 --field tv16 --value 1/80 --reload auto   # dry-run
python D:\nx300work\out\m-mode-draft\prefman_tune.py set --host 192.168.1.142 --field tv16 --value 1/80 --reload auto --commit --confirm
```

**验证**：响应 `before:96, after:101`；`prefman 0x10==101`；`/api/v1/params.tv16==101`、`shutter_den==80, shutter_num==1`；`/api/v1/fields` 不输出 `0x4df5b8`，改看 `0x4df5e8(shutter_info)==101`、`0x4df5dc/5de` 与 1/80 一致；OSD 显示 1/80；实拍 EXIF 快门 1/80；相机稳定。恢复 `96` 并回读。**禁止**尝试 `-80`；长曝光(≥1")和 1/5000、1/6000 边界留到基础读写稳定后单独评审。

### 10.6 Phase 3：EV 只读 + 按键注入实验

按 §9.2 / §9.3 执行；通过标准：
- 记录 EV 显示值与 `prefman 0x18`、`0x4df5c8`、`0x338654`、`0x4df8cc` 的映射，且可逆；
- 按键手势能在 OSD/`/api/v1/params`/EXIF 上产生可逆的 EV 变化，且退出菜单、不误触其他参数；失败可一键 `MENU`/重启 UI 退出。
- 在映射未确认前，不写 `prefman 0x18`。

### 10.7 Phase 4：组合与集成（全部单字段通过后）

- 通过实验 daemon API 连续设置 ISO/Av/Tv 组合（一次仍只发一个字段请求；间隔 ≥2.5 s），验证 OSD/EXIF/回读与单字段一致、可整体恢复原值；
- 控制页接入后验证二次确认、busy 禁用、失败告警；
- 决定是否把 `prefman_ctl` 合并进生产 daemon（需先解决/绕开重编 daemon 的 JPEG 挂死问题，或保持独立实验实例）。

---

## 11. 风险清单与“不 prefman save”的说明

### 11.1 不调用 `prefman save`

- MultiNX 全工程未调用 `save()`（`Camera.pde:621-624` 只有定义）；本设计同样禁止。
- 原因：
  1. `save` 会把内存偏好写入 NVD/MTD（`/pref/app_pref.bin`），造成**持久化**——重启后仍生效，违背“实验可恢复/不落盘”；
  2. 反复 save 会增加闪存磨损，且写 flash 过程若异常可能损坏偏好数据；
  3. 改的是内存共享内存，天然是会话级临时状态；不 save 时，MTD 上的原偏好未被触碰。
- **重要补充（待实机核实）**：本地 rootfs 有 `/usr/bin/prefman.sh`，其 `--stop` 分支执行 `/usr/bin/prefman save; sync; /usr/bin/prefman deinit`。若相机正常关机/重启流程会调用 `prefman.sh --stop`，则内存里被我们改过的偏好**可能**在关机时被 flush 到 MTD，从而重启后仍然生效。因此：
  - **每轮实验结束、离开相机前，必须把改动字段写回原值并回读确认（prefman + params）**；
  - 不要把“重启恢复”当作唯一回滚手段；若发生回滚失败，先不要正常关机/重启，人工排查（可先只读 `prefman dump 1` 对照基线）；
  - 可在只读阶段查看 `/etc/init.d`/启动脚本中是否有 `prefman.sh --stop` 调用（只读 `grep`，不改文件），以确认关机 flush 行为。

### 11.2 其他风险

| 风险 | 影响 | 缓解 |
|---|---|---|
| bounce 副作用/耗时 | 画面闪烁、预览重建、其他偏好重算、UI 卡 1–3 s | Phase 1 单独验证；失败停止；实验实例独立端口；总请求超时留足（≥8 s） |
| sysfs 在 bounce 期间仍为 9 | 误以为仍在 M 档而并发写 | 模块 `busy` 串行 + 静态 `s_last_done_ms`；不接受并发请求 |
| 偏好与生效值不一致 | 写入目标/验证错误 | 写前/写后一致性校验；不一致 409 拒绝；不盲写 |
| prefman 输出格式差异 | 解析失败/误写 | 严格 `value =` 解析 + 范围校验；解析失败不写；先用 `status` 只读验证 |
| `SIGCHLD` 忽略导致退出码不可靠 | 误判成功 | 不依赖退出码，只依赖回读 |
| 镜头限制/相机钳制 | 目标未生效 | 表值白名单 + 回读校验失败自动回滚 |
| 物理快门/录像并发 | 写参数与曝光冲突 | 注入冷却 5s；要求操作者确认；UI 提示 |
| 单核/内存紧 | 请求期间卡顿/相机重启 | 不常驻新进程；每次短命 prefman；不并发；实验实例；上机前查空闲内存 |
| 生产 daemon 重编挂死 | 取景不可用 | 不覆盖 `.bak3`；实验新文件名/新目录/8084 端口；只改 SD 卡 |
| SD 卡 exFAT 同名覆盖回退 | 部署不生效/旧文件 | 新文件名、不覆盖、不 rename；校验 md5 |
| 关机 flush 偏好 | 修改竟持久化 | 每轮结束恢复原值并回读；见 §11.1 |
| EV 编码误解 | 曝光异常 | EV 只读+按键注入先行；未确认不写 0x18 |
| 1/3 ISO、多副本不同步 | 显示/曝光不一致 | 首版只写整档 0x64；回读 0x6c/fields；不一致则回滚并评审成对写 |

---

## 12. 产物与草稿清单（`D:\nx300work\out\m-mode-draft\`）

| 文件 | 状态/作用 |
|---|---|
| `prefman_ctl.h` / `prefman_ctl.c` | **新增**：prefman 路线 daemon 模块草稿（读状态、`/api/v1/params/pref` JSON、受护栏单字段写入+回滚、`note_input` 冷却、档位表与解码名）。未编译、未上机。 |
| `api_server_prefman.c.patch` | **新增**：对当前 `remote/daemon/api_server.c` 的统一 diff：引入 `prefman_ctl.h`、注入冷却钩子、`GET /api/v1/params/pref`、`POST /api/v1/params/set`（prefman 路线）；`git apply --check` 通过；未应用/未编译。 |
| `prefman_tune.py` | **新增**：PC 侧远程调参/验证脚本草稿（telnet 23 + HTTP GET 验证；默认 dry-run；单字段；`--commit --confirm` 才写；写前备份、写后整体自洽校验、失败回滚；附 `restore --backup` 恢复命令；不调用 `prefman save`）。已做 Python AST 语法检查、档位解析自测与本地 mock（假相机）端到端演练，未连接真机、未执行任何真实写命令。 |
| `params_write.h` / `params_write.c` | **更新标注**：旧路线 B（`process_vm_writev`）降级为后备/对照，默认全锁定；不再由新 patch 引用；保留作 Phase 1 诊断/实验参考。 |
| `api_server.c.patch` | 旧路线 B 补丁（保留供参考，**已被 `api_server_prefman.c.patch` 取代，不要同时应用**）。 |
| `probe_params.py` | **小更新**：只读快照/差分额外读取（若存在）`/api/v1/params/pref`；继续只发 GET。 |
| `nx-param-probe.c` | 保留：相机侧只读 `process_vm_readv` 探针，用于 EV/内存字段差分（`0x4df5c8`、`0x4df8cc`、`0x338654` 等）。 |

### 远程构建机说明（不在本地编译）

- 仓库记录：构建机 `zui6@192.168.1.119`（任务描述中写作 `zui@192.168.1.119`；见 `D:\nx300work\nx300-mod\tools\README.md:21`），工作区 `/home/zui/nx300build`，相机 sysroot `/home/zui/nx300build/sysroot/lib`。
- 本机已有辅助脚本：`python D:\nx300work\nx300-mod\tools\ssh.py "cmd"`（构建机 SSH）、`pipe.py build/deploy`（需按现有脚本流程使用，不覆盖生产文件）。示例（**本轮未执行，仅说明**）：
  ```powershell
  # 把草稿与仓库同步到构建机工作区后，在构建机上编译（示例）
  python D:\nx300work\nx300-mod\tools\ssh.py "cd /home/zui/nx300build && ls"
  # 若构建机有 zig 且源码目录与 remote/daemon 相同：
  #   zig cc -target arm-linux-musleabi -mcpu=cortex_a9 -mfpu=neon -mfloat-abi=softfp -static -O2 \
  #     -I . -I externals/libjpeg ... -o nx-daemon-pref-exp api_server.c ... prefman_ctl.c <libjpeg 源>
  # 或使用仓库已有配方：
  #   tools/box/nxbuild.sh（arm-linux-gnueabi-gcc + sysroot；按该脚本用法）
  ```
- 编译产物命名建议 `nx-daemon-pref-exp`；部署到相机 `/mnt/mmc/nx-pref-exp/` 新目录，使用 `NX_HTTP_PORT=8084` 启动：
  ```sh
  cd /mnt/mmc/nx-pref-exp && DISPLAY=:0 NX_HTTP_PORT=8084 \
    setsid ./nx-daemon-pref-exp > /tmp/nx-daemon-pref-exp.log 2>&1 < /dev/null &
  ```
  不覆盖 `/mnt/mmc/remote/nx-remote-controller-daemon.bak3`，不动 `:80/:8081/:8082` 现有实例。

---

## 13. 上机第一步（建议给执行者）

**先只读、不写任何偏好**：

1. 在相机 M 档、空闲状态下运行：
   ```powershell
   python D:\nx300work\out\m-mode-draft\prefman_tune.py status --host 192.168.1.142 --http-port 80
   ```
   （或手工 telnet 只读执行 §2.2 的 `prefman get` 5 条 + `prefman info 1` + `prefman dump 1` + `cat /sys/devices/platform/d4keys-polled/mode`）
2. 确认 §10.1 的 ISO/Av/Tv 映射自洽，并同时记录 OSD 当前 EV 显示（当前 +2.7 EV）与 `0x18=17` / `0x4df5c4=17` / `0x4df5c8=1` 的关系（EV 语义仍待确认，不写 `0x18`）。
3. 再做 Phase 1：只发一次 `st key mode smart; sleep 1; st key mode m`（不写 prefman），确认能稳定回 M 且无副作用。
4. 通过后才执行 Phase 2a：`prefman_tune.py set --field iso --value 1600 --reload auto` 先 dry-run 看计划，再 `--commit --confirm`；写后按 §10.3 的 7 项验证，然后恢复 3200。

---

## 14. 证据索引

- 旧方案与反汇编：`D:\nx300work\out\m-mode-remote-plan.md` §1.2–1.4、§4；`nx300-mod\remote\docs\nx300-params-reverse-engineering.md:24-40,279-281,393-396`；`nx300-mod\remote\docs\nx300-field-map.md:7,9-12,21-22,58,106-107`。
- MultiNX 路线 D：`D:\nx300work\out\multi-nx-camera-control-analysis.md` §0、§3.3–3.7、§5.2；`third_party\Multi-NX-Camera-Control\MultiNX\NX300.pde:8-17,24-51,126-178`；`Camera.pde:455-492,509-561,621-624`；`notes\NX2000\PlatformDocs.txt:36-89,101-130`；`prefman_dump_1.txt`。
- 本地 prefman 实现：`D:\nx300work\camroot\usr\bin\prefman`（字符串/命令表）、`usr\bin\prefman.sh`（`--start/--stop` 调用 `prefman load/save/deinit`）、`usr\lib\libprefman.so`（shm/sem API、`pref_get_long/pref_set_long`、NVD `/pref/app_pref.bin`）。
- 现有 daemon：`remote\daemon\api_server.c:830-923,929-1098`（路由/注入/params）、`params.c:94-184`、`fields.c:40-112`、`status.c:243-293`、`input.c:116-175`、`shutter.c:6-14`、`main.c:12-22`（`SIGCHLD` 忽略）、`util.h/.c`、`nx_model.c`。
- 部署/安全约束：`docs\osd-composite.md:151-158,204-209`；`remote\docs\RESUME.md:43-55,90-95`；`docs\legacy\NX300_PORT_ANALYSIS.md:325-327,360-377`；`tools\README.md:18-34`；`remote\camera\autoexec.sh`、`start.sh`。
- 实机只读事实（2026-12-19，**断电前历史存档，仅作对比**）：`prefman 0x08=58,0x10=91,0x18=18,0x64=6,0x6c=16`；`/api/v1/params`：`iso=3200, shutter 1/50, aperture10=35, tv16=91, av16=58`；`/api/v1/fields`：`ev=18@0x4df5c8, iso_idx=6@0x4df648, iso_idx_max=16@0x4df64c`；`d4keys-polled/mode=9`。**当前基线（强断电恢复后）见 §15：快门 1/60(tv16=96)、0x18=17、fields 0x4df5c4=17 / 0x4df5c8=1、0x4df5e8(shutter_info)=96。**

---

## 15. 只读核验记录（2026-12-19，强断电恢复后复测）

> 详细记录见 `D:\nx300work\out\m-mode-draft\readonly_check.md`。本轮无任何写操作（未 `prefman set` / `st key` / `prefman save` / 不停启服务；未占用 `:8081`）。

- **模式与基线**：相机恢复后仍在 M 档（sysfs `mode=9`、`/api/v1/camera/status.mode="M"`、`/api/v1/params` 正常、`di-camera-app-n` pid=265），但状态与断电前历史基线不同：
  - `prefman 0x10 / params.tv16`：旧 91(1/50) → **当前 96(1/60)**（`shutter_num=1, shutter_den=60`）；旧 1/50 仅历史数据；
  - 光圈 `0x08=58(F3.5)`、ISO `0x64=6 / 0x6c=16(3200)`、`iso_max=3200` 未变。
- **主映射复测**（`prefman get 1 <off> l` 原始格式 `[application] in memory:` + ` value = %d (0x%08x)`；`prefman info 1` 偏移/名称/大小与 §3.1 一致）：
  - Av `0x08=58` ↔ `params.av16=58`、`aperture10=35`、`fields 0x4df5e4=58`、OSD `F3.5` ✅
  - Tv `0x10=96` ↔ `params.tv16=96`、`1/60`、`fields 0x4df5e8(shutter_info)=96` ✅；**`0x4df5b8` 不在 `/api/v1/fields` 输出**（仅 `params.c` 内部读取；§3.1/§10.5 已修正）
  - ISO `0x64=6` ↔ `params.iso=3200/iso_max=3200`、`fields 0x4df648=6` ✅；`0x6c=16` ↔ `fields 0x4df64c=16` ✅
  - EV 现场证据：`prefman 0x18=17`、未命名 `fields 0x4df5c4=17`、`fields ev@0x4df5c8=1`、`0x4df8cc=1`；`0x448(VAR_EVC)=0`、`0x248(IFN_EV)=1`、`0x0c=58`、`0x14=82`；OSD（`:8082` 单帧 `ui_rgb` GET）EV 刻度 `-3..+3`、每格 1/3 EV（约 7 px），红指针在 **+2.7 EV（+3 左一格）**，与 MultiNX 表 `17≈+2.67 EV` 吻合；`0x18` 与 `0x4df5c8=1` 不一致、`0x4df5c4=17` 才匹配，EV 语义仍待确认。
- **脚本/文档**：`prefman_tune.py status` 只读实跑成功（telnet `cat`+`prefman get` + HTTP GET）。**已离线修正**：EV 改为 info/PENDING（不假报一致），`status` 输出 `core consistent: true (iso/av/tv)` + `ev: PENDING` + `consistent: false`；`FIELD_ADDRS` 移除 fields 中不存在的 `0x4DF5B8`/`0x5C3890` 并标注 `fields-not-exposed`；默认 dry-run 与只读不变。`probe_params.py` 审查确认为 GET-only（未运行）。生产 `:80` 无 `/api/v1/params/pref|candidates`（GET 5 s 超时，随后接口正常）。
- **后续建议**：ISO/Av/Tv 三组已自洽，EV 继续只读。按 §10 顺序：**先做 Phase 1 bounce（不写任何偏好：`/usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m`）**，验证能稳定回 M 且无副作用；通过后再做 **ISO 单字段试写（3200→1600→恢复 3200；`prefman 0x64` 6→5→6，`0x6c` 期望 16→13→16；基线快门 1/60=96、Av F3.5）**，写后按 §10.3 验证并恢复原值；EV 在语义确认前不写 `0x18`。

---

## 16. 上机试写记录（2026-12-19，Phase 1/2）

> 完整记录见 `D:\nx300work\out\m-mode-draft\write_test_log.md`。本轮仅内存级 prefman 操作，未 `prefman save`、未写 SD/系统分区、未占用 `:8081` 流、未拍照。

- **本轮实际基线**（写操作前 uptime 990.99 s）：M 档；`/api/v1/params`：`iso=3200, iso_max=3200, shutter=1/100 (tv16=107), av16=58 (F3.5), aperture10=35`；`prefman 0x08=58, 0x10=107, 0x18=14, 0x64=6, 0x6c=16`（`0x448=0, 0x248=1`）；`fields 0x4df5c4=14, ev@0x4df5c8=1, shutter_info@0x4df5e8=107, iso_idx@0x4df648=6, iso_idx_max@0x4df64c=16`；OSD `M / 1/100 / F3.5 / ISO 3200`，EV 指针约 +1.7 EV。
  - 注意：断电后只读核验基线为 1/60(96)/0x18=17，但本轮首次连接（bounce 前）已是 1/100(107)/0x18=14；变化发生在本轮实验前，**非本轮 bounce 造成**；本轮结束仍为 1/100。
- **Phase 1 bounce（通过）**：`/usr/bin/st key mode smart; sleep 1; /usr/bin/st key mode m` 耗时 1.81 s；中断后复核 uptime 1182.10 s 仍 M 档，params/prefman 五字段/fields 与基线完全一致，无重启/残留。
- **Phase 2 ISO 单字段试写（未生效，已回滚）**：
  - `prefman set 1 0x64 l 5` 耗时 0.33 s，输出 `value = 5 (0x00000005)`；bounce 1.47 s + 等待 1.8 s。
  - 读回：`prefman 0x64=5` 但 **`0x6c=16` 未同步为 13**；`/api/v1/params.iso` 仍 **3200**、`fields iso_idx@0x4df648=6`、`iso_idx_max@0x4df64c=16` 均未变；`0x18=14`、`0x10=107`、`0x08=58` 未变；mode=M。判定为“仅共享内存改变、未生效且整体不自洽”，立即停止推进。
  - 回滚：`prefman set 1 0x64 l 6`（0.34 s）+ bounce（1.72 s）+ 等待 1.8 s；读回 `prefman 0x08=58, 0x10=107, 0x18=14, 0x64=6, 0x6c=16`，`params.iso=3200`，fields 全部恢复基线，M 档、pid=265。
- **EV**：全程 `0x18=14`、`fields 0x4df5c4=14`、`ev@0x4df5c8=1`、`0x4df8cc=1`；OSD 指针保持约 +1.7 EV；未写 `0x18`。
- **快门**：本轮实验前/后均为 1/100(107)，未做 Tv 写入（无需恢复；1/60 为更早会话历史值）。
- **最终状态**：M 档，`iso=3200`、`1/100 (tv16=107)`、`F3.5 (av16=58)`；`:80/:8081(hw, md5 60f574d4...)/:8082/:8781` 正常、uptime 连续（990.99→1235.52 s）、无 QView 残留。
- **结论/下一步**：Phase 1 通过；仅写 `0x64` 的 ISO 单字段方案在当前固件运行态 **不生效**（`0x6c`/params/fields 均未同步）。**暂停 Av/Tv/EV 写入**；先只读实验确认 ISO 权威输入字段（机身手动改 ISO 时观测 `0x64/0x6c/params/fields` 哪个随动），再评估是否需 `0x64+0x6c` 成对写或其它重载触发。

---

## 17. 按键改 ISO 采样（2026-12-19，只读采样；未写 prefman）

> 完整记录见 `D:\nx300work\out\m-mode-draft\write_test_log.md` §8。本轮未 `prefman set/save`、未 bounce、未重启、未写 SD/系统、未占用 `:8081`、未拍照；仅 `st key` 按键注入 + 只读采样。

- **有效按键序列**：`/api/v1/input/inject?key=XF86Launch7` 在本机无响应；改用 telnet `/usr/bin/st key`：
  1. `st key click down` 打开 ISO 菜单（OSD `ISO : ISO 3200`，可选 800/1600/3200/6400/12800）；
  2. `st key click left` → OSD 顶部 `ISO : ISO 1600`、红指针指向 1600；
  3. `st key click ok` → 应用，约 1.2 s 后读回生效。
- **ISO 3200 → 1600 前后读数**：
  - `/api/v1/params`：`iso 3200→1600`，`iso_max` 保持 3200，`shutter 1/100 (tv16=107)`、`av16=58 / aperture10=35` 不变；
  - `prefman`：`0x64 6→5`、`0x6c 16→13`（**成对同步**）；`0x08=58, 0x10=107` 不变；**`0x18 14→10`**；
  - `fields`：`iso_idx@0x4df648 6→5`、`iso_idx_max@0x4df64c 16→13`（成对同步）；`0x4df5c4 14→10`、`ev@0x4df5c8=1`、`0x4df8cc=1`、`av16@0x4df5e4=58`、`shutter_info@0x4df5e8=107` 均（后五项）不变；
  - OSD：`M 1/100 F3.5 ISO 1600`，EV 指针由约 +1.7 移到约 +0.3；mode=M。
  - 与 `nx300-remote` 逆向资料一致：真实 UI 改 ISO 同时维护整档 `0x4df648` 与 1/3 档 `0x4df64c`。
- **异常/恢复未完成**：尝试用 `st key click down` → `st key click right` 选回 3200 时，两条 telnet 命令均返回，但随后 `:8082 ui_rgb`（20 s）、`:80 status`（6 s）、telnet uptime/mode（>40 s）均超时；按“卡死/失联 >10 s 立即停止、不重试”已停止，未再发送 `ok`。**最后确认状态为 ISO 1600（`0x64=5, 0x6c=13`、params.iso=1600），恢复 3200 未确认，相机需用户断电恢复**；重启后请只读核对 `iso=3200, 1/100, F3.5, M`，若仍 1600 用 `down; right; ok` 或机身手动改回。
- **结论/下一步**：
  1. 真实 ISO 变化时 `prefman 0x64` 与 `0x6c`、`fields 0x4df648` 与 `0x4df64c` **总是成对同步**（6/16 ↔ 5/13）；仅写 `0x64=5` 而 `0x6c` 留 16 造成不一致，解释了 Phase 2 单字段写不生效。下一步应评估 **成对写 `0x64`+`0x6c`**（写前备份、失败成对回滚、bounce）或先用 100 ms 级采样确认变化先后/权威字段；
  2. `0x18` / `fields 0x4df5c4` 随 ISO 变化（14→10）且 OSD EV 指针同步移动（+1.7→+0.3），说明 EV 语义不是独立静态值，**继续只读、禁止写 `0x18`**；
  3. 按键注入有效路径为 `st key click down`（ISO 菜单）→ `left/right` → `ok`。
