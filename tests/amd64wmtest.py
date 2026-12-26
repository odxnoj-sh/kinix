import json,os,select,socket,struct,subprocess,time,zlib
from pathlib import Path
from guest import VERSION
from wmtest import Driver,graphical
class AMD64Guest:
    machine=[]
    def __init__(self,temp,ram=16,disk=None,network=False,cpu='qemu64',timeout=20,lanfd=None,diskboot=False):
        self.qpath=Path(temp)/'qmp'
        self.first_prompt=True
        self.timeout=timeout
        self.p=subprocess.Popen(['qemu-system-x86_64','-accel','tcg','-cpu','qemu64','-m','2048','-display','none','-monitor','none','-serial','stdio','-no-reboot','-object','memory-backend-ram,id=ram,size=2048M,reserve=off','-machine','memory-backend=ram',*self.machine,'-cdrom',str(Path('dist/xii-amd64-dev.iso').resolve()),'-boot','d','-qmp',f'unix:{self.qpath},server=on,wait=off']+(['-nic','none'] if not network else ['-netdev','user,id=lan','-device','rtl8139,netdev=lan,id=ether0']),stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL)
        self.sock=socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:self.sock.connect(str(self.qpath));break
            except (FileNotFoundError,ConnectionRefusedError):time.sleep(.02)
        self.q=self.sock.makefile('rwb',buffering=0)
        self.q.readline()
        self.qmp('qmp_capabilities')
    def qmp(self,cmd,args=None):
        req={'execute':cmd}
        if args:req['arguments']=args
        self.q.write(json.dumps(req).encode()+b'\n')
        while True:
            msg=json.loads(self.q.readline())
            if 'error' in msg:raise RuntimeError(msg)
            if 'return' in msg:return msg['return']
    def prompt(self):
        out=b'';limit=time.monotonic()+self.timeout
        while not out.endswith(b'# '):
            remain=limit-time.monotonic()
            if remain<=0 or not select.select([self.p.stdout],[],[],remain)[0]:raise RuntimeError('prompt timeout '+repr(out[-300:]))
            data=os.read(self.p.stdout.fileno(),8192)
            if not data:raise RuntimeError('guest stopped '+repr(out[-300:]))
            out+=data
        text=out[:-2].replace(b'\r',b'').decode('utf-8','surrogateescape')
        if self.first_prompt:
            self.first_prompt=False
            if VERSION.strip() not in out:
                raise AssertionError(f'boot greeting missing: {text!r}')
            return ''
        return text
    def cmd(self,line):
        self.p.stdin.write(line.encode()+b'\n');self.p.stdin.flush()
        out=self.prompt()
        if not out.startswith(line+'\n'):raise AssertionError(repr(out[:200]))
        return out[len(line)+1:]
    def __enter__(self):return self
    def __exit__(self,*exc):
        self.p.terminate()
        try:self.p.wait(timeout=2)
        except subprocess.TimeoutExpired:self.p.kill();self.p.wait()
        self.q.close();self.sock.close()

def native(Guest,tmp,save=None):
    with Guest(tmp) as vm:
        vm.prompt()
        vm.p.stdin.write(b'wm --defaults\n');vm.p.stdin.flush();time.sleep(2)
        d=Driver(vm,save)
        p=Path(tmp)/'native.ppm'
        vm.qmp('screendump',{'filename':str(p)})
        d.limit=list(map(int,p.read_bytes().split(b'\n',2)[1].split()))
        w,h,img=d.shot()
        assert img[-3:]==b'\xff'*3 and w>=1024,(w,h)
        d.capture('wm-amd64-native')
        d.sendkey('meta_l-shift-q');time.sleep(1.2)
        vm.prompt()
        print(f'AMD64 WM: native {w}x{h} mode PASS')
if __name__=='__main__':
    import tempfile
    from concurrent.futures import ThreadPoolExecutor
    with tempfile.TemporaryDirectory() as a,tempfile.TemporaryDirectory() as b,ThreadPoolExecutor(2) as pool:
        runs=[pool.submit(native,AMD64Guest,str(Path(a).resolve()),'dist/screenshots'),pool.submit(graphical,AMD64Guest,str(Path(b).resolve()),32)]
        for run in runs:run.result()
