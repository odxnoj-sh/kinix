#include "platform.h"
#include "k.h"
#include "gpt.h"

const uint8_t linux_fs[16]={0xaf,0x3d,0xc6,0x0f,0x83,0x84,0x72,0x47,0x8e,0x79,0x3d,0x69,0xd8,0x47,0x7d,0xe4};
const uint8_t bios_boot[16]={0x48,0x61,0x68,0x21,0x49,0x64,0x6f,0x6e,0x74,0x4e,0x65,0x65,0x64,0x45,0x46,0x49};
const uint8_t efi_system[16]={0x28,0x73,0x2a,0xc1,0x1f,0xf8,0xd2,0x11,0xba,0x4b,0x00,0xa0,0xc9,0x3e,0xc9,0x3b};
static const uint8_t swap[16]={0x6d,0xfd,0x57,0x06,0xab,0xa4,0xc4,0x43,0x84,0xe5,0x09,0x33,0xc8,0x4b,0x4f,0x4f};
static const uint8_t windows[16]={0xa2,0xa0,0xd0,0xeb,0xe5,0xb9,0x33,0x44,0x87,0xc0,0x68,0xb6,0xb7,0x26,0x99,0xc7};
static const uint8_t reserved[16]={0x16,0xe3,0xc9,0xe3,0x5c,0x0b,0xb8,0x4d,0x81,0x7d,0xf9,0x2d,0xf0,0x02,0x15,0xae};

