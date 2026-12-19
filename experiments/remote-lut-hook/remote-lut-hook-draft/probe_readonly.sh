#!/bin/sh
# probe_readonly.sh -- NX300 / 8781 LUT hook 只读采集脚本（草稿）
# 用法（相机 telnet 上）：sh probe_readonly.sh
# 约束：只读 /proc、/var/run、/mnt/mmc 上的文件与本地 HTTP GET；不写任何相机文件、不杀进程、不注入。
# 建议把输出保存到 PC 端（例如 telnet 会话复制），不要重定向到相机 SD。
set -u
PATH=/bin:/usr/bin:/sbin:/usr/sbin
SEL=/var/run/nx300m-lut-selection

echo "=== date/uptime/uname ==="
date 2>/dev/null || :
cat /proc/uptime 2>/dev/null || :
uname -a 2>/dev/null || :

echo
echo "=== camera process ==="
CAMPID=
for p in /proc/[0-9]*; do
    [ -r "$p/exe" ] || continue
    exe=$(readlink "$p/exe" 2>/dev/null) || continue
    case "$exe" in
        */di-camera-app-nx300|*/di-camera-app-nx300\ \(deleted\)|*/di-camera-app|*/di-camera-app\ \(deleted\))
            pid=${p#/proc/}
            echo "camera_pid=$pid exe=$exe"
            [ -n "$CAMPID" ] || CAMPID=$pid
            ;;
    esac
done
echo "camera_pid_selected=${CAMPID:-none}"
if [ -n "$CAMPID" ]; then
    echo -n "camera_starttime="; awk '{ sub(/^.*\) /, ""); print $20 }' "/proc/$CAMPID/stat" 2>/dev/null
    echo -n "camera_cmdline="; tr '\0' ' ' < "/proc/$CAMPID/cmdline" 2>/dev/null; echo
    echo -n "camera_ns_mnt="; readlink "/proc/$CAMPID/ns/mnt" 2>/dev/null || echo "(unreadable)"
fi

echo
echo "=== 8781 server process ==="
SRV=
for p in /proc/[0-9]*; do
    [ -r "$p/cmdline" ] || continue
    cmd=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)
    case "$cmd" in
        *nx-remote-controller*--listen*)
            pid=${p#/proc/}
            echo "server_pid=$pid cmdline=$cmd"
            [ -n "$SRV" ] || SRV=$pid
            ;;
    esac
done
echo "server_pid_selected=${SRV:-none}"
if [ -n "$SRV" ]; then
    echo -n "server_ns_mnt="; readlink "/proc/$SRV/ns/mnt" 2>/dev/null || echo "(unreadable)"
    echo "--- /proc/$SRV/environ (filtered) ---"
    tr '\0' '\n' < "/proc/$SRV/environ" 2>/dev/null | grep -E '^(NX300M_|NX_MOD_|NX_REMOTE_|NX_FN_|NX_STATE_DIR=|DISPLAY=)' | sort
fi

echo
echo "=== /var/run/nx300m-lut-* ==="
ls -la /var/run/nx300m-lut-* 2>&1 || true
for f in /var/run/nx300m-lut-hook /var/run/nx300m-lut-strength /var/run/nx300m-lut-ram-hook /var/run/nx300m-lut-selection /var/run/nx300m-lut-generation /var/run/nx300m-lut-selection-session /var/run/nx300m-lut-status.json; do
    echo "--- $f ---"
    if [ -r "$f" ]; then cat "$f" 2>&1; else echo "(absent or unreadable)"; fi
    echo
done
for f in /var/run/nx300m-lut-live-*.state /var/run/nx300m-lut-hook-adapter.* /var/run/nx300m-lut-ram-hook.adapter-hold; do
    [ -e "$f" ] && ls -l "$f" 2>&1
done

echo
echo "=== SD asset listing / md5 ==="
ls -l /mnt/mmc/nx300m-mod/ 2>&1 | head -40
ls -l /mnt/mmc/nx300m-mod/bin/ /mnt/mmc/nx-t/ /mnt/mmc/nx300-lut/ 2>&1
md5sum \
    /mnt/mmc/nx300m-mod/bin/lut_engine.arm \
    /mnt/mmc/nx300m-mod/lut-load.sh \
    /mnt/mmc/nx300m-mod/mfw-panel.sh \
    /mnt/mmc/nx-t/lut.arm \
    /mnt/mmc/nx-t/blob.bin \
    /mnt/mmc/nx-t/sf-loader.arm \
    /mnt/mmc/nx-t/sf-ram.bin \
    /mnt/mmc/nx300-lut/lut_live_loader.arm \
    /mnt/mmc/nx300-lut/lut_ram_blob.bin \
    2>&1 || true

echo
echo "=== looks catalogue ==="
echo "--- /mnt/mmc/nx300m-mod/looks.txt ---"
cat /mnt/mmc/nx300m-mod/looks.txt 2>&1 || true
echo "--- looks dirs/tables ---"
ls -l /mnt/mmc/nx300m-mod/looks/ 2>&1 || true
for t in /mnt/mmc/nx300m-mod/looks/*/table.d4lut; do [ -e "$t" ] && ls -l "$t"; done 2>/dev/null || true

echo
echo "=== shim strings (/mnt/mmc/nx300m-mod/bin/lut_engine.arm) ==="
if [ -r /mnt/mmc/nx300m-mod/bin/lut_engine.arm ]; then
    tr -c '[:print:]' '\n' < /mnt/mmc/nx300m-mod/bin/lut_engine.arm 2>/dev/null \
        | grep -E 'nx300m-lut|ram-hook|hook|status\.json|hot-apply|sf-loader|lut\.arm|restore-selection|--root|--table|--look|--strength|apply|stock|boot|selection' \
        | sort -u | head -120
else
    echo "(missing or unreadable)"
fi

echo
echo "=== sf-loader strings (/mnt/mmc/nx-t/sf-loader.arm) ==="
if [ -r /mnt/mmc/nx-t/sf-loader.arm ]; then
    tr -c '[:print:]' '\n' < /mnt/mmc/nx-t/sf-loader.arm 2>/dev/null \
        | grep -E 'hot-apply|usage:|--table|--look|--strength|sm-marker|nx300m-smartfilter' \
        | sort -u | head -80
else
    echo "(missing or unreadable)"
fi

echo
echo "=== scripts (read-only print; 可复制回 PC 留底) ==="
for f in /mnt/mmc/nx300m-mod/lut-load.sh /mnt/mmc/nx300m-mod/mfw-panel.sh; do
    echo "--- $f ---"
    if [ -r "$f" ]; then cat "$f"; else echo "(absent or unreadable)"; fi
    echo
done

echo
echo "=== local HTTP GET :8781 ==="
if command -v wget >/dev/null 2>&1; then
    echo "--- GET /api/v1/looks ---"
    wget -q -O - "http://127.0.0.1:8781/api/v1/looks" 2>&1 || echo "(wget GET looks failed)"
    echo
    echo "--- GET /api/v1/camera/info ---"
    wget -q -O - "http://127.0.0.1:8781/api/v1/camera/info" 2>&1 || echo "(wget GET camera/info failed)"
    echo
else
    echo "(no wget on camera; from PC: curl -s http://<cam>:8781/api/v1/looks ; curl -s http://<cam>:8781/api/v1/camera/info)"
fi
echo
echo "=== probe done (read-only) ==="
