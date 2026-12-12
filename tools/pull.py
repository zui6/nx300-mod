"""SFTP pull from build box to local D:\\nx300work (never C:).

Usage:
  python D:\\nx300work\\tools\\pull.py /home/zui/nx300build/photo/lut_live_loader.arm D:\\nx300work\\out\\lut_live_loader.arm
"""
import os
import sys

import paramiko

HOST, PORT, USER, PASSWORD = "192.168.1.119", 22, "zui", "zhongyon32"


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    remote, local = sys.argv[1], sys.argv[2]
    os.makedirs(os.path.dirname(local), exist_ok=True)
    t = paramiko.Transport((HOST, PORT))
    t.connect(username=USER, password=PASSWORD)
    sftp = paramiko.SFTPClient.from_transport(t)
    try:
        sftp.get(remote, local)
    finally:
        sftp.close()
        t.close()
    print("pulled %s -> %s (%d bytes)" % (remote, local, os.path.getsize(local)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
