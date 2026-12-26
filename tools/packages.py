#!/usr/bin/env python3
"""Build the x86_64 cpkg packages described in ports/packages/packages.toml."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import threading
import tomllib
import urllib.request

ROOT=Path(__file__).resolve().parent.parent
PORTS=ROOT/'ports/packages'
WORK=ROOT/'build/packages'
SDK=ROOT/'build/amd64'
PREFIX=SDK/'ports'
CC=ROOT/'tools/amd64-cc.sh'
ENV=dict(os.environ,CC=str(CC),HOSTCC='gcc',AR='ar',RANLIB='ranlib',PREFIX=str(PREFIX),
    YACC=str(PREFIX/'bin/yacc'),PORTS=str(PORTS),OUT=str(WORK/'bin'),SOURCE_DATE_EPOCH='0',LC_ALL='C',CFLAGS='-O2 -w -fcommon -fpermissive',
    CPPFLAGS=f'-I{PREFIX}/include',LDFLAGS=f'-L{PREFIX}/lib')
REBUILDS=2
locks={}

def run(command,log,cwd=ROOT):
    with log.open('ab') as out:
        out.write((' '.join(map(str,command))+'\n').encode())
        out.flush()
        if subprocess.run(command,cwd=cwd,env=ENV,stdin=subprocess.DEVNULL,stdout=out,stderr=out).returncode:
            raise RuntimeError(f'see {log.relative_to(ROOT)}')

def stamp(*parts):
    return hashlib.sha256(json.dumps(parts,sort_keys=True).encode()).hexdigest()

def file_hash(path):
    return hashlib.sha256(path.read_bytes()).hexdigest() if path.is_file() else ''

def fresh(path,value):
    return path.is_file() and path.read_text()==value

def source(name,sources):
    entry=sources[name]
    for need in entry.get('needs',[]):
        source(need,sources)
    with locks[name]:
        if 'path' in entry:
            where=ROOT/entry['path']
            mark=WORK/'src'/f'{name}.stamp'
            mark.write_text(stamp(entry,*[file_hash(x) for x in sorted(where.rglob('*'))]))
            return where
        where=WORK/'src'/name
        patch=PORTS/(name+'.patch')
        mark=where.with_suffix('.stamp')
        value=stamp(entry,file_hash(patch),file_hash(CC))
        if fresh(mark,value):
            return where
        archive=WORK/'archives'/Path(entry['url']).name
        archive=archive.with_name(name+'-'+archive.name)
        if not archive.is_file():
            with urllib.request.urlopen(entry['url'],timeout=60) as reply:
                archive.with_suffix('.new').write_bytes(reply.read())
            archive.with_suffix('.new').replace(archive)
        if file_hash(archive)!=entry['sha256']:
            raise RuntimeError(f'{name}: archive checksum mismatch: {file_hash(archive)}')
        shutil.rmtree(where,ignore_errors=True)
        log=WORK/'logs'/f'source-{name}.log'
        log.unlink(missing_ok=True)
        where.mkdir(parents=True)
        if entry.get('single'):
            shutil.copy(archive,where/entry['single'])
        elif archive.name.endswith('.zip'):
            shutil.unpack_archive(archive,where)
        else:
            with tarfile.open(archive) as tar:
                tar.extractall(where,filter='data')
        inner=list(where.iterdir())
        if len(inner)==1 and inner[0].is_dir():
            inner[0].rename(where.with_suffix('.inner'))
            where.rmdir()
            where.with_suffix('.inner').rename(where)
        if patch.is_file():
            run(['patch','-p1','-d',where,'-i',patch],log)
        if 'prepare' in entry:
            run(['sh','-euc',entry['prepare']],log,where)
        mark.write_text(value)
        return where

def embed(name,entry,where):
    lines=['#include "files.h"']
    rows=[]
    for i,(path,data) in enumerate(entry.get('files',{}).items()):
        lines.append(f'extern const unsigned char file{i}[],end{i}[];')
        lines.append(f'__asm__(".section .rodata\\nfile{i}: .incbin \\"{where/data}\\"\\nend{i}: .byte 0\\n.text");')
        rows.append(f'{{"{path}",file{i},end{i}}}')
    lines.append('const struct packed packed_files[]={'+','.join(rows+['{0}'])+'};')
    text=WORK/'obj'/f'{name}-files.c'
    text.write_text('\n'.join(lines)+'\n')
    return ['-I',PORTS,text,PORTS/'files.c','-Wl,--wrap=open,--wrap=fopen,--wrap=access,--wrap=stat']

def package(name,entry,sources,url):
    where=source(entry['source'],sources)
    origin=sources[entry['source']]
    log=WORK/'logs'/f'{name}.log'
    binary=WORK/'bin'/name
    value=stamp(entry,(WORK/'src'/(entry['source']+'.stamp')).read_text(),file_hash(SDK/'sdk/libc.a'),
        file_hash(SDK/'sdk/crt0.o'),file_hash(CC),file_hash(PORTS/'files.c'),file_hash(PREFIX/'lib/libncurses.a'),
        *[file_hash(x) for x in sorted((PORTS/'include').rglob('*'))],
        *[file_hash(ROOT/p) for p in entry.get('uses',[])],
        *[file_hash(x) for p in entry.get('compile',[]) if p.startswith('$ROOT/') for x in sorted(ROOT.glob(p[6:]))])
    mark=WORK/'obj'/f'{name}.stamp'
    if not (fresh(mark,value) and binary.is_file()):
        log.unlink(missing_ok=True)
        binary.unlink(missing_ok=True)
        if 'build' in entry:
            copy=WORK/'obj'/f'{name}-build'
            shutil.rmtree(copy,ignore_errors=True)
            shutil.copytree(where,copy,symlinks=True)
            run(['sh','-euc',entry['build']],log,copy)
            shutil.rmtree(copy)
        else:
            files=[]
            for pattern in entry['compile']:
                found=sorted(ROOT.glob(pattern[6:]) if pattern.startswith('$ROOT/') else where.glob(pattern))
                if not found:
                    raise RuntimeError(f'no files match {pattern}')
                files+=[x for x in found if not x.is_relative_to(where) or x.relative_to(where).as_posix() not in entry.get('without',[])]
            if 'files' in entry or 'files' in origin:
                files+=embed(name,entry,where)
            flags=[x.replace('$PORTS',str(PORTS)).replace('$SRC',str(where)) for x in origin.get('flags',[])+entry.get('flags',[])]
            run([CC,'-O2','-w','-fcommon','-fpermissive',*flags,f'-I{PREFIX}/include',f'-L{PREFIX}/lib',*files,'-o',binary,
                *entry.get('libs',origin.get('libs',[]))],log,where)
        mark.write_text(value)
    notice=WORK/'obj'/f'{name}.notice'
    notice.write_text('\n'.join((where/x).read_text(errors='replace') if not x.startswith('$PORTS/') else (PORTS/x[7:]).read_text()
        for x in entry.get('notice',origin.get('notice'))))
    command=[sys.executable,ROOT/'tools/cpkg.py','build','--name',name,'--version',entry.get('version',origin.get('version')),
        '--revision',str(entry.get('revision',1)+REBUILDS),'--license',entry.get('license',origin.get('license')),
        '--description',entry['about'],'--deps',entry.get('deps','-'),'--binary',binary,'--notice',notice,'--output',WORK/'assets','--url',url]
    if entry.get('data'):
        command.append('--data')
    done=subprocess.run(command,capture_output=True,text=True)
    if done.returncode:
        raise RuntimeError(done.stderr.strip().splitlines()[-1])
    (WORK/'obj'/f'{name}.record').write_text(done.stdout)

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--url',default='https://github.com/odxnoj-sh/xii-packages/releases/download/x86_64-3')
    parser.add_argument('names',nargs='*')
    args=parser.parse_args()
    with (PORTS/'packages.toml').open('rb') as f:
        listing=tomllib.load(f)
    sources,packages=listing['source'],listing['package']
    for name in sources:
        locks[name]=threading.RLock()
    for name in ('archives','src','bin','obj','logs','assets'):
        (WORK/name).mkdir(parents=True,exist_ok=True)
    for name in ('bin','lib','include'):
        (PREFIX/name).mkdir(parents=True,exist_ok=True)
    for name in ('c','m','util','pthread','rt','dl','crypt'):
        library=PREFIX/f'lib/lib{name}.a'
        if not library.is_file():
            subprocess.run(['ar','rcs',library],check=True)
    chosen=args.names or list(packages)
    failed=0
    with ThreadPoolExecutor(max(1,(os.cpu_count() or 2)-1)) as pool:
        jobs={name:pool.submit(package,name,packages[name],sources,args.url) for name in chosen}
        for name,job in jobs.items():
            try:
                job.result()
            except Exception as error:
                print(f'{name}: {error}',file=sys.stderr)
                failed+=1
    if not args.names:
        for asset in (WORK/'assets').iterdir():
            if not any(asset.name in x.read_text() for x in (WORK/'obj').glob('*.record')):
                asset.unlink()
    records=[WORK/'obj'/f'{name}.record' for name in sorted(packages)]
    (WORK/'records').write_text(''.join(x.read_text() for x in records if x.is_file()))
    print(f'{len(chosen)-failed} packages built, {failed} failed')
    return failed!=0

if __name__=='__main__':
    raise SystemExit(main())
