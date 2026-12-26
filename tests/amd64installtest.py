#!/usr/bin/env python3
"""Install from the ISO to blank and partitioned disks, then boot them and check accounts, neighbours and persistence."""
import json
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import select
import subprocess
import tempfile
import time

FIRMWARE = os.environ.get('OVMF_CODE', '/usr/share/OVMF/OVMF_CODE_4M.fd')
DEVICES = {'ide': 'ide-hd,bus=ide.0', 'ide2': 'ide-hd,bus=ide.1,unit=1', 'nvme': 'nvme,serial=xii', 'ahci': 'ide-hd,bus=s.0',
           'usb': 'usb-storage,bus=x.0'}


class Guest:
    def __init__(self, disks, installed=None, firmware=None):
        cmd = ['qemu-system-x86_64', '-m', '256M', '-display', 'none', '-serial', 'stdio',
               '-monitor', 'none', '-nic', 'none', '-no-reboot', '-cpu', 'max', '-device', 'ahci,id=s', '-device', 'qemu-xhci,id=x']
        for i, (kind, disk) in enumerate(disks):
            cmd += ['-drive', f'file={disk},format=raw,if=none,id=d{i}',
                    '-device', f'{DEVICES[kind]},drive=d{i},bootindex={1 if i == installed else i + 2}']
        if os.access('/dev/kvm', os.W_OK):
            cmd += ['-accel', 'kvm']
        if installed is None:
            cmd += ['-drive', 'file=dist/xii-amd64-dev.iso,format=raw,if=none,media=cdrom,id=c',
                    '-device', 'ide-cd,bus=ide.1,unit=0,drive=c,bootindex=1']
        if firmware:
            cmd += ['-drive', f'if=pflash,format=raw,readonly=on,file={firmware}']
        self.proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.prompt()

    def prompt(self):
        out, limit = b'', time.monotonic() + 90
        while not out.endswith(b'# '):
            left = limit - time.monotonic()
            if left <= 0 or not select.select([self.proc.stdout], [], [], left)[0]:
                raise RuntimeError(out[-1000:])
            data = os.read(self.proc.stdout.fileno(), 65536)
            if not data:
                raise RuntimeError(out[-1000:])
            out += data.replace(b'\r', b'')
        return out.decode()

    def cmd(self, line):
        self.proc.stdin.write(line.encode() + b'\n')
        self.proc.stdin.flush()
        return self.prompt()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.proc.kill()
        self.proc.wait()


def install(tmp, kind, size, firmware):
    disk = Path(tmp) / f'{kind}.img'
    with disk.open('wb') as f:
        f.truncate(size)
    with Guest([(kind, disk)]) as g:
        assert f'1 disk {size >> 20} MiB {kind} QEMU ' in g.cmd('cat /kern/partitions')
        g.cmd('ln -s /etc/hostname /home/link; ln -s nowhere /home/dangling; mkfifo -m 600 /home/fifo')
        out = g.cmd("printf '\\ntestbox\\nrootpw\\nrootpw\\ny\\nalice\\nsecret\\nsecret\\ny\\ny\\nn\\nn\\n10\\nbad\\n10\\n1152x864\\n6\\ny\\n' | setup-xii --wizard")
        assert 'invalid resolution' in out and 'started with wm, 1152x864, navy\nlogin at boot: no\n' in out, out
        assert 'XII installed to disk 1.\n' in out, out
    subprocess.run(['/usr/sbin/sfdisk', '--verify', disk], check=True, stdout=subprocess.DEVNULL)
    for boot in range(2):
        with Guest([(kind, disk)], 0, firmware) as g:
            if boot:
                assert '\nkept\n' in g.cmd('cat /home/alice/note')
                continue
            assert f'device {kind}\n' in g.cmd('cat /kern/storage')
            assert ('firmware uefi' if firmware else 'firmware bios') in g.cmd('cat /kern/boot')
            assert '\ntestbox\n' in g.cmd('cat /kern/hostname')
            assert '\nautostart = no\nlogin = no\nwallpaper = navy\n' in g.cmd('cat /etc/wm.conf')
            assert '\ngfxpayload=1152x864x32,auto\n' in g.cmd('tail -n 1 /boot/grubenv')
            assert '\nfb linear 1152x864\n' in g.cmd('cat /kern/devices')
            out = g.cmd("su alice -c 'printf \"secret\\n\" | may id'")
            assert 'uid 0\neuid 0\n' in out, out
            assert 'incorrect password' in g.cmd("su alice -c 'printf \"wrong\\n\" | may id'")
            assert '\n1\n' in g.cmd('test -e /bin/setup-xii; echo $?')
            assert 'USER PASS' in g.cmd('check')
            out = g.cmd('readlink /home/link; readlink /home/dangling; cat /home/link; test -p /home/fifo && echo pipe')
            assert out.endswith('\n/etc/hostname\nnowhere\ntestbox\npipe\n# '), out
            g.cmd('echo kept > /home/alice/note; sync')
    print(f'install to {kind}, {size >> 20} MiB, {"UEFI" if firmware else "BIOS"}: PASS')


