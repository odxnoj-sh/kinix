#include "platform.h"
#include "k.h"
#include "minixfs.h"
#include "gpt.h"

#define ALIGN 2048u
#define SPARE 8192u
#define ROOT_MAX 134217728u
#define EFI_PREFIX "(,gpt128)/boot"

static const struct disk *disk;
static uint64_t installbase;

int vfsmeta(int node,struct vfsmeta *m)
{
	struct minixino ino;
	if (minixinode(live_root(),node,&ino)<0) return -1;
	int type=ino.mode&0170000;
	*m=(struct vfsmeta){type==0040000 ? DIR : type==0100000 ? REG : type==0010000 ? FIFO : LNK,ino.mode&07777,ino.size,
		ino.uid,ino.gid,ino.atime,ino.mtime,ino.ctime};
	return 0;
}
int vfsdir(int dir,int index,char *name,int *node)
{
	struct minixino ino;
	uchar ent[64];
	if (minixinode(live_root(),dir,&ino)<0) return -5;
	for (uint off=0;off<ino.size;off+=64) {
		if (minixread(live_root(),&ino,off,ent,64)!=64) return -5;
		memcpy(node,ent,4); memcpy(name,ent+4,60); name[60]=0;
		if (!*node || eq(name,".") || eq(name,"..")) continue;
		if (!index--) return 1;
	}
	return 0;
}
int contents(int node,uint off,void *dst,uint n)
{
	struct minixino ino;
	if (minixinode(live_root(),node,&ino)<0) return -1;
	return minixread(live_root(),&ino,off,dst,n);
}
static uchar cached[256][512];
static uint owner[256];
static uchar state[256];
static int writeback(uint i)
{
	uint n=1;
	if (state[i]<2) return 0;
	while (i+n<256 && n<8 && state[i+n]==2 && owner[i+n]==owner[i]+n) n++;
	if (disk->write(disk->unit,installbase+owner[i],cached[i],n)<0) return -5;
	memset(state+i,1,n);
	return 0;
}
static int rootread(uint lba,void *dst)
{
	uint i=lba%256;
	if (!state[i] || owner[i]!=lba) {
		if (writeback(i)<0) return -5;
		state[i]=0;
		if (disk->read(disk->unit,installbase+lba,cached[i],1)<0) return -5;
		owner[i]=lba; state[i]=1;
	}
	memcpy(dst,cached[i],512);
	return 0;
}
static int rootwrite(uint lba,const void *src)
{
	uint i=lba%256;
	if (owner[i]!=lba && writeback(i)<0) return -5;
	memcpy(cached[i],src,512);
	owner[i]=lba; state[i]=2;
	return 0;
}
static int rootsync(void)
{
	for (uint i=0;i<256;i++) if (writeback(i)<0) return -5;
	return 0;
}
static int copyfile(const char *path,uint64_t lba)
{
	struct vfsmeta m;
	uchar buf[512];
	int node=file_inode(path);
	if (node<0 || vfsmeta(node,&m)<0) return -2;
	for (uint off=0;off<m.size;off+=512) {
		memset(buf,0,512);
		if (contents(node,off,buf,512)<0 || disk->write(disk->unit,lba++,buf,1)<0) return -5;
	}
	return 0;
}
static int patch(uint64_t lba,uint off,const void *src,uint n)
{
	uchar buf[1024];
	lba+=off/512; off%=512;
	if (disk->read(disk->unit,lba,buf,2)<0) return -5;
	memcpy(buf+off,src,n);
	return disk->write(disk->unit,lba,buf,2)<0 ? -5 : 0;
}
static int efi_root(uint64_t lba,uint sectors,uint number)
{
	uchar buf[1024];
	char path[sizeof(EFI_PREFIX)]={0};
	struct buf b={path,0,sizeof(path)};
	word(&b,"(,gpt"); num(&b,number); word(&b,")/boot");
	for (uint i=0;i+1<sectors;i++) {
		if (disk->read(disk->unit,lba+i,buf,2)<0) return -5;
		for (uint off=0;off<512;off++) if (!memcmp(buf+off,EFI_PREFIX,sizeof(EFI_PREFIX)))
			return patch(lba+i,off,path,sizeof(path));
	}
	return -2;
}
static int writembr(uint64_t core,int whole)
{
	uchar mbr[512],old[512];
	int node=file_inode("/boot/mbr.img");
	if (node<0 || contents(node,0,mbr,512)!=512) return -2;
	memcpy(mbr+0x5c,&core,8);
	if (whole) {
		uint last=disk->sectors-1>UINT32_MAX ? UINT32_MAX : disk->sectors-1,first=1;
		memset(mbr+446,0,64);
		memcpy(mbr+447,"\0\2\0\xee\xff\xff\xff",7);
		memcpy(mbr+454,&first,4); memcpy(mbr+458,&last,4);
	} else {
		if (disk->read(disk->unit,0,old,1)<0) return -5;
		memcpy(mbr+440,old+440,72);
	}
	return disk->write(disk->unit,0,mbr,1)<0 ? -5 : 0;
}
static int droppart(struct gpt *g,uint number,uint64_t *at)
{
	if (number>ENTRIES || !g->part[number-1].last) return -2;
	*at=g->part[number-1].first;
	int ours=gpt_named(g->part+number-1,"XII");
	uint64_t next=*at;
	memset(g->part+number-1,0,sizeof(struct part));
	for (uint i=0;ours && i<ENTRIES;i++) if (g->part[i].last+1==next && gpt_named(g->part+i,"XII boot")) {
		next=g->part[i].first;
		memset(g->part+i,0,sizeof(struct part));
		i=~0u;
	}
	return 0;
}
static int addpart(struct gpt *g,const uint8_t *type,const char *name,uint64_t first,uint64_t sectors)
{
	uint i=0;
	while (i<ENTRIES && g->part[i].last) i++;
	if (i==ENTRIES) return -28;
	struct part *p=g->part+i;
	memcpy(p->type,type,16);
	guid(p->guid);
	p->first=first; p->last=first+sectors-1;
	gpt_name(p,name);
	return i+1;
}
int installrun(uint target,uint part,uint mib)
{
	static uchar marker[512]="XII-AMD64FS1";
	static const uchar zero[512];
	static struct gpt g;
	struct vfsmeta m;
	uint64_t first,sectors,at=0;
	uint inodes,zones;
	int whole=!part,node=file_inode("/boot/efi.img");
	if (!live_root()) return -16;
	if (node<0 || vfsmeta(node,&m)<0) return -2;
	disk=disk_found((target&~INSTALL_CHECK)-1);
	if (!disk || !disk->sectors) return -19;
	if (disk->sectors<ALIGN) return -28;
	if (whole) gpt_empty(disk,&g);
	else if (!gpt_read(disk,&g) || g.h.entries!=ENTRIES || g.h.first<34 || g.h.last>disk->sectors-34) return -22;
	if (part && part!=INSTALL_FREE && droppart(&g,part,&at)<0) return -2;
	if (!gpt_gap(&g,at,&first,&sectors) || minixusage(live_root(),&inodes,&zones)<0) return -28;
	uint efisize=(m.size/512+ALIGN-1)&-ALIGN,need=live_root()->zones-zones+SPARE;
	uint64_t core=(first+ALIGN-1)&~(uint64_t)(ALIGN-1),efipart=core+ALIGN,root=efipart+efisize,end=first+sectors;
	if (end<root+need*2+LOG_SECTORS) return -28;
	uint64_t blocks=(end-root-LOG_SECTORS)/2;
	if (blocks>ROOT_MAX) blocks=ROOT_MAX;
	if (mib && (mib>blocks/1024 || mib*1024<need)) return -28;
	if (mib) blocks=mib*1024;
	int slot=addpart(&g,bios_boot,"XII boot",core,ALIGN);
	if (slot>0) slot=addpart(&g,efi_system,"XII boot",efipart,efisize);
	if (slot>0) slot=addpart(&g,linux_fs,"XII",root,blocks*2+LOG_SECTORS);
	if (slot<0) return slot;
	if (target&INSTALL_CHECK) return blocks/1024;

	uint log=blocks*2;
	uint64_t next=core+1;
	uchar index=slot-1;
	installbase=root;
	memcpy(marker+20,&log,4);
	if (whole && (disk->write(disk->unit,0,zero,1)<0 || disk->write(disk->unit,1,zero,1)<0 ||
	    disk->write(disk->unit,disk->sectors-1,zero,1)<0)) return -5;
	memset(state,0,sizeof(state));
	int rc=formatroot(blocks,rootread,rootwrite);
	if (!rc) rc=rootwrite(0,marker);
	if (!rc) rc=rootwrite(log,zero);
	if (!rc) rc=rootsync();
	if (!rc) rc=copyfile("/boot/bios.img",core);
	if (!rc) rc=patch(core,0x1f4,&next,8);
	if (!rc) rc=patch(core,0x21a,&index,1);
	if (!rc) rc=copyfile("/boot/efi.img",efipart);
	if (!rc) rc=efi_root(efipart,efisize,slot);
	if (!rc) rc=disk->flush(disk->unit);
	if (!rc) rc=gpt_write(disk,&g);
	if (!rc && (whole || !efi)) rc=writembr(core,whole);
	return rc ? rc : disk->flush(disk->unit);
}
