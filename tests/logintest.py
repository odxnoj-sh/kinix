#!/usr/bin/env python3
"""Install with the login screen, then log in with the keyboard."""
from pathlib import Path
import sys
import tempfile
import time

from guest import VERSION, Guest, Keys

PROMPT = b"# ", b"$ "
TEAL = bytes((16, 56, 56))
PLUM = bytes((80, 32, 72))


def waitscreen(keys, tmp, color=TEAL, limit=30):
    stop = time.monotonic() + limit
    while True:
        size, pixels = keys.screen(f"{tmp}/screen.ppm")
        if size == (1280, 720) and pixels.count(color) > 1280 * 720 // 2:
            return
        assert time.monotonic() < stop, size
        time.sleep(0.3)


def session(g, keys, name, password, *commands):
    keys.type(f"{name}\n{password}\n")
    time.sleep(2)
    for command in *commands, "echo end":
        keys.type(f"{command} >/dev/cons\n")
    return g.until(b"end\n", 20)


def logout(keys):
    for name in "meta_l", "shift":
        keys.key(name, True)
    keys.tap("q")
    for name in "shift", "meta_l":
        keys.key(name, False)


def run(save=None):
    with tempfile.TemporaryDirectory() as tmp:
        disk = Path(tmp) / "disk.img"
        with disk.open("wb") as f:
            f.truncate(160 << 20)
        drive = ("-drive", f"file={disk},format=raw,if=ide", "-nic", "none")
        setup = "setup-xii --hostname box --login --wm --resolution 1280x720 --wallpaper teal"
        with Guest("-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d", *drive) as g:
            assert "needs --root-password" in g.cmd(setup)
            out = g.cmd(f"{setup} --root-password rootpw --user alice --user-password Secret1")
            assert "XII installed to disk 1.\n" in out, out
        with Guest(*drive, "-vga", "std", "-monitor", "none", "-qmp", f"unix:{tmp}/qmp,server=on,wait=off",
                   ready=VERSION) as g:
            keys = Keys(f"{tmp}/qmp")
            waitscreen(keys, tmp)
            keys.type("alice\nsecret1\n")
            time.sleep(1.5)
            if save:
                keys.screen(f"{save}/login.ppm")
            keys.key("ctrl", True)
            keys.tap("u")
            keys.key("ctrl", False)
            keys.tap("up")
            for _ in "alice":
                keys.tap("backspace")
            out = session(g, keys, "alice", "Secret1", "id", "pwd", "cat /etc/shadow", "sleep 500 & true")
            assert "uid 1000\n" in out and "/home/alice\n" in out and "$ksha$" not in out, out
            logout(keys)
            waitscreen(keys, tmp)
            session(g, keys, "alice", "Secret1", "echo wallpaper = '#502048' >.wmrc; true")
            logout(keys)
            waitscreen(keys, tmp, PLUM)
            session(g, keys, "alice", "Secret1", "echo nonsense = 1 >>.wmrc; true")
            logout(keys)
            waitscreen(keys, tmp)
            keys.type("\n\n")
            out = session(g, keys, "root", "rootpw", "id", "ps", "echo broken >>/etc/wm.conf; true")
            assert "uid 0\n" in out and "sleep 500" not in out, out
            logout(keys)
            g.until(b"box login: ")
            g.cmd("alice", b"password: ")
            assert "wrong name or password" in g.cmd("nothing", b"box login: ")
            g.cmd("alice", b"password: ")
            g.cmd("Secret1", PROMPT)
            assert "uid 1000\n" in g.cmd("id", PROMPT)
            g.cmd("exit", b"box login: ")
    print("login screen, its look, sessions, leftover processes and text login: PASS")


if __name__ == "__main__":
    run(*sys.argv[1:])
