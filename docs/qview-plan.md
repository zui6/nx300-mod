# NX300 1.45 机内 QView（拍后快速预览）带 3D LUT 方案

> 编写日期：2026-12-18
> 范围与纪律：本文只做本地离线分析与方案设计；**未连接相机、未部署、未修改任何仓库文件/系统分区**。文中 ELF 偏移均为本地原厂样本的文件内虚拟偏移（`file offset == vaddr`，运行时地址 = 对应模块加载基址 + 偏移，基址每次开机由 ASLR/加载器决定）。所有地址/符号都来自本地 ELF 的 `.dynsym`、重定位与 capstone 反汇编实测，不编造。

离线核对使用的原厂样本（`D:\nx300work\nx300-lut-port\smartfilter-s2\stock\` 与 `stock\`）：

| 文件 | 大小 | sha256 |
|---|---:|---|
| `libcapture-fw-slpcam-nx300.so`（QView 代码所在库） | 4,791,652 | `c8daff589b585ed72842db24ad1a073e3028ab5a28f82f21f9bf5bea059030f2` |
| `di-camera-app-nx300` | 3,217,720 | `05fe6c9e9bb95160567944fb01354b66f6b8a856f29cf5e2ec1b58d24fbe8f78` |
| `libiq-fw-slpcam.so` | 3,993,368 | `430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76` |
| `libudd.so.3.1` | 1,018,360 | `694fc7e7cf916cd440c0cbe7ebb7613da7019d1c2650907a37b061460775dfba` |

---

## 1. QView 流程与约束总结

### 1.1 已确认的调用链与证据

`D:\nx300work\out\issue-qview-body.md` 给出的主链在本次离线反汇编中得到逐项复核：

| 环节 | 符号 / 文件偏移（`libcapture-fw-slpcam-nx300.so`） | 离线核对结论 |
|---|---|---|
| 创建 QView 路径回调 | `CCallbackCreateQViewPath::onExecute` @ `0x1fc21c` | 确认：`isStillBackEndPath` 分支调用 `CRecipeStill::CreatePathQView(5, shot, param, node, image)`（PLT 调用点 `0x1fc2c8` / `0x1fc308`） |
| 执行 QView 路径回调 | `CCallbackExecuteQViewPath::onExecute` @ `0x1fc31c` | 确认：调用 `CBackEndController::DoQView(shot, ptr)`（`0x1fc36c`） |
| 后端执行 | `CBackEndController::DoQView` @ `0x1b2088` | 确认：取 `getQViewProcessorInstance(-1)`；存在则 `vtable+0xc` 投递，否则 `CBackEndQViewProcessor::SendMessage` @ `0x1b21e0`；`SendMessage` @ `0x1b2eb4` 通过 `msgqueue_send` 异步入队（反汇编可见参数 `0x7e` 与 `8`，具体队列语义待实机确认） |
| 构造 QView recipe | `CRecipeStill::createQViewRecipe` @ `0x22aa60` | 确认见下 |
| 节点 info 清零 | `CRecipeStill::clearNodeInfo` @ `0x22f578` | 确认：清 `[nodeInfo+0]`/`[4]`/`[8]`；`CCapCallback::ClearCallback(nodeInfo+0xb0)`；再清 `+0xa8`、`+0xa0`、`+0xac`、`+0xa4` |
| QView 像素前端触发 | `CFrontEndMsgHandler::doExtraNode` @ `0x179ff4` | 确认：extraNode 的 `pathValue==9` 时走 `setFastQView`（调用点 `0x17a0b0`/`0x17a0d8`）；`pathValue==0x14` 走另一分支 |
| 前端快速预览启动 | `CFrontEndMsgHandler::setFastQView` @ `0x17a244` | 确认：要求 node1 `pathValue==2`；把 node1 的 image 拷到 `qviewData+0`、node0 的 image（`getImage(j)`）拷到 `qviewData+0x90`；`j==0` 时调 `getFastQuickView(qviewData, 9)`，否则 `updateIPCmOutAddr`；随后可选调用 `[this+0x144]` |
| IPCM 快速预览 | `CFrontEndIPCm::getFastQuickView` @ `0x198f64` | 确认：`ipcm_open_user_dd()` → `ipcm_startFastQView_user_dd(qviewData)` |
| IPCM 启动实现 | `ipcm_startFastQView_user_dd` @ `0x19aa68` | 确认：再次 `ipcm_open_user_dd`；`video_address_convert` / `video_format_convert` 生成 `ipcm_ycc_info`；`ipcm_clk_set_rate(0x104)`；按 `[qview+0x120]` 走 `ipcm_start_liveview` 或 `ipcm_start_quickview`；再 `ipcm_set_dma_thread_id` / `ipcm_set_dma_waittime` |
| IPCM 停止 | `CFrontEndEventHandler::extraNodeDone` @ `0x17e844` | 确认：对 `pathValue==9` 的 extraNode 先 `exeDoneImgCallback`，再 `CFrontEndIPCm::stopFastQView()`（`0x17ea18`）→ `ipcm_stopFastQView_user_dd` @ `0x19b278` → `ipcm_stop_quickview` |
| QView 就绪回调 | `CCallbackQViewReady::onExecute` @ `0x1fd80c`（size 908） | 确认见下，属于**同步 done callback** |
| 发布图像 | `CCapturePublisher::Publish(ulong,long,CCapImage*)` @ `0x30148c`（PLT `0x13670c`，GOT 槽 `0x48ed78`） | 确认：遍历订阅者，事件号匹配时通过 `vtable+8` **同步**调用 `(self, event, param, image)` |
| QView 缓冲获取 | `CCallbackQViewBufferGet::onExecute` @ `0x200390` | 确认：`CMemoryManager::GetAddress(8, index, wait=1)` → `setVirtualAddress` → `ConvertVirtual2Physical` → `setAddress` → `setBufferID(8)`；`index` 由 `m_iQviewPos/m_iQviewCnt` 轮转 |
| QView 尺寸设置 | `CRecipeStillSetting::GetQViewImage` @ `0x234208`、`GetQViewDispImage` @ `0x2348b4` | 确认：3:2→`0x2d0×0x1e0`（720×480）；16:9→`0x320×0x1c2`（800×450）；1:1→`0x1e0×0x1e0`（480×480）；其余走 `CalcImageSize(srcImage, dstImage, 720, 480)`（`r3=0x2d0`，栈参 `0x1e0`）。`GWidth=width`、`GHeight=height+4`、`ImageFormat=2`、`AddrType=7`、`YccFormat=2`、`YccPackType=0` |
| QView 输出格式转换 | `video_format_convert` @ `0x19c474`、`GetYccType` @ `0x16bed8` | 确认：`YccFormat==2` 映射到 IPCM ycc type `0`（YCC 4:2:0）；`YccFormat==1` 映射到 `1` |
| 行跨度/平面布局辅助 | `GetAddrFromCapImage` @ `0x15e868` | 确认：非 raw image 的 stride 取 `getGWidth()`；`AddrType==7` 分支里当第三输出地址（`uCAP_ADDR[2]`，即 UV 平面起点）为 0 时回退为 `virt0 + GHeight*stride`，并在 `YccFormat==2` 下色度行偏移按 `rowOffset>>1` 计算（强证据指向 semi-planar YCC420，但精确 UV 偏移/顺序仍需 P1 实测，见 §5） |

`createQViewRecipe`（`0x22aa60`）内部顺序（均来自反汇编）：

1. 第一个 recipe 节点（前端侧缓冲节点）：
   - 先 `clearNodeInfo(nodeInfo)`；
   - `nodeInfo+0` = `0x62`(98，LDC 开) 或 `0x66`(102，LDC 关)；
   - `nodeInfo+4` = `0x11`(17)；`nodeInfo+8` = 1；
   - 拷入一个 `CCapImage` 到 `nodeInfo+0x10`，并把该 image 的 `setAddress(0)` / `setVirtualAddress(0)`；
   - 注册 pre-callback：`IsBurst()` 为真时用 `CCallbackQViewBurstBufferGet`，否则 `CCallbackQViewBufferGet`（`CCapCallback::RegistPreCallback(nodeInfo+0xb0, cb)`）；
   - `CCapIfCorePathCtrl::insertNode(nodeInfo, prev)`。
2. 第二个 recipe 节点（显示/发布节点）：
   - `clearNodeInfo(nodeInfo)`；
   - `nodeInfo+0` = `0x63`(99)；
   - `nodeInfo+4` = `0x38`(56，Burst) 或 `0x31`(49，普通)；
   - `nodeInfo+8` = 1；`GetQViewDispImage(...)` 填充 `nodeInfo+0x10`；
   - 注册 done-callback：`CCallbackQViewReady::GetInstance()`（`RegistDoneCallback`）；
   - `insertNode`。
3. 因此 issue 所述“nodeId 98/102、pathValue 17，nodeId 99、pathValue 49/56”和“clearNodeInfo 清掉 nodeInfo+160/164”都被反汇编直接证实（实际清零范围是 `+0xa0/+0xa4/+0xa8/+0xac`，以及 `+0xb0` 的回调对象）。

`CCallbackQViewReady::onExecute`（`0x1fd80c`）的精确行为：

1. `dst = pathNode->getImage(0)`（空则直接返回）；
2. `srcNode = pathNode->getSrcNode(0)`，`src = srcNode->getImage(0)`（空则返回）；
3. 把 `src` 的缓冲交接给 `dst`：
   - `dst->setAddress(src->getBuffer()->getTopAddress())`
   - `dst->setVirtualAddress(src->getBuffer()->getTopVirtAddress())`
   - `dst->getBuffer()->setBufferID(src->getBuffer()->getBufferId())`
4. 若 `srcNode->getPathValue() == 0x11`（17），执行 `dst->setGHeight(dst->getGHeight() - 4)`；
5. 调 `CCapturePublisher::GetInstance()->Publish(0x02010006, 0, dst)`（`0x1fda4c`，PLT `0x13670c`，GOT 槽 `0x48ed78`，目标函数 `0x30148c`）；
6. Publish 返回后读取 `dst` 的 bufferId：若为 `8` 或 `0x00010006`，则调 `CMemoryManager_Nx::GetInstance()->FreeAddress(bufferId, dst->getBuffer()->getTopVirtAddress())`（`0x1fdb00`）；
7. 最后是 `DebugPrint` 与函数返回。

> 关键时序：**修改 QView 像素必须在 step 5 的 Publish 之前完成**；step 6 的 `FreeAddress` 紧随 Publish 之后，Publish 又是同步回调分发（`0x30148c` 内直接 `blx` 订阅者回调）。因此 QViewReady 内若做耗时处理，必须在 Publish 前做完，且处理期间该 pool-8 缓冲不会被 QViewReady 自己释放，但会延长占用时间；若在 Publish 之后才改像素（例如挂在 done 返回后的位置），既不会影响已发布帧，又有 use-after-free 风险。

### 1.2 约束与边界

1. **同步窗口**：`CCallbackQViewReady::onExecute` 是 done callback，必须同步返回；`Publish` 同步通知订阅者；`FreeAddress` 在 `onExecute` 内、Publish 后立即执行。任何 QView LUT 处理都必须在这条同步链里完成或在更早的生命周期完成。
2. **缓冲所有权**：QView 图像来自 `CMemoryManager` 的 pool 8（`GetAddress(8, index, 1)`）；`CCallbackQViewBufferGet` 负责取地址并设置 image 的物理/虚拟地址与 bufferID=8；`QViewReady` 把源 image 的缓冲地址/ID 拷到目标 image，Publish 后在满足 bufferId `8` 或 `0x00010006` 时 `FreeAddress`。不能替换 image 的 buffer 指针/重新分配，只能就地写 image 指向的像素区，且处理必须在 `FreeAddress` 之前结束。
3. **格式与尺寸**：`YccFormat=2` 对应 YCC 4:2:0（`video_format_convert` 映射为 IPCM ycc type 0），`YccPackType=0`，`AddrType=7`，`ImageFormat=2`；可见高经 `GHeight-4` 修正后为 `height`（720/800/480 × 480/450/480）。issue 与现有 NV12 解码实现（`nxui_live_frame.h`、`Nv12Decoder.kt`）将预览 YCC 描述为 NV12 semi-planar；**UV 平面的精确起始偏移（`base + width*height` 还是按分配时 `GHeight` 计算）与 U/V 字节顺序仍需 P1 实测确认**。
4. **硬件归属**：QView 走的是 **IPCM** 前端/硬件路径（`ipcm_open_user_dd` / `ipcm_start_quickview` / `ipcm_stop_quickview`）。对 `libudd.so.3.1` 的 `.dynsym` 扫描确认其 IPCM 接口只有 `ipcm_ylut / ipcm_chroma_lut / ipcm_tone_lut / ipcm_ycnr_lut / ipcm_edge_lut` 等 1D LUT 接口，**没有 3D LUT 接口**；3D LUT 在 IPCS 侧（`ipcs_3d_lut` @ `libudd+0x955c8`）。因此 QView 阶段无法直接用 IPCM 做硬件 3D LUT。
5. **节点回调现状**：`createQViewRecipe` 通过 `clearNodeInfo` 清掉 `nodeInfo+0xa0/+0xa4/+0xa8/+0xac`，即 QView 节点当前没有配置 path image/user callback。另一方面，执行器本身**确实支持**这些回调：
   - `CCapIfCorePathCtrl::insertNode` @ `0x148f1c` 读取 `nodeInfo+0xa0/+0xa4` 调 `CCapPathNode::setPathImageCallback` @ `0x14a3e8`（存到 `CCapPathNode+0x88/+0x8c`），读取 `nodeInfo+0xa8/+0xac` 调 `setPathUserCallback`（存到 `+0x90/+0x94`），并 `setCapCallback(nodeInfo+0xb0)`；
   - `CCapPathNode::exePreImgCallback` @ `0x154080`：先 `CCapCallback::PreCallback(node+0x58, ...)`，再若 `node+0x88 != 0` 则调用 path image pre callback(image, data, int)；
   - `CCapPathNode::exeDoneImgCallback` @ `0x154134`：先 `CCapCallback::DoneCallback(node+0x58, ...)`（同步分发已注册的 done callback，例如 `CCallbackQViewReady::onExecute`），**之后**才若 `node+0x8c != 0` 调 path image done callback(image, data, int)；
   - `CCapCallback::PreCallback` @ `0x147d6c` 与 `DoneCallback` @ `0x147e34` 都是循环同步调用回调对象 vtable+8（即 `onExecute`）。

   结论：**候选钩子 2（注入 nodeInfo+0xa0/+0xa4）虽然“执行器真的会调用”这一点已确认，但时机不对**：done path callback 在 `QViewReady`（含 Publish 与 FreeAddress）之后才执行，像素已发布甚至缓冲已释放；pre path callback 在节点执行前执行，此时 QViewReady 尚未把 src 缓冲地址拷给 dst（dst 地址/有效高未就绪），不能可靠改写最终显示像素。除非改造/替换 QViewReady 本身，否则不建议走这个钩子。
6. **上游实现现状**：见 §2，上游只有逆向描述，无 QView LUT 实现。
7. **QView 调用频率、线程上下文、Publish 订阅者行为**：静态代码能确认同步分发，但 QViewReady 实际在哪个线程、每张照片触发几次（单张/连拍/回看刷新）、Publish 内订阅者是否只使用当前 image 等仍需 P1 实测（见 §5）。

---

## 2. 上游（`D:\nx300work\nx300m-mod`）是否有 QView LUT 实现/讨论

对 `D:\nx300work\nx300m-mod` 全仓（docs/、mod/、runtime/、tools/、looks/，排除 .git）按 `qview|quickview|quick view|快速预览|回看|拍后|DoQView|createQViewRecipe|SMARTFILTER_LUT_PREVIEW` 搜索，**没有找到任何 QView LUT 的实现、钩子或计划**，只找到逆向架构文档中的描述：

- `docs/ARCHITECTURE.md:113`：反汇编跨 Capture、`libmm-photo.so`、`libsif.so`；后端 QView 与 Still 分流；编码完成与文件保存完成由 `SIFListener` 不同事件通知。
- `docs/ARCHITECTURE.md:117`：流程图 `├─ DoQView：回看画面`。
- `docs/ARCHITECTURE.md:125`：`createQViewRecipe` 与 `IsBurst`——150 ms 等待属于专用 Burst 后续帧；普通 Continuous 另一分支低速档定时门控约 333 ms。
- `docs/ARCHITECTURE.md:126`：`DoQView` 与 `SendMessage`——四个回看槽满后转消息队列，异步入队减少占槽等待，队列满仍可反压。
- `docs/ARCHITECTURE.md:135`：`createQViewRecipe` 条件跳转连到 `CRecipeStillSetting::IsBurst` 的 PLT 项，`CTransferProcess` 只在对应路径且非首帧时睡眠。
- `docs/ARCHITECTURE.md:164`：拍后回到取景仍可能定格；需分开观察编码忙态、节点占用、回调与新 LCD 提交。
- `docs/ARCHITECTURE.md:172`：实体相机仍需独立实机测量 RAW+JPEG 连拍吞吐、拍后回放阻塞与长时间无线取景。

相关的非 QView 实现（只覆盖成片/取景 S2，不能直接用于 QView）：

- `docs/LOOKS.md:11-12`、`docs/ARCHITECTURE.md:95-98`、`docs/LUT_IN_CAMERA_BLEND.md:9-14,37-39`：D4 表 9×9×9、R/G/B 三平面、每平面 729 个 10 位值 + 1 个填充字、小端 16 位、整表 4,380 字节；`table-stock3d.d4lut` 为原厂组合表 `C(x)=L(factory(x))`。
- `mod/metol/lut_blend_cache.h:64-67`：D4 网格顺序 **blue fastest**：`index=(r*9+g)*9+b`。
- `runtime/lut_ram_blob.c`：照片路径的 `CIpcParameterNode::Update` / `ipcs_3d_lut` GOT 钩子，读取 `/var/run/nx300m-lut-selection`（`lut_ram_blob.c:195-250`）、加载并校验 4,380 字节表（`:302-346`）、强度混合（`:439-449`）。
- `runtime/smartfilter_lut_bridge.h:59-61`、`smartfilter_lut_bridge.c:18-21,42-67`：取景 S2 预览使用**直接预览表（绝不使用 `table-stock3d.d4lut`）**，按 `(identity*(100-strength)+value*strength+50)/100` 做强度混合，`identity=coord*1023/8`。
- `runtime/smartfilter_session.inc` / `smartfilter_ram.c` / `smartfilter_ipcs.c`：S2 的 5 个 IPCS 信号量、B2Y Open/Close 租约、capture/stop 排空、每次渲染后 `reset + IQ_IPC_Initialize(0) + IQ_IPC_Process(0)` 恢复等。

补充：NX300 移植仓的 `D:\nx300work\nx300-mod\lut-port\docs\05-photo-lut-working.md:172-184` 把“取景 / 拍照后快速预览不带 LUT”列为已知限制，并把“快速预览”一并归因到 `libcapture-fw-slpcam.so` 的 SmartFilter YCC 链；本次反汇编显示**拍后快速预览（QView）是独立的 IPCM + QView recipe 路径，并不经过 SmartFilter 节点**。该文档引用的上游 `docs/SMARTFILTER_LUT_PREVIEW.md` 在当前本地 `nx300m-mod` 检出中不存在，且内容针对取景 S2，不是 QView 方案。结论：**上游无 QView LUT 先例可复用，需要自行设计**。

---

## 3. 两条路线对比

### 3.1 路线 A：另开 IPCS 会话，在 QView 路径做 YCC→IPCS→YCC

思路：复用 S2 的 YCC→IPCS 3D LUT→YCC 桥（`ADE_Ipcs_Ycc_correct_Param_SET` / `ipcs_3d_lut` / `ipcs_open` / 5 个信号量 / `ipcs_session.c`），在 QViewReady 前对 QView 的 CCapImage 缓冲跑一次 IPCS 操作。

需要额外解决的技术问题：

1. **没有现成的 `ADE_Image`**：S2 的 `nx_sf_ipcs_render`（`smartfilter_ipcs.c:109-138`）处理的是原厂 SmartFilter 节点里的 `ADE_Image`（通过 `ADE_Image` 的 width/height/stride/sampling/address/flush 接口）。QView 只有 `CCapImage`/`CCapBuffer`；若走 IPCS，需要自己构造满足 ADE samtype=0（YCC420）、stride、Y/UV 输入输出地址的 `ADE_Image` 对象，或找到原厂可用的 wrapper/转换函数。仅这一步就需要额外的结构体布局/构造函数逆向，离线无法确认可行性。
2. **IPCS 硬件的共享与租约**：
   - 上游架构明确“取景和成片可能共用 IPCS 硬件”（`docs/ARCHITECTURE.md:89`）；S2 用 `CDDWrapperIPCS_B2Y` 的 5 个信号量（lifecycle + channels 0..3）做互斥，并钩住 `B2Y::Open/Close`（`libcapture` `0x15a1fc/0x15a2a4`）和 `PrepareOperation/FinishOperation`（`:15cfd0/:15d3c0`）。
   - S2 的 `nx_sfr_b2y_open`（`smartfilter_session.inc:131-162`）在 B2Y Open 前 `nx_ips_hold(NX_IPS_CAPTURE)` 并 `nx_ips_drain(750ms)`；`nx_sfr_prepare`（`smartfilter_ram.c:375-410`）递增 `captures` 并等待 `backend_active` 归零；`nx_sfr_finish` 释放并把 `capture_hold_ms` 置为 4000 ms 级别；S2 预览 begin（`smartfilter_ram.c:150-182`）在 `captures`/`control_pause` 存在时直接返回 `NX_SF_BUSY`，帧内 `nx_sf_ipcs_begin` 在 preview 路径只用 `sem_trywait` 非阻塞抢 5 个信号量，抢不到就 passthrough。
   - QView 发生在快门之后的 capture 窗口；此时 B2Y/Resize、Still 编码（JPEG/SRW、Still 3D LUT 的 `CIpcParameterNode::Update`/`ipcs_3d_lut`）可能仍在进行。如果 QView 另开 IPCS 会话而不接入上述 hooks：它会与 B2Y/Resize/Still 直接抢 IPCS 硬件，`trywait` 在关键窗口很容易 BUSY（QView 无 LUT），若改成阻塞等待，则会把 QViewReady 卡住，拖住 Publish/FreeAddress，违反同步窗口约束；若强行绕过租约，则可能破坏 B2Y/Resize/Still 的状态。
   - 如果复用 S2 会话：S2 的 admission 在 capture/settling 窗口会拒绝/延迟，除非给 QView 新增一个“capture 后优先级租约”协议；而且 S2 的渲染后恢复 `nx_sf_ipcs_restore`（`smartfilter_ipcs.c:139-171`）会调用 `reset()` → `IQ_IPC_Initialize(0)` → `IQ_IPC_Process(0)`，代码注释明确写着这会“invalidate Still parameter-node indices”并把新色彩设置经既有 JPEG hook 转发；在 Still 编码/参数更新窗口由 QView 线程触发该恢复，存在与照片 LUT 注入（`lut_ram_blob.c` 的 `Update`/`ipcs_3d_lut`）竞态、导致成片颜色或状态异常的风险。
3. **时序与开销**：
   - 历史实体分段记录（`docs/ARCHITECTURE.md:107`）：取景路径 `ipcs_open` P50 约 11.659 ms（早期冷开，含约 10 ms 上电忙等；会话复用后才低）。QView 是单帧事件，无法摊销冷开/恢复成本。
   - 每次 QView 帧大致需要：抢 5 信号量 + `ipcs_open` + `ADE_Ipcs_param_init` + 切 6 个 ADE switch + 3 次 `ipcs_3d_lut` 上传（4,380 字节表）+ flush 输入 + `ADE_Ipcs_Ycc_correct_Param_SET`（YCC→3D LUT→YCC 分块）+ flush 输出 + `reset` + `IQ_IPC_Initialize/Process` + `ipcs_close` + 释放信号量。数量级在十几到几十毫秒，且必须在 Publish 前同步完成，会拉长 QViewReady 占用 pool 8 缓冲的时间。
   - `DoQView` 只有 4 个回看槽/消息队列；QViewReady 阻塞会形成反压，可能影响快速预览刷新或下一次拍摄时序。
4. **风险汇总**：硬件状态机/信号量/信号量恢复出错可能导致取景花屏、Still 成片异常、相机线程崩溃/看门狗；需要新增 ADE_Image 构造与新的 capture 窗口租约协议；必须实机反复验证 B2Y/Resize/Still/S2 共存；离线无法收敛。

**优点**：如果租约和 ADE 适配都打通，硬件 3D LUT 结果与照片/取景硬件路径一致，速度由硬件决定，可支撑高频 QView 刷新。

**结论**：不作为当前首选；仅在 CPU 方案经 P1 实测证明完全不能满足需求、且能投入实机迭代与硬件租约设计时再评估。

### 3.2 路线 B：CPU 软 3D LUT（推荐）

#### 3.2.1 数据流与算法

对 QView 的 YCC 4:2:0 semi-planar（NV12 布局）帧就地处理，按 2×2 块遍历（每个 2×2 块共享一组 UV）：

1. 读 4 个 Y（`y00,y01,y10,y11`）和 1 组 `U,V`；
2. 每像素做 YCC→RGB（全范围 BT.601，见 `nxui_live_frame.h:60-68` 与 `Nv12Decoder.kt:23-29,109-116` 的整数近似：
   `r = y + (359*cr)>>8`，`g = y - ((88*cb+183*cr)>>8)`，`b = y + (454*cb)>>8`，`cb=u-128, cr=v-128`，clamp 0..255）；
   注意：这是上游当前用于预览 NV12 的参考矩阵，文档也注明“相机精确预览/JPEG 色彩编码仍需校准”，因此 P1 要用真实 QView 像素校验/微调。
3. RGB 归一化到 LUT 网格坐标（`coord=ch*8/255` 或 10-bit 等价），三线性插值读出输出 RGB（0..1023 → 0..255）；
4. RGB→YCC（BT.601 逆矩阵，定点近似），得到每像素 `y'` 与 `cb',cr'`；
5. 写回 4 个 `y'`；每个 2×2 块把 4 个像素的 `cb',cr'` 取平均（减少色度下采样误差；也可只取左上像素以省 12 次加法，但平均质量更稳），写回 2 字节交错 UV（`U,V` 顺序需 P1 确认，见 §5）；
6. 全部在 image 原缓冲就地完成，不新增整帧缓冲、不分配堆内存、不调用 IPCM/IPCS。

