#!/usr/bin/env python3
"""Hold Super and tap Enter and Q quickly in the window manager."""
import tempfile
import time

from guest import Guest, Keys


def shells(g, keys):
    time.sleep(1)
    keys.type("ps >/dev/cons\n")
    time.sleep(1)
    keys.type("echo end >/dev/cons\n")
    return g.until(b"end\n", 5).count("sh -i\n")


def main():
    with tempfile.TemporaryDirectory() as tmp, Guest(
            "-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d", "-monitor", "none", "-nic", "none", "-vga", "std",
            "-qmp", f"unix:{tmp}/qmp,server=on,wait=off", ) as g:
        keys = Keys(f"{tmp}/qmp")
        g.proc.stdin.write(b"wm --defaults\n")
        g.proc.stdin.flush()
        time.sleep(2)
        counts = [shells(g, keys)]
        for key, presses in ("ret", 5), ("q", 4):
            keys.key("meta_l", True)
            for _ in range(presses):
                keys.tap(key)
            keys.key("meta_l", False)
            counts.append(shells(g, keys))
        assert counts == [1, 6, 2], counts
        print("five terminals opened and four closed while Super was held: PASS")


main()
