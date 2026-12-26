#!/usr/bin/env python3
"""Close, crash and power off windows of wm and get them back with everything in them."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import shutil
import tempfile
import time

from guest import VERSION, Guest, Keys
from logintest import waitscreen


def press(keys, *names):
    for name in names[:-1]:
        keys.key(name, True)
    keys.tap(names[-1])
    for name in names[-2::-1]:
        keys.key(name, False)
    time.sleep(1)


def ask(g, keys, line, limit=20):
    keys.type(f"echo ={line}= >/dev/cons\n")
    return g.until(b"=\n", limit).rsplit("=", 2)[1]


def until(g, keys, test, limit=50):
    keys.type(f"until {test}; do sleep 1; done; echo ready >/dev/cons\n")
    g.until(b"ready\n", limit)


def close_and_crash(tmp):
    shutil.copyfile("dist/xii-amd64-dev.img", f"{tmp}/disk.img")
    with Guest("-drive", f"file={tmp}/disk.img,format=raw,if=ide", "-nic", "none", "-vga", "std", "-monitor", "none",
               "-qmp", f"unix:{tmp}/qmp,server=on,wait=off") as g:
        keys = Keys(f"{tmp}/qmp")
        g.proc.stdin.write(b"cd /home; wm\n")
        g.proc.stdin.flush()
        time.sleep(2)
        keys.type("x=kept\n")
        press(keys, "meta_l", "q")
        press(keys, "meta_l", "z")
        assert ask(g, keys, "$x") == "kept"
        press(keys, "meta_l", "c")
        keys.type("x=later\n")
        press(keys, "meta_l", "z")
        assert ask(g, keys, "$x") == "kept"
        press(keys, "meta_l", "z")
        assert ask(g, keys, "$x") == "later"
        for _ in range(11):
            press(keys, "meta_l", "c")
        assert ask(g, keys, "$(cd .lives; echo [0-9])") == "1 2 3 4 5 6 7 8 9"
        assert ask(g, keys, "$(ls -ld .lives | cut -c1-10)") == "drwx------"
        keys.type("rm .lives/[0-9]; echo broken >.lives/1\n")
        press(keys, "meta_l", "z")
        assert ask(g, keys, "$x") == "later"
        keys.type("rm .lives/1; echo $$ >w; sh -c 'echo $$ >p; exec apex notes'\n")
        time.sleep(1)
        keys.type("only in memory")
        press(keys, "meta_l", "ret")
        keys.type("rm -f .lives/now.$(cat w)\n")
        until(g, keys, "[ -f .lives/now.$(cat w) ]")
        keys.type("kill -9 $(cat p)\n")
        time.sleep(1)
        assert ask(g, keys, "$(ls notes 2>/dev/null)") == ""
        press(keys, "meta_l", "z")
        press(keys, "ctrl", "s")
        press(keys, "meta_l", "j")
        assert ask(g, keys, "$(cat notes)") == "only in memory"
        keys.type("echo autosave = 1 >.wmrc; echo $$ >w; rm -f .lives/now.$(cat w)\n")
        press(keys, "meta_l", "r")
        until(g, keys, "[ -f .lives/now.$(cat w) ]", 15)
        keys.type("echo autosave = off >.wmrc\n")
        press(keys, "meta_l", "r")
        time.sleep(3)
        assert ask(g, keys, "$(cd .lives; ls | grep now)") == ""
    print("closed, saved and crashed windows come back: PASS", flush=True)


def power_cut(tmp):
    disk = Path(tmp) / "disk.img"
    with disk.open("wb") as f:
        f.truncate(160 << 20)
    drive = ("-drive", f"file={disk},format=raw,if=ide", "-nic", "none")
    screen = ("-vga", "std", "-monitor", "none", "-qmp", f"unix:{tmp}/qmp,server=on,wait=off")
    with Guest("-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d", *drive) as g:
        out = g.cmd("setup-xii --hostname box --login --wm --resolution 1280x720 --wallpaper teal"
                    " --root-password rootpw --user alice --user-password secret")
        assert "XII installed to disk 1.\n" in out, out
    with Guest(*drive, *screen, ready=VERSION) as g:
        keys = Keys(f"{tmp}/qmp")
        waitscreen(keys, tmp)
        keys.type("alice\nsecret\n")
        time.sleep(2)
        keys.type("x=kept; echo $$ >w\n")
        press(keys, "meta_l", "ret")
        keys.type("echo $$ >v; i=100; while sleep 1; do i=$((i+1)); echo $i >count; done\n")
        press(keys, "meta_l", "ret")
        until(g, keys, "[ -f .lives/now.$(cat w) -a -f .lives/now.$(cat v) ]")
        keys.type("rm count; sync\n")
        time.sleep(1.5)
    with Guest(*drive, *screen, ready=VERSION) as g:
        keys = Keys(f"{tmp}/qmp")
        waitscreen(keys, tmp)
        keys.type("alice\nsecret\n")
        time.sleep(3)
        press(keys, "meta_l", "ret")
        pids = ask(g, keys, "$(cat w v) $$").split()
        assert int(pids[2]) > max(map(int, pids[:2])), pids
        first = int(ask(g, keys, "$(cat count)"))
        time.sleep(2)
        assert 110 < first < int(ask(g, keys, "$(cat count)")), first
        press(keys, "meta_l", "q")
        for _ in range(2):
            keys.type("echo =$x= >/dev/cons\n")
            press(keys, "meta_l", "j")
        assert g.until(b"=\n", 5) == "=kept=\n"
    print("windows of a user come back after a power cut: PASS", flush=True)


def desktop(tmp):
    shutil.copyfile("dist/xii-amd64-dev.img", f"{tmp}/disk.img")
    args = ("-drive", f"file={tmp}/disk.img,format=raw,if=ide", "-nic", "none", "-vga", "std", "-monitor", "none",
            "-qmp", f"unix:{tmp}/qmp,server=on,wait=off")
    with Guest(*args) as g:
        keys = Keys(f"{tmp}/qmp")
        g.proc.stdin.write(b"cd /home; wm\n")
        g.proc.stdin.flush()
        time.sleep(2)
        keys.type("x=first\n")
        press(keys, "meta_l", "ret")
        keys.type("apex notes\n")
        time.sleep(1)
        keys.type("not saved")
        press(keys, "meta_l", "ret")
        assert ask(g, keys, "$(copycat $PPID desk; sync)") == ""
    with Guest(*args) as g:
        keys = Keys(f"{tmp}/qmp")
        g.proc.stdin.write(b"cd /home; ./desk\n")
        g.proc.stdin.flush()
        time.sleep(3)
        keys.type("x=third\n")
        assert ask(g, keys, "$x") == "third"
        press(keys, "meta_l", "k")
        keys.type(" but kept")
        press(keys, "ctrl", "s")
        press(keys, "meta_l", "j")
        assert ask(g, keys, "$x $(cat notes)") == "first not saved but kept"
    print("the whole desktop comes back from one file: PASS", flush=True)


def run(test):
    with tempfile.TemporaryDirectory() as tmp:
        test(tmp)


with ThreadPoolExecutor() as pool:
    list(pool.map(run, (close_and_crash, power_cut, desktop)))