驻留表：文件原始 4,380 字节（3 通道 × 730 小端 u16），加载时校验（见 §3.2.3）并重排为适合插值的紧凑结构（例如每节点 32 位打包 `R/G/B` 各 10 位；或三张 `uint16` 平面）。

#### 3.2.2 网格选择（9³ / 17³ / 33³）与内存预算

| 网格 | 节点数 | 打包 RGB（10-10-10，4 B/节点） | 原始 3×u16（含对齐） | 缓存/内存评估 |
|---|---:|---:|---:|---|
| **9×9×9（原生 D4）** | 729 | **2,916 B**（若直接保留原文件布局 4,380 B） | 4,380 B（3×730×2） | 轻松进 L1；与相机硬件 D4 表/现有 `table.d4lut` 完全同网格、同 10-bit 精度；**推荐** |
| 17×17×17 | 4,913 | 19,652 B | 29,478 B | 约 20~29 KB，仍可放 L1/L2 边界（32 KB L1 需与代码/栈共享）；每像素计算量与 9³ 相同、只增加表访问足迹；**若仅从现有 9³ 重采样，三线性函数会被原样重现，不产生新信息**；只有主机端用 `source.cube` 预计算 17³ 并下发才有意义 |
| 33×33×33 | 35,937 | 143,748 B | 215,622 B | 超出 L1，表访问变慢；215 KB 原始表已接近/超过现有 ABI7 blob 上限（262,144 − 现有 S2 155,648 = 106,496 B 余量），需单独 mmap/表区；只有主机端从 33³ `.cube` 预计算并下发才值得；当前不在首个 PoC 范围 |

