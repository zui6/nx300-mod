# experiments —— NX300 移植实验分支（非稳定）

本分支（`experimental`）归档 2026-12-19 前后各项移植实验的**源码草稿、逆向分析、测试与上机记录**。
原厂二进制（`.so`/`.arm` 原厂副本等）与本地构建产物（`.arm`/`.bin`/`.elf`/`.o`/`.exe`/日志/build_out）**未入库**，
均可用各目录下的构建脚本在远程构建机（`arm-linux-gnueabi-gcc 12.2.0` + `zig cc`）复现；
产物 sha256 见各文档记录。

> ⚠️ 这些都是实验性内容：含 ptrace 注入、GOT 改写、prefman/按键注入等操作，部分曾导致相机冻结/看门狗重启，
> 2026-12-19 M 档 UI 注入试写后还出现了 SD 卡 exFAT 目录损坏。**不要直接当作产品化功能使用**。
> 稳定功能（LUT、:8081 硬件 50fps 代理持久化、:8082 OSD、网页遥控）在 `main` 分支与 `docs/`。

## 目录索引

| 目录 | 内容 | 当前状态 |
|---|---|---|
| `qview/` | QView 拍后快速预览软 3D LUT：CPU 内核（原生 9³ 表）、blob、ptrace loader、PC/guard/ASan 测试、P1/P2/P2b 实测与 1–5 轮优化 | 功能 P1/P2 通过；v2 实测 3:2 286ms / 16:9 268ms / 1:1 136ms；**v4（8px Q）实机 3:2 226ms**（qemu 76ms，实机/指令数近似线性）；v5 变体（cell-major/向量 offsets/2B 写）指令数均 ≥397（不如 v4 387），已回退；**v6 = v4 内核 + 线程 `cpu_ms` 诊断**（loader `e5f7f2b5…` / blob `0fa04d83…`，tag 3748385157）待相机有电上机；**未达 150ms**；安全加固：仅接受 `bid=8`、`gh` 偶数、UV/画布边界；上机触发用 `/usr/bin/st key`（daemon inject 无效） |
| `shutter-limit/` | 快门上限（`CAeInfoIF::calcTvMaxCapture`，libiq GOT `+0x3c08cc` → blob）+ 构建/测试/上机脚本 | `apply 0`（pass-through：call_count 139→382、last_result=last_stock=200）与 `apply 5`（last_result=159、capped=154、停窗 ~0.23s）实测成功，`restore` 恢复原厂；未做产品化接入 |
| `m-mode/` | M 档远程曝光调参：prefman 路线、UI 写入路径逆向（`UI_Set_Value`/`UI_Set_Attributes` 真实下发链）、映射表、`mmode_inject` 草稿与上机记录 | 只读探针/dry-run 全一致（`mode_3f0=5`、ISO `0x4df648/0x4df64c`、Av/Tv/EV `0x4df5c4`）；prefman 单写无效；真实按键改 ISO 成对同步但曾致卡死；`mmode_inject --iso 1600 --confirm` attach 后 90s 无响应→看门狗重启 + SD 卡 exFAT 损坏，**注入方案已冻结** |
| `p2-lens-dial/` | 手动镜头无镜头释放（prefman `0x30c`）适配脚本 + 拨盘锁定 X11（keymap 67..76）只读/on/off 与部署/回滚脚本 | 手动镜头 `enable→readback=verified(1)→disable(0)` 成功；拨盘 `off` 解锁成功、`.state/fw-mode-lock` 备份并改 0（SD 损坏后需修复确认） |
| `remote-lut-hook/` | 8781 远程选 LUT（`/api/v1/looks` 的 `hook-unavailable`）根因、只读实测 addendum、adapter/补丁/前端示例 | 根因已定位（缺 `/var/run/nx300m-lut-hook`；`ram-hook` 触发 NX300M 校验失败；无 ram-hook 时走 preload 协议可 ready）；**最小方案无需重编 8781**，尚未上机部署 |
| `porting-backlog/` | `nx300m-mod` 剩余移植项盘点矩阵与最高性价比项草稿（独立 `nx-expctl`） | 盘点完成，作为后续排期依据 |
| `analysis/` | 早期离线分析：WiFi Remote、MFC、内核源码、NuNX、硬件 JPEG 用户态/内核、OSD 取景优化 | 存档参考 |

## 关键上机新规（吸取的教训）

1. **短时驻留**：任何 ptrace/GOT 注入（QView、快门上限）用完立即 `restore`，不要长时间挂 hook；
2. **避免 `st key click` 菜单导航注入**：曾在 ISO 菜单恢复步骤后导致整机失联，菜单操作改用机身手动或谨慎单步；
3. **一次只做一个内存实验**，每次前后读回校验，异常 >10s 立即停止、等断电恢复，不要 kill worker / 不要重试写入；
4. **不要依赖异常断电**：多次强制断电叠加看门狗重启曾导致 SD 卡 exFAT 目录损坏；实验前先备份 SD 关键文件；
5. M 档 UI 注入（`mmode_inject`）在查清 attach 卡死原因前保持冻结。

## 最近一次重要事件

- 2026-12-19：M 档 `mmode_inject --iso 1600 --confirm`（peek 已通过、UI 主线程空闲）attach 后 90s 无输出，
  相机看门狗自动重启；重启后参数回基线（ISO 3200、未写入），但 `/mnt/mmc` exFAT 目录损坏：
  `nx300m-mod` / `nx300-lut` / `mjpeg_proxy` 等条目不可读、`:8781` 未起（`:8081` hw 与 `:8082` 仍运行）。
  处置建议：断电取卡，PC 上备份后 `chkdsk /f` 修复（不要格式化），修复后核对 SD 上的部署文件。
