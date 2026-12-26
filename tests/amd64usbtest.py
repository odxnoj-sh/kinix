#!/usr/bin/env python3
from concurrent.futures import ThreadPoolExecutor
import tempfile
import time
from amd64wmtest import AMD64Guest
from guest import Guest, Keys
from wmtest import graphical

KEYS = {' ': 'spc', '\n': 'ret'}


class Usb(AMD64Guest):
    machine = ['-machine', 'q35,i8042=off', '-device', 'qemu-xhci,id=x', '-device', 'usb-kbd,bus=x.0', '-device', 'usb-mouse,bus=x.0']


class Old(AMD64Guest):
    machine = ['-machine', 'q35,i8042=off', '-device', 'usb-ehci,id=x', '-device', 'usb-kbd,bus=x.0,port=1', '-device', 'usb-mouse,bus=x.0,port=2']


class Hub(AMD64Guest):
    machine = ['-machine', 'q35,i8042=off', '-device', 'nec-usb-xhci', '-device', 'qemu-xhci,id=x', '-device', 'usb-hub,bus=x.0,port=1',
               '-device', 'usb-hub,bus=x.0,port=1.3', '-device', 'usb-kbd,bus=x.0,port=1.3.2', '-device', 'usb-mouse,bus=x.0,port=1.1']


def monitor(vm, line):
    out = vm.qmp('human-monitor-command', {'command-line': line})
    assert not out, out


def typed(vm, line):
    for c in line + '\n':
        monitor(vm, 'sendkey ' + KEYS.get(c, c))
        time.sleep(.12)
    return vm.prompt()


def devices(vm):
    return [line for line in vm.cmd('cat /kern/devices').split('\n') if line.endswith(' usb')]


def text(vm, line):
    return vm.cmd(line).replace('\r', '')


def waitfor(vm, line, want):
    stop = time.monotonic() + 15
    while (out := text(vm, line)) != want:
        assert time.monotonic() < stop, out
        time.sleep(.3)


def sticks():
    listing = "grep '^disk usb' /kern/storage"
    with tempfile.TemporaryDirectory() as t, Usb(t) as vm:
        for name, size in ('first', 48), ('second', 64):
            with open(f'{t}/{name}.img', 'wb') as f:
                f.truncate(size << 20)
        vm.prompt()
        assert text(vm, listing) == ''
        monitor(vm, 'device_add usb-hub,bus=x.0,port=4,id=hub')
        for name, port in ('first', '3'), ('second', '4.1'):
            plug(vm, t, name, port)
            waitfor(vm, listing, ''.join(f'disk usb {n} MiB\n' for n in ((48,) if name == 'first' else (48, 64))))
        assert typed(vm, 'echo typing') == 'echo typing\ntyping\n'
        monitor(vm, 'device_del firstdev')
        waitfor(vm, listing, 'disk usb 64 MiB\n')
        assert '\n2 disk 64 MiB usb ' in '\n' + text(vm, 'cat /kern/partitions')
        assert 'no such disk' in text(vm, 'setup-xii --disk 1 --hostname gone')
        assert 'installed to disk 2.' in text(vm, 'setup-xii --disk 2 --hostname stick')
        monitor(vm, 'device_del hub')
        waitfor(vm, listing, '')
        assert typed(vm, 'echo still here') == 'echo still here\nstill here\n'
    print('USB sticks: plugged in, behind a hub, installed to, pulled out: PASS')


def plug(vm, t, name, port):
    added = vm.qmp('human-monitor-command', {'command-line': f'drive_add 0 if=none,id={name},format=raw,file={t}/{name}.img'})
    assert 'OK' in added, added
    monitor(vm, f'device_add usb-storage,bus=x.0,port={port},drive={name},id={name}dev')


