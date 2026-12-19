#!/bin/sh
# NX300 (fw 1.45) P2 read-only probe: manual lens release + mode dial X11.
# Strictly read-only: no prefman set, no X keymap change, no SD/system writes,
# no service start/stop, no camera restart. Run before deploying anything.
set -u
PATH=/bin:/usr/bin:/sbin:/usr/sbin
export PATH
PREFMAN=/usr/bin/prefman
MODE_DIAL_X11=${MODE_DIAL_X11:-/mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm}
DISPLAY_VALUE=${P2_DISPLAY:-${DISPLAY:-:0}}
export DISPLAY="$DISPLAY_VALUE"

echo "== identity =="
cat /etc/version.info 2>/dev/null || true
uname -a 2>&1 || true
echo "uptime: $(cat /proc/uptime 2>/dev/null)"
echo "dial mode sysfs: $(cat /sys/devices/platform/d4keys-polled/mode 2>/dev/null)"

echo "== prefman files =="
ls -l "$PREFMAN" /usr/lib/libprefman.so 2>&1 || true
md5sum "$PREFMAN" /usr/lib/libprefman.so 2>&1 || true

echo "== timeout syntax probe =="
if command -v timeout >/dev/null 2>&1; then
    if timeout -t 1 true >/dev/null 2>&1; then
        echo "timeout_style=-t (old BusyBox style)"
    elif timeout 1 true >/dev/null 2>&1; then
        echo "timeout_style=positional (new BusyBox style)"
    else
        echo "timeout_style=none (manual_lens_release.sh will run prefman directly)"
    fi
else
    echo "timeout missing (manual_lens_release.sh will run prefman directly)"
fi

echo "== prefman info 1: offsets 0x2e8..0x32f =="
"$PREFMAN" info 1 2>&1 | grep -E '0x00000(2e|2f|30|31|32)[0-9a-f]' || echo "(no matching info rows)"
echo "== preferred offset name check =="
if "$PREFMAN" info 1 2>&1 | grep -E '0x0000030c[[:space:]]+0004[[:space:]]+APPPREF_B_ENABLE_NO_LENS_RELEASE' >/dev/null; then
    echo "offset_0x30c_name=OK (APPPREF_B_ENABLE_NO_LENS_RELEASE, size 4)"
else
    echo "offset_0x30c_name=MISMATCH (do NOT write 0x30c)"
fi
echo "== prefman get 1 0x30c l (raw; expect value = 0|1 (0x00000000|0x00000001)) =="
"$PREFMAN" get 1 0x30c l 2>&1 || true

echo "== SD / tmpfs paths (read-only) =="
if [ -e /mnt/mmc/nx300m-lens-release ]; then
    ls -ld /mnt/mmc/nx300m-lens-release 2>&1 || true
else
    echo "/mnt/mmc/nx300m-lens-release: absent (expected before deploy)"
fi
ls -l /mnt/mmc/nx300m-mod/bin/ 2>&1 | head -20 || true
md5sum "$MODE_DIAL_X11" 2>&1 || true
ls -l /mnt/mmc/nx300m-mod/mode-dial-restore.sh 2>&1 || true
ls -la /mnt/mmc/nx300m-mod/.state 2>&1 || true
if [ -f /mnt/mmc/nx300m-mod/.state/fw-mode-lock ] && [ ! -L /mnt/mmc/nx300m-mod/.state/fw-mode-lock ]; then
    echo "fw-mode-lock=$(cat /mnt/mmc/nx300m-mod/.state/fw-mode-lock 2>/dev/null)"
else
    echo "fw-mode-lock=absent"
fi
ls -l /var/run/nx300m-mode-dial-x11.lock 2>&1 || true
ls -l /var/run/nx300m-firmware-mod-ready 2>&1 || true
ls -l /tmp/nx300m-mfw/runtime/bin/manual-lens-probe.arm 2>&1 || true
echo "(manual-lens-probe.arm is NX300M-1.15-stock-bound; optional/read-only only, not a prerequisite)"

echo "== X11 read-only map (DISPLAY=$DISPLAY_VALUE) =="
ls -l /tmp/.X11-unix/X0 2>&1 || true
if command -v xmodmap >/dev/null 2>&1; then
    echo "-- xmodmap -pke keycodes 67..76 --"
    xmodmap -pke 2>&1 | grep -E '^keycode +(6[7-9]|7[0-6]) ' || echo "(no keycodes 67..76 in xmodmap)"
else
    echo "xmodmap missing"
fi
if command -v xprop >/dev/null 2>&1; then
    echo "-- root property _NX300M_MODE_DIAL_ORIGINAL_V1 --"
    xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1 2>&1 || true
else
    echo "xprop missing"
fi

echo "== mode_dial_x11.arm status =="
if [ -f "$MODE_DIAL_X11" ] && [ ! -L "$MODE_DIAL_X11" ] && [ -x "$MODE_DIAL_X11" ]; then
    if [ "${P2_PROBE_HELPER:-1}" = 1 ]; then
        echo "(read-only X mapping query; creates /var/run/nx300m-mode-dial-x11.lock only if absent)"
        DISPLAY="$DISPLAY_VALUE" "$MODE_DIAL_X11" status
        echo "mode_dial_status_rc=$?"
        echo "(expected: stdout 0 = stock map; 1 = locked with saved original; rc 70 = unknown mapping/refuse; 75 = lock busy; 69 = XOpenDisplay failed; 124 = alarm)"
    else
        echo "helper status skipped (P2_PROBE_HELPER=$P2_PROBE_HELPER)"
    fi
else
    echo "helper missing/not executable: $MODE_DIAL_X11"
fi
echo "== done (read-only probe) =="
