import struct, time, zlib
from pathlib import Path

BLACK = bytes((0, 0, 0))
WHITE = bytes((255, 255, 255))

class Driver:
    def __init__(self, vm, save=None):
        self.vm = vm; self.save = save; self.pos = [320, 240]; self.limit = [640, 480]; self.row = 20
    def events(self, items):
        self.vm.qmp('input-send-event', {'events': items}); time.sleep(.06)
    def btn(self, which, down):
        self.events([{'type': 'btn', 'data': {'button': which, 'down': down}}])
    def move(self, dx, dy):
        items = []
        if dx: items.append({'type': 'rel', 'data': {'axis': 'x', 'value': max(-90, min(90, dx))}})
        if dy: items.append({'type': 'rel', 'data': {'axis': 'y', 'value': max(-90, min(90, dy))}})
        if items: self.events(items)
    def moveto(self, x, y):
        x = max(0, min(self.limit[0] - 1, x)); y = max(0, min(self.limit[1] - 1, y))
        while self.pos[0] != x or self.pos[1] != y:
            dx = max(-90, min(90, x - self.pos[0])); dy = max(-90, min(90, y - self.pos[1]))
            self.move(dx, dy); self.pos[0] += dx; self.pos[1] += dy
    def sendkey(self, code):
        self.vm.qmp('human-monitor-command', {'command-line': 'sendkey ' + code + ' 10'}); time.sleep(.05)
    def key(self, c):
        code = {' ': 'spc', '\n': 'ret', '/': 'slash', '>': 'shift-dot', '-': 'minus',
                ';': 'semicolon', '.': 'dot', '_': 'shift-minus', '$': 'shift-4', '&': 'shift-7', '|': 'shift-backslash'}.get(c, 'shift-' + c.lower() if c.isupper() else c)
        self.sendkey(code)
    def type(self, s):
        for c in s: self.key(c)
    def menu(self, x, y, item, which='right'):
        self.moveto(x, y); self.btn(which, True); time.sleep(.2)
        self.moveto(x, y + 1 + item * self.row + self.row // 2); time.sleep(.2)
        self.btn(which, False); time.sleep(.3)
    def menu_cancel(self, x, y, item):
        self.moveto(x, y); self.btn('right', True); time.sleep(.2)
        self.moveto(x, y + 1 + item * self.row + self.row // 2); time.sleep(.2)
        self.moveto(x, y + 200); time.sleep(.2)
        self.btn('right', False); time.sleep(.3)
    def click(self, x, y, which='left'):
        self.moveto(x, y); self.btn(which, True); self.btn(which, False); time.sleep(.4)
    def drag(self, x0, y0, x1, y1, which='left'):
        self.moveto(x0, y0); self.btn(which, True); time.sleep(.15)
        self.moveto(x1, y1); time.sleep(.15)
        self.btn(which, False); time.sleep(.3)
    def shot(self):
        p = Path(self.vm.qpath).parent / 'screen.ppm'
        self.vm.qmp('screendump', {'filename': str(p)})
        magic, dims, depth, img = p.read_bytes().split(b'\n', 3)
        assert magic == b'P6' and depth == b'255', (magic, depth)
        w, h = map(int, dims.split())
        assert len(img) == w * h * 3, (len(img), w, h)
        cw, ch = self.limit
        if (w, h) == (cw, ch): return w, h, img
        left, top = (w - cw) // 2, (h - ch) // 2
        return cw, ch, b''.join(img[(y * w + left) * 3:(y * w + left + cw) * 3] for y in range(top, top + ch))
    def pixel(self, x, y):
        w, h, img = self.shot()
        assert 0 <= x < w and 0 <= y < h, (x, y, w, h)
        at = (y * w + x) * 3
        return img[at:at + 3]
    def region(self, x, y, w, h):
        width, _, img = self.shot()
        return b''.join(img[(j * width + x) * 3:(j * width + x + w) * 3] for j in range(y, y + h))
    def ink(self, x, y, w, h):
        width, _, img = self.shot()
        n = 0
        for j in range(y, y + h):
            for i in range(x, x + w):
                at = (j * width + i) * 3
                if img[at:at + 3] == BLACK: n += 1
        return n
    def border(self, side, fixed):
        w, h, img = self.shot()
        def dark(x, y):
            at = (y * w + x) * 3
            return img[at:at + 3] == BLACK
        if side == 'left': return next(x for x in range(w) if dark(x, fixed))
        if side == 'right': return next(x for x in range(w - 1, -1, -1) if dark(x, fixed))
        if side == 'top': return next(y for y in range(h) if dark(fixed, y))
        return next(y for y in range(h - 1, -1, -1) if dark(fixed, y))
    def capture(self, name):
        if not self.save: return
        w, h, img = self.shot()
        def chunk(tag, data):
            return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))
        rows = b''.join(b'\0' + img[i:i + w * 3] for i in range(0, len(img), w * 3))
        Path(self.save).mkdir(parents=True, exist_ok=True)
        (Path(self.save) / (name + '.png')).write_bytes(
            b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', w, h, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))

def title(d, x, y, active):
    return all(abs(got - want) < 4 for got, want in zip(d.pixel(x, y), (128, 0, 0) if active else (170, 170, 170)))

def geometry(d, want):
    d.moveto(639, 479)
    got = (d.border('left', 250), d.border('right', 250), d.border('top', 300), d.border('bottom', 300))
    assert got == want, (got, want)

def graphical(Guest, tmp, ram, save=None):
    with Guest(tmp, ram) as vm:
        vm.prompt()
        def resources():
            vm.cmd('rm -rf /home/.lives')
            m = dict(line.split() for line in vm.cmd('mem').splitlines())
            f = dict(line.split() for line in vm.cmd('cat /kern/files').splitlines())
            return m['allocated'], f.get('open_files'), f.get('pipes'), len(vm.cmd('ls /proc').splitlines())
        vm.cmd('for i in 1 2 3 4 5 6 7 8; do ls -lR /usr >/dev/null; done')
        for used in 'warm', 'counted':
            before = resources()
            vm.p.stdin.write(b'wm --defaults -r 640x480 -s 1\n'); vm.p.stdin.flush()
            time.sleep(1.2)
            d = Driver(vm, save)
            if used == 'warm':
                for _ in range(9):
                    d.sendkey('meta_l-ret'); time.sleep(.2)
                d.sendkey('meta_l-shift-q'); time.sleep(1.2)
                vm.prompt()

        assert title(d, 300, 33, True), 'initial window is not active'
        assert d.region(600, 400, 4, 4).count(WHITE) == 12, 'desktop is not the light weave'
        assert d.ink(312, 232, 20, 20) > 8, 'kitty paw cursor not drawn'

        d.sendkey('meta_l-q'); time.sleep(.5)
        assert d.ink(0, 0, 300, 200) == 0, 'closed window left pixels'
        d.capture('wm-empty')

        d.sendkey('meta_l-ret'); time.sleep(.8)
        d.sendkey('meta_l-ret'); time.sleep(.8)
        assert title(d, 300, 58, False), 'first new window should be inactive'
        assert title(d, 300, 83, True), 'top window should be active'
        d.capture('wm-overlap')

        d.moveto(100, 60); d.btn('left', True); d.btn('left', False); time.sleep(.4)
        assert title(d, 300, 58, True), 'click did not focus the lower window'
        d.capture('wm-active')

        before_a = d.region(68, 76, 200, 80)
        before_b = d.region(440, 110, 12, 120)
        d.type('echo one\n'); time.sleep(.5)
        assert d.region(68, 76, 200, 80) != before_a, 'typing did not reach the active window'
        assert d.region(440, 110, 12, 120) == before_b, 'typing leaked into the inactive window'

        d.moveto(445, 150); d.btn('left', True); d.btn('left', False); time.sleep(.4)
        assert title(d, 300, 83, True), 'clicking the visible strip did not focus'
        before_a = d.region(52, 110, 12, 120)
        before_b = d.region(93, 101, 200, 80)
        d.type('echo two\n'); time.sleep(.5)
        assert d.region(93, 101, 200, 80) != before_b, 'typing did not reach the newly active window'
        assert d.region(52, 110, 12, 120) == before_a, 'typing leaked into the previous window'

        d.moveto(590, 300)
        d.btn('right', True); time.sleep(.4)
        d.capture('wm-menu')
        d.btn('right', False); time.sleep(.3)

        d.menu_cancel(590, 300, 2)
        assert title(d, 300, 83, True), 'menu cancel changed focus'

        d.sendkey('meta_l-q'); time.sleep(.6)
        d.sendkey('meta_l-q'); time.sleep(.6)
        assert d.ink(0, 0, 300, 200) == 0, 'windows not deleted'

        d.menu(590, 300, 0)
        d.drag(450, 50, 450, 50)
        d.moveto(600, 300)
        assert d.ink(450, 50, 20, 33) == 0, 'tiny rectangle created a window'
        d.menu(590, 300, 0)
        d.drag(100, 100, 500, 400, 'right')
        time.sleep(.5)
        d.moveto(639, 479)
        geometry(d, (100, 500, 100, 400))

        d.type('echo touch /tmp/sent\n'); time.sleep(.5)
        d.drag(118, 153, 118, 171)
        d.capture('wm-selection')
        d.menu(300, 200, 2, 'middle'); time.sleep(.5)
        d.menu(590, 300, 1); d.click(300, 250, 'right')
        d.drag(200, 200, 450, 350, 'right'); geometry(d, (200, 450, 200, 350))
        d.menu(590, 50, 2)
        d.drag(300, 280, 250, 250, 'right'); geometry(d, (150, 400, 170, 320))
        d.menu(590, 50, 1); d.click(300, 250, 'right')
        d.drag(100, 100, 500, 400, 'right'); geometry(d, (100, 500, 100, 400))
        d.drag(500, 250, 550, 250); geometry(d, (100, 550, 100, 400))
        d.drag(300, 400, 300, 450); geometry(d, (100, 550, 100, 450))
        d.drag(100, 250, 60, 250); geometry(d, (60, 550, 100, 450))
        d.drag(300, 100, 300, 60); geometry(d, (60, 550, 60, 450))
        d.drag(60, 60, 40, 40); geometry(d, (40, 550, 40, 450))
        d.drag(550, 40, 570, 20); geometry(d, (40, 570, 20, 450))
        d.drag(570, 450, 600, 470); geometry(d, (40, 600, 20, 470))
        d.drag(40, 470, 20, 479); geometry(d, (20, 600, 20, 479))

        d.moveto(639, 479)
        d.capture('wm-resized')
        d.menu(300, 25, 4); d.click(300, 250, 'right')
        assert d.ink(480, 22, 40, 20) == 0, 'hidden window still drawn'
        d.moveto(590, 300)
        d.btn('right', True); time.sleep(.4)
        d.capture('wm-hidden-menu')
        d.btn('right', False); time.sleep(.3)
        d.menu(590, 300, 7); time.sleep(.5)
        assert title(d, 500, 25, True), 'restored window missing or inactive'
        d.menu(300, 25, 3); d.click(300, 250, 'right')
        assert d.ink(480, 22, 40, 20) == 0, 'deleted window still drawn'

        for _ in range(3):
            d.sendkey('meta_l-ret'); time.sleep(.6)
            d.sendkey('meta_l-q'); time.sleep(.5)

        d.sendkey('meta_l-shift-q'); time.sleep(1.0)
        vm.prompt()
        assert vm.cmd('rm /tmp/sent; echo $?') == '0\n', 'selected text was not sent to the shell'
        after = resources()
        assert after == before, f'WM leaked resources: {before} -> {after}'
        listing = vm.cmd('ps')
        assert 'xsh' not in listing and 'wm' not in listing, listing
        print('WM: overlapping windows, focus, keyboard routing, menu, new/move/resize/hide/restore/delete and cleanup PASS')

def apexed(Guest, tmp, ram, save=None):
    with Guest(tmp, ram) as vm:
        vm.prompt()
        vm.cmd('echo alpha > /tmp/apex.txt; echo beta >> /tmp/apex.txt; echo "echo made > /tmp/apexout.txt" >> /tmp/apex.txt')
        vm.p.stdin.write(b'wm --defaults -r 640x480 -s 1\n'); vm.p.stdin.flush()
        time.sleep(1.3)
        d = Driver(vm, save)
        def cell(cx, cy):
            return (43 + cx * 8 + 4, 51 + cy * 18 + 9)
        d.type('cd /tmp\n'); time.sleep(.4)
        d.type('apex apex.txt\n'); time.sleep(1.5)
        d.moveto(*cell(0, 2)); d.btn('left', True); d.btn('left', False); time.sleep(.4)
        d.type('x'); time.sleep(.3)
        d.sendkey('ctrl-s'); time.sleep(.4)
        d.moveto(*cell(0, 3)); d.btn('left', True); time.sleep(.15)
        d.moveto(*cell(40, 3)); time.sleep(.2)
        d.btn('left', False); time.sleep(.4)
        d.moveto(*cell(10, 3)); d.btn('middle', True); d.btn('middle', False); time.sleep(1.0)
        d.capture('apex-editing')
        d.moveto(*cell(0, 2)); d.btn('left', True); d.btn('left', False); time.sleep(.3)
        d.sendkey('ctrl-s'); time.sleep(.4)
        d.sendkey('ctrl-q'); time.sleep(.8)
        d.sendkey('meta_l-shift-q'); time.sleep(1.2)
        vm.prompt()
        got = vm.cmd('cat /tmp/apex.txt')
        assert got == 'alpha\nxbeta\necho made > /tmp/apexout.txt\n', got
        got = vm.cmd('cat /tmp/apexout.txt')
        assert got == 'made\n', got
    print('APEX: editor in a WM terminal, mouse cursor placement, typing, Put, drag selection, middle-click command execution and cleanup PASS')

def wallpaper(Guest, tmp, ram, save=None):
    with Guest(tmp, ram) as vm:
        vm.prompt()
        vm.cmd('printf "P3\\n2 2\\n255\\n255 0 0  0 255 0  0 0 255  255 255 0\\n" > /tmp/wall.ppm')
        vm.cmd('chmod 644 /etc/wm.conf; echo "wallpaper = /tmp/wall.ppm" >> /etc/wm.conf')
        vm.p.stdin.write(b'wm -r 640x480 -s 1\n'); vm.p.stdin.flush()
        time.sleep(1.3)
        d = Driver(vm, save)
        w, h, img = d.shot()
        def px(x, y):
            at = (y * w + x) * 3
            return img[at:at + 3]
        assert px(610, 100) == bytes((0, 255, 0)), px(610, 100)
        assert px(100, 400) == bytes((0, 0, 255)), px(100, 400)
        assert px(300, 250) == WHITE, px(300, 250)
        d.capture('wm-wallpaper')
        d.sendkey('meta_l-shift-q'); time.sleep(1.0)
        vm.prompt()
        vm.p.stdin.write(b'wm --defaults -r 640x480 -s 1 -w navy\n'); vm.p.stdin.flush()
        time.sleep(1.3)
        d = Driver(vm, save)
        got = d.pixel(600, 400)
        want = (16, 28, 56)
        assert all(abs(got[k] - want[k]) <= 4 for k in range(3)), (got, want)
        d.sendkey('meta_l-shift-q'); time.sleep(1.0)
        vm.prompt()
    print('WM: PPM wallpaper from config, named color from -w and cleanup PASS')

def resolutions(Guest, tmp, save=None):
    for mode, scale, ram in (('640x480', '1', 8), ('640x480', '2', 8), ('auto', '1', 16), ('1360x768', '1', 16), ('1920x1080', '2', 24), ('2560x1440', 'auto', 32)):
        with Guest(tmp, ram) as vm:
            vm.prompt()
            vm.p.stdin.write(f'wm --defaults -r {mode} -s {scale}\n'.encode()); vm.p.stdin.flush()
            time.sleep(1.5)
            d = Driver(vm, save)
            want = (1280, 720) if mode == 'auto' else tuple(map(int, mode.split('x')))
            d.limit = list(want); d.pos = [want[0] // 2, want[1] // 2]
            w, h, img = d.shot()
            assert (w, h) == want, (w, h)
            assert img[-3:] == WHITE, 'desktop does not reach the last pixel'
            d.moveto(w - 1, h - 1)
            d.moveto(0, 0)
            assert title(d, 300, 35 * (1 if scale == '1' or w < 1920 and scale == 'auto' else 2), True)
            d.capture(f'wm-{w}x{h}-{scale}')
            d.sendkey('meta_l-shift-q'); time.sleep(1.0)
            vm.prompt()
    print('WM: 640x480 to 2560x1440 modes, automatic mode, scaling, boundaries and cleanup PASS')
