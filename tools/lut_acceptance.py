"""NX300 机内 LUT 移植：实机验收脚本（仅本地编写，不自动连接/不改现有文件）。

用途
====
覆盖 lut-port README “下一步” 中剩余的实机验收项：
  1) status    : 读取 loader/session 状态并给出健康摘要（只读）
  2) stability : 持续观察 uptime / 内存 / session refresh_pending/refresh_state /
                 是否重启 / MJPEG 流 FPS（只读）
  3) focus     : 通过相机 daemon HTTP 注入半按(S1=Super_L)/全按(S2=Super_R)/
                 释放，检查相机响应与 session 恢复（需 --allow-writes）
  4) raw       : RAW+JPEG 与实时 LUT 共存验收；检查/触发拍照、比对 DCIM
                 文件、尝试读取 EXIF、可选自动判定黑白（需 --allow-writes
                 才能触发快门；默认只读复查最新一对）
  5) all       : 依次执行 status -> focus -> raw -> stability 并汇总

前提
====
  * 相机固定 IP 默认 192.168.1.142（可用 --camera 或 NX300_CAMERA 覆盖）
  * telnet root 无密码（默认 23 端口）
  * 相机侧已按 cam_control.py 完成 stage/apply/continuous，且 LUT session 已激活
    （installed=true、enabled=true、profile=1、s2_path=1）
  * daemon HTTP 默认 :80（/api/v1/input/inject、/api/v1/params、/api/v1/camera/*）
  * FPS 默认测 http://<cam>:8081/?scale=3（mjpeg_proxy 未启动时该项 SKIP）
  * 安全边界：本脚本绝不写系统分区、不修改 /mnt/mmc/autoexec.sh、不 stage/apply/
    restore、不改相机设置；只读命令 + 可选快门/按键注入（--allow-writes）。
  * 依赖：仅标准库；若 n300-mod 的 cam_control.py 可导入则复用其 CAM/SD 常量与
    camera_http()；若本机装有 Pillow 则额外做黑白自动判定，否则提示人工确认。

判据速查
========
  status    : PASS = 相机/loader 可读且 LUT 激活、s2_path=1、fault/s2_fault/
              last_error/refresh_error=0、refresh_pending=0、refresh_state∈{0,7}；
              SKIP = loader 未安装/未启用/不可读；FAIL = 状态异常或相机异常。
  stability : PASS = 全程响应、pid 不变且 uptime 不回退（无重启）、内存不低于
              --min-mem-kb、session 无 fault、结束时 refresh_pending 归零且
              refresh_state∈{0,7}、渲染帧计数推进、FPS>=--min-fps（若流不可用则
              FPS 子项 SKIP 并注明）；任一违反 -> FAIL；LUT 未激活 -> SKIP。
  focus     : PASS = 半按保持期间及释放后、全按后相机均响应，pid/uptime 正常，
              无 fault，session 在 --settle-timeout 内归零/恢复到运行态且帧计数
              继续推进；无 --allow-writes 或 LUT 未激活 -> SKIP；卡死/状态不恢复
              -> FAIL。
  raw       : PASS = 新增同名前缀 .SRW + .JPG 且大小正常、拍照后 LUT session
              仍健康且帧计数推进、LUT 外观自动判定通过（或无法自动判图时明确
              提示人工确认，整体仍按结构项 PASS，但会标注 MANUAL）；缺 RAW/
              JPEG、无新文件、session 故障 -> FAIL；画质非 RAW+JPEG 或 LUT
              未激活 -> SKIP。

退出码：PASS=0，FAIL=1，SKIP=2（all 时按最差结果）。
"""
import argparse
import http.client
import importlib.util
import json
import os
import re
import socket
import statistics
import struct
import sys
import time
import urllib.parse
import urllib.request
from pathlib import Path

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass


# ---------------------------------------------------------------------------
# 可选复用 cam_control.py 的接口（不修改它）
# ---------------------------------------------------------------------------
def _load_cam_control():
    root = Path(__file__).resolve().parent.parent
    candidates = [
        root / "nx300-mod" / "lut-port" / "smartfilter-s2" / "tools" / "cam_control.py",
        root / "nx300-lut-port" / "smartfilter-s2" / "tools" / "cam_control.py",
    ]
    for path in candidates:
        if not path.is_file():
            continue
        try:
            spec = importlib.util.spec_from_file_location("nx300_cam_control", str(path))
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
            return module, path
        except Exception:
            continue
    return None, None


CC, CC_PATH = _load_cam_control()
DEFAULT_CAMERA = getattr(CC, "CAM", "192.168.1.142") if CC is not None else "192.168.1.142"
SD_DIR = getattr(CC, "SD", "/mnt/mmc/nx-t-session") if CC is not None else "/mnt/mmc/nx-t-session"
OPT = None


def out(line=""):
    print(line, flush=True)


def warn(line):
    out("[WARN] " + line)


class CaseResult:
    def __init__(self, name):
        self.name = name
        self.status = "SKIP"
        self.steps = []
        self.notes = []
        self.offline = False
        self.summary = ""

    def step(self, name, status, reason=""):
        self.steps.append((name, status, reason))
        out("  [%s] %s%s" % (status, name, (": " + reason) if reason else ""))

    def info(self, text):
        self.notes.append(text)
        out("  [INFO] " + text)

    def finish(self, status, reason=""):
        self.status = status
        self.summary = reason
        out("RESULT %s: %s%s" % (self.name, status, (" - " + reason) if reason else ""))
        return status


# ---------------------------------------------------------------------------
# 只读 HTTP 访问（可复用 cam_control.camera_http）
# ---------------------------------------------------------------------------
def http_get(path, timeout=5.0, port=None):
    port = OPT.http_port if port is None else port
    if CC is not None and OPT.camera == getattr(CC, "CAM", None) and port == 80:
        return CC.camera_http(path, timeout=timeout)
    conn = http.client.HTTPConnection(OPT.camera, port, timeout=timeout)
    try:
        conn.request("GET", path)
        response = conn.getresponse()
        data = response.read()
        if response.status != 200:
            raise RuntimeError("HTTP %s -> %d %r" % (path, response.status, data[:120]))
        return data
    finally:
        conn.close()


def api_json(path, timeout=5.0):
    data = http_get(path, timeout=timeout)
    return json.loads(data.decode("utf-8", "replace"))


def inject_key(query, timeout=3.0):
    return http_get("/api/v1/input/inject?" + query, timeout=timeout)


# ---------------------------------------------------------------------------
# telnet（参考 tools/cam.py；使用行首 marker 避免命令回显误判）
# ---------------------------------------------------------------------------
class TelnetCamera:
    def __init__(self, host, port=23, connect_timeout=4.0):
        self.host = host
        self.port = port
        self.connect_timeout = connect_timeout
        self.conn = None

    def close(self):
        if self.conn is not None:
            try:
                self.conn.close()
            except Exception:
                pass
            self.conn = None

    def connect(self, tries=2):
        self.close()
        for _ in range(tries):
            conn = None
            try:
                conn = socket.create_connection((self.host, self.port), timeout=self.connect_timeout)
                time.sleep(0.5)
                try:
                    conn.settimeout(0.4)
                    conn.recv(65535)
                except Exception:
                    pass
                conn.sendall(b"\n")
                time.sleep(0.2)
                try:
                    conn.recv(65535)
                except Exception:
                    pass
                conn.sendall(b"echo __LUTACC_READY__\n")
                deadline = time.time() + 2.5
                data = b""
                while time.time() < deadline:
                    try:
                        conn.settimeout(0.4)
                        chunk = conn.recv(65535)
                        if not chunk:
                            break
                        data += chunk
                        if re.search(rb"(?m)^__LUTACC_READY__\s*$", data):
                            self.conn = conn
                            return True
                    except socket.timeout:
                        continue
            except Exception:
                pass
            if conn is not None:
                try:
                    conn.close()
                except Exception:
                    pass
            time.sleep(1.0)
        return False

    def run(self, command, timeout=12.0):
        for _ in range(2):
            if self.conn is None and not self.connect(tries=1):
                return None
            marker = "__LUTACC_DONE_%s__" % os.urandom(5).hex()
            try:
                try:
                    self.conn.sendall(b"\x03")
                    time.sleep(0.1)
                    self.conn.settimeout(0.2)
                    try:
                        self.conn.recv(65535)
                    except Exception:
                        pass
                except Exception:
                    pass
                self.conn.settimeout(0.5)
                self.conn.sendall((command + "\n" + "echo " + marker + "\n").encode("utf-8"))
                buffer = b""
                deadline = time.time() + timeout
                found = False
                while time.time() < deadline:
                    try:
                        chunk = self.conn.recv(65535)
                        if not chunk:
                            raise ConnectionError("telnet closed")
                        buffer += chunk
                    except socket.timeout:
                        pass
                    text = buffer.decode("utf-8", "replace")
                    if re.search(r"(?m)^" + re.escape(marker) + r"\s*$", text):
                        found = True
                        break
                if not found:
                    self.close()
                    return None
                text = buffer.decode("utf-8", "replace")
                lines = []
                for line in text.replace("\r", "").split("\n"):
                    stripped = line.strip()
                    if stripped == marker or stripped == ("echo " + marker):
                        continue
                    if marker in line and "echo " in line:
                        continue
                    lines.append(line.rstrip())
                return "\n".join(lines)
            except Exception:
                self.close()
                continue
        return None


# ---------------------------------------------------------------------------
# 相机只读采样与 loader status 解析
# ---------------------------------------------------------------------------
BASICS_MARKERS = {
    "__LUTACC_PID__": "pid",
    "__LUTACC_UPTIME__": "uptime",
    "__LUTACC_MEM__": "mem",
    "__LUTACC_STATE__": "state",
    "__LUTACC_WLOG__": "wlog",
    "__LUTACC_WTAIL__": "wtail",
    "__LUTACC_END__": "end",
}


