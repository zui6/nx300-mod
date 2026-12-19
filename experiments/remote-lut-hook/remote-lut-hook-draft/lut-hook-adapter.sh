#!/bin/sh
# lut-hook-adapter.sh -- NX300 / 8781 远程选 LUT「无重编」适配器（草稿，未上机）
#
# 背景：旧 8781（service_revision=20261031-fn-evdev）的 nx_lut_hook_binding_ready()
# 在看不到 /var/run/nx300m-lut-ram-hook 时会把 marker 当作 preload hook 协议直接认可；
# 一旦看到 ram-hook 就按 NX300M blob（build/offsets 不同）校验并失败。
# 本脚本只在 NX300 LUT hook 真实活跃时：
#   1) 校验 /var/run/nx300m-lut-ram-hook 的 owner/starttime/root 与当前相机一致；
#   2) 保证 nx300m-lut-hook / nx300m-lut-strength 内容符合 8781 期望（root 匹配）；
#   3) 把 nx300m-lut-ram-hook 原子 rename 到 hold 文件，让 8781 走 preload 分支；
#   4) 可选 watcher：selection 变化时调用 sf-loader hot-apply 刷新 S2 取景 LUT。
#
# 用法：
#   sh lut-hook-adapter.sh status         # 只读诊断
#   sh lut-hook-adapter.sh enable         # 启用可见性适配（不启动 watcher）
#   sh lut-hook-adapter.sh disable        # 回滚：还原 marker / hold，停 watcher
#   sh lut-hook-adapter.sh watch          # 前台运行 S2 热刷新 watcher（需先 enable）
#   sh lut-hook-adapter.sh start-watch    # 后台启动 watcher
#   sh lut-hook-adapter.sh stop-watch     # 停后台 watcher
#
# 环境变量：
#   LUT_ROOT=/mnt/mmc/nx300m-mod          # 8781 期望 root；未设则从 8781 进程 environ 推导
#   SF_LOADER=/mnt/mmc/nx-t/sf-loader.arm
#   SF_BLOB=/mnt/mmc/nx-t/sf-ram.bin
#   S2_MODE=hot|off                       # hot=调用 sf-loader hot-apply；off=只看照片链（默认 hot）
#   S2_STOCK_MODE=stock|restore|none      # selection 被删 stock 时对 S2 的处理（默认 stock）
#   DRY_RUN=1                             # 只记录将执行的 sf-loader 命令
#   SLEEP_SEC=1
#
# 约束：只写 /var/run、/tmp；不写系统分区/SD；不改 autoexec/start.sh；不注入相机内存。
set -u
PATH=/bin:/usr/bin:/sbin:/usr/sbin

MARKER_HOOK=/var/run/nx300m-lut-hook
MARKER_STRENGTH=/var/run/nx300m-lut-strength
MARKER_RAM=/var/run/nx300m-lut-ram-hook
HOLD=/var/run/nx300m-lut-ram-hook.adapter-hold
STATE=/var/run/nx300m-lut-hook-adapter.state
ORIG_HOOK=/var/run/nx300m-lut-hook.adapter-orig
ORIG_STRENGTH=/var/run/nx300m-lut-strength.adapter-orig
SELECTION=/var/run/nx300m-lut-selection
LOG=/tmp/nx300m-lut-hook-adapter.log
PIDFILE=/tmp/nx300m-lut-hook-adapter.pid

ROOT_OVERRIDE=${LUT_ROOT:-}
SF_LOADER=${SF_LOADER:-/mnt/mmc/nx-t/sf-loader.arm}
SF_BLOB=${SF_BLOB:-/mnt/mmc/nx-t/sf-ram.bin}
S2_MODE=${S2_MODE:-hot}
S2_STOCK_MODE=${S2_STOCK_MODE:-stock}
SLEEP_SEC=${SLEEP_SEC:-1}
DRY_RUN=${DRY_RUN:-0}

