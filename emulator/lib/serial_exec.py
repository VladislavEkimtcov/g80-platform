#!/usr/bin/env python3
"""Run commands in the emulated head unit over its serial root shell.

The emulator shim starts a root bash on ttyS0 (see shim/emu-console), which
QEMU exposes as a TCP socket. This helper wraps each command in unique
start/end markers so output and exit status can be recovered reliably.

  serial_exec.py <port> wait  [timeout]          wait until the shell answers
  serial_exec.py <port> exec  <command> [timeout] run a command, print output,
                                                  exit with its status
  serial_exec.py <port> push  <local> <remote>    copy a file in (base64 over
                                                  serial; fine up to a few MB)
  serial_exec.py <port> pull  <remote> <local>    copy a file out

Standard library only. Run with `python3 -I`.
"""
import base64
import os
import socket
import sys
import time
import uuid


class Shell:
    def __init__(self, port, connect_timeout=5):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=connect_timeout)
        self.buf = b""
        # Disable history expansion ("!" in commands) and echo before any
        # command line is parsed. Must be its own line to take effect.
        # Ctrl-C first: discards any half-typed line left by an earlier,
        # interrupted session (e.g. input garbled while agetty was starting).
        self.send("\x03")
        # What follows the Ctrl-C too closely may be flushed with it: repeat the
        # line until the shell answers it (at once, normally) instead of pausing.
        tag = uuid.uuid4().hex[:10]
        for _ in range(8):
            self.send(f"set +H; stty -echo 2>/dev/null; printf '%s%s\\n' '@@R' '{tag}@@'\n")
            try:
                self.read_until(f"@@R{tag}@@", 0.25)
                break
            except TimeoutError:
                continue

    def send(self, text):
        self.sock.sendall(text.encode())

    def read_until(self, token, timeout):
        token = token.encode()
        deadline = time.time() + timeout
        while token not in self.buf:
            remaining = deadline - time.time()
            if remaining <= 0:
                raise TimeoutError
            self.sock.settimeout(min(remaining, 1.0))
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                continue
            if not chunk:
                raise ConnectionError("serial socket closed")
            self.buf += chunk
        idx = self.buf.index(token) + len(token)
        out, self.buf = self.buf[:idx], self.buf[idx:]
        return out.decode(errors="replace")

    def run(self, cmd, timeout=60):
        tag = uuid.uuid4().hex[:10]
        start, end = f"@@S{tag}@@", f"@@E{tag}@@"
        # printf with split strings so the echoed command line never contains
        # the literal markers; only the command's real output does.
        line = (
            f"stty -echo 2>/dev/null; printf '%s%s\\n' '@@S' '{tag}@@'; "
            f"( {cmd} ) </dev/null 2>&1; "
            f"printf '%s%s %s\\n' '@@E' '{tag}@@' \"$?\"\n"
        )
        self.send(line)
        # the tty translates \n to \r\n on output
        self.read_until(start + "\r\n", timeout)
        body = self.read_until(end, timeout)
        status_line = self.read_until("\n", timeout)
        out = body[: -len(end)].replace("\r\n", "\n")
        return out, int(status_line.strip() or 1)


def wait(port, timeout):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            sh = Shell(port)
            sh.send("\n")
            out, rc = sh.run("echo ready", timeout=5)
            if "ready" in out:
                return 0
        except (OSError, TimeoutError, ConnectionError, ValueError):
            pass
        time.sleep(2)
    print(f"guest shell did not answer within {timeout}s", file=sys.stderr)
    return 1


def main(argv):
    if len(argv) < 3:
        raise SystemExit(__doc__)
    port, cmd = int(argv[1]), argv[2]
    if cmd == "wait":
        return wait(port, int(argv[3]) if len(argv) > 3 else 300)
    sh = Shell(port)
    if cmd == "exec":
        out, rc = sh.run(argv[3], timeout=int(argv[4]) if len(argv) > 4 else 120)
        sys.stdout.write(out)
        return rc
    if cmd == "push":
        local, remote = argv[3], argv[4]
        data = base64.b64encode(open(local, "rb").read()).decode()
        mode = oct(os.stat(local).st_mode & 0o777)[2:]
        sh.run(f": > '{remote}.b64'")
        step = 3000
        for i in range(0, len(data), step):
            _, rc = sh.run(f"printf '%s' '{data[i:i + step]}' >> '{remote}.b64'")
            if rc:
                print("write failed (is the target writable?)", file=sys.stderr)
                return rc
        out, rc = sh.run(
            f"base64 -d '{remote}.b64' > '{remote}' && rm -f '{remote}.b64' && chmod {mode} '{remote}'"
        )
        sys.stdout.write(out)
        return rc
    if cmd == "pull":
        remote, local = argv[3], argv[4]
        out, rc = sh.run(f"base64 '{remote}'", timeout=600)
        if rc:
            sys.stdout.write(out)
            return rc
        open(local, "wb").write(base64.b64decode(out))
        return 0
    raise SystemExit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