其他内存：无需整帧副本（就地 2×2 循环，寄存器保存 4 像素中间值）；可选 2~4 KB 行缓冲（若改为按行两遍处理，便于做 UV 平均与 NEON 化）；selection/path/缓存结构约 1 KB；代码与常量约几 KB。**9³/17³ 总计 < 8~10 KB 静态 RAM**，可放入现有 ABI7 blob 余量或独立小 blob；33³ 需单独表存储。

> 结论：推荐 **9³ 原生表 + 三线性插值**。它与相机硬件 D4 网格一致，能直接复用现有 `table.d4lut` 与强度混合规则，内存最小、速度最快、与照片/取景 LUT 语义一致；17³/33³ 只有在后续需要从高分辨率 `.cube` 提升精度并引入主机侧预计算时才考虑。

#### 3.2.3 当前 LUT 表的获取

现有机制（照片路径与 S2 取景都依赖，可直接只读复用）：

- 选择文件：`/var/run/nx300m-lut-selection`，文本格式 `<generation> <绝对表路径> [strength 0-100]`（省略强度默认 100）。解析规则见 `runtime/lut_ram_blob.c:185-250`：
  - 十进制代次/强度，强度 ≤100；
  - 路径必须以 `<root>/looks/` 开头（NX300 现有 root 为 `/mnt/mmc/nx300m-mod`），只允许 `a-z 0-9 / _ - .`，拒绝 `..`；
  - 文件内不允许 NUL；路径+stamp 缓存，selection 与表文件都做 stat 一致性校验。
