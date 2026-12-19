# NX300 原厂 Wi-Fi Remote / Remote Viewfinder 取景机制与 M 模式远程可行性调研

> 日期：2026-12-18
> 范围：本地资料 + 相机（192.168.1.142）**只读**检查 + 从相机只读拉取到本地的库/程序离线反汇编。
> 纪律：未改相机设置、未触发 Wi-Fi/Remote 模式、未重启、未写相机文件、未做 git 操作；只做了 `ls/cat/grep/strings/base64` 等只读读取。拉取到本地的文件放在 `D:\nx300work\out\wifi-remote-bin\`。
> 标注约定：**【已确认】** = 本次实机只读/本地二进制反汇编/本地源码直接看到；**【强推断】** = 多条静态证据指向但未实机验证；**【待核实】** = 静态无法确认，需要后续实验。

---

## 0. 一句话结论

1. **原厂 Remote Viewfinder 不是 MJPEG，也不是软件编码**：它是**硬件 MFC H.264 编码 + AVI（RIFF）封装**，以固定档位 **VGA 640×480（高质量，默认）** / **QVGA 320×240（低质量）** 通过内嵌 HTTP 服务器（默认端口 **7679**，路径 `/livestream.avi`、`/qvga_livestream.avi`）推流；UPnP 描述/控制在 **7676**。帧率静态指向 **30 fps**，仍需实测确认。
2. 它之所以“又流畅画质又高”，是因为取景走的是相机自己的 **RVF liveview 路径 → MFC 硬件编码器（`/dev/s5p-mfc`）→ AVI muxer → DLNA/RVF HTTP sink**，CPU 几乎不参与逐帧压缩；客户端用硬件 H.264 解码（NXConnect 的 `StockRvfVideoView` + `RiffVideoReader` 就是这条路）。
3. **原厂 RVF 只能从 Wi-Fi 档进入**：转盘转到 Wi-Fi → `smart-wifi-app` 的“Remote Viewfinder”按钮 → `di-camera-app` 进入 `eUI_MODE_WI_FI_RVF`（模式值 31）。当前相机正常拍摄模式（dial=9）下 **7676/7679 都没有监听**，进程表里也没有 `smart-wifi-app`。
4. **当前没有静态证据表明 RVF 只允许 Auto/Smart、禁止 M 曝光**；唯一找到的明确模式限制是 **3D 模式不可用**（`NW_MSG_NOT_USE_RVF_3D_MODE`）。但原厂 RVF 的 UPnP/HTTP 协议动作里**没有任何快门/光圈/ISO/EV/白平衡/曝光模式设置**，只有快门释放、对焦、变焦、闪光灯、画质/分辨率、触控 AF 等。所以即使内部沿用了某个手动曝光设置，**也无法通过原厂 App 协议远程调 M 参数**。
5. 用户说“我要做到在 M 模式远程”，最合理的目标是：**转盘放在 M 档，同时用网页远程取景/拍摄/调曝光**。这与原厂 RVF 是两条路：
   - 原厂 RVF：**不可行**（它绑定 Wi-Fi 档位和 RVF 专用 UI 状态，且协议无 M 调参）；
   - 我们自己的 daemon（`:80` 读 LCD NV12 → libjpeg，`:8081` mjpeg_proxy）：**取景/快门/屏幕按键注入与转盘模式无关，在 M 档可以继续用**；但 **直接写 ISO/快门/光圈/EV 的接口目前 daemon 没有**（现有的是只读 `/api/v1/params`、`/api/v1/fields`、输入注入、快门），要做“远程调 M 参数”需要新增写入机制（按键注入走相机 UI，或 ptrace/写进程内存）。
6. 原厂这条 7679 流**不能直接塞进现有 `<img>` MJPEG 网页**：格式是 AVI/H.264（浏览器 `<img>` 只能吃 MJPEG/JPEG）；要在 M 模式下拿到它还得让相机进入 RVF 状态，得不偿失。可借的硬件/库是 MFC 硬件编码链路（`libmmfhal` 的 `cHalMfcVideoEncoder` + `/dev/s5p-mfc`、`libmmfcore` 的 `cDlnaWriter`），但它与相机原厂媒体框架耦合、单核/内存极紧、与相机自身 MFC 使用可能冲突，风险高。

---

## 1. 本地资料既有结论（核对后）

读了以下本地文档：

- `D:\nx300work\nx300-mod\remote\docs\mjpeg-viewer.md`、`mjpeg-stream-review.md`、`nx300-params-reverse-engineering.md`、`RESUME.md`、`NEXT.md`、`nx300-field-map.md`
- `D:\nx300work\nx300-mod\docs\legacy\NX300_PORT_ANALYSIS.md`、`HW_CODEC_ANSWER.md`、`HW_CODEC_HANDOFF.md`、`HANDOVER.md`
- `D:\nx300work\nx300-mod\docs\osd-composite.md`、`README.md`
- `D:\nx300work\nx300m-mod\docs\ARCHITECTURE.md`、`REMOTE.md`、`NXCONNECT.md`、`USER_GUIDE.md`
- 本地源码：`D:\nx300work\nx300m-mod\mod\nxconnect\NXConnect\...\net\StockRvfClient.kt`、`StockRvfConnection.kt`、`RiffVideoReader.kt`、`ui\StockRvfVideoView.kt`

既有记录与本轮相机证据的关系：

| 既有记录 | 本轮核对 |
|---|---|
| 原厂 RVF 在 Wi-Fi 遥控模式下有 `http://<ip>:7679/livestream.avi`，AVI + vidsH264，640×480，约 100 ms 延迟（`nx300-params-reverse-engineering.md:692-705, 830-836`） | **已确认**：详见 §3，URL、端口、AVI/H.264、640×480 档位均有二进制/配置证据 |
| 原厂拍照走 `/dev/d4_jpeg`；MFC 是视频用（`HW_CODEC_ANSWER.md:25-28`） | **已确认并补全**：`/dev/s5p-mfc` 存在（10,252，crwxrwxrwx）；原厂 RVF 用的正是 MFC H.264（`cHalMfcVideoEncoder` / `SsbSipMfcEnc*`） |
| H.264 路线曾尝试用 `libs264.so` + `savsenc_h264`，三进程 OOM/重启而放弃（`RESUME.md:57-63`） | **已确认这是软件 NEON 路线**，与原厂 RVF 的 MFC 硬件路线不同；原厂的“顺滑高画质”关键在硬件编码这个我们尚未真正接入的组件 |
| 我们的 MJPEG 代理：266×160 38fps / 400×240 19fps / 800×480 14fps（`mjpeg-viewer.md`、`RESUME.md`） | 这是 CPU 软编 + WiFi 往返优化后的结果，和 RVF 的 640×480 H.264 硬件流不是同一维度 |
| NXConnect 已接入原厂 RVF 实时取景（`NXCONNECT.md:13`） | **已确认**：本地 Kotlin 源码给出了完整协议（见 §3.5） |
| 原厂 RVF 描述端口 7676、流端口 7679 | **已确认**：`/mnt/mmc/config/UPnPConfig.xml` 明确 `HTTPTCPServerPort=7676`、`HTTPStreamingPort=7679`；`libdi-network-dlna-rvf.so` 模板拼出 `http://<ip>:<port>/livestream.avi` |

