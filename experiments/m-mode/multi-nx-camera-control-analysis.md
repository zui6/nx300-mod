# Multi-NX-Camera-Control 调研报告（NX300 / M 档远程调参适用性）

- 日期：2026-12-19
- 对象：`https://github.com/ajavamind/Multi-NX-Camera-Control`（本地克隆：`D:\nx300work\third_party\Multi-NX-Camera-Control`，`HEAD=8372cb6`，2025-07-20 "Rebuild for Android 14+"）
- 范围：**只读/离线分析**。未连接、未操作相机；未改相机/固件/SD 卡；仅克隆仓库、读取本地 `camroot` 只读副本并做离线字符串/ELF 分析。
- 对照本地资料：`D:\nx300work\out\wifi-remote-analysis.md`、`D:\nx300work\out\m-mode-remote-plan.md`、`D:\nx300work\nx300-mod\remote\docs\*`、`D:\nx300work\nx300-mod\remote\README.md`、`D:\nx300work\nx300-mod\remote\daemon\status.c`、`shutter.c`、`input.c`、`D:\nx300work\camroot`（NX300 固件 1.45 根文件系统只读副本）。

---

## 0. 结论摘要（先看这里）

1. **它不是 RVF / Wi-Fi Remote Viewfinder 项目，完全不用 7676/7679、也不用 UPnP/8080 的 Samsung 相机 HTTP API。** 它走的是另一条路：**SD 卡根目录 `autoexec.sh` 开机启动相机内 telnet（23，root bash）+ busybox httpd（8080）+ 可选 ftpd（21）**，由 PC/Android 端 Processing 应用通过 **telnet 发 shell 命令** 控制相机。
2. **它确实能远程改部分曝光参数**，但不是调 RVF 协议，也不是直接改固件/内存，而是调用相机内置命令行工具 **`prefman` 写“应用偏好数据库（application preferences，ID=1）”**，再配合 **`st key mode smart; sleep 1; st key mode m`** 触发相机重新加载/应用：
   - **光圈**：`prefman set 1 0x08 l <Av×16>`（`APPPREF_FNO_INDEX`，值表如 F2.4=41 … F22=144）
   - **快门**：`prefman set 1 0x10 l <Tv×16>`（`APPPREF_SHUTTER_SPEED_INDEX`，30"=-80 … 1/6000=202，1/125=112，1/8=48）
   - **ISO**：`prefman set 1 0x64 l <整档索引>`（`APPPREF_ISO_PAS`，0=AUTO, 1=100, 2=200, 3=400, 4=800, … 9=25600）
   - **EV**：**只读不写**。用 `prefman get 1 0x18 l`（`APPPREF_EVC`，19 档索引，9 对应 0.0），调 EV 靠按键注入（`st key click ev`、`st key push ev` + `st key jog cw/ccw` + `st key release ev`）。
   - **白平衡 / 测光 / 对焦模式 / 曝光模式等**：prefman 里有字段（如 WB `0x74/0x78`、测光 `0x214` 等），但 MultiNX **没有实现**读取或设置。
3. **对 NX300（含 M 档）是直接相关的**：
   - 仓库有 `sdcard-NX300/`、`NX300.pde`、`SingleNX300.json`、`TwinNX300.json`；README 明确写作者用 twin NX2000/NX300/NX500 相机“set camera parameters”，并“assumes manual expert mode for its operation”。
   - Git 提交 `6122385`（2021-06-10，*Fix NX300 issues*）专门把 `NX300.pde` 的偏好偏移从 NX500 那套（APPID=0、0xa338/0x340/0x344/0x388）改回 **APPID=1、0x08/0x10/0x18/0x64、SYSRWPREF 0x08**——说明作者在实机 NX300 上校正过这套偏移。
   - 但 README 同时注明 **“The NX300 and NX500 implementations are not yet complete because not all hardware keys can be controlled remotely”**；**没有明确记录 NX300 固件版本（是否 1.45 未知）**，也没有 NX300 专门 issue（只有 #1 NX30 配置、#2 Android 权限/APK 更新）。
   - 它与转盘模式无关：不要求转盘进 Wi-Fi 档/不用 RVF；Wi-Fi 只是通过 NX300 的“E-Mail 设置”连到本地路由器，退出邮件界面回到正常拍摄；目标场景就是 **M 档 + 正常拍摄**。
4. **可借鉴的核心新思路（我们现有 `m-mode-remote-plan.md` 的 A/B/C 三条路线都没写）**：
   - **`prefman set 1 0x08 / 0x10 / 0x64` 写入相机自己的偏好库 + `st key mode smart; sleep 1; st key mode m` 触发重新加载**。它绕开了“直接写 `di-camera-app` 内存跳过 DB 同步”的隐患，因为 `prefman` 调用的就是相机自己的偏好库（`libprefman.so`，共享内存 + 锁），而 `UI_Set_DB_Value_Capture_Menu` 同步的 `prefman DB` 正是这块。**但它没有在 NX300 1.45/M 档上被我们验证过**，必须按下面的最小实验（先只读、再单字段、最后才组合）确认“写入是否生效、是否需 mode bounce、是否影响 M 档/持久化”。
   - 次要可借鉴：`prefman get 1 0x08/0x10/0x18/0x64 l` 作为参数**只读替代/交叉校验源**（与我们 `process_vm_readv` 的 `0x4df5dc/0x4df5b8/0x4df5e4/0x5c3890` 编码一致，可能互相印证）；`st key` 的按键宏时序（`push/release ev` + `jog cw/ccw`、`click down; sleep 1; click ok`）以及 **`st key mode m/smart/p/a/s`** 可直接调用 `/usr/bin/st key ...` 或复用到现有 XTest 注入通道。
