#include "k.h"
#include "kernel/pci.h"

#define PAGES 16
#define RING (PAGES * 4096u)
#define FORMAT 0x11
#define STREAM 1
#define LEAD 8192
#define ROOM (RING - 2 * LEAD)
#define LINGER 19200
enum {
	GCAP = 0, GCTL = 8, STATESTS = 0xe, INTCTL = 0x20,
	CORBBASE = 0x40, CORBWP = 0x48, CORBRP = 0x4a, CORBCTL = 0x4c, CORBSIZE = 0x4e,
	RIRBBASE = 0x50, RIRBWP = 0x58, RINTCNT = 0x5a, RIRBCTL = 0x5c, RIRBSTS = 0x5d, RIRBSIZE = 0x5e,
	SDCTL = 0, SDSTS = 3, SDLPIB = 4, SDCBL = 8, SDLVI = 0xc, SDFMT = 0x12, SDBDL = 0x18
};
int hasaudio, hasmic;
static volatile uchar *regs;
static volatile uint *corb, *rirb, *bdl;
static uchar *ring[PAGES], *mic[PAGES];
static uint sd, insd, codec, group, rirbrp, tail, queued, written, idle, source, last, captured;
static int running, opened, failed, listening, recording;

static uint rd(uint r)
{
	return *(volatile uint *)(regs + r);
}

static void wr(uint r, uint v)
{
	*(volatile uint *)(regs + r) = v;
}

static uint rd16(uint r)
{
	return *(volatile ushort *)(regs + r);
}

static void wr16(uint r, uint v)
{
	*(volatile ushort *)(regs + r) = v;
}

static int settle(uint r, uint mask, uint want)
{
	for (int i = 0; i < 1000; i++) {
		if ((rd16(r) & mask) == want)
			return 1;
		in(0x80);
	}
	return 0;
}

static uint verb(uint node, uint v)
{
	uint wp = (rd16(CORBWP) + 1) & 255;
	corb[wp] = codec << 28 | node << 20 | v;
	asm volatile ("":::"memory");
	wr16(CORBWP, wp);
	for (int i = 0; i < 10000; i++) {
		if ((rd16(RIRBWP) & 255) != rirbrp) {
			rirbrp = (rirbrp + 1) & 255;
			regs[RIRBSTS] = 5;
			return rirb[rirbrp * 2];
		}
		in(0x80);
	}
	failed = 1;
	return 0;
}

static uint param(uint node, uint id)
{
	return verb(node, 0xf0000 | id);
}

static void unmute(uint node, uint caps, int input, uint index)
{
	if (!(caps & (input ? 2 : 4)))
		return;
	uint gain = param(caps & 8 ? node : group, input ? 0xd : 0x12) & 127;
	verb(node, (input ? 0x37000 : 0x3b000) | index << 8 | gain);
}

static int jack(uint node, uint caps)
{
	uint pin = param(node, 0xc), config = verb(node, 0xf1c00);
	if (!(pin & 32) || config >> 30 == 1 || (config >> 20 & 15) != source)
		return 0;
	verb(node, 0x70500);
	verb(node, 0x70720 | (pin & 1u << 12 ? 4 : pin & 1u << 9 ? 1 : 0));
	unmute(node, caps, 1, 0);
	return 1;
}

static int route(uint node, int depth, int in)
{
	uint caps = param(node, 9), type = caps >> 20 & 15, count, wide, last = 0;
	if (failed || (caps & 1u << 9) || type > 4 || depth > 4 || (in ? !type || (type == 1 && depth) : type == 1))
		return 0;
	if (in && type == 4)
		return jack(node, caps);
	if (!type) {
		verb(node, 0x70500);
		verb(node, 0x70600 | STREAM << 4);
		verb(node, 0x20000 | FORMAT);
		unmute(node, caps, 0, 0);
		return 1;
	}
	count = param(node, 0xe);
	wide = count >> 7 & 1;
	count &= 127;
	for (uint i = 0, index = 0; i < count; i++) {
		uint per = wide ? 2 : 4, bits = 32 / per;
		uint entry = verb(node, 0xf0200 | (i & ~(per - 1))) >> i % per * bits & (wide ? 0xffff : 0xff);
		uint range = entry >> (bits - 1), next = entry & (wide ? 0x7fff : 0x7f);
		for (uint n = range ? last + 1 : next; n <= next; n++, index++) {
			if (!route(n, depth + 1, in))
				continue;
			verb(node, 0x70500);
			if (type != 2)
				verb(node, 0x70100 | index);
			if (type != 4)
				unmute(node, caps, 1, index);
			unmute(node, caps, 0, 0);
			return 1;
		}
		last = next;
	}
	return 0;
}

