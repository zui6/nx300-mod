"""SSH helper for the Debian ARM build box (192.168.1.119).

Usage:
  python D:\\nx300work\\tools\\ssh.py "command"
  python D:\\nx300work\\tools\\ssh.py --user "command"      # run as zui (no sudo)
  python D:\\nx300work\\tools\\ssh.py -f script.sh          # run a bash script file
"""
import sys

import paramiko

HOST = "192.168.1.119"
PORT = 22
USER = "zui"
PASSWORD = "zhongyon32"


def connect():
    client = paramiko.SSHClient()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(HOST, PORT, USER, PASSWORD, timeout=15,
                   look_for_keys=False, allow_agent=False)
    return client


def run(command, root=False, timeout=300):
    client = connect()
    try:
        if root:
            import base64
            payload = base64.b64encode(command.encode()).decode()
            wrapped = "echo %s | sudo -S -p '' bash -c 'echo %s | base64 -d | bash'" % (PASSWORD, payload)
        else:
            wrapped = command
        _, out, err = client.exec_command(wrapped, timeout=timeout)
        stdout = out.read().decode("utf-8", "replace")
        stderr = err.read().decode("utf-8", "replace")
        rc = out.channel.recv_exit_status()
        return rc, stdout, stderr
    finally:
        client.close()


def main():
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 2
    root = False
    if args[0] == "--user":
        root = False
        args = args[1:]
    elif args[0] == "--root":
        root = True
        args = args[1:]
    if args[0] == "-f":
        with open(args[1], "r", encoding="utf-8") as fh:
            command = "set -e\n" + fh.read()
    else:
        command = "set +e\n" + " ".join(args)
    rc, out, err = run(command, root=root)
    sys.stdout.write(out)
    if err.strip():
        sys.stderr.write("--- stderr ---\n" + err)
    print("\n[exit=%d]" % rc)
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