def parse_sections(text):
    sections = {}
    current = None
    bucket = []
    for raw in text.replace("\r", "").split("\n"):
        stripped = raw.strip()
        if stripped in BASICS_MARKERS:
            if current is not None:
                sections[current] = bucket
            current = BASICS_MARKERS[stripped]
            bucket = []
            continue
        if current is None:
            continue
        if "echo " in stripped and "__LUTACC_" in stripped:
            continue
        bucket.append(raw.rstrip())
    if current is not None:
        sections[current] = bucket
    return sections


def parse_pid_from_lines(lines):
    for line in lines or []:
        stripped = line.strip()
        if not stripped or "echo " in stripped or "__LUTACC_" in stripped:
            continue
        match = re.search(r"\b(\d+)\b", stripped)
        if match:
            return int(match.group(1))
    return None


def parse_uptime_from_lines(lines):
    for line in lines or []:
        stripped = line.strip()
        if not stripped or "echo " in stripped:
            continue
        match = re.search(r"(\d+(?:\.\d+)?)", stripped)
        if match:
            try:
                return float(match.group(1))
            except ValueError:
                pass
    return None


def parse_meminfo_lines(lines):
    values = {}
    text = "\n".join(lines or [])
    for key in ("MemTotal", "MemFree", "MemAvailable", "Buffers", "Cached", "Shmem"):
        match = re.search(r"\b" + key + r":\s+(\d+)\s+kB", text)
        if match:
            values[key] = int(match.group(1))
    return values


def read_basics(telnet, include_meta=False, timeout=10.0):
    parts = [
        "echo __LUTACC_PID__; pidof di-camera-app-nx300 2>/dev/null || ps 2>/dev/null | grep di-camera-app-nx300 | grep -v grep",
        "echo __LUTACC_UPTIME__; cat /proc/uptime 2>/dev/null",
        "echo __LUTACC_MEM__; cat /proc/meminfo 2>/dev/null",
    ]
    if include_meta:
        parts.extend([
            "echo __LUTACC_STATE__; ls -l /var/run/nx300m-smartfilter-*.state 2>/dev/null",
            "echo __LUTACC_WLOG__; ls -l /var/run/nx300m-smartfilter-worker-*.log 2>/dev/null",
            "echo __LUTACC_WTAIL__; for f in /var/run/nx300m-smartfilter-worker-*.log; do "
            "[ -f \"$f\" ] && echo ==$f && tail -n 5 \"$f\"; done 2>/dev/null",
        ])
    parts.append("echo __LUTACC_END__")
    text = telnet.run("; ".join(parts), timeout=timeout)
    if text is None:
        return None
    sections = parse_sections(text)
    mem = parse_meminfo_lines(sections.get("mem"))
    return {
        "pid": parse_pid_from_lines(sections.get("pid")),
        "uptime": parse_uptime_from_lines(sections.get("uptime")),
        "meminfo": mem,
        "memfree_kb": mem.get("MemFree"),
        "memavail_kb": mem.get("MemAvailable"),
        "state_lines": [l.strip() for l in sections.get("state", []) if l.strip()],
        "wlog_lines": [l.strip() for l in sections.get("wlog", []) if l.strip()],
        "wtail_lines": [l.rstrip() for l in sections.get("wtail", []) if l.strip()],
    }


def effective_mem_kb(basics):
    if not basics:
        return None
    if basics.get("memavail_kb") is not None:
        return basics["memavail_kb"]
    return basics.get("memfree_kb")


def loader_status(telnet, pid, timeout=20.0):
    command = "cd %s 2>/dev/null && ./sf-loader.arm status --pid %d --blob sf-ram.bin 2>&1" % (SD_DIR, pid)
    text = telnet.run(command, timeout=timeout)
    if text is None:
        return None, "telnet 超时/连接断开"
    for raw in reversed(text.replace("\r", "").split("\n")):
        line = raw.strip()
        if not line.startswith("{") or "refresh_pending" not in line:
            continue
        try:
            record = json.loads(line)
        except json.JSONDecodeError:
            start = line.find("{")
            end = line.rfind("}")
            if start >= 0 and end > start:
                try:
                    record = json.loads(line[start:end + 1])
                except json.JSONDecodeError:
                    continue
            else:
                continue
        if isinstance(record, dict) and ("refresh_pending" in record or record.get("command") == "status"):
            return record, ""
    tail = [l.strip() for l in text.replace("\r", "").split("\n") if l.strip() and not l.strip().startswith("echo ")]
    detail = tail[-1][:200] if tail else "无输出"
    return None, "未找到 loader status JSON: " + detail


def lut_active(status):
    return (
        status.get("installed") is True
        and status.get("enabled") is True
        and status.get("profile") == 1
        and status.get("s2_path") == 1
    )


def _int_field(status, key, default=None):
    value = status.get(key, default)
    try:
        return int(value)
    except (TypeError, ValueError):
        return None


def session_issues(status):
    """严格健康判据（用于 status 与稳定收尾）。"""
    issues = []
    if status.get("installed") is not True:
        issues.append("installed=%r(期望 true)" % status.get("installed"))
    if status.get("enabled") is not True:
        issues.append("enabled=%r(期望 true)" % status.get("enabled"))
    if status.get("abi") != 7:
        issues.append("abi=%r(期望 7)" % status.get("abi"))
    if status.get("profile") != 1:
        issues.append("profile=%r(期望 1)" % status.get("profile"))
    if status.get("s2_path") != 1:
        issues.append("s2_path=%r(期望 1)" % status.get("s2_path"))
    for key in ("fault", "s2_fault", "last_error", "refresh_error"):
        if key not in status:
            issues.append("%s 字段缺失" % key)
            continue
        value = _int_field(status, key)
        if value != 0:
            issues.append("%s=%r(期望 0)" % (key, status.get(key)))
    if "refresh_pending" not in status:
        issues.append("refresh_pending 字段缺失")
    elif _int_field(status, "refresh_pending") != 0:
        issues.append("refresh_pending=%r(期望 0)" % status.get("refresh_pending"))
    if "refresh_state" not in status:
        issues.append("refresh_state 字段缺失")
    elif _int_field(status, "refresh_state") not in (0, 7):
        issues.append("refresh_state=%r(期望 0 或 7，正常取景态为 7)" % status.get("refresh_state"))
    return issues


def has_fatal_session_issue(status):
    """用于稳定性采样的即时硬错误（pending/state 可能处于正常刷新瞬态，单独统计）。"""
    issues = []
    if status.get("installed") is not True:
        issues.append("installed=%r" % status.get("installed"))
    if status.get("enabled") is not True:
        issues.append("enabled=%r" % status.get("enabled"))
    if status.get("abi") != 7:
        issues.append("abi=%r" % status.get("abi"))
    if status.get("profile") != 1:
        issues.append("profile=%r" % status.get("profile"))
    if status.get("s2_path") != 1:
        issues.append("s2_path=%r" % status.get("s2_path"))
    for key in ("fault", "s2_fault", "last_error", "refresh_error"):
        if key in status:
            value = _int_field(status, key)
            if value != 0:
                issues.append("%s=%r" % (key, status.get(key)))
    return issues


def status_summary(status):
    keys = (
        "installed", "enabled", "abi", "profile", "look_id", "strength",
        "initialized", "s2_path", "s2_fault", "s2_fallback", "s2_frames",
        "frames", "rendered", "passthrough", "fault", "last_error",
        "refresh_requests", "refresh_dispatches", "refresh_error",
        "refresh_pending", "refresh_resumes", "refresh_state", "refresh_wakeups",
        "build",
    )
    return {k: status.get(k) for k in keys if k in status}


def session_subset(status):
    session = status.get("session")
    if not isinstance(session, dict):
        return None
    keys = ("opens", "closes", "frames", "busy", "lock_busy", "idle_releases",
            "drain_timeouts", "refresh_deferred", "sensor_fps")
    return {k: session.get(k) for k in keys if k in session}


def wait_session_settled(telnet, pid, timeout=None, interval=1.0):
    timeout = OPT.settle_timeout if timeout is None else timeout
    deadline = time.time() + timeout
    last = None
    last_reason = ""
    while True:
        status, reason = loader_status(telnet, pid)
        if status is not None:
            last = status
            last_reason = ""
            if not session_issues(status):
                return status, []
        else:
            last_reason = reason
        if time.time() >= deadline:
            break
        time.sleep(interval)
    if last is not None:
        return last, session_issues(last)
    return None, [last_reason or "loader status 不可用"]


def probe_responsive(telnet, attempts=2, timeout=3.0):
    errors = []
    pid = None
    uptime = None
    http_ok = False
    for _ in range(attempts):
        basics = read_basics(telnet, include_meta=False, timeout=5.0)
        if basics is None:
            errors.append("telnet timeout")
        else:
            pid = basics.get("pid")
            uptime = basics.get("uptime")
            if pid is None:
                errors.append("pidof 无输出")
        try:
            data = http_get("/api/v1/camera/status", timeout=timeout)
            json.loads(data.decode("utf-8", "replace"))
            http_ok = True
        except Exception as exc:
            http_ok = False
            errors.append("http:%s" % str(exc)[:80])
        if pid is not None and http_ok:
            return True, pid, uptime, True, ""
        time.sleep(0.5)
    return False, pid, uptime, http_ok, "; ".join(errors[-3:])


def frame_advanced(before, after):
    if not before or not after:
        return False
    try:
        if int(after.get("rendered", 0)) > int(before.get("rendered", 0)):
            return True
        if int(after.get("s2_frames", 0)) > int(before.get("s2_frames", 0)):
            return True
    except (TypeError, ValueError):
        return False
    return False


def wait_frame_advance(telnet, pid, before_status, timeout=8.0):
    deadline = time.time() + timeout
    last = None
    while True:
        status, _reason = loader_status(telnet, pid)
        if status is not None:
            last = status
            if frame_advanced(before_status, status):
                return True, status
        if time.time() >= deadline:
            return False, last
        time.sleep(0.8)