log() { printf '%s %s\n' "$(date '+%Y-%m-%dT%H:%M:%S' 2>/dev/null || echo '?')" "$*" >>"$LOG" 2>/dev/null || :; }
say() { printf '%s\n' "$*"; }
die() { printf 'ERROR: %s\n' "$*" >&2; exit 1; }

# ---------- 基础校验/解析 ----------
mod_root_valid() {
    awk -v s="$1" 'BEGIN {
        if (length(s) < 2 || length(s) >= 160) exit 1;
        if (s !~ /^\//) exit 1;
        if (s !~ /^[A-Za-z0-9_\/.-]+$/) exit 1;
        n = split(s, a, "/");
        if (a[1] != "") exit 1;
        for (i = 2; i <= n; i++) {
            if (a[i] == "" || a[i] == "." || a[i] == "..") exit 1;
        }
        exit 0;
    }'
}

find_camera_pid() {
    for p in /proc/[0-9]*; do
        [ -r "$p/exe" ] || continue
        exe=$(readlink "$p/exe" 2>/dev/null) || continue
        case "$exe" in
            */di-camera-app-nx300|*/di-camera-app-nx300\ \(deleted\)|*/di-camera-app|*/di-camera-app\ \(deleted\))
                printf '%s\n' "${p#/proc/}"
                return 0
                ;;
        esac
    done
    return 1
}

find_server_pids() {
    for p in /proc/[0-9]*; do
        [ -r "$p/cmdline" ] || continue
        cmd=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)
        case "$cmd" in
            *nx-remote-controller*--listen*) printf '%s\n' "${p#/proc/}" ;;
        esac
    done
}