- 表文件：路径必须指向 `.../table.d4lut` 本身（`lut_ram_blob.c:302-346`）：
  - 大小必须为 **4,380 字节**；3 个通道平面，每平面 730 个小端 `uint16`（前 729 个是 9×9×9 采样，最后一个填充字必须为 0）；所有值 ≤1023；否则整表判无效。
  - 索引 `index = (r*9 + g)*9 + b`（blue fastest，`lut_blend_cache.h:64-67` 与 `smartfilter_lut_bridge.c:18-21` 一致）；`channel=r/g/b` 平面给出该输入 RGB 点对应的输出分量（0..1023）。
  - 强度混合（与 S2 预览一致，`smartfilter_lut_bridge.c:42-67`）：对每个采样先算恒等值 `id = coord*1023/8`（coord 为 r/g/b 下标 0..8），再 `mixed = (id*(100-strength) + value*strength + 50)/100`；strength=0 等同恒等/passthrough。
- 表选择：S2 预览明确“**使用直接预览表（`table.d4lut`），绝不使用 `table-stock3d.d4lut`**”（`smartfilter_lut_bridge.h:59-61`）。QView 作为拍后预览，建议同样读取选择文件指向的 `table.d4lut`，使 QView 与取景 S2 的外观一致；若后续发现用户更在意与成片 JPEG（某些情况下用 `table-stock3d.d4lut` 组合表）逐像素一致，可再评估切换，但需在 P1/P2 验证（见 §5）。
- 缓存策略：QView 回调内不要每次读卡。采用与 `lut_ram_blob.c` 相同的思路：按 selection 文件 stamp + 表文件 stamp 缓存混合后的 9³ 表；首次 QView 时惰性加载（最多一次几 ms 的 SD 读取，之后命中），若 selection 缺失/格式错误/表校验失败则**不修改像素，直接走原流程**。不写 selection 文件、不删除/替换它。