# ---------------------------------------------------------------------------
# FPS 测量（复用 tools/stream_fps.py 的 JPEG SOI 计数思路）
# ---------------------------------------------------------------------------
def measure_stream_fps(url, seconds):
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
    resp = urllib.request.urlopen(req, timeout=8)
    start = time.time()
    tail = b""
    times = []
    total = 0
    try:
        while time.time() - start < seconds:
            chunk = resp.read(4096)
            if not chunk:
                break
            total += len(chunk)
            window = tail + chunk
            idx = 0
            while True:
                pos = window.find(b"\xff\xd8\xff", idx)
                if pos < 0:
                    break
                times.append(time.time())
                idx = pos + 3
            tail = window[-2:]
    finally:
        try:
            resp.close()
        except Exception:
            pass
    wall = time.time() - start
    if len(times) < 2 or wall <= 0:
        raise RuntimeError("只收到 %d 帧，无法计算 FPS" % len(times))
    gaps = [(times[i + 1] - times[i]) * 1000.0 for i in range(len(times) - 1)]
    gaps_sorted = sorted(gaps)
    return {
        "fps": len(times) / wall,
        "frames": len(times),
        "wall": wall,
        "kb_s": total / 1024.0 / wall,
        "gap_median_ms": statistics.median(gaps),
        "gap_min_ms": gaps_sorted[0],
        "gap_max_ms": gaps_sorted[-1],
        "gap_p90_ms": gaps_sorted[int(len(gaps_sorted) * 0.9)],
    }


# ---------------------------------------------------------------------------
# DCIM 列表、EXIF/JPEG、可选黑白判定
# ---------------------------------------------------------------------------
def list_dcim(telnet):
    command = (
        "echo __LUTACC_DCIM_BEGIN__; "
        "for d in /mnt/mmc/DCIM /sdcard/DCIM; do "
        "if [ -d \"$d\" ]; then echo ROOT=$d; ls -lt \"$d\"/* \"$d\"/*/* 2>/dev/null; fi; "
        "done; echo __LUTACC_DCIM_END__"
    )
    text = telnet.run(command, timeout=12.0)
    if text is None:
        return None, "telnet 超时/连接断开"
    inside = False
    found_root = False
    ordered = []
    seen = set()
    for raw in text.replace("\r", "").split("\n"):
        line = raw.strip()
        if line == "__LUTACC_DCIM_BEGIN__":
            inside = True
            continue
        if line == "__LUTACC_DCIM_END__":
            inside = False
            continue
        if not inside or not line:
            continue
        if line.startswith("ROOT="):
            found_root = True
            continue
        if not line.startswith("-"):
            continue
        parts = line.split(None, 8)
        if len(parts) < 9:
            continue
        try:
            size = int(parts[4])
        except ValueError:
            continue
        path = parts[8]
        suffix = os.path.splitext(path)[1].lower()
        if suffix not in (".jpg", ".jpeg", ".srw"):
            continue
        if "/DCIM/" in path:
            rel = path.split("/DCIM/", 1)[1]
        else:
            rel = os.path.basename(path)
        if rel in seen:
            continue
        seen.add(rel)
        ordered.append({
            "rel": rel,
            "size": size,
            "suffix": suffix,
            "kind": "raw" if suffix == ".srw" else "jpeg",
            "mtime_text": " ".join(parts[5:8]),
        })
    if not found_root:
        return None, "未找到 /mnt/mmc/DCIM 或 /sdcard/DCIM 目录"
    return ordered, ""


def pair_stems(entries):
    raws = {}
    jpgs = {}
    for entry in entries:
        stem = os.path.splitext(os.path.basename(entry["rel"]))[0].lower()
        if entry["kind"] == "raw":
            raws.setdefault(stem, entry)
        else:
            jpgs.setdefault(stem, entry)
    return raws, jpgs


def find_latest_pair(entries):
    if not entries:
        return None
    raws, jpgs = pair_stems(entries)
    for entry in entries:
        if entry["kind"] != "jpeg":
            continue
        stem = os.path.splitext(os.path.basename(entry["rel"]))[0].lower()
        if stem in raws:
            return raws[stem], entry
    return None


def fetch_dcim_file(rel, timeout=8.0):
    quoted = urllib.parse.quote(rel)
    attempts = [(OPT.http_port, "/DCIM/" + quoted)]
    if OPT.http_port == 80:
        attempts.append((8781, "/DCIM/" + quoted))
    errors = []
    for port, path in attempts:
        try:
            data = http_get(path, timeout=timeout, port=port)
            if data[:2] == b"\xff\xd8":
                return data, "http://%s:%d%s" % (OPT.camera, port, path)
            errors.append("port %d 返回非 JPEG(%d 字节)" % (port, len(data)))
        except Exception as exc:
            errors.append("port %d: %s" % (port, str(exc)[:80]))
    return None, "; ".join(errors)


def _tiff_ifd(tiff, endian, offset, depth=0):
    result = {}
    if depth > 3 or offset <= 0 or offset + 2 > len(tiff):
        return result
    try:
        count = struct.unpack(endian + "H", tiff[offset:offset + 2])[0]
    except struct.error:
        return result
    if count > 512 or offset + 2 + count * 12 + 4 > len(tiff):
        return result
    type_sizes = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 9: 4, 10: 8}
    tags = {271: "Make", 272: "Model", 305: "Software", 306: "DateTime",
            36867: "DateTimeOriginal", 36868: "DateTimeDigitized",
            40962: "PixelXDimension", 40963: "PixelYDimension",
            33434: "ExposureTime", 33437: "FNumber", 34855: "ISO",
            37386: "FocalLength"}
    exif_offsets = []
    for i in range(count):
        base = offset + 2 + i * 12
        try:
            tag, kind, number, pointer = struct.unpack(endian + "HHII", tiff[base:base + 12])
        except struct.error:
            break
        if tag == 34665 and kind == 4:
            exif_offsets.append(pointer)
            continue
        if tag not in tags:
            continue
        unit = type_sizes.get(kind)
        if not unit or number < 1:
            continue
        size = number * unit
        if size > 4096:
            continue
        if size <= 4:
            raw = tiff[base + 8:base + 8 + size]
        else:
            if pointer + size > len(tiff):
                continue
            raw = tiff[pointer:pointer + size]
        name = tags[tag]
        if kind == 2:
            value = raw.split(b"\0", 1)[0].decode("utf-8", "replace").strip()
        elif kind == 5 and len(raw) >= 8:
            num, den = struct.unpack(endian + "II", raw[:8])
            value = (num / den) if den else None
        elif kind == 3 and len(raw) >= 2:
            value = struct.unpack(endian + "H", raw[:2])[0]
        elif kind == 4 and len(raw) >= 4:
            value = struct.unpack(endian + "I", raw[:4])[0]
        else:
            value = None
        if value is not None:
            result[name] = value
    for exif_off in exif_offsets:
        for key, value in _tiff_ifd(tiff, endian, exif_off, depth + 1).items():
            result.setdefault(key, value)
    return result


def parse_jpeg_info(data):
    info = {"bytes": len(data), "jpeg_magic": data[:3] == b"\xff\xd8\xff"}
    if len(data) < 4 or data[0] != 0xFF or data[1] != 0xD8:
        return info
    pos = 2
    while pos + 4 <= len(data):
        if data[pos] != 0xFF:
            pos += 1
            continue
        marker = data[pos + 1]
        if marker == 0xD8 or marker in (0xD9, 0x01) or 0xD0 <= marker <= 0xD7:
            pos += 2
            continue
        if marker == 0xDA:
            break
        seg_len = struct.unpack(">H", data[pos + 2:pos + 4])[0]
        if seg_len < 2 or pos + 2 + seg_len > len(data):
            break
        seg = data[pos + 4:pos + 2 + seg_len]
        if marker == 0xE1 and seg[:6] == b"Exif\x00\x00" and len(seg) > 14:
            tiff = seg[6:]
            if tiff[:2] in (b"II", b"MM"):
                endian = "<" if tiff[:2] == b"II" else ">"
                try:
                    ifd_off = struct.unpack(endian + "I", tiff[4:8])[0]
                    info.update(_tiff_ifd(tiff, endian, ifd_off))
                except struct.error:
                    pass
        elif marker in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7,
                        0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF) and len(seg) >= 5:
            height, width = struct.unpack(">HH", seg[1:5])
            info["jpeg_width"] = width
            info["jpeg_height"] = height
        pos += 2 + seg_len
    return info


def analyze_mono_with_pillow(data):
    from PIL import Image  # 可选依赖
    import io
    image = Image.open(io.BytesIO(data)).convert("RGB")
    image.thumbnail((160, 160))
    pixels = list(image.getdata())
    if not pixels:
        raise ValueError("图像没有像素")
    spreads = [max(p) - min(p) for p in pixels]
    avg_spread = sum(spreads) / float(len(spreads))
    max_spread = max(spreads)
    colored_frac = sum(1 for s in spreads if s > 24) / float(len(spreads))
    mean_rgb = [sum(p[c] for p in pixels) / float(len(pixels)) for c in range(3)]
    return {
        "avg_spread": avg_spread,
        "max_spread": max_spread,
        "colored_frac": colored_frac,
        "mean_rgb": mean_rgb,
        "size": image.size,
    }


