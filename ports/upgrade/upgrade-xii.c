#include <dirent.h>
#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define READY "/upgrade"
#define STAGE "/upgrade.new"
#define KERNEL "/boot/kernel-amd64.elf"

__asm__(".section .rodata\nsystem_gz: .incbin \"system.gz\"\nsystem_end: .byte 0\n.text");
extern const unsigned char system_gz[],system_end[];
static z_stream stream;

static size_t take(void *out,size_t size)
{
	stream.next_out=out; stream.avail_out=size;
	int rc=inflate(&stream,Z_SYNC_FLUSH);
	if (rc!=Z_OK && rc!=Z_STREAM_END) errx(1,"damaged system");
	return size-stream.avail_out;
}
static void discard(const char *path)
{
	char inner[256];
	struct dirent *d;
	DIR *dir=opendir(path);
	while (dir && (d=readdir(dir))) {
		if (!strcmp(d->d_name,".") || !strcmp(d->d_name,"..")) continue;
		snprintf(inner,sizeof(inner),"%s/%s",path,d->d_name);
		if (unlink(inner)) discard(inner);
	}
	if (dir) closedir(dir);
	rmdir(path);
}
static void clean(void) { discard(STAGE); }
static int kept(const char *name,int exists)
{
	if (!strcmp(name,"/bin/setup-xii")) return !exists;
	return exists && (!strcmp(name,"/boot/grubenv") || (!strncmp(name,"/etc/",5) && strcmp(name,"/etc/version")));
}
static void unpack(const char *name,uint32_t size)
{
	static char buf[65536];
	char path[256];
	struct stat old={.st_mode=strncmp(name,"/bin/",5) ? 0644 : 0555};
	int fd=-1;
	if (!kept(name,!stat(name,&old))) {
		snprintf(path,sizeof(path),STAGE "%s",name);
		for (char *p=path+1;(p=strchr(p,'/'));*p++='/') { *p=0; mkdir(path,0755); }
		if ((fd=open(path,O_WRONLY|O_CREAT|O_EXCL,0600))<0) err(1,"%s",path);
	}
	while (size) {
		size_t n=take(buf,size<sizeof(buf) ? size : sizeof(buf));
		if (!n) errx(1,"damaged system");
		if (fd>=0 && write(fd,buf,n)!=(ssize_t)n) err(1,"%s",path);
		size-=n;
	}
	if (fd<0) return;
	if (close(fd) || chown(path,old.st_uid,old.st_gid) || chmod(path,old.st_mode&07777)) err(1,"%s",path);
}
static void room(void)
{
	char line[64];
	unsigned long avail=0;
	uint32_t size;
	FILE *f=fopen("/kern/storage","r");
	memcpy(&size,system_end-4,4);
	while (f && fgets(line,sizeof(line),f)) {
		if (!strcmp(line,"device ramdisk\n")) errx(1,"this is the live system, install it with setup-xii");
		sscanf(line,"free_kib %lu",&avail);
	}
	if (avail<size/1024+4096) errx(1,"needs %u MiB of free space",size/1048576+5);
}
int main(void)
{
	struct { uint32_t size; char name[64]; } head;
	if (geteuid()) errx(1,"must be root");
	if (!access(READY "/bin/init",F_OK) && access(READY KERNEL,F_OK)) errx(1,"an upgrade is waiting for a reboot");
	discard(STAGE);
	if (!rename(READY,STAGE)) discard(STAGE);
	room();
	atexit(clean);
	stream.next_in=(void *)system_gz; stream.avail_in=system_end-system_gz;
	if (inflateInit2(&stream,16+MAX_WBITS)!=Z_OK) errx(1,"out of memory");
	size_t n;
	while ((n=take(&head,sizeof(head)))) {
		if (n!=sizeof(head) || head.name[63]) errx(1,"damaged system");
		unpack(head.name,head.size);
	}
	sync();
	if (rename(STAGE,READY) || rename(READY KERNEL,KERNEL)) err(1,"cannot switch");
	sync();
	puts("ready, reboot");
	return 0;
}
