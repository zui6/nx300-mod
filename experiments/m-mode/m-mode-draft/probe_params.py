#!/usr/bin/env python3
"""PC 侧只读探针：通过相机现有 daemon 的 GET 接口观察参数 / 字段变化。

安全边界：
  * 只发 GET，不发 POST，不写任何相机内存 / 文件 / 设备。
  * 用于 Phase 1：在相机 M 档下手动改一个参数（如 EV），前后各做一次快照，
    用 diff 找出“哪个地址跟着变了”，从而确认写入目标的地址与编码。

用法（PC 上运行，不连接相机直到你手动执行）：
  python probe_params.py snapshot --base http://192.168.1.142 --out baseline.json
  # 在相机 M 档手动把 EV 从 0 调到 +1 EV，等 OSD 稳定
  python probe_params.py snapshot --base http://192.168.1.142 --out ev_plus1.json
  python probe_params.py diff baseline.json ev_plus1.json
  # 实时观察（0.5s 轮询）：
  python probe_params.py watch --base http://192.168.1.142 --seconds 30

兼容性：
  * 现有生产 daemon 只有 /api/v1/params、/api/v1/fields、/api/v1/camera/status。
  * 若实验实例（prefman 主路线，见 api_server_prefman.c.patch / prefman_ctl.c）提供
    /api/v1/params/pref，脚本会额外读取 prefman 5 字段（0x08/0x10/0x18/0x64/0x6c）
    与一致性诊断；若旧实验实例提供 /api/v1/params/candidates，也会读取诊断地址。
"""
import argparse
import json
import sys
import time
import urllib.error
import urllib.request

# 与文档/反汇编对应的候选地址（只用于 diff 高亮，不代表已确认可写）
CANDIDATES = [
    (0x4DF5B8, "tv16 (Tv x16)"),
    (0x4DF5C0, "ae_lock"),
    (0x4DF5C8, "ev? (field index 4, set_ev)"),
    (0x4DF5CC, "av_tv_sel"),
    (0x4DF5DC, "shutter den/num (index 5)"),
    (0x4DF5E0, "fno"),
    (0x4DF5E2, "aperture10 (u16, params only)"),
    (0x4DF5E4, "av16 (index 7)"),
    (0x4DF5E8, "shutter_info"),
    (0x4DF5F0, "flash (index 0x0c / 0x4b)"),
    (0x4DF648, "iso_idx (index 0x1a)"),
    (0x4DF64C, "iso_idx_third (index 0x1b)"),
    (0x4DF72C, "iso_step (index 0x57)"),
    (0x4DF8C0, "mode? (index 0xb2)"),
    (0x4DF8CC, "ev? (index 0xb3, set_ev)"),
    (0x338654, "ev global (set_ev writes here; diag only)"),
    (0x5C3890, "iso actual"),
    (0x5C3894, "iso_max actual"),
]
CAND_ADDRS = {a for a, _ in CANDIDATES}


