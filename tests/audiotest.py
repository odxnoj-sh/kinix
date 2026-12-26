#!/usr/bin/env python3
"""Play WAV files in the guest and check what QEMU's sound card receives."""
import array,http.server,math,os,select,shutil,socket,struct,subprocess,tempfile,threading,time
from pathlib import Path

ROOT=Path(__file__).resolve().parent.parent

def wav(rate,channels,bits,seconds,tones):
    frames=bytearray()
    for i in range(int(rate*seconds)):
        for tone in tones[:channels]:
            v=math.sin(2*math.pi*tone*i/rate)*.5
            frames+=bytes([int(v*127)+128]) if bits==8 else int(v*(2**(bits-1)-1)).to_bytes(bits//8,'little',signed=True)
    size=channels*bits//8
    return (b'RIFF'+struct.pack('<I',36+len(frames))+b'WAVEfmt '+struct.pack('<IHHIIHH',16,1,channels,rate,rate*size,size,bits)
            +b'data'+struct.pack('<I',len(frames))+frames)

FILES={'cd.wav':wav(44100,2,16,2,(440,880)),'phone.wav':wav(8000,1,8,1,(500,)),'studio.wav':wav(96000,2,24,1,(1000,250)),
       'bad.wav':b'RIFF\0\0\0\0WAVEjunk'}

CODED={'song.mp3':(44100,'libmp3lame'),'song.ogg':(48000,'libvorbis'),'song.flac':(32000,'flac')} if shutil.which('ffmpeg') else {}
for name,(rate,codec) in CODED.items():
    FILES[name]=subprocess.run(['ffmpeg','-v','error','-i','-','-c:a',codec,'-f',name.split('.')[1],'-'],input=wav(rate,2,16,1,(600,300)),
                               capture_output=True,check=True).stdout
if not CODED:print('ffmpeg not found: MP3, Ogg and FLAC not tested')

class Server(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body=FILES[self.path[1:]]
        self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
    def log_message(self,*args):pass

def tone(samples,rate):
    crossings=[i for i in range(1,len(samples)) if samples[i-1]<0<=samples[i]]
    return (len(crossings)-1)*rate/(crossings[-1]-crossings[0])

def sounds(path,rate):
    data=path.read_bytes();data=data[data.index(b'data')+8:]
    pcm=array.array('h',data[:len(data)//4*4]);left,right=pcm[::2],pcm[1::2]
    loud=[i for i in range(len(left)) if abs(left[i])>600]
    parts=[];start=last=loud[0]
    for i in loud:
        if i-last>rate//100:parts.append((start,last));start=i
        last=i
    return [(left[a:b],right[a:b]) for a,b in parts+[(start,last)]]

def check(port,accel):
    with tempfile.TemporaryDirectory() as temp:
        record=Path(temp)/'out.wav'
        vm=subprocess.Popen(['qemu-system-x86_64','-accel',accel,'-cpu','max','-m','256M','-display','none','-monitor','none','-serial','stdio','-no-reboot',
            '-cdrom',str(ROOT/'dist/xii-amd64-dev.iso'),'-boot','d','-nic','user,model=e1000','-audiodev',f'wav,id=a,path={record},out.frequency=48000',
            '-device','intel-hda','-device','hda-output,audiodev=a'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL)
        def prompt(timeout=60):
            out=b'';limit=time.monotonic()+timeout
            while not out.endswith(b'# '):
                if not select.select([vm.stdout],[],[],max(0,limit-time.monotonic()))[0]:raise RuntimeError(f'timeout {out[-300:]}')
                data=os.read(vm.stdout.fileno(),4096)
                if not data:raise RuntimeError(f'stopped {out[-300:]}')
                out+=data
            return out.replace(b'\r',b'').decode('utf-8','replace')
        def cmd(line):
            vm.stdin.write(line.encode()+b'\n');vm.stdin.flush();return prompt()
        try:
            prompt();assert 'audio hda' in cmd('cat /kern/devices')
            assert 'audio' in cmd('ls /dev')
            cmd('dhclient')
            for file in FILES:cmd(f'httpget http://10.0.2.2:{port}/{file} >/tmp/{file}')
            begin=time.monotonic();out=cmd('play /tmp/cd.wav');spent=time.monotonic()-begin
            assert out.count('\n')==1 and 1.4<spent<2.6,(out,spent)
            time.sleep(.8);cmd('play -v 50 /tmp/phone.wav');time.sleep(.8);cmd('cat /tmp/studio.wav | play -');time.sleep(.8)
            assert 'not a sound file' in cmd('play /etc/passwd') and 'no sound data' in cmd('play /tmp/bad.wav')
            for file in CODED:out=cmd(f'play /tmp/{file}');assert out.count('\n')==1,out;time.sleep(.8)
            cmd('echo "sleep 1; play /tmp/cd.wav" >/tmp/late');out=cmd('sleep 2 >/dev/audio | sh /tmp/late');assert 'busy' in out,out
        finally:
            vm.terminate();vm.wait()
        parts=sounds(record,48000)
        assert len(parts)==3+len(CODED),[len(a) for a,b in parts]
        for (left,right),file in zip(parts[3:],CODED):
            assert abs(tone(left,48000)-600)<2 and abs(tone(right,48000)-300)<2,file
            assert abs(len(left)/48000-1)<.06 and abs(max(left)/32768-.5)<.06,(file,len(left),max(left))
        for (left,right),want,seconds,peak in zip(parts,((440,880),(500,500),(1000,250)),(2,1,1),(.5,.25,.5)):
            got=tone(left,48000),tone(right,48000)
            assert abs(got[0]-want[0])<2 and abs(got[1]-want[1])<2,(got,want)
            assert abs(len(left)/48000-seconds)<.02,len(left)/48000
            assert abs(max(left)/32768-peak)<.03,max(left)
    print('audio PASS')

def record(accel):
    with tempfile.TemporaryDirectory() as temp:
        host=socket.create_server(('127.0.0.1',0))
        (Path(temp)/'in.raw').write_bytes(wav(48000,2,16,40,(700,350))[44:])
        vm=subprocess.Popen(['qemu-system-x86_64','-accel',accel,'-cpu','max','-m','256M','-display','none','-monitor','none','-serial','stdio','-no-reboot',
            '-cdrom',str(ROOT/'dist/xii-amd64-dev.iso'),'-boot','d','-nic','user,model=e1000','-audiodev','sdl,id=a,in.frequency=48000',
            '-device','intel-hda','-device','hda-duplex,audiodev=a'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,
            env=dict(os.environ,SDL_VIDEODRIVER='dummy',SDL_AUDIODRIVER='disk',SDL_DISKAUDIOFILE='/dev/null',SDL_DISKAUDIOFILEIN=f'{temp}/in.raw'))
        def until(end,limit=60):
            out=b'';stop=time.monotonic()+limit
            while not out.endswith(end):
                if not select.select([vm.stdout],[],[],max(0,stop-time.monotonic()))[0]:raise RuntimeError(f'timeout {out[-300:]}')
                data=os.read(vm.stdout.fileno(),4096)
                if not data:raise RuntimeError(f'stopped {out[-300:]}')
                out+=data
            return out
        try:
            until(b'# ')
            vm.stdin.write(f'dhclient; record -t 2 /tmp/a.wav && nc 10.0.2.2 {host.getsockname()[1]} </tmp/a.wav\n'.encode());vm.stdin.flush()
            host.settimeout(60);link=host.accept()[0];data=b''
            while len(data)<44+48000*8:
                part=link.recv(1<<16)
                if not part:break
                data+=part
        finally:
            vm.terminate();vm.wait()
        assert data[:44]==wav(48000,2,16,2,(700,350))[:44],data[:44]
        pcm=array.array('h',data[44:]);left,right=pcm[::2],pcm[1::2]
        assert abs(tone(left,48000)-700)<2 and abs(tone(right,48000)-350)<2,(tone(left,48000),tone(right,48000))
        assert len(left)==96000 and abs(max(left)/32768-.5)<.03,(len(left),max(left))
        breaks=[i for i in range(2,len(left)) if abs(left[i]-2*left[i-1]+left[i-2])>400]
        assert not breaks,breaks[:10]
    print('recording PASS')

def main():
    accel=os.environ.get('MX_ACCEL','kvm' if os.access('/dev/kvm',os.W_OK) else 'tcg')
    server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Server)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    check(server.server_port,accel)
    if 'sdl' not in subprocess.run(['qemu-system-x86_64','-audiodev','help'],capture_output=True,text=True).stdout:print('QEMU has no SDL audio: recording not tested');return
    record(accel)
if __name__=='__main__':main()
