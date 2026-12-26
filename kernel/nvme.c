#include "platform.h"
#include "k.h"
#include "pci.h"

#define DEPTH 4
struct sqe {
	uint8_t opcode,flags;
	uint16_t cid;
	uint32_t nsid;
	uint64_t reserved,metadata,prp1,prp2;
	uint32_t cdw[6];
};
struct cqe {
	uint32_t result,reserved;
	uint16_t sqhead,sqid,cid,status;
};
_Static_assert(sizeof(struct sqe)==64 && sizeof(struct cqe)==16,"NVMe queue layout");
struct queue {
	struct sqe sq[DEPTH] __attribute__((aligned(4096)));
	volatile struct cqe cq[DEPTH] __attribute__((aligned(4096)));
	unsigned tail,head,phase,id;
	uint16_t cid;
};
#define DRIVES 4
static struct drive {
	struct queue admin,io;
	uint64_t list[BURST/8] __attribute__((aligned(BURST)));
	uint8_t *buffer;
	uint64_t base,sectors;
	uint32_t doorbell,nsid;
} drives[DRIVES];
static unsigned count;

static uint32_t rd(struct drive *d,unsigned off) { return *(volatile uint32_t *)physical_window(d->base+off,1); }
static void wr(struct drive *d,unsigned off,uint32_t v) { *(volatile uint32_t *)physical_window(d->base+off,1)=v; }
static int ready(struct drive *d,int wanted,unsigned halfseconds)
{
	for (unsigned i=0;i<(halfseconds+1)*500000;i++) {
		uint32_t s=rd(d,0x1c);
		if ((s&1)==(unsigned)wanted) return 1;
		if (wanted && (s&2)) break;
		in(0x80);
	}
	return 0;
}
static int submit(struct drive *d,struct queue *q,struct sqe cmd)
{
	cmd.cid=++q->cid;
	q->sq[q->tail]=cmd;
	q->tail=(q->tail+1)%DEPTH;
	asm volatile("sfence" ::: "memory");
	wr(d,0x1000+2*q->id*d->doorbell,q->tail);
	volatile struct cqe *c=&q->cq[q->head];
	for (unsigned i=0;i<10000000;i++) {
		uint16_t status=c->status;
		if ((status&1)!=q->phase) {
			if (i<10000) asm volatile("pause");
			else in(0x80);
			continue;
		}
		asm volatile("lfence" ::: "memory");
		int ok=!(status>>1) && c->cid==cmd.cid && c->sqid==q->id && c->sqhead<DEPTH;
		if (++q->head==DEPTH) { q->head=0; q->phase^=1; }
		wr(d,0x1000+(2*q->id+1)*d->doorbell,q->head);
		return ok;
	}
	return 0;
}
static int move(struct drive *d,uint8_t op,uint64_t lba,unsigned n)
{
	uint64_t at=(uintptr_t)d->buffer,rest=n<=8 ? 0 : n<=16 ? at+4096 : (uintptr_t)(d->list+1);
	return submit(d,&d->io,(struct sqe){.opcode=op,.nsid=d->nsid,.prp1=at,.prp2=rest,
		.cdw={(uint32_t)lba,(uint32_t)(lba>>32),n-1}});
}
static int nvme_read(unsigned unit,uint64_t lba,void *dst,unsigned n)
{
	struct drive *d=drives+unit;
	if (lba>=d->sectors || n>d->sectors-lba || !move(d,2,lba,n)) {
		d->sectors=0;
		return -1;
	}
	__builtin_memcpy(dst,d->buffer,n*512);
	return 0;
}
static int nvme_write(unsigned unit,uint64_t lba,const void *src,unsigned n)
{
	struct drive *d=drives+unit;
	if (lba>=d->sectors || n>d->sectors-lba) return -1;
	__builtin_memcpy(d->buffer,src,n*512);
	if (!move(d,1,lba,n)) { d->sectors=0; return -1; }
	return 0;
}
static int nvme_flush(unsigned unit)
{
	struct drive *d=drives+unit;
	if (d->sectors && submit(d,&d->io,(struct sqe){.opcode=0,.nsid=d->nsid})) return 0;
	d->sectors=0;
	return -1;
}
void nvme_probe(const struct pcidev *dev)
{
	if (count==DRIVES) return;
	struct drive *d=drives+count;
	if (!d->buffer && !(d->buffer=alloc_block(BURST*512))) return;
	for (unsigned i=0;i<BURST/8;i++) d->list[i]=(uintptr_t)d->buffer+i*4096;
	uint8_t *id=d->buffer;
	uint32_t lo=pciread(dev,16);
	if ((lo&7)!=4) return;
	d->base=((uint64_t)pciread(dev,20)<<32)|(lo&~15u);
	if (!d->base || d->base>UINT64_MAX-0x100000 || !physical_window(d->base+0xfffff,1)) return;
	pcicommand(dev,2);
	uint64_t cap=rd(d,0)|((uint64_t)rd(d,4)<<32);
	if ((cap&65535)<DEPTH-1 || !(cap&(1ULL<<37)) || ((cap>>48)&15)) return;
	d->doorbell=4u<<((cap>>32)&15);
	uint32_t cc=rd(d,0x14);
	if (cc&1) wr(d,0x14,cc&~1u);
	if (!ready(d,0,(cap>>24)&255)) return;
	pcicommand(dev,4);
	wr(d,0x0c,UINT32_MAX);
	__builtin_memset(&d->admin,0,sizeof(d->admin)); __builtin_memset(&d->io,0,sizeof(d->io));
	d->admin.phase=d->io.phase=1; d->io.id=1;
	wr(d,0x24,((DEPTH-1)<<16)|(DEPTH-1));
	wr(d,0x28,(uintptr_t)d->admin.sq); wr(d,0x2c,0);
	wr(d,0x30,(uintptr_t)d->admin.cq); wr(d,0x34,0);
	wr(d,0x14,(4u<<20)|(6u<<16)|1);
	count++;
	if (!ready(d,1,(cap>>24)&255)) return;

	if (!submit(d,&d->admin,(struct sqe){.opcode=9,.cdw={7,0}}) ||
	    !submit(d,&d->admin,(struct sqe){.opcode=5,.prp1=(uintptr_t)d->io.cq,.cdw={((DEPTH-1)<<16)|1,1}}) ||
	    !submit(d,&d->admin,(struct sqe){.opcode=1,.prp1=(uintptr_t)d->io.sq,.cdw={((DEPTH-1)<<16)|1,0x10001}})) return;
	struct disk found={"nvme",0,nvme_read,nvme_write,nvme_flush,d-drives,"",BURST};
	if (!submit(d,&d->admin,(struct sqe){.opcode=6,.prp1=(uintptr_t)id,.cdw={1}})) return;
	__builtin_memcpy(found.model,id+24,40);
	if (id[77] && id[77]<4) found.burst=8u<<id[77];
	if (!submit(d,&d->admin,(struct sqe){.opcode=6,.prp1=(uintptr_t)id,.cdw={2}})) return;
	__builtin_memcpy(&d->nsid,id,4);
	if (!d->nsid || !submit(d,&d->admin,(struct sqe){.opcode=6,.nsid=d->nsid,.prp1=(uintptr_t)id})) return;
	unsigned format=id[26]&15;
	if ((id[26]&0x70) || format>id[25] || id[128+4*format] ||
	    id[129+4*format] || id[130+4*format]!=9 || (id[29]&7)) return;
	__builtin_memcpy(&d->sectors,id,8);
	if (!d->sectors) return;
	found.sectors=d->sectors;
	put("NVMe sectors="); hex(d->sectors); put("\n");
	probe_partitions(&found);
}
