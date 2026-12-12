"""从相机只读拉取原厂库并校验 sha256。

本仓库不随分发任何 Samsung 原厂二进制；需要时用这个脚本从你自己的相机上拉。

用法:
  python tools\\fetch_stock.py              # 拉取 + 校验 + 写入 lut-port/stock 与 lut-port/smartfilter-s2/stock
  python tools\\fetch_stock.py --libs264    # 额外生成 remote/tools/libs264-nx300-patched.so
  python tools\\fetch_stock.py --keep       # 结束后不清理相机 /tmp（调试用）

原理:
  telnet 到相机 -> 把需要的库拷到 /tmp 暂存 -> 起 busybox httpd -> 本机下载
  -> 校验大小与 sha256 -> 写入仓库对应目录 -> 关 httpd、删暂存目录

只读相机 /lib、/usr/lib、/usr/bin；相机上只写 /tmp（tmpfs，重启即失）。
"""
import argparse
import hashlib
import os
import sys
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cam  # noqa: E402  telnet helper

CAM_IP = "192.168.1.142"
PORT = 8097
STAGE = "/tmp/nx300_stock"

# name -> (size, sha256, 相机上的候选路径, 写入仓库的位置)
MANIFEST = [
    ("di-camera-app-nx300", 3217720,
     "05fe6c9e9bb95160567944fb01354b66f6b8a856f29cf5e2ec1b58d24fbe8f78",
     ["/usr/bin/di-camera-app-nx300", "/bin/di-camera-app-nx300"],
     ["lut-port/stock", "lut-port/smartfilter-s2/stock"]),
    ("libc-2.13.so", 1197388,
     "a3605b6ea309ef9fd5db3c30f85482a1fca4b38393e9c98a3be8a2bad284bb13",
     ["/lib/libc-2.13.so"],
     ["lut-port/stock", "lut-port/smartfilter-s2/stock"]),
    ("libpthread-2.13.so", 123261,
     "9efdcac03e36b6d770ece6c71af358cb30ef49cb448ed7d016de19ff5f5d475f",
     ["/lib/libpthread-2.13.so"],
     ["lut-port/smartfilter-s2/stock"]),
    ("libiq-fw-slpcam.so", 3993368,
     "430b7df1dbf87657f28ae93af1f550d1a45085b19e388d9d0b725bd448074b76",
     ["/usr/lib/libiq-fw-slpcam.so"],
     ["lut-port/stock", "lut-port/smartfilter-s2/stock"]),
    ("libudd.so.3.1", 1018360,
     "694fc7e7cf916cd440c0cbe7ebb7613da7019d1c2650907a37b061460775dfba",
     ["/usr/lib/libudd.so.3.1"],
     ["lut-port/stock", "lut-port/smartfilter-s2/stock"]),
    ("libcapture-fw-slpcam-nx300.so", 4791652,
     "c8daff589b585ed72842db24ad1a073e3028ab5a28f82f21f9bf5bea059030f2",
     ["/usr/lib/libcapture-fw-slpcam-nx300.so"],
     ["lut-port/smartfilter-s2/stock"]),
    ("libdi-alg-ipplatform.so", 59452,
     "f89efb4df089e392d2a3f121ac8cf29f597b6e5d78d0ea1822e93635de6908a7",
     ["/usr/lib/libdi-alg-ipplatform.so"],
     ["lut-port/smartfilter-s2/stock"]),
    ("libdi-alg-smartfilter.so", 47532,
     "d7b574aefd41542e1e867b18e3b598d6809bf8db3c651fd96051c5cca2f7be8a",
     ["/usr/lib/libdi-alg-smartfilter.so"],
     ["lut-port/smartfilter-s2/stock"]),
]

LIBS264_CANDIDATES = [
    "/usr/lib/libs264.so",
    "/lib/libs264.so",
    "/usr/lib/dlna/libs264.so",
    "/usr/lib/gstreamer-0.10/libs264.so",
]
LIBS264_FROM = b"Samsung-DRIMeIV-ES"
LIBS264_TO = b"Samsung-DRIMeIV-NX"


def sha256_of(data):
    return hashlib.sha256(data).hexdigest()


def stage_file(conn, candidates, flat_name):
    for cand in candidates:
        out = cam.run(conn, "[ -r %s ] && cp %s %s/%s && echo OK" % (cand, cand, STAGE, flat_name),
                      wait=40)
        if "OK" in out:
            return cand
    return None


def cleanup(conn):
    cam.run(conn, "for p in /proc/[0-9]*; do c=$(tr '\\0' ' ' < $p/cmdline 2>/dev/null); "
                  "case \"$c\" in *httpd*%d*) kill $(basename $p) 2>/dev/null;; esac; done" % PORT,
            wait=30)
    cam.run(conn, "rm -rf %s" % STAGE, wait=30)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--libs264", action="store_true", help="同时生成打过平台字符串补丁的 libs264")
    ap.add_argument("--keep", action="store_true", help="结束后不清理相机 /tmp")
    args = ap.parse_args()

    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

    conn = cam.connect()
    if conn is None:
        print("相机 telnet 不可达")
        return 1
    failures = 0
    try:
        cam.run(conn, "mkdir -p %s" % STAGE, wait=30)

        staged = []
        for name, size, digest, candidates, dests in MANIFEST:
            src = stage_file(conn, candidates, name)
            staged.append((name, size, digest, dests, src))
            print("%-32s %s" % (name, src or "相机上找不到: %s" % "/".join(candidates)))

        libs264_src = None
        if args.libs264:
            libs264_src = stage_file(conn, LIBS264_CANDIDATES, "libs264.so")
            print("%-32s %s" % ("libs264.so", libs264_src or "相机上找不到（用 find / -name 'libs264*' 定位后补进候选路径）"))

        cam.run(conn, "busybox httpd -p %d -h %s" % (PORT, STAGE), wait=30)

        for name, size, digest, dests, src in staged:
            if not src:
                failures += 1
                continue
            url = "http://%s:%d/%s" % (CAM_IP, PORT, name)
            try:
                with urllib.request.urlopen(url, timeout=120) as resp:
                    data = resp.read()
            except Exception as exc:
                print("  下载失败 %s: %s" % (name, exc))
                failures += 1
                continue
            got = sha256_of(data)
            if len(data) != size or got != digest:
                print("  校验失败 %s: size=%d(期望 %d) sha256=%s(期望 %s)"
                      % (name, len(data), size, got, digest))
                failures += 1
                continue
            for dest in dests:
                path = os.path.join(repo, dest.replace("/", os.sep), name)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as fh:
                    fh.write(data)
            print("  OK %s (%d 字节)" % (name, len(data)))

        if args.libs264 and libs264_src:
            with urllib.request.urlopen("http://%s:%d/libs264.so" % (CAM_IP, PORT), timeout=120) as resp:
                raw = resp.read()
            if LIBS264_FROM not in raw:
                print("  libs264.so 里没找到 %s，未打补丁" % LIBS264_FROM.decode())
                failures += 1
            else:
                patched = raw.replace(LIBS264_FROM, LIBS264_TO)
                assert len(patched) == len(raw)
                path = os.path.join(repo, "remote", "tools", "libs264-nx300-patched.so")
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as fh:
                    fh.write(patched)
                print("  OK libs264-nx300-patched.so (%d 字节，替换 %d 处)"
                      % (len(patched), raw.count(LIBS264_FROM)))
    finally:
        if not args.keep:
            cleanup(conn)
        conn.close()

    print("完成，失败 %d 项" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
