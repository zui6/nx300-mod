#!/bin/sh
# start-hw-proxy.sh —— :8081 取景代理切换（硬件 JPEG 代理 hwjpeg_proxy <-> 旧软件代理 mjpeg_proxy）
#
# 用法:
#   sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh hw   # 切到硬件 JPEG 代理（默认）
#   sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh sw   # 回滚到旧软件代理
#
# 说明:
#   - 不修改 /mnt/mmc/autoexec.sh。相机重启后 autoexec 仍会自启旧软件代理
#     （/mnt/mmc/mjpeg_proxy 8081 3 70 0 80，取景走 daemon :80）；要硬件模式需手动跑:
#         sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh hw
#     回滚到软件代理:
#         sh /mnt/mmc/nx-t-ui2/start-hw-proxy.sh sw
#   - 旧二进制 /mnt/mmc/mjpeg_proxy 原样保留，不覆盖、不删除。
#   - hw 参数: 8081 1 70 50 80 --settle-ms 12（scale=1 only，q=70 -> 硬件表 q70n，
#     50fps 上限（固定节拍网格，源实测 50fps），12ms 稳定窗；运行期想退回 25fps 把 50 改 25；
#     回滚旧二进制用 hwjpeg_proxy.arm.bak_settle25）;
#     日志 /tmp/hwjpeg_proxy.log（--log 追加）与 /tmp/hwjpeg_proxy.out。
#   - 只停 :8081 上监听的 mjpeg_proxy / hwjpeg_proxy（netstat 取 PID + cmdline 校验），
#     不碰 daemon :80 / :8781 / :8082 等其它服务。
#   - 若 :8082（OSD 叠加 daemon）未起且 start-ui.sh 存在，hw 模式会顺带拉起它。

DIR=/mnt/mmc/nx-t-ui2
OLD_DIR=/mnt/mmc
PORT=8081

listening() {
    netstat -ltn 2>/dev/null | grep -q ":$1 "
}

# 列出监听 $PORT 的代理进程（只认 cmdline 为 mjpeg_proxy / hwjpeg_proxy 的）
proxy_pids() {
    netstat -ltnp 2>/dev/null | awk -v p=":$PORT" '$4 ~ p"$" && $6 == "LISTEN" {print $7}' |
    while IFS=/ read -r pid comm; do
        case "$pid" in ''|*[!0-9]*) continue ;; esac
        cmd=$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null)
        case "$cmd" in
            *mjpeg_proxy*|*hwjpeg_proxy*) echo "$pid $cmd" ;;
        esac
    done
}

wait_gone() {
    i=0
    while [ $i -lt 15 ]; do
        listening "$PORT" || return 0
        sleep 0.2 2>/dev/null || sleep 1
        i=$((i + 1))
    done
    return 1
}

stop_proxy() {
    pids=$(proxy_pids)
    if [ -z "$pids" ]; then
        echo "stop: :$PORT 上没有 mjpeg_proxy/hwjpeg_proxy"
        return 0
    fi
    echo "$pids" | while read -r pid cmd; do
        echo "stop: kill $pid ($cmd)"
        kill "$pid" 2>/dev/null
    done
    wait_gone && return 0
    # 温和等待后仍在监听则强制结束（仍只针对校验过的代理进程）
    pids=$(proxy_pids)
    echo "$pids" | while read -r pid cmd; do
        [ -n "$pid" ] && { echo "stop: kill -9 $pid ($cmd)"; kill -9 "$pid" 2>/dev/null; }
    done
    wait_gone || {
        echo "ERROR: :$PORT 仍被占用，放弃切换"
        netstat -ltnp 2>/dev/null | grep ":$PORT "
        return 1
    }
}

wait_listen() {
    # 开机早期 /dev/d4_sma 分配可能很慢（实测 ~17s），原 10s 超时会被误判为失败并回退旧代理；
    # 这里放宽到最多 120s，运行期正常初始化仍 <1s。
    i=0
    while [ $i -lt 600 ]; do
        listening "$PORT" && return 0
        sleep 0.2 2>/dev/null || sleep 1
        i=$((i + 1))
    done
    return 1
}

ensure_ui() {
    if ! listening 8082 && [ -x "$DIR/start-ui.sh" ]; then
        echo "note: :8082 未监听，尝试 start-ui.sh"
        sh "$DIR/start-ui.sh"
    fi
}

case "$1" in
    hw|"")
        [ -x "$DIR/hwjpeg_proxy.arm" ] || { echo "ERROR: $DIR/hwjpeg_proxy.arm 不存在或不可执行"; exit 1; }
        stop_proxy || exit 1
        cd "$DIR" || exit 1
        setsid nohup ./hwjpeg_proxy.arm 8081 1 70 50 80 --settle-ms 12 --log /tmp/hwjpeg_proxy.log \
            > /tmp/hwjpeg_proxy.out 2>&1 < /dev/null &
        if wait_listen; then
            echo "OK: :$PORT 已切到 hwjpeg_proxy (hardware)"
        else
            echo "ERROR: hwjpeg_proxy 未在 :$PORT 监听，日志 /tmp/hwjpeg_proxy.log"
            tail -n 20 /tmp/hwjpeg_proxy.log 2>/dev/null
            exit 1
        fi
        ensure_ui
        ;;
    sw)
        [ -x "$OLD_DIR/mjpeg_proxy" ] || { echo "ERROR: $OLD_DIR/mjpeg_proxy 不存在或不可执行"; exit 1; }
        stop_proxy || exit 1
        cd "$OLD_DIR" || exit 1
        setsid nohup ./mjpeg_proxy 8081 3 70 0 80 > /tmp/mjpeg_proxy.log 2>&1 < /dev/null &
        if wait_listen; then
            echo "OK: :$PORT 已回滚到旧 mjpeg_proxy (software)"
        else
            echo "ERROR: mjpeg_proxy 未在 :$PORT 监听，日志 /tmp/mjpeg_proxy.log"
            exit 1
        fi
        ;;
    *)
        echo "usage: sh $0 [hw|sw]"
        exit 2
        ;;
esac
