#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <mxabi.h>

enum { SELF_FD=-100 };
static const char *const paths[]={
	"/","/tmp","/tmp/fuzz","/tmp/fuzz/a","/tmp/fuzz/b","/tmp/fuzz/d","/tmp/fuzz/d/e","/tmp/fuzz/link","/tmp/fuzz/fifo",
	"/dev","/dev/null","/dev/zero","/dev/random","/dev/fb","/dev/kbd","/dev/mouse","/dev/audio","/dev/tty","/dev/ptmx",
	"/dev/fd","/dev/fd/0ctl","/dev/fd/3","/dev/fd/3ctl","/dev/fd/255ctl","/dev/fd/-1","/dev/storectl","/dev/pts/0","/dev/lost",
	"/kern","/kern/files","/kern/memory","/kern/log","/kern/pci","/kern/trace","/kern/interrupts","/kern/partitions","/kern/hostname",
	"/net","/net/ip","/net/tcp/new","/net/tcp/0/ctl","/net/tcp/0/data","/net/udp/new","/net/icmp/new","/net/tcp/99999/data","/net/route",
	"/net/dns","/proc","/proc/self","/proc/self/ctl","/proc/self/mem","/proc/self/maps","/proc/self/stat","/proc/1/ctl","/proc/1/mem",
	"/proc/99999/ctl","","////","../..","/bin/true/x","/etc/shadow",
	"/tmp/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
};
static const char *const verbs[]={
	"umask","uid","term","sync","size","signal","session","root","return","pgrp","pgid","nice","mask","lock","kill","job","hold",
	"groups","gid","flush","flock","flags","euid","end","egid","drain","control","cloexec","cd","break","alarm","mkdir","mkfifo",
	"chmod","lchmod","chown","lchown","times","ltimes","rename","link","linkfile","symlink","bind","connect","to","listen","shutdown",
	"reuse","keepalive","nodelay","clear","dup","pipe","map","unmap","tls","trace","name","priority","dhcp","up","down",""
};
static const long numbers[]={0,1,2,3,7,8,63,64,127,128,255,256,4095,4096,4097,65535,65536,0x7fffffff,0x80000000,0xffffffff,
	0x100000000,0x7fffffffffff,0x800000000000,0x7fffffffffffffff,(long)0x8000000000000000,-1,-2,-4096,1000,100000};
static unsigned long seed;
static char *area;
#define COUNT(a) (sizeof(a)/sizeof(*(a)))

