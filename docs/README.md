# docs

| 路径 | 内容 |
|---|---|
| `hwjpeg-proxy.md` | `:8081` 硬件 JPEG 取景代理：架构、实测、部署与回滚、重启后手动启动、已知风险与故障排查 |
| `legacy/NX300_PORT_ANALYSIS.md` | 早期会话的移植矩阵与上机进展（菜单链、网页遥控、参数类 `.so` 必须走 ptrace 的结论等） |
| `legacy/HW_CODEC_ANSWER.md` | 硬编 vs 软编的实测结论，以及「在 daemon 里合成 + 软编一次」的路线与上机前置条件 |
| `legacy/HW_CODEC_HANDOFF.md` | 硬件编解码四组问题的原始交接文档 |
| `legacy/HANDOVER.md` | 更早一次会话的交接笔记 |

`legacy/` 里的内容是**历史记录**，部分结论可能已被后续实测推翻（例如网页遥控取景流已经接通、OSD 合成方案已定），引用前请对照 `remote/docs/` 与 `lut-port/docs/` 里的最新文档。

各子项目自己的文档：

- `remote/docs/`：daemon 接口、MJPEG 推流、参数逆向、恢复指南
- `lut-port/docs/`：可行性分析、二进制补丁、源码级移植、ptrace 注入、拍照 LUT 可用配方与排错表
