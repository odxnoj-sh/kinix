"""Boot from the ISO, checking the address and accounting reported by the guest."""
import json
import os
from pathlib import Path
import socket
import tempfile
import re
import selectors
import shutil
import subprocess
import time
import unicodedata

from guest import VERSION

def displayed(directory):
    with socket.socket(socket.AF_UNIX) as sock:
        sock.connect(str(directory/'qmp'))
        with sock.makefile('rwb',buffering=0) as stream:
            assert 'QMP' in json.loads(stream.readline())
            for req in ({'execute':'qmp_capabilities'},
                        {'execute':'screendump','arguments':{'filename':str(directory/'fb.ppm')}}):
                stream.write(json.dumps(req).encode()+b'\n')
                while True:
                    msg=json.loads(stream.readline())
                    if 'error' in msg: raise RuntimeError(msg)
                    if 'return' in msg: break
    fmt,dims,maxval,img=(directory/'fb.ppm').read_bytes().split(b'\n',3)
    w,h=map(int,dims.split())
    assert fmt==b'P6' and maxval==b'255' and w>=640 and h>=480
    glyphs=bytes.fromhex(Path('font/gallant.hex').read_text())
    def drawn(top):
        for i,c in enumerate('XII'):
            for y in range(22):
                at=((ord(c)-32)*22+y)*2;row=int.from_bytes(glyphs[at:at+2],'big')
                for x in range(12):
                    pixel=((top+y)*w+i*12+x)*3
                    if img[pixel:pixel+3]!=bytes([170 if row&(0x8000>>x) else 0])*3: return False
        return True
    return any(drawn(top) for top in range(0,h-21,22))

