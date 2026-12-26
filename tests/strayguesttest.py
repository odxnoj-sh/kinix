#!/usr/bin/env python3
"""Sign in to a local server with stray in wm: form, POST, redirect, cookies and reload."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import tempfile
import threading
import time

from guest import Guest, Keys

FORM = b"""<title>sign in</title><script>document.body.innerHTML="never"</script><form method=post action=/login>
<input type=hidden name=token value=t0k><input name=user><input type=password name=pw><button name=go value=1>In</button></form>"""


class Server(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def reply(self, code, body, *headers):
        self.send_response(code)
        for header in (("Content-Type", "text/html"), ("Content-Length", str(len(body))), *headers):
            self.send_header(*header)
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        self.server.seen.append(("GET", self.path, self.headers.get("Cookie"), b""))
        self.reply(200, FORM if self.path == "/" else b"<p>hello")

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.seen.append(("POST", self.path, self.headers.get("Cookie"), body))
        self.reply(303, b"", ("Location", "/inside"), ("Set-Cookie", "sid=s3; HttpOnly; Path=/"),
                   ("Set-Cookie", "keep=1; Max-Age=86400"))


def wait(seen, want):
    stop = time.monotonic() + 30
    while want not in seen:
        assert time.monotonic() < stop, (want, seen)
        time.sleep(0.1)


def main():
    server = ThreadingHTTPServer(("127.0.0.1", 0), Server)
    server.seen = seen = []
    threading.Thread(target=server.serve_forever, daemon=True).start()
    site = f"10.0.2.2:{server.server_port}"
    with tempfile.TemporaryDirectory() as tmp, Guest(
            "-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d", "-nic", "user", "-vga", "std", "-monitor", "none", "-qmp",
            f"unix:{tmp}/qmp,server=on,wait=off") as g:
        keys = Keys(f"{tmp}/qmp")
        g.wait("cat /net/ip", "10.0.2.15")
        g.proc.stdin.write(b"wm\n")
        g.proc.stdin.flush()
        time.sleep(3)
        keys.type(f"stray {site}\n")
        wait(seen, ("GET", "/", None, b""))
        time.sleep(1)
        keys.type("\t\nme & you\t\nsecret pw\n")
        wait(seen, ("POST", "/login", None, b"token=t0k&user=me+%26+you&pw=secret+pw&go=1"))
        wait(seen, ("GET", "/inside", "sid=s3; keep=1", b""))
        time.sleep(1)
        keys.type("q")
        time.sleep(1)
        keys.type("cat /home/.straycookies >/dev/cons; ls -l /home/.straycookies >/dev/cons; echo end >/dev/cons\n")
        out = g.until(b"end\n", 20)
        assert "keep" in out and "sid" not in out and "secret" not in out and "-rw------- " in out, out
        keys.type(f"stray {site}/again\n")
        wait(seen, ("GET", "/again", "keep=1", b""))
    server.shutdown()
    assert sum(method == "POST" for method, *_ in seen) == 1, seen
    print("stray signs in with POST, follows the redirect and keeps its cookies: PASS")


if __name__ == "__main__":
    main()
