#!/usr/bin/env python3
"""Verify the local pinned upstream inventory, not remote authenticity."""
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def verify(path, info):
    data = path.read_bytes()
    assert hashlib.sha256(data).hexdigest() == info['sha256'], path
    if 'git_blob' in info:
        blob = f'blob {len(data)}\0'.encode() + data
        assert hashlib.sha1(blob).hexdigest() == info['git_blob'], path


def main():
    sb = ROOT / 'ports/sbase'
    s = json.loads((sb / 'UPSTREAM.json').read_text())
    for name, info in s['files'].items():
        verify(sb / name, info)
    for name, info in s['xii_additions'].items():
        verify(sb / name, info)
    assert set(s['xii_additions']) == {'XII.md'} | {
        p.relative_to(sb).as_posix() for p in (sb / 'glue').glob('*.c')}
    assert (sb / 'LICENSE').read_bytes() == (ROOT / 'root/usr/share/sbase-license').read_bytes()

    print(f'Pinned local provenance PASS: {len(s["files"])} sbase files and {len(s["xii_additions"])} changed copies')


if __name__ == '__main__':
    main()
