#!/usr/bin/env python3
"""Host test for the img2ppm PNG/PNM decoder, compared against Pillow."""
import struct, subprocess, tempfile, zlib
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent

HOST = r'''
#include <sys/syscall.h>
#include "user/u.h"
long syscall(long,...);
long sys(int n,syscall_arg a,syscall_arg b,syscall_arg c){
 if(n==OPEN)return syscall(SYS_open,a,(b&3)|(b&CREATE?0100:0)|(b&TRUNC?01000:0),0644);
 return syscall(n==READ?SYS_read:n==WRITE?SYS_write:n==CLOSE?SYS_close:n==UNLINK?SYS_unlink:-1,a,b,c);
}
'''

def png_chunk(tag, data):
    return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)

def write_interlaced(path, w, h, rgb):
    raw = bytearray()
    passes = [(0,0,8,8),(4,0,8,8),(0,4,4,8),(2,0,4,4),(0,2,2,4),(1,0,2,2),(0,1,1,2)]
    for x0, y0, dx, dy in passes:
        pw = (w - x0 + dx - 1)//dx
        ph = (h - y0 + dy - 1)//dy
        if pw <= 0 or ph <= 0:
            continue
        for y in range(y0, h, dy):
            raw.append(0)
            for x in range(x0, w, dx):
                raw.extend(rgb[(y*w + x)*3:(y*w + x)*3 + 3])
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 1)
    Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + png_chunk(b'IHDR', ihdr) + png_chunk(b'IDAT', zlib.compress(bytes(raw))) + png_chunk(b'IEND', b''))

def read_ppm(path):
    data = Path(path).read_bytes()
    parts = data.split(b'\n', 3)
    assert parts[0] == b'P6', parts[0]
    w, h = map(int, parts[1].split())
    assert parts[2] == b'255'
    return w, h, parts[3]