def evaluate_jpeg_artifacts(res, jpg_entry, look_id):
    """下载 JPEG、读 EXIF，并在可用时自动判定黑白 LUT 效果。
    返回 "PASS" / "FAIL" / "MANUAL"。"""
    rel = jpg_entry["rel"]
    data, source_or_error = fetch_dcim_file(rel)
    if data is None:
        res.step("jpg_download", "SKIP",
                 "无法通过 HTTP 下载 %s（%s）；相机内路径 /mnt/mmc/DCIM/%s" %
                 (rel, source_or_error, rel))
        res.step("exif", "SKIP", "未取得 JPEG 字节，无法读取 EXIF")
        res.step("lut_effect", "SKIP",
                 "无法自动判图，请人工查看相机内 /mnt/mmc/DCIM/%s 确认为黑白（LUT 生效）" % rel)
        return "MANUAL"
    res.step("jpg_download", "PASS", "%s bytes=%d via %s" % (rel, len(data), source_or_error))
    if OPT.save_dir:
        try:
            save_dir = Path(OPT.save_dir)
            save_dir.mkdir(parents=True, exist_ok=True)
            local = save_dir / (os.path.basename(rel) + ".accept.jpg")
            local.write_bytes(data)
            res.info("已保存本地副本: %s" % local)
        except Exception as exc:
            res.info("保存本地副本失败: %s" % exc)
    info = parse_jpeg_info(data)
    exif_fields = {k: v for k, v in info.items() if k not in ("bytes", "jpeg_magic")}
    if any(k in info for k in ("Model", "Make", "DateTime", "DateTimeOriginal", "Software")):
        model = info.get("Model", "?")
        res.step("exif", "PASS",
                 "Model=%s Software=%s DateTime=%s JPEG=%sx%s bytes=%d" %
                 (model, info.get("Software", "?"),
                  info.get("DateTime", info.get("DateTimeOriginal", "?")),
                  info.get("jpeg_width", "?"), info.get("jpeg_height", "?"), len(data)))
        if "NX300" not in str(model):
            res.info("EXIF Model=%r 非 NX300（请确认来源）" % model)
    else:
        res.step("exif", "SKIP", "未解析到 EXIF 字段（jpeg_magic=%s bytes=%d）" % (info.get("jpeg_magic"), len(data)))
    # 自动判图
    if "mono" not in str(look_id or "").lower():
        res.step("lut_effect", "SKIP",
                 "当前 look_id=%r 不是黑白 LUT，灰度自动判据不适用；请人工确认画面 LUT 效果" % look_id)
        return "MANUAL"
    try:
        from PIL import Image  # noqa: F401
    except Exception:
        res.step("lut_effect", "SKIP",
                 "未安装 Pillow，无法自动计算通道差；请人工打开 %s 确认为黑白（LUT 生效）" % rel)
        return "MANUAL"
    try:
        metrics = analyze_mono_with_pillow(data)
    except Exception as exc:
        res.step("lut_effect", "SKIP", "图像自动分析失败(%s)；请人工确认黑白效果" % exc)
        return "MANUAL"
    if metrics["avg_spread"] <= OPT.mono_max_spread:
        res.step("lut_effect", "PASS",
                 "图像接近黑白：平均通道差=%.2f <= %.1f，彩色像素占比=%.3f，均色=(%.1f,%.1f,%.1f)" %
                 (metrics["avg_spread"], OPT.mono_max_spread, metrics["colored_frac"],
                  metrics["mean_rgb"][0], metrics["mean_rgb"][1], metrics["mean_rgb"][2]))
        return "PASS"
    res.step("lut_effect", "FAIL",
             "图像仍为彩色：平均通道差=%.2f > %.1f，彩色像素占比=%.3f；LUT 可能未生效" %
             (metrics["avg_spread"], OPT.mono_max_spread, metrics["colored_frac"]))
    return "FAIL"


# ---------------------------------------------------------------------------
# 各验收项
# ---------------------------------------------------------------------------
def open_telnet(res):
    telnet = TelnetCamera(OPT.camera, connect_timeout=OPT.connect_timeout)
    if not telnet.connect(tries=2):
        res.offline = True
        res.step("camera_telnet", "SKIP",
                 "相机离线或 telnet %s:23 不可达" % OPT.camera)
        return None
    res.step("camera_telnet", "PASS", "%s:23 已连接" % OPT.camera)
    return telnet


def run_status(_args):
    res = CaseResult("status")
    out("")
    out("=== LUT acceptance: status (只读) ===")
    out("target=%s mode=READ-ONLY reused_cam_control=%s" % (OPT.camera, bool(CC)))
    telnet = open_telnet(res)
    if telnet is None:
        return res.finish("SKIP", "camera offline")
    try:
        basics = read_basics(telnet, include_meta=True)
        if basics is None or basics.get("pid") is None:
            res.step("camera_process", "FAIL",
                     "di-camera-app-nx300 不可读/未运行（basics=%r）" % (basics,))
            return res.finish("FAIL", "相机进程不可读")
        pid = basics["pid"]
        mem = effective_mem_kb(basics)
        res.step("camera_process", "PASS",
                 "pid=%d uptime=%ss MemFree=%s kB MemAvail=%s kB effective_mem=%s kB" %
                 (pid, basics.get("uptime"), basics.get("memfree_kb"),
                  basics.get("memavail_kb"), mem))
        state_name = "nx300m-smartfilter-%d.state" % pid
        state_present = any(state_name in line for line in basics["state_lines"])
        out("  [INFO] state_file=%s present=%s worker_logs=%d" %
            ("/var/run/" + state_name, state_present, len(basics["wlog_lines"])))
        for line in basics["wlog_lines"][:3]:
            out("  [INFO] worker_log: " + line)
        for line in basics["wtail_lines"][:8]:
            out("  [INFO] wtail: " + line)
        status, reason = loader_status(telnet, pid)
        if status is None:
            res.step("loader_status", "SKIP", "无法读取 loader status（可能尚未 stage/apply）: %s" % reason)
            return res.finish("SKIP", "loader status 不可用")
        summary = status_summary(status)
        out("  [INFO] loader=" + json.dumps(summary, sort_keys=True, ensure_ascii=False))
        session = session_subset(status)
        if session:
            out("  [INFO] session=" + json.dumps(session, sort_keys=True, ensure_ascii=False))
        res.step("loader_status", "PASS",
                 "installed=%s enabled=%s abi=%s profile=%s look_id=%s strength=%s s2_path=%s" %
                 (status.get("installed"), status.get("enabled"), status.get("abi"),
                  status.get("profile"), status.get("look_id"), status.get("strength"),
                  status.get("s2_path")))
        # 可选 daemon HTTP 摘要
        try:
            info = api_json("/api/v1/camera/info", timeout=4.0)
            cam_status = api_json("/api/v1/camera/status", timeout=4.0)
            out("  [INFO] daemon info=%s status=%s" %
                (json.dumps(info, ensure_ascii=False), json.dumps(cam_status, ensure_ascii=False)))
        except Exception as exc:
            out("  [INFO] daemon HTTP(可选) 不可用: %s" % str(exc)[:120])
        if status.get("installed") is not True:
            res.step("lut_active", "SKIP", "installed=false：LUT 未安装/未 apply")
            return res.finish("SKIP", "LUT 未安装")
        if status.get("enabled") is not True:
            res.step("lut_active", "SKIP",
                     "enabled=false：LUT 未启用或已 restore（look_id=%s）" % status.get("look_id"))
            return res.finish("SKIP", "LUT 未启用")
        res.step("lut_active", "PASS",
                 "look_id=%s strength=%s profile=%s s2_path=%s" %
                 (status.get("look_id"), status.get("strength"),
                  status.get("profile"), status.get("s2_path")))
        issues = session_issues(status)
        if issues:
            res.step("session_health", "FAIL", "; ".join(issues))
            return res.finish("FAIL", "session 状态异常: " + "; ".join(issues))
        res.step("session_health", "PASS",
                 "refresh_pending=%s refresh_state=%s fault=%s s2_fault=%s last_error=%s refresh_error=%s" %
                 (status.get("refresh_pending"), status.get("refresh_state"),
                  status.get("fault"), status.get("s2_fault"), status.get("last_error"),
                  status.get("refresh_error")))
        if not state_present:
            res.info("loader status 正常但未看到 /var/run/%s（请确认权限/路径）" % state_name)
        return res.finish("PASS", "LUT session 健康 (pid=%d look=%s)" % (pid, status.get("look_id")))
    finally:
        telnet.close()


