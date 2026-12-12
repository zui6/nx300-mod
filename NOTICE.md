# 第三方与来源声明

## 本仓库内含的代码

| 路径 | 许可证 | 版权 |
|---|---|---|
| `remote/` | MIT（见 `remote/LICENSE`） | Copyright (c) 2026 zui6 |
| `lut-port/smartfilter-s2/` | AGPL-3.0（见 `lut-port/smartfilter-s2/LICENSE`） | 原 `zui6/nx300-lut-port` |
| `lut-port/` 其余部分、`webroot/`、`tools/`、`docs/` | AGPL-3.0（本仓库 LICENSE） | 本项目 |

## 历史来源（已归档）

本仓库的内容合并自两个已归档的仓库，原始提交历史保留在那边：

- [`zui6/nx300-remote`](https://github.com/zui6/nx300-remote) —— 已归档，对应本仓库 `remote/`
- [`zui6/nx300-lut-port`](https://github.com/zui6/nx300-lut-port) —— 已归档，对应本仓库 `lut-port/`

## 引用但未复制的上游

- [`YeJianbo/nx300m-mod`](https://github.com/YeJianbo/nx300m-mod) —— AGPL-3.0。本仓库以 git submodule（`upstream/nx300m-mod`，固定在 `7a82f91915ad9fdb997c436b39e8c20d313a137d`）引用，**未复制其源码**。`webroot/` 里的静态文件是覆盖到该上游运行时 `web_root` 上的改动。

## 构建时会用到、但不随本仓库分发的组件

- 相机原厂库（`libc-2.13.so`、`libpthread-2.13.so`、`libiq-fw-slpcam.so`、`libudd.so.3.1`、`libcapture-fw-slpcam-nx300.so`、`libdi-alg-ipplatform.so`、`libdi-alg-smartfilter.so`、`di-camera-app-nx300`）—— Samsung 版权，通过 `tools/fetch_stock.py` 从你自己的相机只读拉取。
- `libs264.so`（及其平台字符串补丁产物 `libs264-nx300-patched.so`）—— 同上，补丁内容是把 18 字节的 `Samsung-DRIMeIV-ES` 等长替换为 `Samsung-DRIMeIV-NX`。
- libjpeg-turbo（BSD-3-Clause）、mongoose（MIT）—— daemon 的构建依赖，不在本仓库内。

## 商标与免责

NX300、NX300M 及相关固件、商标归 Samsung Electronics 所有。本项目与 Samsung 无任何关联，仅用于已停产设备的维修与研究。所有运行时改动都是可逆的（只写 SD / tmpfs / 进程内存），但使用风险自负。
