#include "platform.h"
#include "../abi.h"
#include "minixfs.h"
#include "gpt.h"

#define GROUP 1024u
#define RECORD 9u
#define LINES 2048u
#define LOG_MAGIC 0x324a584du
static struct disk probed,drive;
static uint64_t offset,mounted_offset;
static struct minixfs mounted;
#define STAGED 128
static uint staged[STAGED];
static uint8_t pending[STAGED][512];
static size_t changes;
static uint8_t (*group)[512];
static uint16_t slots[4*GROUP];
static uint grouped,journal;
static uint64_t grouped_at;
static union {
	struct { uint magic,count,check,sector[GROUP]; };
	uint8_t raw[RECORD*512];
} record;
_Static_assert(sizeof(record)==RECORD*512 && RECORD+GROUP<=LOG_SECTORS,"journal layout");
static struct { uint tag; uint8_t (*data)[512]; } cache[LINES];
static uint cached;
static int direct;
static uint8_t marked;
static uint *orphan_ids;
static int orphan_slots;
static size_t orphan_count;
static const char *rootdevice="none";

static uint16_t *slot_of(uint sector)
{
	uint i=sector*2654435761u>>20;
	while (slots[i] && record.sector[slots[i]-1]!=sector) i=(i+1)%(4*GROUP);
	return slots+i;
}
static const uint8_t *ram_peek(uint64_t);
static void ram_trim(uint,const uint8_t *);
static int fill(uint line)
{
	static uint8_t ahead[BURST*512];
	static uint next;
	uint n=line==next ? drive.burst : 8,left=mounted.sectors-line*8;
	if (n>left) n=left;
	if (drive.read(drive.unit,mounted_offset+line*8,ahead,n)<0) return -5;
	next=line+n/8;
	for (uint i=0;i<n;i+=8,line++) {
		uint at=line%LINES;
		if (!cache[at].data) {
			if (free_bytes()>=total_bytes()/16) cache[at].data=(uint8_t (*)[512])alloc_table();
			if (!cache[at].data) break;
			cached++;
		}
		__builtin_memcpy(cache[at].data,ahead+i*512,4096);
		cache[at].tag=line+1;
	}
	return 0;
}
static const uint8_t *mounted_peek(uint lba)
{
	if (lba>=mounted.sectors) return 0;
	for (size_t i=0;i<changes;i++) if (staged[i]==lba) return pending[i];
	if (direct) return ram_peek(mounted_offset+lba);
	uint at=*slot_of(lba),line=lba/8;
	if (at) return group[at-1];
	if (cache[line%LINES].tag!=line+1 && (fill(line) || cache[line%LINES].tag!=line+1)) return 0;
	return cache[line%LINES].data[lba%8];
}
static int mounted_sector(uint lba,void *dst)
{
	const uint8_t *at=mounted_peek(lba);
	if (lba>=mounted.sectors) return -5;
	if (!at) return drive.read(drive.unit,mounted_offset+lba,dst,1)<0 ? -5 : 0;
	__builtin_memcpy(dst,at,512);
	return 0;
}
static void forget(void) { for (uint i=0;i<LINES;i++) cache[i].tag=0; }
uint64_t cached_bytes(void) { return cached*4096ULL; }
static int stage(uint lba,const void *src)
{
	if (lba<2 || lba>=mounted.sectors) return -5;
	size_t i=0;
	while (i<changes && staged[i]!=lba) i++;
	if (i==STAGED) return -28;
	if (i==changes) changes++;
	staged[i]=lba;
	__builtin_memcpy(pending[i],src,512);
	return 0;
}
static int amd64fsmark(const uint8_t *mark)
{
	static const char cur[16]={'X','I','I','-','A','M','D','6','4','F','S','1',0,0,0,0};
	return __builtin_memcmp(mark,cur,16);
}
static int write_run(uint sector,const uint8_t *src,uint n)
{
	for (uint k;n;sector+=k,src+=k*512,n-=k) {
		k=n>drive.burst ? drive.burst : n;
		if (drive.write(drive.unit,mounted_offset+sector,src,k)<0) return -5;
	}
	return 0;
}
static int barrier(void) { return drive.flush && drive.flush(drive.unit)<0 ? -5 : 0; }
static int marker_write(uint8_t state)
{
	uint8_t mark[512];
	if (marked==state) return 0;
	if (drive.read(drive.unit,mounted_offset,mark,1)<0 || amd64fsmark(mark)) return -5;
	mark[16]=state;
	if (drive.write(drive.unit,mounted_offset,mark,1)<0 || barrier()) return -5;
	marked=state;
	return 0;
}
static uint record_sum(void)
{
	const uint *data=(const uint *)group;
	uint sum=2166136261u^record.count;
	for (uint i=0;i<record.count;i++) sum=(sum^record.sector[i])*16777619u;
	for (uint i=0;i<record.count*128;i++) sum=(sum^data[i])*16777619u;
	return sum;
}
static int write_group(void)
{
	for (uint i=0,n;i<record.count;i+=n) {
		for (n=1;i+n<record.count && record.sector[i+n]==record.sector[i]+n;n++);
		if (write_run(record.sector[i],group[i],n)) return -5;
	}
	return 0;
}
int file_sync(void)
{
	if (!mounted.write) return grouped ? -5 : 0;
	int rc=orphan_count ? marker_write(1) : 0;
	if (!rc && grouped) {
		record.magic=LOG_MAGIC; record.count=grouped; record.check=record_sum();
		if (journal) {
			rc=write_run(journal+RECORD,group[0],grouped);
			if (!rc) rc=write_run(journal,record.raw,RECORD);
			if (!rc) rc=barrier();
		}
		if (!rc) rc=write_group();
		if (!rc && journal) rc=barrier();
	}
	if (!rc && !orphan_count) rc=marker_write(0);
	if (rc) { mounted.write=0; put("disk write failed; root is read-only\n"); return rc; }
	for (uint i=0;i<grouped;i++) {
		uint line=record.sector[i]/8;
		if (cache[line%LINES].tag==line+1) __builtin_memcpy(cache[line%LINES].data[record.sector[i]%8],group[i],512);
	}
	__builtin_memset(slots,0,sizeof(slots));
	grouped=0;
	return 0;
}
void storage_commit(unsigned age)
{
	if (grouped && mounted.write && kernel_ticks()-grouped_at>=age) file_sync();
}
static int commit(int rc)
{
	if (direct && rc>=0 && changes) {
		if (free_bytes()<(changes+2)*4096) rc=-28;
		for (size_t i=0;rc>=0 && i<changes;i++) if (drive.write(drive.unit,mounted_offset+staged[i],pending[i],1)<0) rc=-5;
		for (size_t i=0;rc>=0 && i<changes;i++) ram_trim(staged[i],pending[i]);
	} else if (rc>=0 && changes) {
		rc=grouped+changes>GROUP ? file_sync() : 0;
		if (!grouped) grouped_at=kernel_ticks();
		for (size_t i=0;!rc && i<changes;i++) {
			uint16_t *at=slot_of(staged[i]);
			if (!*at) { record.sector[grouped]=staged[i]; *at=++grouped; }
			__builtin_memcpy(group[*at-1],pending[i],512);
		}
	}
	changes=0;
	return rc;
}
static int replay(void)
{
	if (drive.read(drive.unit,mounted_offset+journal,record.raw,8)<0 ||
	    drive.read(drive.unit,mounted_offset+journal+8,record.raw+4096,1)<0) return -5;
	if (record.magic!=LOG_MAGIC || !record.count || record.count>GROUP) return 0;
	for (uint i=0;i<record.count;i++) {
		if (record.sector[i]<2 || record.sector[i]>=journal) return 0;
		if (drive.read(drive.unit,mounted_offset+journal+RECORD+i,group[i],1)<0) return -5;
	}
	if (record.check!=record_sum()) return 0;
	if (write_group() || barrier()) return -5;
	forget();
	return 0;
}
static int fsread(uint lba,void *dst) { return probed.read(probed.unit,offset+lba,dst,1); }
static struct disk found[40];
static size_t disks;
const struct disk *disk_found(size_t i) { return i<disks ? found+i : 0; }
void disk_gone(const char *name,unsigned unit)
{
	for (size_t i=0;i<disks;i++) if (found[i].unit==unit && !__builtin_strcmp(found[i].name,name)) found[i].sectors=0;
}
static char wanted[37];
void root_option(const char *s,size_t n)
{
	for (size_t i=0;i+5<n && s[i];i++) if (!__builtin_memcmp(s+i,"root=",5)) {
		s+=i+5; n-=i+5;
		for (i=0;i<36 && i<n && s[i]>' ';i++) wanted[i]=s[i];
		return;
	}
}
static int chosen(const uint8_t *guid)
{
	static const uint8_t order[16]={3,2,1,0,5,4,7,6,8,9,10,11,12,13,14,15};
	const char *s=wanted;
	if (!*s) return 1;
	for (int i=0;i<16;i++) {
		if (i==4 || i==6 || i==8 || i==10) { if (*s++!='-') return 0; }
		if (*s++!="0123456789abcdef"[guid[order[i]]>>4] || *s++!="0123456789abcdef"[guid[order[i]]&15]) return 0;
	}
	return 1;
}
void probe_partitions(const struct disk *disk)
{
	static struct gpt g;
	size_t at=0;
	while (at<disks && found[at].sectors) at++;
	if (disk->write && at<sizeof(found)/sizeof(*found)) {
		found[at]=*disk;
		if (at==disks) disks++;
	}
	if (!gpt_read(disk,&g)) return;
	probed=*disk;
	for (uint i=0;i<ENTRIES;i++) {
		const struct part *p=g.part+i;
		struct minixfs fs;
		struct minixino root;
		uint8_t ent[64];
		if (__builtin_memcmp(p->type,linux_fs,16) || p->last-p->first>=UINT32_MAX || !chosen(p->guid)) continue;
		offset=p->first;
		if (minixopen(&fs,p->last-p->first+1,fsread) || minixinode(&fs,1,&root) ||
		    minixread(&fs,&root,0,ent,sizeof(ent))!=sizeof(ent) || __builtin_memcmp(ent,"\1\0\0\0.\0",6)) continue;
		put("GPT MINIX V3 root lba="); hex(offset); put("\n");
		if (drive.read) return;
		mounted=fs; drive=probed; rootdevice=drive.name;
		mounted_offset=offset;
		mounted.sector=mounted_sector; mounted.peek=mounted_peek;
		return;
	}
}

