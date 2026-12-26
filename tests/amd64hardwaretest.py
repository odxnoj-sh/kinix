#!/usr/bin/env python3
"""Boot x86_64 the way real machines differ from the usual guest: no serial port, NMIs and PS/2 interrupts."""
from concurrent.futures import ThreadPoolExecutor
import json
import re
import socket
import subprocess
import tempfile
import time

from guest import Guest

ISO = 'dist/xii-amd64-dev.iso'


class Monitor:
    def __init__(self, path):
        for _ in range(100):
            self.sock = socket.socket(socket.AF_UNIX)
            try:
                self.sock.connect(path)
                break
            except OSError:
                time.sleep(0.1)
        self.file = self.sock.makefile('rw')
        self.file.readline()
        self('qmp_capabilities')

    def __call__(self, name, **args):
        self.file.write(json.dumps({'execute': name, 'arguments': args}) + '\n')
        self.file.flush()
        while True:
            reply = json.loads(self.file.readline())
            assert 'error' not in reply, reply
            if 'return' in reply:
                return reply['return']

    def type(self, text):
        names = {' ': 'spc', '\n': 'ret', '/': 'slash', '.': 'dot', '>': 'shift-dot', '|': 'shift-backslash'}
        for c in text:
            self('send-key', **{'hold-time': 20}, keys=[{'type': 'qcode', 'data': k} for k in names.get(c, c).split('-')])
            time.sleep(0.06)


def silent(cpu, cpus):
    with tempfile.TemporaryDirectory() as tmp:
        proc = subprocess.Popen(['qemu-system-x86_64', '-accel', 'kvm', '-cpu', cpu, '-smp', str(cpus), '-m', '512M',
                                 '-display', 'none', '-serial', 'none', '-monitor', 'none', '-no-reboot', '-cdrom', ISO,
                                 '-qmp', f'unix:{tmp}/q,server=on,wait=off'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            monitor = Monitor(f'{tmp}/q')
            last, limit = None, time.monotonic() + 60
            while time.monotonic() < limit:
                time.sleep(3)
                monitor('screendump', filename=f'{tmp}/s')
                shot = open(f'{tmp}/s', 'rb').read()
                if shot == last and shot.strip(b'\0')[20:]:
                    break
                last = shot
            monitor.type('ls /dev/serial || echo reboot >/kern/power\n')
            assert proc.wait(20) == 0
        except subprocess.TimeoutExpired:
            raise AssertionError(f'the shell is not usable without a serial port on {cpu}') from None
        finally:
            proc.kill()
            proc.wait()
    print(f'typing a command without a serial port on {cpu} with {cpus} CPUs: PASS')


def interrupts(g):
    return {int(n): int(v) for n, v in re.findall(r'irq(\d+) (\d+)', g.cmd('cat /kern/interrupts'))}


def signals():
    with tempfile.TemporaryDirectory() as tmp:
        with Guest('-cdrom', ISO, '-boot', 'd', '-monitor', 'none', '-qmp', f'unix:{tmp}/q,server=on,wait=off', cpus=4) as g:
            monitor = Monitor(f'{tmp}/q')
            assert 'kbd i8042\nmouse i8042\n' in g.cmd('cat /kern/devices')
            before = interrupts(g)
            for _ in range(20):
                monitor('input-send-event', events=[{'type': 'rel', 'data': {'axis': 'x', 'value': 3}}])
                time.sleep(0.02)
            monitor('send-key', keys=[{'type': 'qcode', 'data': 'shift'}])
            time.sleep(0.3)
            after = interrupts(g)
            assert after[12] - before[12] >= 20 and after[1] > before[1], (before, after)
            print('keyboard and mouse interrupts: PASS')
            g.proc.stdin.write(b'check\n')
            g.proc.stdin.flush()
            for n in range(2000):
                monitor('inject-nmi')
            out = g.until(b'# ', 90)
            assert 'USER PASS' in out, out[-600:]
            print('2000 NMIs during the system check: PASS')


def main():
    with ThreadPoolExecutor(3) as pool:
        for run in [pool.submit(silent, 'SandyBridge', 4), pool.submit(silent, 'max', 1), pool.submit(signals)]:
            run.result()


if __name__ == '__main__':
    main()