def refuse(tmp):
    disks = [(kind, Path(tmp) / f'small-{kind}.img') for kind in ('ide', 'ahci')]
    data = b'keep me ' * 131072 * 24
    for _, disk in disks:
        disk.write_bytes(data)
    with Guest(disks) as g:
        assert 'more than one disk' in g.cmd('setup-xii --hostname small')
        assert 'not enough space' in g.cmd('setup-xii --disk 2 --hostname small')
        assert 'no such disk' in g.cmd('setup-xii --disk 3')
        assert 'no partition table' in g.cmd('setup-xii --disk 1 --partition free')
        assert 'installed' not in g.cmd("printf '1\\n' | setup-xii --wizard")
        assert '\nxii\n' in g.cmd('cat /etc/hostname')
    assert all(disk.read_bytes() == data for _, disk in disks), 'a refused disk was changed'
    print('small, missing and unpartitioned disks are left alone: PASS')


def table(disk):
    out = subprocess.run(['/usr/sbin/sfdisk', '--json', disk], check=True, capture_output=True).stdout
    return {int(str(p['node'])[len(str(disk)):]): p for p in json.loads(out)['partitiontable']['partitions']}


def beside(tmp, firmware):
    first, second = Path(tmp) / 'first.img', Path(tmp) / 'second.img'
    for disk, size in (first, 80 << 20), (second, 400 << 20):
        with disk.open('wb') as f:
            f.truncate(size)
    subprocess.run(['/usr/sbin/sfdisk', '--quiet', second], check=True,
                   input=b'label: gpt\nstart=2048,size=65536,type=uefi\nsize=131072,type=linux,name="other"\n'
                         b'start=700000,size=40960,type=swap,name="last"\n')
    kept = [(2048, 65536 + 131072), (700000, 40960)]
    with second.open('r+b') as f:
        for start, count in kept:
            f.seek(start * 512)
            f.write(os.urandom(count * 512))

    def neighbours():
        with second.open('rb') as f:
            return [(f.seek(start * 512), f.read(count * 512)) for start, count in kept]

    before, old = neighbours(), table(second)
    disks = [('ahci', first), ('nvme', second)]
    with Guest(disks) as g:
        out = g.cmd('cat /kern/partitions')
        nvme, ahci = (2, 1) if '\n1 disk 80 MiB ahci' in out else (1, 2)
        assert f'{nvme} 2 64 MiB Linux filesystem\n{nvme} 3 20 MiB Linux swap\n{nvme} free 24' in out, out
        g.cmd('cp /bin/setup-xii /tmp/setup')
        assert f'installed to disk {ahci}.' in g.cmd(f'setup-xii --disk {ahci} --hostname one --size 40')
        assert 'user name' in g.cmd(f'/tmp/setup --disk {nvme} --user 9bad')
        out = g.cmd(f"printf '{nvme}\\n2\\n120\\ntwo\\n\\ny\\nAlice\\nsecret\\nsecret\\ny\\ny\\nn\\nn\\n\\n\\ny\\n' | /tmp/setup --wizard")
        assert f'installed to disk {nvme}.' in out, out
        assert 'erased' not in out, out
        assert 'boot code will be replaced' in out, out
    subprocess.run(['/usr/sbin/sfdisk', '--verify', second], check=True, stdout=subprocess.DEVNULL)
    now = table(second)
    assert all(now[i] == old[i] for i in old) and len(now) == 6 and now[6]['name'] == 'XII', now
    assert neighbours() == before, 'a neighbouring partition was changed'
    for where, name in (0, 'one'), (1, 'two'):
        for fw in None, firmware:
            with Guest(disks, where, fw) as g:
                assert f'\n{name}\n' in g.cmd('cat /kern/hostname'), (where, fw)
                if name == 'two':
                    assert 'uid 0\neuid 0\n' in g.cmd("su Alice -c 'printf \"secret\\n\" | may id'")
                    assert '\n/home/Alice\n' in g.cmd("su Alice -c 'cd; pwd'")
    with Guest(disks) as g:
        assert 'ramdisk' in g.cmd('cat /kern/storage')
        out = g.cmd(f"printf '{nvme}\\n3\\n\\n2\\n\\n\\n\\n\\n\\n\\n\\nn\\n' | setup-xii --wizard")
        assert f'partition 2 on disk {nvme} (64 MiB Linux filesystem) will be erased\n' in out and 'installed' not in out, out
        assert f'installed to disk {nvme}.' in g.cmd(f'setup-xii --disk {nvme} --partition 6 --hostname three')
    now = table(second)
    assert all(now[i] == old[i] for i in old) and len(now) == 6, now
    assert neighbours() == before, 'a neighbouring partition was changed'
    with Guest(disks, 1, firmware) as g:
        assert '\nthree\n' in g.cmd('cat /kern/hostname')
    print('two systems on two disks, free space, replaced partition, BIOS and UEFI: PASS')


def main():
    os.chdir(Path(__file__).resolve().parent.parent)
    firmware = FIRMWARE if Path(FIRMWARE).is_file() else None
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(2) as pool:
        os.mkdir(tmp + '/uefi')
        runs = [pool.submit(refuse, tmp), pool.submit(beside, tmp, firmware),
                pool.submit(install, tmp, 'ide', 64 << 20, None), pool.submit(install, tmp, 'nvme', 6 << 30, firmware),
                pool.submit(install, tmp, 'usb', 300 << 20, None)]
        if firmware:
            runs.append(pool.submit(install, tmp + '/uefi', 'usb', 5 << 30, firmware))
        for run in runs:
            run.result()


if __name__ == '__main__':
    main()