struct file {
	struct minixino ino;
	uint64_t pos;
	int kind,refs,lock,slot,listing; uint id,dir,flags;
	char *text; const char *name;
};
static struct file *files;
static int nfiles;
static struct file *file_at(long fd)
{
	return fd>2 && fd<nfiles && files[fd].kind ? files+fd : 0;
}
static int file_readdir(long,struct direntx60 *);
static int directory(const struct file *f)
{
	return f->kind==3 || f->kind==4 || (f->kind>=6 && f->kind<=10);
}
int file_listing(long fd)
{
	struct file *f=file_at(fd);
	if (!f || !directory(f)) return -20;
	f->listing=1;
	return 0;
}
int file_control(int fd)
{
	struct file *f=file_at(fd);
	return f && (f->kind==1 || f->kind==13) && (f->flags&3);
}
extern uint64_t kernel_ticks(void);
extern int task_pid_at(unsigned);
static int inode_open(uint id)
{
	for (int i=0;i<nfiles;i++)
		if (files[i].refs && (files[i].kind==2 || files[i].kind==3 || files[i].kind==5) && files[i].id==id)
			return 1;
	return 0;
}
static int orphan_find(uint id)
{
	for (int i=0;(!id || orphan_count) && i<orphan_slots;i++) if (orphan_ids[i]==id) return i;
	return -1;
}
static void orphan_add(uint id)
{
	orphan_ids[orphan_find(0)]=id; orphan_count++;
}
static int file_slot(void)
{
	int fd=3;
	while (fd<nfiles && files[fd].kind) fd++;
	if (fd<nfiles) return fd;
	while (orphan_slots<2*nfiles+64) if (grow_table(&orphan_ids,&orphan_slots,sizeof(*orphan_ids))) return -23;
	return nfiles<FILES/2 && !grow_table(&files,&nfiles,sizeof(*files)) ? fd : -23;
}
static int resize(uint id,struct minixino *ino,uint size)
{
	int rc=0;
	while (!rc && ino->size>size && ino->size-size>96*1024) {
		rc=minixresize(&mounted,ino,ino->size-96*1024);
		if (!rc) rc=minixsave(&mounted,id,ino);
		rc=commit(rc);
	}
	return rc ? rc : minixresize(&mounted,ino,size);
}
static int reclaim(uint id)
{
	int slot=orphan_find(id);
	struct minixino ino;
	if (slot<0 || inode_open(id)) return 0;
	if (!mounted.write) return -30;
	if (minixinode(&mounted,id,&ino)<0 || ino.links) return -5;
	int rc=resize(id,&ino,0);
	if (!rc) rc=minixdropino(&mounted,id,&ino);
	if ((rc=commit(rc))) return rc;
	orphan_ids[slot]=0; orphan_count--;
	return 0;
}
static int commit_orphan(int rc,uint id)
{
	if ((rc=commit(rc))) return rc;
	orphan_add(id);
	return reclaim(id);
}
static void inode_stamp(struct minixino *ino,unsigned mask)
{
	uint32_t now;
	if (task_walltime(&now)) return;
	if (mask&1) ino->atime=now;
	if (mask&2) ino->mtime=now;
	if (mask&4) ino->ctime=now;
}
static int inode_access_as(const struct minixino *ino,unsigned need,uint32_t uid,uint32_t gid)
{
	if (!uid) {
		if ((need&1) && (ino->mode&0170000)!=0040000 && !(ino->mode&0111)) return 0;
		return 1;
	}
	unsigned bits=uid==ino->uid?(ino->mode>>6)&7:
		gid==ino->gid || task_member(ino->gid)?(ino->mode>>3)&7:ino->mode&7;
	return (bits&need)==need;
}
static int inode_access(const struct minixino *ino,unsigned need)
{
	return inode_access_as(ino,need,task_uid(),task_gid());
}
static int sticky_delete(const struct minixino *parent,const struct minixino *obj)
{
	return !(parent->mode&01000) || !task_uid() || task_uid()==parent->uid || task_uid()==obj->uid;
}
int file_mode_access(unsigned mode,uint32_t fileuid,uint32_t filegid,unsigned need,
		     uint32_t uid,uint32_t gid)
{
	struct minixino ino={.mode=0100000|(mode&07777),.uid=fileuid,.gid=filegid};
	return inode_access_as(&ino,need,uid,gid) ? 0 : -13;
}
static const char *const procfiles[]={"status","stat","maps","fd","cmdline","image","ctl"};
static int text_open(struct file *f,const char *name,int pid,int what)
{
	if (!(f->text=(char *)alloc_table())) return -12;
	int n=name ? info_text(name,f->text,4096) : task_info(pid,what,f->text,4096);
	if (n<0) { free_page((uintptr_t)f->text); return n; }
	f->kind=1; f->name=name; f->ino.size=n;
	return 0;
}
static int image_open(struct file *f,int pid,int bypass)
{
	void *shot=0;
	int rc=image_access(pid,&f->ino.uid);
	if (rc==-2 || (rc && !bypass)) return rc;
	long size=bypass ? 0 : image_take(pid,&shot);
	if (size<0) return size;
	if (size>UINT32_MAX) { image_free(shot); return -27; }
	f->kind=12; f->text=shot; f->ino.size=size;
	return 0;
}
static int net_path(const char *path)
{
	return !__builtin_strncmp(path,"/net",4) && (!path[4] || path[4]=='/');
}
static int virtual_root(const char *name,size_t n)
{
	static const char *const roots[]={"dev","proc","kern","net"};
	for (unsigned i=0;i<4;i++)
		if (n==__builtin_strlen(roots[i]) && !__builtin_memcmp(name,roots[i],n)) return 1;
	return 0;
}
static int lookup(const struct minixino *dir,const char *name,size_t n,uint *ino)
{
	uint off,spare;
	return minixfind(&mounted,dir,name,n,ino,&off,&spare);
}
struct place { uint dir,ino; struct minixino parent; char leaf[61]; };
static int walk(char path[192],int follow,struct place *at,uint32_t uid,uint32_t gid)
{
	char rest[192]; uint ids[97]={task_root()};
	size_t end=0; unsigned depth=0; int hops=0,virtual=0;
	struct minixino node;
	if (*path!='/') return -2;
	__builtin_strcpy(rest,path);
	const char *p=rest;
	for (;;) {
		while (*p=='/') p++;
		if (!*p) break;
		const char *name=p;
		while (*p && *p!='/') p++;
		size_t n=p-name;
		if (n>60) return -36;
		const char *more=p;
		while (*more=='/') more++;
		int dots=name[0]=='.' && (n==1 || (n==2 && name[1]=='.')) ? n : 0;
		if (!depth && !dots && ids[0]==1 && virtual_root(name,n)) virtual=1;
		if (!virtual) {
			if (!drive.read) return -2;
			if (minixinode(&mounted,ids[depth],&node)<0) return -5;
			if ((node.mode&0170000)!=0040000) return -20;
			if (!inode_access_as(&node,1,uid,gid)) return -13;
		}
		if (dots) {
			if (dots==2 && depth) {
				while (path[--end]!='/') {}
				if (!--depth) virtual=0;
			}
			continue;
		}
		uint next=0;
		if (!virtual) {
			int rc=lookup(&node,name,n,&next);
			if (rc) return rc;
			if (!next && *more) return -2;
			struct minixino link;
			if (next && minixinode(&mounted,next,&link)<0) return -5;
			if (next && (link.mode&0170000)==0120000 && (follow || *more)) {
				char target[192]; size_t tail=__builtin_strlen(p);
				if (hops++==8) return -40;
				if (!link.size) return -2;
				if (link.size+tail>=sizeof(target)) return -36;
				if (minixread(&mounted,&link,0,target,link.size)!=(int)link.size) return -5;
				__builtin_memcpy(target+link.size,p,tail+1);
				__builtin_strcpy(rest,target); p=rest;
				if (*p=='/') end=depth=0;
				continue;
			}
		}
		if (end+n+2>sizeof(rest)) return -36;
		path[end++]='/'; __builtin_memcpy(path+end,name,n); end+=n;
		ids[++depth]=next;
	}
	__builtin_memset(at->leaf,0,sizeof(at->leaf));
	at->ino=ids[depth]; at->dir=ids[depth ? depth-1 : 0];
	if (depth) {
		size_t from=end;
		while (path[from-1]!='/') from--;
		__builtin_memcpy(at->leaf,path+from,end-from);
	} else end=1;
	path[end]=0;
	if (virtual) return 1;
	if (!drive.read) return -2;
	return minixinode(&mounted,at->dir,&at->parent)<0 ? -5 : 0;
}
static uint path_id(const char *s)
{
	uint h=2166136261u;
	while (*s) h=(h^(uint8_t)*s++)*16777619u;
	return h>>2|VIRTUAL;
}
static long open_as(char path[192],unsigned flags,unsigned mode,unsigned options,int bypass,
		    uint32_t uid,uint32_t gid)
{
	if ((flags&3)==3 || (flags&~(3u|CREATE|TRUNC|APPEND|EXCL))) return -22;
	if ((flags&(TRUNC|APPEND)) && !(flags&3)) return -22;
	int fd=file_slot();
	if (fd<0) return fd;
	size_t size=__builtin_strlen(path);
	int directory=size && path[size-1]=='/';
	struct file f={0}; struct place at;
	int rc=walk(path,!(options&MX_AT_NOFOLLOW) && (flags&(CREATE|EXCL))!=(CREATE|EXCL),&at,uid,gid);
	if (rc<0) return rc;
	if (rc) f.dir=path_id(path);
	if (!rc) {
		uint ino=at.ino;
		if ((flags&(3|CREATE|TRUNC)) && !mounted.write) return -30;
		if (!ino) {
			if (!(flags&CREATE) || directory) return -2;
			if (!inode_access_as(&at.parent,3,uid,gid)) return -13;
			struct minixino newino={.mode=0100000|(mode&0777),.links=1,
				.uid=task_uid(),.gid=task_gid()};
			inode_stamp(&newino,7);
			rc=minixallocino(&mounted,&newino,&ino);
			if (!rc) rc=minixdiradd(&mounted,&at.parent,at.leaf,ino);
			if (!rc) { inode_stamp(&at.parent,6); rc=minixsave(&mounted,at.dir,&at.parent); }
			if ((rc=commit(rc))) return rc;
			bypass=1;
		} else if ((flags&(CREATE|EXCL))==(CREATE|EXCL)) return -17;
		if (minixinode(&mounted,ino,&f.ino)<0) return -5;
		unsigned type=f.ino.mode&0170000;
		if (type==0120000) return -40;
		if (type!=0100000 && type!=0040000 && type!=0010000) return -38;
		if ((directory || (options&MX_AT_DIRECTORY)) && type!=0040000) return -20;
		if (type==0040000 && flags) return -21;
		if (!bypass) {
			unsigned need=((flags&3)!=WR?4:0)|((flags&3)!=RD?2:0);
			if (!inode_access_as(&f.ino,need,uid,gid)) return -13;
		}
		if ((flags&TRUNC) && type==0100000) {
			rc=resize(ino,&f.ino,0);
			inode_stamp(&f.ino,6);
			if (!rc) rc=minixsave(&mounted,ino,&f.ino);
			if ((rc=commit(rc))) return rc;
		}
		f.id=ino; f.dir=at.dir; f.flags=flags;
		f.kind=type==0040000 ? 3 : 2;
	} else if (net_path(path)) {
		int id;
		rc=net_open(path,((flags&3)!=WR?4:0)|((flags&3)!=RD?2:0),bypass,uid,gid,&id,&f.slot);
		if (rc<0) return rc;
		if (!rc && (options&MX_AT_DIRECTORY)) return -20;
		f.kind=rc ? 10 : 11; f.id=id; f.flags=flags;
	} else if (!__builtin_strcmp(path,"/proc") || !__builtin_strcmp(path,"/dev") ||
	    !__builtin_strcmp(path,"/dev/pts") || !__builtin_strcmp(path,"/kern")) {
		if (flags&(3|CREATE)) return -30;
		f.kind=path[1]=='p' ? 4 : path[1]=='k' ? 7 : path[4] ? 6 : 8;
	} else if (!__builtin_strncmp(path,"/proc/",6)) {
		const char *name=path+6;
		int pid=0,what=0;
		if (!__builtin_strncmp(name,"self",4)) { pid=task_pid(); name+=4; }
		while (*name>='0' && *name<='9') {
			int digit=*name++-'0';
			if (pid>(INT32_MAX-digit)/10) return -2;
			pid=pid*10+digit;
		}
		if (*name=='/') name++;
		if ((flags&(3|CREATE)) && __builtin_strcmp(name,"ctl")) return -30;
		if (*name) {
			while (what<7 && __builtin_strcmp(name,procfiles[what])) what++;
			if (what==7) return -2;
			if (what==5) {
				if ((rc=image_open(&f,pid,bypass))) return rc;
			} else {
				if ((rc=text_open(&f,0,pid,what))) return rc;
				if (what==6) {
					image_access(pid,&f.ino.uid);
					if (uid && !bypass && uid!=f.ino.uid) { free_page((uintptr_t)f.text); return -13; }
					f.id=pid; f.flags=flags;
				}
			}
		} else {
			if (task_info(pid,-1,0,0)) return -2;
			f.kind=9; f.id=pid;
		}
	} else if (!__builtin_strncmp(path,"/kern/",6)) {
		const char *name; unsigned n=0;
		while ((name=info_name(n)) && __builtin_strcmp(name,path+6)) n++;
		if (!name) return -2;
		int writable=info_writable(name);
		if (!writable && (flags&(3|CREATE))) return -30;
		if (uid && !bypass && (writable==1 || (flags&3))) return writable ? -13 : -30;
		if ((rc=text_open(&f,name,0,0))) return rc;
		f.flags=flags;
	} else return -2;
	f.refs=1;
	files[fd]=f;
	return fd;
}
static int copy_path(char out[192],const char *path)
{
	if (__builtin_strlen(path)>=192) return -36;
	__builtin_strcpy(out,path);
	return 0;
}
long file_open(const char *path,unsigned flags)
{
	char full[192];
	int rc=copy_path(full,path);
	return rc ? rc : file_open_options(full,flags,0644,0);
}
long file_open_meta(const char *path,unsigned options)
{
	char full[192];
	int rc=copy_path(full,path);
	return rc ? rc : open_as(full,0,0,options,1,task_uid(),task_gid());
}
long file_open_exec(const char *path) { return file_open_meta(path,0); }
long file_text(const char *text,size_t n,int target,unsigned flags)
{
	struct file f={.kind=13,.refs=1,.id=target,.flags=flags,.ino.size=n};
	int fd=file_slot();
	if (fd<0) return fd;
	if (n) {
		if (!(f.text=(char *)alloc_table())) return -12;
		__builtin_memcpy(f.text,text,n);
	}
	files[fd]=f;
	return fd;
}
static long link_open(const char *path)
{
	struct file f={.kind=1,.refs=1};
	int fd=file_slot();
	if (fd<0) return fd;
	if (!(f.text=(char *)alloc_table())) return -12;
	int n=file_readlink(path,f.text,192);
	if (n<0) { free_page((uintptr_t)f.text); return n; }
	f.ino.size=n;
	files[fd]=f;
	return fd;
}
long file_open_options(char *path,unsigned flags,unsigned mode,unsigned options)
{
	if (options&MX_AT_EMPTY) return options!=MX_AT_EMPTY || flags ? -22 : link_open(path);
	long fd=open_as(path,flags,mode,options,0,task_uid(),task_gid());
	if (fd>=0 && (options&MX_AT_DIRECTORY)) file_listing(fd);
	return fd;
}
int file_resolve(char *path)
{
	struct place at;
	int rc=walk(path,1,&at,task_uid(),task_gid());
	return rc>0 ? 0 : rc ? rc : at.ino ? (int)at.ino : -2;
}
static long net_transfer(struct file *f,int write,void *buf,size_t len)
{
	int pos=f->pos,rc=netio(f->id,f->slot,write,buf,len>65536 ? 65536 : len,&pos);
	if (rc>=0) f->pos=write ? 0 : pos;
	return rc;
}
long file_read(long fd,void *dst,size_t len)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (directory(f)) {
		struct direntx60 *entry=dst;
		int rc=1;
		if (!f->listing) return -21;
		while (rc==1 && len>=sizeof(*entry)) if ((rc=file_readdir(fd,entry))==1) { entry++; len-=sizeof(*entry); }
		return (void *)entry==dst ? rc : (char *)entry-(char *)dst;
	}
	if ((f->flags&3)==WR) return -9;
	if (f->kind==11) return net_transfer(f,0,dst,len);
	if ((f->kind==2||f->kind==5) && minixinode(&mounted,f->id,&f->ino)<0) return -5;
	if (f->pos>=f->ino.size) return 0;
	if (len>f->ino.size-f->pos) len=f->ino.size-f->pos;
	if (f->kind==1 || f->kind==13) {
		for (size_t i=0;i<len;i++) ((char *)dst)[i]=f->text[f->pos+i];
	} else if (f->kind==12) image_read(f->text,f->pos,dst,len);
	else {
		int rc=minixread(&mounted,&f->ino,f->pos,dst,len);
		if (rc<0) return rc;
		len=rc;
	}
	f->pos+=len;
	return len;
}
long file_write(long fd,const void *src,size_t n)
{
	if (!file_at(fd) || !(files[fd].flags&3)) return -9;
	if (files[fd].kind==1) return files[fd].name ? info_write(files[fd].name,src,n) : task_control(files[fd].id,src,n);
	if (files[fd].kind==13) return fd_control(files[fd].id,src,n);
	if (files[fd].kind==11) return net_transfer(files+fd,1,(void *)src,n);
	if (!mounted.write) return -30;
	struct file *f=files+fd;
	if (minixinode(&mounted,f->id,&f->ino)<0) return -5;
	uint64_t pos=(f->flags&APPEND)?f->ino.size:f->pos;
	if (!n) return 0;
	if (n>8192) n=8192;
	if (pos>mounted.maxsize || n>mounted.maxsize-pos) return -27;
	int rc=minixwrite(&mounted,&f->ino,pos,src,n);
	inode_stamp(&f->ino,6);
	if (!rc) rc=minixsave(&mounted,f->id,&f->ino);
	if ((rc=commit(rc))) return rc;
	f->pos=pos+n;
	return n;
}
long file_seek(long fd,long delta,int whence)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if ((f->kind==2||f->kind==5) && minixinode(&mounted,f->id,&f->ino)<0) return -5;
	long start=0,result;
	if (whence==1) start=f->pos;
	else if (whence==2) start=f->ino.size;
	else if (whence!=0) return -22;
	if (__builtin_add_overflow(start,delta,&result) || result<0) return -22;
	return f->pos=result;
}
long file_close(long fd)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (--f->refs) return 0;
	uint id=f->id; int kind=f->kind;
	f->kind=0;
	if (kind==11) netclose(f->slot);
	if (kind==1 || (kind==13 && f->text)) free_page((uintptr_t)f->text);
	if (kind==12) image_free(f->text);
	return kind==2 || kind==3 || kind==5 ? reclaim(id) : 0;
}

