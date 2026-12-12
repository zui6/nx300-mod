#!/bin/sh
# start-ui.sh —— 起带 UI 合成的实例：daemon :8082 + MJPEG 代理 :8083
#
# 网页取景会优先连 :8083（画面里已经带相机 UI，OSD 轮询自动停掉）；
# 这个实例没起就退回 :8081 纯视频 + OSD 轮询，功能不受影响。
#
# 不碰 /mnt/mmc/autoexec.sh，所以相机重启后要手动跑一次：
#     sh /mnt/mmc/nx-t-ui2/start-ui.sh
#
# 停掉：kill 掉 :8082 / :8083 两个进程即可，生产 daemon(:80) 和 :8081 代理都不受影响。

DIR=/mnt/mmc/nx-t-ui2
PROXY=/mnt/mmc/nx-t-ui/mjpeg_proxy-ui

listening() {
    netstat -ltn 2>/dev/null | grep -q ":$1 "
}

if listening 8082; then
    echo "daemon :8082 已在运行"
else
    cd "$DIR" || exit 1
    DISPLAY=:0 NX_HTTP_PORT=8082 setsid nohup ./nx-daemon-ui-c \
        > /tmp/nx-daemon-ui.log 2>&1 &
    echo "daemon :8082 已启动（日志 /tmp/nx-daemon-ui.log）"
    sleep 3
fi

if listening 8083; then
    echo "proxy :8083 已在运行"
else
    cd "$(dirname "$PROXY")" || exit 1
    setsid nohup ./mjpeg_proxy-ui 8083 1 70 0 8082 1 2000 \
        > /tmp/mjpeg_proxy_ui.log 2>&1 &
    echo "proxy :8083 已启动（日志 /tmp/mjpeg_proxy_ui.log）"
fi

sleep 2
netstat -ltn 2>/dev/null | grep -E ':(8082|8083) '
