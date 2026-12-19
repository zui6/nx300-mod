#!/usr/bin/env python3
"""NX300（1.45）M 档远程调参：prefman 路线 PC 侧验证/执行脚本草稿。

安全边界（写死在脚本里）：
  * 只调用相机已有的 `/usr/bin/prefman get|set 1 <offset> l [value]` 与
    `/usr/bin/st key mode smart|m`；绝不调用 `prefman save/save_file/reset/load/
    load_file/deinit`，也不执行 `prefman.sh --stop`。
  * 默认 dry-run：不加 `--commit --confirm` 不会执行任何写命令。
  * 单字段、仅 M 档（sysfs == 9）、写前读全量快照并校验 prefman 与
    `/api/v1/params` 一致、写后回读 prefman + `/api/v1/params` + `/api/v1/fields`
    + 转盘模式，失败自动恢复原值并回读。
  * 仅通过 telnet 23 发送只读查询与受护栏的单条写命令；HTTP 只发 GET 做验证。
  * 每轮结束前恢复到原值；不要把重启当作回滚（关机流程可能触发 prefman save，
    见 out/m-mode-prefman-design.md §11）。

只读实测基线（2026-12-19 强断电恢复后，M 档）：
  * ISO 3200（prefman 0x64=6 / 0x6c=16，fields iso_idx@0x4df648=6）
  * 光圈 F3.5（prefman 0x08=58 / av16=58 / aperture10=35）
  * 快门 1/60（prefman 0x10=96 / tv16=96 / fields shutter_info@0x4df5e8=96）
  * EV 语义待确认：prefman 0x18=17、fields 0x4df5c4=17、fields ev@0x4df5c8=1；
    OSD EV 指针 +2.7 EV（+3 左一格）；不写 EV。
  * 旧基线 1/50（tv16=91）仅为断电前历史数据，不再作为当前基线。

用法（在 PC 上运行；不连接相机直到你手动执行）：
  python prefman_tune.py status --host 192.168.1.142
  python prefman_tune.py dump   --host 192.168.1.142 --out baseline_pref_dump.txt
  python prefman_tune.py set --host 192.168.1.142 --field iso --value 1600
  python prefman_tune.py set --host 192.168.1.142 --field iso --value 1600 --commit --confirm
  python prefman_tune.py set --host 192.168.1.142 --field av16 --value F4.0  --commit --confirm
  python prefman_tune.py set --host 192.168.1.142 --field tv16 --value 1/60  --commit --confirm
"""
import argparse
import json
import os
import re
import socket
import sys
import time
import urllib.error
import urllib.request

# ---- 常量：与 daemon/prefman_ctl.c 及 out/m-mode-prefman-design.md 保持一致 ----

OFF_FNO = 0x08
OFF_SHUTTER = 0x10
OFF_EVC = 0x18
OFF_ISO = 0x64
OFF_ISO_THIRD = 0x6C

FIELD_TO_OFFSET = {
    "iso": OFF_ISO,
    "av16": OFF_FNO,
    "tv16": OFF_SHUTTER,
}

AV_VALUES = [41, 48, 53, 58, 64, 69, 75, 80, 85, 91,
             96, 101, 107, 112, 117, 123, 128, 133, 139, 144]
AV_NAMES = ["F2.4", "F2.8", "F3.2", "F3.5", "F4.0", "F4.5", "F5.0", "F5.6",
            "F6.3", "F7.1", "F8.0", "F9.0", "F10", "F11", "F13", "F14",
            "F16", "F18", "F20", "F22"]

TV_VALUES = [-80, -80, -75, -69, -64, -59, -53, -48, -43, -37,
             -32, -27, -21, -16, -11, -5, 0, 5, 11, 16,
             21, 27, 32, 37, 43, 48, 53, 59, 64, 69,
             75, 80, 85, 91, 96, 101, 107, 112, 117, 123,
             128, 133, 139, 144, 149, 155, 160, 165, 171, 176,
             181, 187, 192, 197, 202]
TV_NAMES = ["Bulb", "30s", "25s", "20s", "15s", "13s", "10s", "8s", "6s", "5s",
            "4s", "3s", "2.5s", "2s", "1.6s", "1.3s", "1s", "0.8s", "0.6s", "0.5s",
            "0.4s", "0.3s", "1/4", "1/5", "1/6", "1/8", "1/10", "1/13", "1/15", "1/20",
            "1/25", "1/30", "1/40", "1/50", "1/60", "1/80", "1/100", "1/125",
            "1/160", "1/200", "1/250", "1/320", "1/400", "1/500", "1/640", "1/800",
            "1/1000", "1/1250", "1/1600", "1/2000", "1/2500", "1/3200", "1/4000",
            "1/5000", "1/6000"]