void file_retain(int fd) { files[fd].refs++; }

int file_executable(int fd)
{
	return files[fd].kind==2 && (files[fd].ino.mode&0170000)==0100000 && inode_access(&files[fd].ino,1);
}
uint file_fifo(int fd)
{
	return files[fd].kind==2 && (files[fd].ino.mode&0170000)==0010000 ? files[fd].id : 0;
}

static uint64_t ram_base,ram_image,ram_size;
static uint64_t *ram_grown[1024];
#define ROOM ((uint64_t)sizeof(ram_grown)/sizeof(*ram_grown)<<21)
void ramdisk(uint64_t base,uint64_t bytes) { ram_base=base; ram_image=bytes; ram_size=bytes+ROOM; }
static int ram_page(uint64_t at,int write,uint64_t *physical)
{
	if (at<ram_image) { *physical=ram_base+at; return 0; }
	uint64_t page=(at-ram_image)>>12,**table=ram_grown+(page>>9);
	if (!*table && write) *table=(uint64_t *)alloc_table();
	uint64_t *slot=*table ? *table+(page&511) : 0;
	if (slot && !*slot && write && (*slot=alloc_page())) __builtin_memset(physical_window(*slot,0),0,4096);
	*physical=slot && *slot ? *slot+(at&4095) : 0;
	return write && !*physical ? -1 : 0;
}
static const uint8_t *ram_peek(uint64_t lba)
{
	static const uint8_t zeros[512];
	uint64_t physical;
	ram_page(lba*512,0,&physical);
	return physical ? physical_window(physical,0) : zeros;
}
static int ram_copy(uint64_t lba,void *buf,uint n,int write)
{
	if (lba>=ram_size/512 || n>ram_size/512-lba) return -1;
	for (uint i=0,k;i<n*512;i+=k) {
		uint64_t physical;
		if (ram_page(lba*512+i,write,&physical)) return -1;
		uint8_t *q=(uint8_t *)buf+i;
		k=4096-((lba*512+i)&4095);
		if (k>n*512-i) k=n*512-i;
		if (!physical) { __builtin_memset(q,0,k); continue; }
		uint8_t *p=physical_window(physical,0);
		if (!p) return -1;
		if (write) __builtin_memcpy(p,q,k); else __builtin_memcpy(q,p,k);
	}
	return 0;
}
static void ram_trim(uint sector,const uint8_t *map)
{
	uint at=sector-2*(2+mounted.imap);
	if (sector<2*(2+mounted.imap) || at>=2*mounted.zmap) return;
	for (uint bit=0;bit<4096;bit++) {
		uint64_t zone=(uint64_t)at*4096+bit+mounted.first-1;
		if (zone%4 || zone+3>=mounted.zones || zone*1024<ram_image) continue;
		uint used=0;
		for (uint i=bit;i<bit+4;i++) used|=i<4096 ? map[i/8]&1<<i%8 : 1;
		uint64_t page=(zone*1024-ram_image)>>12,*table=ram_grown[page>>9];
		if (used || !table || !table[page&511]) continue;
		free_page(table[page&511]);
		table[page&511]=0;
	}
}
static int ram_read(uint unit,uint64_t lba,void *dst,uint n) { (void)unit; return ram_copy(lba,dst,n,0); }
static int ram_write(uint unit,uint64_t lba,const void *src,uint n) { (void)unit; return ram_copy(lba,(void *)src,n,1); }
static void ram_grow(struct minixfs *fs)
{
	uint8_t b[1024];
	uint64_t want=free_bytes()/2;
	uint first=fs->zones-fs->first+1,last=(ram_image+(want<ROOM ? want : ROOM))/1024-fs->first;
	if (last>fs->zmap*8192-1) last=fs->zmap*8192-1;
	if ((ram_image&4095) || last<=first) return;
	for (uint bit=first;bit<=last;) {
		uint block=2+fs->imap+bit/8192;
		if (ram_read(0,block*2,b,2)) return;
		do b[bit%8192/8]&=~(1<<bit%8); while (++bit<=last && bit%8192);
		if (ram_write(0,block*2,b,2)) return;
	}
	uint32_t zones=last+fs->first;
	if (ram_read(0,2,b,2)) return;
	__builtin_memcpy(b+20,&zones,4);
	if (ram_write(0,2,b,2)) return;
	ram_size=zones*1024ULL;
	drive.sectors=probed.sectors=ram_size/512;
	fs->zones=zones;
	fs->sectors=ram_size/512;
}
const char *storage_name(void) { return rootdevice; }
struct minixfs *live_root(void) { return drive.read==ram_read ? &mounted : 0; }
int storage_usage(uint64_t *size,uint64_t *avail,unsigned *inodes,unsigned *ifree)
{
	uint free;
	if (!drive.read || minixusage(&mounted,ifree,&free)) return -5;
	*size=(uint64_t)(mounted.zones-mounted.first)*1024; *avail=(uint64_t)free*1024;
	*inodes=mounted.inodes;
	return 0;
}
static void enable_writes(int ram)
{
	uint8_t mark[512];
	if (!drive.write || drive.read(drive.unit,mounted_offset,mark,1)<0 || amd64fsmark(mark)) return;
	marked=mark[16];
	direct=ram;
	if (!ram) {
		if (!(group=alloc_block(GROUP*sizeof(*group)))) { put("no memory for the journal; mounted read-only\n"); return; }
		__builtin_memcpy(&journal,mark+20,4);
		if (journal<12 || journal>=mounted.sectors || mounted.sectors-journal<LOG_SECTORS) { put("MINIX root has no journal; mounted read-only\n"); return; }
		if (replay()) { put("MINIX journal replay failed; mounted read-only\n"); return; }
	}
	mounted.write=stage;
	if (!marked) return;
	if (!orphan_slots && grow_table(&orphan_ids,&orphan_slots,sizeof(*orphan_ids))) return;
	for (uint id=2;id<=mounted.inodes;id++) {
		struct minixino ino;
		if (minixinode(&mounted,id,&ino)<0 || ino.links) continue;
		orphan_add(id);
		if (reclaim(id)) break;
	}
	file_sync();
}
int root_found(void) { return ram_size || drive.read; }
int mount_boot_root(void)
{
	if (!ram_size) {
		if (drive.read) enable_writes(0);
		long fd=drive.read ? file_open("/bin/init",0) : -2;
		if (fd>=0) file_close(fd);
		return fd>=0;
	}
	probed=drive=(struct disk){"ramdisk",ram_size/512,ram_read,ram_write,0,0,"",BURST};
	offset=mounted_offset=0;
	struct minixfs fs;
	if (minixopen(&fs,ram_size/512,fsread)) return 0;
	ram_size=fs.zones*1024ULL;
	drive.sectors=probed.sectors=ram_size/512;
	ram_grow(&fs);
	rootdevice=drive.name; mounted=fs; mounted.sector=mounted_sector; mounted.peek=mounted_peek;
	enable_writes(1);
	return 2;
}



