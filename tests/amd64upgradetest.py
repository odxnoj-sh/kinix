#!/usr/bin/env python3
"""Install XII, change it, upgrade it with the upgrade-xii package and cut the power at every stage."""
from concurrent.futures import ThreadPoolExecutor
import functools
import http.server
import os
from pathlib import Path
import shutil
import tempfile
import threading
import time

from guest import Guest

ROOT = Path(__file__).resolve().parent.parent
OLD = os.environ.get('OLD_ISO', ROOT / 'dist/xii-amd64-dev.iso')
NEW = (ROOT / 'root/etc/version').read_text().strip()
FINISHING = b'finishing the upgrade\n'
KEEP = ('echo mine > /home/ann/note; echo "wallpaper = navy" >> /etc/wm.conf; echo "echo hi >/tmp/rc" >> /etc/rc; '
        'printf "#!/bin/sh\\necho tool\\n" > /usr/local/bin/tool; chmod 755 /usr/local/bin/tool')


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


def boot(disk, ready=b'# ', *extra):
    return Guest('-drive', f'file={disk},format=raw', '-monitor', 'none', '-nic', 'user,model=e1000', *extra, ready=ready)


def check(g, upgraded):
    out = g.cmd('cat /home/ann/note; tail -n 1 /etc/wm.conf; tail -n 1 /etc/rc; tool; cat /etc/hostname; grep -c ann /etc/passwd')
    assert out == 'mine\nwallpaper = navy\necho hi >/tmp/rc\ntool\nbox\n1\n# ', out
    out = g.cmd('ls -l /bin/su /bin/may /bin/ls | cut -c1-10; test -e /bin/setup-xii || echo gone; test -e /upgrade || echo clean')
    assert out == '-r-xr-xr-x\n-r-sr-xr-x\n-r-sr-xr-x\ngone\nclean\n# ', out
    if upgraded:
        assert f'{NEW} x86_64' in g.cmd('cat /etc/version') and NEW in g.cmd('cat /kern/version')
        assert '\n0\n' in '\n' + g.cmd('grep -c broken /usr/share/man/wm')
        assert 'USER PASS' in g.cmd('check', limit=90)


def main():
    web = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Quiet, directory=ROOT / 'build/packages/bin'))
    threading.Thread(target=web.serve_forever, daemon=True).start()
    get = f'httpget -o /usr/local/bin/upgrade-xii http://10.0.2.2:{web.server_port}/upgrade-xii; chmod 755 /usr/local/bin/upgrade-xii'
    with tempfile.TemporaryDirectory() as tmp:
        disk = Path(tmp) / 'disk.img'
        with disk.open('wb') as f:
            f.truncate(160 << 20)
        with boot(disk, b'# ', '-cdrom', str(OLD), '-boot', 'd') as g:
            g.wait('ifconfig ether0', 'lease bound')
            g.cmd(get)
            assert 'live system' in g.cmd('upgrade-xii')
            assert 'installed' in g.cmd('setup-xii --hostname box --root-password pw --user ann --user-password pw --may')
        with boot(disk) as g:
            g.wait('ifconfig ether0', 'lease bound')
            g.cmd(KEEP)
            g.cmd(get)
            g.cmd('echo broken > /usr/share/man/wm; sync')
            before = g.cmd('cat /kern/version')
        whole = Path(tmp) / 'whole.img'
        shutil.copy(disk, whole)
        with boot(whole) as g:
            began = time.monotonic()
            out = g.cmd('upgrade-xii', limit=120)
            took = time.monotonic() - began
            assert 'ready, reboot' in out, out
            assert 'waiting' in g.cmd('upgrade-xii')
            g.proc.stdin.write(b'reboot\n')
            g.proc.stdin.flush()
            assert g.proc.wait(20) == 0
        staged = Path(tmp) / 'staged.img'
        shutil.copy(whole, staged)
        with boot(whole, FINISHING) as g:
            began = time.monotonic()
            g.until(b'# ')
            settle = time.monotonic() - began
            check(g, True)
        with boot(whole) as g:
            assert 'finishing' not in g.boot
            check(g, True)
        print(f'upgrade from "{before.splitlines()[0]}" to "{NEW}": unpacked in {took:.1f} s, PASS')

        def cut(job):
            number, first, delay = job
            copy = Path(tmp) / f'cut{number}.img'
            shutil.copy(first, copy)
            g = boot(copy, b'# ' if first == disk else FINISHING)
            if first == disk:
                g.proc.stdin.write(b'upgrade-xii\n')
                g.proc.stdin.flush()
            time.sleep(delay)
            g.__exit__()
            with boot(copy) as g:
                halfway = 'finishing' in g.boot
                new = NEW in g.cmd('cat /etc/version')
                assert new == (NEW in g.cmd('cat /kern/version')) or before.startswith(NEW), 'half an upgrade'
                check(g, first == staged)
                if first == disk and 'broken' in g.cmd('cat /usr/share/man/wm'):
                    assert 'ready, reboot' in g.cmd('upgrade-xii', limit=120)
            with boot(copy) as g:
                check(g, True)
            copy.unlink()
            return halfway

        rounds = int(os.environ.get('CUTS', '5'))
        jobs = [(i, disk, took * (i + .5) / rounds * 1.1) for i in range(rounds)]
        jobs += [(rounds + i, staged, settle * (i + .5) / rounds) for i in range(rounds)]
        with ThreadPoolExecutor(3) as pool:
            halfway = sum(pool.map(cut, jobs))
        print(f'{2 * rounds} power cuts while unpacking and switching, {halfway} of them halfway through the switch: PASS')


if __name__ == '__main__':
    main()