def http_get(base, path, timeout=4.0):
    """只允许 GET，且只访问 /api/v1/ 路径。"""
    if not path.startswith("/api/v1/"):
        raise ValueError("only /api/v1/ paths are allowed")
    url = base.rstrip("/") + path
    req = urllib.request.Request(url, method="GET", headers={"Connection": "close"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return resp.status, resp.read()


def get_json(base, path, timeout=4.0, allow_404=False):
    try:
        status, data = http_get(base, path, timeout=timeout)
        return json.loads(data.decode("utf-8", "replace"))
    except urllib.error.HTTPError as exc:
        if allow_404 and exc.code == 404:
            return None
        raise


def take_snapshot(base):
    snap = {
        "captured_at": time.strftime("%Y-%m-%d %H:%M:%S"),
        "base": base,
        "read_only": True,
    }
    try:
        snap["camera_status"] = get_json(base, "/api/v1/camera/status")
    except Exception as exc:  # noqa: BLE001 - 诊断脚本保留失败原因
        snap["camera_status_error"] = repr(exc)
    try:
        snap["params"] = get_json(base, "/api/v1/params")
    except Exception as exc:  # noqa: BLE001
        snap["params_error"] = repr(exc)
    try:
        fields = get_json(base, "/api/v1/fields")
        snap["fields"] = fields
    except Exception as exc:  # noqa: BLE001
        snap["fields_error"] = repr(exc)
    cands = get_json(base, "/api/v1/params/candidates", allow_404=True)
    if cands is not None:
        snap["candidates"] = cands
    try:
        pref = get_json(base, "/api/v1/params/pref", allow_404=True)
        if pref is not None:
            snap["pref"] = pref
    except Exception as exc:  # noqa: BLE001
        snap["pref_error"] = repr(exc)
    return snap


def field_map(snap):
    out = {}
    fields = snap.get("fields") or {}
    for item in fields.get("items", []):
        try:
            out[int(item["a"])] = item
        except (KeyError, TypeError, ValueError):
            continue
    cands = snap.get("candidates") or {}
    for item in cands.get("items", []):
        try:
            addr = int(item["addr"])
        except (KeyError, TypeError, ValueError):
            continue
        if addr not in out:  # 字段表里没有的诊断地址
            out[addr] = {"a": addr, "v": item.get("value"), "n": item.get("field")}
    return out


def print_params_diff(pa, pb):
    pa = pa or {}
    pb = pb or {}
    keys = sorted(set(pa) | set(pb))
    changed = 0
    print("== /api/v1/params 差异 ==")
    for key in keys:
        va, vb = pa.get(key), pb.get(key)
        if va != vb:
            print("  %-14s %r -> %r" % (key, va, vb))
            changed += 1
    if not changed:
        print("  (无变化)")
    return changed


def print_pref_diff(sa, sb):
    pa, pb = sa.get("pref"), sb.get("pref")
    if not isinstance(pa, dict) and not isinstance(pb, dict):
        return 0
    pa = pa or {}
    pb = pb or {}
    changed = 0
    print("== /api/v1/params/pref 差异（prefman 路线） ==")
    for section in ("pref", "active"):
        a = pa.get(section) or {}
        b = pb.get(section) or {}
        for key in sorted(set(a) | set(b)):
            if a.get(key) != b.get(key):
                print("  %-7s %-14s %r -> %r" % (section, key, a.get(key), b.get(key)))
                changed += 1
    if pa.get("consistent") != pb.get("consistent"):
        print("  consistent %r -> %r" % (pa.get("consistent"), pb.get("consistent")))
        changed += 1
    if not changed:
        print("  (无变化)")
    return changed


def print_fields_diff(sa, sb):
    fa, fb = field_map(sa), field_map(sb)
    changed = 0
    print("== 字段 / 诊断地址差异 ==")
    for addr in sorted(set(fa) | set(fb)):
        ia, ib = fa.get(addr), fb.get(addr)
        va = ia.get("v") if ia else None
        vb = ib.get("v") if ib else None
        if va != vb:
            name = (ib or ia or {}).get("n") or ""
            idx = (ib or ia or {}).get("i")
            idx_s = ("i=%d " % idx) if idx is not None else ""
            print("  0x%08x  %s%-22s %r -> %r" % (addr, idx_s, name, va, vb))
            changed += 1
    if not changed:
        print("  (无变化)")
    print("== 候选地址复核（未变化的也列出） ==")
    for addr, label in CANDIDATES:
        ia, ib = fa.get(addr), fb.get(addr)
        va = ia.get("v") if ia else None
        vb = ib.get("v") if ib else None
        if va is None and vb is None:
            print("  0x%08x  --                  (两端都读不到)  %s" % (addr, label))
        elif va != vb:
            print("  0x%08x  CHANGED             %r -> %r  %s" % (addr, va, vb, label))
        else:
            print("  0x%08x  same                %r  %s" % (addr, va, label))
    return changed


def cmd_snapshot(args):
    snap = take_snapshot(args.base)
    with open(args.out, "w", encoding="utf-8") as fh:
        json.dump(snap, fh, ensure_ascii=False, indent=2)
    status = snap.get("camera_status")
    params = snap.get("params")
    fields = snap.get("fields")
    print("saved %s" % args.out)
    print("mode(status)=%s" % (status.get("mode") if isinstance(status, dict) else status))
    if isinstance(params, dict):
        keys = ["iso", "iso_max", "shutter_num", "shutter_den", "aperture10",
                "tv16", "av16", "wb", "metering", "drive"]
        print("params: " + ", ".join("%s=%s" % (k, params.get(k)) for k in keys))
    if isinstance(fields, dict):
        print("fields: pid=%s count=%s" % (fields.get("pid"), fields.get("count")))
    if "candidates" in snap:
        print("candidates endpoint: available")
    pref = snap.get("pref")
    if isinstance(pref, dict):
        p = pref.get("pref") or {}
        print("pref endpoint: mode=%s fno=%s shutter=%s evc=%s iso=%s iso_third=%s consistent=%s" %
              (pref.get("mode"), p.get("fno"), p.get("shutter"), p.get("evc"),
               p.get("iso"), p.get("iso_third"), pref.get("consistent")))
    return 0


def cmd_diff(args):
    with open(args.before, encoding="utf-8") as fh:
        sa = json.load(fh)
    with open(args.after, encoding="utf-8") as fh:
        sb = json.load(fh)
    print("A: %s (%s)" % (args.before, sa.get("captured_at")))
    print("B: %s (%s)" % (args.after, sb.get("captured_at")))
    for label, snap in (("A", sa), ("B", sb)):
        st = snap.get("camera_status")
        if isinstance(st, dict):
            print("  mode(%s)=%s" % (label, st.get("mode")))
    n1 = print_params_diff(sa.get("params"), sb.get("params"))
    n0 = print_pref_diff(sa, sb)
    n2 = print_fields_diff(sa, sb)
    print("summary: params_changed=%d pref_changed=%d fields_changed=%d" % (n1, n0, n2))
    if n2 == 0:
        print("提示：若相机端确实改了参数而字段表/诊断地址都没变，"
              "请确认参数确实已生效（OSD/照片 EXIF），并考虑该值不在字段表内。")
    return 0


def cmd_watch(args):
    prev = take_snapshot(args.base)
    print("watching %s (interval %.2fs, %.1fs) ..." % (
        args.base, args.interval, args.seconds))
    start = time.time()
    steps = 0
    while time.time() - start < args.seconds:
        time.sleep(args.interval)
        cur = take_snapshot(args.base)
        steps += 1
        pa, pb = prev.get("params") or {}, cur.get("params") or {}
        fa, fb = field_map(prev), field_map(cur)
        lines = []
        for key in sorted(set(pa) | set(pb)):
            if pa.get(key) != pb.get(key):
                lines.append("  params %-14s %r -> %r" % (key, pa.get(key), pb.get(key)))
        for addr in sorted(set(fa) | set(fb)):
            va = fa.get(addr, {}).get("v")
            vb = fb.get(addr, {}).get("v")
            if va != vb:
                name = (fb.get(addr) or fa.get(addr) or {}).get("n") or ""
                lines.append("  0x%08x %-18s %r -> %r" % (addr, name, va, vb))
        if lines:
            print("[%s] change #%d" % (time.strftime("%H:%M:%S"), steps))
            print("\n".join(lines))
        prev = cur
    print("watch finished")
    return 0


def main():
    parser = argparse.ArgumentParser(description="只读探针（GET only）")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_snap = sub.add_parser("snapshot", help="保存一次 params/fields 快照")
    p_snap.add_argument("--base", required=True)
    p_snap.add_argument("--out", required=True)
    p_snap.set_defaults(func=cmd_snapshot)

    p_diff = sub.add_parser("diff", help="比较两次快照")
    p_diff.add_argument("before")
    p_diff.add_argument("after")
    p_diff.set_defaults(func=cmd_diff)

    p_watch = sub.add_parser("watch", help="轮询并实时打印变化")
    p_watch.add_argument("--base", required=True)
    p_watch.add_argument("--seconds", type=float, default=30.0)
    p_watch.add_argument("--interval", type=float, default=0.5)
    p_watch.set_defaults(func=cmd_watch)

    args = parser.parse_args()
    try:
        return args.func(args)
    except KeyboardInterrupt:
        return 130
    except Exception as exc:  # noqa: BLE001
        print("ERROR: %r" % (exc,), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