static int resolve(const char *path,struct place *at)
{
	char full[192];
	int rc=copy_path(full,path);
	if (!rc) rc=walk(full,0,at,task_uid(),task_gid());
	return rc>0 ? -13 : rc;
}
static int dot_leaf(const char *path)
{
	size_t n=__builtin_strlen(path);
	while (n && path[n-1]=='/') n--;
	size_t end=n;
	while (n && path[n-1]!='/') n--;
	return !end || (path[n]=='.' && (end-n==1 || (end-n==2 && path[n+1]=='.')));
}
static int path_dir(const char *path,struct place *at)
{
	if (dot_leaf(path)) return -22;
	int rc=resolve(path,at);
	if (rc) return rc;
	if (!at->leaf[0]) return -22;
	if (at->parent.size>mounted.maxsize) return -5;
	return inode_access(&at->parent,3) ? 0 : -13;
}
int file_mkdir(const char *path,unsigned mode)
{
	if (!mounted.write) return -30;
	uint id; struct minixino dir={0}; struct place at;
	int rc=path_dir(path,&at);
	if (rc) return rc;
	if (at.ino) return -17;
	if (at.parent.links==65535) return -28;
	mode&=07777; if (!mode) mode=0777;
	dir.mode=0040000|mode; dir.links=2; dir.uid=task_uid(); dir.gid=task_gid();
	inode_stamp(&dir,7);
	rc=minixallocino(&mounted,&dir,&id);
	if (!rc) rc=minixdiradd(&mounted,&dir,".",id);
	if (!rc) rc=minixdiradd(&mounted,&dir,"..",at.dir);
	if (!rc) rc=minixsave(&mounted,id,&dir);
	if (!rc) rc=minixdiradd(&mounted,&at.parent,at.leaf,id);
	if (!rc) { at.parent.links++; inode_stamp(&at.parent,6); rc=minixsave(&mounted,at.dir,&at.parent); }
	return commit(rc);
}
static int special_file(const char *path,unsigned mode,const char *target)
{
	if (!mounted.write) return -30;
	uint id; struct minixino obj={0}; struct place at;
	int rc=path_dir(path,&at);
	if (rc) return rc;
	if (at.ino) return -17;
	obj.mode=mode; obj.links=1; obj.uid=task_uid(); obj.gid=task_gid();
	inode_stamp(&obj,7);
	rc=minixallocino(&mounted,&obj,&id);
	if (!rc && target) rc=minixwrite(&mounted,&obj,0,target,__builtin_strlen(target));
	if (!rc) rc=minixsave(&mounted,id,&obj);
	if (!rc) rc=minixdiradd(&mounted,&at.parent,at.leaf,id);
	if (!rc) { inode_stamp(&at.parent,6); rc=minixsave(&mounted,at.dir,&at.parent); }
	return commit(rc);
}
int file_mkfifo(const char *path,unsigned mode) { return special_file(path,0010000|mode,0); }
int file_symlink(const char *target,const char *path) { return special_file(path,0120777,target); }
int file_unlink(const char *path)
{
	if (!mounted.write) return -30;
	struct minixino obj; struct place at;
	int rc=path_dir(path,&at);
	if (rc) return rc;
	if (!at.ino) return -2;
	if (minixinode(&mounted,at.ino,&obj)<0) return -5;
	unsigned type=obj.mode&0170000;
	if (type==0040000) return -21;
	if (!sticky_delete(&at.parent,&obj)) return -1;
	if (!obj.links) return -5;
	rc=minixdirdel(&mounted,&at.parent,at.leaf,at.ino);
	if (!rc) { obj.links--; inode_stamp(&obj,4); rc=minixsave(&mounted,at.ino,&obj); }
	if (!rc) { inode_stamp(&at.parent,6); rc=minixsave(&mounted,at.dir,&at.parent); }
	return obj.links ? commit(rc) : commit_orphan(rc,at.ino);
}
static int directory_parent(uint id,uint *parent_id)
{
	struct minixino dir,parent;
	if (minixinode(&mounted,id,&dir)<0 || (dir.mode&0170000)!=0040000 || dir.size%64) return -5;
	uint dot=0,dotdot=0;
	for (uint off=0;off<dir.size;off+=64) {
		struct { uint id; char name[60]; } ent;
		if (minixread(&mounted,&dir,off,&ent,sizeof(ent))!=sizeof(ent)) return -5;
		if (!ent.id) continue;
		if (ent.name[0]=='.' && !ent.name[1]) {
			if (dot) return -5;
			dot=ent.id;
		} else if (ent.name[0]=='.' && ent.name[1]=='.' && !ent.name[2]) {
			if (dotdot) return -5;
			dotdot=ent.id;
		}
	}
	if (dot!=id || !dotdot) return -5;
	if (id==1) {
		if (dotdot!=1) return -5;
	} else {
		if (dotdot==id || minixinode(&mounted,dotdot,&parent)<0 ||
		    (parent.mode&0170000)!=0040000) return -5;
	}
	*parent_id=dotdot;
	return 0;
}
static int directory_empty(uint id,uint expected_parent)
{
	uint parent_id;
	if (directory_parent(id,&parent_id)<0 || parent_id!=expected_parent) return -5;
	struct minixino dir;
	if (minixinode(&mounted,id,&dir)<0) return -5;
	for (uint off=0;off<dir.size;off+=64) {
		struct { uint id; char name[60]; } ent;
		if (minixread(&mounted,&dir,off,&ent,sizeof(ent))!=sizeof(ent)) return -5;
		if (!ent.id) continue;
		if (ent.name[0]=='.' && !ent.name[1] && ent.id==id) continue;
		if (ent.name[0]=='.' && ent.name[1]=='.' && !ent.name[2] && ent.id==expected_parent) continue;
		return -39;
	}
	return dir.links==2 ? 0 : -5;
}
int file_rmdir(const char *path)
{
	if (!mounted.write) return -30;
	struct minixino obj; struct place at;
	int rc=path_dir(path,&at);
	if (rc) return rc;
	if (!at.ino) return -2;
	if (minixinode(&mounted,at.ino,&obj)<0) return -5;
	if ((obj.mode&0170000)!=0040000) return -20;
	if (!sticky_delete(&at.parent,&obj)) return -1;
	if (task_root_used(at.ino)) return -16;
	rc=directory_empty(at.ino,at.dir);
	if (rc) return rc;
	rc=minixdirdel(&mounted,&at.parent,at.leaf,at.ino);
	if (!rc) { obj.links=0; inode_stamp(&obj,4); rc=minixsave(&mounted,at.ino,&obj); }
	if (!rc) { at.parent.links--; inode_stamp(&at.parent,6); rc=minixsave(&mounted,at.dir,&at.parent); }
	return commit_orphan(rc,at.ino);
}
static int directory_move_cycle(uint id,uint destination_parent)
{
	for (uint depth=0;depth<=mounted.inodes;depth++) {
		if (destination_parent==id) return -22;
		if (destination_parent==1) {
			uint root_parent;
			int rc=directory_parent(1,&root_parent);
			return rc ? rc : root_parent==1 ? 0 : -5;
		}
		uint parent_id;
		int rc=directory_parent(destination_parent,&parent_id);
		if (rc) return rc;
		destination_parent=parent_id;
	}
	return -5;
}
int file_rename(const char *oldpath,const char *newpath)
{
	if (!mounted.write) return -30;
	struct place from,to; struct minixino obj;
	int rc=path_dir(oldpath,&from);
	if (rc) return rc;
	uint op=from.dir,oi=from.ino,np;
	if (!oi) return -2;
	if (minixinode(&mounted,oi,&obj)<0) return -5;
	if (!obj.links) return -5;
	rc=path_dir(newpath,&to);
	if (rc) return rc;
	np=to.dir;
	uint replaced=to.ino;
	if (replaced==oi) return 0;
	struct minixino oparent=from.parent,nparent=to.parent;
	const char *oleaf=from.leaf,*nleaf=to.leaf;
	if (!sticky_delete(&oparent,&obj)) return -1;
	struct minixino victim={0};
	if (replaced) {
		if (minixinode(&mounted,replaced,&victim)<0) return -5;
		if (!victim.links) return -5;
		if (!sticky_delete(&nparent,&victim)) return -1;
		int source_dir=(obj.mode&0170000)==0040000;
		int target_dir=(victim.mode&0170000)==0040000;
		if (source_dir && !target_dir) return -20;
		if (!source_dir && target_dir) return -21;
	}
	int source_dir=(obj.mode&0170000)==0040000;
	if (source_dir) {
		uint source_parent;
		if (obj.links<2) return -5;
		rc=directory_parent(oi,&source_parent);
		if (rc || source_parent!=op) return rc ? rc : -5;
		rc=directory_move_cycle(oi,np);
		if (rc) return rc;
	}
	if (replaced && (victim.mode&0170000)==0040000) {
		if (task_root_used(replaced)) return -16;
		rc=directory_empty(replaced,np);
		if (rc) return rc;
		if (nparent.links<3) return -5;
	}
	if (source_dir && oparent.links<3) return -5;
	if (source_dir && np!=op && nparent.links==65535 && !replaced) return -28;
	if (!replaced && np!=op) {
		uint need=0;
		rc=minixdirneed(&mounted,&nparent,&need,mounted.maxsize);
		if (rc) return rc;
		rc=minixspace(&mounted,0,need);
		if (rc) return rc;
	}
	struct minixino *newparent=np==op?&oparent:&nparent;
	if (replaced) {
		rc=minixdirdel(&mounted,newparent,nleaf,replaced);
		if (!rc) {
			if ((victim.mode&0170000)==0040000) { newparent->links--; victim.links=0; }
			else --victim.links;
			inode_stamp(&victim,4); rc=minixsave(&mounted,replaced,&victim);
		}
	}
	if (!rc) rc=minixdirdel(&mounted,&oparent,oleaf,oi);
	if (!rc) rc=minixdiradd(&mounted,newparent,nleaf,oi);
	if (!rc && source_dir && op!=np) {
		rc=minixdirdel(&mounted,&obj,"..",op);
		if (!rc) rc=minixdiradd(&mounted,&obj,"..",np);
		if (!rc) { oparent.links--; newparent->links++; }
	}
	if (!rc) { inode_stamp(&obj,4); rc=minixsave(&mounted,oi,&obj); }
	if (!rc) { inode_stamp(&oparent,6); rc=minixsave(&mounted,op,&oparent); }
	if (!rc && np!=op) { inode_stamp(newparent,6); rc=minixsave(&mounted,np,newparent); }
	return replaced && !victim.links ? commit_orphan(rc,replaced) : commit(rc);
}
int file_link(const char *oldpath,const char *newpath,int follow)
{
	if (!mounted.write) return -30;
	struct place from,to; struct minixino obj; char full[192];
	int rc=copy_path(full,oldpath);
	if (!rc) rc=walk(full,follow,&from,task_uid(),task_gid());
	if (rc) return rc>0 ? -13 : rc;
	uint id=from.ino;
	if (!id) return -2;
	if (minixinode(&mounted,id,&obj)<0) return -5;
	if ((obj.mode&0170000)==0040000) return -1;
	rc=path_dir(newpath,&to);
	if (rc) return rc;
	if (to.ino) return -17;
	if (obj.links==65535) return -28;
	rc=minixdiradd(&mounted,&to.parent,to.leaf,id);
	if (!rc) { inode_stamp(&to.parent,6); rc=minixsave(&mounted,to.dir,&to.parent); }
	if (!rc) { obj.links++; inode_stamp(&obj,4); rc=minixsave(&mounted,id,&obj); }
	return commit(rc);
}
int file_readlink(const char *path,char *out,unsigned cap)
{
	struct minixino obj; struct place at;
	int rc=resolve(path,&at);
	if (rc || !at.ino) return rc==-13 ? -22 : rc ? rc : -2;
	if (minixinode(&mounted,at.ino,&obj)<0) return -5;
	if ((obj.mode&0170000)!=0120000) return -22;
	if (cap>obj.size) cap=obj.size;
	rc=minixread(&mounted,&obj,0,out,cap);
	return rc;
}
int file_truncate(long fd,uint64_t length)
{
	if (!file_at(fd) || !(files[fd].flags&3)) return -9;
	if (!mounted.write) return -30;
	struct file *f=files+fd;
	if (f->kind!=2) return -22;
	if (length>mounted.maxsize) return -27;
	if (minixinode(&mounted,f->id,&f->ino)<0) return -5;
	int rc=resize(f->id,&f->ino,length);
	inode_stamp(&f->ino,6);
	if (!rc) rc=minixsave(&mounted,f->id,&f->ino);
	return commit(rc);
}

