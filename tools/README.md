# tools

构建机 / 相机 / 部署流水线。全部是 Python 3 + paramiko，无其它依赖。

| 脚本 | 作用 |
|---|---|
| `fetch_stock.py` | 从相机只读拉取原厂库并校验 sha256（仓库不随分发原厂二进制）；`--libs264` 额外生成打过平台字符串补丁的 `libs264` |
| `pipe.py` | 一条龙：`status` 连通性自检 / `build` 推送源码→构建机编译→回传产物 / `deploy` 部署到相机（自动 `.bak-<时间戳>` + md5 校验）/ `rollback` 回滚 |
| `cam.py` | 相机 telnet 助手。**按行**发命令，每条命令用唯一 marker 截断输出（所以脚本里不要把一条命令拆成多行） |
| `ssh.py` | 构建机 SSH：`python ssh.py "cmd"` 或 `-f script.sh`（复杂命令必须写成脚本文件，PowerShell 会吞 `$`、`()`） |
| `push.py` / `pull.py` | 构建机 SFTP 上传 / 下载 |
| `osd_cost.py` | 测量 8781 OSD 轮询对相机 CPU 的影响：`python osd_cost.py 10 15` |
| `lut_acceptance.py` | LUT 移植剩余验收项：`status` / `stability` / `focus` / `raw` / `all`，默认只读，注入按键或拍照需加 `--allow-writes`（详见脚本头部） |
| `ui_poll_check.py` | 校验 `:8082` 的 NXP2 增量 UI 接口：取整屏快照、解析矩形并验证异常/空闲响应 |
| `ui_stream_check.py` | 连接 `/api/v1/liveview/ui_stream` 推流，验证整屏帧与按键后补丁到达延迟/大小（`--keys Menu,Menu`、`--watch 5`） |
| `box/nxbuild.sh` | 构建机上的 NX300 ABI 构建配方（`-nostdlib` + 自写 `crt0_arm.S` + 直链相机 `libc-2.13.so`）；`--smoke` 用 `qemu-arm -L sysroot` 预跑，`--shared` 编注入用 `.so` |

## 环境

- **相机**：`192.168.1.142`，telnet 23，root 无密码。固定 IP。
- **构建机**：`zui6@192.168.1.119`（Debian 12，`arm-linux-gnueabi-gcc` + `qemu-user`），工作区 `/home/zui/nx300build`，相机 sysroot 在 `/home/zui/nx300build/sysroot/lib`。
- **本机**：脚本里的 IP / 账号是写死的，换环境改脚本顶部的常量。

## 部署的安全边界

`pipe.py deploy` 的流程是：本机起 HTTP → 相机 `wget` 到 `/tmp` → md5 校验 → 备份旧文件为 `<dest>.bak-<时间戳>` → 安装 → 复校。校验不过就中止，**不触碰目标文件**。

只允许部署到 `/mnt/mmc`（SD）或 `/tmp`（tmpfs）。不要部署到 `/usr`、`/etc`、`/lib`、`/bin`、`/boot`，也不要覆盖 `/mnt/mmc/autoexec.sh`。

## 已知坑

- 相机 exFAT 上 `rm -rf` 偶发 `Directory not empty`：删完文件再 `rmdir` / `sync` 重试。
- 相机 → 构建机的 TCP 入站被挡（ping 通但 `nc` 超时），所以传文件统一走「本机起 HTTP → 相机 wget」。
- telnet 会话里 busybox `ps` 只能看到自身进程，查进程要遍历 `/proc/[0-9]*/cmdline`。