def run_focus(_args):
    res = CaseResult("focus")
    out("")
    out("=== LUT acceptance: focus (半按/全按/释放) ===")
    out("target=%s mode=%s" % (OPT.camera, "WRITE-ENABLED(--allow-writes)" if OPT.allow_writes else "READ-ONLY"))
    if not OPT.allow_writes:
        out("  [WARN] focus 需要向相机注入按键事件；脚本默认只读，本次不连接、不注入。")
        out("  [SKIP] 如需执行请追加 --allow-writes（将注入 Super_L/Super_R，不改相机设置/系统分区）")
        res.step("precondition", "SKIP", "默认只读，未提供 --allow-writes")
        return res.finish("SKIP", "需要 --allow-writes")
    telnet = open_telnet(res)
    if telnet is None:
        return res.finish("SKIP", "camera offline")
    try:
        basics = read_basics(telnet, include_meta=False)
        if basics is None or basics.get("pid") is None:
            res.step("camera_process", "FAIL", "无法读取相机进程")
            return res.finish("FAIL", "相机进程不可读")
        pid = basics["pid"]
        base_uptime = basics.get("uptime")
        res.step("camera_process", "PASS", "pid=%d uptime=%s" % (pid, base_uptime))
        # daemon HTTP 与转盘模式
        try:
            info = api_json("/api/v1/camera/info", timeout=4.0)
            cam_status = api_json("/api/v1/camera/status", timeout=4.0)
        except Exception as exc:
            res.step("daemon_http", "SKIP", "daemon HTTP 不可达，无法注入按键: %s" % str(exc)[:100])
            return res.finish("SKIP", "daemon HTTP 不可达")
        if info.get("model") != "NX300" or info.get("fw_ver") != "1.45":
            res.info("相机标识=%r（预期 NX300/1.45）" % info)
        if cam_status.get("mode") not in ("P", "A", "S", "M"):
            res.step("dial_mode", "SKIP",
                     "转盘模式=%r 非 P/A/S/M，未注入按键" % cam_status.get("mode"))
            return res.finish("SKIP", "转盘不在 P/A/S/M")
        res.step("daemon_http", "PASS",
                 "model=%s fw=%s mode=%s battery=%s" %
                 (info.get("model"), info.get("fw_ver"), cam_status.get("mode"),
                  cam_status.get("battery_level")))
        # loader baseline
        base_status, base_issues = wait_session_settled(telnet, pid, timeout=OPT.settle_timeout)
        if base_status is None:
            res.step("lut_active", "SKIP", "无法读取 loader status")
            return res.finish("SKIP", "loader status 不可用")
        if not lut_active(base_status):
            res.step("lut_active", "SKIP",
                     "LUT 未激活（installed=%s enabled=%s profile=%s s2_path=%s）；请先 apply/continuous" %
                     (base_status.get("installed"), base_status.get("enabled"),
                      base_status.get("profile"), base_status.get("s2_path")))
            return res.finish("SKIP", "LUT 未激活")
        if base_issues:
            res.step("lut_session", "FAIL", "基线 session 异常: " + "; ".join(base_issues))
            return res.finish("FAIL", "基线 session 异常")
        res.step("lut_session", "PASS",
                 "look_id=%s rendered=%s s2_frames=%s refresh_pending=%s refresh_state=%s" %
                 (base_status.get("look_id"), base_status.get("rendered"),
                  base_status.get("s2_frames"), base_status.get("refresh_pending"),
                  base_status.get("refresh_state")))

        overall_failed = False
        last_rendered_before = base_status
        keys_maybe_held = False

        # ---- 阶段 1: 半按对焦 ----
        out("  [WARN] 即将注入半按(S1=Super_L)：keydown Super_L 保持 %.1fs 后 keyup Super_L；"
            "不修改相机设置/系统分区。" % OPT.half_hold)
        half_ok = True
        half_reason = ""
        try:
            keys_maybe_held = True
            inject_key("keydown=Super_L", timeout=3.0)
            hold_end = time.time() + OPT.half_hold
            while time.time() < hold_end:
                ok, pid_now, uptime_now, _http_ok, why = probe_responsive(telnet, attempts=1, timeout=3.0)
                if not ok:
                    half_ok = False
                    half_reason = "半按保持期间无响应: " + why
                    break
                if pid_now != pid:
                    half_ok = False
                    half_reason = "半按保持期间 pid 变化: %s -> %s（进程重启）" % (pid, pid_now)
                    break
                if uptime_now is not None and base_uptime is not None and uptime_now + 0.5 < base_uptime:
                    half_ok = False
                    half_reason = "半按保持期间 uptime 回退: %s -> %s（相机重启）" % (base_uptime, uptime_now)
                    break
                time.sleep(max(0.0, min(0.8, hold_end - time.time())))
        except Exception as exc:
            half_ok = False
            half_reason = "注入 keydown Super_L 失败: %s" % str(exc)[:120]
        finally:
            try:
                inject_key("keyup=Super_L", timeout=3.0)
            except Exception as exc:
                if half_ok:
                    half_ok = False
                    half_reason = "keyup Super_L 发送失败: %s" % str(exc)[:120]
        if half_ok:
            ok, pid_now, _up, _ho, why = probe_responsive(telnet, attempts=2, timeout=3.0)
            if not ok or pid_now != pid:
                half_ok = False
                half_reason = "半按释放后无响应/pid 变化: %s" % (why or ("pid=%s" % pid_now))
        if half_ok:
            st_half, issues = wait_session_settled(telnet, pid, timeout=OPT.settle_timeout)
            if st_half is None:
                half_ok = False
                half_reason = "半按释放后 loader status 不可用"
            elif issues:
                half_ok = False
                half_reason = "半按释放后 session 未恢复: " + "; ".join(issues)
            else:
                adv, st_adv = wait_frame_advance(telnet, pid, last_rendered_before, timeout=8.0)
                if not adv:
                    half_ok = False
                    half_reason = "半按释放后取景帧计数未推进(rendered=%s->%s)" % (
                        last_rendered_before.get("rendered"),
                        st_adv.get("rendered") if st_adv else None)
                else:
                    last_rendered_before = st_adv
                    half_reason = ("响应正常，session 恢复：refresh_pending=%s refresh_state=%s rendered=%s" %
                                   (st_adv.get("refresh_pending"), st_adv.get("refresh_state"),
                                    st_adv.get("rendered")))
        if half_ok:
            res.step("inject_half_press", "PASS", half_reason)
        else:
            overall_failed = True
            res.step("inject_half_press", "FAIL", half_reason)

        # ---- 阶段 2: 全按快门（拍照） ----
        if not half_ok:
            res.step("inject_full_press", "SKIP", "半按阶段失败，未继续全按注入")
        else:
            out("  [WARN] 即将注入全按快门(S1->S2->释放)，会在 SD 卡 DCIM 写入一张照片；"
                "不修改相机设置/系统分区。")
            full_ok = True
            full_reason = ""
            try:
                keys_maybe_held = True
                inject_key("keydown=Super_L", timeout=3.0)
                time.sleep(0.3)
                inject_key("keydown=Super_R", timeout=3.0)
                time.sleep(0.35)
                inject_key("keyup=Super_R", timeout=3.0)
                time.sleep(0.15)
                inject_key("keyup=Super_L", timeout=3.0)
            except Exception as exc:
                full_ok = False
                full_reason = "全按快门注入失败: %s" % str(exc)[:120]
            finally:
                for query in ("keyup=Super_R", "keyup=Super_L"):
                    try:
                        inject_key(query, timeout=2.0)
                    except Exception:
                        pass
            if full_ok:
                time.sleep(2.0)
                ok, pid_now, uptime_now, _ho, why = probe_responsive(telnet, attempts=3, timeout=4.0)
                if not ok:
                    full_ok = False
                    full_reason = "全按后相机无响应: " + why
                elif pid_now != pid:
                    full_ok = False
                    full_reason = "全按后 pid 变化: %s -> %s" % (pid, pid_now)
                elif base_uptime is not None and uptime_now is not None and uptime_now + 0.5 < base_uptime:
                    full_ok = False
                    full_reason = "全按后 uptime 回退（相机重启）"
            if full_ok:
                st_full, issues = wait_session_settled(telnet, pid, timeout=max(OPT.settle_timeout, 15.0))
                if st_full is None:
                    full_ok = False
                    full_reason = "全按后 loader status 不可用"
                elif issues:
                    full_ok = False
                    full_reason = "全按后 session 未恢复: " + "; ".join(issues)
                else:
                    adv, st_adv = wait_frame_advance(telnet, pid, last_rendered_before, timeout=10.0)
                    if not adv:
                        full_ok = False
                        full_reason = "全按后取景帧计数未推进(rendered=%s->%s)" % (
                            last_rendered_before.get("rendered"),
                            st_adv.get("rendered") if st_adv else None)
                    else:
                        full_reason = ("响应正常，session 恢复：refresh_pending=%s refresh_state=%s rendered=%s" %
                                       (st_adv.get("refresh_pending"), st_adv.get("refresh_state"),
                                        st_adv.get("rendered")))
            if full_ok:
                res.step("inject_full_press", "PASS", full_reason)
            else:
                overall_failed = True
                res.step("inject_full_press", "FAIL", full_reason)

        # ---- 可选：人工休眠/唤醒半自动检查 ----
        if OPT.sleep_test:
            if not sys.stdin.isatty():
                res.step("sleep_wake", "SKIP", "非交互终端，无法等待人工休眠/唤醒")
            else:
                out("  [WARN] 休眠/唤醒为半自动步骤：请让相机进入休眠（等待自动休眠或按机身电源键），"
                    "再唤醒回到取景，然后按 Enter。")
                try:
                    input("  完成休眠+唤醒后按 Enter 继续...")
                except (EOFError, KeyboardInterrupt):
                    out("")
                ok, pid_now, _up, _ho, why = probe_responsive(telnet, attempts=3, timeout=4.0)
                sleep_ok = ok and pid_now == pid
                reason = why if not sleep_ok else ""
                if sleep_ok:
                    st_sleep, issues = wait_session_settled(telnet, pid, timeout=max(OPT.settle_timeout, 15.0))
                    if st_sleep is None or issues:
                        sleep_ok = False
                        reason = "唤醒后 session 未恢复: " + ("; ".join(issues) or "status 不可用")
                    else:
                        adv, st_adv = wait_frame_advance(telnet, pid, last_rendered_before, timeout=10.0)
                        if not adv:
                            sleep_ok = False
                            reason = "唤醒后取景帧计数未推进"
                        else:
                            reason = ("唤醒后正常：refresh_pending=%s refresh_state=%s rendered=%s" %
                                      (st_adv.get("refresh_pending"), st_adv.get("refresh_state"),
                                       st_adv.get("rendered")))
                if sleep_ok:
                    res.step("sleep_wake", "PASS", reason)
                else:
                    overall_failed = True
                    res.step("sleep_wake", "FAIL", reason)

        if overall_failed:
            return res.finish("FAIL", "对焦/快门注入阶段存在卡死或 session 未恢复")
        return res.finish("PASS", "半按/全按/释放均响应正常，session 归零恢复，帧持续推进")
    finally:
        # 安全兜底：仅在确实注入过按键时才补发释放，避免只读场景产生写入
        if keys_maybe_held:
            try:
                inject_key("keyup=Super_R", timeout=2.0)
                inject_key("keyup=Super_L", timeout=2.0)
            except Exception:
                pass
        telnet.close()


def wait_new_files(telnet, baseline_paths, timeout):
    deadline = time.time() + timeout
    last = None
    last_error = ""
    while True:
        listing, error = list_dcim(telnet)
        if listing is not None:
            last = listing
            last_error = ""
            new = [e for e in listing if e["rel"] not in baseline_paths]
            raws, jpgs = pair_stems(new)
            if set(raws) & set(jpgs):
                time.sleep(0.8)
                refreshed, _ = list_dcim(telnet)
                if refreshed is not None:
                    last = refreshed
                return last, ""
        elif error:
            last_error = error
        if time.time() >= deadline:
            return last, last_error or ("等待 %.1fs 未发现完整 RAW+JPEG 对" % timeout)
        time.sleep(1.0)