static int stat_type(unsigned mode)
{
	switch (mode&0170000) {
	case 0040000: return DIR;
	case 0020000: case 0060000: return DEV;
	case 0010000: return FIFO;
	case 0120000: return LNK;
	default: return REG;
	}
}
int file_stat(long fd,void *out)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if ((f->kind==2||f->kind==3||f->kind==5) && minixinode(&mounted,f->id,&f->ino)<0) return -5;
	if (f->kind>=12) {
		struct stat st={.type=REG,.mode=f->kind==12 ? 0700 : 0600,.size=f->ino.size,.links=1,.ino=f->dir};
		__builtin_memcpy(out,&st,sizeof(st));
		return 0;
	}
	if (f->kind>=10) {
		unsigned mode; uint32_t uid;
		net_meta(f->id,&mode,&uid);
		struct stat st={.type=f->kind==10 ? DIR : NET,.mode=mode,.links=1,.ino=f->dir};
		f->ino.uid=uid;
		__builtin_memcpy(out,&st,sizeof(st));
		return 0;
	}
	int control=f->kind!=1 ? 0 : f->name ? info_writable(f->name) : !!f->id;
	int type=(f->kind==3||f->kind==4||f->kind>=6) ? DIR : f->kind==1 ? REG : stat_type(f->ino.mode);
	unsigned mode=(f->kind==4||f->kind>=6) ? 0555 : control ? control==2 && f->name ? 0644 : 0600 : f->kind<2 ? 0444 : f->ino.mode&07777;
	struct stat st={.type=type,.mode=mode,
		.size=f->ino.size,.links=f->kind<2 ? 1 : f->ino.links,.ino=f->kind==2 || f->kind==3 || f->kind==5 ? f->id : f->dir};
	__builtin_memcpy(out,&st,sizeof(st));
	return 0;
}
static void stat_times(const struct minixino *ino,struct mxtime *times)
{
	times[0]=(struct mxtime){ino->atime,0,0};
	times[1]=(struct mxtime){ino->mtime,0,0};
	times[2]=(struct mxtime){ino->ctime,0,0};
}
int file_statx(long fd,void *out,struct mxtime *times)
{
	int rc=file_stat(fd,out);
	if (rc) return rc;
	struct file *f=files+fd; struct mxstatx *x=out;
	x->uid=f->ino.uid; x->gid=f->ino.gid;
	if (times) stat_times(&f->ino,times);
	return 0;
}
static int lstat_as(char path[192],void *out,struct minixino *obj,uint32_t uid,uint32_t gid)
{
	struct place at;
	size_t n=__builtin_strlen(path);
	int rc=walk(path,n && path[n-1]=='/',&at,uid,gid);
	if (rc<0) return rc;
	if (rc) {
		long fd=open_as(path,0,0,0,1,uid,gid);
		if (fd<0) return (int)fd;
		rc=file_stat(fd,out); *obj=files[fd].ino; file_close(fd); return rc;
	}
	if (!at.ino) return -2;
	if (minixinode(&mounted,at.ino,obj)<0) return -5;
	struct stat st={.type=stat_type(obj->mode),.mode=obj->mode&07777,
		.size=obj->size,.links=obj->links,.ino=at.ino};
	__builtin_memcpy(out,&st,sizeof(st));
	return 0;
}
int file_statx_path(char *path,struct mxstatx *x,struct mxtime *times,int nofollow)
{
	struct minixino ino;
	if (nofollow) {
		int rc=lstat_as(path,&x->st,&ino,task_uid(),task_gid());
		if (rc) return rc;
		x->uid=ino.uid; x->gid=ino.gid;
		if (times) stat_times(&ino,times);
		return 0;
	}
	long fd=open_as(path,0,0,0,1,task_uid(),task_gid());
	if (fd<0) return (int)fd;
	int rc=file_statx(fd,x,times); file_close(fd); return rc;
}
static int path_inode(const char *path,int nofollow)
{
	struct place at; char full[192];
	int rc=copy_path(full,path);
	if (!rc) rc=walk(full,!nofollow,&at,task_uid(),task_gid());
	return rc>0 ? -13 : rc ? rc : at.ino ? (int)at.ino : -2;
}
int file_inode(const char *path) { return path_inode(path,0); }
static int set_inode_times(uint id,const struct mxtime *times)
{
	struct mxtime current[2]={{0,0,MX_UTIME_NOW},{0,0,MX_UTIME_NOW}};
	if (!times) times=current;
	int omit[2],now_needed=0;
	for (int i=0;i<2;i++) {
		omit[i]=times[i].ns==MX_UTIME_OMIT;
		if (times[i].ns==MX_UTIME_NOW) now_needed=1;
		else if (!omit[i] && times[i].ns>=1000000000u) return -22;
		if (times[i].hi) return -75;
	}
	if (omit[0]&&omit[1]) return 0;
	uint32_t now=0; int clockrc=task_walltime(&now);
	if (now_needed && clockrc) return clockrc;
	if (!mounted.write) return -30;
	struct minixino ino;
	if (minixinode(&mounted,id,&ino)<0) return -5;
	unsigned type=ino.mode&0170000;
	if (type!=0100000&&type!=0040000&&type!=0120000&&type!=0010000) return -13;
	if (task_uid()!=0 && task_uid()!=ino.uid) {
		int explicit_time=(!omit[0] && times[0].ns!=MX_UTIME_NOW) ||
			(!omit[1] && times[1].ns!=MX_UTIME_NOW);
		if (explicit_time) return -1;
		if (!inode_access(&ino,2)) return -13;
	}
	if (!omit[0]) ino.atime=times[0].ns==MX_UTIME_NOW?now:times[0].lo;
	if (!omit[1]) ino.mtime=times[1].ns==MX_UTIME_NOW?now:times[1].lo;
	if (!clockrc) ino.ctime=now;
	return commit(minixsave(&mounted,id,&ino));
}
int file_utimens(long fd,const struct mxtime *times)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (f->kind!=2 && f->kind!=3 && f->kind!=5) return -22;
	return set_inode_times(f->id,times);
}
int file_utimens_path(const char *path,const struct mxtime *times,int nofollow)
{
	int id=path_inode(path,nofollow);
	return id<0 ? id : set_inode_times(id,times);
}
static int set_inode_owner(uint id,uint32_t uid,uint32_t gid)
{
	if ((uid!=UINT32_MAX && uid>65535) || (gid!=UINT32_MAX && gid>65535)) return -22;
	if (!mounted.write) return -30;
	struct minixino ino;
	if (minixinode(&mounted,id,&ino)<0) return -5;
	unsigned type=ino.mode&0170000;
	if (type!=0100000&&type!=0040000&&type!=0120000&&type!=0010000) return -13;
	if (task_uid() && (task_uid()!=ino.uid || (uid!=UINT32_MAX && uid!=ino.uid) ||
	    (gid!=UINT32_MAX && gid!=ino.gid && gid!=task_gid() && !task_member(gid)))) return -1;
	if (uid!=UINT32_MAX) ino.uid=uid;
	if (gid!=UINT32_MAX) ino.gid=gid;
	if (type==0100000) ino.mode&=~06000;
	inode_stamp(&ino,4);
	return commit(minixsave(&mounted,id,&ino));
}
int file_chown_fd(int fd,uint32_t uid,uint32_t gid)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (f->kind!=2 && f->kind!=3 && f->kind!=5) return -13;
	return set_inode_owner(f->id,uid,gid);
}
int file_chown_path(const char *path,uint32_t uid,uint32_t gid,int nofollow)
{
	int id=path_inode(path,nofollow);
	return id<0 ? id : set_inode_owner(id,uid,gid);
}
static int entry_name(const struct minixino *dir,uint id,char name[61])
{
	for (uint off=0;dir->size-off>=64;off+=64) {
		struct { uint id; char name[60]; } ent;
		if (minixread(&mounted,dir,off,&ent,sizeof(ent))!=sizeof(ent)) return -5;
		if (ent.id!=id || !ent.name[0] ||
		    (ent.name[0]=='.' && (!ent.name[1] || (ent.name[1]=='.' && !ent.name[2])))) continue;
		__builtin_memcpy(name,ent.name,60); name[60]=0;
		return 0;
	}
	return -2;
}
static int dir_path(uint child,char *out,size_t cap)
{
	uint count=0;
	unsigned offsets[96],lengths[96]; char names[192]; size_t used=0;
	while (child!=task_root()) {
		if (child==1) return -2;
		if (count==96) return -36;
		struct minixino dir,parent;
		if (minixinode(&mounted,child,&dir)<0 || (dir.mode&0170000)!=0040000) return -20;
		uint parentino=0;
		for (uint off=0;dir.size-off>=64;off+=64) {
			struct { uint id; char name[60]; } ent;
			if (minixread(&mounted,&dir,off,&ent,sizeof(ent))!=sizeof(ent)) return -5;
			if (ent.id && ent.name[0]=='.' && ent.name[1]=='.' && !ent.name[2]) { parentino=ent.id; break; }
		}
		if (!parentino || parentino==child || minixinode(&mounted,parentino,&parent)<0) return -5;
		char name[61];
		int rc=entry_name(&parent,child,name);
		if (rc) return rc;
		unsigned n=__builtin_strlen(name);
		if (used+n>sizeof(names)) return -36;
		offsets[count]=used; lengths[count]=n;
		__builtin_memcpy(names+used,name,n); used+=n; count++;
		child=parentino;
	}
	size_t need=1+used+(count?count-1:0)+1;
	if (need>cap) return -36;
	size_t at=0; out[at++]='/';
	while (count) {
		--count; size_t n=lengths[count];
		__builtin_memcpy(out+at,names+offsets[count],n); at+=n;
		if (count) out[at++]='/';
	}
	out[at]=0;
	return 0;
}
int file_fdpath(int fd,char *out,size_t cap)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (f->kind>=10) {
		static const char *const paths[]={"/net","/net/ether0","/net/tcp","/net/udp","/net/icmp"};
		if (f->kind>=11 || f->id>5) return -20;
		size_t n=__builtin_strlen(paths[f->id-1])+1;
		if (n>cap) return -36;
		__builtin_memcpy(out,paths[f->id-1],n); return 0;
	}
	if (f->kind==4 || f->kind>=6) {
		char proc[20]="/proc/";
		const char *path=f->kind==4?"/proc":f->kind==6?"/dev/pts":f->kind==7?"/kern":f->kind==8?"/dev":proc;
		if (path==proc) decimal(proc+6,f->id);
		size_t n=__builtin_strlen(path)+1;
		if (n>cap) return -36;
		__builtin_memcpy(out,path,n); return 0;
	}
	return f->kind==3 ? dir_path(f->id,out,cap) : -20;
}
int file_held(int fd,char *path,uint32_t *flags,uint32_t *lock,uint64_t *pos)
{
	struct file *f=file_at(fd);
	struct minixino dir;
	char name[61]="";
	int rc=0;
	if (!f || (f->kind==1 && !f->name)) return -2;
	*flags=f->flags; *lock=f->lock; *pos=f->pos;
	if (f->kind==1) { __builtin_strcpy(path,"/kern"); __builtin_strcpy(name,f->name); }
	else if (f->kind!=2) rc=file_fdpath(fd,path,192);
	else if (minixinode(&mounted,f->dir,&dir)<0) rc=-5;
	else if (!(rc=dir_path(f->dir,path,192))) rc=entry_name(&dir,f->id,name);
	if (rc) return rc;
	size_t n=__builtin_strlen(path),len=__builtin_strlen(name);
	if (n+len+2>192) return -36;
	if (len) {
		if (n>1) path[n++]='/';
		__builtin_memcpy(path+n,name,len+1);
	}
	return 0;
}
int64_t file_unlinked(int fd)
{
	struct file *f=file_at(fd);
	if (!f || f->kind!=2 || minixinode(&mounted,f->id,&f->ino)<0 || f->ino.links || (f->ino.mode&0170000)!=0100000) return -1;
	return f->ino.size;
}
int file_contents(int fd,uint64_t pos,void *dst,size_t n) { return minixread(&mounted,&files[fd].ino,pos,dst,n); }
int file_same(int a,int b)
{
	struct file *f=file_at(a),*g=file_at(b);
	return f && g && f->kind==2 && g->kind==2 && f->id==g->id;
}
long file_unnamed(int twin)
{
	struct file f={.kind=2,.refs=1,.flags=RW};
	int fd=file_slot();
	if (fd<0) return fd;
	if (twin) {
		if (file_unlinked(twin)<0) return -9;
		f.id=files[twin].id; f.ino=files[twin].ino;
	} else {
		if (!mounted.write) return -30;
		f.ino=(struct minixino){.mode=0100600,.uid=task_uid(),.gid=task_gid()};
		inode_stamp(&f.ino,7);
		int rc=commit(minixallocino(&mounted,&f.ino,&f.id));
		if (rc) return rc;
		orphan_add(f.id);
	}
	files[fd]=f;
	return fd;
}
void file_resume(int fd,uint32_t flags,uint64_t pos)
{
	files[fd].flags=flags&(3|APPEND|NONBLOCK); files[fd].pos=pos;
}
static unsigned access_type(int type)
{
	switch (type) {
	case DIR: return 0040000;
	case LNK: return 0120000;
	case FIFO: return 0010000;
	default: return 0100000;
	}
}
int file_access_path(char *path,unsigned mode,int nofollow,uint32_t uid,uint32_t gid)
{
	struct stat st; struct minixino ino;
	if (mode>7) return -22;
	int rc;
	if (nofollow) rc=lstat_as(path,&st,&ino,uid,gid);
	else {
		long fd=open_as(path,0,0,0,1,uid,gid);
		if (fd<0) return (int)fd;
		rc=file_stat(fd,&st); ino=files[fd].ino; file_close(fd);
	}
	if (rc) return rc;
	ino.mode=access_type(st.type)|st.mode;
	return inode_access_as(&ino,mode,uid,gid) ? 0 : -13;
}
int file_chmod(long fd,unsigned mode)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (!mounted.write || f->kind==1 || f->kind>=10) return -30;
	if (minixinode(&mounted,f->id,&f->ino)<0) return -5;
	if (task_uid()!=0 && task_uid()!=f->ino.uid) return -1;
	if (task_uid() && f->ino.gid!=task_gid() && !task_member(f->ino.gid)) mode&=~02000;
	f->ino.mode=(f->ino.mode&0170000)|(mode&07777);
	inode_stamp(&f->ino,4);
	return commit(minixsave(&mounted,f->id,&f->ino));
}
static int file_readdir(long fd,struct direntx60 *out)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	out->ino=0;
	switch (f->kind) {
	case 3: break;
	case 4:
		for (int pid;(pid=task_pid_at(f->pos))>=0;) {
			f->pos++;
			if (!pid) continue;
			out->type=DIR; decimal(out->name,pid);
			return 1;
		}
		return 0;
	case 6:
		for (int used;(used=pty_index_used(f->pos))>=0;) {
			unsigned i=f->pos++;
			if (!used) continue;
			out->type=DEV; decimal(out->name,i);
			return 1;
		}
		return 0;
	case 7: case 8: case 9: {
		const char *name=f->kind==7 ? info_name(f->pos) : f->kind==8 ? dev_name(&f->pos) :
			f->pos<7 ? procfiles[f->pos] : 0;
		if (!name) return 0;
		out->type=f->kind!=8 ? REG : __builtin_strcmp(name,"pts") ? DEV : DIR;
		__builtin_strcpy(out->name,name); f->pos++;
		return 1;
	}
	case 10: return net_name(f->id,f->pos++,out->name) ? (out->type=net_type(f->id,out->name),1) : 0;
	default: return -20;
	}
	if (minixinode(&mounted,f->id,&f->ino)<0) return -5;
	while (f->pos+64<=f->ino.size) {
		struct { uint id; char name[60]; } ent;
		if (minixread(&mounted,&f->ino,f->pos,&ent,64)!=64) return -5;
		f->pos+=64;
		if (!ent.id || (ent.name[0]=='.' && (!ent.name[1] || (ent.name[1]=='.' && !ent.name[2])))) continue;
		struct minixino child;
		if (minixinode(&mounted,ent.id,&child)<0) return -5;
		out->ino=ent.id; out->type=stat_type(child.mode);
		__builtin_memcpy(out->name,ent.name,60); out->name[60]=0;
		return 1;
	}
	return 0;
}