5. **不能拿到的**：没有 live view（作者明确说 telnet 下没找到办法，只能周期性 `screenshot bmp` 抓 800×480 液晶画面，经 HTTP 8080 读回）；没有 EV 写入、没有 WB/AF/测光/曝光模式设置；不支持连续取景，这点不如我们现有的 `/dev/mem` NV12 + `mjpeg_proxy` 方案。

---

## 1. 项目概述

| 项目 | 内容 |
|---|---|
| 作者/许可 | Andy Modla；README 附 GPL 文本（`LICENSE` 35KB）；APK 预编译在 `MultiNX/buildPackage_*` |
| 用途 | 局域网内同步/控制多台 Samsung NX2000/NX300/NX500（NX30 未实机测）以及 Android MRC、Raspberry Pi、M5Stack 相机 |
| 技术栈 | Processing（Java/Android）；仅用 **telnet + HTTP** 与相机通信（作者在 issue #2 明确：“*I did not want to add C code that runs on camera … rather only use telnet commands exclusively*”） |
| 支持 NX 型号 | README: NX2000、NX300、NX500；代码还有 `NX30.pde`（作者说 NX30 没机器测试）；不支持 NX1000/NX1100（VxWorks 非 Linux/Tizen） |
| 仓库文件 | `MultiNX/*.pde`（主程序）、`sdcard-NX2000/`、`sdcard-NX300/`、`sdcard-NX500/`、`sdcard-NX30/`、`notes/`（相机命令输出记录）、`LumePad/`、`RaspberryPi/` |

### 1.1 与 RVF 的关系

- 全仓库 **没有任何** `7676`/`7679`、`livestream.avi`、UPnP、RVF 相关代码或字符串。
- README 说“The app does not provide Live-View with the cameras because I have not found a way to set this up with only telnet commands … the next best approach is to view screen shots.”
- 因此：**不能把它当作 RVF/M 档协议参考**；它与 `out/wifi-remote-analysis.md` 里的原厂 RVF 是两条完全独立的路。

---

## 2. 连接方式与相机端要求

### 2.1 NX300 的 SD 卡脚本（关键）

`D:\nx300work\third_party\Multi-NX-Camera-Control\sdcard-NX300\autoexec.sh`：

```sh
#!/bin/sh

mkdir -p /dev/pts
mount -t devpts none /dev/pts
httpd -h /mnt/mmc
inetd /mnt/mmc/inetd.conf
```

`sdcard-NX300/inetd.conf`：

```
21	stream	tcp	nowait	root	ftpd	ftpd -w /mnt/mmc/
23	stream	tcp	nowait	root	telnet	telnetd -i -l /bin/bash
```

- **telnet 23 → root bash**（无认证）；应用用 telnet 发任意 shell 命令，按提示符 `"nx300:/# "` 判断命令结束（`NX300.pde:64`、`Camera.pde:234-245`）。
- **HTTP 8080**：busybox `httpd -h /mnt/mmc`，用来下载 `screenshot.bmp` / 照片（`Input.pde:234-236`：`loadImage("http://"+ip+"/screenshot.bmp")`；`Camera.pde:252-265` 加载 `FILENAME=` 指向的照片）。
- **FTP 21**（可选）：作者用 FileZilla 事后批量拉 RAW/JPG，MultiNX 本身不是 FTP 客户端（README:22）。
- 这是**开机自动执行 SD 卡 `autoexec.sh`** 的机制，与我们现有 `nx300-mod/remote/camera/autoexec.sh` 属于同一类（我们本来就是 inetd/telnet + 自建 daemon），**不需要相机端额外二进制**，只用 NX300 原厂自带 `/usr/bin/st`、`/usr/bin/prefman`、`/usr/bin/screenshot`。

> 对照本地 NX300 `camroot`（只读副本）：`/usr/bin/st`（4,284B，壳程序，经 `libslp-shell-command.so` 分发）、`/usr/bin/prefman`（16,480B，用 `libprefman.so`）、`/usr/bin/screenshot`（7,892B，用 `libscreenshot_hw.so`/`libscreenshot_sw.so`）均存在。

### 2.2 Wi-Fi 接入与拍摄模式

- NX2000/NX300：用相机 **E-Mail Wi-Fi 设置** 加入本地路由器（相机不显示 IP，需 MAC 扫描找 IP），退出邮件界面回到拍摄 live view（README:16、75-77）。
- NX500：菜单开 Wi-Fi（README:16）。
- 不要求转盘在 Wi-Fi 档；应用“假设相机在手动专家模式（M）”，但也可切其他模式（README:301；`Camera.pde:33-39`：`cameraModes = {"lens","magic","wi-fi","scene","movie","smart","p","a","s","m"}`）。
- 也**不需要**原厂 RVF 服务、UPnP、8080 原厂 API —— 它的 8080 是 busybox httpd，路径是 `/screenshot.bmp` 等 SD 卡文件。

---

## 3. 命令/协议细节

### 3.1 通信模型

```
PC/Android (Processing)
   │  telnet 23 (root bash, 提示符 "nx300:/# ")
   ├─ 发 shell 命令：st key ... / prefman get|set ... / screenshot bmp ... / sleep ... / ls ...
   │  HTTP 8080：GET /screenshot.bmp 或 /DCIM/...jpg（busybox httpd 读 /mnt/mmc）
   ▼
NX300 原厂 Tizen：/usr/bin/st（XTest 注入）、/usr/bin/prefman（偏好共享内存）、/usr/bin/screenshot、di-camera-app-nx300
```

- 无二进制协议、无端口 7676/7679、无 USB/PTP、无蓝牙。本质是“root shell 遥控 + 偏好库读写 + 截屏”。

### 3.2 `st key`（按键/模式注入）

仓库 `notes/NX2000/PlatformDocs.txt:36-58`、`notes/NX500/NX_500_keys.txt:18-55` 记录了命令语法：

