#!/bin/sh
# NX300 P2 camera-side installer.
# Files are first fetched by HTTP into /tmp/p2-lens-dial (wget or pipe.py deploy).
# This script re-checks MD5SUMS inside /tmp, then copies to a NEW SD directory
# (/mnt/mmc/nx300m-lens-release by default). It never overwrites a different
# existing file and never touches /mnt/mmc/nx300m-mod, autoexec.sh or system dirs.
set -u
PATH=/bin:/usr/bin:/sbin:/usr/sbin
export PATH
STAGE=${P2_STAGE_DIR:-/tmp/p2-lens-dial}
TARGET=${P2_TARGET_DIR:-/mnt/mmc/nx300m-lens-release}
case $STAGE:$TARGET in /*:/*) ;; *) echo "stage and target must be absolute" >&2; exit 64 ;; esac
[ -d "$STAGE" ] || { echo "stage directory missing: $STAGE" >&2; exit 66; }
[ -f "$STAGE/MD5SUMS" ] && [ ! -L "$STAGE/MD5SUMS" ] || { echo "MD5SUMS missing in $STAGE" >&2; exit 66; }

echo "== verify staged files against $STAGE/MD5SUMS =="
( cd "$STAGE" && md5sum -c MD5SUMS ) || { echo "staged md5 verification failed; SD untouched" >&2; exit 65; }

if [ -L "$TARGET" ] || { [ -e "$TARGET" ] && [ ! -d "$TARGET" ]; }; then
    echo "refusing non-directory or symlink target: $TARGET" >&2
    exit 73
fi
mkdir -p "$TARGET" || exit 1

file_md5() { md5sum "$1" 2>/dev/null | awk '{print $1}'; }

install_one() {
    src=$1
    dst=$2
    [ -f "$src" ] && [ ! -L "$src" ] || { echo "bad staged file: $src" >&2; return 1; }
    want=$(file_md5 "$src")
    [ -n "$want" ] || { echo "cannot hash staged file: $src" >&2; return 1; }
    if [ -L "$dst" ] || [ -e "$dst" ]; then
        if [ ! -L "$dst" ] && [ -f "$dst" ] && [ "$(file_md5 "$dst")" = "$want" ]; then
            echo "unchanged: $dst (md5 $want)"
            return 0
        fi
        echo "REFUSE overwrite (different content or non-regular file): $dst" >&2
        return 73
    fi
    cp "$src" "$dst" || return 1
    chmod 755 "$dst" || return 1
    have=$(file_md5 "$dst")
    if [ "$have" != "$want" ]; then
        echo "post-copy md5 mismatch: $dst expected=$want actual=$have" >&2
        return 74
    fi
    echo "installed: $dst (md5 $have)"
    return 0
}

rc=0
for f in manual_lens_release.sh probe_p2_readonly.sh mode_dial_ctl.sh rollback_p2.sh deploy_p2.sh; do
    install_one "$STAGE/$f" "$TARGET/$f" || { rc=$?; break; }
done
if [ "$rc" -eq 0 ]; then
    install_one "$STAGE/MD5SUMS" "$TARGET/MD5SUMS" || rc=$?
fi
sync
if [ "$rc" -ne 0 ]; then
    echo "deploy aborted rc=$rc; existing target files were not overwritten" >&2
    exit "$rc"
fi
echo "== deployed to $TARGET =="
ls -l "$TARGET"
md5sum "$TARGET"/*.sh "$TARGET/MD5SUMS" 2>/dev/null || true
echo "Next (read-only): /bin/sh $TARGET/manual_lens_release.sh status"
