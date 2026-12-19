#!/bin/sh
# NX300 camera-side P1 helper (busybox ash). Read-only by default.
#
# Upload first (from Windows; pipe.py deploy only writes /tmp or /mnt/mmc):
#   python tools\pipe.py deploy --file out\qview_live_loader.arm --dest /tmp/qview/qview_live_loader.arm
#   python tools\pipe.py deploy --file out\blob\qview_blob.bin --dest /tmp/qview/qview_blob.bin
#   python tools\pipe.py deploy --file out\qview-draft\scripts\camera_p1.sh --dest /tmp/qview/camera_p1.sh
#
# Usage on camera:
#   sh /tmp/qview/camera_p1.sh precheck
#   sh /tmp/qview/camera_p1.sh status
#   sh /tmp/qview/camera_p1.sh apply-probe
#   sh /tmp/qview/camera_p1.sh apply-lut [layout] [max_ms] [max_log]
#   sh /tmp/qview/camera_p1.sh restore
#   sh /tmp/qview/camera_p1.sh log
set -u

LOADER=${QVIEW_LOADER:-/tmp/qview/qview_live_loader.arm}
BLOB=${QVIEW_BLOB:-/tmp/qview/qview_blob.bin}
ROOT=${QVIEW_ROOT:-/mnt/mmc/nx300m-mod}
LOG=${QVIEW_LOG:-/tmp/qview-probe.log}
STATE_PREFIX=/var/run/nx300m-qview-live-

find_pid() {
    for d in /proc/[0-9]*; do
        [ -r "$d/cmdline" ] || continue
        c=$(tr '\0' ' ' < "$d/cmdline" 2>/dev/null)
        case "$c" in
            *di-camera-app-nx300*) echo "${d#/proc/}"; return 0 ;;
        esac
    done
    return 1
}

need_pid() {
    PID=$(find_pid) || { echo "di-camera-app-nx300 not found"; exit 1; }
    echo "camera pid=$PID"
}

case "${1:-precheck}" in
precheck)
    # Strictly read-only: no writes, no ptrace, no camera settings changed.
    echo "-- identity --"; id; uname -a; nproc; cat /proc/uptime
    echo "-- memory (before) --"; grep -E 'MemTotal|MemFree|MemAvailable|Buffers|Cached' /proc/meminfo
    echo "-- tmpfs --"; df -h /tmp /var/run 2>/dev/null || true; ls -l /tmp/qview 2>/dev/null || true
    need_pid
    echo "-- camera threads --"; ls /proc/$PID/task | wc -l
    echo "-- camera mappings of interest --"
    grep -E 'libcapture-fw-slpcam-nx300|libc-2.13|libc.so' /proc/$PID/maps | head -20
    echo "-- device nodes (sanity, not opened by the loader) --"
    ls -l /dev/s5p-mfc /dev/d4_jpeg /dev/fb0 /dev/dri 2>/dev/null || true
    echo "-- existing LUT selection (read-only backup) --"
    if [ -r /var/run/nx300m-lut-selection ]; then
        cat /var/run/nx300m-lut-selection
        cp /var/run/nx300m-lut-selection /tmp/qview-selection.backup 2>/dev/null || true
    else
        echo "(no /var/run/nx300m-lut-selection)"
    fi
    echo "-- payload --"
    ls -l "$LOADER" "$BLOB" 2>/dev/null || echo "payload not uploaded yet"
    command -v md5sum >/dev/null && md5sum "$LOADER" "$BLOB" 2>/dev/null || true
    ;;
status)
    need_pid
    "$LOADER" status --pid "$PID"
    ;;
apply-probe)
    need_pid
    : > "$LOG"
    "$LOADER" apply --pid "$PID" --blob "$BLOB" --root "$ROOT" --mode probe --log "$LOG" --max-log 200
    ;;
apply-lut)
    need_pid
    LAYOUT=${2:-0}; MAXMS=${3:-250}; MAXLOG=${4:-200}
    : > "$LOG"
    "$LOADER" apply --pid "$PID" --blob "$BLOB" --root "$ROOT" --mode lut \
        --layout "$LAYOUT" --max-ms "$MAXMS" --log "$LOG" --max-log "$MAXLOG"
    ;;
restore)
    need_pid
    "$LOADER" restore --pid "$PID"
    ;;
log)
    echo "-- $LOG --"
    cat "$LOG" 2>/dev/null || echo "(no log)"
    echo "-- status --"
    need_pid
    "$LOADER" status --pid "$PID"
    ;;
*)
    echo "usage: $0 precheck|status|apply-probe|apply-lut|restore|log"
    exit 64
    ;;
esac
