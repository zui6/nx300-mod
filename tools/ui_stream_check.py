"""Connect to the NX300 /api/v1/liveview/ui_stream push stream, verify frames,
and measure how fast UI patches arrive after key injection.

Usage:
  python ui_stream_check.py --keys Menu,Menu
  python ui_stream_check.py --watch 5
"""
import argparse
import struct
import sys
import time
import urllib.request

AP = argparse.ArgumentParser()
AP.add_argument("--host", default="192.168.1.142")
AP.add_argument("--out", default=r"D:\nx300work\out\uistream")
AP.add_argument("--keys", default="")
AP.add_argument("--watch", type=float, default=0.0)
AP.add_argument("--read-timeout", type=float, default=2.0)
args = AP.parse_args()
HOST = args.host


def rle_decode(src, expected):
    out = bytearray()
    i = 0
    while len(out) < expected:
        c = src[i]
        i += 1
        if c < 128:
            n = c + 1
            out.extend(src[i:i + n])
            i += n
        else:
            n = (c & 127) + 1
            out.extend(bytes([src[i]]) * n)
            i += 1
    if len(out) != expected:
        raise ValueError("alpha len %d != %d" % (len(out), expected))
    return out


class Stream:
    """Minimal HTTP chunked reader that exposes a raw dechunked byte stream."""

    def __init__(self, timeout=2.0):
        import socket
        self.sock = socket.create_connection((HOST, 8082), timeout=timeout)
        self.sock.settimeout(timeout)
        self.sock.sendall(b"GET /api/v1/liveview/ui_stream?q=80&t=%d HTTP/1.1\r\n"
                          b"Host: %s\r\nConnection: keep-alive\r\n\r\n"
                          % (int(time.time() * 1000), HOST.encode()))
        self.sb = bytearray()
        while b"\r\n\r\n" not in self.sb:
            self._more()
        head, rest = bytes(self.sb).split(b"\r\n\r\n", 1)
        if b"200" not in head.split(b"\r\n")[0]:
            raise IOError("bad status: %r" % head[:80])
        self.sb = bytearray(rest)
        self.body = bytearray()

    def _more(self):
        r = self.sock.recv(65536)
        if not r:
            raise IOError("stream closed")
        self.sb += r

    def _line(self):
        while b"\r\n" not in self.sb:
            self._more()
        i = self.sb.index(b"\r\n")
        line = bytes(self.sb[:i])
        del self.sb[:i + 2]
        return line

    def _dechunk_one(self):
        line = self._line()
        size = int(line.split(b";")[0], 16)
        if size == 0:
            raise EOFError("terminal chunk")
        while len(self.sb) < size + 2:
            self._more()
        self.body += self.sb[:size]
        del self.sb[:size + 2]

    def read_exact(self, n):
        while len(self.body) < n:
            self._dechunk_one()
        out = bytes(self.body[:n])
        del self.body[:n]
        return out

    def read_frame(self):
        hdr = self.read_exact(16)
        if hdr[:4] != b"NXP2":
            raise ValueError("bad magic %r" % hdr[:4])
        seq, flags, nrects, _ = struct.unpack("<IIHH", hdr[4:16])
        rects = []
        for _ in range(nrects):
            rh = self.read_exact(16)
            x, y, w, h, jl, al = struct.unpack("<HHHHII", rh)
            jpeg = self.read_exact(jl)
            alpha = self.read_exact(al)
            rects.append((x, y, w, h, jpeg, alpha))
        return seq, flags, rects, 16, time.time()


def inject(path):
    t0 = time.time()
    try:
        urllib.request.urlopen("http://%s%s" % (HOST, path), timeout=8).read()
    except Exception as e:
        print("inject %s failed: %s" % (path, e))
    return time.time() - t0


def describe(rects):
    return ", ".join("%dx%d+%d+%d(j=%d,a=%d)" % (w, h, x, y, len(j), len(a))
                     for (x, y, w, h, j, a) in rects)


def save_frame(rects, tag):
    if not rects or not tag:
        return
    x, y, w, h, jpeg, alpha = rects[0]
    open("%s-%s.jpg" % (args.out, tag), "wb").write(jpeg)
    try:
        from PIL import Image
        raw = rle_decode(alpha, w * h)
        Image.frombytes("L", (w, h), bytes(255 - v for v in raw)).save(
            "%s-%s-mask.png" % (args.out, tag))
        print("  saved %s-%s.jpg / -mask.png" % (args.out, tag))
    except Exception as e:
        print("  (mask save skipped: %s)" % e)


def main():
    st = Stream(timeout=args.read_timeout)
    t0 = time.time()
    seq, flags, rects, _, ta = st.read_frame()
    print("initial frame: %.0f ms seq=%d flags=%d rects=%d"
          % ((ta - t0) * 1000, seq, flags, len(rects)))
    for i, (x, y, w, h, jpeg, alpha) in enumerate(rects):
        print("  rect[%d] %dx%d+%d+%d jpeg=%d rle=%d"
              % (i, w, h, x, y, len(jpeg), len(alpha)))
    save_frame(rects, "full")

    if args.watch > 0:
        t_mark = time.time()
        end = time.time() + args.watch
        while time.time() < end:
            try:
                s, fl, rr, nb, tat = st.read_frame()
            except Exception as e:
                print("stream read ended: %s" % e)
                break
            if rr:
                print("%.0f ms seq=%d flags=%d rects: %s"
                      % ((tat - t_mark) * 1000, s, fl, describe(rr)))
        return

    # idle read for 1.6s to see keepalives
    idle_end = time.time() + 1.6
    ka = 0
    while time.time() < idle_end:
        try:
            s, fl, rr, nb, tat = st.read_frame()
        except Exception as e:
            print("idle read error: %s" % e)
            return
        if not rr:
            ka += 1
        else:
            print("unexpected patch while idle seq=%d %s" % (s, describe(rr)))
    print("idle: %d keepalive(s) in 1.6s" % ka)

    for key in [k for k in args.keys.split(",") if k]:
        t_mark = time.time()
        dt = inject("/api/v1/input/inject?key=" + key)
        print("injected %s (request %.0f ms)" % (key, dt * 1000))
        got = 0
        deadline = time.time() + 2.5
        while time.time() < deadline:
            try:
                s, fl, rr, nb, tat = st.read_frame()
            except Exception:
                break
            if not rr:
                print("  +%.0f ms keepalive" % ((tat - t_mark) * 1000))
                continue
            print("  +%.0f ms seq=%d flags=%d rects: %s"
                  % ((tat - t_mark) * 1000, s, fl, describe(rr)))
            if got == 0 and len(rr) == 1:
                save_frame(rr, "patch-" + key)
            got += 1
            if got >= 8:
                break


if __name__ == "__main__":
    main()
