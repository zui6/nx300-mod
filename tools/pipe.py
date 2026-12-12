"""NX300 移植流水线：构建机编译 -> 回传 D:\\nx300work -> 相机部署/回滚。

所有相机写入只落在 SD (/mnt/mmc) 与 tmpfs (/tmp)，绝不碰系统分区。

用法:
  # 1) 推送源码到构建机、编译、回传产物
  python pipe.py build --src D:\\nx300work\\nx300-lut-port\\build \
      --remote /home/zui/nx300build/repo-build \
      --cmd "nxbuild.sh lut_live_loader.arm lut_live_loader.c" \
      --out D:\\nx300work\\out\\lut_live_loader.arm

  # 2) 部署到相机（自动备份旧文件、md5 校验、可选重启命令）
  python pipe.py deploy --file D:\\nx300work\\out\\lut_live_loader.arm \
      --dest /mnt/mmc/nx-t/lut_live_loader.arm [--run "/mnt/mmc/nx-t/xxx status"]

  # 3) 回滚到最近一次备份
  python pipe.py rollback --dest /mnt/mmc/nx-t/lut_live_loader.arm

  # 4) 连通性自检
  python pipe.py status
"""
import argparse
import functools
import hashlib
import http.server
import os
import re
import socket
import sys
import threading
import time
import uuid

import paramiko

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cam  # noqa: E402  telnet helper

BOX_HOST, BOX_PORT, BOX_USER, BOX_PASS = "192.168.1.119", 22, "zui", "zhongyon32"
LOCAL_IP = "192.168.1.175"
SERVE_PORT = 8098

try:
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
except Exception:
    pass


# ---------------- 构建机 ----------------
def box_run(command, cwd=None, timeout=600):
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(BOX_HOST, BOX_PORT, BOX_USER, BOX_PASS, timeout=15,
                   look_for_keys=False, allow_agent=False)
    try:
        full = command if cwd is None else "cd %s && %s" % (cwd, command)
        _, out, err = client.exec_command(full, timeout=timeout)
        so = out.read().decode("utf-8", "replace")
        se = err.read().decode("utf-8", "replace")
        rc = out.channel.recv_exit_status()
        return rc, so, se
    finally:
        client.close()


def box_mkdirs(sftp, path):
    cur = ""
    for part in [p for p in path.split("/") if p]:
        cur += "/" + part
        try:
            sftp.stat(cur)
        except IOError:
            sftp.mkdir(cur)


def box_push(local, remote):
    t = paramiko.Transport((BOX_HOST, BOX_PORT))
    t.connect(username=BOX_USER, password=BOX_PASS)
    sftp = paramiko.SFTPClient.from_transport(t)
    n = total = 0
    try:
        if os.path.isdir(local):
            box_mkdirs(sftp, remote)
            for root, _d, files in os.walk(local):
                rel = os.path.relpath(root, local)
                rdir = remote if rel == "." else remote + "/" + rel.replace("\\", "/")
                box_mkdirs(sftp, rdir)
                for name in files:
                    lp = os.path.join(root, name)
                    sftp.put(lp, rdir + "/" + name)
                    n += 1
                    total += os.path.getsize(lp)
        else:
            box_mkdirs(sftp, os.path.dirname(remote))
            sftp.put(local, remote)
            n, total = 1, os.path.getsize(local)
    finally:
        sftp.close()
        t.close()
    return n, total


def box_pull(remote, local):
    os.makedirs(os.path.dirname(local), exist_ok=True)
    t = paramiko.Transport((BOX_HOST, BOX_PORT))
    t.connect(username=BOX_USER, password=BOX_PASS)
    sftp = paramiko.SFTPClient.from_transport(t)
    try:
        sftp.get(remote, local)
    finally:
        sftp.close()
        t.close()
    return os.path.getsize(local)


# ---------------- 相机 ----------------
def cam_cmd(conn, command, wait=60):
    out = cam.run(conn, command, wait=wait)
    return out


def md5_of(path):
    h = hashlib.md5()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def parse_md5(text):
    m = re.search(r"\b([0-9a-f]{32})\b", text)
    return m.group(1) if m else None


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass


def serve_dir(directory):
    handler = functools.partial(QuietHandler, directory=directory)
    httpd = http.server.ThreadingHTTPServer(("0.0.0.0", SERVE_PORT), handler)
    th = threading.Thread(target=httpd.serve_forever, daemon=True)
    th.start()
    return httpd


# ---------------- 子命令 ----------------
def cmd_status(_args):
    ok = True
    print("== 构建机 %s ==" % BOX_HOST)
    try:
        rc, out, _ = box_run("uname -sr; arm-linux-gnueabi-gcc --version | head -1; "
                             "qemu-arm --version | head -1; nproc", timeout=30)
        print(out.strip())
        ok = ok and rc == 0
    except Exception as exc:
        print("  不可达: %s" % exc)
        ok = False

    print("\n== 相机 %s ==" % cam.CAM)
    conn = cam.connect()
    if conn is None:
        print("  telnet 不可达")
        ok = False
    else:
        try:
            print(cam_cmd(conn, "uptime; df -h /mnt/mmc | tail -1", wait=25).strip())
        finally:
            conn.close()
    print("\n%s" % ("全部可达" if ok else "有节点不可达"))
    return 0 if ok else 1


