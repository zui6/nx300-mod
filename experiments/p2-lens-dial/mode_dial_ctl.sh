#!/bin/sh
# NX300 P2 mode-dial X11 wrapper: shows the dial keymap before/after and calls
# the existing upstream mode_dial_x11.arm (not copied or overwritten).
# Usage: mode_dial_ctl.sh status|on|off
#   status: read-only query (lock file is created only if absent)
#   on    : clear X keymap for keycodes 67..76 after saving original in root
#           property _NX300M_MODE_DIAL_ORIGINAL_V1 (RAM only, not persistent)
#   off   : restore exact original keymap from the property and delete property
# Exit codes are the helper's: 0 ok, 64 usage, 69 XOpenDisplay failed,
# 70 X error/unknown map/readback mismatch, 75 lock busy, 124 alarm timeout.
set -u
PATH=/bin:/usr/bin:/sbin:/usr/sbin
export PATH
HELPER=${MODE_DIAL_X11:-/mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm}
DISPLAY_VALUE=${P2_DISPLAY:-${DISPLAY:-:0}}
export DISPLAY="$DISPLAY_VALUE"
action=${1:-status}
case $action in status|on|off) ;; *) echo "usage: $0 [status|on|off]" >&2; exit 64 ;; esac
[ -f "$HELPER" ] && [ ! -L "$HELPER" ] && [ -x "$HELPER" ] || {
    echo "missing or non-executable helper: $HELPER" >&2
    exit 69
}

show_map() {
    if command -v xmodmap >/dev/null 2>&1; then
        echo "-- xmodmap -pke keycodes 67..76 --"
        xmodmap -pke 2>&1 | grep -E '^keycode +(6[7-9]|7[0-6]) ' || echo "(no keycodes 67..76)"
    else
        echo "(xmodmap unavailable)"
    fi
}
show_prop() {
    if command -v xprop >/dev/null 2>&1; then
        echo "-- root property _NX300M_MODE_DIAL_ORIGINAL_V1 --"
        xprop -root _NX300M_MODE_DIAL_ORIGINAL_V1 2>&1 || true
    else
        echo "(xprop unavailable)"
    fi
}

echo "helper=$HELPER"
echo "DISPLAY=$DISPLAY_VALUE action=$action"
echo "before:"
show_map
show_prop
"$HELPER" "$action"
rc=$?
echo "helper_rc=$rc"
echo "after:"
show_map
show_prop
exit "$rc"