int file_lock(int fd,unsigned flags)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	unsigned mode=flags&~4u;
	if (f->kind!=2 || (mode!=1 && mode!=2 && mode!=8)) return -22;
	if (mode==8) { f->lock=0; return 0; }
	if ((unsigned)f->lock==mode) return 0;
	f->lock=0;
	for (int i=3;i<nfiles;i++)
		if (files+i!=f && files[i].kind==2 && files[i].id==f->id &&
		    files[i].lock && (mode==2 || files[i].lock==2))
			return (flags&4) ? -11 : -4096;
	f->lock=mode;
	return 0;
}

static struct record { int64_t start,end; uint id; int pid,write; } *records;
static int nrecords;

int file_record(int fd,int op,int64_t *l,int pid)
{
	struct file *f=file_at(fd);
	if (!f) return -9;
	if (f->kind!=2 || l[0]<1 || l[0]>3 || l[2]<0 || l[3]<l[2]) return -22;
	int write=l[0]==2,lock=l[0]!=3;
	if (op && lock && (f->flags&3)==(write ? RD : WR)) return -9;
	struct record *spare[2]={0};
	int split=0;
	for (struct record *r=records;r<records+nrecords;r++) {
		if (!r->pid) {
			if (!spare[0]) spare[0]=r; else if (!spare[1]) spare[1]=r;
			continue;
		}
		if (r->id!=f->id || r->end<l[2] || r->start>l[3]) continue;
		if (r->pid==pid) {
			split|=r->start<l[2] && r->end>l[3];
			continue;
		}
		if (!lock || !(write || r->write)) continue;
		if (op) return op==1 ? -11 : -4096;
		l[0]=r->write+1; l[1]=r->pid; l[2]=r->start; l[3]=r->end;
		return 0;
	}
	if (!op) { l[0]=3; return 0; }
	if (lock+split && !spare[lock+split-1])
		return grow_table(&records,&nrecords,sizeof(*records)) ? -46 : file_record(fd,op,l,pid);
	for (struct record *r=records;r<records+nrecords;r++) {
		if (r->pid!=pid || r->id!=f->id || r->end<l[2] || r->start>l[3]) continue;
		int64_t end=r->end;
		if (split) { *spare[lock]=*r; spare[lock]->start=l[3]+1; }
		if (r->start<l[2]) r->end=l[2]-1;
		else if (end>l[3]) r->start=l[3]+1;
		else r->pid=0;
		if (split) break;
	}
	if (lock) *spare[0]=(struct record){l[2],l[3],f->id,pid,write};
	return 0;
}
void file_records(int fd,struct buf *b,int pid)
{
	if (fd<3 || fd>=nfiles || files[fd].kind!=2) return;
	for (struct record *r=records;r<records+nrecords;r++) if (r->pid && r->pid!=pid && r->id==files[fd].id)
		facts(b,"lock",4,(int64_t[]){r->write+1,r->start,r->end,r->pid});
}
int file_next_record(int fd,int pid,int *at,int64_t *l)
{
	while (*at<nrecords) {
		struct record *r=records+(*at)++;
		if (r->pid!=pid || r->id!=files[fd].id) continue;
		l[0]=r->write+1; l[1]=0; l[2]=r->start; l[3]=r->end;
		return 1;
	}
	return 0;
}
void file_unrecord(int fd,int pid)
{
	if (fd<3 || fd>=nfiles || files[fd].kind!=2) return;
	for (struct record *r=records;r<records+nrecords;r++)
		if (r->pid==pid && r->id==files[fd].id) r->pid=0;
}

int file_flags(int fd,unsigned flags,int set)
{
	if (!file_at(fd)) return -9;
	if (set) files[fd].flags=(files[fd].flags&~(APPEND|NONBLOCK))|(flags&(APPEND|NONBLOCK));
	return files[fd].flags&(3|APPEND|NONBLOCK);
}
void *file_load(const char *path,void *(*space)(size_t),size_t *size)
{
	struct minixino node; uint id=1;
	if (!drive.read || minixinode(&mounted,id,&node)<0) return NULL;
	while (*path) {
		while (*path=='/') path++;
		size_t n=0;
		while (path[n] && path[n]!='/') n++;
		if ((node.mode&0170000)!=0040000 || lookup(&node,path,n,&id) || !id || minixinode(&mounted,id,&node)<0) return NULL;
		path+=n;
	}
	char *data=(node.mode&0170000)==0100000 && node.size ? space(node.size) : NULL;
	if (!data) return NULL;
	for (uint at=0;at<node.size;at+=4096) {
		uint n=node.size-at<4096 ? node.size-at : 4096;
		if (minixread(&mounted,&node,at,data+at,n)!=(int)n) return NULL;
	}
	*size=node.size;
	return data;
}