ISO_NAMES = ["AUTO", "100", "200", "400", "800", "1600", "3200", "6400",
             "12800", "25600"]
ISO_THIRD_NAMES = ["AUTO", "100", "125", "160", "200", "250", "320", "400",
                   "500", "640", "800", "1000", "1250", "1600", "2000", "2500",
                   "3200", "4000", "5000", "6400", "8000", "10000", "12800",
                   "16000", "20000", "25600"]

DIAL_MODE_PATH = "/sys/devices/platform/d4keys-polled/mode"
BOUNCE_WAIT_S = 1.0
SETTLE_S = 1.8
AUTO_CHECK_S = 0.4

# /api/v1/fields 实际输出的地址（用于显示/交叉校验）
FIELD_ADDRS = {
    0x4DF5C4: "ev_neighbor?",
    0x4DF5C8: "ev",
    0x4DF5E4: "av16",
    0x4DF5E8: "shutter_info",
    0x4DF648: "iso_idx",
    0x4DF64C: "iso_idx_third",
    0x4DF8CC: "ev_b3?",
}
# 不在 /api/v1/fields 输出中的地址：只做说明，不做硬编码相等校验
FIELD_ADDRS_NOT_EXPOSED = {
    0x4DF5B8: "tv16 仅 params.c 内部读取；请用 /api/v1/params.tv16",
    0x5C3890: "iso_actual；请用 /api/v1/params.iso",
}


# ---- 小工具 ----

def iso_to_index(iso):
    for i in range(1, len(ISO_NAMES)):
        if int(ISO_NAMES[i]) == iso:
            return i
    return -1


def iso_to_third(iso):
    for i in range(1, len(ISO_THIRD_NAMES)):
        if int(ISO_THIRD_NAMES[i]) == iso:
            return i
    return -1


def av_name(av16):
    if av16 in AV_VALUES:
        return AV_NAMES[AV_VALUES.index(av16)]
    return "?"


def tv_name(tv16):
    # 跳过索引 0（Bulb/-80），-80 显示为 30s
    for i in range(1, len(TV_VALUES)):
        if TV_VALUES[i] == tv16:
            return TV_NAMES[i]
    return "?"


