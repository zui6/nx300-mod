"""Fetch/validate the NX300 incremental UI protocol (/api/v1/liveview/ui_poll)."""
import io
import struct
import sys
import time
import urllib.request

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://192.168.1.142:8082/api/v1/liveview/"
OUT = sys.argv[2] if len(sys.argv) > 2 else r"D:\nx300work\out\ui_poll"
MODE = sys.argv[3] if len(sys.argv) > 3 else "full"


def get(path):
    t0 = time.time()
    with urllib.request.urlopen(BASE + path, timeout=15) as r:
        b = r.read()
    return b, (time.time() - t0) * 1000.0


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


def parse(buf):
    if len(buf) < 16 or buf[:4] != b"NXP2":
        raise ValueError("bad magic %r len=%d" % (buf[:4], len(buf)))
    seq, flags, nrects, _ = struct.unpack("<IIHH", buf[4:16])
    off = 16
    rects = []
    for _ in range(nrects):
        x, y, w, h, jlen, alen = struct.unpack("<HHHHII", buf[off:off + 16])
        off += 16
        jpeg = buf[off:off + jlen]
        off += jlen
        alpha = rle_decode(buf[off:off + alen], w * h)
        off += alen
        rects.append((x, y, w, h, jpeg, alpha))
    if off != len(buf):
        raise ValueError("trailing %d bytes" % (len(buf) - off))
    return seq, flags, rects


def save(seq, flags, rects, tag):
    print("seq=%d flags=%d rects=%d" % (seq, flags, len(rects)))
    for i, (x, y, w, h, jpeg, alpha) in enumerate(rects):
        print("  rect[%d] x=%d y=%d w=%d h=%d jpeg=%d alpha=%d"
              % (i, x, y, w, h, len(jpeg), len(alpha)))
        if tag:
            p = "%s-%s-%d" % (OUT, tag, i)
            open(p + ".jpg", "wb").write(jpeg)
            try:
                from PIL import Image
                im = Image.frombytes("L", (w, h), bytes(255 - v for v in alpha))
                im.save(p + "-mask.png")
            except ImportError:
                pass
    return rects


if MODE == "full":
    buf, ms = get("ui_poll?seq=4294967295&q=80&t=%d" % int(time.time() * 1000))
    print("full response %d bytes in %.0f ms" % (len(buf), ms))
    seq, flags, rects = parse(buf)
    save(seq, flags, rects, "full")
    buf, ms = get("ui_poll?seq=%d&q=80&t=%d" % (seq, int(time.time() * 1000)))
    print("idle poll %d bytes in %.0f ms" % (len(buf), ms))
    seq2, flags2, rects2 = parse(buf)
    print("seq=%d flags=%d rects=%d" % (seq2, flags2, len(rects2)))
    # second idle poll + timing
    buf, ms = get("ui_poll?seq=%d&q=80" % seq2)
    print("idle poll2 %d bytes in %.0f ms" % (len(buf), ms))
elif MODE == "watch":
    # watch polls after an external action; print each non-empty response
    seq = 0xFFFFFFFF
    buf, ms = get("ui_poll?seq=%d&q=80" % seq)
    seq, flags, rects = parse(buf)
    print("initial seq=%d rects=%d bytes=%d" % (seq, len(rects), len(buf)))
    secs = float(sys.argv[4]) if len(sys.argv) > 4 else 3.0
    end = time.time() + secs
    while time.time() < end:
        buf, ms = get("ui_poll?seq=%d&q=80&t=%d" % (seq, int(time.time() * 1000)))
        s2, fl, rr = parse(buf)
        if len(buf) > 16 or fl:
            print("%.1f ms bytes=%d seq=%d flags=%d rects=%d" %
                  (ms, len(buf), s2, fl, len(rr)))
            for (x, y, w, h, jpeg, alpha) in rr:
                print("   rect %dx%d+%d+%d jpeg=%d alpha=%d" %
                      (w, h, x, y, len(jpeg), len(alpha)))
            seq = s2
        time.sleep(0.03)
