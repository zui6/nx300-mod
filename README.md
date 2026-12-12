# nx300-mod

把 **Samsung NX300M** 上的 mod 生态移植到 **NX300（固件 1.45）** 的合集仓库：无线遥控 daemon、机内 3D LUT（拍照 + 实时取景）、取景/菜单合成推流，以及配套的构建与部署工具链。

> 仅用于维修与研究。NX300 / NX300M 及相关固件、商标归 Samsung 所有，本项目与 Samsung 无任何关联。
> 相机已停产，固件无法从官方渠道更新；这里的一切都是**可逆的运行时改动**。

## 目录

| 路径 | 内容 | 来源 |
|---|---|---|
| `remote/` | 遥控 daemon（参数读写、NV12 取景、JPEG、抓屏、OSD）、`mjpeg_proxy`、PC 预览器、Android App | 原 `zui6/nx300-remote`（MIT） |
| `lut-port/` | 拍照 LUT（`libiq-fw-slpcam.so` → `ipcs_3d_lut`）与取景 LUT（ABI7 Session S2）的 NX300 1.45 移植 | 原 `zui6/nx300-lut-port` |
| `webroot/` | 覆盖到 mod 网页 UI（`web_root`）的静态文件改动 | 本项目 |
| `tools/` | 构建机 / 相机 / 部署流水线脚本 | 本项目 |
| `docs/` | 移植分析与历史记录（`docs/legacy/` 为早期会话笔记，部分结论可能已过时） | 本项目 |
| `upstream/nx300m-mod` | 上游 NX300M mod（**submodule 引用，未复制源码**） | `YeJianbo/nx300m-mod` @ `7a82f91` |

## 硬性原则

1. **绝不写系统分区**：`/usr`、`/etc`、`/lib`、`/bin`、`/boot` 零写入。只写 SD（`/mnt/mmc`）、tmpfs（`/tmp`、`/var/run`）和相机进程运行时内存。重启即恢复，不会变砖。
2. **不动 `/mnt/mmc/autoexec.sh`**（尤其 devpts 挂载与 `inetd` 那几行）——删掉就没有 telnet 了。
3. 相机空闲内存只有 5–9 MB、单核。任何常驻服务都要先算最坏内存，并留足余量。

## 原厂二进制不随仓库分发

仓库里**没有**任何 Samsung 原厂二进制。需要它们时从你自己的相机上只读拉取并校验：

```powershell
python tools\fetch_stock.py            # 拉取 + sha256 校验 + 写入 lut-port/stock 与 lut-port/smartfilter-s2/stock
python tools\fetch_stock.py --libs264  # 额外生成 remote/tools/libs264-nx300-patched.so
```

脚本只读相机 `/lib`、`/usr/lib`、`/usr/bin`，临时文件只落在 `/tmp`（tmpfs），结束时自动清理。

## 构建与部署

工具链分两段，详见 [tools/README.md](tools/README.md)：

- **构建机**（Debian，`arm-linux-gnueabi-gcc` + `qemu-user`）：`tools/box/nxbuild.sh` 用相机 `libc-2.13.so` 直链出 NX300 ABI 的二进制，`--smoke` 可在 qemu + 相机 sysroot 下预跑。
- **流水线**：`tools/pipe.py` 一条龙 —— 推送源码 → 构建机编译 → 回传产物 → 部署到相机（自动 `.bak-<时间戳>` 备份 + md5 校验）→ `rollback` 回滚。

```powershell
python tools\pipe.py status
python tools\pipe.py build  --src <本地源码目录> --remote <构建机目录> --cmd "nxbuild.sh <out> <src...>" --artifact <产物> --out D:\...\out\<产物>
python tools\pipe.py deploy --file <本地产物> --dest /mnt/mmc/...
python tools\pipe.py rollback --dest /mnt/mmc/...
```

## 许可证

本仓库整体以 **AGPL-3.0** 发布（见 [LICENSE](LICENSE)）。

- `remote/` 保留其原始 **MIT** 许可（`remote/LICENSE`）。
- `lut-port/smartfilter-s2/` 为 **AGPL-3.0**。
- 上游 `YeJianbo/nx300m-mod` 为 AGPL-3.0，本仓库仅以 submodule 引用，未复制其源码。

第三方声明见 [NOTICE.md](NOTICE.md)。