---

## 2. 相机只读检查记录

使用 `python D:\nx300work\tools\cam.py "只读命令"` 以及一个只读 base64 拉取脚本（`D:\nx300work\out\pull_cam_file.py`，本地新增，未写相机）。

### 2.1 机型/系统/当前状态

- 当前转盘模式节点：`/sys/devices/platform/d4keys-polled/mode` = **9**（正常拍摄模式，不是 Wi-Fi/RVF）。
- 相机进程（遍历 `/proc/[0-9]*/cmdline`）：
  - `/proc/265 /usr/bin/di-camera-app-nx300`
  - `/proc/232 /usr/bin/Xorg :0 ...`
  - `/proc/254 enlightenment`
  - `/proc/362 inetd /mnt/mmc/remote/inetd.conf`
  - `/proc/369 /mnt/mmc/remote/nx-remote-controller-daemon`
  - `/proc/590 ./mjpeg_proxy 8081 3 70 0 80`
  - `/proc/741,/proc/751,/proc/757 /tmp/nx300m-mfw/runtime/bin/nx-remote-controller.arm --listen 0.0.0.0:8781 ...`
  - 另有 `/proc/1054 ./nx-daemon-ui`
  - **没有 `smart-wifi-app`**（Wi-Fi/RVF 才启动）。
- 监听端口（`/proc/net/tcp`，状态 0A=LISTEN）：
  - `224D` = 8781（nx-remote-controller）
  - `0050` = 80（nx-remote-controller-daemon）
  - `1F91` = 8081（mjpeg_proxy）
  - `1F92` = 8082（nx-daemon-ui）
  - `0015` = 21（ftpd），`0017` = 23（telnetd）
  - **不存在 7676（0x1DFC）/ 7679（0x1DFF）** → 正常模式下原厂 RVF HTTP 服务未运行。
- 设备节点：`/dev/s5p-mfc`（10,252）、`/dev/d4_jpeg`（10,111）、`/dev/d4_bma`（10,63）均存在、`crwxrwxrwx`。

### 2.2 相关原厂程序/库/配置（只读列目录/读取）

- 可执行：
  - `/usr/bin/di-camera-app-nx300`（3,217,720 B；`di-camera-app` 是它的软链）
  - `/usr/bin/smart-wifi-app-nx300`（5,428,279 B；`smart-wifi-app` 软链）
- 库：
  - `/usr/lib/libdi-network-dlna-api.so`（305,984 B）
  - `/usr/lib/libdi-network-dlna-rvf.so`（427,292 B）
  - `/usr/lib/libdi-network-dlna-dmsui.so`（520,932 B）
  - `/usr/lib/libdi-network-dlna-stack.so`（1,564,164 B）
  - `/usr/lib/libdi-network-dlna-extlib.so`（314,728 B）
  - `/usr/lib/libdi-network-dlna-autobackup.so`（95,380 B）
  - `/usr/lib/libmmfhal.so.0.0.0`（167,132 B）
  - `/usr/lib/libmmfcore.so.0.0.0`（204,176 B）
  - `/usr/lib/libmmfcamcorder.so.0.0.0`（77,372 B）
  - `/usr/lib/libcapture-fw-slpcam-nx300.so`（4,791,652 B，取景路径）
  - `/usr/lib/libudd.so.3.1`、`/usr/lib/libjpeg.so.8`、`/usr/lib/libs264.so`、`/usr/lib/libOMX.SEC.AVC.Encoder.so*`、`/usr/lib/libsecmfcencapi.so*` 等
- 配置：
  - `/mnt/mmc/config/UPnPConfig.xml`：
    ```xml
    <HTTPTCPServerPort>7676</HTTPTCPServerPort>
    <HTTPUDPServerPort>24234</HTTPUDPServerPort>
    <HTTPMulticastServerPort>1900</HTTPMulticastServerPort>
    <HTTPMulticastEventServerPort>7900</HTTPMulticastEventServerPort>
    <HTTPStreamingPort>7679</HTTPStreamingPort>
    ```
  - `/mnt/mmc/config/RVF/xml/DeviceDescription.xml`、`ConnectionManager_1.xml`、`ContentDirectory_1.xml`（UPnP 描述模板/动作定义）
  - `/mnt/mmc/dlna_web_root/http_stream.ini`：
    `CDSPort=5301`、`HTTPPort=9001`、`StreamDir=DCIM/100PHOTO/`、`StreamingServerPath=./http_ss`（DLNA 通用流配置，非 RVF 的 7679）
  - `/usr/etc/mmfw_camcorder.ini`、`mmfw_camcorder_dev_video_pri.ini`：
    - `H264 = omx_h264enc`
    - `PreviewResolution = ... | 640,480 || 640,480`
    - `FPS = 3,15,24,25,30,50,60,100,120 || 30`
