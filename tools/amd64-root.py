"""Create the development root using the existing MINIX V3 installer format."""
from pathlib import Path
import gzip
import os
import re
import struct
import sys
from install import format_minix

dest, *apps = map(Path, sys.argv[1:])
root = Path('root')
files = {'/'+str(path.relative_to(root)): path.read_bytes() for path in sorted(root.rglob('*')) if path.is_file()}
files['/etc/version'] = files['/etc/version'].rstrip()+b' x86_64\n'
for app in apps:
    name = 'init' if app.stem=='supervisor' else app.stem
    files['/bin/'+name] = app.read_bytes()
base=Path('build/amd64')
for path in (base/'sysroot/include').rglob('*.h'):
    files['/usr/include/'+str(path.relative_to(base/'sysroot/include'))]=path.read_bytes()
for path in (base/'kcc-source/include').glob('*.h'):
    files['/usr/lib/kcc/include/'+path.name]=path.read_bytes()
for name in ('crt0.o','libc.a','libgcc.a'):
    files['/usr/lib/'+name]=(base/'sdk'/name).read_bytes()
files['/boot/kernel-amd64.elf']=Path('dist/kernel-amd64.elf').read_bytes()
for name in ('mbr.img','bios.img','efi.img'):
    files['/boot/'+name]=(base/name).read_bytes()
files['/boot/grubenv']=b'# GRUB Environment Block\ngfxpayload=auto\n'
for path in (base/'firmware').glob('*[!p]'):
    files['/usr/share/firmware/'+path.name]=path.read_bytes()
files['/usr/share/kcc/COPYING']=Path('ports/tinycc/COPYING').read_bytes()
for name,path in (('xii','LICENSE'),('picolibc','ports/picolibc/COPYING.picolibc'),('lwip','vendor/lwip/COPYING'),('oksh',base/'oksh/LEGAL'),('grub','ports/grub/COPYING')):
    files[f'/usr/share/{name}-license']=Path(path).read_bytes()
notices={}
for path in sorted(Path('vendor/openbsd').rglob('*.[ch]')):
    for notice in re.findall(r'/\*.*?\*/',path.read_text(errors='replace'),re.S):
        if 'Copyright' in notice:
            notices.setdefault(notice,path.name)
files['/usr/share/openbsd-license']='\n\n'.join(f'{name}:\n{notice}' for notice,name in notices.items()).encode()
packed = b''.join(struct.pack('<I64s',len(data),name.encode())+data for name,data in files.items())
temp = dest.with_suffix('.new')
with temp.open('w+b') as out:
    blocks = 32*1024-520
    out.truncate(32*1024*1024)
    format_minix(out,blocks,packed,4096,1<<21)
    out.seek(0)
    out.write(struct.pack('<16sII',b'XII-AMD64FS1',0,blocks*2))
    out.seek(0)
    used = len(out.read().rstrip(b'\0'))
os.replace(temp,dest)
dest.with_name('system.gz').write_bytes(gzip.compress(packed,mtime=0))
dest.with_name('live.minix').write_bytes(dest.read_bytes()[:used+4095&-4096])