```
st key [push/release/click] [up/left/right/down/del/ok/pwoff/pwon/reset/s1/s2/menu/pb/fn/ev/rec/wifi/end...]
st key jog [cw|ccw]                       (NX500 是 jog1_cw/jog1_ccw/jog2_cw/jog2_ccw)
st key mode [lens|magic|wi-fi|scene|movie|smart|p|a|s|m]   (NX500 另有 custom1/custom2)
st key touch [push/release/click] [x] [y]
```

**离线核实 NX300 本机是否支持**（对 `D:\nx300work\camroot\usr\lib\libslp-shell-command.so` 做字符串/ELF 分析）：

- 导出依赖含 `XOpenDisplay`、`libXtst.so.6` —— **NX300 的 `st key` 本质是 XTest 注入按键事件**（与我们现在 `nx-input-injector` 的 X11/XTest 路线同源；`st key touch` 另写 `/sys/devices/platform/d4keys-polled/1shot`）。
- 解析到 NX300 实际支持的 key 名：`up, left, right, down, del, ok, pwoff, pwon, reset, s1, s2, menu, pb, fn, ev, rec, wifi, cw, ccw, end`（`cw/ccw` 对应 `st key jog cw/ccw`）。
- 解析到 NX300 实际支持的 mode 名：`lens, magic, wi-fi, scene, movie, smart, p, a, s, m`（对应 keycode 0x43..0x4C）。
- NX300 **没有** NX500/NX1 的 `jog1_cw/jog1_ccw/jog2_cw/jog2_ccw/wheel/drive/custom1/ael/af_mode` 等；`NX300.pde` 使用的 `st key jog cw/ccw`、`st key push/release ev`、`st key click down/ok`、`st key mode smart/m` 都在 NX300 支持范围内（`NX300.pde:102-108,126-178`）。
- 对照我们 `nx300-mod/remote/daemon/input.c:18-54`：现有注入器按 keysym 分类（F6/XF86Reply→SMART、F10/XF86Battery→M 等）维护模式缓存；因此在 NX300 上**既可直接 `system("/usr/bin/st key ...")`，也可用现有 XTest 通道发对应 keysym**（后者需实测 keysym→keycode 映射，见 §5 验证计划）。

### 3.3 `prefman`（偏好管理器）

`notes/NX2000/PlatformDocs.txt:61-89` 记录原厂用法：

```
prefman load/save/reset/dump/info [ID]
prefman get  [ID] [offset] [type]           # type: b/s/l/v=len
prefman set  [ID] [offset] [type] [value]
prefman addr/load_file/save_file ...
ID: 0=system, 1=application, 2=line, 3=system_rw
```

本地 NX300 `libprefman.so` 字符串也确认存在 `pref_get_long/pref_set_long/pref_create_shm/pref_lock_sync/...` 以及 `APPPREF_*`/`SYSPREF_*`/`LINEPREF_*`/`SYSRWPREF_*` 名称表，且 `APPPREF_*` 的字段名/顺序与 `notes/NX2000/PlatformDocs.txt:101-495` 的 NX2000 `prefman info 1` dump 一致（前 24 项一致对应 0x08…0x64；我们 `nx300m-mod/mod/deployment/manual_lens_release.sh` 也在 NX300M 上用 `prefman get/set 1 0x30c l` 对应 `APPPREF_B_ENABLE_NO_LENS_RELEASE`，与 NX2000 表 `0x30c` 吻合）。
⇒ **NX300 的 application 偏好布局与 NX2000 同一套（APPID=1）**；`NX300.pde:8-17` 用的就是这套。

### 3.4 NX300.pde 里的关键偏移（`MultiNX/NX300.pde:8-17`）

| 常量 | 偏移 | 含义/用途 | MultiNX 是否写 |
|---|---|---|---|
| `APPID` | `1` | application 偏好块 | — |
| `APPPREF_FNO_INDEX` | `0x00000008` | 光圈索引（编码 Av×16） | ✅ `prefman set 1 0x08 l` |
| `APPPREF_SHUTTER_SPEED_INDEX` | `0x00000010` | 快门索引（编码 Tv×16） | ✅ `prefman set 1 0x10 l` |
| `APPPREF_EVC` | `0x00000018` | EV 补偿（19 档索引） | ❌ 只 `get`，不 `set` |
| `APPPREF_ISO_PAS` | `0x00000064` | 静态照片 ISO（整档索引） | ✅ `prefman set 1 0x64 l` |
| `APPPREF_VAR_EVC` | `0x00000448` | 未使用 | ❌ |
| `APPPREF_IFN_EV` | `0x00000248` | 未使用 | ❌ |
| `APPPREF_B_DISABLE_MOVIE_REC_LIMIT` | `0x00000308` | 未使用 | ❌ |
| `APPPREF_B_ENABLE_NO_LENS_RELEASE` | `0x0000030c` | 未使用 | ❌ |
| `SYSRWPREF_SHUTTER_COUNT`（ID=3） | `0x00000008` | 快门计数读取 | 只读 |

### 3.5 参数编码表（`NX300.pde:24-51`、`Camera.pde:43-48`）

- **光圈 `FN_VALUE`（Av×16）**：
  `{41,48,53,58,64,69,75,80,85,91,96,101,107,112,117,123,128,133,139,144}` 对应 `F2.4,F2.8,F3.2,F3.5,F4.0,F4.5,F5.0,F5.6,F6.3,F7.1,F8.0,F9.0,F10,F11,F13,F14,F16,F18,F20,F22`。
  （注：NX300 用 `F3.5=58`，NX500 用 59，这是 commit `6122385` 里特意校正的差异之一。）
