#!/usr/bin/env python3
"""Host test of the Elantech touchpad driver against a modelled i8042 controller that holds one byte."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
SOURCE = (ROOT / 'kernel/input.c').read_text().replace('#include "k.h"', '')
TEST = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "abi.h"
typedef unsigned char uchar;
static uint ticks;
static int graphics = 1;
static int retry(void) { return -4096; }
static struct { int kind, sticky; uchar out[64]; int n, aux, arg, custom, reg, args[4], nargs, scale, enabled, absolute, busy; } dev;
static void answer(int b) { dev.out[dev.n++] = b; }
static void status(void)
{
	int query = dev.nargs == 4 ? dev.args[0] << 6 | dev.args[1] << 4 | dev.args[2] << 2 | dev.args[3] : -1;
	static const uchar reply[4][3] = {{0x5c, 0x80, 0x40}, {0x0f, 0x1f, 0x40}, {0x80, 0x0b, 0}};
	if (dev.kind && dev.scale == 3) { answer(0x3c); answer(3); answer(0); }
	else if (dev.kind && query >= 0 && query < 3) for (int i = 0; i < 3; i++) answer(reply[query][i]);
	else { answer(0x20); answer(2); answer(100); }
}
static void mouse(int c)
{
	if (dev.sticky && dev.sticky-- == 1) { answer(0xfe); return; }
	answer(0xfa);
	if (dev.arg) {
		if (dev.arg == 0xe8 && dev.nargs < 4) dev.args[dev.nargs++] = c;
		dev.arg = 0;
		return;
	}
	if (dev.custom == 1) {
		dev.custom = 0;
		if (dev.reg == 1 && c == 7) dev.reg = 2;
		else if (dev.reg == 3 && c == 1) dev.absolute = 1;
		else if (!c) dev.reg = dev.reg == 2 ? 3 : 1;
		return;
	}
	if (c == 0xf8) { dev.custom = 1; return; }
	if (c == 0xe8 || c == 0xf3) dev.arg = c;
	if (c == 0xe6) { dev.scale++; dev.nargs = 0; }
	else if (c != 0xe9) dev.scale = 0;
	if (c == 0xe9) status();
	if (c == 0xf2) answer(0);
	if (c == 0xf4) dev.enabled = 1;
	if (c == 0xf5 || c == 0xf6) dev.enabled = 0;
}
static uchar in(int port)
{
	if (port == 0x64) {
		if (dev.busy) { dev.busy = 0; return 0; }
		return dev.n ? 1 | dev.aux : 0;
	}
	int b = dev.out[0];
	memmove(dev.out, dev.out + 1, --dev.n);
	dev.busy = 1;
	return b;
}
static int target;
static void out(int port, int c)
{
	if (port == 0x64) { target = c; if (c == 0x20) { dev.aux = 0; answer(0x44); target = 0; } return; }
	if (target == 0xd4) { dev.aux = 32; mouse(c); }
	else if (!target) { dev.aux = 0; answer(0xfa); }
	target = 0;
}
""" + SOURCE + r"""
static void packet6(int a, int b, int c, int d, int e, int f)
{
	int bytes[] = {a, b, c, d, e, f};
	for (int i = 0; i < 6; i++) { dev.aux = 32; answer(bytes[i]); while (dev.n) keyirq(); }
}
static void fingers(int mask, int click) { packet6(click, mask, 0, 0x10, 0, 0); }
static void head(int id, int x, int y, int click) { packet6(click, x >> 8, x, (id + 1) << 5 | 0x11, y >> 8, y); }
static void motion(int id, int dx, int dy, int click) { packet6((id + 1) << 5 | click, dx, dy, 0x12, 0, 0); }
static void both(int dy, int click) { packet6(1 << 5 | click, 0, dy, 2 << 5 | 0x12, 0, dy); }
static struct mouse_event take(void)
{
	struct mouse_event e, sum = {0, 0, 0, 0};
	while (mouseready()) { mouseread(&e, sizeof(e)); sum.dx += e.dx; sum.dy += e.dy; sum.wheel += e.wheel; sum.buttons |= e.buttons; }
	return sum;
}
int main(void)
{
	inputinit();
	assert(kbd_available && hasmouse == 1 && dev.enabled && !dev.absolute && !pad.width);
	memset(&dev, 0, sizeof(dev));
	dev.kind = 1; dev.sticky = 9;
	inputinit();
	assert(hasmouse == 2 && dev.enabled && dev.absolute && pad.width == 3200 && pad.clickpad && pad.stick && !pad.crc);
	fingers(1, 0); head(0, 1000, 1000, 0); motion(0, 80, -40, 0);
	struct mouse_event e = take();
	assert(e.dx == 30 && e.dy == 15 && !e.wheel && !e.buttons);
	motion(0, 1, 0, 0); motion(0, 1, 0, 0); motion(0, 1, 0, 0);
	assert(take().dx == 1);
	ticks += 100; fingers(0, 0);
	assert(!take().buttons);
	fingers(3, 0); head(0, 1000, 1000, 0); head(1, 1500, 1000, 0);
	assert(!mouseready());
	for (int i = 0; i < 10; i++) both(-80, 0);
	e = take();
	assert(e.wheel == -10 && !e.dx && !e.dy && !e.buttons);
	for (int i = 0; i < 4; i++) both(80, 0);
	assert(take().wheel == 4);
	ticks += 100; fingers(0, 0);
	assert(!take().buttons);
	int want[] = {1, 2, 4};
	for (int n = 0; n < 3; n++) {
		int mask = (2 << n) - 1;
		fingers(mask, 0);
		for (int i = 0; i <= n; i++) head(i, 900 + 300 * i, 900, 0);
		ticks += 5; fingers(0, 0);
		assert(mouseread(&e, sizeof(e)) == sizeof(e) && e.buttons == want[n]);
		assert(mouseread(&e, sizeof(e)) == sizeof(e) && !e.buttons && !mouseready());
		fingers(mask, 0); fingers(mask, 1);
		assert(mouseread(&e, sizeof(e)) == sizeof(e) && e.buttons == want[n] && !mouseready());
		motion(0, 80, 0, 1);
		e = take();
		assert(e.dx == 30 && !e.wheel && e.buttons == want[n]);
		fingers(mask, 0);
		assert(mouseread(&e, sizeof(e)) == sizeof(e) && !e.buttons);
		fingers(0, 0);
		assert(!mouseready());
	}
	packet6(0x31, 0, 0x80, 0x26 ^ 0x00, 0xfb, 0x04);
	assert(!mouseready());
	ticks += 20;
	packet6(0x11, 0x00, 0x80, 0x26, 0xfb, 0x04);
	e = take();
	assert(e.dx == -5 && e.dy == -4 && e.buttons == 1);
	packet6(0, 0x80, 0x80, 0x36, 0x06, 0x02);
	e = take();
	assert(e.dx == 6 && e.dy == -2 && !e.buttons);
	dev.aux = 32; answer(0x20); keyirq(); answer(5); keyirq();
	ticks += 20;
	fingers(1, 0); head(0, 500, 500, 0); motion(0, 16, 0, 0);
	assert(take().dx == 6);
	puts("Elantech detection, resend, motion, two-finger scrolling, taps, clicks, TrackPoint and resync: PASS");
}
"""
with tempfile.TemporaryDirectory() as d:
    path = Path(d) / 'pad.c'
    path.write_text(TEST)
    subprocess.run(['cc', '-O2', '-fsanitize=address,undefined', '-I' + str(ROOT), str(path), '-o', d + '/pad'], check=True)
    subprocess.run([d + '/pad'], check=True)