def cmd_build(args):
    print("== 推送源码 ==")
    n, total = box_push(args.src, args.remote)
    print("  %d 个文件 / %d 字节 -> %s" % (n, total, args.remote))

    print("== 构建机编译 ==")
    rc, out, err = box_run("export PATH=$PATH:/home/zui/nx300build; " + args.cmd,
                           cwd=args.remote, timeout=args.timeout)
    sys.stdout.write(out)
    if err.strip():
        sys.stderr.write("--- stderr ---\n" + err)
    if rc != 0:
        print("构建失败 rc=%d" % rc)
        return rc

    print("== 回传产物 ==")
    remote_out = args.remote.rstrip("/") + "/" + args.artifact
    size = box_pull(remote_out, args.out)
    print("  %s -> %s (%d 字节)" % (remote_out, args.out, size))
    print("  md5=%s" % md5_of(args.out))
    return 0


def cmd_deploy(args):
    local = args.file
    if not os.path.isfile(local):
        print("文件不存在: %s" % local)
        return 2
    want = md5_of(local)
    name = os.path.basename(local)
    dest = args.dest
    stage = "/tmp/pipe_%s" % uuid.uuid4().hex[:8]
    staged = stage + "/" + name

    httpd = serve_dir(os.path.dirname(os.path.abspath(local)))
    conn = cam.connect()
    if conn is None:
        httpd.shutdown()
        print("相机 telnet 不可达")
        return 1
    try:
        print("== 相机拉取 %s ==" % name)
        cam_cmd(conn, "mkdir -p %s" % stage)
        cam_cmd(conn, "for i in 1 2 3; do wget -q -O %s http://%s:%d/%s && break; sleep 1; done; "
                      "ls -l %s" % (staged, LOCAL_IP, SERVE_PORT, name, staged), wait=90)
        got = parse_md5(cam_cmd(conn, "md5sum %s" % staged, wait=30))
        print("  本地 md5=%s  相机 md5=%s" % (want, got))
        if got != want:
            cam_cmd(conn, "rm -rf %s" % stage)
            print("md5 不一致，已中止（未触碰目标文件）")
            return 3

        print("== 备份并安装到 %s ==" % dest)
        stamp = time.strftime("%Y%m%d-%H%M%S")
        cam_cmd(conn, "mkdir -p $(dirname %s)" % dest)
        cam_cmd(conn, "if [ -e %s ]; then cp -p %s %s.bak-%s && echo backed-up; "
                      "else echo no-previous-file; fi" % (dest, dest, dest, stamp))
        cam_cmd(conn, "cp %s %s.new && mv -f %s.new %s && chmod 755 %s && echo installed"
                % (staged, dest, dest, dest, dest))
        final = parse_md5(cam_cmd(conn, "md5sum %s" % dest, wait=30))
        print("  安装后 md5=%s" % final)
        cam_cmd(conn, "rm -rf %s" % stage)
        if final != want:
            print("安装后校验失败，建议立刻 rollback")
            return 4

        if args.run:
            print("== 执行 %s ==" % args.run)
            print(cam_cmd(conn, args.run, wait=args.run_wait).strip())
        print("部署完成")
        return 0
    finally:
        conn.close()
        httpd.shutdown()


def cmd_rollback(args):
    dest = args.dest
    conn = cam.connect()
    if conn is None:
        print("相机 telnet 不可达")
        return 1
    try:
        out = cam_cmd(conn, "ls -1t %s.bak-* 2>/dev/null | head -5" % dest, wait=30)
        cands = [l.strip() for l in out.splitlines()
                 if l.strip().startswith(dest + ".bak-")]
        if not cands:
            print("没有可用备份: %s.bak-*" % dest)
            return 2
        newest = cands[0]
        print("== 回滚到 %s ==" % newest)
        cam_cmd(conn, "cp -p %s %s && chmod 755 %s && echo rolled-back" % (newest, dest, dest))
        print(cam_cmd(conn, "ls -l %s; md5sum %s" % (dest, dest), wait=30).strip())
        print("可选备份: %s" % ", ".join(cands))
        return 0
    finally:
        conn.close()


def main():
    ap = argparse.ArgumentParser(description="NX300 移植流水线")
    sub = ap.add_subparsers(dest="sub", required=True)

    s = sub.add_parser("status", help="连通性自检")
    s.set_defaults(func=cmd_status)

    b = sub.add_parser("build", help="推送源码 -> 构建机编译 -> 回传产物")
    b.add_argument("--src", required=True, help="本地源码目录或文件")
    b.add_argument("--remote", required=True, help="构建机目录")
    b.add_argument("--cmd", required=True, help="在构建机该目录执行的构建命令")
    b.add_argument("--artifact", required=True, help="构建机上的产物文件名")
    b.add_argument("--out", required=True, help="本地回传路径（必须在 D 盘）")
    b.add_argument("--timeout", type=int, default=600)
    b.set_defaults(func=cmd_build)

    d = sub.add_parser("deploy", help="部署到相机（备份+校验）")
    d.add_argument("--file", required=True)
    d.add_argument("--dest", required=True, help="相机上的目标路径（/mnt/mmc 或 /tmp）")
    d.add_argument("--run", help="安装后执行的相机命令")
    d.add_argument("--run-wait", type=int, default=60)
    d.set_defaults(func=cmd_deploy)

    r = sub.add_parser("rollback", help="回滚到最近备份")
    r.add_argument("--dest", required=True)
    r.set_defaults(func=cmd_rollback)

    args = ap.parse_args()
    if getattr(args, "out", None) and not os.path.abspath(args.out).lower().startswith("d:"):
        print("产物必须落在 D 盘（禁止 C 盘）")
        return 2
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