def run_raw(_args):
    res = CaseResult("raw")
    out("")
    out("=== LUT acceptance: raw (RAW+JPEG 与实时 LUT 共存) ===")
    out("target=%s mode=%s" % (OPT.camera, "WRITE-ENABLED(--allow-writes)" if OPT.allow_writes else "READ-ONLY"))
    telnet = open_telnet(res)
    if telnet is None:
        return res.finish("SKIP", "camera offline")
    keys_maybe_held = False
    try:
        basics = read_basics(telnet, include_meta=False)
        if basics is None or basics.get("pid") is None:
            res.step("camera_process", "FAIL", "无法读取相机进程")
            return res.finish("FAIL", "相机进程不可读")
        pid = basics["pid"]
        base_status, base_issues = wait_session_settled(telnet, pid, timeout=OPT.settle_timeout)
        if base_status is None:
            res.step("lut_active", "SKIP", "无法读取 loader status")
            return res.finish("SKIP", "loader status 不可用")
        if not lut_active(base_status):
            res.step("lut_active", "SKIP",
                     "LUT 未激活（installed=%s enabled=%s profile=%s s2_path=%s）；请先 apply/continuous" %
                     (base_status.get("installed"), base_status.get("enabled"),
                      base_status.get("profile"), base_status.get("s2_path")))
            return res.finish("SKIP", "LUT 未激活")
        if base_issues:
            res.step("lut_active", "FAIL", "LUT session 基线异常: " + "; ".join(base_issues))
            return res.finish("FAIL", "LUT session 基线异常")
        res.step("lut_active", "PASS",
                 "look_id=%s strength=%s s2_path=%s refresh_pending=%s refresh_state=%s" %
                 (base_status.get("look_id"), base_status.get("strength"),
                  base_status.get("s2_path"), base_status.get("refresh_pending"),
                  base_status.get("refresh_state")))

        # 画质（daemon /api/v1/params）
        quality = None
        quality_name = None
        params = None
        try:
            params = api_json("/api/v1/params", timeout=4.0)
            quality = params.get("quality")
            quality_name = params.get("quality_name")
            out("  [INFO] params.quality=%r name=%r (3=RAW, 4/5/6=RAW+JPEG, 0-2=JPEG)" %
                (quality, quality_name))
        except Exception as exc:
            res.info("无法读取 /api/v1/params 画质信息: %s" % str(exc)[:100])
        raw_jpeg_mode = (
            quality in (4, 5, 6)
            or (isinstance(quality_name, str) and "RAW+" in quality_name)
        )
        if quality is not None and not raw_jpeg_mode:
            res.step("raw_jpeg_mode", "SKIP",
                     "当前画质=%r(%r) 非 RAW+JPEG；请手动在相机切到 RAW+JPEG 后重跑"
                     "（脚本不改相机设置；加 --allow-writes 可由脚本触发快门）" % (quality, quality_name))
            return res.finish("SKIP", "画质非 RAW+JPEG")

        # DCIM 基线
        baseline_entries, dcim_err = list_dcim(telnet)
        if baseline_entries is None:
            res.step("dcim_list", "SKIP", "读取 DCIM 失败: %s" % dcim_err)
            return res.finish("SKIP", "DCIM 不可读")
        baseline_paths = {e["rel"] for e in baseline_entries}
        n_jpg = sum(1 for e in baseline_entries if e["kind"] == "jpeg")
        n_raw = sum(1 for e in baseline_entries if e["kind"] == "raw")
        res.step("dcim_list", "PASS",
                 "DCIM 可读: 目录项=%d (JPG=%d SRW=%d)" % (len(baseline_entries), n_jpg, n_raw))

        # ---- 只读模式：复查最新一对 ----
        if not OPT.allow_writes:
            pair = find_latest_pair(baseline_entries)
            if not pair:
                res.step("raw_jpeg_pair", "SKIP",
                         "DCIM 中未找到同名 .SRW+.JPG 对；请手动切 RAW+JPEG 拍摄后重跑，"
                         "或加 --allow-writes 由脚本触发快门并做前后比对")
                return res.finish("SKIP", "只读模式未发现现有 RAW+JPEG 对")
            raw_entry, jpg_entry = pair
            res.step("raw_jpeg_pair", "PASS",
                     "发现现有同名对: %s(%d B) + %s(%d B)（只读复查）" %
                     (raw_entry["rel"], raw_entry["size"], jpg_entry["rel"], jpg_entry["size"]))
            verdict = evaluate_jpeg_artifacts(res, jpg_entry, base_status.get("look_id"))
            if verdict == "FAIL":
                return res.finish("FAIL", "现有 RAW+JPEG 对的 LUT 自动判定失败")
            if verdict == "MANUAL":
                return res.finish("PASS",
                                  "只读复查：RAW+JPEG 同名对存在；LUT 外观需人工确认（未触发新照片）")
            return res.finish("PASS", "只读复查：RAW+JPEG 同名对存在且图像判定为黑白 LUT 生效")

        # ---- 写入模式：确认可注入快门 ----
        if quality is None:
            res.info("画质未知（daemon /api/v1/params 不可用），将继续拍照并按 DCIM 文件对判定")
        else:
            res.step("raw_jpeg_mode", "PASS", "当前画质=%r(%r) 已是 RAW+JPEG" % (quality, quality_name))
        try:
            api_json("/api/v1/camera/info", timeout=4.0)
        except Exception as exc:
            res.step("daemon_http", "SKIP", "daemon HTTP 不可达，无法触发快门: %s" % str(exc)[:100])
            return res.finish("SKIP", "daemon HTTP 不可达")
        try:
            cam_status = api_json("/api/v1/camera/status", timeout=4.0)
        except Exception as exc:
            res.step("daemon_http", "FAIL", "无法读取相机状态: %s" % str(exc)[:100])
            return res.finish("FAIL", "相机状态不可读")
        if cam_status.get("mode") not in ("P", "A", "S", "M"):
            res.step("dial_mode", "SKIP",
                     "转盘模式=%r 非 P/A/S/M，不触发快门" % cam_status.get("mode"))
            return res.finish("SKIP", "转盘不在 P/A/S/M")
        res.step("daemon_http", "PASS", "daemon 可达 mode=%s battery=%s" %
                 (cam_status.get("mode"), cam_status.get("battery_level")))

        base_rendered = base_status
        out("  [WARN] 即将通过 daemon 注入快门：keydown Super_L -> keydown Super_R -> "
            "keyup Super_R -> keyup Super_L；会在 SD 卡 DCIM 写入一张 RAW+JPEG，"
            "不修改相机设置/系统分区。")
        shoot_ok = True
        shoot_reason = ""
        try:
            keys_maybe_held = True
            inject_key("keydown=Super_L", timeout=3.0)
            time.sleep(0.3)
            inject_key("keydown=Super_R", timeout=3.0)
            time.sleep(0.35)
            inject_key("keyup=Super_R", timeout=3.0)
            time.sleep(0.15)
            inject_key("keyup=Super_L", timeout=3.0)
        except Exception as exc:
            shoot_ok = False
            shoot_reason = "快门注入失败: %s" % str(exc)[:120]
        finally:
            for query in ("keyup=Super_R", "keyup=Super_L"):
                try:
                    inject_key(query, timeout=2.0)
                except Exception:
                    pass
        if not shoot_ok:
            res.step("shoot", "FAIL", shoot_reason)
            return res.finish("FAIL", shoot_reason)
        res.step("shoot", "PASS", "全按快门注入完成，等待 DCIM 落盘（最长 %.1fs）" % OPT.shot_timeout)

        listing, wait_err = wait_new_files(telnet, baseline_paths, OPT.shot_timeout)
        if listing is None:
            res.step("new_files", "FAIL", "等待新文件时 DCIM 不可读: %s" % wait_err)
            return res.finish("FAIL", "DCIM 不可读")
        new_entries = [e for e in listing if e["rel"] not in baseline_paths]
        new_jpg = [e for e in new_entries if e["kind"] == "jpeg"]
        new_raw = [e for e in new_entries if e["kind"] == "raw"]
        if not new_entries:
            res.step("new_files", "FAIL",
                     "超时 %.1fs 内 DCIM 未发现新文件（%s）" %
                     (OPT.shot_timeout, wait_err or "快门可能未生效/写入失败"))
            return res.finish("FAIL", "未产生新照片")
        for entry in new_entries[:10]:
            out("  [INFO] new_file: %s size=%d kind=%s" % (entry["rel"], entry["size"], entry["kind"]))
        raws, jpgs = pair_stems(new_entries)
        paired_stems = sorted(set(raws) & set(jpgs))
        if not paired_stems:
            missing = []
            if not new_raw:
                missing.append("SRW(RAW)")
            if not new_jpg:
                missing.append("JPG(JPEG)")
            res.step("new_files", "FAIL",
                     "新文件不完整：新增 SRW=%d JPG=%d，缺少 %s（检查画质是否真的 RAW+JPEG）" %
                     (len(new_raw), len(new_jpg), ",".join(missing) or "同名前缀对"))
            return res.finish("FAIL", "未形成 RAW+JPEG 对")
        # 取最新完整对（entries 按时间新到旧）
        chosen = None
        for entry in new_entries:
            if entry["kind"] != "jpeg":
                continue
            stem = os.path.splitext(os.path.basename(entry["rel"]))[0].lower()
            if stem in raws:
                chosen = (raws[stem], entry)
                break
        raw_entry, jpg_entry = chosen
        if raw_entry["size"] <= 1024 or jpg_entry["size"] <= 1024:
            res.step("new_files", "FAIL",
                     "新文件大小异常: %s=%d B, %s=%d B" %
                     (raw_entry["rel"], raw_entry["size"], jpg_entry["rel"], jpg_entry["size"]))
            return res.finish("FAIL", "RAW/JPEG 文件大小异常")
        res.step("new_files", "PASS",
                 "新增 RAW+JPEG 对: %s(%d B) + %s(%d B)" %
                 (raw_entry["rel"], raw_entry["size"], jpg_entry["rel"], jpg_entry["size"]))

        # 拍照后 LUT session 仍健康且帧计数推进
        st_post, post_issues = wait_session_settled(telnet, pid, timeout=max(OPT.settle_timeout, 15.0))
        if st_post is None or post_issues:
            res.step("lut_after_shot", "FAIL",
                     "拍照后 loader session 异常/未恢复: %s" %
                     ("; ".join(post_issues) if post_issues else "loader status 不可用"))
            return res.finish("FAIL", "拍照后 LUT session 异常")
        adv, st_adv = wait_frame_advance(telnet, pid, base_rendered, timeout=10.0)
        if not adv:
            res.step("lut_after_shot", "FAIL",
                     "拍照后 session 参数恢复但取景帧计数未推进（实时 LUT 预览可能停住）: rendered=%s->%s" %
                     (base_rendered.get("rendered"), st_adv.get("rendered") if st_adv else None))
            return res.finish("FAIL", "拍照后实时取景未恢复")
        res.step("lut_after_shot", "PASS",
                 "拍照后 LUT session 正常：refresh_pending=%s refresh_state=%s s2_path=%s rendered=%s->%s" %
                 (st_adv.get("refresh_pending"), st_adv.get("refresh_state"),
                  st_adv.get("s2_path"), base_rendered.get("rendered"), st_adv.get("rendered")))

        verdict = evaluate_jpeg_artifacts(res, jpg_entry, base_status.get("look_id"))
        if verdict == "FAIL":
            return res.finish("FAIL", "RAW+JPEG 文件已生成但 LUT 自动判定失败")
        if verdict == "MANUAL":
            return res.finish("PASS",
                              "RAW+JPEG 与实时 LUT 结构/会话已验证；LUT 外观需人工确认（见上方提示）")
        return res.finish("PASS", "RAW+JPEG 与实时 LUT 共存验证通过（图像自动判定为黑白）")
    finally:
        if keys_maybe_held:
            try:
                inject_key("keyup=Super_R", timeout=2.0)
                inject_key("keyup=Super_L", timeout=2.0)
            except Exception:
                pass
        telnet.close()


