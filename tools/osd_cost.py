"""测量 8781 OSD 轮询对相机 CPU 的影响。

用法:
  python osd_cost.py <轮询频率Hz> [持续秒数]
  例: python osd_cost.py 10 15

做法: 先读 8781 进程( mod 遥控 )的 utime+stime, 从本机按给定频率 POST
/api/v1/osd/get 模拟网页 UI 的 OSD 轮询, 再读一次, 输出该进程消耗的 CPU 秒。
"""
import os
import re
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cam  # noqa: E402

CAM_IP = "192.168.1.142"
OSD_URL = "http://%s:8781/api/v1/osd/get" % CAM_IP
HASHES = b"hashs=" + b"0" * 960


def find_pid(conn):
    out = cam.run(conn, "for p in /proc/[0-9]*; do c=$(tr '\\0' ' ' < $p/cmdline 2>/dev/null); "
                        "case \"$c\" in *nx-remote-controller.arm*) echo $(basename $p);; esac; done",
                wait=25)
    pids = re.findall(r"^\s*(\d+)\s*$", out, re.M)
    return pids[0] if pids else None


def cpu_ticks(conn, pid):
    out = cam.run(conn, "cat /proc/%s/stat" % pid, wait=20)
    m = re.search(r"\)\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+(\d+)\s+(\d+)",
                  out)
    if not m:
        return None
    return int(m.group(1)) + int(m.group(2))


def main():
    rate = float(sys.argv[1]) if len(sys.argv) > 1 else 10.0
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 15.0

    conn = cam.connect()
    if conn is None:
        print("相机 telnet 不可达")
        return 1
    try:
        pid = find_pid(conn)
        if not pid:
            print("找不到 8781 的 nx-remote-controller.arm 进程")
            return 1
        t0 = cpu_ticks(conn, pid)
        wall0 = time.time()
        n = 0
        ok = 0
        while time.time() - wall0 < seconds:
            req = urllib.request.Request(OSD_URL, data=HASHES, method="POST")
            try:
                with urllib.request.urlopen(req, timeout=3) as resp:
                    resp.read()
                    ok += 1
            except Exception:
                pass
            n += 1
            time.sleep(max(0.0, 1.0 / rate - 0.005))
        t1 = cpu_ticks(conn, pid)
        wall = time.time() - wall0
    finally:
        conn.close()

    if t0 is None or t1 is None:
        print("读取 /proc/%s/stat 失败" % pid)
        return 1
    ticks = t1 - t0
    cpu_sec = ticks / 100.0
    print("pid=%s 轮询=%.1fHz 时长=%.1fs 请求=%d 成功=%d" % (pid, rate, wall, n, ok))
    print("8781 进程 CPU: %.2f s (%.1f%% 单核)" % (cpu_sec, 100.0 * cpu_sec / wall))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