#### 3.2.4 耗时估算（数量级，**均为估算**）

前提假设（待 P1/P2 实测校准）：

- NX300 为 ARMv7 单核约 700 MHz（题目给定；未从本机离线核实具体型号/主频/是否有 NEON）；
- 标量定点 C 代码 `-O2`、无 NEON；表 9³ 或 17³ 可命中 L1/L2；
- 每像素操作：YUV→RGB（约 9 乘 + 12 加/移位 + clamp）、坐标/权重（约 12 指令）、8 次表加载 + 三线性 3 通道（约 21 乘加 + 约 20 加/移位）、RGB→YUV（约 9 乘 + 15 加/移位 + clamp）、Y/UV 读写与循环开销；合计约 120~180 条简单指令/像素。考虑顺序 ARM 核的 load-use 延迟与无超标量，取 150~250 cycles/像素为“优化标量 C”的合理区间。

像素数与估算（700 MHz）：

| 分辨率 | 像素数 | 150 cycles/px | 200 cycles/px | 250 cycles/px |
|---|---:|---:|---:|---:|
| 720×480（3:2） | 345,600 | 74.1 ms | 98.7 ms | 123.4 ms |
| 800×450（16:9） | 360,000 | 77.1 ms | 102.9 ms | 128.6 ms |
| 480×480（1:1） | 230,400 | 49.4 ms | 65.8 ms | 82.3 ms |

其他量级参考：

- 朴素浮点/未优化 C（400~800 cycles/px）：约 **200~400 ms/帧**（720×480），不可接受；
- 良好定点标量 C（本方案基线）：约 **50~125 ms/帧**（3:2 约 75~125 ms/帧）；
- 手写 NEON（若芯片支持且后续需要）：按 40~80 cycles/px 估，约 **20~40 ms/帧**。以上三档均为估算，需 P0 在 PC/ARM 环境测 cycles、P1/P2 在实机测实际耗时。

对 QView 帧率/体验的影响：

- 若普通单张拍摄每次只产生 **1 帧 QViewReady**（符合“拍后快速回看一张”的常见行为，但需 P1 确认）：增加约 **50~125 ms** 的一次性出图延迟，属于可感知但不致命的量级（约 0.1 秒）；QView 显示停留 1/3/5 秒时用户基本能接受。
- 若 QView 实际是连续刷新/连拍多帧：标量方案只能到约 **8~13 fps**（按 75~125 ms/帧），低于 30 fps；此时需要 NEON 优化（约 25~50 fps 估）或重新评估路线 A。P1 必须先测清每张照片/连拍触发 QViewReady 的次数与间隔。

#### 3.2.5 挂载点、同步耗时与 FreeAddress 风险

**推荐挂载点（P2 首选，数据补丁，最小侵入）**：

- QViewReady 内 Publish 调用走 `0x1fda4c` 的 `BL` → PLT `0x13670c` → GOT 槽 `0x48ed78`（`.got`，`SHF_ALLOC|SHF_WRITE`，S2 已在同库补过其他 GOT 槽，方法成熟）。
- 仅把 `libcapture` 基址 + `0x48ed78` 的 GOT 槽改写为 RAM blob 里的包装函数地址（保存原值用于恢复）。进入包装函数时：
  - `r0` = `CCapturePublisher*`，`r1` = 事件 `0x02010006`，`r2` = 0，`r3` = `CCapImage*`（已由 QViewReady 设置好缓冲地址、GHeight-4）；
  - **`lr`** = 调用点下一条指令。经 PLT 跳转不会改写 `lr`，QViewReady 调用点返回地址为 `base + 0x1fda50`；同库另外两个 `Publish(ulong,long,CCapImage*)` 调用点（`0x245574`、`0x245984`，见下面旁注）的 `lr` 分别是 `base+0x245578`、`base+0x245988`。
  - 包装函数先判断 `lr == base + 0x1fda50`：不是则直接尾跳到原 `Publish`（`base+0x30148c`），行为完全不变；是则对 `r3` 指向的 QView image 做校验与 CPU LUT，再尾调/调用原 `Publish`，正常返回到 `0x1fda50` 继续 `ldr r0,[fp,#-0x18]` 等原逻辑。
  - 旁注：`Publish(0x02010006,0,image)` 在 `libcapture` 还有两个调用点（`0x245574`/`0x245984`，位于 BestFace/createViewImage 相关代码），它们同样发事件 `0x02010006`；通过 `lr` 过滤可以确保只在 QViewReady 调用点生效，不会误处理其他路径的图像。

**备选挂载点（文本补丁，仅当 GOT 方案因 RELRO/运行时写保护不可行时）**：

- 直接在 `CCallbackQViewReady::onExecute` 的 `0x1fda4c`/`0x1fda50` 写 8 字节绝对跳转（`ldr pc,[pc,#-4]` + blob 地址）；原字节经本地文件核实为 `0x1fda4c: 0xebfce32e`（`BL 0x13670c`）、`0x1fda50: 0xe51b0018`（`ldr r0,[fp,#-0x18]`），后续指令 `0x1fda54` 开始为原流程。该方案需要临时放开该代码页写权限 + cache flush，并要在 blob 内模拟被覆盖的 `ldr r0,[fp,#-0x18]` 后跳回 `base+0x1fda54`，侵入性高于 GOT 方案。
- 若 blob 映射地址与原调用点距离在 `BL` ±32 MB 内，也可以只改 `0x1fda4c` 一条 4 字节 `BL`；否则用上述 8 字节绝对跳转。P1 可确认 mmap 出来的 blob 与 `libcapture` 基址距离（现有 loader 用 `mmap2(NULL,...)` 由内核选址，不保证在范围内）。

**不推荐的挂载点**：

- `CCallbackQViewReady::onExecute` vtable 槽（`_ZTV19CCallbackQViewReady` @ `0x4896a0`，`onExecute` 指针槽 @ `0x4896b4`，即 vtable+0x14）：若替换整个入口，为了在 Publish 前改像素必须重写原函数前半段的全部逻辑（getImage/getSrcNode、缓冲地址复制、GHeight-4、Publish、FreeAddress 等）；直接调用原函数则 Publishing/FreeAddress 已经做完，改像素来不及。
- `nodeInfo+0xa0/+0xa4` 的 pathImageCallback：机制确认可用（见 §1.2 第 5 条），但 done 回调在 QViewReady 之后执行（Publish/FreeAddress 已完成），pre 回调在缓冲地址/像素就绪前执行，不适合。

