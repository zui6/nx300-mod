#!/bin/sh
# start-ui.sh —— 起 UI 叠加层服务：daemon :8082
#
# 网页取景的画面走 :8081 的纯视频流（生产 daemon :80），相机 UI 由 :8082 单独出两张图
# （/api/v1/liveview/ui_rgb 和 ui_mask），网页用 CSS 混合模式叠上去，只在 UI 变了时才重取。
# 这个实例没起就退回 :8081 纯视频 + OSD 轮询，功能不受影响。
#
# 不碰 /mnt/mmc/autoexec.sh，所以相机重启后要手动跑一次：
#     sh /mnt/mmc/nx-t-ui2/start-ui.sh
#
# 停掉：kill 掉 :8082 进程即可，生产 daemon(:80) 和 :8081 代理都不受影响。

DIR=/mnt/mmc/nx-t-ui2

listening() {
    netstat -ltn 2>/dev/null | grep -q ":$1 "
}

if listening 8082; then
    echo "daemon :8082 已在运行"
else
    cd "$DIR" || exit 1
    DISPLAY=:0 NX_HTTP_PORT=8082 setsid nohup ./nx-daemon-ui \
        > /tmp/nx-daemon-ui.log 2>&1 &
    echo "daemon :8082 已启动（日志 /tmp/nx-daemon-ui.log）"
    sleep 3
fi

sleep 1
netstat -ltn 2>/dev/null | grep -E ':8082 '