static int outputs(void)
{
	int found = 0;
	uint groups = param(0, 4);
	for (uint g = groups >> 16 & 255, end = g + (groups & 255); g < end; g++) {
		if ((param(g, 5) & 127) != 1)
			continue;
		group = g;
		verb(g, 0x70500);
		for (int i = 0; i < 100 && (verb(g, 0xf0500) & 0xf0) && !failed; i++)
			for (int j = 0; j < 100; j++)
				in(0x80);
		uint nodes = param(g, 4);
		for (uint n = nodes >> 16 & 255, last = n + (nodes & 255); n < last && !failed; n++) {
			if ((param(n, 9) >> 20 & 15) != 4)
				continue;
			uint pin = param(n, 0xc), config = verb(n, 0xf1c00);
			if (!(pin & 16) || config >> 30 == 1 || (config >> 20 & 15) > 2 || !route(n, 0, 0))
				continue;
			verb(n, 0x70700 | ((config >> 20 & 15) == 2 ? 0xc0 : 0x40));
			if (pin & 1u << 16)
				verb(n, 0x70c02);
			found = 1;
		}
	}
	return found && !failed;
}

static int inputs(void)
{
	static const uchar sources[] = { 10, 8 };
	uint groups = param(0, 4);
	for (uint i = 0; i < sizeof(sources); i++) {
		source = sources[i];
		for (group = groups >> 16 & 255; group < (groups >> 16 & 255) + (groups & 255); group++) {
			uint nodes = param(group, 4);
			for (uint n = nodes >> 16 & 255, end = n + (nodes & 255); n < end && !failed; n++) {
				if ((param(n, 9) >> 20 & 15) != 1 || !route(n, 0, 1))
					continue;
				verb(n, 0x70600 | (STREAM + 1) << 4);
				verb(n, 0x20000 | FORMAT);
				return !failed;
			}
		}
	}
	return 0;
}

static int pages(uchar **to, volatile uint *list)
{
	for (int i = 0; i < PAGES; i++) {
		if (!(to[i] = (uchar *)page()))
			return 0;
		list[i * 4] = (uint)(unsigned long)to[i];
		list[i * 4 + 2] = 4096;
	}
	return 1;
}

static int start(const struct pcidev *d)
{
	uint bar = pciread(d, 16);
	if ((bar & 1) || !(bar & ~15u) || ((bar & 6) == 4 && pciread(d, 20)))
		return 0;
	if (!(regs = mapio(bar & ~15u, 0x4000)))
		return 0;
	pcicommand(d, 6);
	if (d->vendor == 0x1002 || d->vendor == 0x1022)
		pciwrite(d, 0x40, (pciread(d, 0x40) & ~0x70000u) | 0x20000);
	if (d->vendor == 0x8086)
		pciwrite(d, 0x44, pciread(d, 0x44) & ~7u);
	wr(GCTL, 0);
	if (!settle(GCTL, 1, 0))
		return 0;
	for (int i = 0; i < 200; i++)
		in(0x80);
	wr(GCTL, 1);
	if (!settle(GCTL, 1, 1))
		return 0;
	for (int i = 0; i < 2000; i++)
		in(0x80);
	uint present = rd16(STATESTS), cap = rd16(GCAP);
	if (!(cap >> 12))
		return 0;
	sd = 0x80 + (cap >> 8 & 15) * 0x20;
	uint base = (uint)(unsigned long)corb;
	wr(INTCTL, 0);
	regs[CORBCTL] = regs[RIRBCTL] = 0;
	wr(CORBBASE, base);
	wr(CORBBASE + 4, 0);
	regs[CORBSIZE] = regs[RIRBSIZE] = 2;
	wr(RIRBBASE, base + 2048);
	wr(RIRBBASE + 4, 0);
	wr16(CORBWP, 0);
	wr16(CORBRP, 0x8000);
	settle(CORBRP, 0x8000, 0x8000);
	wr16(CORBRP, 0);
	settle(CORBRP, 0x8000, 0);
	wr16(RIRBWP, 0x8000);
	wr16(RINTCNT, 1);
	rirbrp = 0;
	regs[CORBCTL] = 2;
	regs[RIRBCTL] = 3;
	for (codec = 0; codec < 15; codec++) {
		failed = 0;
		if ((present & 1u << codec) && outputs()) {
			insd = cap >> 8 & 15 ? 0x80 : 0;
			hasmic = insd && inputs() && pages(mic, bdl + PAGES * 4);
			return 1;
		}
	}
	return 0;
}

