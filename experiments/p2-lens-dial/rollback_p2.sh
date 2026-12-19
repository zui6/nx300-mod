#!/bin/sh
# NX300 P2 rollback: undo the RAM-only changes made by the P2 lens/dial test.
# Usage: rollback_p2.sh [original_no_lens_value]
#   original_no_lens_value: initial `manual_lens_release.sh status` value
#   (usually 0 -> calls disable; pass 1 only if the camera started at 1).
# Order: mode-dial X11 off first, then manual-lens preference back to original.
# Never calls `prefman save`. Reboot is the final fallback.
set -u
PATH=/bin:/usr/bin:/sbin:/usr/sbin
export PATH
DIR=${P2_TARGET_DIR:-/mnt/mmc/nx300m-lens-release}
HELPER=${MODE_DIAL_X11:-/mnt/mmc/nx300m-mod/bin/mode_dial_x11.arm}
DISPLAY_VALUE=${P2_DISPLAY:-${DISPLAY:-:0}}
export DISPLAY="$DISPLAY_VALUE"
LENS_ORIG=${1:-0}
case $LENS_ORIG in
    0) LENS_ACTION=disable ;;
    1) LENS_ACTION=enable ;;
    *) echo "usage: $0 [0|1]   (original no-lens preference value, default 0)" >&2; exit 64 ;;
esac
rc=0

echo "== 1) mode dial X11 restore =="
if [ -f "$HELPER" ] && [ ! -L "$HELPER" ] && [ -x "$HELPER" ]; then
    state=$(DISPLAY="$DISPLAY_VALUE" "$HELPER" status 2>&1); src=$?
    echo "mode_dial status rc=$src output=$state"
    if [ "$src" -eq 0 ] && [ "$state" = "1" ]; then
        DISPLAY="$DISPLAY_VALUE" "$HELPER" off
        orc=$?
        echo "mode_dial off rc=$orc"
        if [ "$orc" -eq 0 ]; then
            check=$(DISPLAY="$DISPLAY_VALUE" "$HELPER" status 2>&1); crc=$?
            echo "mode_dial status after off: rc=$crc output=$check (expect 0)"
            [ "$crc" -eq 0 ] && [ "$check" = "0" ] || rc=1
        else
            echo "mode dial off FAILED; reboot the camera to reset the X keymap" >&2
            rc=1
        fi
    elif [ "$src" -eq 0 ] && [ "$state" = "0" ]; then
        echo "mode dial already stock (0); nothing to restore"
    else
        echo "mode dial state unknown (rc=$src); not touching the mapping; reboot if unsure" >&2
        rc=1
    fi
else
    echo "helper missing, skip: $HELPER"
fi

echo "== 2) manual lens release -> $LENS_ORIG ($LENS_ACTION) =="
REL="$DIR/manual_lens_release.sh"
if [ -f "$REL" ] && [ ! -L "$REL" ]; then
    /bin/sh "$REL" "$LENS_ACTION"
    lrc=$?
    echo "manual_lens_release $LENS_ACTION rc=$lrc"
    [ "$lrc" -eq 0 ] || rc=1
else
    echo "release script missing, skip: $REL"
fi
echo "-- raw prefman readback (read-only) --"
/usr/bin/prefman get 1 0x30c l 2>&1 || true
echo "== rollback done rc=$rc (reboot is the final fallback; do not call prefman save) =="
exit "$rc"