# 按 8781 内 nx_lut_data_root() 的 C 逻辑推导 configured root。
derive_root_from_pid() {
    pid=$1
    envfile="/proc/$pid/environ"
    [ -r "$envfile" ] || return 1
    src_line=$(tr '\0' '\n' < "$envfile" 2>/dev/null | grep -m1 '^NX300M_MOD_SOURCE_ROOT=')
    id_line=$(tr '\0' '\n' < "$envfile" 2>/dev/null | grep -m1 '^NX300M_MOD_SOURCE_ID=')
    mod_line=$(tr '\0' '\n' < "$envfile" 2>/dev/null | grep -m1 '^NX300M_MOD_ROOT=')
    has_src=0; has_id=0; src=; id=; modroot=
    [ -n "$src_line" ] && { has_src=1; src=${src_line#NX300M_MOD_SOURCE_ROOT=}; }
    [ -n "$id_line" ] && { has_id=1; id=${id_line#NX300M_MOD_SOURCE_ID=}; }
    [ -n "$mod_line" ] && modroot=${mod_line#NX300M_MOD_ROOT=}

    if [ "$has_src" = 0 ] && [ "$has_id" = 0 ]; then
        [ -n "$modroot" ] || modroot=/mod
        mod_root_valid "$modroot" || return 1
        printf '%s\n' "$modroot"
        return 0
    fi
    [ "$has_src" = 1 ] && [ "$has_id" = 1 ] || return 1
    [ -n "$src" ] && [ -n "$id" ] || return 1
    mod_root_valid "$src" || return 1
    [ -d "$src" ] || return 1
    canon=$(cd -P "$src" 2>/dev/null && pwd -P) || return 1
    [ "$canon" = "$src" ] || return 1
    actual=$(stat -c '%d:%i' "$src" 2>/dev/null) || return 1
    [ "$actual" = "$id" ] || return 1
    printf '%s\n' "$src"
    return 0
}

resolve_root() {
    if [ -n "$ROOT_OVERRIDE" ]; then
        printf '%s\n' "$ROOT_OVERRIDE"
        return 0
    fi
    found_pid=0
    for sp in $(find_server_pids); do
        found_pid=1
        if r=$(derive_root_from_pid "$sp"); then
            printf '%s\n' "$r"
            return 0
        fi
    done
    if [ "$found_pid" = 1 ]; then
        printf 'UNKNOWN\n'
        return 1
    fi
    # 找不到 8781 进程（例如 /proc 受限）时退回 NX300 默认
    printf '%s\n' /mnt/mmc/nx300m-mod
    return 0
}

proc_starttime() {
    [ -r "/proc/$1/stat" ] || return 1
    awk '{ sub(/^.*\) /, ""); print $20 }' "/proc/$1/stat" 2>/dev/null
}

parse_ram() {
    [ -r "$MARKER_RAM" ] || return 1
    line=$(head -n 1 "$MARKER_RAM" 2>/dev/null) || return 1
    set -- $line
    [ "$#" -eq 5 ] || return 1
    ram_owner=$1; ram_start=$2; ram_root=$3; ram_base=$4; ram_len=$5
    case "$ram_owner" in ''|*[!0-9]*) return 1 ;; esac
    case "$ram_start" in ''|*[!0-9]*) return 1 ;; esac
    case "$ram_base" in ''|*[!0-9]*) return 1 ;; esac
    case "$ram_len" in ''|*[!0-9]*) return 1 ;; esac
    mod_root_valid "$ram_root" || return 1
    return 0
}

hook_marker_matches() {
    [ -r "$MARKER_HOOK" ] || return 1
    line=$(head -n 1 "$MARKER_HOOK" 2>/dev/null) || return 1
    set -- $line
    [ "$#" -eq 2 ] && [ "$1" = "$CAM_PID" ] && [ "$2" = "$ROOT" ]
}

strength_marker_matches() {
    [ -r "$MARKER_STRENGTH" ] || return 1
    line=$(head -n 1 "$MARKER_STRENGTH" 2>/dev/null) || return 1
    set -- $line
    [ "$#" -eq 3 ] && [ "$1" = "$CAM_PID" ] && [ "$2" = "$ROOT" ] && [ "$3" = "1" ]
}

load_state() {
    STATE_CAM=; STATE_ROOT=; STATE_START=; STATE_HOOK_CREATED=0; STATE_STRENGTH_CREATED=0
    [ -r "$STATE" ] || return 1
    set -- $(head -n 1 "$STATE" 2>/dev/null)
    STATE_CAM=${1:-}; STATE_ROOT=${2:-}; STATE_START=${3:-}
    STATE_HOOK_CREATED=${4:-0}; STATE_STRENGTH_CREATED=${5:-0}
    [ -n "$STATE_CAM" ] && [ -n "$STATE_ROOT" ]
}

watcher_alive() {
    [ -r "$PIDFILE" ] || return 1
    p=$(cat "$PIDFILE" 2>/dev/null) || return 1
    case "$p" in ''|*[!0-9]*) return 1 ;; esac
    kill -0 "$p" 2>/dev/null || return 1
    tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q 'lut-hook-adapter' || return 1
    printf '%s\n' "$p"
    return 0
}