def boot(memory, cpu="qemu64", firmware=None, hardware=None, installed=None, disk_image=None, reboot=False):
    cmd = ["qemu-system-x86_64", "-accel", os.environ.get("MX_ACCEL", "tcg"), "-cpu", cpu, "-m", str(memory),
           "-display", "none",
           "-serial", "stdio", "-monitor", "none", "-nic", "none", "-no-reboot"]
    cmd += ["-object", f"memory-backend-ram,id=ram,size={memory}M,reserve=off",
            "-machine", "memory-backend=ram"]
    if installed:
        if disk_image:
            other=disk_image.with_name('other.img')
            other.touch(); os.truncate(other,16*1024*1024)
            cmd += ['-drive',f'if=none,id=other,file={other},format=raw','-device',('nvme,serial=other' if installed=='nvme' else 'ide-hd,bus=ide.0')+',drive=other']
        cmd += ['-M','q35','-drive',f"if=none,id=root,file={disk_image or 'dist/xii-amd64-dev.img'},format=raw,snapshot={'off' if disk_image else 'on'}",
                '-device',('nvme,serial=xii' if installed=='nvme' else 'ide-hd,bus=ide.1')+',drive=root,bootindex=1']
    else:
        cmd += ['-cdrom','dist/xii-amd64-dev.iso','-boot','d']
    if hardware:
        disk=hardware/'nvme.img'
        with disk.open('wb') as f: f.truncate(16*1024*1024)
        sata=hardware/'sata.img'
        with sata.open('wb') as f: f.truncate(16*1024*1024)
        subprocess.run(['/usr/sbin/sfdisk','--quiet',sata],input=b'label: gpt\nstart=2048,size=16384,type=linux\n',check=True)
        fs=hardware/'root.minix'
        with fs.open('wb') as f: f.truncate(8*1024*1024)
        subprocess.run(['/usr/sbin/mkfs.minix','-3',fs],stdout=subprocess.DEVNULL,check=True)
        with sata.open('r+b') as f:
            f.seek(2048*512)
            f.write(fs.read_bytes())
        shutil.copyfile(sata,disk)
        cmd += ['-M','q35','-smp','2','-device','qemu-xhci',
                '-drive',f'if=none,id=ns,file={disk},format=raw',
                '-device','nvme,drive=ns,serial=xii',
                '-drive',f'if=none,id=sata,file={sata},format=raw',
                '-device','ide-hd,bus=ide.1,drive=sata',
                '-qmp',f'unix:{hardware}/qmp,server=on,wait=off']
    if firmware:
        cmd += ["-drive", f"if=pflash,format=raw,readonly=on,file={firmware}"]
    with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as proc:
        output = b""
        checking=sent=False
        lines=b""
        deadline = time.monotonic() + float(os.environ.get('MX_BOOT_TIMEOUT','25'))
        try:
            with selectors.DefaultSelector() as sel:
                sel.register(proc.stdout, selectors.EVENT_READ)
                while time.monotonic() < deadline and sel.select(max(0, deadline-time.monotonic())):
                    chunk = os.read(proc.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    output += chunk.replace(b"\r", b"")
                    match = re.search(rb"XII amd64 PASS frame=([0-9a-f]{16}) pages=([0-9a-f]{16})\n", output)
                    if not checking and output.endswith(VERSION+b'# '):
                        proc.stdin.write(b'check\n'); proc.stdin.flush()
                        checking=True
                    if not sent and b'XII amd64 USER PASS\n' in output and output.endswith(b'# '):
                        if hardware:
                            tries=20
                            while not displayed(hardware):
                                tries-=1
                                assert tries,'no text on the display'
                                time.sleep(.1)
                        lines += (b"cd /tmp; rm -f demo64.o libdemo.a demo64; echo '#include <stdio.h>' > demo64.c\n"
                                         b"echo '#include <math.h>' >> demo64.c\n"
                                         b"echo 'static _Thread_local int x=6; static void __attribute__((constructor)) init(void){x++;}' >> demo64.c\n"
                                         b"echo 'int main(void){ volatile double d=0.5; printf(\"native=%d\\\\n\",x+(int)(sin(d)*100)); return 42; }' >> demo64.c\n"
                                         b"kcc -c demo64.c -o demo64.o; kcc --archive demo64.o -o libdemo.a; kcc --link libdemo.a -lm -o demo64; ./demo64; echo native-status=$?\n"
                                         b"echo 'enum kind{BIAS=37}; struct pair{int value;int *ptr;}; int global=3;' > full-lib.c\n"
                                         b"echo 'static const int table[]={1,2};' >> full-lib.c\n"
                                         b"echo 'static int recur(int n){return n?n+recur(n-1):0;}' >> full-lib.c\n"
                                         b"echo 'int bump(int n){return n+5;}' >> full-lib.c\n"
                                         b"echo 'int apply(int (*fn)(int),int n){return fn(n);}' >> full-lib.c\n"
                                         b"echo 'int calculate(int n){return BIAS+global+table[1]+n*n+recur(2);}' >> full-lib.c\n"
                                         b"echo 'struct pair{int value;int *ptr;};' > full-main.c\n"
                                         b"echo 'extern int calculate(int),apply(int (*)(int),int),bump(int);' >> full-main.c\n"
                                         b"echo 'int main(void){' >> full-main.c\n"
                                         b"echo 'int nums[2]={2,4};struct pair p={0,&nums[1]};' >> full-main.c\n"
                                         b"echo 'volatile double d=0.5;float f=2.0f;' >> full-main.c\n"
                                         b"echo 'return calculate(*p.ptr)==61&&apply(bump,37)==42&&(int)(d*4+f*20)==42?42:9;}' >> full-main.c\n"
                                         b"kcc -c full-lib.c -o full-lib.o; kcc -c full-main.c -o full-main.o; kcc --archive full-lib.o -o libfull.a; kcc --link full-main.o libfull.a -lm -o full-native; ./full-native; echo full-status=$?\n"
                                         b"echo 'int main(void){return @;}' > bad.c; kcc bad.c -o bad; echo diagnostic-status=$?\n")
                        if installed=='nvme' and reboot:
                            lines += (b"cd /tmp; echo 'int main(void){return 42;}' > demo.c\nkcc -c demo.c -o demo.o; echo compiler-status=$?\n")
                        if not reboot: lines += (b'echo durable > /home/probe; sync\n')
                        lines += (b'echo abc | grep abc | wc -l; seq 2 | tac; basename /tmp/file\n')
                        lines += (b'cat /home/probe\nfetch\nps\nkcc --help; echo help-status=$?\nuname -m\necho native-pipe | cat\nmissing-command; echo $?\n')
                        sent=True
                        lines=lines.splitlines(True)
                    if sent and lines and output.endswith(b'# '):
                        proc.stdin.write(lines.pop(0)); proc.stdin.flush()
                    if match and sent and b'missing-command: not found\n127\n# ' in output:
                        fetch = output.split(b'\n# fetch\n',1)[1].split(b'\n# ps\n',1)[0].splitlines()
                        logo = Path('root/usr/share/misc/mascot-default').read_bytes().splitlines()













                        def cells(text):
                            return sum(2 if unicodedata.east_asian_width(c) in 'WF' else 0 if unicodedata.combining(c) else 1 for c in text)
                        logo_text = [line.decode('utf-8') for line in logo]
                        width = max(map(cells,logo_text))
                        label_col = 1 + width + 3
                        labels = [b'os:',b'kernel:',b'arch:',b'cpu:',b'uptime:',b'memory:',b'shell:',b'procs:']
                        assert len(fetch) > 8, fetch
                        assert fetch[0][:label_col]==b' '*label_col and fetch[0][label_col:label_col+1] not in (b'',b' '), fetch[0]
                        for row_idx,label in enumerate(labels,1):
                            row = fetch[row_idx]
                            start = row.index(label)
                            assert cells(row[:start].decode('utf-8'))==label_col, row
                            assert row[start+len(label):start+8]==b' '*(8-len(label)), row
                            assert row[start+8:start+9] not in (b'',b' '), row
                        for row_idx,(line,text) in enumerate(zip(logo,logo_text),2):
                            row = fetch[row_idx]
                            label = labels[row_idx-1]
                            assert row[:len(line)+1]==b' '+line, row
                            assert row[len(line)+1:row.index(label)]==b' '*(label_col-1-cells(text)), row
                        for row in fetch[2+len(logo):9]:
                            assert row[:label_col]==b' '*label_col, row
                        processes = output.split(b'PID COMMAND\n',1)[1].split(b'\n# ',1)[0]
                        assert re.search(rb'^1 init$',processes,re.M)
                        assert re.search(rb'^\d+ /bin/sh$',processes,re.M)
                        assert re.search(rb'^\d+ ps$',processes,re.M)
                        assert b'usage: kcc source.c [-o output]\n' in output
                        assert b'\nhelp-status=0\n' in output
                        assert b'cat /home/probe\ndurable\n# ' in output, output[-1024:]
                        assert b'1\n2\n1\nfile\n# ' in output, output[-1800:]
                        assert b'uname -m\nx86_64\n# ' in output
                        assert b'echo native-pipe | cat\nnative-pipe\n# ' in output
                        assert VERSION.strip()+b' x86_64' in output
                        assert b"ELF64 libc PASS\n" in output and b"ELF64 preemption fork wait PASS\n" in output
                        assert b"ELF64 ATOP PASS\n" in output
                        assert b"ELF64 timestamps PASS\n" in output
                        assert b"ELF64 ownership PASS\n" in output
                        assert b"ELF64 permissions PASS\n" in output
                        assert b"ELF64 credentials PASS\n" in output
                        assert b"ELF64 permission identities PASS\n" in output
                        assert b"ELF64 access real/effective PASS\n" in output
                        assert b"ELF64 permission ownership PASS\n" in output
                        assert b"ELF64 sticky directories PASS\n" in output
                        assert b"ELF64 rename compatibility/cycles PASS\n" in output
                        assert b"ELF64 process slot reuse PASS\n" in output
                        assert b"ELF64 memory NX PASS\n" in output
                        assert b"ELF64 SA_RESTART PASS\n" in output
                        assert b"ELF64 EINTR PASS\n" in output
                        assert b"ELF64 poll EINTR PASS\n" in output
                        assert b"ELF64 sleep EINTR PASS\n" in output
                        assert re.search(rb"exception vector=0+e .*error=0+5 cr2=0+100000", output)
                        frame, pages = (int(x, 16) for x in match.groups())
                        assert frame % 4096 == 0
                        assert memory < 4096 or frame >= 2**32
                        assert memory*256*0.85 - 8192 < pages <= memory*256
                        assert b'native=54\nnative-status=42\n' in output, output[-2500:]
                        assert b'full-status=42\n' in output, output[-2500:]
                        assert b'diagnostic-status=1\n' in output and b'error:' in output, output[-2500:]
                        if installed=='nvme' and reboot: assert b'compiler-status=0\n# ' in output
                        if installed:
                            assert b'ELF64 disk root PASS' in output and b'GPT MINIX V3 root lba=' in output
                            assert re.search(rb'arch:\s+x86_64',output)
                        if hardware:
                            assert b'ACPI CPUs=0000000000000002 IOAPICs=0000000000000001' in output
                            for cls in (0x010601,0x010802,0x0c0330):
                                assert f'PCI class={cls:016x}'.encode() in output
                            assert output.count(b"GPT MINIX V3 root lba=0000000000000800")==2, output[-1024:]
                        print(f"PASS {memory} MiB {cpu} {'UEFI' if firmware else 'BIOS'} {installed or 'ISO'} frame={frame:#x}")
                        return
                    if b"XII amd64 FAIL" in output:
                        break
            raise RuntimeError(output[-1024:].decode(errors="replace") or "no boot marker")
        finally:
            proc.kill()

if __name__ == "__main__":
    for mib in (256, 1024, 4096, 8192, 16384, 32768, 65536):
        boot(mib)
    with tempfile.TemporaryDirectory() as tmp:
        boot(4096, "max", os.environ.get("OVMF_CODE", "/usr/share/OVMF/OVMF_CODE_4M.fd"),Path(tmp))
    with tempfile.TemporaryDirectory() as tmp:
        disk=Path(tmp)/'installed.img'
        for controller,firmware in [('ahci',None),('nvme',os.environ.get('OVMF_CODE','/usr/share/OVMF/OVMF_CODE_4M.fd'))]:
            shutil.copyfile('dist/xii-amd64-dev.img',disk)
            for reboot in (False,True): boot(256,'max',firmware,installed=controller,disk_image=disk,reboot=reboot)
