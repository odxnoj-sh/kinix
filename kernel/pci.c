#include "k.h"
#include "kernel/pci.h"

struct pcidev pcidevs[PCI_MAX];
uint pcicount, pciomitted;

static uint config(const struct pcidev *d, uint off)
{
	return 0x80000000u | d->bus << 16 | d->slot << 11 | d->fn << 8 | (off & 252);
}

uint pciread(const struct pcidev *d, uint off)
{
	uint v;
	asm volatile ("outl %0,%w1"::"a"(config(d, off)), "d"(0xcf8));
	asm volatile ("inl %w1,%0":"=a"(v):"d"(0xcfc));
	return v;
}

void pciwrite(const struct pcidev *d, uint off, uint v)
{
	asm volatile ("outl %0,%w1"::"a"(config(d, off)), "d"(0xcf8));
	asm volatile ("outl %0,%w1"::"a"(v), "d"(0xcfc));
}

void pcicommand(const struct pcidev *d, uint bits)
{
	pciwrite(d, 4, (pciread(d, 4) & 0xffff) | bits);
}

const struct pcidev *pcifind(uint class, const struct pcidev *after)
{
	for (const struct pcidev *d = after ? after + 1 : pcidevs; d < pcidevs + pcicount; d++)
		if (d->class == class)
			return d;
	return 0;
}

static void pciwake(const struct pcidev *d)
{
	uint at = pciread(d, 4) & 0x100000 ? pciread(d, 0x34) & 252 : 0, saved[12];
	for (int n = 0; at && (pciread(d, at) & 255) != 1; at = pciread(d, at) >> 8 & 252)
		if (++n == 48)
			return;
	if (!at || !(pciread(d, at + 4) & 3))
		return;
	for (uint i = 0; i < 12; i++)
		saved[i] = pciread(d, 16 + i * 4);
	uint command = pciread(d, 4) & 0xffff;
	pciwrite(d, at + 4, pciread(d, at + 4) & 0x7ffc);
	for (int tries = 0; tries < 10; tries++) {
		for (int i = 0; i < 20000; i++)
			in(0x80);
		for (uint i = 0; i < 12; i++)
			pciwrite(d, 16 + i * 4, saved[i]);
		if (pciread(d, 16) == saved[0])
			break;
	}
	pciwrite(d, 4, command);
}

const struct pcidev *pcibridge(const struct pcidev *d)
{
	for (const struct pcidev *b = pcidevs; b < pcidevs + pcicount; b++)
		if (b->class >> 8 == 0x0604 && (pciread(b, 24) >> 8 & 255) == d->bus)
			return b;
	return 0;
}

static uint barsize(const struct pcidev *d, uint off)
{
	uint command = pciread(d, 4) & 0xffff, bar = pciread(d, off);
	pciwrite(d, 4, command & ~3u);
	pciwrite(d, off, ~0u);
	uint mask = pciread(d, off) & ~15u;
	pciwrite(d, off, bar);
	pciwrite(d, 4, command);
	return -mask;
}

static int bartaken(uint bus, uint at, uint size)
{
	for (const struct pcidev *d = pcidevs; d < pcidevs + pcicount; d++) {
		if (d->bus != bus || (pciread(d, 12) >> 16 & 0x7f))
			continue;
		for (uint off = 16; off < 40; off += 4) {
			uint bar = pciread(d, off), base = bar & ~15u;
			if (!(bar & 1) && base && base < at + size && at < base + barsize(d, off))
				return 1;
			if ((bar & 7) == 4)
				off += 4;
		}
	}
	return 0;
}

static void pciplace(const struct pcidev *d)
{
	const struct pcidev *b = pcibridge(d);
	uint window = b ? pciread(b, 32) : 0, lo = (window & 0xfff0) << 16, hi = window | 0xfffff;
	if (!lo || hi < lo)
		return;
	pcicommand(b, 6);
	for (uint off = 16; off < 40; off += 4) {
		uint bar = pciread(d, off), wide = (bar & 7) == 4, size;
		if (!(bar & 1) && !(bar & ~15u) && !(wide && pciread(d, off + 4)) && (size = barsize(d, off)))
			for (uint at = (lo + size - 1) & -size; at >= lo && at <= hi && size - 1 <= hi - at; at += size)
				if (!bartaken(d->bus, at, size)) {
					pciwrite(d, off, at);
					break;
				}
		if (wide)
			off += 4;
	}
}

void pciscan(void)
{
	uint last = 0;
	pcicount = pciomitted = 0;
	for (uint bus = 0; bus <= last; bus++)
		for (uint slot = 0; slot < 32; slot++)
			for (uint fn = 0, functions = 1; fn < functions; fn++) {
				struct pcidev d = { bus, slot, fn, 0, 0, 0 };
				uint id = pciread(&d, 0);
				if ((id & 0xffff) == 0xffff || !id)
					continue;
				uint header = pciread(&d, 12) >> 16;
				if (!fn && (header & 0x80))
					functions = 8;
				d.vendor = id & 0xffff;
				d.device = id >> 16;
				d.class = pciread(&d, 8) >> 8;
				if ((header & 0x7f) == 1) {
					uint sub = pciread(&d, 24) >> 16 & 255;
					if (sub > last)
						last = sub;
				} else if (!(header & 0x7f))
					pciwake(&d);
				if (pcicount < PCI_MAX)
					pcidevs[pcicount++] = d;
				else
					pciomitted++;
			}
	for (const struct pcidev *d = pcidevs; d < pcidevs + pcicount; d++)
		if (d->bus && !(pciread(d, 12) >> 16 & 0x7f))
			pciplace(d);
}

static char *digits(char *s, uint v, int n)
{
	for (int i = n - 1; i >= 0; i--, v >>= 4)
		s[i] = "0123456789abcdef"[v & 15];
	return s + n;
}

void pciline(const struct pcidev *d, char *s)
{
	s = digits(s, d->bus, 2); *s++ = ':';
	s = digits(s, d->slot, 2); *s++ = '.';
	s = digits(s, d->fn, 1); *s++ = ' ';
	s = digits(s, d->vendor, 4); *s++ = ':';
	s = digits(s, d->device, 4); *s++ = ' ';
	s = digits(s, d->class, 6); *s++ = '\n';
	*s = 0;
}