**同步耗时与缓冲生命周期**：

- 可行：在 Publish 前对 `r3` image 就地处理，处理完成后返回并调用原 Publish；此时 Publish 订阅者拿到的是已处理像素（Publish 同步分发），且整个处理在 QViewReady 的 `FreeAddress` 之前完成，不触碰已释放内存。
- 代价：pool 8 缓冲从 IPCM 完成到 `FreeAddress` 的占用时间增加约 50~125 ms（估算）；`CCallbackQViewBufferGet` 的 pool 8 有多个槽位轮转，正常单张影响是延迟下一槽位复用/连拍背压，不应导致崩溃；但若长时间/连续 QView 或缓冲槽耗尽，可能造成 QView 背压。必须在 P1 测准 pool 8 槽位数、QView 触发频率与 `FreeAddress` 前后的耗时。
- 风险控制：
  - 全程在回调内**不 malloc/free、不 mmap、不阻塞 IO、不拿锁**；表提前加载并缓存在 blob 内静态区；
  - 进入处理前严格校验：`r3 != NULL`、width/height 为已知偶数范围（如 ≤ 1920×1088）、`imageFormat==2`、`yccFormat==2`、`packType==0`、`addrType==7`、offsetX/Y==0、stride == width、缓冲区虚拟地址非 0；任一不满足直接 passthrough，不写任何字节；
  - 只读写 `width*height*1.5` 范围内的像素；UV 偏移与顺序按 P1 实测结果固定并做边界断言，避免写穿到相邻 pool 槽；
  - 任何异常都 fail-open（保持原图）；日志可写 tmpfs/已有日志通道，但不影响主流程；
  - 若处理失败/崩溃最坏是相机进程异常重启，内存补丁随重启消失，不改系统分区。

#### 3.2.6 结论与推荐

**推荐路线 B（CPU 软 3D LUT，9³ 原生表 + 三线性插值），先做 PoC 验证。**

理由：

1. 完全不碰 IPCS/IPCM 硬件，不与成片 B2Y/Resize、Still LUT、取景 S2 争用信号量，也不需要构造 ADE_Image 或修改 S2 的租约/恢复逻辑，风险面最小；
2. 9³ 表与相机硬件 D4 表/现有 `table.d4lut` 同网格，精度与强度混合语义可直接复用，表和代码内存开销极小（<10 KB），可放入现有 ABI7 blob 余量或独立小 blob；
3. QView 是拍后快速回看，非 30 fps 视频流；标量实现约 50~125 ms/帧的估算延迟对单帧回看可接受的概率高；若 P1 实测帧率不够，再考虑 NEON 优化或路线 A；
4. 挂载点可以做到只改一个 GOT 槽（或 8 字节调用点），fail-open、可随重启恢复，符合“不改系统分区、不碰 autoexec.sh、不动仓库文件”的约束。

---

## 4. 分阶段 PoC 计划

