#include "u.h"

#define RATE 48000
static uchar inbuf[4096] __attribute__((aligned(2)));
static short outbuf[4096];
static int in, at, have, queued, out = -1;
static uint left;
const char *decode_open(const void *, int, int, uint *, uint *);
int decode_read(short *, int);
static int decoding;

static int byte(void)
{
	if (at == have) {
		have = decoding ? decode_read((short *)inbuf, sizeof(inbuf)) : read(in, inbuf, sizeof(inbuf));
		at = 0;
		if (have <= 0)
			return have = 0, -1;
	}
	return inbuf[at++];
}

static int little(int n, uint *v)
{
	*v = 0;
	for (int i = 0; i < n; i++) {
		int c = byte();
		if (c < 0)
			return -1;
		*v |= (uint)c << 8 * i;
	}
	return 0;
}

static int skip(uint n)
{
	while (n--)
		if (byte() < 0)
			return -1;
	return 0;
}

static int frame(int channels, int size, int *v)
{
	uint x;
	if (left < (uint)(channels * size))
		return 0;
	left -= channels * size;
	for (int c = 0; c < channels; c++) {
		if (little(size, &x) < 0)
			return 0;
		if (c < 2)
			v[c] = size == 1 ? ((int)x - 128) * 256 : (short)(x >> (8 * size - 16));
	}
	if (channels == 1)
		v[1] = v[0];
	return 1;
}

static int flush(void)
{
	int r = send(out, outbuf, queued * 2);
	queued = 0;
	return r;
}

static const char *header(uint *length, uint *layout, uint *speed, uint *width)
{
	uint id, size, format = 0, channels = 0, rate = 0, bits = 0;
	if (little(4, &id) < 0 || id != 0x46464952 || little(4, &size) < 0 || little(4, &id) < 0 || id != 0x45564157)
		return "not a sound file";
	for (;;) {
		if (little(4, &id) < 0 || little(4, &size) < 0)
			return "no sound data";
		if (id == 0x61746164)
			break;
		if (id == 0x20746d66 && size >= 16) {
			if (little(2, &format) < 0 || little(2, &channels) < 0 || little(4, &rate) < 0 ||
			    skip(6) < 0 || little(2, &bits) < 0)
				return "no sound data";
			size -= 16;
			if (format == 0xfffe && size >= 10) {
				if (skip(8) < 0 || little(2, &format) < 0)
					return "no sound data";
				size -= 10;
			}
		}
		if (size == ~0u || skip(size + (size & 1)) < 0)
			return "no sound data";
	}
	if (format != 1 || !channels || channels > 8 || rate < 1000 || rate > 192000 ||
	    (bits != 8 && bits != 16 && bits != 24 && bits != 32))
		return "unsupported format";
	*length = size ? size : ~0u;
	*layout = channels;
	*speed = rate;
	*width = bits;
	return 0;
}

static const char *play(int volume)
{
	uint channels, rate, bits, x;
	const char *why;
	decoding = 0;
	int c = byte();
	at = 0;
	if (c != 'R') {
		if ((why = decode_open(inbuf, have, in, &channels, &rate)))
			return why;
		have = 0;
		left = ~0u;
		bits = 16;
		decoding = 1;
	} else
	if ((why = header(&left, &channels, &rate, &bits)))
		return why;
	int a[2] = { 0, 0 }, b[2];
	if (!frame(channels, bits / 8, b))
		return "no sound data";
	for (uint phase = RATE;; phase += rate) {
		for (; phase >= RATE; phase -= RATE) {
			a[0] = b[0];
			a[1] = b[1];
			if (!frame(channels, bits / 8, b)) {
				x = flush();
				return (int)x < 0 ? "write failed" : 0;
			}
		}
		for (int c = 0; c < 2; c++)
			outbuf[queued++] = (a[c] + (b[c] - a[c]) * (int)(phase / 4) / (RATE / 4)) * volume / 100;
		if (queued == sizeof(outbuf) / 2 && flush() < 0)
			return "write failed";
	}
}

int main(int ac, char **av)
{
	int volume = 100, first = 1, rc = 0;
	if (ac > 2 && eq(av[1], "-v")) {
		volume = integer(av[2]);
		first = 3;
	}
	if (first >= ac || volume < 0 || volume > 100) {
		put(2, "usage: play [-v percent] file ...\n");
		return 2;
	}
	out = open("/dev/audio", WR);
	if (out < 0) {
		put(2, out == -16 ? "play: audio device busy\n" : "play: no audio device\n");
		return 1;
	}
	for (int i = first; i < ac; i++) {
		int input = eq(av[i], "-") ? 0 : open(av[i], RD);
		const char *why = "cannot open";
		at = have = 0;
		in = input;
		if (in >= 0)
			why = play(volume);
		if (why) {
			put(2, "play: ");
			put(2, av[i]);
			put(2, ": ");
			put(2, why);
			put(2, "\n");
			rc = 1;
		}
		if (input > 0)
			close(input);
	}
	return rc;
}