- **快门 `SHUTTER_VALUE`（Tv×16）**：`-80(Bulb/30"), -75(25"), …, 0(1"), 5(0.8"), 11(0.6"), 16(0.5"), 21(0.4"), 27(0.3"), 32(1/4), 37(1/5), 43(1/6), 48(1/8), 53(1/10), 59(1/13), 64(1/15), 69(1/20), 75(1/25), 80(1/30), 85(1/40), 91(1/50), 96(1/60), 101(1/80), 107(1/100), 112(1/125), 117(1/160), 123(1/200), 128(1/250), 133(1/320), 139(1/400), 144(1/500), 149(1/640), 155(1/800), 160(1/1000), 165(1/1250), 171(1/1600), 176(1/2000), 181(1/2500), 187(1/3200), 192(1/4000), 197(1/5000), 202(1/6000)`。
- **ISO `isoId`**：`ISO_PAS` 写整档索引，0=AUTO,1=100,2=200,3=400,4=800,5=1600,6=3200,7=6400,8=12800,9=25600（`Camera.pde:45`；`isoName3` 定义了 1/3 档表但代码未使用）。
- **EV `EV_NAME`（只读显示）**：19 个值 `-3.0,-2.6,-2.3,-2.0,-1.6,-1.3,-1.0,-0.6,-0.3,0.0,+0.3,+0.6,+1.0,+1.3,+1.6,+2.0,+2.3,+2.6,+3.0`，即 0x18 读到的是 0..18 的档位索引（9=0.0，推断，未见写入验证）。

> **与我们逆向结果的强一致性**：我们 `remote/docs/nx300-params-reverse-engineering.md:28-34` 实测 `di-camera-app` 内存：`0x4df5b8`=Tv×16（1/8→48，1/500→144）、`0x4df5e4`=Av×16（F8→96，F5.6→80）、`0x4df5e2`=光圈×10（80→56）、`0x5c3890`=ISO（800→3200）。MultiNX 的 prefman 编码正是同一套 APEX×16/ISO 整档索引；说明 prefman DB 与相机内部曝光字段同语义，只是位于“持久/偏好层”。

### 3.6 远程调参实际调用链

**读取**（`Camera.pde:509-519`，所有 NX 通用）：

```java
void getCameraFnShutterEvISO() {
  client.write(
    "prefman get " + appId + " " + appFnoIndex + " l" +
    ";prefman get " + appId + " " + appShutterSpeedIndex + " l" +
    ";prefman get " + appId + " " + appIsoPas + " l" +
    ";prefman get " + appId + " " + appEvc + " l" +
    "\n");
}
```

`Camera.pde:285-307` 解析 4 段 `memory:` 返回值，依次作为 `fn / shutterSpeed / iso / ev` 显示在 UI（`Input.pde:546-554`）。连接建立后立即读一次（`MultiNX.pde:334`）。

**设置**（`Camera.pde:543-561`，核心）：

```java
void setCameraFnShutterISO(int fnId, int shutterId, int isoId) {
  this.shutterSpeed = shutterValue[shutterId];
  this.fn = fnValue[fnId];
  this.iso = isoId;
  client.write(
    "prefman set "+ appId + " " + appFnoIndex + " l " + this.fn +
    ";prefman set "+ appId + " " + appShutterSpeedIndex + " l " + this.shutterSpeed +
    ";prefman set "+ appId + " " + appIsoPas + " l " + iso +
    ";st key mode "+ cameraModes[SMART_MODE]+
    ";sleep 1"+
    ";st key mode "+ cameraModes[MANUAL_MODE]+
    "\n");
}
```

即：先逐个 `prefman set` 三个字段（内存偏好库），再 `st key mode smart; sleep 1; st key mode m` 切一次模式再切回 M —— **依赖模式切换让 `di-camera-app` 重新从偏好库加载设置**。注意：`prefman save 1` 从未被调用（`Camera.pde:621-624` 定义了 `save()` 但全工程无调用点），所以**只改内存中的偏好共享内存，不写 MTD/Flash**；重启或重新加载后恢复。

触发入口（`Input.pde:572-585`）：在 Fn 参数表 UI 确认后，对每台已连接相机执行：
```
camera[i].focusRelease();
camera[i].updateFn();
camera[i].updateSs();
...
camera[i].setCameraFnShutterISO(camera[i].getFnId(), camera[i].getSsId(), isoId);
if (count != 0) camera[i].updateIso();
```
其中：
- `NX300.pde:126-149` `updateFn()`：`st key push ev; (st key jog cw/ccw)×count; st key release ev`（用 EV 按住 + 拨轮改 Fn 项）；
- `NX300.pde:151-172` `updateSs()`：`st key jog cw/ccw` 若干次（拨轮改快门）；
- `NX300.pde:174-178` `updateIso()`：`st key click down;sleep 1;st key click ok`；
- 这三者像是 NX2000 时代“按键拨轮调 Fn”的遗留（`NX2000.pde` 同样有，但 `updateSs/updateIso` 是空实现），对 NX300 是否稳定/是否必需未知（README 说 NX300 实现不完整）；真正的值设置是 `setCameraFnShutterISO` 的 prefman set + mode bounce。
- `NX300.pde:93-100` 的 `setFnUpdate()`（同样的 mode bounce）被注释掉，但父类 `RCamera.setCameraFnShutterISO` 里的 mode bounce 未注释、对所有相机生效。
- 其他按键能力：`Camera.pde:386-500` 提供 `st key push/release s1|s2`（半按/快门）、`st key click rec/menu/fn/pb/ok/left/right/up/down/ev/scene(back)/s1...`、`st key touch click x y`（触摸对焦/返回）、`st key jog cw/ccw`；EV 调节由 `cameraEv()`=`st key click ev` + `jogcw/ccw` 实现（`Camera.pde:455-492`）。

### 3.7 截图 / 预览

