#!/usr/bin/env python3
"""Reclaim orphaned AMD64 inodes with the power cut at every write."""
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parent.parent
SRC=r'''#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel/disk.c"
#define NS 65536
static uint8_t media[NS][512],base[NS][512];
static unsigned ops,cut=~0u;
uint64_t kernel_ticks(void) { return 0; }
void put(const char *s) { (void)s; }
void *physical_window(uint64_t at,int device) { (void)at; (void)device; return 0; }
uint64_t alloc_page(void) { return 0; }
uint64_t alloc_table(void) { return (uintptr_t)calloc(1,4096); }
uint64_t free_bytes(void) { return 1<<30; }
void free_page(uint64_t frame) { (void)frame; }
uint64_t total_bytes(void) { return 1<<30; }
int grow_table(void *table,int *count,size_t size) { *(void **)table=calloc(*count=4096/size,size); return 0; }
void *alloc_block(uint64_t bytes) { static uint8_t block[GROUP*512]; assert(bytes==sizeof(block)); return block; }
int gpt_read(const struct disk *disk,struct gpt *g) { (void)disk; (void)g; return 0; }
const uint8_t linux_fs[16];
static int rd(unsigned unit,uint64_t lba,void *p,unsigned n) { (void)unit; assert(lba+n<=NS); __builtin_memcpy(p,media[lba],n*512); return 0; }
static int wr(unsigned unit,uint64_t lba,const void *p,unsigned n)
{
	(void)unit;
	assert(lba+n<=NS);
	for (unsigned i=0;i<n;i++,ops++) {
		if (ops>=cut) return -1;
		__builtin_memcpy(media[lba+i],(const uint8_t *)p+i*512,512);
	}
	return 0;
}
static int fl(unsigned unit) { (void)unit; return ops>=cut ? -1 : 0; }
static void boot(void)
{
	changes=grouped=orphan_count=0;
	__builtin_memset(orphan_ids,0,orphan_slots*sizeof(*orphan_ids)); __builtin_memset(slots,0,sizeof(slots)); forget();
	assert(!minixopen(&mounted,NS,mounted_sector));
	enable_writes(0);
}
static void usage(uint *inodes,uint *zones) { assert(!minixusage(&mounted,inodes,zones)); }
static uint orphan(uint size)
{
	static uint8_t data[4096];
	struct minixino ino={.mode=0100644,.links=1};
	uint id;
	assert(!minixallocino(&mounted,&ino,&id) && !commit(0));
	for (uint at=0;at<size;at+=sizeof(data)) {
		assert(!minixwrite(&mounted,&ino,at,data,sizeof(data)));
		assert(!commit(minixsave(&mounted,id,&ino)));
	}
	ino.links=0;
	assert(!commit(minixsave(&mounted,id,&ino)));
	return id;
}
int main(int argc,char **argv)
{
	uint inodes,zones,i2,z2,a,b;
	assert(argc==3);
	FILE *f=fopen(argv[1],"rb"); assert(f && fread(media,512,NS,f)==NS); fclose(f);
	drive=(struct disk){"test",NS,rd,wr,fl,0,"",BURST};
	mounted.sectors=NS;
	boot(); assert(mounted.write); usage(&inodes,&zones);
	a=orphan(9216); b=orphan(3*1024*1024);
	orphan_count=1; assert(!file_sync() && media[0][16]==1);
	usage(&i2,&z2); assert(i2==inodes-2 && z2<zones-3000);
	f=fopen(argv[2],"wb"); assert(f && fwrite(media,512,NS,f)==NS && !fclose(f));
	__builtin_memcpy(base,media,sizeof(media));
	ops=0; boot(); unsigned total=ops;
	usage(&i2,&z2); assert(i2==inodes && z2==zones && !media[0][16] && total);
	for (unsigned at=0;at<total;at++) {
		__builtin_memcpy(media,base,sizeof(media));
		ops=0; cut=at; boot();
		cut=~0u; boot(); usage(&i2,&z2);
		assert(mounted.write && i2==inodes && z2==zones && !media[0][16]);
		struct minixino ino;
		assert(minixinode(&mounted,a,&ino)<0 && minixinode(&mounted,b,&ino)<0);
	}
	printf("AMD64 orphan recovery: %u power cuts, inodes and zones returned PASS\n",total);
	return 0;
}'''

def main():
    image=ROOT/'build/amd64/root.minix'
    fixture=ROOT/'build/amd64/orphan-recovery.minix'
    if not image.is_file():raise SystemExit('build AMD64 root first')
    with tempfile.TemporaryDirectory() as td:
        src=Path(td)/'recovery.c';exe=Path(td)/'recovery';src.write_text(SRC)
        subprocess.run(['cc','-O2','-fno-builtin','-ffunction-sections','-fdata-sections','-I',str(ROOT),str(src),str(ROOT/'kernel/minixfs.c'),'-Wl,--gc-sections','-o',str(exe)],check=True)
        subprocess.run([str(exe),str(image),str(fixture)],check=True)
if __name__=='__main__':main()
