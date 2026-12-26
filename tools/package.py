import gzip,io,os,tarfile
from pathlib import Path
private={'root/usr/share/fonts/terminal.mxf','root/usr/share/fonts/fixedsys.mxf','root/usr/share/custom-wallpaper.ppm','root/usr/share/rice-wallpaper.ppm','root/usr/share/misc/mascot'}
files=[Path(name) for name in ('Makefile','.gitignore','LICENSE','README.md','ROADMAP.md','abi.h','calls.h','netabi.h')]
for tree in ('kernel','user','libc','port','ports','vendor','font','tools','tests','root','screenshots'):
    files.extend(p for p in Path(tree).rglob('*') if p.is_file() and not p.is_symlink() and '__pycache__' not in p.parts and p.as_posix() not in private)
dest=Path('dist/xii-source.tar.gz')
with dest.with_suffix('.tmp').open('wb') as raw,gzip.GzipFile(fileobj=raw,mode='wb',filename='',mtime=0) as gz,tarfile.open(fileobj=gz,mode='w|') as tar:
    for p in sorted(files):
        data=p.read_bytes()
        info=tarfile.TarInfo('xii/'+p.as_posix())
        info.size=len(data);info.mode=0o755 if p.stat().st_mode & 0o111 else 0o644
        tar.addfile(info,io.BytesIO(data))
os.replace(dest.with_suffix('.tmp'),dest)
