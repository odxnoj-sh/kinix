#!/usr/bin/env python3
"""Cut the power at every AMD64 journal write and require whole groups after replay."""
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parent.parent
SRC=r'''#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel/disk.c"
#define NS 2600
#define LOG 1500
static uint8_t media[NS][512],before[NS][512],after[NS][512],queued[8192][512];
static unsigned where[8192],nqueued,ops,cut=~0u;
uint64_t kernel_ticks(void) { return 0; }
void put(const char *s) { (void)s; }
void *physical_window(uint64_t at,int device) { (void)at; (void)device; return 0; }
uint64_t alloc_page(void) { return 0; }
uint64_t alloc_table(void) { return (uintptr_t)calloc(1,4096); }
uint64_t free_bytes(void) { return 1<<30; }
void free_page(uint64_t frame) { (void)frame; }
uint64_t total_bytes(void) { return 1<<30; }
void *alloc_block(uint64_t bytes) { (void)bytes; return 0; }
int gpt_read(const struct disk *disk,struct gpt *g) { (void)disk; (void)g; return 0; }
const uint8_t linux_fs[16];
static int rd(unsigned unit,uint64_t lba,void *p,unsigned n)
{
	(void)unit;
	assert(lba+n<=NS && n<=BURST);
	__builtin_memcpy(p,media[lba],n*512);
	for (unsigned i=0;i<nqueued;i++) if (where[i]>=lba && where[i]<lba+n)
		__builtin_memcpy((uint8_t *)p+(where[i]-lba)*512,queued[i],512);
	return 0;
}
static int wr(unsigned unit,uint64_t lba,const void *p,unsigned n)
{
	(void)unit;
	assert(lba+n<=NS && n<=BURST);
	for (unsigned i=0;i<n;i++) {
		if (ops>=cut) return -1;
		ops++;
		where[nqueued]=lba+i; __builtin_memcpy(queued[nqueued++],(const uint8_t *)p+i*512,512);
	}
	return 0;
}
static void settle(int all)
{
	for (unsigned i=0;i<nqueued;i++) if (all || rand()&1) __builtin_memcpy(media[where[i]],queued[i],512);
	nqueued=0;
}
static int fl(unsigned unit)
{
	(void)unit;
	if (ops>=cut) return -1;
	ops++;
	settle(1);
	return 0;
}
static void reset(void)
{
	static uint8_t block[GROUP][512];
	group=block;
	mounted.write=stage; changes=grouped=orphan_count=0; journal=LOG;
	__builtin_memset(slots,0,sizeof(slots)); forget(); __builtin_memset(&record,0,sizeof(record));
	marked=media[0][16];
}
static void change(unsigned count)
{
	uint8_t data[512];
	while (count--) {
		uint at=rand()&1 ? 2+rand()%64 : 2+rand()%(LOG-2);
		for (unsigned i=0;i<512;i++) data[i]=rand();
		assert(!stage(at,data)); __builtin_memcpy(after[at],data,512);
	}
	assert(!commit(0));
}
static int same(uint8_t (*state)[512]) { return !__builtin_memcmp(media+2,state+2,(LOG-2)*512); }
int main(void)
{
	unsigned cuts=0;
	drive=(struct disk){"test",NS,rd,wr,fl,0,"",BURST};
	mounted=(struct minixfs){.sectors=NS,.sector=mounted_sector};
	for (int round=0;round<12;round++) {
		static uint8_t base[NS][512],goal[NS][512];
		static unsigned total;
		for (unsigned i=0;i<sizeof(media);i++) media[i/512][i%512]=rand();
		__builtin_memcpy(media[0],"XII-AMD64FS1\0\0\0",16); media[0][16]=round&1;
		__builtin_memcpy(after,media,sizeof(media));
		cut=~0u; nqueued=0; reset(); orphan_count=round&1; change(1+rand()%100); assert(!file_sync());
		assert(same(after) && media[0][16]==(round&1));
		__builtin_memcpy(base,media,sizeof(media));
		for (unsigned pass=0,at=0;!pass || at<=total;pass++) {
			uint8_t data[512];
			__builtin_memcpy(media,base,sizeof(media)); __builtin_memcpy(before,base,sizeof(media)); __builtin_memcpy(after,base,sizeof(media));
			srand(1000+round); reset(); ops=0; cut=pass ? at : ~0u; nqueued=0;
			for (int i=0;i<1+round%6;i++) change(1+rand()%60);
			orphan_count=(round>>1)&1;
			assert(!mounted_sector(5,data) && !__builtin_memcmp(data,after[5],512));
			int rc=file_sync();
			assert(rc ? !mounted.write && pass : same(after));
			if (!pass) { total=ops; __builtin_memcpy(goal,after,sizeof(goal)); continue; }
			srand(at*77+round); settle(0);
			cut=~0u; reset(); assert(!replay());
			assert(same(before) || same(goal)); assert(rc || same(goal));
			if (!same(before) && ((round>>1)&1)) assert(media[0][16]==1);
			if (media[0][16]==0 && (round&1)) assert(same(goal));
			at++; cuts++;
		}
	}
	printf("AMD64 journal: %u power cuts with reordered writes, whole groups and marker order PASS\n",cuts);
	return 0;
}'''

def main():
    with tempfile.TemporaryDirectory() as td:
        src=Path(td)/'marker.c';exe=Path(td)/'marker';src.write_text(SRC)
        subprocess.run(['cc','-O2','-fno-builtin','-ffunction-sections','-fdata-sections','-I',str(ROOT),str(src),'-Wl,--gc-sections','-o',str(exe)],check=True)
        subprocess.run([str(exe)],check=True)
if __name__=='__main__':main()
