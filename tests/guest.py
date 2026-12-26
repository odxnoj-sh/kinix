"""A guest of the x86_64 image driven over its serial console."""
import functools
import http.server
import json
import os
import select
import socket
import subprocess
import threading
import time
from pathlib import Path

VERSION = (Path(__file__).resolve().parent.parent / "root/etc/version").read_bytes()


class Guest:
    def __init__(self, *extra, cpus=2, memory="512M", accel="kvm", ready=b"# ", **options):
        self.proc = subprocess.Popen(
            ["qemu-system-x86_64", "-accel", accel, "-cpu", "max", "-smp", str(cpus), "-m", memory, "-display", "none",
             "-serial", "stdio", "-no-reboot", *extra],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, **options)
        try:
            self.boot = self.until(ready)
        except BaseException:
            self.__exit__()
            raise

    def until(self, end, limit=60):
        out, stop = b"", time.monotonic() + limit
        while not out.endswith(end):
            left = stop - time.monotonic()
            if left <= 0 or not select.select([self.proc.stdout], [], [], left)[0]:
                raise RuntimeError(out[-1000:])
            data = os.read(self.proc.stdout.fileno(), 65536)
            if not data:
                raise RuntimeError(out[-1000:])
            out += data.replace(b"\r", b"")
        return out.decode()

    def cmd(self, line, end=b"# ", limit=60):
        self.proc.stdin.write(line.encode() + b"\n")
        self.proc.stdin.flush()
        return self.until(end, limit).split("\n", 1)[1]

    def wait(self, line, want, limit=40):
        stop = time.monotonic() + limit
        while want not in (out := self.cmd(line)):
            assert time.monotonic() < stop, out
            time.sleep(0.5)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.proc.kill()
        self.proc.wait()


class Keys:
    names = {" ": "spc", ",": "comma", "\n": "ret", "\t": "tab", "/": "slash", ".": "dot", "-": "minus", ";": "semicolon", "=": "equal", "'": "apostrophe", "[": "bracket_left", "]": "bracket_right"}
    shifted = {">": ".", "(": "9", ")": "0", "+": "=", ":": ";", "|": "\\", "&": "7", "_": "-", "\"": "'", "{": "[", "}": "]", "$": "4", "#": "3"}

    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(path)
        self.file = self.sock.makefile("rw")
        self.file.readline()
        self.call("qmp_capabilities")

    def call(self, name, **arguments):
        print(json.dumps({"execute": name, "arguments": arguments}), file=self.file, flush=True)
        while "return" not in (reply := json.loads(self.file.readline())):
            assert "error" not in reply, reply

    def key(self, name, down):
        self.call("input-send-event", events=[{"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": name}}}])

    def move(self, x, y):
        self.call("input-send-event", events=[{"type": "rel", "data": {"axis": axis, "value": n}} for axis, n in (("x", x), ("y", y))])

    def tap(self, name):
        self.key(name, True)
        time.sleep(0.02)
        self.key(name, False)
        time.sleep(0.03)

    def type(self, text):
        for c in text:
            low = self.shifted.get(c, c.lower())
            if low != c:
                self.key("shift", True)
            self.tap("backslash" if low == "\\" else self.names.get(low, low))
            if low != c:
                self.key("shift", False)

    def screen(self, path):
        self.call("screendump", filename=path)
        with open(path, "rb") as f:
            f.readline()
            size = tuple(map(int, f.readline().split()))
            f.readline()
            return size, f.read()


def serve(root):
    http.server.SimpleHTTPRequestHandler.log_message = lambda *_: None
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(http.server.SimpleHTTPRequestHandler, directory=root))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_port


def cksum(path):
    with open(path, "rb") as f:
        return subprocess.run(["cksum"], stdin=f, capture_output=True, text=True, check=True).stdout