# ---------- 子命令 ----------
cmd_status() {
    CAM_PID=
    if CAM_PID=$(find_camera_pid); then :; else CAM_PID=; fi
    ROOT=$(resolve_root) || ROOT="UNKNOWN"
    say "camera_pid=${CAM_PID:-none}"
    if [ -n "$CAM_PID" ]; then
        ST=$(proc_starttime "$CAM_PID" 2>/dev/null || echo '?')
        say "camera_starttime=$ST"
    fi
    say "8781_server_pids=$(find_server_pids | tr '\n' ' ')"
    say "expected_root(8781)=$ROOT"
    if [ -n "$ROOT_OVERRIDE" ]; then say "root_source=LUT_ROOT"; else say "root_source=derived/default"; fi

    say "--- markers ---"
    for f in "$MARKER_HOOK" "$MARKER_STRENGTH" "$MARKER_RAM" "$SELECTION"; do
        if [ -r "$f" ]; then
            say "$f: $(head -n 1 "$f" 2>/dev/null)"
        else
            say "$f: (absent)"
        fi
    done
    say "hold=$HOLD $( [ -e "$HOLD" ] && echo present || echo absent )"
    say "state=$STATE $( [ -e "$STATE" ] && head -n 1 "$STATE" || echo absent )"
    say "orig_hook=$( [ -e "$ORIG_HOOK" ] && echo present || echo absent ) orig_strength=$( [ -e "$ORIG_STRENGTH" ] && echo present || echo absent )"
    if p=$(watcher_alive); then say "watcher=running pid=$p"; else say "watcher=stopped"; fi

    if parse_ram; then
        say "ram_hook: owner=$ram_owner start=$ram_start root=$ram_root base=$ram_base len=$ram_len"
        if [ -n "$CAM_PID" ] && [ "$ram_owner" = "$CAM_PID" ] && [ "$ram_start" = "$(proc_starttime "$CAM_PID" 2>/dev/null)" ] && [ "$ram_root" = "$ROOT" ]; then
            say "hook_active_for_current_camera=yes"
        else
            say "hook_active_for_current_camera=no (pid/start/root mismatch)"
        fi
    else
        say "ram_hook: absent or invalid (LUT hook not active)"
    fi
    if [ -r /var/run/nx300m-lut-status.json ]; then
        say "--- /var/run/nx300m-lut-status.json (first 400 bytes) ---"
        head -c 400 /var/run/nx300m-lut-status.json 2>/dev/null; say
    fi
}

cmd_enable() {
    CAM_PID=$(find_camera_pid) || die "di-camera-app-nx300 not found"
    ROOT=$(resolve_root) || die "cannot derive 8781 root (check /proc/<8781pid>/environ or pass LUT_ROOT)"
    mod_root_valid "$ROOT" || die "invalid 8781 root: $ROOT"
    ST=$(proc_starttime "$CAM_PID") || die "cannot read camera starttime"

    if [ -f "$STATE" ] && load_state; then
        if [ "$STATE_CAM" = "$CAM_PID" ] && [ "$STATE_ROOT" = "$ROOT" ] && [ "$STATE_START" = "$ST" ]; then
            if [ -f "$MARKER_RAM" ]; then mv -f "$MARKER_RAM" "$HOLD" || die "cannot refresh hold"; fi
            say "already enabled: cam=$CAM_PID root=$ROOT start=$ST hold=$( [ -e "$HOLD" ] && echo present || echo absent )"
            return 0
        fi
        say "stale adapter state found (cam/start/root changed); releasing old state first"
        cmd_disable >/dev/null 2>&1 || true
    fi

    [ -f "$MARKER_RAM" ] || die "no $MARKER_RAM: NX300 LUT hook is not active (select a LUT from panel/boot first)"
    parse_ram || die "invalid $MARKER_RAM content"
    [ "$ram_owner" = "$CAM_PID" ] || die "ram-hook owner=$ram_owner != camera_pid=$CAM_PID"
    [ "$ram_start" = "$ST" ] || die "stale ram-hook starttime=$ram_start != camera_start=$ST"
    [ "$ram_root" = "$ROOT" ] || die "root mismatch: loader=$ram_root vs 8781=$ROOT (no-recompile path blocked; see plan option B)"

    hook_created=0
    if ! hook_marker_matches; then
        if [ -f "$MARKER_HOOK" ]; then cp -p "$MARKER_HOOK" "$ORIG_HOOK" 2>/dev/null || :; else hook_created=1; fi
        printf '%s %s\n' "$CAM_PID" "$ROOT" >"$MARKER_HOOK.tmp.$$" \
            && mv "$MARKER_HOOK.tmp.$$" "$MARKER_HOOK" || die "cannot write $MARKER_HOOK"
    fi
    strength_created=0
    if ! strength_marker_matches; then
        if [ -f "$MARKER_STRENGTH" ]; then cp -p "$MARKER_STRENGTH" "$ORIG_STRENGTH" 2>/dev/null || :; else strength_created=1; fi
        printf '%s %s 1\n' "$CAM_PID" "$ROOT" >"$MARKER_STRENGTH.tmp.$$" \
            && mv "$MARKER_STRENGTH.tmp.$$" "$MARKER_STRENGTH" || die "cannot write $MARKER_STRENGTH"
    fi

    mv -f "$MARKER_RAM" "$HOLD" || die "cannot move $MARKER_RAM to $HOLD"
    printf '%s %s %s %s %s\n' "$CAM_PID" "$ROOT" "$ST" "$hook_created" "$strength_created" >"$STATE" \
        || die "cannot write $STATE"
    log "enabled cam=$CAM_PID root=$ROOT start=$ST hook_created=$hook_created strength_created=$strength_created"
    say "enabled: cam=$CAM_PID root=$ROOT start=$ST (ram-hook moved to hold)"
    say "verify (PC): curl -s http://<cam>:8781/api/v1/looks   # expect hook.ready=true, root_matches=true, selectable=true"
}