- 通过只读 base64 拉到本地分析的文件（均放在 `D:\nx300work\out\wifi-remote-bin\`）：
  - `libdi-network-dlna-api.so`（305,984 B）、`libdi-network-dlna-rvf.so`（427,292 B）、`libdi-network-dlna-dmsui.so`（520,932 B）、`libdi-network-dlna-stack.so`（1,564,164 B）、`libmmfhal.so.0.0.0`（167,132 B）、`libmmfcore.so.0.0.0`（204,176 B）、`libmmfcamcorder.so.0.0.0`（77,372 B）、`smart-wifi-app-nx300`（5,428,279 B）
  - 本地另有原厂样本 `D:\nx300work\nx300-lut-port\smartfilter-s2\stock\di-camera-app-nx300`（3,217,720 B，与机内同尺寸；以下 di-camera-app 偏移用该文件/内存虚拟地址，file offset = vaddr - 0x8000）。

---

## 3. 原厂 RVF 取景链路（证据）

### 3.1 进程/触发入口（【已确认】）

`di-camera-app-nx300` 符号与反汇编：

- `UI_Wifi_Rvf_DHCP_Client_Connect()` @ **0x1f8e04**（vaddr）：
  - 先 `DlnaSetModelName("...")`（字符串 0x27668c）
  - `bl DlnaRVFStart(0x1f68d4)` → 传入回调 `dispatchRvfEvent`（@ 0x1f68d4）
  - 构造 14 个函数指针表（栈 `fp-0x4c` 起）并 `bl DlnaRVFSet_Control_Function` @ **0x1f8f90**：
    - 包含 `f_shutter` @ 0x1f8a40、`f_mpeg_stream_quality` @ 0x1f8dd0 等（其余 0x1f8140/0x1f8848/0x1f887c/0x1f88a0/0x1f88d4/0x1f89e8/0x1f8a78/0x1f8b04/0x1f8b60/0x1f8b94/0x1f8908/0x1f8978）
  - 构造 4 个函数指针（`fp-0x14` 起）并 `bl DlnaRVFSet_Mpeg_Function` @ **0x1f8fcc**：
    - `f_mpeg_open` @ **0x1f8d48**
    - `f_mpeg_start` @ **0x1f8d64**
    - `f_mpeg_stop` @ **0x1f8d8c**
    - `f_mpeg_close` @ **0x1f8db4**
- `f_mpeg_start()` 反汇编：`mov r0, 0x204; bl responseToUI(0x204,0,0,0)`；`f_mpeg_stop()` 发 0x205；`f_mpeg_stream_quality(int)` 发 0x21f；`f_shutter(SMP_RVF_GPS_INFO,SMP_RVF_GPS_INFO)` 发 0x207。
- 回调：`UI_Wifi_Rvf_CB_Stream_Start` @ 0x1f8fd8 调 `DlnaRVFEvent(1,0)`；`UI_Wifi_Rvf_CB_Stream_Stop` @ 0x1f9074 调 `DlnaRVFEvent(2,0)`。
- RVF 状态与模式：
  - `UI_Change_MMFW_State_By_Rvf(eUI_MODE)` @ 0x1cb57c：若参数 == **0x1f (31)**，则 `UI_Change_Memory_Map_Mode(2)`、`UI_Load_Variable_Current_Mode(31,...)`；否则走普通切模式逻辑。
  - 字符串（di-camera-app）：
    - `curr_mod=%d(RVF:31,STL:32), dual_band=%d(2.4GHz:0,5GHz:1)`
    - `MM_CAMERA_WIFIMODE_RVF`
    - `eUI_MODE_WI_FI_RVF`
    - `NW_MSG_NOT_USE_RVF_3D_MODE`
    - `[UI_WiFi_Rvf_Destruct]cap_cur_state:%d,dial_mode:%d`
    - `[DI <-> RVF : change_mode :%s`
    - `If rvf mode set, Timer_Touch_Lock3a ignore.`
    - `/usr/bin/smart-wifi-app`（`UI_Launch_WiFi_App` @ 0x1d210c 里 `sprintf` 拨盘位置参数后 `bundle_add` + `aul_launch_app`）
  - 中文字符串包（`D:\nx300work\nx300-mod\remote\docs\di-camera-app-nx300.zh_CN.mo`）里 RVF 相关文案只有 3D 限制：“Remote Viewfinder 在 3D 模式不可用。切换到 2D 模式，然后重启 Remote Viewfinder。”，以及“此模式可在智能相机上显示相机图像的预览效果，并允许您拍照。”等，**没有找到“仅 Auto/Smart 可用”或“M 模式不可用”的文案**。

`smart-wifi-app-nx300`（本地拉取副本）：

- 字符串/符号：`CSNetworkAPI::handleRemoteViewfinder(int,int,int)` @ 0xc75364（实际为 0x75364）、`CAPPNetworkHomeState`（`onEnter` @ 0x76fcc，`go_wifi_mode` @ 0x77618，`handleGuiCallbackEvent` @ 0x77478、`GUIViewModeDepth2`（`remote_viewfinder_btn_`、`WIDGET_ITEM_MODE_DEPTH2_REMOTE_VIEWFINDER`、`remote_viewfinder_text_`）@ 0xc4268/0xc47c4/0xc4bd0 等）。
- 字符串：`WIFI_APP_EXIT_RVF`、`eUI_WI_FI_REMOTE_VIEWFINDER`、`WIDGET_ITEM_MODE_DEPTH2_REMOTE_VIEWFINDER`、`remote_viewfinder_btn_`、`rvfapp_downloadflag`、`eUI_CAP_EXPERT_MODE_M`、`WIFI_APP_EXIT_EXPERT`、`expert_m_btn` 等。
- 本地源码 `StockRvfConnection.kt:101` 的失败提示也印证入口：“请在相机选择 Wi-Fi → 遥控取景器，并允许手机连接后重试”。

### 3.2 流媒体库分层（【已确认】）

按 `NEEDED` 与符号：

```
di-camera-app-nx300
  ├─ NEEDED: libdi-network-dlna-api.so、libmmfcamcorder.so、libmmfplayer.so、libcapture-fw-slpcam.so ...
  │    └─ libdi-network-dlna-api.so NEEDED: libdi-network-dlna-rvf.so、...dmsui.so、...stack.so、...extlib.so ...
  │         └─ libdi-network-dlna-rvf.so：UPnP CDS 服务/控制动作 + RVF 状态机
  │         └─ libdi-network-dlna-dmsui.so：RVFStreamingThruGet（HTTP GET 流服务器）
  ├─ libmmfhal.so.0.0.0：cHalMfcVideoEncoder（MFC 硬件编码）、cRvfDlnaSink（SendVideoFrame）
  └─ libmmfcamcorder / libmmfcore：cMmfVideoEncoder、cDlnaWriter（AVI muxer）、iDlnaSink::Create
```

关键证据：

- `libdi-network-dlna-rvf.so`：
  - 字符串（本地副本 file offset）：
    - `<QualityHighUrl>` @ 0x5eed4，`<QualityLowUrl>` @ 0x5eee8，`<Default>high</Default>` @ 0x5eea8，`<Resolutions>` @ 0x5ec28
    - `/livestream.avi` @ 0x5ef04，`/qvga_livestream.avi` @ 0x5ef14
    - `Samsung HTTP Streaming Server`、`HTTPStreamingPort`、`CDSPort`
    - `CE_NAPI...` 不在此库；有 `CDSRVF_Mpegfunc_mpeg_start/stop`、`CDSRVF_Sysfunc_setStreamQuality`、`CDSRVF_Sysfunc_set_resolution`、`CDSRVF_Sysfunc_touchAF`、`CDSRVF_Sysfunc_multiaf`、`CDSRVF_Sysfunc_zoomstart/zoomstop`、`CDSRVF_Sysfunc_setflash`、`CDSRVF_Sysfunc_shot` 等
  - 反汇编 `UPnPCDSRVFGetInformation::get_streamQualityUrl_string(DMSAppString*)` @ 0x4cdc8：
    - 拼接 `"http://"` + 本机 IP + `":"` + `DMSAppGetHTTPStreamingPort()` +
      - `index==0`：高画质 → `/livestream.avi`（字符串 0x5eed0/0x5ef00 等）
      - `index==1`：低画质 → `/qvga_livestream.avi`
  - 反汇编 `UPnPCDSRVFSetQuality::ResponseRequest` / `UPnPCDSRVFAdjustStream::ResponseRequest`：调用 `CDSRVF_Sysfunc_setStreamQuality` / `CDSRVF_Mpegfunc_mpeg_stop` 等（日志字符串在 0x5e854-0x5ea04）。
  - 反汇编 `CDSRVF_Mpegfunc_mpeg_start()` @ 0x50798：
    - `bl RVFStreamingThruGet::resume_streaming`
    - 取全局函数指针表 `[r4+0x1300]`（由 `DlnaRVFSet_Mpeg_Function` 填写）→ `table[0]+4` 调用（di-camera-app 的 `f_mpeg_start`）
  - `CDSRVF_Mpegfunc_mpeg_stop` @ 0x50830 类似，调 `table[0]+8`（`f_mpeg_stop`）。
  - `CDSRVF_Sysfunc_setStreamQuality(int)` @ 0x50904：调 `table[+0]+0x24`（控制函数表里的 `f_mpeg_stream_quality`）。

- `libdi-network-dlna-dmsui.so`：
  - 符号：
    - `RVFStreamingThruGet::HandleHeader(stSMPAppList*)` @ 0x476ec
    - `RVFStreamingThruGet::HandlePayload(...)` @ 0x4854c
    - `RVFStreamingThruGet::start_RVF_streaming()` @ 0x487c0（调 `CDSRVF_Mpegfunc_mpeg_start()`）
    - `RVFStreamingThruGet::stop_RVF_streaming()` @ 0x48848（调 `CDSRVF_Mpegfunc_mpeg_stop()`）
    - `RVFStreamingThruGet::setBufferPtr(void*, long long)` @ 0x485c0（写 `m_ptrFrameBuf` / `m_nFrameBufSize`）
    - `RVFStreamingThruGet::SendResponse(int)` @ 0x4816c
    - `RVFStreamingThruGet::setStreamingQuality(DMSAppString*)` @ 0x4891c
    - `RVFStreamingThruGet::pause_streaming/resume_streaming/setStreamingStop/stopStreaming/stopStreamBufferReady`
  - 字符串（本地副本 file offset）：
    - `/livestream.avi` @ 0x705e0、`/qvga_livestream.avi` @ 0x705f0
    - `VGA` @ 0x70b44、`QVGA` @ 0x70b48
    - `[RVFStreamingThruGet::SendResponse] this is first packet but not a header frame (224 size) so drop this frame` @ 0x70830
    - `[RVFStreamingThruGet::setStreamingQuality]....%s....%d` @ 0x70b50
    - `RVFStreamingThruGet::start_RVF_streaming () CDSRVF_Mpegfunc_mpeg_start () returns FALSE` @ 0x709f8
  - 反汇编 `setStreamingQuality`：将请求 URI 与 `/livestream.avi`（0x705e0）/`/qvga_livestream.avi`（0x705f0）比较，对应 `VGA`（0x70b44）/`QVGA`（0x70b48），再调用 `CDSRVF_Sysfunc_setStreamQuality(1 或 0)`（URI 为 `/livestream.avi` 时传 1）。
  - `HandleHeader` 收到 HTTP GET 后创建该流对象；`SendResponse` 第一次发包要求 **224 字节的 AVI 头帧**，否则丢弃。

- `libmmfhal.so.0.0.0`：
  - 符号：
    - `iDlnaSink::Create()` @ 0x12028 → 内部 `bl 0xd4a8`（跳转表到 `cRvfDlnaSink` 构造）→ 返回 `cRvfDlnaSink`（vtable 0x2f840）
    - `cRvfDlnaSink::Initialize()` @ 0x11f2c：`getenv` 一个字符串（结合 `RVF_AVI_DUMP` 字符串 @ 0x22534，疑似调试用 AVI dump 文件名），打开文件
    - `cRvfDlnaSink::SendVideoFrame(void*, int)` @ 0x11ed8：
      ```
      ldr r0,[r0,0x1c] ; 若有 dump 文件则先写文件
      ...
      mov r0,r5        ; buffer ptr
      mov r1,r4        ; size
      bl DlanRVFStreamBufferReady
      ```
    - `cHalMfcVideoEncoder`：`Initialize(eMmfMode)` @ 0x1e2e4、`Configure(tVideoCodecConfig*, tVideoExtraData*)` @ 0x1dbd8、`Encode(tMmfYuvData*, tVideoStrm*)` @ 0x1d9c4、`Release()` @ 0x1e218
    - `SsbSipMfcEncOpen` @ 0x1ff64、`SsbSipMfcEncInit` @ 0x204b8、`SsbSipMfcEncExe` @ 0x20c24、`SsbSipMfcEncGetOutBuf` @ 0x210c4、`SsbSipMfcEncGetConfig/SetConfig`
  - 字符串：`MFC Encoder`（0x251a0）、`DRIMeIV MFC Encoder`（0x2bba0，实际在 libmmfcore）、`NLC Enabled in MFC Encoding`、`MFC Encode Failed - YUV Addr`、`RVFSink`（0x2256c）、`RVF_AVI_DUMP`（0x22534）
  - 注意 `iVideoEncoder::Create()` @ 0x1cdd8 里 `operator_new(0x60)` 后 `bl 0xd49c`（PLT→`cHalMfcVideoEncoder` 构造 @ 0x1e31c）。

- `libmmfcore.so.0.0.0`：
  - `cDlnaWriter`（AVI muxer，`AVMuxer/cDlnaWriter.cpp`）：
    - 构造 @ 0x12f90：`bl iDlnaSink::Create`，存到 `[this+0x1c]`
    - `SetVideoInfo(tMmfVideoInfo*, void*, int)` @ 0x12d1c：`malloc(0xe0)` = **224 字节**，`memcpy` 一份模板（文件内 224 字节模板，含 `vidsH264`），再把 `tMmfVideoInfo` 的宽/高（+4/+8）写到偏移 `0xb0/0xb4` 和 `0x40/0x44`；若帧率条件满足则把 `[header+0x84]` 设为 `0x1e`（30）
    - `WriteFrame(int streamId, void* data, int size, long long, long long, bool isKey)` @ 0x12c28：
      - 写 8 字节 chunk 头四字节 `'0','0','d','c'`（对于索引 0；`r2` 分支）或带 `00dc` + 数据，`malloc(size+8)` 后 `memcpy`，再调用 `[sink.vtable + 0x10](sink, chunk, size+8)`
    - 字符串（file offset）：`AVI LIST`、`hdrlavih8`、`vidsH264` @ 0x2ba4c、`movi` @ 0x2babc、`Failed to allocate memory for AVI header of 224 bytes` @ 0x2bb28、`DRIMeIV MFC Encoder` @ 0x2bba0
  - `cMmfVideoEncoder`：
    - 构造 @ 0x20d84：`[this+0x80]=0x1e`（30）、`[this+0x78]=4`、`[this+0x7c]=0xE4E1C0`（=15,000,000；疑似默认码率/缓冲参数，未确认单位）
    - `OnStart()` @ 0x204dc：`bl iVideoEncoder::Create`，再调用虚拟 `Initialize`（`0xed18` 返回某个 `eMmfMode`）
    - `Process()` @ 0x20520：从 `[this+0x28]` 的缓冲队列取帧，按 `[this+0x80]` 做 2000/fps 节流，送编码器；`SetParameter` @ 0x2037c 处理 `"video-encoder-bitrate"` / `"image-encoder-quality"` 等参数名（字符串在 libmmfcamcorder 中）
  - 字符串：`vidsH264`、`H264`、`DRIMeIV MFC Encoder`、`AVI LIST`

- `libdi-network-dlna-api.so`：
  - `DlnaRVFSet_Mpeg_Function(param)` @ 0x1a9f4：把传入的 4 个函数指针复制到内部数组（`malloc(0x10)`），供 `CDSRVF_Mpegfunc_*` 调用
  - `DlnaRVFSet_Control_Function(param)` @ 0x1a7c8：复制 14 个控制函数指针
  - `DlnaRVFStart(callback)` @ 0x1a610：`SMPMemAllocMA`/`sem_init`，然后 `bl StartRVFDevice`（rvf 库）
  - `DlanRVFStreamBufferReady(void* buf, long long size)` @ 0x1b5fc：
    - 若暂停/停止状态则返回 1
    - 调 `RVFStreamingThruGet::setBufferPtr(buf, size)`（PLT 到 dmsui）
    - `sem_post(g_RVFsemBufferReady4Read)`、`sem_post(g_RVFsemBufferReadComplete)` 等
  - `DlnaRVFTerminate` @ 0x1ab30、`DlnaRVFEvent(ev, data)` @ 0x1ae7c（事件 switch 到 0x12，含 MPEG_STARTED/STOPED 等）

- `libcapture-fw-slpcam-nx300.so` 字符串（只读 `strings`）：
  - `CAPTURE_NORMAL_RVF`、`CAPTURE_SINGLE_RVF`、`RVF_AREA`、`WIFIMODE_RVF`
  - `[MMG]AllocCB opmode rvf`
  - `CLiveviewCommon::GetRVFEnable`、`CLiveviewPathListLiveview::setLiveviewNormalPathRvf`、`setLiveviewZoomPathRvf`、`setLiveviewMFZoomPathRvf`、`setPathRvf`
  → RVF 有专门的 liveview 路径和缓冲分配回调（`opmode rvf`）。

### 3.3 编码/封装链路（整理，【已确认】各环节；端到端仅静态串联）

```
di-camera-app (Wi-Fi → Remote Viewfinder)
  UI_Wifi_Rvf_DHCP_Client_Connect
    → DlnaRVFStart / DlnaRVFSet_Control_Function / DlnaRVFSet_Mpeg_Function
    → libdi-network-dlna-rvf.so UPnP 服务（7676 描述/控制；GetInfomation 返回 QualityHighUrl/LowUrl）
  HTTP 客户端 GET /livestream.avi → RVFStreamingThruGet::HandleHeader
    → start_RVF_streaming → CDSRVF_Mpegfunc_mpeg_start
       ├─ RVFStreamingThruGet::resume_streaming
       └─ mpeg 回调表[+4] = f_mpeg_start → responseToUI(0x204,...)（di-camera-app 状态机）
  di-camera-app 进入 RVF 取景路径（libcapture：setLiveview*PathRvf / opmode rvf）
    → libmmfcore cMmfVideoEncoder::Process（取 RVF liveview YUV 帧）
    → libmmfhal cHalMfcVideoEncoder::Encode → SsbSipMfcEnc*（/dev/s5p-mfc 硬件 MFC）
    → H.264 码流
    → libmmfcore cDlnaWriter::SetVideoInfo（224 字节 AVI 模板 + vidsH264 / 640×480 或 320×240）
    → cDlnaWriter::WriteFrame（'00dc' chunk + H.264 帧）
    → libmmfhal cRvfDlnaSink::SendVideoFrame → DlanRVFStreamBufferReady
    → libdi-network-dlna-dmsui RVFStreamingThruGet::setBufferPtr → SendResponse
    → HTTP GET 长连接（端口 7679，multipart 不需要；直接 AVI/RIFF 流）
```

### 3.4 端口、URL、分辨率、帧率、格式

| 项 | 值 | 证据/状态 |
|---|---|---|
| UPnP HTTP 服务端口 | **7676** | `/mnt/mmc/config/UPnPConfig.xml` `<HTTPTCPServerPort>7676`；`StockRvfClient.kt:33` `descriptorPort = 7676`、:65 `/smp_2_` |
| 流媒体 HTTP 端口 | **7679** | `/mnt/mmc/config/UPnPConfig.xml` `<HTTPStreamingPort>7679`；`libdi-network-dlna-rvf.so` `DMSAppGetHTTPStreamingPort()` 拼 URL |
| 高画质流 URL | `http://<cam>:7679/livestream.avi` | rvf 库字符串 0x5ef04 / dmsui 0x705e0；dmsui `setStreamingQuality` 比较并记 `VGA` |
| 低画质流 URL | `http://<cam>:7679/qvga_livestream.avi` | rvf 库字符串 0x5ef14 / dmsui 0x705f0；记 `QVGA` |
| 默认画质 | `high` | rvf 库 `<Default>high</Default>` @ 0x5eea8 |
| 高画质分辨率 | **640×480（VGA）** | URL 命名 + `VGA`/`QVGA` 字符串 + `/usr/etc/mmfw_camcorder_dev_video_pri.ini` 默认 `PreviewResolution 640,480`；文档记录 640×480【已确认档位，精确宽高由运行参数定，待实测复核】 |
| 低画质分辨率 | **320×240（QVGA）** | 同上 |
| 编码 | **H.264（AVC）**，硬件 MFC | `libmmfcore` `vidsH264`/`H264`、`cHalMfcVideoEncoder`/`SsbSipMfcEnc*`、`DRIMeIV MFC Encoder`；ini `H264=omx_h264enc`【已确认静态】 |
| 封装 | AVI（RIFF），首帧 224 字节头，后续 `00dc` 数据块 | `cDlnaWriter` 0xE0=224 malloc、模板 `hdrlavih8`/`vidsH264`/`movi`、`WriteFrame` 写 `'0','0','d','c'`；dmsui 日志“first packet but not a header frame (224 size) so drop” |
| HTTP 状态码 | 200 或 206，连续无 Content-Length（零/占位长度） | `StockRvfVideoView.kt:233-235` 注释 “NX cameras use 206 for a continuous stream without a requested Range.”；`RiffVideoReader.kt:8` “zero-length RIFF live response” |
| 帧率 | 静态指向 **30 fps** | `cMmfVideoEncoder` 构造 `[+0x80]=0x1e`；`cDlnaWriter::SetVideoInfo` 对低帧率把 AVI 头字节 0x84 设 0x1e；ini 默认 FPS 30；**精确帧率/码率待实测** |
| 码率 | 默认值存在但未确认实际生效 | `cMmfVideoEncoder` 构造 `[+0x7c]=0xE4E1C0`(15,000,000，疑似上限/默认码率)，运行时可能被参数覆盖；**待实测** |
| 客户端接口 | `SEC_RVF_<id>` UA、`Access-Method: manual`、先 `GET /smp_2_` 等用户在相机上按允许 | `StockRvfClient.kt:33/65/78-80/236-238`、`StockRvfConnection.kt:101` |

### 3.5 原厂 RVF 协议动作（供评估“能否远程调参”）

`libdi-network-dlna-rvf.so` 中实现的 `UPnPAppCDS::__RVF*` / `UPnPCDSRVF*` 类（`strings`/符号）：

- `GetIP`、`GetInfomation`（返回 `QualityHighUrl`、`QualityLowUrl`、`Resolutions`、Flash 支持、缩放等）
- `SetResolution`、`SetQuality` / `SetStreamQuality`、`AdjustStream`
- `TouchAF`、`SetTouchAFOption`、`MultiAF`、`AFRelease`
- `StartZoom`、`StopZoom`、`Zoom`
- `Shot`、`ShotwithGPS`
- `SetFlash`、`SetLED`
- `HeartBeat`（`StockRvfClient.kt:120`）
- **未见** 快门速度、光圈、ISO、EV、白平衡、测光、曝光模式（P/A/S/M）相关的 UPnP action 或 `CDSRVF_Sysfunc_*` 符号。

**结论（【已确认】协议层面）**：原厂 RVF App 不能远程设置 M 曝光参数（快门/光圈/ISO）；只能触发快门、对焦、变焦、闪光和流质量等。

---

## 4. 与转盘模式 / M 模式的关系

### 4.1 已确认

1. **RVF 是 Wi-Fi 档下的子模式**：
   - `smart-wifi-app` 有 `GUIViewModeDepth2` 的 `remote_viewfinder_btn_` / `WIDGET_ITEM_MODE_DEPTH2_REMOTE_VIEWFINDER`，以及 `WIFI_APP_EXIT_RVF`、`eUI_WI_FI_REMOTE_VIEWFINDER`；
   - `di-camera-app` 有 `eUI_MODE_WI_FI_RVF`（=31）、`MM_CAMERA_WIFIMODE_RVF`、`curr_mod=%d(RVF:31,STL:32)`、`App Pause[ di -> wi-fi app ]`、`--wi-fi app lauching sub mode : %d`、`UI_Launch_WiFi_App`。
   - RVF 开始时，`di-camera-app` 保存/恢复 variables（`UI_Load_Variable_From_Rvf_To_Current_Mode` @ 0x165554，`UI_WiFi_Rvf_Destruct` 日志 `dial_mode`、`UI_WIFI_INFO_PREV_MODE` 字符串），说明进入 Wi-Fi/RVF 前会把当前拍摄模式/参数暂存，退出时恢复。
2. **正常拍摄模式下没有原厂 RVF 服务**：当前 dial=9 时，无 `smart-wifi-app` 进程，`/proc/net/tcp` 无 7676/7679 监听。
3. **唯一明确的模式限制是 3D**：`NW_MSG_NOT_USE_RVF_3D_MODE` + 中文翻译“Remote Viewfinder 在 3D 模式不可用。切换到 2D 模式，然后重启 Remote Viewfinder。”；未发现 Auto/Smart 限定或 M 禁止的字符串/分支。
4. **原厂 RVF 控制接口不能调 M 参数**（见 §3.5）：没有快门/光圈/ISO/EV 设置动作。
5. **我们的 daemon 与转盘模式无关**：它从 `/dev/mem` 的 LCD 视频窗口读 NV12（`liveview.c`），参数从 `di-camera-app` 内存只读（`params.c`：ISO/快门/光圈/白平衡等地址）；输入注入走 X11/XTest（`nx-input-injector`）。因此转盘在 M 档时，现有 `:8081` MJPEG 取景、`:80` 按键注入、快门接口照常工作。
6. **现有 daemon 没有曝光参数写入 API**：`api_server.c` 只提供只读 `/api/v1/params`、`/api/v1/fields`（以及 liveview/osd/input/shutter/led/lcd/gallery 等）；`grep` 没有参数写入/设置端点。要在 M 档远程改快门/光圈/ISO，可选：
   - 走按键注入模拟相机 UI 调参（已有能力，能覆盖 M 档菜单/拨轮；需客户端知道菜单路径和拨盘键码）；
   - 新增写入机制：通过 `process_vm_writev` / ptrace 写 `di-camera-app` 的字段（地址已由实验+反编译确认，如 ISO 0x4df648/64c、快门 0x4df5dc/5de、光圈 0x4df5e2、EV 0x4df5c8 等），或注入进程内 agent（`nx300m-mod` 的曝光 `.so` 逻辑；NX300 上按 `NX300_PORT_ANALYSIS.md §9.4` 必须走 ptrace，`LD_PRELOAD` 不成立）。这属于新增开发，不是原厂 RVF 的现成能力。

### 4.2 无法静态确认 / 待核实

- **RVF 内部究竟用哪个拍摄/曝光模式**：我们只能看到它进入 `eUI_MODE_WI_FI_RVF` + `MM_CAMERA_WIFIMODE_RVF`，以及保存/恢复 `UI_WIFI_INFO_PREV_MODE` / `UI_Load_Variable_From_Rvf_To_Current_Mode`。代码中未找到“RVF 强制切换到 Auto/Smart”或“RVF 沿用进入前 M 模式曝光参数”的直接字符串/常量。
  - 可能的两种行为：(a) 进入 RVF 前如果转盘在 M，它保存了 M 变量，但 RVF 自己的 capture 状态可能强行用 AUTO/SMART/默认参数；(b) RVF 保留进入前的曝光设置（如 M 的快门/光圈/ISO 被带过去）但 App 无法改。
  - 需要后续实验（注意：实验需要动相机模式，超出本次只读边界）：在 M 模式设一组明显不同的快门/光圈/ISO → 转到 Wi-Fi → 遥控取景器（或反向）→ 用我们的 daemon `/api/v1/params`（只读）观察 RVF 模式下 `shutter/aperture/iso` 是否保持/被改写；或抓 `/livestream.avi` 帧观察曝光变化。
- **RVF 实际帧率、码率、延迟**：需要实机进 RVF 后抓流用 ffprobe/ffmpeg 分析（端口 7679），本次未触发模式、未抓流。
- **M 档下 RVF 取景是否能显示**：需按下文“原厂 RVF 与 M 档”实验；静态上原厂 RVF 只能在 Wi-Fi 档进入，不存在“转盘 M + 原厂 RVF 服务”的常规组合。

---

## 5. 可行性评估

### 5.1 原厂这条流能否被我们的网页复用

**结论：不适合直接复用；仅在“相机确实处于 Wi-Fi → Remote Viewfinder 模式”时存在，且不是网页可直接用的 MJPEG。**

- 当前正常拍摄/M 模式：**不能**——7676/7679 未监听，`smart-wifi-app` 未运行，`DlnaRVFStart` 只在 `di-camera-app` 的 Wi-Fi/RVF 状态机里被调用（`UI_Wifi_Rvf_DHCP_Client_Connect` @ 0x1f8e04）。要启动它必须让相机进入 RVF UI 状态（转盘 Wi-Fi + 选择遥控取景器 + 机身允许手机），这本身与“转盘在 M 档”冲突，而且会改变相机状态。
- 即使相机处在 RVF 模式：
  - 流是 `http://<cam>:7679/livestream.avi`（AVI + H.264，VGA/QVGA），**浏览器 `<img>` 不能直接显示**；需要 MSE/WebCodecs（把 AVI 拆成 H.264 Annex-B 送 `VideoDecoder`）或服务端转码/转封装。现有网页是 MJPEG `<img>` + 透明 canvas OSD（见 `osd-composite.md`），要接 RVF 还得重写前端播放器，且 AVI 是长连接（HTTP 206、无 Content-Length）。
  - OSD：原厂 RVF 流通常不带相机屏幕 UI（只有画面；`RVFStreamingThruGet` 有 ScreenNail/LastPic 相关接口，但不是每帧叠加 UI 层的机制），我们的网页还需要自己的 UI 层/OSD 合成。
  - 无法用标准 `<script>`/fetch 直接“借用共享内存”：`RVFStreamingThruGet::setBufferPtr` 等是 `di-camera-app` 进程内静态库调用，不是跨进程共享内存接口；`DlanRVFStreamBufferReady` 是 `libdi-network-dlna-api.so` 导出函数，但必须运行在持有 RVF 状态和回调表的进程里，外部进程调用无法拿到相机 RVF 帧缓冲。
- 把原厂 `di-network-dlna-*` 库直接拉到我们的 daemon 里跑也不现实：它依赖 `DlnaRVFStart/StartRVFDevice`、UPnP 栈（`libdi-network-dlna-stack/dmsui/extlib` 等，合计约 2.8MB 代码与内存）、`di-camera-app` 注册的 14+4 个回调以及 `libmmfhal/libmmfcore`/MFC 编码链；内存只剩 5–9MB 的单核机器扛不住，且会与相机自身占用冲突。

### 5.2 可以借用的现成组件 / 路线

| 组件 | 能做什么 | 限制/风险 |
|---|---|---|
| `/dev/s5p-mfc`（10,252）+ `libsecmfcencapi.so` / `libmmfhal.so`（`cHalMfcVideoEncoder` + `SsbSipMfcEncOpen/Init/Exe/GetOutBuf`） | **原厂 RVF 真正用的硬件 H.264 编码器**；低 CPU、可 640×480@30 级别；设备节点权限 777 存在 | ① 与相机自身 MFC 使用（录像/原厂 RVF）可能冲突，共享/互斥未知；② `libmmfhal` 与 MMF/GStreamer 框架、BSP 配置强耦合，直接在自己的 daemon 里调用需要逆清结构体和缓冲区/DMA 管理；③ 相机内存极紧（5–9MB）；④ 老文档中 `/dev/s5p-mfc` 被标为“视频用，与 JPEG 无关”，尚未做过接入实验（【待核实】） |
| `libmmfcore` 的 `cDlnaWriter`（AVI muxer） | 把 H.264 帧封成 RIFF AVI（224 字节头 + `00dc` chunk） | 只给 RVF 流用；浏览器不支持 AVI 直播，仍需前端 MSE/WebCodecs 或转 fMP4；依赖 `iDlnaSink`、`libmmfosal` 等 |
| `libmmfcore` 的 `cMmfVideoEncoder` | RVF/录像编码调度（含 fps 节流、MFC 调用） | 与 `cMmfCamera`/camcorder 管线耦合，喂入自定义 NV12 需逆清参数与队列 |
| `libs264.so` + `savsenc_h264`（GStreamer 插件） | 已实测可用（打过平台字符串补丁），400×240@40fps，码率低 20 倍 | 需 GStreamer 三进程/十几 MB，曾导致相机反复重启（`RESUME.md:57-63`）；**软件 NEON，不是硬编**；若要用需单进程链接 `libs264`，工作量/风险大 |
| 现有 daemon + `mjpeg_proxy` | 当前唯一生产可用路径：38/19/14 fps MJPEG，CPU 软编，内存紧但稳 | 800×480 只有 14fps，画质/流畅度不如原厂 RVF 的 H.264 640×480 |
| `libdi-network-dlna-rvf.so` 的 UPnP 协议知识（已由本地 NXConnect 源码实现） | 若将来我们需要“原厂 RVF 兼容客户端”，可直接用 `StockRvfClient.kt` + `RiffVideoReader.kt` 的协议（7676 `/smp_2_`、`SEC_RVF_`、SOAP actions、AVI 解析、H264/MJPG） | 仅在相机进入原厂 RVF 模式时有用；不解决 M 模式远程 |

### 5.3 关于“我要做到在 M 模式远程”

分两层回答：

1. **取景 + 快门 + 远程按键（在 M 档）**：
   - **可以**，走我们自己的 daemon/`mjpeg_proxy`，不依赖原厂 RVF。daemon 读 LCD 视频平面（`/dev/mem` 的 800×480 NV12），参数只读 `di-camera-app` 内存（M 档 ISO/快门/光圈地址已有：`0x4df5dc/5de/5e2/5b8/5e4` 等），输入注入走 X11/XTest（`nx-input-injector`），在 M 档下可注入 MENU/Fn/方向键/拨轮/快门等操作相机 UI。
   - 当前局限：现有 `:8081` MJPEG 高分辨率帧率低（800×480 约 14fps，400×240 约 19fps，266×160 约 38fps）；M 档调参目前只能靠“画面 + 注入按键”，没有直接参数设置接口。
2. **像原厂 App 那样，在 M 档下远程调快门/光圈/ISO**：
   - 原厂 RVF 路线：**不可行**（RVF 绑定 Wi-Fi 档；协议没有曝光参数设置动作）。
   - 自研路线：需要新增写入能力：
     - 短期：客户端通过现有按键注入模拟 M 档 UI 调节（可行，无需新相机端机制，但交互是“按相机菜单”，不是直接设值）；
     - 中期：给 daemon 增加写参数接口，例如对 `di-camera-app` 的字段做 `process_vm_writev`（需要相机进程地址稳定与权限验证；已有地址来自只读实验/反编译，但写入的影响/校验/是否触发相机内部状态刷新尚未验证），或者注入 in-process agent（`nx300m-mod` 曝光逻辑；NX300 按 `NX300_PORT_ANALYSIS.md §9.4` 需 ptrace，不能靠 `LD_PRELOAD`）。
   - 若目标是“原厂 RVF 那种高流畅高画质 + M 档调参”，最接近现实的组合是：保持 daemon 取景（或后续自研低分辨率/硬件 H.264 单进程方案），加参数写入；**不建议**把原厂 RVF 栈当作 M 档远程的底座。

---

## 6. 已确认 vs 推测/待核实清单

### 已确认（实机只读或本地二进制/源码直接证据）

- 当前相机（dial=9）未运行 `smart-wifi-app`，无 7676/7679 监听；只监听 80/8081/8082/8781/21/23。
- `/mnt/mmc/config/UPnPConfig.xml`：`HTTPTCPServerPort=7676`、`HTTPStreamingPort=7679`、UDP 24234/1900/7900。
- `libdi-network-dlna-rvf.so`：提供 `/livestream.avi`（高/默认，VGA）和 `/qvga_livestream.avi`（低，QVGA），`<Default>high</Default>`；`GetInfomation` 模板拼 `http://<ip>:<port>/...`；存在 `CDSRVF_Mpegfunc_mpeg_start/stop`、`CDSRVF_Sysfunc_setStreamQuality/set_resolution/touchAF/multiaf/zoom/setflash/shot` 等；无曝光参数 setter 类/符号。
- `libdi-network-dlna-dmsui.so`：`RVFStreamingThruGet`（HTTP GET 流式响应），首包要求 224 字节 AVI 头；`/livestream.avi` 对应 VGA/质量 1，`/qvga_livestream.avi` 对应 QVGA/质量 0；`start_RVF_streaming` 调 `CDSRVF_Mpegfunc_mpeg_start`。
- `libdi-network-dlna-api.so`：`DlnaRVFSet_Mpeg_Function` 注册 4 个相机回调（di-camera-app 的 `f_mpeg_open/start/stop/close`），`DlnaRVFSet_Control_Function` 注册 14 个控制回调（含 `f_shutter`、`f_mpeg_stream_quality`）；`DlanRVFStreamBufferReady` 把编码缓冲交给 `RVFStreamingThruGet::setBufferPtr`。
- `libmmfhal.so`：`cRvfDlnaSink::SendVideoFrame` 直接调 `DlanRVFStreamBufferReady`；`cHalMfcVideoEncoder` + `SsbSipMfcEncOpen/Init/Exe/GetOutBuf` 是硬件 MFC H.264 编码器；`iDlnaSink::Create` / `iVideoEncoder::Create` 工厂。
- `libmmfcore.so`：`cDlnaWriter` 封装 AVI（224 字节模板，`vidsH264`、`hdrlavih8`、`movi`、`00dc` chunk）；`cMmfVideoEncoder` 构造默认 30fps 字段，`OnStart` 创建 `iVideoEncoder`。
- `di-camera-app-nx300`：`UI_Wifi_Rvf_DHCP_Client_Connect` 启动 `DlnaRVFStart` 并注册控制/Mpeg 回调；`f_mpeg_start/stop` 只是发 `responseToUI(0x204/0x205)`；`UI_Change_MMFW_State_By_Rvf` 对 mode==31 走 RVF 变量加载；字符串含 `MM_CAMERA_WIFIMODE_RVF`、`eUI_MODE_WI_FI_RVF`、`NW_MSG_NOT_USE_RVF_3D_MODE`。
- `smart-wifi-app-nx300`：有 `handleRemoteViewfinder`、`GUIViewModeDepth2` 的 `remote_viewfinder_btn_` / `WIDGET_ITEM_MODE_DEPTH2_REMOTE_VIEWFINDER`、`WIFI_APP_EXIT_RVF` 等符号/字符串；`GUIViewModeDepth1::CheckExpertMode` / `expert_m_btn` 等存在（只是 UI 控件显示逻辑，非 RVF 模式限制）。
- 本地 Kotlin 源码（NXConnect）：原厂 RVF 会话协议（7676 `/smp_2_`、`SEC_RVF_` UA、`Access-Method: manual`、HeartBeat、GetInfomation → QualityHighUrl/LowUrl、Shot/TouchAF/MULTIAF、HTTP 206 连续 AVI、`RiffVideoReader` 支持 H264/MJPG、Android MediaCodec 解码 H.264）；`StockRvfConnection` 提示“选择 Wi-Fi → 遥控取景器，并允许手机连接”。
- 现有 daemon 接口：只读 `/api/v1/params`、`/api/v1/fields`，输入注入 `/api/v1/input/inject`，对焦、快门、LED/LCD、liveview/uijpeg/ui_stream；无曝光参数写入端点（`api_server.c` 检索）。
- `/dev/s5p-mfc`（10,252）、`/dev/d4_jpeg`（10,111）、`/dev/d4_bma`（10,63）存在且 777。

### 强推断（静态证据足够强，但未实机在 RVF 模式下验证）

- 原厂 RVF 视频链路是把 RVF liveview YUV 交给 `cMmfVideoEncoder` → `cHalMfcVideoEncoder` → `/dev/s5p-mfc` 编 H.264 → `cDlnaWriter` 写 224B AVI 头与 `00dc` 帧块 → `cRvfDlnaSink` → dmsui HTTP 流。
- 默认画质为高质量 `/livestream.avi`（VGA 640×480）；低画质为 `/qvga_livestream.avi`（QVGA 320×240）。
- 帧率约 30fps（`cMmfVideoEncoder` 默认 `[+0x80]=0x1e`、AVI 头 `0x84=0x1e`、ini 默认 FPS 30）。
- 原厂 RVF 需要机身端确认允许手机（`SEC_RVF_` 配对等待与 `StockRvfConnection.kt:101` 提示；rvf 库中有 401/403 授权拒绝路径注释）。

### 推测/待核实（需要后续实验，或静态无法确认）

1. **RVF 内部实际曝光模式**：转盘在 M 时进入 Wi-Fi/RVF 后，RVF 是否强制 Auto/Smart 或沿用进入前 M 档快门/光圈/ISO —— **无法静态确认，需要后续实验**（用只读 `/api/v1/params` 在 RVF 状态观察参数；注意该实验会改变相机模式，本次未做）。
2. **RVF 真实帧率/码率/延迟**：需在相机进入 RVF 后抓 `http://<ip>:7679/livestream.avi` 用 ffprobe/ffmpeg 验证；当前仅静态指向 30fps、VGA；`cMmfVideoEncoder` 的 `0xE4E1C0`(15,000,000) 是否实际码率未知。
3. **`cMmfVideoEncoder` 与 `cDlnaWriter` 的精确连接方式**：`libmmfcamcorder`/`di-camera-app` 如何把 RVF liveview 帧送进 `cMmfVideoEncoder` 队列、是否复用 camcorder 管线，尚未完全逐指令追完；但最终编码器/封装器/HTTP 出口已确认。
4. **能否在 M 模式下私自启动原厂 RVF HTTP 服务而不切 UI 状态**：静态未发现独立入口；`DlnaRVFStart` 只被 `UI_Wifi_Rvf_DHCP_Client_Connect` 调用，且依赖 `eUI_MODE_WI_FI_RVF` 状态与 capture RVF 路径。若硬注入启动，风险高且可能与现有 daemon/相机 UI 冲突，不建议。
5. **自研 daemon 直接接 MFC 硬件编码（`/dev/s5p-mfc`）**：设备节点存在且权限开放，但 MFC 与相机原厂媒体框架的占用/并发/内存/寄存器配置均未验证；`libmmfhal` 接入成本高；需单独探针实验，勿直接上生产。

---

## 7. 附：本地新增材料与可复现命令

- 本地新增只读拉取脚本：`D:\nx300work\out\pull_cam_file.py`
- 本地保存的相机库/程序副本（只读拉取，未改相机）：
  `D:\nx300work\out\wifi-remote-bin\`
  - `libdi-network-dlna-api.so`、`libdi-network-dlna-rvf.so`、`libdi-network-dlna-dmsui.so`、`libdi-network-dlna-stack.so`
  - `libmmfhal.so.0.0.0`、`libmmfcore.so.0.0.0`、`libmmfcamcorder.so.0.0.0`
  - `smart-wifi-app-nx300`
- 只读检查用到的相机命令（示例）：
  - `ls -la /usr/bin/smart-wifi-app* /usr/lib/libdi-network* /usr/lib/*rvf*`
  - `cat /proc/net/tcp`、`cat /sys/devices/platform/d4keys-polled/mode`
  - `cat /mnt/mmc/config/UPnPConfig.xml`、`cat /mnt/mmc/config/RVF/xml/DeviceDescription.xml`
  - `cat /usr/etc/mmfw_camcorder.ini`、`grep -n ... /usr/etc/mmfw_camcorder_dev_video_pri.ini`
  - `strings /usr/lib/libdi-network-dlna-rvf.so | grep ...`、`strings /usr/bin/di-camera-app-nx300 | grep ...`
- 离线反汇编工具：`C:\Program Files\Rizin\bin\rizin.exe` + 本地 `elftools/capstone`。
