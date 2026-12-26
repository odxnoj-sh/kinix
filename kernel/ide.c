#include "platform.h"
#include "k.h"

#define IDE_BURST 64
static uchar *buffer;

static int ide_read(uint unit, uint64_t lba, void *dst, uint n)
{
	ataselect(unit);
	if (lba > UINT32_MAX || ataio(lba, buffer, n, 0) < 0)
		return -1;
	memcpy(dst, buffer, n * 512);
	return 0;
}

static int ide_write(uint unit, uint64_t lba, const void *src, uint n)
{
	ataselect(unit);
	if (lba > UINT32_MAX)
		return -1;
	memcpy(buffer, src, n * 512);
	return ataio(lba, buffer, n, 1);
}

static int ide_flush(uint unit)
{
	ataselect(unit);
	return ataflush();
}

void ide_probe(void)
{
	static int probed;
	if (probed++ || !(buffer = alloc_block(IDE_BURST * 512)))
		return;
	for (uint i = 0; i < 4; i++) {
		struct disk found = {"ide", ataprobe(i), ide_read, ide_write, ide_flush, i, "", IDE_BURST};
		if (!found.sectors)
			continue;
		put("IDE sectors=");
		hex(found.sectors);
		put("\n");
		copy(found.model, atamodel(i), sizeof(found.model));
		probe_partitions(&found);
	}
}