stop_watch_quiet() {
    if p=$(watcher_alive); then
        kill "$p" 2>/dev/null || true
        i=0
        while [ "$i" -lt 10 ] && kill -0 "$p" 2>/dev/null; do sleep 0.2 2>/dev/null || sleep 1; i=$((i+1)); done
    fi
    rm -f "$PIDFILE" 2>/dev/null || true
}

cmd_disable() {
    stop_watch_quiet
    STATE_CAM=; STATE_ROOT=; STATE_START=; STATE_HOOK_CREATED=0; STATE_STRENGTH_CREATED=0
    had_state=0
    CAM_PID=; ROOT=
    if load_state; then had_state=1; CAM_PID=$STATE_CAM; ROOT=$STATE_ROOT; fi

    # 1) restore or discard hold
    if [ -f "$HOLD" ]; then
        hook_present=0
        [ -r "$MARKER_HOOK" ] && hook_present=1
        if [ "$hook_present" = 1 ] && [ -n "$ROOT" ] && hook_marker_matches; then
            if [ -f "$MARKER_RAM" ]; then
                # loader republished a fresh ram-hook; old hold is stale
                rm -f "$HOLD"
                log "disable: fresh ram-hook present; discarded stale hold"
            else
                mv "$HOLD" "$MARKER_RAM" 2>/dev/null || die "cannot restore $MARKER_RAM from hold"
                log "disable: restored ram-hook from hold"
            fi
        else
            rm -f "$HOLD"
            log "disable: hook marker absent/changed; discarded hold"
        fi
    fi

    # 2) restore hook/strength markers if we changed them
    if [ -f "$ORIG_HOOK" ]; then
        if [ -f "$MARKER_HOOK" ]; then mv -f "$ORIG_HOOK" "$MARKER_HOOK" 2>/dev/null || :; else rm -f "$ORIG_HOOK"; fi
    elif [ "$had_state" = 1 ] && [ "$STATE_HOOK_CREATED" = 1 ] && [ -n "${CAM_PID:-}" ]; then
        if hook_marker_matches; then rm -f "$MARKER_HOOK"; fi
    fi
    if [ -f "$ORIG_STRENGTH" ]; then
        if [ -f "$MARKER_STRENGTH" ]; then mv -f "$ORIG_STRENGTH" "$MARKER_STRENGTH" 2>/dev/null || :; else rm -f "$ORIG_STRENGTH"; fi
    elif [ "$had_state" = 1 ] && [ "$STATE_STRENGTH_CREATED" = 1 ] && [ -n "${CAM_PID:-}" ]; then
        if strength_marker_matches; then rm -f "$MARKER_STRENGTH"; fi
    fi
    rm -f "$MARKER_HOOK.tmp.$$" "$MARKER_STRENGTH.tmp.$$" 2>/dev/null || true

    # 3) clear state / originals
    rm -f "$STATE" "$ORIG_HOOK" "$ORIG_STRENGTH" 2>/dev/null || true
    log "disabled"
    say "disabled: hold=$( [ -e "$HOLD" ] && echo present || echo absent ) state=$( [ -e "$STATE" ] && echo present || echo absent )"
}