> 边界（三阶段共同遵守）：不改 `/usr` `/etc` `/lib` `/bin` `/boot` 等系统分区；不改/不新增 `autoexec.sh`；不写仓库文件（本方案只产出 `D:\nx300work\out\qview-plan.md`；后续 PoC 代码/日志放在仓库外的工作目录，例如 `D:\nx300work\out\qview-poc\` 或 SD 卡/`/tmp`/`/var/run`）；不连接相机（P0 完全离线）；不 git commit/push。

### P0：离线参考实现与耗时估算（PC）

- **目标**：在 PC 上实现软 3D LUT 参考流程，验证表解析/强度混合/9³ 三线性/17³ 对比/内存与指令估算，形成后续 ARM 实现可直接对照的 golden 输出。
- **改动文件**（均为未来新增，不在仓库内）：`D:\nx300work\out\qview-poc\` 下的参考脚本/小程序（如 `qview_ref.py`、`qview_bench.c`）；输入使用现有 `D:\nx300work\nx300m-mod\looks\nx300-hard-mono\table.d4lut`（4,380 B，已离线校验：大小 4380、值 0..1023、每平面第 730 字为 0、`index=(r*9+g)*9+b` 角点 0/1023 正常），配合合成 NV12 测试图（渐变/色条/灰阶）或已有 `out/` 样本帧；不需要相机。
- **需要的地址/符号**：无（PC 离线）；只依赖已核实的表格式与 BT.601 整数系数。
- **步骤**：
  1. 解析 `table.d4lut`，按 S2 规则做 strength 0/50/100 混合；
  2. 参考实现 YUV(NV12)→RGB→9³ 三线性→RGB→YUV，再实现 17³（由 9³ 重采样）对比，确认 17³ 无额外信息；记录每像素查表/乘加次数与每帧估算 cycles；
  3. 生成 golden 输出与边界用例：无效表、strength=0、非 720×480 分辨率、UV 顺序/U 平面偏移两种假设的差异；
  4. 如条件允许用 ARM 交叉编译 + qemu 或目标核等效环境跑 C 基准，校准 cycles/像素区间（没有也保留公式估算并标注）。
- **风险**：BT.601 只是上游预览参考值，与 QView 真实色彩矩阵可能有偏差；布局假设可能尚未实测；cycles 估算受编译器/NEON/缓存影响大。均通过“标注为估算 + P1 实测校准”处理。
- **成功判据**：
  - 真实 `table.d4lut` 可加载并通过校验；strength=100 时 hard-mono 输出明显单色且与 `source.cube` 目标基本一致；strength=0/空表/非法表输出等同输入；
  - 参考实现给出 720×480 / 800×450 / 480×480 的像素量、表内存（9³≈2.9~4.4 KB、17³≈19.7~29.5 KB、33³≈143.7~215.6 KB）与耗时估表；
  - 形成一页“布局/矩阵假设待 P1 确认项”清单（对应 §5）。

### P1：实机只读探针（确认钩子/符号/回调时机，只读日志）

- **目标**：不改像素、不改 LUT 选择，仅在相机运行时确认 QView 回调、缓冲布局、格式、线程、频率与时序，为 P2 消歧。
- **前置**：相机恢复在线后执行；仍禁止系统分区写入、禁止 autoexec.sh、禁止部署到仓库；所有探针只放在 SD 卡（如 `/mnt/mmc/nx300-mod/qview-probe/`）和 `/tmp`/`/var/run`。
- **改动文件**（未来新增，仓库外）：探针 blob/loader（例如 `out/qview-poc/probe/` 下源码与产物）；不修改现有 `nx300-mod/lut-port` 与 `nx300m-mod` 文件。
- **需要的地址/符号**（均为 `libcapture-fw-slpcam-nx300.so` 文件偏移，运行时需用 `/proc/<pid>/maps` + 文件哈希校验解析基址，不硬编码运行时地址）：
  - GOT 槽 `0x48ed78`（`CCapturePublisher::Publish(ulong,long,CCapImage*)` 的 PLT GOT 槽）、原函数 `0x30148c`、QViewReady 调用点返回地址 `0x1fda50`（或文本补丁点 `0x1fda4c`/`0x1fda50`）；
  - `CCapImage` 方法（通过 ELF 动态符号绑定）：`getWidth`、`getHeight`、`getGWidth`、`getGHeight`、`getOffsetX`、`getOffsetY`、`getImageFormat`、`getYccFormat`、`getYccPackType`、`getBuffer`；`CCapBuffer` 的 `getTopVirtAddress`、`getTopAddress`、`getBufferId`、`getAddressType`（若存在）；
  - 日志与时间：`gettimeofday`/`clock_gettime`（与现有 loader 一致优先用 `gettimeofday`）、`open/write/close/rename`；内存映射/探针初始化复用现有 loader 的 ptrace + mmap2 机制，blob 内只读探测。
- **探针要收集的信息**（每个 QViewReady 一行日志到 `/tmp` 或 SD 的 logs，不写系统文件）：
  1. 调用上下文：TID/comm、进入时间（单调 ms）、`lr` 值、image 指针；
  2. 图像元数据：width/height/GWidth/GHeight/offsetX/offsetY/imageFormat/yccFormat/packType、`getBuffer()->getAddressType()`（能取则取）、bufferId、topVirt地址、topPhys地址；
  3. 布局采样：在 topVirt 地址处只读拷贝少量字节（例如 Y 区头部 32 B、候选 UV 偏移 `base+width*height`、`base+width*GHeight`、`base+width*(height-4)` 等各 32 B）写入日志；确认哪一处出现连续交错的 U/V、UV 顺序（U 在前还是 V 在前）、stride 是否等于 GWidth、有效行数/GHeight 修正的影响；
  4. 时序与频率：同一张照片从 `doExtraNode`/IPCM 到 QViewReady 的间隔（若同时加只读时间戳探针）、QViewReady 进入→Publish 返回耗时、每次拍摄触发 QViewReady 次数、连拍/单拍差异、QViewReady 时 S2 模块是否已加载/是否有 capture 活动（只读查看状态）；
  5. 观察 Publish 前后/FreeAddress 时机（可在只读 wrapper 中记录 Publish 返回后 continue 的时间戳，不改变行为）。
- **风险**：探针 loader 的 ptrace/写 GOT 可能导致相机进程异常重启（最坏拔电池/重启恢复，内存改动消失）；若挂载点/偏移与预期不符，立即停止并只用静态方法复查；探针日志写 SD 时注意频率，避免拖慢回调（只记录有限字节，尽量用 `O_SYNC` 或只在内存汇聚后写，不阻塞 QViewReady 主流程影响时序结论）。
- **成功判据**：
  - 至少 10 次正常拍摄，每次探针日志出现且相机 UI/拍照/回放正常；无系统分区写入痕迹；重启后原厂行为恢复；
  - 确认 QViewReady 实际调用路径与 `lr` 过滤有效；确认 width/height/GWidth/GHeight/format/packType/addrType/bufferId（普通路径应为 720×480 等、bufferId=8；Burst 路径统计 0x00010006 是否出现）；
  - 确认 UV 平面偏移与 U/V 顺序、stride；确认 `Publish` 是否同步消费完像素（可用时间戳/后续态辅助判断）；
  - 记录每张照片 QViewReady 次数与耗时分布，作为 P2 是否采用标量/是否必须 NEON 的依据。

### P2：最小实机实现与回滚

- **目标**：在 P1 确认的钩子和布局上，启用最小 CPU 3D LUT 功能（仅处理 QView），用强视觉差异表（如 `nx300-hard-mono` 黑白）验证可见效果；异常一键回滚（重启/恢复原 GOT）。
- **改动文件**（未来新增，仓库外/后续再考虑是否上游化）：`out/qview-poc/soft/` 下的软 LUT blob 源码、探针/加载器扩展（或独立小 loader）；复用现有 loader 的指纹/准入/ptrace/mmap/日志套路；不修改现有仓库文件。
- **需要的地址/符号**：
  - 挂载：GOT `0x48ed78`（保存原 4 字节、校验未变、写入 blob 包装函数地址；若运行时不可写再改文本补丁 `0x1fda4c`/`0x1fda50`，原字节 `0xebfce32e`/`0xe51b0018`）；
  - `CCapturePublisher::Publish` @ `0x30148c`（尾调原始函数）；QViewReady 返回地址 `0x1fda50` 用于 `lr` 过滤；
  - `CCapImage`/`CCapBuffer` 的必要 getter 符号（同 P1 列表，运行时按动态符号绑定，不硬编码绝对地址）；`libc` 的 `open/read/close/stat`（读取 selection/表）或与现有 blob 相同的内联 syscall 封装；
  - 运行时基址：`/proc/<pid>/maps` 找到的 `libcapture-fw-slpcam-nx300.so` 基址 + 上述偏移；安装前校验该 ELF 文件 sha256 与文中 `c8daff…` 一致。
- **实现要点**：
  1. selection/表加载与缓存（§3.2.3），校验失败 fail-open；
  2. 9³ 表重排为紧凑结构并做强度混合；blob 内静态存储；不在回调内分配；
  3. 包装函数：检查 `lr==base+0x1fda50`；读取 image getter 校验格式/尺寸/地址/偏移；按 P1 确认的 NV12 布局执行 2×2 块 CPU LUT；记录耗时到日志（限流/可选）；调用 `Publish` @base+`0x30148c` 并正常返回；其他调用点直接尾调 `Publish`；
  4. 灰度/彩色/不同宽高比/strength 0/50/100/无效 selection 的用例；先做普通单张 3:2，再 16:9、1:1，最后才看 Burst；先 S2 关闭状态测试，再评估与现有 S2 同时加载（QView 不碰 IPCS，理论可共存，但需实测 loader admission 和内存/钩子不冲突）。
- **回滚方案**：
  - 首选正常关机重启：进程内存中的 GOT/blob 全部恢复原厂；SD 卡上的探针/软 LUT 文件不影响原厂启动（不接 autoexec.sh）；
  - 若 loader 提供 restore/卸载阶段，则恢复保存的原 GOT 字并 `mprotect`/解除映射（沿用现有 S2 加载器 `restore` 约定）；
  - 不手工 `dd` 改 GOT/vtable；不做会持久化到系统分区的操作；测试选择文件前先备份 `/var/run/nx300m-lut-selection` 内容，测试后恢复，避免改变用户当前 LUT 选择。
- **风险**：像素布局假设错误导致花屏/写坏相邻缓冲（P1 已消歧 + 严格边界保护可降低）；耗时超出预期导致 QView 延迟或背压（先小范围单张测试，记录耗时；必要时只处理已知单帧或先降级为 passthrough）；GOT 补丁与现有 S2 加载器冲突（先分开测试，确认保存原值/恢复链）；相机崩溃/看门狗（最坏重启恢复，不写系统分区）。
- **成功判据**：
  - 普通 3:2 单张拍摄后 QView 明显呈现 LUT 效果（hard-mono 为黑白；彩色表颜色方向正确，与 S2 取景/成片观感一致）；
  - 800×450、480×480 同样生效；strength=0 或无效 selection 时与原厂一致；
  - 实机测得每次 QViewReady 处理耗时（目标 ≤150 ms/帧为可接受阈值，最好 ≤125 ms；记录 min/avg/max）；单张拍摄无卡死/崩溃/明显异常，连续 N≥20 张拍摄回放稳定；
  - 成片 JPEG/SRW、正常取景（S2 关闭或共存时）不被破坏；重启后完全恢复原厂行为；
  - 日志确认 Publish/FreeAddress 与处理顺序符合预期。

---

## 5. 待核实清单（明确未核实；不编造地址/符号）

以下项目在当前离线材料中不能确定，必须在 P1/P2 实测或用更多证据确认；在确认前不要写死常量或假设：

1. **运行时基址与映射关系**：`libcapture-fw-slpcam-nx300.so` 在 `di-camera-app` 进程中的实际加载基址、GOT 槽 `0x48ed78` 所在页是否可写（RELRO）、blob mmap 地址与库基址距离是否满足 `BL` ±32 MB（决定用 4 字节/8 字节文本补丁还是 GOT 方案）。
2. **QView 像素内存布局**：
   - UV 平面精确起始偏移：是 `base + GWidth*height`（`GHeight-4` 后）还是按分配时 `GHeight=height+4` 或对齐后的大小计算；
   - 行 stride 是否严格等于 `GWidth`（`GetAddrFromCapImage` 对非 raw 图像取 `getGWidth()`，但仍需实测）；
   - UV 字节顺序是 NV12（U,V 交错，U 在前）还是 NV21（V,U）；UB/UV 在 YCC 4:2:0 下的采样位置/是否 2×2 共用；
   - 缓冲实际可写范围、pool 8 总大小/槽位数、padding 行是否可安全读写（避免写穿相邻槽）。
3. **QView 色彩空间**：IPCM 输出的 YCC 是 full-range BT.601（与上游预览 NV12 解码一致）还是 limited-range/BT.709/其他矩阵；RGB→YCC 的量化/舍入；与 `table.d4lut` 采样点对应关系（0..255 ↔ 0..1023 的映射、clamp 行为）。上游代码自身也注明“精确预览/JPEG 色彩编码仍需校准”（`nxui_live_frame.h:60-61`）。
4. **QViewReady 的线程与时序上下文**：实际执行线程（comm/TID）、QViewReady 内是否持有其他锁/信号量、每张普通照片/连拍/BestFace 触发次数与间隔、Publish 订阅者是否在回调内同步读完像素、QView 显示是否还有后续刷新帧。
5. **FreeAddress 与 pool 8 生命周期**：Publish 返回后 `FreeAddress(8, virt)` 的耗时、pool 8 槽位数与 `m_iQviewCnt` 实际值、连拍时是否会出现多帧同时占用；我们延长处理时间 50~125 ms 是否会造成 QView 槽耗尽/背压或影响下一次拍摄。另需确认 bufferId `0x00010006` 分支（Burst/Edit）的实际触发条件和布局是否与普通 `8` 完全一致。
6. **nodeInfo+0xa0/+0xa4 钩子的精确语义**：虽然已确认 `insertNode` 会把它们分别设为 `CCapPathNode` 的 path image pre/done 回调，且 `exePreImgCallback` 先 PreCallback 后 path pre、`exeDoneImgCallback` 先 DoneCallback 后 path done；但仍需实测：pre 回调被调用时 image 是否已有有效像素/缓冲、done 回调是否确实在 QViewReady 的 FreeAddress 之后；以及 pre 回调能否作为更早处理点（目前判断不推荐）。
7. **QView 内部 IPCM→后端的缓冲交接路径**：`setFastQView`/IPCM 写入的 image（`qviewData+0x90`）与 QView recipe node 98/102/99 的 image 是否为同一个 pool 8 缓冲；`QViewReady` 的 `srcNode->getImage(0)` 与 `dst` 的元数据/GHeight 关系；`GetQViewDispImage` 对 GHeight/offset 的完整修改（离线已看到尺寸/格式设置，但未逐指令确认所有字段）。
8. **表来源与观感一致性**：QView 应使用直接 `table.d4lut`（与 S2 预览一致，推荐）还是 `table-stock3d.d4lut`（当原厂组合表可用、想与成片逐像素一致时）；`/var/run/nx300m-lut-selection` 中是否可能出现 `table-stock3d` 相关路径或缺失文件；strength 混合在 10-bit/8-bit 下的量化误差是否需要和照片路径逐级对齐。
9. **QView 与 S2/capture 的共存**：P2 若与现有 S2 模块同时加载，需确认新 GOT 补丁/loader admission 不与 S2 的 20 个 hook、内存区、恢复流程冲突；当前静态推断 CPU 方案不碰 IPCS 可共存，但未实测。另，若以后评估路线 A，还需实测 QView 期间 B2Y/Resize/Still 编码是否占用 IPCS、S2 `IQ_IPC_Initialize(0)/Process(0)` 恢复对 Still 参数节点的影响，以及 `DoQView` 四个槽与消息队列的实际背压阈值。
10. **性能实测**：SoC 实际主频/是否有 NEON、标量定点 C 的真实 cycles/像素、SDRAM 带宽/缓存表现、编译优化效果；目前 §3.2.4 全部是估算（基于“单核 ~700 MHz、150~250 cycles/px”假设）。需在 P0/P1/P2 用时间戳实测并修正。
11. **上游兼容性/验收问题**：NX300M 1.15 与 NX300 1.45 的 QView 路径是否完全一致（上游仅有逆向架构描述；本地无 NX300M 原厂二进制可复核）；若未来向上游提 PR，需作者确认接口/风格与 QView 钩子是否接受（当前无任何 QView 实现可参考）。

---

### 附：本文新增复核到的关键符号/偏移速查（`libcapture-fw-slpcam-nx300.so`，均为文件偏移）

| 符号/位置 | 偏移 | 用途/备注 |
|---|---:|---|
| `CCallbackQViewReady::onExecute` | `0x1fd80c` | QView done callback；内部 `0x1fda4c` Publish 调用、`0x1fda50` 返回点、`0x1fdb00` FreeAddress 调用 |
| `Publish` 调用点/Publish 函数 | `0x1fda4c` / `0x30148c` | PLT `0x13670c`，GOT 槽 `0x48ed78`；事件 `0x02010006` |
| `CCallbackQViewReady` vtable / onExecute 槽 | `0x4896a0` / `0x4896b4` | 不推荐整入口 hook 的原因见 §3.2.5 |
| `CRecipeStill::createQViewRecipe` | `0x22aa60` | node 98/102（pathValue 17，pre QViewBufferGet），node 99（pathValue 49/56，done QViewReady） |
| `CRecipeStill::clearNodeInfo` | `0x22f578` | 清 `+0xa0/+0xa4/+0xa8/+0xac` 与 `+0xb0` 回调 |
| `CCapIfCorePathCtrl::insertNode` | `0x148f1c` | 把 `nodeInfo+0xa0/+0xa4` 拷入 pathImageCallback，`+0xb0` 拷入 CCapCallback |
| `CCapPathNode::setPathImageCallback` | `0x14a3e8` | 写 node+0x88/+0x8c |
| `CCapPathNode::exePreImgCallback` / `exeDoneImgCallback` | `0x154080` / `0x154134` | 顺序：PreCallback→path pre；DoneCallback→path done |
| `CCapCallback::PreCallback` / `DoneCallback` | `0x147d6c` / `0x147e34` | 同步循环调用回调 vtable+8 |
| `CCallbackQViewBufferGet::onExecute` | `0x200390` | pool 8 分配（`GetAddress(8,...)`, `setBufferID(8)`） |
| `CRecipeStillSetting::GetQViewImage` / `GetQViewDispImage` | `0x234208` / `0x2348b4` | QView 尺寸/格式设置 |
| `CFrontEndMsgHandler::doExtraNode` / `setFastQView` | `0x179ff4` / `0x17a244` | pathValue 9→setFastQView；`getFastQuickView`→IPCM |
| `CFrontEndIPCm::getFastQuickView` / `stopFastQView` | `0x198f64` / `0x199054` | `ipcm_open_user_dd`/`ipcm_startFastQView_user_dd`/`ipcm_stopFastQView_user_dd` |
| `ipcm_startFastQView_user_dd` / `ipcm_stopFastQView_user_dd` | `0x19aa68` / `0x19b278` | IPCM quickview 启停；`ipcm_start_quickview` / `ipcm_stop_quickview` |
| `libudd` IPCM/ IPCS 接口 | `ipcm_*`（1D LUT 有）；`ipcs_3d_lut` @ `0x955c8` | 确认 IPCM 无 3D LUT，3D LUT 在 IPCS |
