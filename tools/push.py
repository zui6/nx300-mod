"""SFTP push from local D:\\nx300work to the build box.

Usage:
  python D:\\nx300work\\tools\\push.py D:\\nx300work\\nx300-lut-port\\build /home/zui/nx300build/repo-build
"""
import os
import sys

import paramiko

HOST, PORT, USER, PASSWORD = "192.168.1.119", 22, "zui", "zhongyon32"


def mkdirs(sftp, path):
    parts = [p for p in path.split("/") if p]
    cur = ""
    for p in parts:
        cur += "/" + p
        try:
            sftp.stat(cur)
        except IOError:
            sftp.mkdir(cur)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    local, remote = sys.argv[1], sys.argv[2]
    t = paramiko.Transport((HOST, PORT))
    t.connect(username=USER, password=PASSWORD)
    sftp = paramiko.SFTPClient.from_transport(t)
    count = 0
    total = 0
    try:
        if os.path.isdir(local):
            mkdirs(sftp, remote)
            for root, _dirs, files in os.walk(local):
                rel = os.path.relpath(root, local)
                rdir = remote if rel == "." else remote + "/" + rel.replace("\\", "/")
                mkdirs(sftp, rdir)
                for name in files:
                    lp = os.path.join(root, name)
                    rp = rdir + "/" + name
                    sftp.put(lp, rp)
                    count += 1
                    total += os.path.getsize(lp)
        else:
            mkdirs(sftp, os.path.dirname(remote))
            sftp.put(local, remote)
            count = 1
            total = os.path.getsize(local)
    finally:
        sftp.close()
        t.close()
    print("pushed %d file(s), %d bytes -> %s" % (count, total, remote))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