# 释放 adapter hold（相机 hook 被 loader restore / 相机重启 / pid 变了）
release_hold() {
    reason=$1
    rm -f "$HOLD" "$STATE" "$ORIG_HOOK" "$ORIG_STRENGTH" 2>/dev/null || true
    log "released hold: $reason"
}

run_sf() {
    label=$1
    shift
    if [ ! -x "$SF_LOADER" ]; then
        log "s2 skip ($label): loader not executable: $SF_LOADER"
        return 127
    fi
    if [ ! -f "$SF_BLOB" ]; then
        log "s2 skip ($label): blob missing: $SF_BLOB"
        return 127
    fi
    if [ "$DRY_RUN" = 1 ]; then
        log "s2 dry-run ($label): $SF_LOADER $*"
        return 0
    fi
    out=$("$SF_LOADER" "$@" 2>&1)
    rc=$?
    last=$(printf '%s\n' "$out" | tail -n 1)
    log "s2 $label rc=$rc $last"
    return $rc
}

s2_resident() {
    # loader 的 state_path(): /var/run/nx300m-smartfilter-<pid>.state
    [ -f "/var/run/nx300m-smartfilter-$1.state" ]
}

signal_selection() {
    cam=$1
    if [ ! -r "$SELECTION" ]; then
        printf 'stock\n'
        return 0
    fi
    line=$(head -n 1 "$SELECTION" 2>/dev/null | tr -d '\r')
    set -- $line
    gen=${1:-}; path=${2:-}; st=${3:-100}
    case "$gen" in ''|*[!0-9]*) printf 'invalid\n'; return 0 ;; esac
    case "$st" in ''|*[!0-9]*) printf 'invalid\n'; return 0 ;; esac
    if [ "$st" -gt 100 ] 2>/dev/null; then printf 'invalid\n'; return 0; fi
    case "$path" in
        "$ROOT"/looks/*/table.d4lut)
            id=${path#"$ROOT"/looks/}
            id=${id%/table.d4lut}
            case "$id" in ''|*[!A-Za-z0-9._-]*) printf 'invalid\n'; return 0 ;; esac
            ;;
        *) printf 'invalid\n'; return 0 ;;
    esac
    printf 'look|%s|%s|%s|%s\n' "$gen" "$st" "$id" "$path"
}

cmd_watch() {
    ROOT=$(resolve_root) || die "cannot derive 8781 root"
    last_sig=
    log "watcher start root=$ROOT s2_mode=$S2_MODE stock_mode=$S2_STOCK_MODE dry_run=$DRY_RUN sleep=$SLEEP_SEC"
    while :; do
        sleep "$SLEEP_SEC" 2>/dev/null || sleep 1

        # 1) 处理 hold/state 生命周期（依赖当前相机）
        if [ -f "$STATE" ]; then
            if load_state; then
                cam_now=$(find_camera_pid 2>/dev/null) || cam_now=
                if [ -z "$cam_now" ] || [ "$cam_now" != "$STATE_CAM" ] || [ "$(proc_starttime "$cam_now" 2>/dev/null)" != "$STATE_START" ]; then
                    release_hold "camera pid/start changed (state=$STATE_CAM/$STATE_START now=${cam_now:-none})"
                    last_sig=
                    continue
                fi
                if [ ! -f "$MARKER_HOOK" ] && [ ! -f "$MARKER_RAM" ]; then
                    release_hold "hook marker removed (loader restore or reboot)"
                    last_sig=
                    continue
                fi
                if [ -f "$MARKER_RAM" ]; then
                    mv -f "$MARKER_RAM" "$HOLD" && log "ram-hook republished by loader; moved to hold"
                fi
            fi
        fi

        cam=$(find_camera_pid 2>/dev/null) || continue
        sig=$(signal_selection "$cam")
        if [ "$sig" = "$last_sig" ]; then continue; fi

        if [ ! -f "$STATE" ]; then
            log "selection changed ($sig) but adapter not enabled; no S2 action"
            last_sig=$sig
            continue
        fi

        if [ "$S2_MODE" != "hot" ]; then
            log "selection changed ($sig); S2_MODE=$S2_MODE -> no S2 action"
            last_sig=$sig
            continue
        fi

        if ! s2_resident "$cam"; then
            # 不调用 hot-apply：hot-eligible 不成立时 loader 会回退到停线程 full apply，风险高
            log "s2 skip: no resident S2 state /var/run/nx300m-smartfilter-$cam.state (avoid full stop-based apply)"
            last_sig=$sig
            continue
        fi

        case "$sig" in
            stock)
                case "$S2_STOCK_MODE" in
                    none) log "s2 stock: S2_STOCK_MODE=none (untouched)"; rc=0 ;;
                    restore)
                        run_sf "restore" restore --pid "$cam" --blob "$SF_BLOB"; rc=$?
                        ;;
                    *)
                        run_sf "stock" stock --pid "$cam" --blob "$SF_BLOB"; rc=$?
                        ;;
                esac
                ;;
            invalid)
                log "selection invalid/unreadable; no S2 action"
                rc=0
                ;;
            look|*)
                # look|gen|strength|id|path
                old_ifs=$IFS; IFS='|'
                set -- $sig
                IFS=$old_ifs
                _kind=$1; _gen=$2; _st=$3; _id=$4; _path=$5
                if [ "$_st" = 0 ]; then
                    # strength=0 不满足 hot_transaction，回退会触发停线程 apply；这里跳过并记日志
                    log "s2 skip: strength=0 for $_id (hot-apply would fall back to stop-based apply)"
                    rc=0
                else
                    run_sf "hot-apply $_id gen=$_gen strength=$_st" \
                        hot-apply --pid "$cam" --blob "$SF_BLOB" --table "$_path" --look "$_id" --strength "$_st"
                    rc=$?
                fi
                ;;
        esac

        if [ "$rc" -eq 3 ]; then
            # control lock busy：下一轮重试，不推进 last_sig
            log "s2 busy (rc=3); will retry next tick"
        else
            last_sig=$sig
        fi
    done
}

cmd_start_watch() {
    if p=$(watcher_alive); then
        say "watcher already running pid=$p"
        return 0
    fi
    ( sh "$0" watch >>"$LOG" 2>&1 </dev/null & echo $! >"$PIDFILE" ) || die "cannot start watcher"
    sleep 1 2>/dev/null || :
    if p=$(watcher_alive); then say "watcher started pid=$p log=$LOG"; else rm -f "$PIDFILE"; die "watcher failed to stay running (see $LOG)"; fi
}

cmd_stop_watch() {
    if p=$(watcher_alive); then
        stop_watch_quiet
        say "watcher stopped (was pid=$p)"
    else
        rm -f "$PIDFILE" 2>/dev/null || true
        say "watcher not running"
    fi
}

cmd_help() {
    sed -n '2,36p' "$0" 2>/dev/null || say "see header comments in $0"
}

case "${1:-status}" in
    status) cmd_status ;;
    enable) cmd_enable ;;
    disable) cmd_disable ;;
    watch) cmd_watch ;;
    start-watch) cmd_start_watch ;;
    stop-watch) cmd_stop_watch ;;
    help|-h|--help) cmd_help ;;
    *) die "unknown command: $1 (use status|enable|disable|watch|start-watch|stop-watch|help)" ;;
esac