def old():
    listing = "grep '^disk usb' /kern/storage"
    with tempfile.TemporaryDirectory() as t, Old(t) as vm:
        for name, size in ('first', 48), ('second', 64):
            with open(f'{t}/{name}.img', 'wb') as f:
                f.truncate(size << 20)
        vm.prompt()
        assert devices(vm) == ['kbd usb', 'mouse usb']
        assert typed(vm, 'echo usb 2') == 'echo usb 2\nusb 2\n'
        plug(vm, t, 'first', 3)
        waitfor(vm, listing, 'disk usb 48 MiB\n')
        plug(vm, t, 'second', 4)
        waitfor(vm, listing, 'disk usb 48 MiB\ndisk usb 64 MiB\n')
        monitor(vm, 'device_del firstdev')
        waitfor(vm, listing, 'disk usb 64 MiB\n')
        monitor(vm, 'device_del seconddev')
        waitfor(vm, listing, '')
        monitor(vm, 'device_add usb-kbd,bus=x.0,port=3,id=more')
        time.sleep(1)
        assert typed(vm, 'echo plugged') == 'echo plugged\nplugged\n'
        monitor(vm, 'device_del more')
        time.sleep(.5)
        assert typed(vm, 'echo still here') == 'echo still here\nstill here\n'
    print('USB 2 controller: keyboard, mouse, sticks plugged in and pulled out: PASS')


def pulled(controller):
    with tempfile.TemporaryDirectory() as t:
        disk = f'{t}/disk.img'
        with open(disk, 'wb') as f:
            f.truncate(200 << 20)
        stick = '-device', f'{controller},id=x', '-drive', f'file={disk},format=raw,if=none,id=d', '-device', 'usb-storage,bus=x.0,port=2,drive=d,id=stick,bootindex=1', '-nic', 'none'
        with Guest('-cdrom', 'dist/xii-amd64-dev.iso', '-boot', 'd', '-device', 'qemu-xhci,id=x', *stick[2:-3], 'usb-storage,bus=x.0,port=2,drive=d,id=stick', *stick[-2:]) as g:
            assert 'installed to disk 1.' in g.cmd('setup-xii --hostname stick')
        with Guest(*stick, '-monitor', 'none', '-qmp', f'unix:{t}/qmp,server=on,wait=off') as g:
            assert 'device usb\n' in g.cmd('cat /kern/storage')
            assert '\n0\n' in '\n' + g.cmd('head -5 /dev/zero >/dev/null; seq 1 200000 >/home/big; sync; echo $?')
            keys = Keys(f'{t}/qmp')
            keys.call('device_del', id='stick')
            g.wait('echo x >/home/after; sync; echo $?', '\n1\n')
            assert 'echoed' in g.cmd('echo echoed')
            keys.call('device_add', driver='usb-kbd', bus='x.0', port='3', id='late')
            assert 'echoed again' in g.cmd('echo echoed again')
    print(f'{controller} stick with the running system pulled out: errors, no crash: PASS')


def main():
    with ThreadPoolExecutor() as pool:
        for run in [pool.submit(sticks), pool.submit(old), pool.submit(pulled, 'qemu-xhci'), pool.submit(pulled, 'usb-ehci')]:
            run.result()
    with tempfile.TemporaryDirectory() as t, Hub(t) as vm:
        vm.prompt()
        assert devices(vm) == ['kbd usb', 'mouse usb']
        assert typed(vm, 'echo behind hubs') == 'echo behind hubs\nbehind hubs\n'
    with tempfile.TemporaryDirectory() as t, Usb(t) as vm:
        vm.prompt()
        assert typed(vm, 'echo root port') == 'echo root port\nroot port\n'
        monitor(vm, 'device_add usb-hub,bus=x.0,port=4,id=hub')
        monitor(vm, 'device_add usb-kbd,bus=x.0,port=4.1,id=second')
        time.sleep(1)
        assert typed(vm, 'echo plugged') == 'echo plugged\nplugged\n'
        monitor(vm, 'device_del hub')
        time.sleep(.5)
        assert typed(vm, 'echo unplugged') == 'echo unplugged\nunplugged\n'
        assert devices(vm) == ['kbd usb', 'mouse usb']
    print('USB keyboard behind hubs, on a root port, hotplug and removal: PASS')
    with tempfile.TemporaryDirectory() as t:
        graphical(Usb, t, 32)
    print('WM with USB keyboard and mouse only: PASS')


if __name__ == '__main__':
    main()