def http_get_json(base, path, timeout=4.0):
    if not path.startswith("/api/v1/"):
        raise ValueError("only /api/v1/ paths are allowed")
    req = urllib.request.Request(base.rstrip("/") + path, method="GET",
                                 headers={"Connection": "close"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8", "replace"))


class TelnetError(RuntimeError):
    pass


class TelnetShell:
    """极简 telnet 命令执行器（仅用于相机 root bash；只读 + 受护栏单条写命令）。"""

    IAC = 255
    WILL = 251
    WONT = 252
    DO = 253
    DONT = 254
    SB = 250
    SE = 240

    def __init__(self, host, port=23, timeout=8.0):
        self.host = host
        self.port = port
        self.timeout = timeout
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.seq = 0
        self._pending = b""

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def _filter_iac(self, data):
        buf = self._pending + data
        self._pending = b""
        out = bytearray()
        i = 0
        n = len(buf)
        while i < n:
            b = buf[i]
            if b == self.IAC:
                if i + 1 >= n:
                    self._pending = buf[i:]
                    break
                cmd = buf[i + 1]
                if cmd in (self.WILL, self.WONT, self.DO, self.DONT):
                    if i + 2 >= n:
                        self._pending = buf[i:]
                        break
                    opt = buf[i + 2]
                    if cmd == self.DO:
                        self.sock.sendall(bytes([self.IAC, self.WONT, opt]))
                    elif cmd == self.WILL:
                        self.sock.sendall(bytes([self.IAC, self.DONT, opt]))
                    i += 3
                elif cmd == self.SB:
                    j = buf.find(bytes([self.IAC, self.SE]), i + 2)
                    if j < 0:
                        self._pending = buf[i:]
                        break
                    i = j + 2
                elif cmd == self.IAC:
                    out.append(self.IAC)
                    i += 2
                else:
                    i += 2
            else:
                out.append(b)
                i += 1
        return bytes(out)

    def run(self, cmd, timeout=None):
        timeout = timeout or self.timeout
        self.seq += 1
        marker = "__NXT_M%d__" % self.seq
        payload = cmd + "; echo; echo " + marker + "\n"
        self.sock.sendall(payload.encode("ascii", "replace"))
        raw = b""
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                chunk = self.sock.recv(4096)
            except socket.timeout:
                break
            if not chunk:
                raise TelnetError("telnet closed while running: %r" % (cmd,))
            raw += self._filter_iac(chunk)
            text = raw.decode("utf-8", "replace").replace("\r\n", "\n").replace("\r", "\n")
            pat = "\n" + marker + "\n"
            if pat in text:
                before = text.split(pat, 1)[0]
                # 去掉被 tty 回显的命令行（一定含 marker）
                lines = [ln for ln in before.split("\n") if marker not in ln]
                return "\n".join(lines)
        raise TelnetError("timeout waiting for marker of: %r" % (cmd,))


def parse_prefman_value(out):
    m = re.search(r"value\s*=\s*(-?\d+)", out)
    if m:
        return int(m.group(1))
    m = re.search(r"value\s*=\s*[^(]*\(0x([0-9a-fA-F]+)\)", out)
    if m:
        return int(m.group(1), 16)
    m = re.search(r"\(0x([0-9a-fA-F]+)\)", out)
    if m:
        return int(m.group(1), 16)
    raise ValueError("cannot parse prefman output: %r" % (out,))


def parse_last_int(out):
    nums = re.findall(r"-?\d+", out)
    if not nums:
        raise ValueError("no integer in output: %r" % (out,))
    return int(nums[-1])


def read_pref_all(tn):
    res = {}
    raw = {}
    for key, off in (("fno", OFF_FNO), ("shutter", OFF_SHUTTER),
                     ("evc", OFF_EVC), ("iso", OFF_ISO),
                     ("iso_third", OFF_ISO_THIRD)):
        out = tn.run("/usr/bin/prefman get 1 0x%02x l" % off)
        raw[key] = out
        res[key] = parse_prefman_value(out)
    return res, raw


def read_state(host, http_port=80, telnet_port=23, tn=None, timeout=8.0):
    own = tn is None
    if tn is None:
        tn = TelnetShell(host, telnet_port, timeout)
    try:
        mode_out = tn.run("cat " + DIAL_MODE_PATH)
        mode = parse_last_int(mode_out)
        pref, pref_raw = read_pref_all(tn)
    finally:
        if own:
            tn.close()
    base = "http://%s:%d" % (host, http_port)
    state = {"host": host, "mode": mode, "pref": pref, "pref_raw": pref_raw,
             "http": {}}
    for name, path in (("info", "/api/v1/camera/info"),
                       ("params", "/api/v1/params"),
                       ("fields", "/api/v1/fields"),
                       ("camera_status", "/api/v1/camera/status")):
        try:
            state["http"][name] = http_get_json(base, path)
        except Exception as exc:  # noqa: BLE001 - 诊断脚本保留原因
            state["http"][name + "_error"] = repr(exc)
    return state


def field_map(state):
    out = {}
    fields = (state.get("http") or {}).get("fields") or {}
    for item in fields.get("items", []):
        try:
            out[int(item["a"])] = int(item["v"])
        except (KeyError, TypeError, ValueError):
            continue
    return out


def check_consistent(state, verbose=True):
    """检查可写字段 (ISO/Av/Tv) 的 prefman 与生效值是否一致，并报告 EV 状态。

    返回 (core_ok, problems, ev_info)：
      * core_ok 仅覆盖可写的 ISO/Av/Tv（prefman 0x08/0x10/0x64/0x6c 与
        /api/v1/params、/api/v1/fields 中实际存在的项）；
      * EV（prefman 0x18 vs fields ev@0x4df5c8）语义未定，作为
        informational/pending 项单独报告，不计入 core_ok，也不假报 overall 一致；
      * /api/v1/fields 不输出 0x4df5b8 / 0x5c3890，不做硬编码相等校验。
    """
    pref = state.get("pref") or {}
    params = (state.get("http") or {}).get("params") or {}
    fields = field_map(state)
    problems = []

    if params.get("av16") != pref.get("fno"):
        problems.append("av16: pref.fno=%r != params.av16=%r" %
                        (pref.get("fno"), params.get("av16")))
    if params.get("tv16") != pref.get("shutter"):
        problems.append("tv16: pref.shutter=%r != params.tv16=%r" %
                        (pref.get("shutter"), params.get("tv16")))
    iso = params.get("iso")
    wi = iso_to_index(iso) if isinstance(iso, int) else -1
    ti = iso_to_third(iso) if isinstance(iso, int) else -1
    if ti < 1:
        problems.append("active iso=%r not in 1/3 table" % (iso,))
    else:
        if pref.get("iso_third") != ti:
            problems.append("iso_third: pref=%r != expected %d (for iso=%r)" %
                            (pref.get("iso_third"), ti, iso))
        if wi >= 1 and pref.get("iso") != wi:
            problems.append("iso: pref=%r != expected %d (for iso=%r)" %
                            (pref.get("iso"), wi, iso))
    # fields 交叉（仅校验 /api/v1/fields 实际输出的地址）
    if fields:
        if 0x4DF5E4 in fields and fields[0x4DF5E4] != pref.get("fno"):
            problems.append("fields av16@0x4df5e4=%r != pref.fno=%r" %
                            (fields[0x4DF5E4], pref.get("fno")))
        # 0x4df5e8 名为 shutter_info，实测其值等于 tv16/pref.shutter；存在则交叉校验
        if 0x4DF5E8 in fields and fields[0x4DF5E8] != pref.get("shutter"):
            problems.append("fields shutter_info@0x4df5e8=%r != pref.shutter=%r" %
                            (fields[0x4DF5E8], pref.get("shutter")))
        if 0x4DF648 in fields and fields[0x4DF648] != pref.get("iso"):
            problems.append("fields iso_idx@0x4df648=%r != pref.iso=%r" %
                            (fields[0x4DF648], pref.get("iso")))
        if 0x4DF64C in fields and fields[0x4DF64C] != pref.get("iso_third"):
            problems.append("fields iso_idx_third@0x4df64c=%r != pref.iso_third=%r" %
                            (fields[0x4DF64C], pref.get("iso_third")))
        # 注：0x4df5b8 不在 /api/v1/fields 输出中（params.c 内部读取 tv16），
        #     0x5c3890 也不在输出中；分别以 params.tv16 / params.iso 为准。

    core_ok = (len(problems) == 0)

    # EV 仅作信息/待确认项：prefman 0x18 与 fields ev@0x4df5c8 的映射尚未确认。
    ev_info = {
        "pref_evc_0x18": pref.get("evc"),
        "fields_ev_0x4df5c8": fields.get(0x4DF5C8) if fields else None,
        "fields_0x4df5c4": fields.get(0x4DF5C4) if fields else None,
        "fields_ev_b3_0x4df8cc": fields.get(0x4DF8CC) if fields else None,
        "confirmed": False,
        "status": "unknown",
        "note": "EV semantics pending",
    }
    evc = ev_info["pref_evc_0x18"]
    fev = ev_info["fields_ev_0x4df5c8"]
    fnb = ev_info["fields_0x4df5c4"]
    if evc is not None and fev is not None:
        if evc == fev:
            ev_info["confirmed"] = True
            ev_info["status"] = "match_0x4df5c8"
            ev_info["note"] = "prefman 0x18 == fields ev@0x4df5c8"
        elif fnb is not None and evc == fnb:
            ev_info["status"] = "pending_neighbor_match"
            ev_info["note"] = (
                "EV semantics undetermined: prefman 0x18=%r matches unannotated "
                "fields 0x4df5c4=%r, but fields ev@0x4df5c8=%r differs" %
                (evc, fnb, fev))
        else:
            ev_info["status"] = "pending_mismatch"
            ev_info["note"] = (
                "EV semantics undetermined: prefman 0x18=%r vs fields "
                "ev@0x4df5c8=%r vs fields 0x4df5c4=%r" % (evc, fev, fnb))

    if verbose:
        if problems:
            for p in problems:
                print("  INCONSISTENT: " + p)
        else:
            print("  core consistent: true (iso/av/tv)")
        if ev_info["confirmed"]:
            print("  ev: confirmed (prefman 0x18=%r == fields ev@0x4df5c8=%r)" %
                  (evc, fev))
        else:
            print("  ev: PENDING (informational only, semantics undetermined): "
                  "prefman 0x18=%r, fields ev@0x4df5c8=%r, fields 0x4df5c4=%r, "
                  "fields 0x4df8cc=%r" %
                  (evc, fev, fnb, ev_info["fields_ev_b3_0x4df8cc"]))
            print("  ev note: " + ev_info["note"])
        overall = core_ok and ev_info["confirmed"]
        print("  consistent: %s (core=%s, ev=%s)" % (
            "true" if overall else "false",
            "true" if core_ok else "false",
            "confirmed" if ev_info["confirmed"] else "pending"))
    return core_ok, problems, ev_info


def resolve_target(field_arg, value_str):
    """返回 (canonical_field, api_value, raw_value, label)。"""
    f = field_arg.lower()
    s = str(value_str).strip()
    if f in ("iso", "iso_idx"):
        if f == "iso_idx":
            if not re.fullmatch(r"\d+", s) or not (1 <= int(s) <= 9):
                raise ValueError("iso_idx must be 1..9")
            idx = int(s)
            return "iso", int(ISO_NAMES[idx]), idx, ISO_NAMES[idx]
        if s not in ISO_NAMES[1:]:
            raise ValueError("iso must be one whole-stop value: " + ", ".join(ISO_NAMES[1:]))
        return "iso", int(s), iso_to_index(int(s)), s
    if f in ("av16", "aperture"):
        if s.upper() in [n.upper() for n in AV_NAMES]:
            idx = [n.upper() for n in AV_NAMES].index(s.upper())
            return "av16", AV_VALUES[idx], AV_VALUES[idx], AV_NAMES[idx]
        if re.fullmatch(r"-?\d+", s) and int(s) in AV_VALUES:
            v = int(s)
            return "av16", v, v, av_name(v)
        raise ValueError("av16 must be in NX300 table: " + ", ".join(AV_NAMES))
    if f in ("tv16", "shutter"):
        if s in TV_NAMES[1:]:
            idx = TV_NAMES.index(s)
            return "tv16", TV_VALUES[idx], TV_VALUES[idx], TV_NAMES[idx]
        if re.fullmatch(r"-?\d+", s):
            v = int(s)
            if v == -80:
                raise ValueError("-80 (Bulb/30s) is excluded in this draft")
            if v in TV_VALUES and -75 <= v <= 202:
                return "tv16", v, v, tv_name(v)
        raise ValueError("tv16 must be in allowed shutter table (-80/Bulb excluded): " +
                         ", ".join(TV_NAMES[2:]))
    raise ValueError("field must be iso, av16 or tv16 (aliases: aperture, shutter)")


def active_value(state, field):
    params = (state.get("http") or {}).get("params") or {}
    if field == "iso":
        return params.get("iso")
    if field == "av16":
        return params.get("av16")
    if field == "tv16":
        return params.get("tv16")
    return None


def pref_value(state, field):
    pref = state.get("pref") or {}
    if field == "iso":
        return pref.get("iso")
    if field == "av16":
        return pref.get("fno")
    if field == "tv16":
        return pref.get("shutter")
    return None


def print_state(state):
    pref = state.get("pref") or {}
    params = (state.get("http") or {}).get("params") or {}
    info = (state.get("http") or {}).get("info") or {}
    fields = field_map(state)
    print("camera: %r fw=%r  dial_mode=%r (9=M)" %
          (info.get("model"), info.get("fw_ver"), state.get("mode")))
    print("prefman: fno=%r (%s) shutter=%r (%s) evc=%r iso=%r (%s) iso_third=%r (%s)" % (
        pref.get("fno"), av_name(pref.get("fno")),
        pref.get("shutter"), tv_name(pref.get("shutter")),
        pref.get("evc"),
        pref.get("iso"), ISO_NAMES[pref["iso"]] if isinstance(pref.get("iso"), int) and 0 <= pref["iso"] < len(ISO_NAMES) else "?",
        pref.get("iso_third"),
        ISO_THIRD_NAMES[pref["iso_third"]] if isinstance(pref.get("iso_third"), int) and 0 <= pref["iso_third"] < len(ISO_THIRD_NAMES) else "?"))
    if params:
        print("active:  iso=%r iso_max=%r shutter=%r/%r aperture10=%r tv16=%r av16=%r" % (
            params.get("iso"), params.get("iso_max"), params.get("shutter_num"),
            params.get("shutter_den"), params.get("aperture10"),
            params.get("tv16"), params.get("av16")))
    else:
        print("active:  (unavailable: %r)" % (state.get("http", {}).get("params_error"),))
    if fields:
        parts = []
        for a, n in sorted(FIELD_ADDRS.items()):
            if a in fields:
                parts.append("%s=0x%x:%r" % (n, a, fields[a]))
            else:
                parts.append("%s=0x%x:<not in fields>" % (n, a))
        print("fields:  " + ", ".join(parts))
        for a, desc in sorted(FIELD_ADDRS_NOT_EXPOSED.items()):
            if a in fields:
                print("fields-extra: 0x%x=%r (%s)" % (a, fields[a], desc))
            else:
                print("fields-not-exposed: 0x%x (%s)" % (a, desc))
    core_ok, _, ev_info = check_consistent(state)
    return core_ok and ev_info.get("confirmed", False)


def cmd_status(args):
    st = read_state(args.host, args.http_port, args.telnet_port, timeout=args.timeout)
    ok = print_state(st)
    # 不管 consistent 都返回 0（只读诊断）；异常 mode 给提示
    if st.get("mode") != 9:
        print("WARNING: dial mode != 9 (not M); write API will refuse")
    return 0 if ok else 0


def cmd_dump(args):
    tn = TelnetShell(args.host, args.telnet_port, args.timeout)
    try:
        out = tn.run("/usr/bin/prefman dump 1", timeout=max(args.timeout, 15.0))
    finally:
        tn.close()
    if args.out:
        with open(args.out, "w", encoding="utf-8") as fh:
            fh.write(out)
        print("saved %s (%d bytes)" % (args.out, len(out)))
    else:
        print(out)
    return 0


def save_json(path, obj):
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="utf-8") as fh:
        json.dump(obj, fh, ensure_ascii=False, indent=2)


def cmd_set(args):
    target = resolve_target(args.field, args.value)
    field, api_target, raw_target, label = target
    offset = FIELD_TO_OFFSET[field]
    dry_run = not args.commit

    if args.commit and not args.confirm:
        print("ERROR: --commit requires --confirm", file=sys.stderr)
        return 2

    tn = TelnetShell(args.host, args.telnet_port, args.timeout)
    try:
        st = read_state(args.host, args.http_port, args.telnet_port,
                        tn=tn, timeout=args.timeout)
        print_state(st)

        info = (st.get("http") or {}).get("info") or {}
        if info.get("model") != "NX300":
            print("ERROR: camera info model != NX300 (%r)" % (info.get("model"),), file=sys.stderr)
            return 3
        if "1.45" not in str(info.get("fw_ver", "")):
            print("ERROR: firmware is not 1.45 (%r)" % (info.get("fw_ver"),), file=sys.stderr)
            return 3
        if st.get("mode") != 9:
            print("ERROR: dial mode != 9 (not M)", file=sys.stderr)
            return 3
        ok, problems, ev_info = check_consistent(st)
        if not ok:
            print("ERROR: prefman and active params disagree; run read-only status first",
                  file=sys.stderr)
            print("hint: if you just wrote and need to revert, use: "
                  "prefman_tune.py restore --host %s --backup <backup.json> --commit --confirm"
                  % args.host, file=sys.stderr)
            return 3
        if not ev_info.get("confirmed"):
            print("WARNING: EV semantics pending (informational only; EV is not written "
                  "by this script): %s" % ev_info.get("note"), file=sys.stderr)

        before_api = active_value(st, field)
        before_raw = pref_value(st, field)
        if before_api is None:
            print("ERROR: cannot read active value for field %s" % field, file=sys.stderr)
            return 3
        if field == "iso":
            params = (st.get("http") or {}).get("params") or {}
            iso_max = params.get("iso_max")
            if isinstance(iso_max, int) and 50 <= iso_max <= 51200 and api_target > iso_max:
                print("ERROR: target ISO %d > active iso_max %d" % (api_target, iso_max),
                      file=sys.stderr)
                return 3
            if iso_to_index(before_api) < 1:
                print("ERROR: current ISO %r is not a whole-stop value (not supported)" % (before_api,),
                      file=sys.stderr)
                return 3

        print("\nplan: field=%s target=%d (%s) raw=%d; before=%d raw_before=%d" %
              (field, api_target, label, raw_target, before_api, before_raw))
        if before_api == api_target:
            print("no-op: already at target")
            return 0

        set_cmd = "/usr/bin/prefman set 1 0x%02x l %d" % (offset, raw_target)
        restore_cmd = "/usr/bin/prefman set 1 0x%02x l %d" % (offset, before_raw)
        print("  write:   " + set_cmd)
        if args.reload == "none":
            print("  reload:  none (observe only; rollback on mismatch)")
        elif args.reload == "bounce":
            print("  reload:  /usr/bin/st key mode smart; sleep %.1fs; /usr/bin/st key mode m; sleep %.1fs"
                  % (BOUNCE_WAIT_S, SETTLE_S))
        else:
            print("  reload:  auto (wait %.1fs x2; if not applied: mode smart/m bounce)" % AUTO_CHECK_S)
        print("  restore: " + restore_cmd)

        if dry_run:
            print("\ndry-run: no write performed (add --commit --confirm to execute)")
            return 0

        # 写前备份
        os.makedirs(args.outdir, exist_ok=True)
        stamp = time.strftime("%Y%m%d_%H%M%S")
        backup_path = os.path.join(args.outdir, "backup_%s_%s.json" % (stamp, field))
        backup = {
            "captured_at": time.strftime("%Y-%m-%d %H:%M:%S"),
            "field": field, "api_target": api_target, "raw_target": raw_target,
            "label": label, "before_api": before_api, "raw_before": before_raw,
            "state": st,
        }
        save_json(backup_path, backup)
        print("backup: %s" % backup_path)

        def verify_pref(expected):
            out = tn.run("/usr/bin/prefman get 1 0x%02x l" % offset)
            got = parse_prefman_value(out)
            return got == expected, got

        def refresh():
            s2 = read_state(args.host, args.http_port, args.telnet_port,
                            tn=tn, timeout=args.timeout)
            return s2

        def bounce():
            m_out = tn.run("cat " + DIAL_MODE_PATH)
            if parse_last_int(m_out) != 9:
                return False
            tn.run("/usr/bin/st key mode smart")
            time.sleep(BOUNCE_WAIT_S)
            tn.run("/usr/bin/st key mode m")
            time.sleep(SETTLE_S)
            return True

        # 1) 单字段写 prefman
        tn.run(set_cmd)
        ok_pref, got = verify_pref(raw_target)
        if not ok_pref:
            print("ERROR: prefman readback %r != %r; restoring original" % (got, raw_target),
                  file=sys.stderr)
            tn.run(restore_cmd)
            rb_ok, rb_v = verify_pref(before_raw)
            print("rollback pref=%r ok=%s" % (rb_v, rb_ok))
            return 4

        # 2) 应用/重载
        applied = False
        reloaded = False
        if args.reload == "none":
            time.sleep(AUTO_CHECK_S)
            s2 = refresh()
            applied = active_value(s2, field) == api_target
        elif args.reload == "bounce":
            reloaded = bounce()
            s2 = refresh()
            applied = active_value(s2, field) == api_target
        else:
            time.sleep(AUTO_CHECK_S)
            s2 = refresh()
            applied = active_value(s2, field) == api_target
            if not applied:
                time.sleep(AUTO_CHECK_S)
                s2 = refresh()
                applied = active_value(s2, field) == api_target
            if not applied:
                reloaded = bounce()
                s2 = refresh()
                applied = active_value(s2, field) == api_target

        # 3) 写后验证
        s2 = refresh()
        pref_ok, pref_after = verify_pref(raw_target)
        active_after = active_value(s2, field)
        p2 = (s2.get("http") or {}).get("params") or {}
        f2 = field_map(s2)
        others_ok = True
        for k in ("fno", "shutter", "iso"):
            if k == {"av16": "fno", "tv16": "shutter", "iso": "iso"}[field]:
                continue
            if (st.get("pref") or {}).get(k) != (s2.get("pref") or {}).get(k):
                others_ok = False
        consistent_after, problems_after, ev_after = check_consistent(s2, verbose=False)
        # 严格校验：目标 pref/生效值一致，且 prefman 与生效值整体自洽
        # （如 ISO 写入后 0x64=5 但 0x6c 仍为 16 会被判失败并自动回滚）。
        # 注：consistent_after 仅覆盖可写的 ISO/Av/Tv；EV 语义待确认，不参与写校验。
        verified = (pref_ok and applied and active_after == api_target and
                    s2.get("mode") == 9 and others_ok and consistent_after)
        if not consistent_after:
            print("WARNING: post-write prefman/active inconsistent:", file=sys.stderr)
            for p in problems_after:
                print("  " + p, file=sys.stderr)
        result = {
            "ok": verified, "field": field, "target": api_target, "raw_target": raw_target,
            "label": label, "before": before_api, "after": active_after,
            "pref_before": before_raw, "pref_after": pref_after,
            "reloaded": reloaded, "mode": s2.get("mode"),
            "consistent_after": consistent_after,
            "ev_after": ev_after,
            "params_after": p2, "fields_after": {("0x%x" % a): f2.get(a) for a in FIELD_ADDRS},
            "pref_after_snapshot": s2.get("pref"),
        }
        if verified:
            save_json(os.path.join(args.outdir, "result_%s_%s.json" % (stamp, field)), result)
            print("\nOK: %s -> %d (%s); pref raw=%d; reloaded=%s" %
                  (field, api_target, label, raw_target, reloaded))
            print("next: verify OSD + test photo EXIF, then restore with --value %d" % before_api)
            return 0

        # 4) 失败回滚
        print("\nERROR: verification failed; rolling back to original", file=sys.stderr)
        tn.run(restore_cmd)
        rb_pref_ok, rb_pref = verify_pref(before_raw)
        s3 = refresh()
        if s3.get("mode") == 9 and active_value(s3, field) != before_api and not reloaded:
            bounce()
            s3 = refresh()
        elif s3.get("mode") == 9 and active_value(s3, field) != before_api and reloaded:
            bounce()
            s3 = refresh()
        rb_active_ok = active_value(s3, field) == before_api
        print("rollback: pref=%r ok=%s active=%r ok=%s" %
              (rb_pref, rb_pref_ok, active_value(s3, field), rb_active_ok), file=sys.stderr)
        result["ok"] = False
        result["rolled_back"] = bool(rb_pref_ok and rb_active_ok)
        save_json(os.path.join(args.outdir, "failed_%s_%s.json" % (stamp, field)), result)
        if rb_pref_ok and rb_active_ok:
            return 4
        print("CRITICAL: rollback failed; do NOT power off; check prefman manually",
              file=sys.stderr)
        return 5
    finally:
        tn.close()


def cmd_restore(args):
    with open(args.backup, encoding="utf-8") as fh:
        backup = json.load(fh)
    field = backup.get("field")
    raw_before = backup.get("raw_before")
    before_api = backup.get("before_api")
    if field not in FIELD_TO_OFFSET or not isinstance(raw_before, int):
        print("ERROR: invalid backup file", file=sys.stderr)
        return 2
    offset = FIELD_TO_OFFSET[field]
    dry_run = not args.commit
    if args.commit and not args.confirm:
        print("ERROR: --commit requires --confirm", file=sys.stderr)
        return 2

    tn = TelnetShell(args.host, args.telnet_port, args.timeout)
    try:
        st = read_state(args.host, args.http_port, args.telnet_port,
                        tn=tn, timeout=args.timeout)
        info = (st.get("http") or {}).get("info") or {}
        if info.get("model") != "NX300" or "1.45" not in str(info.get("fw_ver", "")):
            print("ERROR: camera is not NX300 1.45", file=sys.stderr)
            return 3
        if st.get("mode") != 9:
            print("ERROR: dial mode != 9 (not M)", file=sys.stderr)
            return 3
        cur_pref = pref_value(st, field)
        cur_active = active_value(st, field)
        print("restore target: field=%s raw=%d api=%r (current pref=%r active=%r)" %
              (field, raw_before, before_api, cur_pref, cur_active))
        set_cmd = "/usr/bin/prefman set 1 0x%02x l %d" % (offset, raw_before)
        print("  write: " + set_cmd)
        if dry_run:
            print("dry-run: no write performed (add --commit --confirm to execute)")
            return 0
        tn.run(set_cmd)
        got = parse_prefman_value(tn.run("/usr/bin/prefman get 1 0x%02x l" % offset))
        ok_pref = (got == raw_before)
        if not ok_pref:
            print("ERROR: prefman readback=%r != %r" % (got, raw_before), file=sys.stderr)
            return 4
        s2 = read_state(args.host, args.http_port, args.telnet_port,
                        tn=tn, timeout=args.timeout)
        if s2.get("mode") == 9 and active_value(s2, field) != before_api:
            tn.run("/usr/bin/st key mode smart")
            time.sleep(BOUNCE_WAIT_S)
            tn.run("/usr/bin/st key mode m")
            time.sleep(SETTLE_S)
            s2 = read_state(args.host, args.http_port, args.telnet_port,
                            tn=tn, timeout=args.timeout)
        active_ok = active_value(s2, field) == before_api
        consistent, problems, ev_info = check_consistent(s2, verbose=False)
        print("restore: pref=%r pref_ok=%s active=%r active_ok=%s consistent=%s ev=%s" %
              (got, ok_pref, active_value(s2, field), active_ok, consistent,
               ev_info.get("status")))
        for p in problems:
            print("  INCONSISTENT: " + p)
        if not ev_info.get("confirmed"):
            print("  ev pending (informational): " + ev_info.get("note", ""))
        return 0 if (ok_pref and active_ok) else 4
    finally:
        tn.close()


def main():
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--host", default="192.168.1.142")
    common.add_argument("--http-port", type=int, default=80)
    common.add_argument("--telnet-port", type=int, default=23)
    common.add_argument("--timeout", type=float, default=8.0)

    parser = argparse.ArgumentParser(description="NX300 M 档 prefman 调参脚本（默认 dry-run）")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_status = sub.add_parser("status", parents=[common],
                              help="只读：输出 prefman/params/fields 与一致性")
    p_status.set_defaults(func=cmd_status)

    p_dump = sub.add_parser("dump", parents=[common], help="只读：prefman dump 1 存档")
    p_dump.add_argument("--out", default=None)
    p_dump.set_defaults(func=cmd_dump)

    p_set = sub.add_parser("set", parents=[common], help="受护栏单字段设置（默认 dry-run）")
    p_set.add_argument("--field", required=True, help="iso | av16 | tv16（别名 aperture/shutter）")
    p_set.add_argument("--value", required=True,
                       help="iso=实际ISO(100..25600)；av16=F名称如F4.0或av16整数；tv16=1/60等名称或tv16整数")
    p_set.add_argument("--reload", choices=["auto", "bounce", "none"], default="auto")
    p_set.add_argument("--commit", action="store_true", help="真正执行写操作（默认 dry-run）")
    p_set.add_argument("--confirm", action="store_true", help="与 --commit 同时给出才允许写入")
    p_set.add_argument("--outdir", default="prefman-tune-logs")
    p_set.set_defaults(func=cmd_set)

    p_restore = sub.add_parser("restore", parents=[common],
                               help="按 backup JSON 恢复原值（允许当前状态不一致；默认 dry-run）")
    p_restore.add_argument("--backup", required=True, help="set 命令生成的 backup_*.json")
    p_restore.add_argument("--commit", action="store_true")
    p_restore.add_argument("--confirm", action="store_true")
    p_restore.set_defaults(func=cmd_restore)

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
