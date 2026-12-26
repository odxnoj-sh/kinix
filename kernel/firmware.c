#include "platform.h"
#include "k.h"
#include "pci.h"

struct rsdp {
	char signature[8];
	uint8_t sum, oem[6], revision;
	uint32_t rsdt, length;
	uint64_t xsdt;
	uint8_t extended_sum, reserved[3];
} __attribute__((packed));
struct header {
	char signature[4];
	uint32_t length;
	uint8_t revision, sum, oem[6], table_id[8], revisions[12];
} __attribute__((packed));
_Static_assert(sizeof(struct header)==36,"ACPI header");
static uint64_t root;
static unsigned stride;
static int same(const char *a,const char *b,size_t n)
{
	for (size_t i=0;i<n;i++) if (a[i]!=b[i]) return 0;
	return 1;
}
static uint16_t inw(uint16_t port)
{
	uint16_t value;
	asm volatile("inw %w1,%0":"=a"(value):"Nd"(port));
	return value;
}
static void outw(uint16_t port,uint16_t value) { asm volatile("outw %0,%w1"::"a"(value),"Nd"(port)); }
static uint8_t sum(const uint8_t *p,size_t n)
{
	uint8_t s=0;
	while (n--) s+=*p++;
	return s;
}
void firmware_root(const void *bytes,size_t n)
{
	const struct rsdp *r=bytes;
	if (n<20 || !same(r->signature,"RSD PTR ",8) || sum(bytes,20)) return;
	if (r->revision>=2 && n>=sizeof(*r) && r->length>=sizeof(*r) &&
	    r->length<=n && !sum(bytes,r->length) && r->xsdt) {
		root=r->xsdt; stride=8;
	} else if (!root && r->rsdt) {
		root=r->rsdt; stride=4;
	}
}
static int copy_phys(uint64_t addr,void *dest,size_t n)
{
	uint8_t *d=dest;
	if (addr+n<addr) return 0;
	while (n) {
		const uint8_t *p=physical_window(addr,0);
		if (!p) return 0;
		size_t count=4096-(addr&4095);
		if (count>n) count=n;
		for (size_t i=0;i<count;i++) *d++=p[i];
		addr+=count; n-=count;
	}
	return 1;
}
static int valid_table(uint64_t addr,struct header *h)
{
	if (!addr || !copy_phys(addr,h,sizeof(*h)) || h->length<sizeof(*h) ||
	    h->length>1024*1024 || addr+h->length<addr) return 0;
	uint8_t s=0;
	size_t n=h->length;
	while (n) {
		const uint8_t *p=physical_window(addr,0);
		if (!p) return 0;
		size_t count=4096-(addr&4095);
		if (count>n) count=n;
		s+=sum(p,count);
		addr+=count; n-=count;
	}
	return !s;
}
static void madt(uint64_t addr,uint32_t length)
{
	if (length<44) return;
	unsigned cpus=0,ioapics=0;
	for (size_t off=44;off<length;) {
		uint8_t h[2];
		if (length-off<2 || !copy_phys(addr+off,h,2) || h[1]<2 || h[1]>length-off) return;
		uint32_t cpu[2];
		if ((h[0]==0 && h[1]>=8) || (h[0]==9 && h[1]>=16)) {
			if (!copy_phys(addr+off+(h[0]?4:0),cpu,sizeof(cpu))) return;
			if (cpu[1]&1) { cpu_add(h[0] ? cpu[0] : cpu[0]>>24); cpus++; }
		} else if (h[0]==1 && h[1]>=12) {
			uint32_t io[2];
			if (!copy_phys(addr+off+4,io,sizeof(io))) return;
			irq_controller(io[0],io[1]); ioapics++;
		} else if (h[0]==2 && h[1]>=10) {
			struct { uint8_t bus,src; uint32_t gsi; uint16_t flags; } __attribute__((packed)) iso;
			if (!copy_phys(addr+off+2,&iso,sizeof(iso))) return;
			if (!iso.bus) irq_override(iso.src,iso.gsi,iso.flags);
		}
		off+=h[1];
	}
	put("ACPI CPUs="); hex(cpus); put(" IOAPICs="); hex(ioapics); put("\n");
}
uint16_t pm_timer;
static uint32_t pm_control[2],smi_port,smi_enable;
static int sleep_type[2]={-1,-1};
static void find_sleep(uint32_t dsdt)
{
	struct header h;
	uint8_t p[24];
	if (!valid_table(dsdt,&h)) return;
	for (uint32_t i=sizeof(h);i+sizeof(p)<=h.length;i++) {
		if (!copy_phys(dsdt+i,p,4)) return;
		if (!same((char *)p,"_S5_",4) || !copy_phys(dsdt+i+4,p,16) || p[0]!=0x12) continue;
		unsigned at=2+(p[1]>>6)+1;
		for (int k=0;k<2;k++) {
			if (p[at]==0x0a) at++;
			sleep_type[k]=p[at++]&7;
		}
		return;
	}
}
static void fadt(uint64_t addr,uint32_t length)
{
	uint32_t f[29];
	if (length<sizeof(f) || !copy_phys(addr,f,sizeof(f))) return;
	pm_timer=f[19]; pm_control[0]=f[16]; pm_control[1]=f[17];
	smi_port=f[12]; smi_enable=f[13]&255;
	find_sleep(f[10]);
}
void power_off(void)
{
	if (sleep_type[0]<0 || !pm_control[0]) return;
	if (!(inw(pm_control[0])&1) && smi_port && smi_enable) {
		out(smi_port,smi_enable);
		for (int i=0;i<300 && !(inw(pm_control[0])&1);i++) delay(10000);
	}
	for (int i=0;i<2;i++) if (pm_control[i]) outw(pm_control[i],(inw(pm_control[i])&0xc3ff)|sleep_type[i]<<10|1<<13);
	delay(1000000);
}
void probe_disks(void)
{
	for (const struct pcidev *d=pcidevs;d<pcidevs+pcicount;d++) {
		if (d->class!=0x010802 && d->class!=0x010601 && (d->class>>8)!=0x0101 && d->class!=0x0c0330) continue;
		put("PCI class="); hex(d->class); put(" sbdf=");
		hex(d->bus<<8|d->slot<<3|d->fn); put("\n");
		if ((d->class>>8)==0x0101) ide_probe();
		if (d->class==0x010601) ahci_probe(d);
		if (d->class==0x010802) nvme_probe(d);
	}
}
static void acpi(void)
{
	struct header h;
	if (!root || !valid_table(root,&h) || !same(h.signature,stride==8?"XSDT":"RSDT",4) ||
	    (h.length-sizeof(h))%stride) return;
	uint32_t length=h.length;
	for (size_t off=sizeof(h);off<length;off+=stride) {
		uint64_t addr=0;
		if (!copy_phys(root+off,&addr,stride) || !valid_table(addr,&h)) continue;
		if (same(h.signature,"APIC",4)) madt(addr,h.length);
		if (same(h.signature,"FACP",4)) fadt(addr,h.length);
	}
}
void discover_firmware(void)
{
	acpi();
	probe_disks();
}