static uint32_t crc32(uint32_t crc,const void *data,size_t n)
{
	const uint8_t *p=data;
	for (crc=~crc;n--;) {
		crc^=*p++;
		for (int bit=0;bit<8;bit++) crc=(crc>>1) ^ (0xedb88320u & -(crc&1));
	}
	return ~crc;
}
void guid(uint8_t *out)
{
	random_fill(out,16);
	out[7]=(out[7]&15)|64; out[8]=(out[8]&63)|128;
}
static const uint8_t unused[16];
static int load(const struct disk *disk,uint64_t where,struct gpt *g)
{
	uint8_t buf[512] __attribute__((aligned(8)));
	uint64_t last=disk->sectors-1;
	struct header *h=&g->h;
	if (disk->read(disk->unit,where,buf,1)<0) return 0;
	memcpy(h,buf,sizeof(*h));
	if (memcmp(h->signature,"EFI PART",8) || h->revision!=0x10000 || h->size<sizeof(*h) || h->size>512 ||
	    h->reserved || h->self!=where || h->alternate!=(where==1 ? last : 1) || h->first>h->last ||
	    h->last>=last || !h->entries || h->entries>8*ENTRIES || h->stride!=sizeof(struct part)) return 0;
	memset(buf+16,0,4);
	if (crc32(0,buf,h->size)!=h->crc) return 0;
	uint blocks=(h->entries+3)/4;
	if (h->table<2 || h->table>=last || blocks>last-h->table ||
	    (where==1 ? h->table+blocks>h->first : h->table<=h->last)) return 0;
	memset(g->part,0,sizeof(g->part));
	uint32_t crc=0;
	for (uint i=0,left=h->entries*sizeof(struct part);i<blocks;i++,left-=512) {
		if (disk->read(disk->unit,h->table+i,buf,1)<0) return 0;
		crc=crc32(crc,buf,left<512 ? left : 512);
		if (i<ENTRIES/4) memcpy(g->part+i*4,buf,512);
	}
	if (crc!=h->table_crc) return 0;
	for (uint i=0;i<ENTRIES;i++) {
		struct part *p=g->part+i;
		if (i>=h->entries || !memcmp(p->type,unused,16)) memset(p,0,sizeof(*p));
		else if (p->first<h->first || p->last>h->last || p->last<p->first) return 0;
	}
	return 1;
}
int gpt_read(const struct disk *disk,struct gpt *g)
{
	uint8_t mbr[512];
	if (disk->sectors<68 || disk->read(disk->unit,0,mbr,1)<0 || mbr[510]!=0x55 || mbr[511]!=0xaa) return 0;
	for (int i=0;i<4;i++) if (mbr[450+i*16]==0xee) return load(disk,1,g) || load(disk,disk->sectors-1,g);
	return 0;
}
void gpt_empty(const struct disk *disk,struct gpt *g)
{
	memset(g,0,sizeof(*g));
	g->h=(struct header){.signature="EFI PART",.revision=0x10000,.first=34,.last=disk->sectors-34};
	guid(g->h.guid);
}
int gpt_write(const struct disk *disk,struct gpt *g)
{
	uint64_t last=disk->sectors-1;
	struct header *h=&g->h;
	h->size=sizeof(*h); h->entries=ENTRIES; h->stride=sizeof(struct part);
	h->table_crc=crc32(0,g->part,sizeof(g->part));
	for (int backup=1;backup>=0;backup--) {
		uint8_t buf[512]={0};
		h->self=backup ? last : 1; h->alternate=backup ? 1 : last; h->table=backup ? last-32 : 2;
		h->crc=0; h->crc=crc32(0,h,sizeof(*h));
		memcpy(buf,h,sizeof(*h));
		for (uint i=0;i<32;i++) if (disk->write(disk->unit,h->table+i,g->part+i*4,1)<0) return -5;
		if (disk->write(disk->unit,h->self,buf,1)<0 || disk->flush(disk->unit)<0) return -5;
	}
	return 0;
}
int gpt_gap(const struct gpt *g,uint64_t at,uint64_t *first,uint64_t *sectors)
{
	*sectors=0;
	for (int i=-1;i<(int)ENTRIES;i++) {
		if (i>=0 && !g->part[i].last) continue;
		uint64_t from=i<0 ? g->h.first : g->part[i].last+1,to=g->h.last+1;
		for (uint j=0;j<ENTRIES;j++) {
			const struct part *p=g->part+j;
			if (p->last>=from && p->first<to) to=p->first>from ? p->first : from;
		}
		if (at ? at>=from && at<to : to-from>*sectors) { *first=from; *sectors=to-from; }
	}
	return *sectors!=0;
}
void gpt_name(struct part *p,const char *s)
{
	for (int i=0;i<36 && s[i];i++) p->name[i]=s[i];
}
int gpt_named(const struct part *p,const char *s)
{
	int i=0;
	while (i<36 && s[i] && p->name[i]==(uchar)s[i]) i++;
	return !s[i] && (i==36 || !p->name[i]);
}
static const char *kind(const struct part *p)
{
	static const struct { const uint8_t *type; const char *name; } kinds[]={{linux_fs,"Linux filesystem"},
		{efi_system,"EFI system"},{bios_boot,"BIOS boot"},{swap,"Linux swap"},{windows,"Windows data"},{reserved,"Windows reserved"}};
	if (gpt_named(p,"XII") && !memcmp(p->type,linux_fs,16)) return "XII";
	for (uint i=0;i<sizeof(kinds)/sizeof(*kinds);i++) if (!memcmp(p->type,kinds[i].type,16)) return kinds[i].name;
	return "other";
}
void partition_text(struct buf *b)
{
	static struct gpt g;
	const struct disk *disk;
	uint64_t first,sectors;
	for (uint n=0;(disk=disk_found(n));n++) {
		uint8_t mbr[512];
		if (!disk->sectors) continue;
		diskline(b,n+1,disk->sectors/2048,disk->name,disk->model);
		if (!gpt_read(disk,&g)) {
			if (!disk->read(disk->unit,0,mbr,1)) mbrlines(b,n+1,mbr);
			continue;
		}
		for (uint i=0;i<ENTRIES;i++) {
			const struct part *p=g.part+i;
			if (p->last) partline(b,n+1,i+1,(p->last-p->first+1)/2048,kind(p));
		}
		if (gpt_gap(&g,0,&first,&sectors) && sectors>=2048) partline(b,n+1,0,sectors/2048,"");
	}
}
