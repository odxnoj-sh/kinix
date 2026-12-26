#include "platform.h"

#define UNITS 32
#define LUNS 8
enum { GONE, WAITING, READY };
enum { NOT_READY=2, ILLEGAL=5, ATTENTION=6, STARTING=4, CHANGED=0x28 };

struct __attribute__((packed)) wrapper { uint32_t signature,tag,length; uint8_t flags,lun,size,cdb[16]; };
struct __attribute__((packed)) result { uint32_t signature,tag,residue; uint8_t code; };
_Static_assert(sizeof(struct wrapper)==31 && sizeof(struct result)==13,"bulk-only transport");
static struct unit {
	int state;
	unsigned id,dev,lun;
	uint64_t sectors,at;
	char model[41];
} units[UNITS];
static uint8_t *data;
static uint8_t sense[18] __attribute__((aligned(64)));
static union { struct wrapper command; struct result result; } wire __attribute__((aligned(64)));
static uint32_t tag;
static int moved;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0]<<24|p[1]<<16|p[2]<<8|p[3]; }
static void putbe(uint8_t *p,uint64_t v,int n) { while (n--) { p[n]=v; v>>=8; } }
static void lose(struct unit *u)
{
	if (u->state==READY) disk_gone("usb",u->id);
	u->state=GONE;
}
static int transact(struct unit *u,const uint8_t *cdb,int in,void *buf,unsigned n)
{
	wire.command=(struct wrapper){0x43425355,++tag,n,in?128:0,u->lun,cdb[0]<0x20 ? 6 : cdb[0]<0x80 ? 10 : 16,{0}};
	__builtin_memcpy(wire.command.cdb,cdb,wire.command.size);
	moved=0;
	int got=usb_bulk(u->dev,0,&wire,sizeof(wire.command));
	if (got==sizeof(wire.command) && n) moved=got=usb_bulk(u->dev,in,buf,n);
	if (got!=USB_FAILED) got=usb_bulk(u->dev,1,&wire,sizeof(wire.result));
	if (got==USB_STALLED) got=usb_bulk(u->dev,1,&wire,sizeof(wire.result));
	if (got==sizeof(wire.result) && wire.result.signature==0x53425355 && wire.result.tag==tag && wire.result.code<2)
		return !wire.result.code;
	lose(u);
	return -1;
}
static int trouble(struct unit *u)
{
	return transact(u,(const uint8_t[16]){3,0,0,0,sizeof(sense)},1,sense,sizeof(sense))>0 ? sense[2]&15 : -1;
}
static int transfer(unsigned id,uint64_t lba,unsigned n,int in)
{
	struct unit *u=units+id%UNITS;
	uint8_t cdb[16]={0};
	if (u->id!=id || u->state!=READY || lba>=u->sectors || n>u->sectors-lba) return -1;
	if ((lba+n)>>32) { cdb[0]=in ? 0x88 : 0x8a; putbe(cdb+2,lba,8); putbe(cdb+10,n,4); }
	else { cdb[0]=in ? 0x28 : 0x2a; putbe(cdb+2,lba,4); putbe(cdb+7,n,2); }
	for (int i=0;i<4;i++) {
		int rc=transact(u,cdb,in,data,n*512);
		if (rc>0 && moved==(int)n*512) return 0;
		if (rc<0) return -1;
		if (!rc && trouble(u)==ATTENTION && sense[12]==CHANGED) lose(u);
		if (u->state!=READY) return -1;
	}
	return -1;
}
static int usbdisk_read(unsigned id,uint64_t lba,void *dst,unsigned n)
{
	if (transfer(id,lba,n,1)) return -1;
	__builtin_memcpy(dst,data,n*512);
	return 0;
}
static int usbdisk_write(unsigned id,uint64_t lba,const void *src,unsigned n)
{
	__builtin_memcpy(data,src,n*512);
	return transfer(id,lba,n,0);
}
static int usbdisk_flush(unsigned id)
{
	struct unit *u=units+id%UNITS;
	if (u->id!=id || u->state!=READY) return -1;
	int rc=transact(u,(const uint8_t[16]){0x35},0,0,0);
	return rc>0 || (!rc && trouble(u)==ILLEGAL) ? 0 : -1;
}
static int spinning(struct unit *u)
{
	for (int i=0;i<4;i++) {
		int rc=transact(u,(const uint8_t[16]){0},0,0,0);
		if (rc) return rc>0;
		int key=trouble(u);
		if (key==NOT_READY && sense[12]==STARTING && sense[13]==2)
			transact(u,(const uint8_t[16]){0x1b,1,0,0,1},0,0,0);
		if (key!=ATTENTION) return 0;
	}
	return 0;
}
static void open(struct unit *u)
{
	uint32_t block;
	u->at=kernel_ticks()+100;
	if (!spinning(u) || transact(u,(const uint8_t[16]){0x25},1,data,8)<=0) return;
	u->sectors=be32(data)+1ULL; block=be32(data+4);
	if (u->sectors>>32) {
		if (transact(u,(const uint8_t[16]){[0]=0x9e,[1]=0x10,[13]=32},1,data,32)<=0) return;
		u->sectors=((uint64_t)be32(data)<<32|be32(data+4))+1; block=be32(data+8);
	}
	if (block!=512) { put("USB disk without 512-byte blocks ignored\n"); u->state=GONE; return; }
	u->state=READY;
	struct disk found={"usb",u->sectors,usbdisk_read,usbdisk_write,usbdisk_flush,u->id,"",BURST};
	__builtin_memcpy(found.model,u->model,sizeof(found.model));
	probe_partitions(&found);
}
void usbdisk_add(unsigned dev,unsigned luns)
{
	if (!data && !(data=alloc_block(BURST*512))) return;
	for (unsigned lun=0;lun<luns && lun<LUNS;lun++) {
		struct unit *u=units;
		while (u<units+UNITS && u->state!=GONE) u++;
		if (u==units+UNITS) return;
		*u=(struct unit){WAITING,u->id ? u->id+UNITS : UNITS+u-units,dev,lun,0,0,""};
		if (transact(u,(const uint8_t[16]){0x12,0,0,0,36},1,data,36)<=0 || (data[0]&31)) { u->state=GONE; continue; }
		__builtin_memcpy(u->model,data+8,8);
		u->model[8]=' ';
		__builtin_memcpy(u->model+9,data+16,16);
		open(u);
	}
}
void usbdisk_remove(unsigned dev)
{
	for (struct unit *u=units;u<units+UNITS;u++) if (u->state!=GONE && u->dev==dev) lose(u);
}
void usbdisk_poll(void)
{
	for (struct unit *u=units;u<units+UNITS;u++) if (u->state==WAITING && kernel_ticks()>=u->at) open(u);
}
