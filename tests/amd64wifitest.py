#!/usr/bin/env python3
"""Run the wireless driver against a modelled Intel 9260: scan, join, roam, save, install and reconnect."""
from pathlib import Path
import socket
import tempfile

from guest import Guest, cksum, serve
from wificard import Card

HOME = (b"Home Network", b"correct horse", bytes.fromhex("020000000001"), 6)
CAFE = (b"Cafe", b"", bytes.fromhex("020000000002"), 11)
OFFICE = (b"Office", b"battery staple", bytes.fromhex("020000000003"), 36, True)


class Radio(Guest):
    def __init__(self, work, stations, *extra, asleep=False, forgets=False, **options):
        for name in ("card", "qemu"):
            (Path(work) / name).unlink(missing_ok=True)
        self.net = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.net.bind(f"{work}/card")
        self.card = Card(stations, (self.net, f"{work}/qemu"), asleep=asleep, forgets=forgets)
        self.card.start()
        super().__init__(
            "-monitor", "none", "-object", "memory-backend-memfd,id=ram,size=512M,share=on", "-machine", "memory-backend=ram",
            *self.card.arguments(), "-netdev", "user,id=u",
            "-netdev", f"dgram,id=d,local.type=unix,local.path={work}/qemu,remote.type=unix,remote.path={work}/card",
            "-netdev", "hubport,id=h0,hubid=0,netdev=u", "-netdev", "hubport,id=h1,hubid=0,netdev=d", *extra,
            pass_fds=[self.card.host.fileno()], **options)
        self.card.host.close()

    def station(self, name):
        return next(s for s in self.card.stations if s.ssid == name)

    def __exit__(self, *_):
        super().__exit__()
        self.net.close()


def pick(g, command, name, end=b"# "):
    out = g.cmd(command, b"network: ")
    number = next((line.split()[0] for line in out.split("\n") if name and line.endswith("  " + name)), "")
    assert number or not name, out
    return g.cmd(number, end)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        web = Path(tmp) / "web"
        web.mkdir()
        (web / "blob").write_bytes(b"0123456789abcdef" * 65536)
        fetch = f"httpget http://10.0.2.2:{serve(web)}/blob | cksum"
        want = cksum(web / "blob") + "# "
        disk = Path(tmp) / "disk"
        with disk.open("wb") as f:
            f.truncate(256 << 20)
        drive = ("-drive", f"file={disk},format=raw,if=none,id=d0", "-device", "nvme,serial=xii,drive=d0,bootindex=2")
        with Radio(tmp, (HOME,), "-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d", asleep=True, forgets=True) as g:
            assert "Home Network" in g.cmd("wifi scan")
            assert "iwm0: 8086:2526" in g.cmd("cat /kern/log")
        with Radio(tmp, (HOME, CAFE, OFFICE), *drive, "-cdrom", "dist/xii-amd64-dev.iso", "-boot", "d") as g:
            out = g.cmd("wifi scan")
            for line in ("6 wpa2 02:00:00:00:00:01 Home Network", "11 open 02:00:00:00:00:02 Cafe", "36 wpa3 02:00:00:00:00:03 Office"):
                assert line in out, out
            pick(g, "wifi join", "")
            out = g.cmd("setup-xii --wizard", b"Wi-Fi? [Y/n]: ")
            out = pick(g, "y", "Office", b"password: ")
            out = g.cmd("wrong password", b"Wi-Fi? [Y/n]: ")
            assert "wrong password" in out, out
            pick(g, "", "Office", b"password: ")
            out = g.cmd("battery staple", b"[252]: ")
            assert "connected to Office\n10.0.2.15 " in out and "\ndisks\n" in out, out
            g.proc.stdin.write(b"\x03")
            g.proc.stdin.flush()
            g.until(b"# ")
            assert "Office" in g.cmd("cat /etc/wifi.conf")
            g.cmd("wifi forget Office")
            pick(g, "wifi join", "Home Network", b"password: ")
            assert "connected to Home Network\n" in g.cmd("correct horse")
            g.cmd("wifi forget 'Home Network'")
            for name, password in (("Cafe", ""), ("Home Network", "correct horse"), ("Office", "battery staple")):
                g.cmd(f"wifi join '{name}'", b"password: " if password else b"# ")
                if password:
                    out = g.cmd(password)
                    assert password not in out and f"connected to {name}\n10.0.2.15 " in out, out
                assert f"{name}\n" in g.cmd("wifi | grep network")
                got = g.cmd(fetch)
                assert got == want, (got, want)
            out = g.cmd("wifi join Office 'wrong password'")
            assert "wrong password" in out, out
            assert "no such network" in g.cmd("wifi join Elsewhere")
            assert "-rw-------" in g.cmd("ls -l /etc/wifi.conf")
            g.wait("wifi", "state connected\nnetwork")
            for other in g.card.stations:
                other.present = not other.connected
            g.wait("wifi | grep network", "Home Network" if g.station(b"Home Network").present else "Office")
            g.wait("cat /net/ether0/status", "link up\nlease bound")
            got = g.cmd(fetch)
            assert got == want, (got, want)
            assert "installed" in g.cmd("setup-xii --hostname radio")
        images = {e for e in g.card.events if e.startswith("firmware")}
        assert len(images) == 2, images
        with Radio(tmp, (HOME, OFFICE), *drive) as g:
            g.wait("cat /net/ether0/status", "link up\nlease bound")
            got = g.cmd(fetch)
            assert got == want, (got, want)
            assert "state off" in g.cmd("wifi off; sleep 1; wifi")
            assert "link down" in g.cmd("cat /net/ether0/status")
        with Radio(tmp, (HOME,), *drive, "-netdev", "user,id=w", "-device", "e1000,netdev=w,id=wired", cpus=1) as g:
            g.wait("cat /net/ether0/stats", "driver em")
            g.wait("cat /net/ether0/status", "lease bound")
            got = g.cmd(fetch)
            assert got == want, (got, want)
    print("wifi tests passed")


if __name__ == "__main__":
    main()