def main():
    from PIL import Image
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        (tmp / 'host.c').write_text(HOST)
        exe = tmp / 'img2ppmtest'
        subprocess.run(['gcc', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-builtin', '-I' + str(ROOT / 'tests/host'), '-I' + str(ROOT),
                        str(tmp / 'host.c'), str(ROOT / 'user/img2ppm.c'), str(ROOT / 'user/rt.c'), '-o', str(exe)], check=True)
        base = Image.new('RGB', (13, 7))
        for y in range(7):
            for x in range(13):
                base.putpixel((x, y), ((x * 19) % 256, (y * 37) % 256, (x * y * 11) % 256))
        cases = {
            'rgb8': base,
            'rgba8': base.convert('RGBA'),
            'gray8': base.convert('L'),
            'la8': base.convert('LA'),
            'pal8': base.convert('P', palette=Image.Palette.ADAPTIVE),
            'bilevel': base.convert('1'),
        }
        for name, im in cases.items():
            src = tmp / (name + '.png')
            im.save(src)
            want = im.convert('RGB')
            out = tmp / (name + '.ppm')
            subprocess.run([str(exe), '-s', '13x7', str(src), str(out)], check=True)
            w, h, data = read_ppm(out)
            assert (w, h) == (13, 7), (name, w, h)
            assert data == want.tobytes(), name
            print(name, 'PASS')
        rgb = base.tobytes()
        inter = tmp / 'inter.png'
        write_interlaced(inter, 13, 7, rgb)
        out = tmp / 'inter.ppm'
        subprocess.run([str(exe), '-s', '13x7', str(inter), str(out)], check=True)
        w, h, data = read_ppm(out)
        assert data == rgb, 'interlaced'
        print('interlaced PASS')
        ppm = tmp / 'in.ppm'
        ppm.write_bytes(b'P6\n2 2\n255\n' + bytes(range(12)))
        out = tmp / 'out.ppm'
        subprocess.run([str(exe), '-s', '2x2', str(ppm), str(out)], check=True)
        w, h, data = read_ppm(out)
        assert (w, h) == (2, 2) and data == bytes(range(12)), 'ppm passthrough'
        print('ppm passthrough PASS')
        out = tmp / 'ascii_out.ppm'
        subprocess.run([str(exe), '-a', '-s', '2x2', str(ppm), str(out)], check=True)
        assert out.read_text() == 'P3\n2 2\n255\n0 1 2 3 4 5\n6 7 8 9 10 11\n', out.read_text()
        print('ascii output PASS')
        r = subprocess.run([str(exe), str(ppm)], capture_output=True)
        assert r.returncode == 2 and b'same file' in r.stderr, r.stderr
        print('same file rejected PASS')
        p3 = tmp / 'in.ppm3'
        p3.write_text('P3\n# comment\n2 1\n255\n255 0 0  0 255 0\n')
        out = tmp / 'out3.ppm'
        subprocess.run([str(exe), '-s', '2x1', str(p3), str(out)], check=True)
        w, h, data = read_ppm(out)
        assert data == bytes((255, 0, 0, 0, 255, 0)), data
        print('ascii ppm PASS')
        out = tmp / 'scaled.ppm'
        subprocess.run([str(exe), str(tmp / 'rgb8.png'), str(out)], check=True)
        w, h, data = read_ppm(out)
        assert (w, h) == (13, 7) and len(data) == 13 * 7 * 3
        print('default fit PASS')
        def jpeg_case(name, im, size, sub=None, tol=(2, 10)):
            src = tmp / (name + '.jpg')
            if sub is None:
                im.save(src, quality=92)
            else:
                im.save(src, quality=92, subsampling=sub)
            want = Image.open(src).convert('RGB')
            out = tmp / (name + '.ppm')
            subprocess.run([str(exe), '-s', size, str(src), str(out)], check=True)
            w, h, data = read_ppm(out)
            assert (w, h) == want.size, (name, w, h, want.size)
            ref = want.tobytes()
            diffs = [abs(a - b) for a, b in zip(data, ref)]
            mean = sum(diffs) / len(diffs)
            assert mean < tol[0] and max(diffs) < tol[1], (name, mean, max(diffs))
            print(f'{name} jpeg PASS (mean {mean:.2f}, max {max(diffs)})')
        jpeg_case('j444', base, '13x7', 0)
        jpeg_case('j422', base, '13x7', 1, (12, 60))
        jpeg_case('j420', base, '13x7', 2, (12, 60))
        jpeg_case('jgray', base.convert('L'), '13x7', tol=(1, 3))
        jpeg_case('jodd', base.resize((37, 23)), '37x23', 0)
        photo = Image.effect_noise((143, 77), 60).convert('RGB').resize((286, 154), Image.Resampling.BICUBIC)
        for name, im, sub, tol in (('p444', base.resize((61, 45)), 0, (2, 10)), ('p420', base.resize((61, 45)), 2, (12, 80)), ('pgray', photo.convert('L'), None, (2, 10)), ('pphoto', photo, 0, (2, 10))):
            src = tmp / (name + '.jpg')
            im.save(src, quality=90, progressive=True, **({} if sub is None else {'subsampling': sub}))
            assert b'\xff\xc2' in src.read_bytes()
            out = tmp / (name + '.ppm')
            subprocess.run([str(exe), str(src), str(out)], check=True)
            w, h, data = read_ppm(out)
            ref = Image.open(src).convert('RGB').tobytes()
            diffs = [abs(a - b) for a, b in zip(data, ref)]
            assert (w, h) == im.size and sum(diffs) / len(diffs) < tol[0] and max(diffs) < tol[1], (name, w, h, max(diffs))
        whole = (tmp / 'p420.jpg').read_bytes()
        for i in range(400):
            broken = bytearray(whole[:len(whole) if i & 1 else i * 37 % len(whole)])
            if i & 1:
                broken[i * 7919 % len(broken)] ^= 1 << i % 8
                broken[i * 31 % len(broken)] ^= 1 << i % 7
            (tmp / 'broken.jpg').write_bytes(broken)
            r = subprocess.run([str(exe), '-m', '64x64', str(tmp / 'broken.jpg'), str(tmp / 'x.ppm')], capture_output=True)
            assert r.returncode in (0, 1), (i, r)
        print('progressive and damaged jpeg PASS')
        big = tmp / 'big.png'
        Image.linear_gradient('L').resize((5000, 1200)).convert('RGB').save(big)
        for option, size, want in ((None, None, (5000, 1200)), ('-m', '1000x1000', (1000, 240)), ('-c', '1000x600', (2500, 600)), ('-m', '9000x9000', (5000, 1200)), ('-s', '33x700', (33, 700))):
            r = subprocess.run([str(exe)] + ([option, size] if option else []) + [str(big), '-'], check=True, capture_output=True)
            head, dims, depth, data = r.stdout.split(b'\n', 3)
            assert (head, dims, depth, len(data)) == (b'P6', b'%d %d' % want, b'255', want[0] * want[1] * 3), (option, dims)
        print('large pictures, shrinking and standard output PASS')
        wide = Image.effect_noise((90, 61), 90).convert('RGB').quantize(200)
        gif = tmp / 'case.gif'
        def gif_case(name, want):
            out = tmp / 'gif.ppm'
            subprocess.run([str(exe), '-s', '%dx%d' % want.size, str(gif), str(out)], check=True)
            assert read_ppm(out)[2] == want.tobytes(), name
            print(name, 'gif PASS')
        for name, im, kw in (('plain', wide, {'interlace': 0}), ('interlaced', wide, {'interlace': 1}), ('small', base.quantize(2), {}), ('bilevel', base.convert('1'), {})):
            im.save(gif, **kw)
            gif_case(name, Image.open(gif).convert('RGB'))
        wide.save(gif, save_all=True, append_images=[wide.rotate(180)], duration=50, loop=0)
        gif_case('animated', Image.open(gif).convert('RGB'))
        wide.save(gif, transparency=7)
        clear = Image.new('RGB', wide.size, 'white')
        clear.paste(wide.convert('RGB'), mask=wide.point(lambda v: 0 if v == 7 else 255, 'L'))
        gif_case('transparent', clear)
        whole = bytearray(gif.read_bytes())
        for i in range(400):
            broken = bytearray(whole[:len(whole) if i & 1 else i * 37 % len(whole)])
            if i & 1:
                broken[i * 7919 % len(broken)] ^= 1 << i % 8
                broken[i * 31 % 40] ^= 1 << i % 7
            (tmp / 'broken.gif').write_bytes(broken)
            r = subprocess.run([str(exe), str(tmp / 'broken.gif'), str(tmp / 'x.ppm')], capture_output=True)
            assert r.returncode in (0, 1), (i, r)
        print('damaged gif PASS')
        bad = tmp / 'bad.png'
        bad.write_bytes(b'\x89PNG\r\n\x1a\n' + b'garbage')
        r = subprocess.run([str(exe), str(bad), str(tmp / 'x.ppm')], capture_output=True)
        assert r.returncode == 1
        print('corrupt input rejected PASS')
    print('img2ppm: PNG color types, interlace, PNM input, scaling and corrupt input PASS')

if __name__ == '__main__':
    main()