static unsigned long any(unsigned long n)
{
	seed^=seed<<13; seed^=seed>>7; seed^=seed<<17;
	return n ? seed%n : seed;
}
static long number(void)
{
	return any(4) ? numbers[any(COUNT(numbers))]+(long)any(3)-1 : (long)any(0);
}
static unsigned long pointer(void)
{
	static const unsigned long odd[]={0,1,4096,0x100000,0x200000,0x100000000,0x40000000,0x7fffffffe000,0x7ffffffffff8,
		0x800000000000,0xffff800000000000,0xffffffff80000000,0xfffffffffffffff8,0xfee00000};
	if (any(3)) return (unsigned long)area+any(4)*4096+(any(2) ? any(4096) : 0);
	return any(4) ? odd[any(COUNT(odd))] : any(0);
}
static size_t length(void)
{
	return any(5) ? any(any(2) ? 16 : 9000) : (size_t)number();
}
static size_t order(char *out)
{
	int n=sprintf(out,"%s",verbs[any(COUNT(verbs))]);
	for (int i=any(6);i;i--) switch (any(5)) {
	case 0: n+=sprintf(out+n,"%c%s",any(3) ? ' ' : 0,paths[any(COUNT(paths))]); break;
	case 1: n+=sprintf(out+n," 10.0.2.%lu",any(300)); break;
	case 2: out[n++]=any(256); break;
	default: n+=sprintf(out+n," %ld",number());
	}
	return n+any(2);
}
static int descriptor(void)
{
	static const int odd[]={-1,SELF_FD,-101,-102,-103,-200,-355,-356,-357,-1000,255,256,1<<30};
	return any(4) ? (int)any(24) : odd[any(COUNT(odd))];
}
static void step(int root)
{
	static char text[2048];
	const char *path=paths[any(COUNT(paths))];
	int fd=descriptor();
	switch (any(14)) {
	case 0: case 1: sys(CALL_READ,fd,pointer(),length()); break;
	case 2: if (fd>2 || fd<0) sys(CALL_WRITE,fd,pointer(),length()); break;
	case 3: case 4: case 5: sys(CALL_WRITE,any(3) ? fd>2 || fd<0 ? fd : SELF_FD : SELF_FD,(long)text,order(text)); break;
	case 6: case 7: sys(CALL_OPEN,any(8) ? (long)path : (long)pointer(),any(2) ? any(1024)|64 : (unsigned long)number()|64,number()); break;
	case 8: if (fd>2) sys(CALL_CLOSE,fd,0,0); break;
	case 9: sys(CALL_SEEK,fd,number(),any(6)); break;
	case 10: sys(CALL_STAT,any(8) ? (long)path : (long)pointer(),pointer(),any(4) ? 0 : number()); break;
	case 11: sys(CALL_POLL,pointer(),any(3) ? any(40) : (unsigned long)number(),any(3)); break;
	case 12: if (!root) sys(CALL_REMOVE,any(8) ? (long)path : (long)pointer(),number(),0);
		sys(CALL_WAIT,any(3) ? -1 : number(),pointer(),1|number()); break;
	default:
		if (!any(20)) sys(CALL_EXEC,any(3) ? (long)"/tmp/fuzz/a" : (long)pointer(),pointer(),pointer());
		else if (!any(6)) { long pid=sys(CALL_FORK,0,0,0); if (!pid) _exit(any(256)); }
		else sys(any(3) ? any(20) : (unsigned long)number(),number(),number(),number());
	}
}
static void child(unsigned long start,int uid,time_t stop)
{
	seed=start*0x9e3779b97f4a7c15ul|1;
	static char room[6*4096];
	area=room+(-(unsigned long)room&4095);
	for (int i=0;i<5*4096;i++) area[i]=any(256);
	for (int i=1;i<32;i++) signal(i,any(2) ? SIG_IGN : SIG_DFL);
	setsid();
	for (int i=0,fd=open("/dev/null",O_RDWR);i<3;i++) dup2(fd,i);
	chdir("/tmp/fuzz");
	if (uid && setuid(uid)) _exit(1);
	while (time(0)<stop) step(!uid);
	_exit(0);
}
static void damage(unsigned long start,int uid,const char *from)
{
	static char image[1<<20],name[64];
	int fd=open(from,O_RDONLY),n=read(fd,image,sizeof(image)),out;
	seed=start*0x9e3779b97f4a7c15ul|1;
	close(fd);
	setsid();
	sprintf(name,"/tmp/fuzz/x%d",getpid());
	for (int i=1+any(6);i;i--) {
		int at=any(any(3) ? 512 : n);
		if (any(2)) image[at]=any(256);
		else { long v=number(); memcpy(image+(at&~7),&v,8); }
	}
	out=open(name,O_CREAT|O_WRONLY|O_TRUNC,0755);
	write(out,image,any(10) ? n : any(n)); close(out);
	for (int i=0,null=open("/dev/null",O_RDWR);i<3;i++) dup2(null,i);
	if (!(out=fork())) {
		if (uid && setuid(uid)) _exit(1);
		execl(name,"x","y",(char *)0);
		_exit(9);
	}
	for (int i=0;i<30 && !waitpid(out,0,WNOHANG);i++) usleep(10000);
	kill(out,9); waitpid(out,0,WNOHANG); unlink(name); _exit(0);
}
int main(int argc,char **argv)
{
	int workers=atoi(argv[1]),uid=atoi(argv[3]),status;
	time_t stop=time(0)+atoi(argv[2]),since[64]={0};
	unsigned long start=strtoul(argv[4],0,10),born=0;
	pid_t pids[64]={0},pid;
	mkdir("/tmp/fuzz",0777); chmod("/tmp/fuzz",0777);
	for (int busy=1;busy;usleep(20000)) {
		busy=0;
		while ((pid=waitpid(-1,&status,WNOHANG))>0)
			for (int i=0;i<workers;i++) if (pids[i]==pid) pids[i]=0;
		for (int i=0;i<workers;i++) {
			if (!pids[i] && time(0)<stop) {
				if (!(pid=fork())) { if (argc>5) damage(start+born,uid,argv[5]); child(start+born,uid,stop); }
				if (pid>0) { pids[i]=pid; since[i]=time(0); born++; }
			}
			if (pids[i] && time(0)>since[i]+3) { kill(-pids[i],9); kill(pids[i],9); }
			busy|=!!pids[i];
		}
	}
	printf("%lu processes\n",born);
	return 0;
}