- `Camera.pde` / `NX300.pde:110-124`：telnet 发 `screenshot bmp /mnt/mmc/screenshot.bmp`，应用经 HTTP 8080 `http://<ip>/screenshot.bmp` 取回（`Input.pde:234-236`，带 `delay(2000)` 等文件写完）。
- 这是周期性“抓 LCD 画面”，不是实时 live view（README:28；issue #2 作者确认 telnet 下无法启 live view）。`screenshot` 是原厂 `/usr/bin/screenshot`，用法 `bmp/raw/shm [filename]`（`notes/NX2000/PlatformDocs.txt:17-21`，本地 NX300 `/usr/bin/screenshot` 字符串一致）。
- 对我们无用（我们已有 `/dev/mem` NV12 实时流 + UI 叠加，性能远好于 2 秒一张的截图）。

---

## 4. NX300 实机验证/issue 记录证据

| 证据 | 内容 | 说明 |
|---|---|---|
| README:9 | “I have used MultiNX with four NX2000 cameras remotely and twin NX2000, NX300, and NX500 cameras in a stereo camera rig to set camera parameters.” | 作者自称在双 NX300 机架上用它设置过参数 |
| README:18 | “Note: The NX300 and NX500 implementations are not yet complete because not all hardware keys can be controlled remotely.” | NX300 功能不完整（主要缺部分硬件键） |
| README:16, 53 | NX300 用 E-Mail Wi-Fi 接入；SD 卡复制 `sdcard-NX300` 的 `autoexec.sh`+`inetd.conf` | 与我们项目 SD 卡 autoexec 路线一致 |
| README:301 | “The application assumes manual expert mode for its operation, but other modes are possible.” | 默认 M 档使用；Mode 软键可 `st key mode ...` |
| Git `6122385`（2021-06-10 “Fix NX300 issues”） | `NX300.pde`：`APPID 0→1`，偏移从 `0xa338/0xa340/0xa344/0xa388`（NX500 布局）改为 `0x08/0x10/0x18/0x64`，`SYSRWPREF_SHUTTER_COUNT 0x208→0x08`，`jog1_cw→jog cw` 等 | **实机 NX300 校正的直接证据**：确认 NX300 偏好布局是 NX2000 那套 |
| Git `e6ba9ff`（2021-06-11 “fix NX300 bugs”）、`43009cd`（2023-04-16 “NX300 screen fix”）、`9dbe707`（2023-04-16 “keys for NX300, NX500”） | 后续修 NX300 屏幕宽高（SCREEN_WIDTH 800→720 注释实际截图 800）等 | NX300 被持续维护但仅是屏幕/按键细节，未改 prefman 设置机制 |
| 配置文件 | `MultiNX/config/SingleNX300.json`（“One camera test 300 MAC 9E54”）、`TwinNX300.json` | 作者有 NX300 单机/双机配置 |
| GitHub issues (#1, #2) | #1 是 NX30 连接配置文件问题（作者建议先用 NX300 类型试 NX30）；#2 是 Android 14 权限/APK 更新与 NX2000 用户的体验反馈 | **没有 NX300 专属 issue**；#2 里作者明确说“不做相机端 C 代码、只用 telnet”；另一项目 `mewlips/nx-remote-controller-mod` 才是给 NX300/NX500 做 live feed 的 C 代码方案 |
| 固件版本 | 仓库未记录作者 NX300 的固件版本 | **无法确认是否 1.45**；NX300 1.45 是否与作者版本一致需实机验证 |

**离线核实（本地 NX300 1.45 rootfs）**：
- `/usr/bin/st`、`/usr/bin/prefman`、`/usr/bin/screenshot`、`/usr/lib/libslp-shell-command.so`、`/usr/lib/libprefman.so` 均存在（见 §2.1、§3.2、§3.3）。
- `libslp-shell-command.so` 中 `st key mode` 支持 `smart/p/a/s/m/...`、`st key jog` 支持 `cw/ccw`、`st key push/release/click` 支持 `ev/s1/s2/ok/down/...` —— `NX300.pde` 用到的命令在 NX300 1.45 都存在。
- `libprefman.so` 中 APPPREF 名称表与 NX2000 布局一致；`st`/`prefman` 的 `set` 语法与 `PlatformDocs.txt` 记录一致。

---

## 5. 与我们现有 NX300 项目的对照

### 5.1 已有能力（不重复造）

| 能力 | 我们现状 | MultiNX 做法 | 评价 |
|---|---|---|---|
| 启动方式 | SD `autoexec.sh`（`nx300-mod/remote/camera/autoexec.sh`）+ inetd/telnet/ftp + 自建 daemon :80（+ mjpeg_proxy :8081） | SD `autoexec.sh` + inetd/busybox httpd :8080 | 同类；我们已有更可控的 C daemon + HTTP API |
| 按键注入 | `nx-input-injector`（libxdo/XTest keysyms），`/api/v1/input/inject` | `st key ...`（也是 XTest，`libXtst`；带 `jog cw/ccw`、`mode m/smart` 等语义名） | 同源；我们可把 `st key` 的语义命令并入 daemon（用 `system("/usr/bin/st key ...")` 或把语义名映射到 keysym） |
| 读参数 | `process_vm_readv` 读 `di-camera-app` 内存（`/api/v1/params`，ISO/快门/光圈/EV 部分，延迟 ~34ms） | `prefman get 1 0x08/0x10/0x18/0x64 l` | 我们更实时；prefman get 可作交叉校验/补充 EV 读取 |
| 取景 | `/dev/mem` NV12 → libjpeg → mjpeg_proxy（14–38fps）+ UI 叠加 | `screenshot bmp` + HTTP 8080 静态图（约 2s 延迟） | 我们明显更好 |
| 写参数 | **无写接口**（`m-mode-remote-plan.md` 讨论了 A 按键注入/B `process_vm_writev`/C ptrace 三条路线，尚未上机） | **`prefman set 1 0x08/0x10/0x64 l value` + `st key mode smart; sleep 1; st key mode m`** | **这是唯一值得新增借鉴的路线（路线 D）** |

### 5.2 可借鉴项清单（按价值）

#### ★ 可借鉴 1：`prefman set` + mode bounce（路线 D：写相机偏好库）

- 具体实现位置（克隆仓库）：
  - `MultiNX/NX300.pde:8-17`（NX300 偏移/ID）
  - `MultiNX/NX300.pde:24-51`（Av×16、Tv×16 表）
  - `MultiNX/Camera.pde:543-561`（`setCameraFnShutterISO`：3 次 `prefman set` + `st key mode smart;sleep 1;st key mode m`）
  - `MultiNX/Camera.pde:509-519`（读取）
  - `MultiNX/Input.pde:572-585`（确认后调用）
- 最小命令（只举例，**均未在相机执行**）：
  ```sh
  # 读（只读、低风险）
  prefman get 1 0x08 l      # Fno, Av×16
  prefman get 1 0x10 l      # Shutter, Tv×16
  prefman get 1 0x18 l      # EV 档位索引
  prefman get 1 0x64 l      # ISO 整档索引
  # 写（单字段实验时用；不要一起写）
  prefman set 1 0x64 l 5    # ISO=1600（isoId 5）
  prefman set 1 0x10 l 112  # 1/125s（Tv×16）
  prefman set 1 0x08 l 96   # F8.0（Av×16）
  # 触发重新加载（MultiNX 的做法）
  st key mode smart; sleep 1; st key mode m
  ```
- 为什么值得试：
  - 走相机原厂 `prefman`（共享内存 + `pref_lock_sync`），**不是直接写 `di-camera-app` 私有内存**；我们 `m-mode-remote-plan.md` §1.3 担心的“直接写字段跳过 `UI_Set_DB_Value_Capture_Menu` 的 DB 同步”在 prefman 路线上可能被规避（因 `di-camera-app` 的 `UI_Set_DB_Value_Capture_Menu` 写的正是 prefman DB；见 `remote/daemon/status.c:102-104` 已在用 `prefman get`）。
  - 我们已有 `/usr/bin/prefman`、`/usr/bin/st`；现有 `status.c`/`shutter.c` 已演示 daemon 里 `system("/usr/bin/st ...")`/`prefman` 用法，落地成本低。
  - 不需要改/重编现用生产 daemon（已知重编有 JPEG 挂死硬坎）：可以通过独立实验脚本或新实验实例（非生产端口/新文件名）验证，甚至先用 telnet/SSH 手工发命令验证。
- 必须核实的风险/不确定点：
  1. **我们 README 说“prefman 读不到 ISO/快门/白平衡”（`remote/README.md:175`）**，但 MultiNX 文件明确指出用 `prefman get 1 0x08/0x10/0x64/0x18` 读并显示。两者矛盾，需上机先只读验证：prefman 的值是“当前生效值”还是“上次存储偏好”？M 档手动改参数后 `prefman get` 是否即时更新？可能作者读的是偏好（未随拨盘/自动模式更新）但 M 档手动设置时与当前一致；不能想当然。
  2. **mode bounce（smart→m）本身会切模式**：在 M 档下临时进 smart 再回 m，可能触发镜头/AE/设置重算、OSD 闪烁、甚至覆盖/重排部分参数；需先单独验证这个动作本身安全与可逆（`st key mode m` 后是否确实回到 M 档、`/sys/devices/platform/d4keys-polled/mode` 是否仍为 9）。
  3. **是否需要 mode bounce** 未知：也可能 `prefman set` 后相机不立即应用，必须靠 mode bounce 或按下/切换 UI；也可能有其他更轻的触发方式（如只发 `st key mode m`、或触发一次 `st key click ok`/Fn 刷新）。
  4. **只改内存偏好，不持久化**：MultiNX 从不 `prefman save`；我们也不应调用 `prefman save`（避免写 MTD/Flash、避免重启后仍生效不可恢复）。断电/重启后内存偏好从 MTD 重新加载，天然回滚。
  5. **EV 不在 MultiNX 的 prefman 写入范围内**：`0x18` 只读；不要直接照搬 `prefman set 1 0x18 l <idx>`（我们反汇编 `m-mode-remote-plan.md` 已指出 EV 语义/全局 `0x338654` 更复杂）。若要用 `0x18` 写入，必须先做我们 Phase 1 的只读差分确认（M 档手动 ±EV 时 `0x4df5c8/0x338654/0x4df8cc` 与 prefman `0x18` 的对应）。
  6. **NX300 1.45 vs 作者固件版本未知**；README 说 NX300 实现“未完成”。所以优先在**非 M 档? 不，必须在 M 档**按 `m-mode-remote-plan.md` 护栏做单字段小步验证。
  7. **prefman 的 ISO 索引是整档**（0..9），拿不到 1/3 档 ISO（除非 `APPPREF_ISO_PAS_1_3` `0x6c`/`APPPREF_ISO_STEP` `0x220` 另行实验，MultiNX 未实现）；快门/光圈表是 1/3 档步进（Tv/Av×16 的 5/6 增量），精度够用。
  8. 并发/忙时：`di-camera-app` 常占 100% CPU；连续多次 mode bounce 可能慢/卡，需限速与超时。

#### ★ 可借鉴 2：`st key` 语义命令/按键时序

- `st key jog cw/ccw`（NX300 支持）：可用于 M 档 Fn/拨轮调参；
- `st key push ev; st key jog cw/ccw...; st key release ev`：按住 EV 拨轮（改 Fn 项/EV 的一种 UI 手势）；
- `st key click down; sleep 1; st key click ok`：`NX300.pde:174-178` 的 ISO 快捷手势（GUI 上 down 键标注 ISO）；
- `st key click ev`、`st key click ok/left/right/up/down/menu/fn/pb/rec/scene/end`、`st key touch click x y`：我们现有 `keyinput.js`/`input.c` 是 keysym 映射，可参考这些语义名补全/校正（尤其 `st key mode m/smart/p/a/s` 是现成的模式切换命令，可直接 `system("/usr/bin/st key mode ...")`）。
- 注意：NX300 的 `st key` 是 XTest 注入，**并未绕过 X/焦点**；我们现有 `nx-input-injector` 也是 XTest，效果等价；若现有 keysym 注入有时不准，直接用 `/usr/bin/st key`（XTest 原始 keycode）可能更贴近物理按键（例如 mode 键码 0x43..0x4c）。

#### 可借鉴 3（次要）：`prefman get` 作只读交叉源

- `getCameraFnShutterEvISO` 证明 `prefman get 1 0x08/0x10/0x18/0x64 l` 可批量读（一次 telnet 命令用 `;` 串联）。若实测在 M 档返回当前值，可作为 `/api/v1/params` 的补充（尤其我们目前 EV 未在 `/api/v1/params` 输出，而 `0x18` 可能给出 0..18 的 EV 档位索引）。
- 但注意它是偏好层，不一定实时反映自动模式/拨盘变化，需与 `process_vm_readv` 的结果对照后再决定是否采用。

#### 不可借鉴/无需借鉴

- RVF/7676/7679、UPnP、原厂 8080 API：本项目完全没用到，不能提供新协议细节。
- 截图方案（`screenshot bmp` + HTTP）：我们已有实时流和 OSD，不需要。
- telnet root bash / ftp 模型：我们已有自己的 daemon + HTTP API；不必引入 root telnet 常驻（安全风险高，作者 README 也警告）。
- NX500 的偏好偏移（`APPID=0`、`0xa338/0xa340/0xa344/0xa388`）**不适用于 NX300**（作者在 `6122385` 中把 NX300 从这套改掉，正是证据）。
- NX500 的 `st key wheel/drive/jog1_cw/custom1` 等命令 NX300 不支持（libslp-shell-command.so 里没有）。

---

## 6. 最小验证计划（仅离线计划，**不上机**；供后续执行）

原则：先只读、再单字段；绝不 `prefman save`；不改生产 daemon；每步有回读/实拍校验与回滚；只在 M 档（先读 `/sys/devices/platform/d4keys-polled/mode` == 9）。

### Phase 0（只读，零风险）：验证 NX300 1.45 的 prefman 现状

1. 确认相机转盘 M：`cat /sys/devices/platform/d4keys-polled/mode` 期望 `9`；`GET /api/v1/camera/status` `"mode":"M"`。
2. 通过现有 telnet/SSH（或任何只读 shell）执行只读命令（**不写任何东西**）：
   ```sh
   prefman get 1 0x08 l
   prefman get 1 0x10 l
   prefman get 1 0x18 l
   prefman get 1 0x64 l
   ```
   与 `GET /api/v1/params`（`iso/shutter_num/shutter_den/tv16/av16`）对照，解码：
   - `0x10` 是否等于 `tv16`（例如 1/8 → 48、1/500 → 144）
   - `0x08` 是否等于 `av16`（F8 → 96、F5.6 → 80）
   - `0x64` 是否等于整档 ISO 索引（800→4、3200→6，需先确认 `isoName` 映射）
   - `0x18` 是否随 EV 显示变化（0.0→9？±3 EV→0/18？）
3. 人工在相机 M 档依次改 ISO（800→3200）、快门（1/8→1/500）、光圈（F8→F5.6）、EV（0→+1）各一次，每改一次重跑上面 4 条只读命令，记录是否**即时变化**、值编码是否和 MultiNX 表一致。
   - 判定：若 M 档下 4 个偏移都实时对应当前参数、编码一致 ⇒ prefman 路线可行；若只反映“偏好/不随手动变化” ⇒ 只能用于写入+触发，不可当实时读数（继续依赖 `/api/v1/params`）。
4. 只读备份：`prefman dump 1 > /mnt/mmc/prefman_app_backup.hex`（或本地保存），便于对照；不要 `prefman save`。

### Phase 1（单独验证 mode bounce 本身）

1. 在 M 档、空闲（不录像/不拍）时，确认 `GET /api/v1/params` / `camera/status` / 实时流正常。
2. 仅发 mode bounce（不 prefman set）：
   ```sh
   st key mode smart; sleep 1; st key mode m
   ```
   （或经现有注入器发 `F6`/`F10` 对应 keysym，二选一，先查 `input.c` 映射；直接 `st key` 更确定）
3. 立即检查：`/sys/devices/platform/d4keys-polled/mode` 是否仍为 9、`/api/v1/camera/status` `mode` 是否 M、`/api/v1/params` 是否保持/合理、实时流与 OSD 是否恢复、相机是否卡死/重启；观察是否出现模式切换动画/设置被重置（若被重置则说明 bounce 有副作用，需评估是否可接受或换更轻触发）。
4. 若 mode bounce 本身不安全或回不到 M，停止该路线（可改试“只 `st key mode m`”或按键 UI 刷新，但需另行验证）。

### Phase 2（单字段 prefman set，先 ISO / 快门 / 光圈逐个来）

前置：Phase 0 编码确认、Phase 1 mode bounce 安全。按 `m-mode-remote-plan.md` 护栏：实验实例/独立脚本、不碰生产 daemon、不 `prefman save`、只改一个字段、记录前后值。

1. **ISO（优先，风险最低）**：
   - 目标：M 档当前 ISO 800（假设索引 4）→ 1600（索引 5）。
   - 只写：`prefman set 1 0x64 l 5`；先不发 mode bounce，等 300–600 ms 读 `GET /api/v1/params`、`/api/v1/fields`、UI 流与 `prefman get 1 0x64 l`：
     - 若已生效（相机自己检测 pref 变化）→ 记录该路径；
     - 若未生效 → 再发 `st key mode smart; sleep 1; st key mode m`，再读 `params`/OSD；确认 `iso` 是否变为 1600 且 OSD 显示 1600。
   - 拍一张测试照，检查 EXIF ISO 是否 1600；若一致 → ISO 路线成立。
2. **快门**：目标 1/8（48）→ 1/125（112）：`prefman set 1 0x10 l 112`（+ 必要时 mode bounce），检查 `/api/v1/params` 的 `shutter_num/den/tv16`、OSD、照片 EXIF 快门。
3. **光圈**：目标 F8.0（96）→ F5.6（80）：`prefman set 1 0x08 l 80`（+ 必要时 mode bounce），检查 `aperture10/av16`、OSD、照片 EXIF 光圈。
4. **组合三字段**（ISO+快门+光圈 一次命令串联，和 MultiNX 一样，+ mode bounce）：确认无互相覆盖、OSD 一致、实拍一致、可逆（再设回原值）。
5. **恢复**：把三字段设回原值（或重启相机让内存偏好从 MTD 重载）；确认恢复原状。全程不调用 `prefman save`。

### Phase 3（EV，谨慎）

- MultiNX 未提供 prefman 写 EV，不要直接照搬。
- 先执行 `m-mode-remote-plan.md` 的 Phase 1 只读差分：M 档手动改 EV，观察 `0x4df5c8 / 0x338654 / 0x4df8cc / prefman 0x18 / prefman 0x448(VAR_EVC)` 哪些变化、编码关系；确认后再决定是否试写 `prefman set 1 0x18 l <idx>`（单字段、同护栏），并优先保留现有按键注入路线（`st key click ev` + `jog cw/ccw`，或 `st key push ev; jog; release ev`）作为低风险备选。

### 风险与护栏（同 `m-mode-remote-plan.md`）

- 仅在 M 档（读 sysfs `9`，不依赖 `status.c` 缓存）且相机空闲、非录像、非回放时操作；每次只改一个字段并立即回读。
- 不调用 `prefman save`/`save_file`（避免写 MTD）；不写不认识的偏移；不并发多次 mode bounce；超时/回读不一致立即停止并恢复（设回原值或重启）。
- 发布用新实验脚本/新文件名/非生产端口，不覆盖生产 daemon `nx-remote-controller-daemon.bak3`；`prefman dump 1` 留底。

---

## 7. 关键引用索引

克隆仓库（`D:\nx300work\third_party\Multi-NX-Camera-Control`）：

- `README.md:3,9,11,16,18,22,26,28,53,75-77,273-303,316-374`
- `sdcard-NX300/autoexec.sh:1-6`、`sdcard-NX300/inetd.conf:1-2`
- `MultiNX/NX300.pde:8-17`（NX300 偏移）、`:24-51`（值表）、`:53-87`（构造/提示符 `nx300:/# `）、`:93-108`（jog/截图）、`:126-178`（updateFn/updateSs/updateIso）
- `MultiNX/NX2000.pde:8-16`（NX2000 偏移，同 NX300 初段）
- `MultiNX/NX500.pde:3-17`（NX500 不同：APPID=0、0xa338 等）
- `MultiNX/Camera.pde:28-48`（端口/模式/ISO）、`:234-245`（prompt 解析）、`:386-500`（`st key` 按键封装）、`:509-519`（`getCameraFnShutterEvISO`）、`:543-561`（`setCameraFnShutterISO`）、`:621-624`（`save()` 定义但未调用）
- `MultiNX/Input.pde:223-237`（截图 HTTP）、`:535-585`（Fn 参数更新/确认）、`:747-788`（`prefman get` 调试键）
- `MultiNX/MultiNX.pde:15-38`（autoexec/inetd 注释）、`:334`（连接后读参数）
- `notes/NX2000/PlatformDocs.txt:17-58`（`screenshot`/`st key` 用法）、`:61-89`（`prefman` 用法）、`:101-495`（`prefman info 1` 表）、`:511-519`（`prefman info 3`）
- `notes/NX500/NX_500_keys.txt:18-55`（NX500 `st key` 用法，对比 NX300 差异）
- `notes/NX2000/prefman_dump_1.txt`（NX2000 app 偏好 dump 样例）
- Git：`6122385`（Fix NX300 issues，NX300 偏移校正）、`e6ba9ff`、`43009cd`、`9dbe707`；issue #1、#2（通过 GitHub 网页获取）

本地 NX300 只读副本（`D:\nx300work\camroot`）：

- `/usr/bin/st`（ELF32 ARM，4284B，依赖 `libslp-shell-command.so`）
- `/usr/lib/libslp-shell-command.so`（含 `st key` 用法、key/mode 名称表、`libXtst.so.6`、`XOpenDisplay`、`d4keys-polled/1shot`）
- `/usr/bin/prefman`（16480B，依赖 `libprefman.so`）、`/usr/lib/libprefman.so`（`pref_get_*/pref_set_*/pref_create_shm/pref_lock_sync`、`APPPREF_*` 表）
- `/usr/bin/screenshot`（7892B）、`/usr/bin/prefman.sh`

我们已有资料：

- `D:\nx300work\out\wifi-remote-analysis.md:3-6,314-317,358-365`（RVF 7676/7679、只读/注入边界）
- `D:\nx300work\out\m-mode-remote-plan.md:11-22,43-67,71-88,102-128,138-147`（A/B/C 三路线、已验证地址、内存写入风险）
- `D:\nx300work\nx300-mod\remote\README.md:7-16,32-42,173-177`
- `D:\nx300work\nx300-mod\remote\daemon\status.c:102-104`（已有 `prefman get 0 0x330/0xa360`）
- `D:\nx300work\nx300-mod\remote\daemon\shutter.c:6-14`（已有 `system("/usr/bin/st cap ...")`）
- `D:\nx300work\nx300-mod\remote\daemon\input.c:18-63,151-175`（现有按键注入/mode 缓存）
- `D:\nx300work\nx300-mod\remote\docs\nx300-params-reverse-engineering.md:24-58,216-275`、`nx300-field-map.md`
