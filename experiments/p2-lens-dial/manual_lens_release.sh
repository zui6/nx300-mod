#!/bin/sh
# NX300 (firmware 1.45) APPPREF_B_ENABLE_NO_LENS_RELEASE.
# Adapted from nx300m-mod/mod/deployment/manual_lens_release.sh (NX300M 1.15).
# NX300 1.45 check (offline, from the camera rootfs dump):
#   /usr/lib/libprefman.so metadata: APPPREF_B_ENABLE_NO_LENS_RELEASE
#   offset 0x30c, size 4; /usr/bin/prefman speaks the same
#   "get|set 1 <offset> l [value]" syntax.
# This only changes the stock shared-RAM preference (never calls `prefman save`),
# and verifies the offset name and the readback value before reporting success.
set -eu
PATH=/bin:/usr/bin:/sbin:/usr/sbin
export PATH
action=${1:-status}
[ "$#" -le 1 ] || exit 64
case $action in status|enable|disable) ;; *) echo 'usage: manual_lens_release.sh [status|enable|disable]' >&2; exit 64 ;; esac
[ -x /usr/bin/prefman ] || { echo 'stock prefman is unavailable' >&2; exit 69; }

# NX300 is BusyBox v1.20.2. Detect which timeout invocation it accepts
# (`timeout -t SECS CMD` on old BusyBox, `timeout SECS CMD` on newer builds),
# and fall back to running prefman directly if no timeout applet is present.
TIMEOUT_STYLE=none
if command -v timeout >/dev/null 2>&1; then
    if timeout -t 1 true >/dev/null 2>&1; then
        TIMEOUT_STYLE=-t
    elif timeout 1 true >/dev/null 2>&1; then
        TIMEOUT_STYLE=posix
    fi
fi
run_timed() {
    case $TIMEOUT_STYLE in
        -t) timeout -t 3 "$@" ;;
        posix) timeout 3 "$@" ;;
        *) "$@" ;;
    esac
}

# Refuse to touch 0x30c unless this firmware's own table names it as the
# no-lens release boolean (4-byte row). Output row format:
# " 0x%08x    %04d    %s ". Do not pass this output through run_prefman's
# fail/error word filter: the full table also contains
# APPPREF_AF_FAILED_RELEASE_ENABLE.
confirm_pref_name() {
    run_timed /usr/bin/prefman info 1 2>/dev/null | grep -E \
        '0x0000030c[[:space:]]+0004[[:space:]]+APPPREF_B_ENABLE_NO_LENS_RELEASE' >/dev/null
}
confirm_pref_name || {
    echo 'prefman info 1 does not list 0x30c as APPPREF_B_ENABLE_NO_LENS_RELEASE (size 4); refusing' >&2
    exit 70
}

run_prefman() {
    # This stock CLI can exit zero after a shared-memory/semaphore error.
    # Preserve its output and do not interpret an exit code alone as success.
    if output=$(run_timed /usr/bin/prefman "$@" 2>&1); then
        case $output in *[Ff][Aa][Ii][Ll]*|*[Ee][Rr][Rr][Oo][Rr]*)
            printf '%s\n' "$output" >&2; return 1 ;;
        esac
    else
        printf '%s\n' "$output" >&2
        return 1
    fi
}
read_value() {
    run_prefman get 1 0x30c l || return 1
    # Accept one complete, mutually consistent decimal/hex boolean value.
    # NX300 prints: " value = 1 (0x00000001) " (long -> %08x).
    value=$(printf '%s\n' "$output" | sed -n \
        -e 's/^[[:space:]]*value[[:space:]]*=[[:space:]]*0[[:space:]]\{1,\}(0x0\{1,\})[[:space:]]*$/0/p' \
        -e 's/^[[:space:]]*value[[:space:]]*=[[:space:]]*1[[:space:]]\{1,\}(0x0*1)[[:space:]]*$/1/p')
    case $value in 0|1) ;; *) printf 'invalid no-lens preference response: %s\n' "$output" >&2; return 1 ;; esac
}
read_value || exit 1
before=$value
case $action in
    status) printf 'no_lens_release=%s\n' "$before"; exit 0 ;;
    enable) requested=1 ;;
    disable) requested=0 ;;
esac
if [ "$before" != "$requested" ]; then
    run_prefman set 1 0x30c l "$requested" || exit 1
fi
read_value || exit 1
[ "$value" = "$requested" ] || { printf 'no-lens preference readback differs: expected=%s actual=%s\n' "$requested" "$value" >&2; exit 1; }
printf 'no_lens_release=%s previous=%s readback=verified\n' "$value" "$before"
