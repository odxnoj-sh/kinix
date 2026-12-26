"""Build deterministic XII packages and sign static repository indexes."""
import argparse
import hashlib
import io
import os
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
import zlib

def digest(data):
    return hashlib.sha256(data).hexdigest()

def build(args):
    data=args.binary.read_bytes()
    if args.data:
        arch,default_abi='any',0
    elif len(data)>=64 and data[:7]==b'\x7fELF\2\1\1' and data[7:9]==bytes((255,2)) and data[16:20]==bytes((2,0,62,0)):
        arch,default_abi='x86_64',2
    else:
        raise ValueError('not an XII program')
    if args.abi is None:
        args.abi=default_abi
    if not re.fullmatch('[a-z][a-z0-9-]{0,23}',args.name):raise ValueError('invalid name')
    fields=[args.name,args.version,str(args.revision),arch,str(args.abi),args.deps,args.license,args.description]
    if any(not x or not x.isascii() or not x.isprintable() or '|' in x for x in fields):raise ValueError('invalid metadata')
    if not re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+',args.version) or any(int(v)>2147483647 for v in args.version.split('.')):
        raise ValueError('expected three numeric version components')
    if not (0<=args.revision<=2147483647 and 0<=args.abi<=2147483647):raise ValueError('invalid revision or ABI')
    if not args.url.startswith('https://') or any(ord(c)<=32 or ord(c)>=127 or c=='|' for c in args.url):
        raise ValueError('invalid HTTPS asset directory')
    if len(data)>(33554432 if args.data else 16777216):raise ValueError('payload exceeds client limit')
    meta='|'.join(fields)
    payload=('usr/local/share/' if args.data else 'usr/local/bin/')+args.name
    stream=io.BytesIO()
    with tarfile.open(fileobj=stream,mode='w',format=tarfile.USTAR_FORMAT) as tar:
        for name,content in [('META',(meta+'\n').encode()),('LICENSE',args.notice.read_bytes()),('MANIFEST',(digest(data)+' '+payload+'\n').encode()),(payload,data)]:
            entry=tarfile.TarInfo(name);entry.size=len(content);entry.mode=0o755 if name==payload and not args.data else 0o644
            tar.addfile(entry,io.BytesIO(content))
    package=zlib.compress(stream.getvalue(),9);asset=digest(package)+'.cpkg'
    record='|'.join([meta,str(len(package)),digest(package),digest(data),args.url.rstrip('/')+'/'+asset])
    if len(record)>511 or len(stream.getvalue())>33554432 or len(package)>16777216:raise ValueError('package exceeds protocol limits')
    dest=args.output/asset
    try:
        with dest.open('xb') as out:out.write(package)
    except FileExistsError:
        if dest.read_bytes()!=package:raise ValueError('conflicting immutable asset')
    print(record)

def main():
    parser=argparse.ArgumentParser();sub=parser.add_subparsers(dest='cmd',required=True)
    b=sub.add_parser('build')
    for name in ('name','version','license','description','url'):b.add_argument('--'+name,required=True)
    for name in ('binary','notice','output'):b.add_argument('--'+name,type=Path,required=True)
    b.add_argument('--abi',type=int);b.add_argument('--revision',type=int,default=1);b.add_argument('--deps',default='-');b.add_argument('--data',action='store_true')
    s=sub.add_parser('sign');s.add_argument('repository');s.add_argument('sequence',type=int);s.add_argument('records',type=Path);s.add_argument('key',type=Path);s.add_argument('output',type=Path)
    args=parser.parse_args()
    if args.cmd=='build':return build(args)
    if not re.fullmatch('[a-z][a-z0-9-]{0,23}',args.repository) or not 0<=args.sequence<=2147483647:raise ValueError('invalid repository or sequence')
    if args.output.resolve() in (args.key.resolve(),args.records.resolve()):raise ValueError('output aliases input')
    lines=sorted(args.records.read_text().splitlines())
    if any(len(line)>511 for line in lines):raise ValueError('catalog exceeds client limits')
    body=('CPKG1|'+args.repository+'|'+str(args.sequence)+'\n'+''.join(line+'\n' for line in lines)).encode()
    if len(body)+256>=262144:raise ValueError('signed index exceeds client limit')
    public=subprocess.run(['openssl','pkey','-in',str(args.key),'-pubout'],capture_output=True,check=True).stdout
    details=subprocess.run(['openssl','rsa','-pubin','-text','-noout'],input=public,capture_output=True,check=True).stdout
    if b'Public-Key: (2048 bit)' not in details or b'Exponent: 65537 (0x10001)' not in details:
        raise ValueError('expected RSA-2048 with exponent 65537')
    sig=subprocess.run(['openssl','dgst','-sha256','-sign',str(args.key)],input=body,capture_output=True,check=True).stdout
    if len(sig)!=256:raise ValueError('expected RSA-2048')
    fd,name=tempfile.mkstemp(dir=args.output.parent)
    path=Path(name)
    try:
        with os.fdopen(fd,'wb') as out:
            out.write(sig+body)
            os.fchmod(out.fileno(),0o644)
        path.replace(args.output)
    finally:
        path.unlink(missing_ok=True)

if __name__=='__main__':main()
