"""Telnet helper for the NX300 camera.

Commands are read from a script file (one shell line per line) or from argv.
Each command is terminated with a unique marker so output is unambiguous.

Usage:
  python D:\\nx300work\\tools\\cam.py -f script.sh
  python D:\\nx300work\\tools\\cam.py "cmd1" "cmd2"
"""
import socket
import sys
import time
import uuid

CAM = "192.168.1.142"
PORT = 23


def connect(tries=6):
    for _ in range(tries):
        conn = None
        try:
            conn = socket.create_connection((CAM, PORT), timeout=6)
            time.sleep(0.8)
            try:
                conn.recv(65535)
            except Exception:
                pass
            conn.sendall(b"\n")
            time.sleep(0.3)
            conn.settimeout(0.3)
            try:
                conn.recv(65535)
            except Exception:
                pass
            conn.sendall(b"echo __CAM_READY__\n")
            time.sleep(0.6)
            conn.settimeout(3)
            if b"__CAM_READY__" in conn.recv(65535):
                return conn
        except Exception:
            pass
        if conn:
            conn.close()
        time.sleep(2)
    return None


def run(conn, command, wait=25):
    marker = "__DONE_%s__" % uuid.uuid4().hex[:10]
    conn.sendall(b"\x03")
    time.sleep(0.2)
    try:
        conn.recv(65535)
    except Exception:
        pass
    conn.sendall((command + "\n" + "echo %s\n" % marker).encode())
    buffer = b""
    start = time.time()
    conn.settimeout(0.5)
    while time.time() - start < wait:
        try:
            data = conn.recv(65535)
            if not data:
                break
            buffer += data
            if marker.encode() in buffer:
                break
        except socket.timeout:
            continue
    text = buffer.decode("utf-8", "replace")
    return text


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    if args[0] == "-f":
        with open(args[1], "r", encoding="utf-8") as fh:
            lines = [l.rstrip("\n") for l in fh if l.strip() and not l.lstrip().startswith("#")]
    else:
        lines = args
    conn = connect()
    if conn is None:
        print("camera telnet %s:%d not reachable" % (CAM, PORT))
        return 1
    try:
        for line in lines:
            out = run(conn, line)
            print("### %s" % line)
            print(out.rstrip())
            print()
    finally:
        conn.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
