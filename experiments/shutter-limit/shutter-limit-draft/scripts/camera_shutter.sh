#!/bin/sh
# NX300 camera-side shutter-limit helper (busybox ash). Read-only by default.
#
# Upload first (from Windows; pipe.py deploy only writes /tmp or /mnt/mmc):
#   python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\shutter-limit-draft\build_out\shutter_live_loader.arm --dest /tmp/shutter/shutter_live_loader.arm
#   python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\shutter-limit-draft\build_out\blob\shutter_blob.bin --dest /tmp/shutter/shutter_blob.bin
#   python D:\nx300work\nx300-mod\tools\pipe.py deploy --file D:\nx300work\out\shutter-limit-draft\scripts\camera_shutter.sh --dest /tmp/shutter/camera_shutter.sh
#
# Usage on camera:
#   sh /tmp/shutter/camera_shutter.sh precheck
#   sh /tmp/shutter/camera_shutter.sh status
#   sh /tmp/shutter/camera_shutter.sh apply 0     # hook installed, pass-through
#   sh /tmp/shutter/camera_shutter.sh apply 5     # cap at 1/1000 (tv16 159)
#   sh /tmp/shutter/camera_shutter.sh restore
set -u

LOADER=${SHUTTER_LOADER:-/tmp/shutter/shutter_live_loader.arm}
BLOB=${SHUTTER_BLOB:-/tmp/shutter/shutter_blob.bin}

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
    echo "-- memory --"; grep -E 'MemTotal|MemFree|MemAvailable|Buffers|Cached' /proc/meminfo 2>/dev/null || true
    echo "-- tmpfs --"; df -h /tmp /var/run 2>/dev/null || true; ls -l /tmp/shutter 2>/dev/null || true
    need_pid
    echo "-- camera threads --"; ls /proc/$PID/task | wc -l
    echo "-- camera mappings of interest --"
    grep -E 'libiq-fw-slpcam|libcapture-fw-slpcam|libc-2.13|libc.so' /proc/$PID/maps | head -30
    echo "-- camera uptime baseline (must stay continuous) --"; cat /proc/uptime
    echo "-- stock library fingerprint (read-only) --"
    ls -l /usr/lib/libiq-fw-slpcam.so /usr/lib/libcapture-fw-slpcam-nx300.so 2>/dev/null || true
    command -v md5sum >/dev/null && md5sum /usr/lib/libiq-fw-slpcam.so /usr/lib/libcapture-fw-slpcam-nx300.so 2>/dev/null || true
    command -v sha256sum >/dev/null && sha256sum /usr/lib/libiq-fw-slpcam.so 2>/dev/null || true
    echo "-- existing shutter state (should be absent before first apply) --"
    ls -l /var/run/nx300m-shutter-live-*.state /var/run/nx300m-shutter-status.json 2>/dev/null || echo "(none)"
    echo "-- payload --"
    ls -l "$LOADER" "$BLOB" 2>/dev/null || echo "payload not uploaded yet"
    command -v md5sum >/dev/null && md5sum "$LOADER" "$BLOB" 2>/dev/null || true
    ;;
status)
    need_pid
    "$LOADER" status --pid "$PID"
    ;;
apply)
    need_pid
    SEL=${2:-}
    case "$SEL" in
        [0-9]) ;;
        *) echo "usage: $0 apply 0..9   (0=passthrough, 5=1/1000, 7=1/4000, 9=1/8000)"; exit 64 ;;
    esac
    echo "camera uptime before: $(cat /proc/uptime)"
    "$LOADER" apply --pid "$PID" --blob "$BLOB" --select "$SEL"
    echo "camera uptime after:  $(cat /proc/uptime)"
    ;;
restore)
    need_pid
    "$LOADER" restore --pid "$PID"
    echo "camera uptime after:  $(cat /proc/uptime)"
    ;;
*)
    echo "usage: $0 precheck|status|apply 0..9|restore"
    exit 64
    ;;
esac