def run_stability(_args):
    res = CaseResult("stability")
    out("")
    out("=== LUT acceptance: stability (只读, %ss) ===" % _args.seconds)
    out("target=%s interval=%ss fps_url=%s min_fps=%.1f min_mem=%d kB" %
        (OPT.camera, OPT.interval, OPT.stream_url or
         ("http://%s:8081/?scale=3" % OPT.camera), OPT.min_fps, OPT.min_mem_kb))
    telnet = open_telnet(res)
    if telnet is None:
        return res.finish("SKIP", "camera offline")
    try:
        baseline = read_basics(telnet, include_meta=False, timeout=10.0)
        if baseline is None or baseline.get("pid") is None:
            res.step("baseline", "FAIL", "无法读取相机进程/uptime/内存")
            return res.finish("FAIL", "相机基线不可读")
        base_status, base_issues = wait_session_settled(telnet, baseline["pid"], timeout=OPT.settle_timeout)
        if base_status is None:
            res.step("baseline", "SKIP", "无法读取 loader status（可能未 apply）")
            return res.finish("SKIP", "loader status 不可用")
        if not lut_active(base_status):
            res.step("lut_active", "SKIP",
                     "LUT 未激活（installed=%s enabled=%s profile=%s s2_path=%s）；稳定性验收不适用" %
                     (base_status.get("installed"), base_status.get("enabled"),
                      base_status.get("profile"), base_status.get("s2_path")))
            return res.finish("SKIP", "LUT 未激活")
        if base_issues:
            res.step("baseline", "FAIL", "基线 session 异常: " + "; ".join(base_issues))
            return res.finish("FAIL", "基线 session 异常")
        res.step("baseline", "PASS",
                 "pid=%d uptime=%ss MemFree=%s kB MemAvail=%s kB look_id=%s rendered=%s" %
                 (baseline["pid"], baseline.get("uptime"), baseline.get("memfree_kb"),
                  baseline.get("memavail_kb"), base_status.get("look_id"),
                  base_status.get("rendered")))

        # ---- FPS 起始测量 ----
        stream_url = OPT.stream_url or ("http://%s:8081/?scale=3" % OPT.camera)
        fps_runs = []
        fps_skipped_reason = ""
        if OPT.no_fps:
            res.step("fps", "SKIP", "--no-fps 指定跳过 FPS 测量")
        else:
            try:
                result = measure_stream_fps(stream_url, OPT.fps_seconds)
                fps_runs.append(("start", result))
                res.info("FPS(start) avg=%.2f frames=%d wall=%.1fs median_gap=%.0fms max_gap=%.0fms" %
                         (result["fps"], result["frames"], result["wall"],
                          result["gap_median_ms"], result["gap_max_ms"]))
            except Exception as exc:
                fps_skipped_reason = "起始 FPS 测量失败（mjpeg_proxy 未启动/流不可达）: %s" % str(exc)[:100]
                res.step("fps", "SKIP", fps_skipped_reason)

        # ---- 持续采样 ----
        start_ts = time.time()
        deadline = start_ts + OPT.seconds
        samples = []
        issues = []
        prev_pid = baseline["pid"]
        prev_uptime = baseline.get("uptime")
        unresponsive = 0
        reboot_events = []
        mem_violations = []
        pending_nonzero = 0
        bad_state_samples = 0
        max_pending = 0
        max_rendered = base_status.get("rendered", 0)
        max_s2_frames = base_status.get("s2_frames", 0)
        mem_min = effective_mem_kb(baseline)
        mem_max = mem_min
        sample_index = 0
        wrote_header = False
        while True:
            t_sample = time.time()
            elapsed = t_sample - start_ts
            sample_index += 1
            basics = read_basics(telnet, include_meta=False, timeout=8.0)
            status = None
            status_reason = ""
            if basics is None or basics.get("pid") is None:
                unresponsive += 1
                issues.append("t=%.1fs 相机无响应/telnet 失败" % elapsed)
            else:
                pid_now = basics["pid"]
                uptime_now = basics.get("uptime")
                mem_now = effective_mem_kb(basics)
                if pid_now != prev_pid:
                    reboot_events.append("t=%.1fs pid %s->%s" % (elapsed, prev_pid, pid_now))
                if uptime_now is not None and prev_uptime is not None and uptime_now + 0.5 < prev_uptime:
                    reboot_events.append("t=%.1fs uptime %s->%s（重启）" %
                                         (elapsed, prev_uptime, uptime_now))
                if mem_now is not None:
                    mem_min = mem_now if mem_min is None else min(mem_min, mem_now)
                    mem_max = mem_now if mem_max is None else max(mem_max, mem_now)
                    if mem_now < OPT.min_mem_kb:
                        mem_violations.append("t=%.1fs mem=%s kB < %d kB" % (elapsed, mem_now, OPT.min_mem_kb))
                prev_pid = pid_now
                if uptime_now is not None:
                    prev_uptime = uptime_now
                status, status_reason = loader_status(telnet, pid_now)
                if status is None:
                    unresponsive += 1
                    issues.append("t=%.1fs loader status 不可读: %s" % (elapsed, status_reason))
                else:
                    fatal = has_fatal_session_issue(status)
                    if fatal:
                        issues.append("t=%.1fs session 故障: %s" % (elapsed, "; ".join(fatal)))
                    rp = _int_field(status, "refresh_pending")
                    rs = _int_field(status, "refresh_state")
                    if rp not in (None, 0):
                        pending_nonzero += 1
                        max_pending = max(max_pending, rp)
                    if rs not in (None, 0, 7):
                        bad_state_samples += 1
                    try:
                        max_rendered = max(max_rendered, int(status.get("rendered", 0)))
                        max_s2_frames = max(max_s2_frames, int(status.get("s2_frames", 0)))
                    except (TypeError, ValueError):
                        pass
                if not wrote_header:
                    out("  [INFO] 采样字段: t elapsed, uptime, pid, mem_kb, refresh_pending/state, "
                        "s2_path, rendered, s2_frames, fault")
                    wrote_header = True
                out("  [SAMPLE %02d] t=%.1fs uptime=%s pid=%s mem=%s kB "
                    "refresh_pending=%s refresh_state=%s s2_path=%s rendered=%s s2_frames=%s fault=%s" %
                    (sample_index, elapsed,
                     basics.get("uptime"), basics.get("pid"), effective_mem_kb(basics),
                     status.get("refresh_pending") if status else "?",
                     status.get("refresh_state") if status else "?",
                     status.get("s2_path") if status else "?",
                     status.get("rendered") if status else "?",
                     status.get("s2_frames") if status else "?",
                     status.get("fault") if status else "?"))
            samples.append((elapsed, basics, status))
            now = time.time()
            if now - start_ts >= OPT.seconds:
                break
            next_target = start_ts + sample_index * OPT.interval
            sleep_time = next_target - time.time()
            if sleep_time < 0:
                sleep_time = min(OPT.interval, max(0.0, deadline - time.time()))
            if sleep_time > 0:
                time.sleep(sleep_time)

        # ---- 结束收尾：等待 pending/state 归零 ----
        final_pid = prev_pid
        final_status, final_issues = wait_session_settled(telnet, final_pid,
                                                          timeout=max(OPT.settle_timeout, 5.0))
        if final_status is None:
            res.step("final_session", "FAIL", "结束时无法读取 loader status")
            issues.append("结束时 loader status 不可用")
            final_rendered = None
        else:
            if final_issues:
                res.step("final_session", "FAIL",
                         "结束时 session 未归零/恢复: " + "; ".join(final_issues))
                issues.append("结束时 session 未归零/恢复: " + "; ".join(final_issues))
            else:
                res.step("final_session", "PASS",
                         "结束时 refresh_pending=%s refresh_state=%s fault=%s s2_fault=%s last_error=%s" %
                         (final_status.get("refresh_pending"), final_status.get("refresh_state"),
                          final_status.get("fault"), final_status.get("s2_fault"),
                          final_status.get("last_error")))
            final_rendered = final_status.get("rendered")
            if not frame_advanced(base_status, final_status):
                issues.append("渲染/取景帧计数未推进: baseline rendered=%s -> final rendered=%s" %
                              (base_status.get("rendered"), final_status.get("rendered")))
        if pending_nonzero:
            res.info("采样期间 refresh_pending 非零次数=%d/%d，最大=%d；结束时已按最终状态判定" %
                     (pending_nonzero, len(samples), max_pending))
        if bad_state_samples:
            res.info("采样期间 refresh_state 处于过渡态(非0/7)次数=%d/%d" %
                     (bad_state_samples, len(samples)))

        # ---- FPS 结束测量 ----
        fps_fail = False
        if fps_skipped_reason:
            fps_status = "SKIP"
        elif OPT.no_fps:
            fps_status = "SKIP"
        else:
            try:
                result = measure_stream_fps(stream_url, OPT.fps_seconds)
                fps_runs.append(("end", result))
                res.info("FPS(end) avg=%.2f frames=%d wall=%.1fs median_gap=%.0fms max_gap=%.0fms" %
                         (result["fps"], result["frames"], result["wall"],
                          result["gap_median_ms"], result["gap_max_ms"]))
                fps_status = "PASS"
                for tag, run in fps_runs:
                    if run["fps"] < OPT.min_fps:
                        fps_status = "FAIL"
                        fps_fail = True
                        issues.append("FPS(%s)=%.2f < %.1f" % (tag, run["fps"], OPT.min_fps))
                if fps_status == "PASS":
                    res.step("fps", "PASS",
                             "avg=%.2f/%.2f fps >= %.1f；中位帧间隔=%.0fms 最大=%.0fms" %
                             (fps_runs[0][1]["fps"], fps_runs[-1][1]["fps"], OPT.min_fps,
                              fps_runs[-1][1]["gap_median_ms"], fps_runs[-1][1]["gap_max_ms"]))
                else:
                    res.step("fps", "FAIL", "; ".join([i for i in issues if i.startswith("FPS(")]))
            except Exception as exc:
                if fps_runs:
                    fps_fail = True
                    fps_status = "FAIL"
                    issues.append("FPS 复测失败（流中断）: %s" % str(exc)[:100])
                    res.step("fps", "FAIL", "起始测得 %.2f fps，但结束复测失败: %s" %
                             (fps_runs[0][1]["fps"], str(exc)[:100]))
                else:
                    fps_status = "SKIP"
                    res.step("fps", "SKIP", "FPS 结束测量失败: %s" % str(exc)[:100])

        # ---- 汇总 ----
        if unresponsive:
            issues.append("无响应/loader 失败次数=%d" % unresponsive)
        if reboot_events:
            issues.extend(["重启迹象: " + e for e in reboot_events[:3]])
        if mem_violations:
            issues.extend(mem_violations[:3])
        res.info("统计: samples=%d 无响应=%d 重启事件=%d 内存 min/max=%s/%s kB "
                 "refresh_pending非零=%d 过渡态=%d 渲染总计=%s s2_frames=%s" %
                 (len(samples), unresponsive, len(reboot_events), mem_min, mem_max,
                  pending_nonzero, bad_state_samples, max_rendered, max_s2_frames))
        if issues:
            res.step("stability", "FAIL", "; ".join(issues[:6]))
            return res.finish("FAIL", "; ".join(issues[:3]))
        if fps_status == "SKIP" and not OPT.no_fps:
            res.step("stability", "PASS", "持续 %ss 稳定；FPS 未实测（%s）" %
                     (_args.seconds, fps_skipped_reason or "跳过"))
            return res.finish("PASS", "核心稳定性通过；FPS=SKIP 未实测")
        res.step("stability", "PASS",
                 "持续 %ss 响应正常、无重启、内存>=%d kB、session 归零恢复、帧计数推进" %
                 (_args.seconds, OPT.min_mem_kb))
        return res.finish("PASS", "稳定性通过")
    finally:
        telnet.close()


