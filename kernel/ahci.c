#include "platform.h"
#include "k.h"
#include "pci.h"


struct command {
	uint16_t flags, prdtl;
	volatile uint32_t transferred;
	uint64_t table;
	uint32_t reserved[4];
};
struct table {
	uint8_t fis[64], atapi[16], reserved[48];
	uint64_t address;
	uint32_t zero, count;
};
_Static_assert(sizeof(struct command)==32 && sizeof(struct table)==144,"AHCI descriptors");
#define DRIVES 8
static struct drive {
	struct command slots[32] __attribute__((aligned(4096)));
	uint8_t received[256] __attribute__((aligned(256)));
	struct table table __attribute__((aligned(128)));
	uint16_t *sector;
	uint64_t port,capacity;
} drives[DRIVES];
static unsigned count;

static uint32_t reg(uint64_t addr)
{
	volatile uint32_t *p=physical_window(addr,1);
	return *p;
}
static void write32(uint64_t addr,uint32_t value)
{
	volatile uint32_t *p=physical_window(addr,1);
	*p=value;
}
static int wait_clear(uint64_t addr,uint32_t mask)
{
	for (unsigned i=0;i<10000000;i++) {
		if (!(reg(addr)&mask)) return 1;
		if (i<10000) asm volatile("pause");
		else in(0x80);
	}
	return 0;
}
static int stop(uint64_t port)
{
	write32(port+0x18,reg(port+0x18)&~1u);
	if (!wait_clear(port+0x18,1u<<15)) return 0;
	write32(port+0x18,reg(port+0x18)&~16u);
	return wait_clear(port+0x18,1u<<14);
}
static int transfer(struct drive *d,uint8_t op,uint64_t lba,unsigned n)
{
	uint64_t port=d->port;
	if (reg(port+0x38) || reg(port+0x34) || !wait_clear(port+0x20,0x88)) return 0;
	for (size_t i=0;i<64;i++) d->table.fis[i]=0;
	d->table.fis[0]=0x27; d->table.fis[1]=0x80; d->table.fis[2]=op;
	if (op==0x25 || op==0x35) {
		d->table.fis[7]=0x40;
		for (size_t i=0;i<6;i++) d->table.fis[(i<3?4:5)+i]=lba>>(8*i);
		d->table.fis[12]=n;
	}
	d->table.address=(uintptr_t)d->sector; d->table.count=n*512-1;
	d->slots[0]=(struct command){.flags=5|(op==0x35 ? 64 : 0),.prdtl=(op!=0xea),.table=(uintptr_t)&d->table};
	write32(port+0x10,0xffffffff);
	asm volatile("mfence" ::: "memory");
	write32(port+0x38,1);
	if (!wait_clear(port+0x38,1) || (reg(port+0x10)&(1u<<30)) || (reg(port+0x20)&1)) return 0;
	asm volatile("lfence" ::: "memory");
	return d->slots[0].transferred==(op==0xea ? 0u : n*512);
}
static int sata_read(unsigned unit,uint64_t lba,void *dst,unsigned n)
{
	struct drive *d=drives+unit;
	if (lba>=d->capacity || n>d->capacity-lba) return -1;
	if (!transfer(d,0x25,lba,n)) { d->capacity=0; return -1; }
	__builtin_memcpy(dst,d->sector,n*512);
	return 0;
}
static int sata_write(unsigned unit,uint64_t lba,const void *src,unsigned n)
{
	struct drive *d=drives+unit;
	if (lba>=d->capacity || n>d->capacity-lba) return -1;
	__builtin_memcpy(d->sector,src,n*512);
	if (!transfer(d,0x35,lba,n)) { d->capacity=0; return -1; }
	return 0;
}
static int sata_flush(unsigned unit)
{
	struct drive *d=drives+unit;
	if (d->capacity && transfer(d,0xea,0,1)) return 0;
	d->capacity=0;
	return -1;
}
static int disk(struct drive *d)
{
	uint64_t port=d->port;
	const uint16_t *id=d->sector;
	write32(port+0x14,0);
	write32(port,(uintptr_t)d->slots); write32(port+4,0);
	write32(port+8,(uintptr_t)d->received); write32(port+12,0);
	write32(port+0x30,0xffffffff);
	write32(port+0x18,reg(port+0x18)|16);
	write32(port+0x18,reg(port+0x18)|1);
	if (!transfer(d,0xec,0,1) || (id[83]&0xc400)!=0x4400 ||
	    ((id[106]&0xd000)==0x5000 && (id[117]!=256 || id[118]))) return 0;
	uint64_t n=0;
	for (int j=3;j>=0;j--) n=(n<<16)|id[100+j];
	if (!n || n>(1ULL<<48)) return 0;
	d->capacity=n;
	put("AHCI sectors="); hex(n); put("\n");
	struct disk found={"ahci",n,sata_read,(id[83]&(1u<<13)) ? sata_write : NULL,sata_flush,d-drives,"",BURST};
	atastring(id,found.model);
	probe_partitions(&found);
	return 1;
}
void ahci_probe(const struct pcidev *dev)
{
	uint32_t bar=pciread(dev,36);
	if (!(bar&~15u) || (bar&7)) return;
	pcicommand(dev,2);
	uint64_t base=bar&~15u;
	if (!physical_window(base+0x10ff,1)) return;
	if (reg(base+0x24)&1) {
		write32(base+0x28,reg(base+0x28)|2);
		if (!wait_clear(base+0x28,0x11)) return;
	}
	write32(base+4,(reg(base+4)|(1u<<31))&~2u);
	if (!(reg(base+4)&(1u<<31))) return;
	uint32_t ports=reg(base+12);
	for (unsigned i=0;i<32 && count<DRIVES;i++) {
		if (!(ports&(1u<<i))) continue;
		uint64_t port=base+0x100+i*128;
		if ((reg(port+0x28)&0xf0f)!=0x103 || reg(port+0x24)!=0x101 ||
		    reg(port+0x38) || reg(port+0x34) || !stop(port)) continue;
		if (!drives[count].sector && !(drives[count].sector=alloc_block(BURST*512))) return;
		pcicommand(dev,4);
		drives[count].port=port;
		if (disk(drives+count)) count++;
		else if (!stop(port)) return;
	}
}
