#!/usr/bin/env python3
"""Fill memory, processes, pipes and the disk, then throw random calls and damaged programs at the kernel."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from guest import Guest

CD = '-cdrom', 'dist/xii-amd64-dev.iso', '-boot', 'd', '-monitor', 'none'


def compile(g, name):
    g.cmd(f"cat > /tmp/{name}.c <<'EOF'", b"\n> ")
    for line in Path(__file__).with_name(name + '.c').read_text().splitlines():
        g.cmd(line.replace('\t', ' '), b"\n> ")
    g.cmd('EOF')
    assert g.cmd(f'cd /tmp; kcc {name}.c -o {name}.x && echo built') == 'built\n# '


def used(g):
    return int(g.cmd('cat /kern/memory').split('allocated ')[1].split()[0]) >> 20


def exhaust():
    with Guest(*CD, memory='256M') as g:
        compile(g, 'exhaust')
        run = lambda what: int(g.cmd('./exhaust.x ' + what).split()[0])
        before = used(g)
        assert run('m') > 150
        assert used(g) <= before + 1
        assert run('f') > 1500, 'few processes after memory was full once'
        assert run('p') == 126
        before = used(g)
        out = g.cmd('dd if=/dev/zero of=/tmp/big bs=1048576; rm /tmp/big; echo ok >/tmp/x; cat /tmp/x')
        assert 'No space left' in out and out.endswith('ok\n# '), out
        assert used(g) <= before + 2, 'a deleted file kept its memory'
    print('memory, processes, pipes and disk filled and given back: PASS')


def fuzz(user, seed, victim=''):
    with Guest(*CD, cpus=4) as g:
        compile(g, 'fuzz')
        if victim == 'saved':
            victim = '/tmp/saved'
            g.cmd(f'sleep 100 & sleep 0.3; copycat $! {victim}; kill %1')
        rounds = []
        for i in range(4):
            out = g.cmd(f'./fuzz.x 12 5 {user} {seed + i * 5000} {victim}; rm -rf /tmp/fuzz', limit=40)
            assert ' processes' in out, out
            rounds.append(used(g))
        assert rounds[3] <= rounds[1] + 4, f'memory grows: {rounds}'
        assert g.cmd('echo alive') == 'alive\n# '
    print(f'random calls, user {user} {victim}: PASS')


if __name__ == '__main__':
    with ThreadPoolExecutor(3) as pool:
        for run in [pool.submit(exhaust), pool.submit(fuzz, 1000, 100), pool.submit(fuzz, 0, 200),
                    pool.submit(fuzz, 1000, 300, '/bin/true'), pool.submit(fuzz, 1000, 400, 'saved')]:
            run.result()