def run_all(args):
    out("")
    out("=== LUT acceptance: ALL ===")
    out("target=%s cases=status,focus,raw,stability allow_writes=%s" %
        (OPT.camera, OPT.allow_writes))
    order = [
        ("status", run_status),
        ("focus", run_focus),
        ("raw", run_raw),
        ("stability", run_stability),
    ]
    results = []
    offline_reason = None
    for name, func in order:
        if offline_reason is not None:
            res = CaseResult(name)
            res.offline = True
            out("")
            out("=== LUT acceptance: %s (前置状态已离线，跳过) ===" % name)
            res.step("camera_telnet", "SKIP", offline_reason)
            res.finish("SKIP", offline_reason)
            results.append(res)
            continue
        res = func(args)
        results.append(res)
        if res.offline:
            offline_reason = "camera offline（同一次运行中前置项已确认相机不可达）"
    out("")
    out("========== SUMMARY ==========")
    for res in results:
        out("%-10s : %-4s %s" % (res.name, res.status, res.summary))
    any_fail = any(r.status == "FAIL" for r in results)
    any_pass = any(r.status == "PASS" for r in results)
    all_skip = all(r.status == "SKIP" for r in results)
    if any_fail:
        overall = "FAIL"
    elif any_pass:
        overall = "PASS"
    else:
        overall = "SKIP"
    out("OVERALL    : %s" % overall)
    if any_fail:
        return "FAIL"
    if all_skip:
        return "SKIP"
    return "PASS"


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def build_parser():
    parser = argparse.ArgumentParser(
        prog="lut_acceptance.py",
        description="NX300 LUT 移植实机验收脚本：status / stability / focus / raw / all。"
                    "默认只读；注入按键或触发拍照必须显式加 --allow-writes。",
        epilog=(
            "示例:\n"
            "  python D:\\nx300work\\tools\\lut_acceptance.py --help\n"
            "  python D:\\nx300work\\tools\\lut_acceptance.py status\n"
            "  python D:\\nx300work\\tools\\lut_acceptance.py stability --seconds 600 --interval 5\n"
            "  python D:\\nx300work\\tools\\lut_acceptance.py focus --allow-writes --sleep-test\n"
            "  python D:\\nx300work\\tools\\lut_acceptance.py raw --allow-writes --save-dir D:\\nx300work\\out\\acceptance\n"
            "  python D:\\nx300work\\tools\\lut_acceptance.py all --allow-writes --seconds 300\n"
            "\n前提：相机已按 cam_control.py 完成 apply/continuous，LUT session 处于激活状态；\n"
            "daemon HTTP :80 可访问；FPS 默认读取 mjpeg_proxy :8081 流（未启动则该子项 SKIP）。\n"
            "退出码：PASS=0，FAIL=1，SKIP=2。"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("command", nargs="?", choices=["status", "stability", "focus", "raw", "all"],
                        help="验收项（也可用 --case 指定）")
    parser.add_argument("--case", dest="case", choices=["status", "stability", "focus", "raw", "all"],
                        help="验收项（与位置参数二选一）")
    parser.add_argument("--camera", default=os.environ.get("NX300_CAMERA", DEFAULT_CAMERA),
                        help="相机 IP（默认 %s，可用 NX300_CAMERA 覆盖）" % DEFAULT_CAMERA)
    parser.add_argument("--http-port", type=int, default=80,
                        help="相机 daemon HTTP 端口（默认 80）")
    parser.add_argument("--connect-timeout", type=float, default=4.0,
                        help="telnet 连接超时秒（默认 4）")
    parser.add_argument("--allow-writes", action="store_true",
                        help="允许按键注入/触发快门（默认只读；仅写入相机 SD DCIM，不改设置/系统分区）")
    parser.add_argument("--seconds", type=float, default=60.0,
                        help="stability 持续时间秒（默认 60）")
    parser.add_argument("--interval", type=float, default=5.0,
                        help="stability 采样间隔秒（默认 5）")
    parser.add_argument("--settle-timeout", type=float, default=10.0,
                        help="等待 session refresh_pending/state 归零的超时秒（默认 10）")
    parser.add_argument("--fps-seconds", type=float, default=5.0,
                        help="单次 FPS 测量时长秒（默认 5）")
    parser.add_argument("--stream-url", default=None,
                        help="MJPEG 流地址（默认 http://<cam>:8081/?scale=3）")
    parser.add_argument("--min-fps", type=float, default=5.0,
                        help="stability 最低平均 FPS（默认 5.0）")
    parser.add_argument("--no-fps", action="store_true",
                        help="stability 跳过 FPS 测量")
    parser.add_argument("--min-mem-kb", type=int, default=2048,
                        help="stability 内存下限 kB（按 MemAvailable，缺失则 MemFree；默认 2048）")
    parser.add_argument("--half-hold", type=float, default=2.0,
                        help="focus 半按保持秒数（默认 2.0）")
    parser.add_argument("--sleep-test", action="store_true",
                        help="focus --allow-writes 时附加交互式休眠/唤醒检查（手动休眠唤醒后按 Enter）")
    parser.add_argument("--shot-timeout", type=float, default=20.0,
                        help="raw 触发快门前后的文件落盘等待秒（默认 20）")
    parser.add_argument("--mono-max-spread", type=float, default=12.0,
                        help="raw 自动黑白判定阈值：平均通道差 max-min（默认 12.0）")
    parser.add_argument("--save-dir", default=None,
                        help="raw 下载到的 JPEG 本地保存目录（可选；默认不落盘）")
    return parser


def main(argv=None):
    global OPT
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.command and args.case and args.command != args.case:
        parser.error("位置参数 %r 与 --case %r 不一致" % (args.command, args.case))
    case = args.case or args.command
    if not case:
        parser.print_help()
        return 2
    if args.seconds <= 0:
        parser.error("--seconds 必须 > 0")
    if args.interval <= 0:
        parser.error("--interval 必须 > 0")
    if args.fps_seconds <= 0:
        parser.error("--fps-seconds 必须 > 0")
    OPT = args
    OPT.case = case
    out("SAFETY: 默认只读；不写系统分区；不修改 /mnt/mmc/autoexec.sh；"
        "不执行 stage/apply/restore；reused_cam_control=%s" % (bool(CC),))
    if case == "status":
        status = run_status(args)
    elif case == "stability":
        status = run_stability(args)
    elif case == "focus":
        status = run_focus(args)
    elif case == "raw":
        status = run_raw(args)
    else:
        status = run_all(args)
    if status == "PASS":
        return 0
    if status == "FAIL":
        return 1
    return 2


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except KeyboardInterrupt:
        out("")
        out("INTERRUPTED")
        raise SystemExit(130)