void audioinit(void)
{
	for (const struct pcidev *d = pcidevs; !hasaudio && d < pcidevs + pcicount; d++) {
		if (d->class >> 8 != 0x0403)
			continue;
		if (!corb) {
			if (!(corb = page()))
				return;
			rirb = corb + 512;
			bdl = corb + 256;
			if (!pages(ring, bdl))
				return;
		}
		hasaudio = start(d);
	}
}

static void clear(uint at, uint n)
{
	for (; n; n--, at++)
		ring[at / 4096 % PAGES][at % 4096] = 0;
}

static void stream(uint sd, const volatile uint *list, uint tag)
{
	wr(sd + SDCTL, 1);
	for (int i = 0; i < 10; i++)
		in(0x80);
	wr(sd + SDCTL, 0);
	settle(sd + SDCTL, 1, 0);
	regs[sd + SDSTS] = 0x1c;
	wr(sd + SDCBL, RING);
	wr16(sd + SDLVI, PAGES - 1);
	wr16(sd + SDFMT, FORMAT);
	wr(sd + SDBDL, (uint)(unsigned long)list);
	wr(sd + SDBDL + 4, 0);
	wr(sd + SDCTL, tag << 20 | 2);
}

static void advance(void)
{
	if (!running)
		return;
	uint at = rd(sd + SDLPIB) % RING, n = (at - tail) % RING;
	clear(tail, n);
	tail = at;
	if (n < queued) {
		queued -= n;
		idle = 0;
		return;
	}
	idle += n - queued;
	queued = 0;
	if (idle > LINGER) {
		wr(sd + SDCTL, 0);
		settle(sd + SDCTL, 2, 0);
		tail = running = 0;
	}
}

static void listen(void)
{
	uint at = rd(insd + SDLPIB) % RING & ~3u;
	captured += (at - last) % RING;
	last = at;
	if (captured > ROOM)
		captured -= (captured - ROOM + 3) & ~3u;
}

void audiotick(void)
{
	if (listening) {
		listen();
		wakeio();
	}
	if (running) {
		advance();
		wakeio();
	} else if (queued) {
		stream(sd, bdl, STREAM);
		running = 1;
		idle = 0;
	}
}

int audioopen(void)
{
	if (!hasaudio)
		return -19;
	if (opened)
		return -16;
	opened = 1;
	return 0;
}

void audioclose(void)
{
	opened = 0;
}

int audioready(void)
{
	advance();
	return queued < ROOM ? ROOM - queued : 0;
}

int audiowrite(const uchar *p, uint n, int nowait)
{
	uint space = audioready();
	if (n && !space)
		return nowait ? -11 : retry();
	if (n > space)
		n = space;
	if (!queued)
		queued = LEAD + ((written - tail) & 3);
	for (uint i = 0, at = tail + queued; i < n; i++, at++)
		ring[at / 4096 % PAGES][at % 4096] = p[i];
	queued += n;
	written += n;
	return n;
}

int micopen(void)
{
	if (recording)
		return -16;
	recording = 1;
	return 0;
}

void micclose(void)
{
	if (listening)
		wr(insd + SDCTL, 0);
	recording = listening = 0;
}

int micready(void)
{
	if (!listening) {
		stream(insd, bdl + PAGES * 4, STREAM + 1);
		last = captured = 0;
		listening = 1;
	}
	listen();
	return captured;
}

int micread(uchar *p, uint n, int nowait)
{
	uint have = micready();
	if (n && !have)
		return nowait ? -11 : retry();
	if (n > have)
		n = have;
	for (uint i = 0, at = last - captured; i < n; i++, at++)
		p[i] = mic[at / 4096 % PAGES][at % 4096];
	captured -= n;
	return n;
}
