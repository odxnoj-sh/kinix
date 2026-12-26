#include <mxabi.h>
#include <stdint.h>
#include <string.h>
#include <poll.h>
#include <termios.h>
#include <sys/ioctl.h>

enum { RD, WR, RW, NONBLOCK=64, CLOEXEC=128, DESCRIPTORS=256 };
struct text { size_t n; char s[480]; };
struct endpoint { unsigned short family,port; unsigned char ip[4]; unsigned pad[2]; };

long sys(int number,unsigned long a,unsigned long b,unsigned long c)
{
	long n=number;
	asm volatile("syscall" : "+a"(n) : "D"(a),"S"(b),"d"(c) : "rcx","r11","memory","cc");
	return n;
}
static void add(struct text *t,const char *s)
{
	size_t n=strlen(s);
	if (t->n>=sizeof(t->s) || n>=sizeof(t->s)-t->n) { t->n=sizeof(t->s); return; }
	memcpy(t->s+t->n,s,n+1);
	t->n+=n;
}
static void digits(struct text *t,long v,int base)
{
	char s[24];
	int at=23;
	unsigned long u=v<0 ? -(unsigned long)v : (unsigned long)v;
	s[at]=0;
	do s[--at]='0'+u%base; while (u/=base);
	if (v<0) s[--at]='-';
	add(t,s+at);
}
static struct text *say(struct text *t,const char *verb,int count,const long *v)
{
	t->n=0;
	add(t,verb);
	for (int i=0;i<count;i++) { add(t," "); digits(t,v[i],10); }
	return t;
}
#define SAY(t,verb,...) say(t,verb,sizeof((long[]){__VA_ARGS__})/sizeof(long),(long[]){__VA_ARGS__})
static long done(long n) { return n<0 ? n : 0; }
static long tell(long fd,struct text *t)
{
	return t->n>=sizeof(t->s) ? -36 : done(sys(CALL_WRITE,fd,(long)t->s,t->n+1));
}
static long self(struct text *t) { return tell(SELF,t); }
static long deliver(const char *path,struct text *t)
{
	if (t->n>=sizeof(t->s)) return -36;
	long fd=sys(CALL_OPEN,(long)path,WR|CLOEXEC,0);
	if (fd<0) return fd;
	long rc=done(sys(CALL_WRITE,fd,(long)t->s,t->n+1));
	sys(CALL_CLOSE,fd,0,0);
	return rc;
}
static long fetch(const char *path,char *out,size_t cap)
{
	long fd=sys(CALL_OPEN,(long)path,RD|CLOEXEC,0);
	if (fd<0) return fd;
	long n=sys(CALL_READ,fd,(long)out,cap-1);
	sys(CALL_CLOSE,fd,0,0);
	out[n>0 ? n : 0]=0;
	return n;
}
static const char *line(const char *text,const char *name)
{
	size_t n=strlen(name);
	while (text && (strncmp(text,name,n) || text[n]!=' ')) {
		text=strchr(text,'\n');
		if (text) text++;
	}
	return text ? text+n+1 : 0;
}
static int numbers(const char *at,long *v,int count)
{
	int i=0;
	while (at && i<count && (*at=='-' || (*at>='0' && *at<='9'))) {
		int minus=*at=='-';
		unsigned long n=0;
		at+=minus;
		while (*at>='0' && *at<='9') n=n*10+*at++-'0';
		v[i++]=minus ? -n : n;
		if (*at!=' ') break;
		at++;
	}
	return i;
}
static long own(const char *name,int index)
{
	char text[320];
	long v[4]={0},n=sys(CALL_READ,SELF,(long)text,strcmp(name,"pid") ? sizeof(text)-1 : 48);
	text[n>0 ? n : 0]=0;
	numbers(line(text,name),v,4);
	return v[index];
}
static char *fdpath(char out[24],long fd,const char *end)
{
	struct text t;
	SAY(&t,"/dev/fd/",(unsigned long)fd<DESCRIPTORS ? fd : DESCRIPTORS);
	memcpy(out,t.s,8);
	strcpy(out+8,t.s+9);
	return strcat(out,end);
}
static long control(long fd) { return (unsigned long)fd<DESCRIPTORS ? CTL(fd) : -1; }
static long fdtell(long fd,struct text *t) { return tell(control(fd),t); }
static long fdask(long fd,char *out,size_t cap)
{
	long n=sys(CALL_READ,control(fd),(long)out,cap-1);
	out[n>0 ? n : 0]=0;
	return n;
}
static long fdfact(long fd,const char *name,long missing)
{
	char text[512];
	long v,rc=fdask(fd,text,sizeof(text));
	return rc<0 ? rc : numbers(line(text,name),&v,1) ? v : missing;
}
static long named(struct text *t,const char *path)
{
	add(t," "); add(t,path);
	return tell(STORE,t);
}
static long both(const char *verb,const char *first,const char *second)
{
	struct text t;
	say(&t,verb,0,0);
	add(&t," "); add(&t,first);
	t.n++;
	add(&t,second);
	return tell(STORE,&t);
}

long x_READ(long fd,long p,long n) { return sys(CALL_READ,fd,p,n); }
long x_WRITE(long fd,long p,long n) { return sys(CALL_WRITE,fd,p,n); }
long x_OPEN(long path,long flags,long unused) { (void)unused; return sys(CALL_OPEN,path,flags,0666); }
long x_OPENMODE(long path,long flags,long mode) { return sys(CALL_OPEN,path,flags,mode); }
long x_CLOSE(long fd,long a,long b) { (void)a; (void)b; return sys(CALL_CLOSE,fd,0,0); }
long x_LSEEK(long fd,long pos,long whence) { return (unsigned long)whence>2 ? -22 : sys(CALL_SEEK,fd,pos,whence); }
long x_FTRUNCATE(long fd,long size,long unused) { (void)unused; return sys(CALL_SEEK,fd,size,SEEK_CUT); }
static long pair(int *fds,const char *device,long mode,long other)
{
	char path[24];
	long first=sys(CALL_OPEN,(long)device,mode,0);
	if (first<0) return first;
	long second=sys(CALL_OPEN,(long)fdpath(path,first,""),other|OPEN_PEER,0);
	if (second<0) { sys(CALL_CLOSE,first,0,0); return second; }
	fds[0]=first; fds[1]=second;
	return 0;
}
long x_PIPE(long fds,long a,long b) { (void)a; (void)b; return pair((int *)fds,"/dev/pipe",RD,WR); }
long x_DUP(long fd,long to,long unused)
{
	char path[24];
	(void)unused;
	return sys(CALL_OPEN,(long)fdpath(path,fd,""),OPEN_SAME|(to<0 ? 0 : OPEN_AT),to<0 ? 0 : to);
}

static long status(const char *path,long flags,long out,long times)
{
	struct { struct mx_statx_request x; struct mx_time_request t[3]; } all;
	long rc=sys(CALL_STAT,(long)path,(long)&all,flags);
	if (rc) return rc;
	memcpy((void *)out,&all.x,sizeof(all.x));
	if (times) memcpy((void *)times,all.t,sizeof(all.t));
	return 0;
}
static long shortened(const char *path,long out)
{
	struct mx_statx_request x;
	long rc=status(path,0,(long)&x,0);
	if (!rc) memcpy((void *)out,&x,5*sizeof(int));
	return rc;
}
long x_STAT(long path,long out,long unused) { (void)unused; return shortened((char *)path,out); }
long x_FSTAT(long fd,long out,long unused) { char path[24]; (void)unused; return shortened(fdpath(path,fd,""),out); }
long x_STATX(long path,long out,long times) { return status((char *)path,0,out,times); }
long x_LSTATX(long path,long out,long times) { return status((char *)path,OPEN_NOFOLLOW,out,times); }
long x_FSTATX(long fd,long out,long times) { char path[24]; return status(fdpath(path,fd,""),0,out,times); }
long x_ACCESSX(long path,long mode,long flags) { return sys(CALL_OPEN,path,OPEN_TEST|flags,mode); }
long x_READLINK(long path,long out,long n)
{
	if (n<1 || n>0x7fffffff) return -22;
	long fd=sys(CALL_OPEN,path,OPEN_LINK|CLOEXEC,0);
	if (fd<0) return fd;
	n=sys(CALL_READ,fd,out,n);
	sys(CALL_CLOSE,fd,0,0);
	return n;
}
long x_READDIRX(long fd,long out,long unused)
{
	struct { int ino,type; char name[61]; } entry;
	char path[24];
	(void)unused;
	long n=sys(CALL_READ,fd,(long)&entry,sizeof(entry));
	if (n==-21) {
		n=sys(CALL_OPEN,(long)fdpath(path,fd,""),OPEN_SAME|OPEN_AT|OPEN_DIRECTORY,fd);
		if (n>=0) n=sys(CALL_READ,fd,(long)&entry,sizeof(entry));
	}
	if (n<1) return n;
	memcpy((void *)out,&entry,8+sizeof(entry.name));
	return 1;
}
long x_READDIR(long fd,long out,long unused)
{
	struct { int ino,type; char name[61]; } entry;
	long n=x_READDIRX(fd,(long)&entry,unused);
	if (n>0) strcpy((char *)out,entry.name);
	return n;
}
long x_DIRREWIND(long fd,long a,long b) { (void)a; (void)b; return sys(CALL_SEEK,fd,0,0); }

long x_UNLINK(long path,long a,long b) { (void)a; (void)b; return sys(CALL_REMOVE,path,0,0); }
long x_RMDIR(long path,long a,long b) { (void)a; (void)b; return sys(CALL_REMOVE,path,1,0); }
static long moded(const char *verb,long mode,long path)
{
	struct text t;
	say(&t,verb,0,0);
	add(&t," "); digits(&t,mode,8);
	return named(&t,(char *)path);
}
long x_MKDIR(long path,long mode,long unused) { (void)unused; return moded("mkdir",mode ? mode : 0777,path); }
long x_MKDIRMODE(long path,long mode,long unused) { (void)unused; return moded("mkdir",mode,path); }
long x_MKFIFO(long path,long mode,long unused) { (void)unused; return moded("mkfifo",mode,path); }
long x_CHMOD(long path,long mode,long unused) { (void)unused; return moded("chmod",mode,path); }
long x_LCHMOD(long path,long mode,long unused) { (void)unused; return moded("lchmod",mode,path); }
long x_FCHMOD(long fd,long mode,long unused) { char path[24]; (void)unused; return moded("chmod",mode,(long)fdpath(path,fd,"")); }
static long owned(const char *verb,const char *path,long uid,long gid)
{
	struct text t;
	return named(SAY(&t,verb,(int)uid,(int)gid),path);
}
long x_CHOWN(long path,long uid,long gid) { return owned("chown",(char *)path,uid,gid); }
long x_LCHOWN(long path,long uid,long gid) { return owned("lchown",(char *)path,uid,gid); }
long x_FCHOWN(long fd,long uid,long gid) { char path[24]; return owned("chown",fdpath(path,fd,""),uid,gid); }
static long timed(const char *verb,const char *path,const struct mx_time_request *times)
{
	static const struct mx_time_request now[2]={{0,0,MX_UTIME_NOW},{0,0,MX_UTIME_NOW}};
	struct text t;
	if (!times) times=now;
	return named(SAY(&t,verb,(long)times[0].hi<<32|times[0].lo,times[0].ns,(long)times[1].hi<<32|times[1].lo,times[1].ns),path);
}
long x_UTIMENS(long path,long times,long unused) { (void)unused; return timed("times",(char *)path,(void *)times); }
long x_LUTIMENS(long path,long times,long unused) { (void)unused; return timed("ltimes",(char *)path,(void *)times); }
long x_FUTIMENS(long fd,long times,long unused) { char path[24]; (void)unused; return timed("times",fdpath(path,fd,""),(void *)times); }
long x_LINK(long old,long new,long unused) { (void)unused; return both("link",(char *)old,(char *)new); }
long x_LINKFILE(long old,long new,long unused) { (void)unused; return both("linkfile",(char *)old,(char *)new); }
long x_SYMLINK(long path,long target,long unused) { (void)unused; return both("symlink",(char *)target,(char *)path); }
long x_RENAME(long old,long new,long unused) { (void)unused; return both("rename",(char *)old,(char *)new); }

long x_FORK(long borrow,long a,long b) { (void)a; (void)b; return sys(CALL_FORK,borrow,0,0); }
long x_EXEC(long path,long args,long env) { return sys(CALL_EXEC,path,args,env); }
long x_EXIT(long code,long a,long b) { (void)a; (void)b; return sys(CALL_EXIT,code,0,0); }
long x_WAITX(long pid,long out,long options) { return sys(CALL_WAIT,pid,out,options); }
long x_WAIT(long pid,long out,long unused)
{
	int state=0;
	(void)unused;
	pid=sys(CALL_WAIT,pid,(long)&state,0);
	if (pid>0 && out) *(int *)out=state&127 ? 128+(state&127) : state>>8&255;
	return pid;
}
long x_SBRK(long change,long a,long b)
{
	static long end;
	struct text t;
	(void)a; (void)b;
	if (!end) end=own("break",0);
	long old=end,rc=change ? self(SAY(&t,"break",old+change)) : 0;
	if (rc) return rc;
	end+=change;
	return old;
}
long x_JOBCTL(long op,long pid,long unused)
{
	struct text t;
	(void)unused;
	if (op==0) return pid && own("pid",1)!=1 ? -1 : self(say(&t,"job",0,0));
	return op==4 ? self(SAY(&t,"end",pid)) : 0;
}

long x_GETPID(long a,long b,long c) { (void)a; (void)b; (void)c; return own("pid",0); }
long x_GETPPID(long a,long b,long c) { (void)a; (void)b; (void)c; return own("pid",1); }
static long process(long pid,char *text,size_t cap)
{
	struct text t;
	SAY(&t,"/proc/",pid);
	memmove(t.s+6,t.s+7,t.n-6);
	t.n--;
	add(&t,"/status");
	return fetch(t.s,text,cap);
}
static long membership(long pid,const char *name,int index)
{
	char text[512];
	long v=-3;
	if (!pid || pid==own("pid",0)) return own("pid",index);
	if (pid<0 || process(pid,text,sizeof(text))<0) return -3;
	numbers(line(text,name),&v,1);
	return v;
}
long x_GETPGID(long pid,long a,long b) { (void)a; (void)b; return membership(pid,"pgid",2); }
long x_GETSID(long pid,long a,long b) { (void)a; (void)b; return membership(pid,"sid",3); }
long x_SETPGID(long pid,long group,long unused)
{
	struct text t;
	(void)unused;
	return self(pid ? SAY(&t,"pgid",group,pid) : SAY(&t,"pgid",group));
}
long x_SETSID(long a,long b,long c)
{
	struct text t;
	(void)a; (void)b; (void)c;
	long rc=self(say(&t,"session",0,0));
	return rc ? rc : own("pid",0);
}
static long place(const char *verb,const char *path)
{
	struct text t;
	say(&t,verb,0,0);
	add(&t," "); add(&t,path);
	return self(&t);
}
long x_CHDIR(long path,long a,long b) { (void)a; (void)b; return place("cd",(char *)path); }
long x_CHROOT(long path,long a,long b) { (void)a; (void)b; return place("root",(char *)path); }
long x_GETCWD(long out,long size,long unused)
{
	char text[4096];
	(void)unused;
	long n=sys(CALL_READ,SELF,(long)text,sizeof(text)-1);
	if (n<0) return n;
	text[n-1]=0;
	const char *path=line(text,"cd");
	size_t len=strlen(path)+1;
	if (len>(unsigned long)size) return -34;
	memcpy((void *)out,path,len);
	return 0;
}
long x_UMASK(long mask,long a,long b)
{
	struct text t;
	(void)a; (void)b;
	long old=own("umask",0);
	say(&t,"umask",0,0);
	add(&t," "); digits(&t,mask&0777,8);
	self(&t);
	return old/100%10<<6|old/10%10<<3|old%10;
}
long x_GETCRED(long which,long a,long b)
{
	(void)a; (void)b;
	return (unsigned long)which>5 ? -22 : own(which&1 ? "gid" : "uid",which/2);
}
static long become(const char *verb,long id)
{
	struct text t;
	return self(SAY(&t,verb,(unsigned)id));
}
long x_SETCRED(long group,long id,long unused) { (void)unused; return become(group ? "gid" : "uid",id); }
long x_SETEID(long group,long id,long unused) { (void)unused; return become(group ? "egid" : "euid",id); }
long x_GETGROUPS(long n,long out,long unused)
{
	char text[1024];
	long v[16],got=sys(CALL_READ,SELF,(long)text,sizeof(text)-1);
	(void)unused;
	text[got>0 ? got : 0]=0;
	int count=numbers(line(text,"groups"),v,16);
	if (!n) return count;
	if (n<count) return -22;
	for (int i=0;i<count;i++) ((unsigned *)out)[i]=v[i];
	return count;
}
long x_SETGROUPS(long n,long ids,long unused)
{
	struct text t;
	long v[16];
	(void)unused;
	if (n<0 || n>16) return -22;
	for (int i=0;i<n;i++) v[i]=((unsigned *)ids)[i];
	return self(say(&t,"groups",n,v));
}
long x_GETPRIO(long which,long who,long unused)
{
	static const char *const keys[]={"pid","pgid","ruid"};
	struct { int ino,type; char name[61]; } entry;
	char text[512];
	long best=40,v,nice,pid;
	(void)unused;
	if ((unsigned long)which>2 || who<0) return -22;
	if (!which && !who) return own("nice",0)+20;
	if (!who) who=which==1 ? own("pid",2) : own("uid",1);
	long fd=sys(CALL_OPEN,(long)"/proc",OPEN_DIRECTORY|CLOEXEC,0);
	if (fd<0) return fd;
	while (sys(CALL_READ,fd,(long)&entry,sizeof(entry))>0) {
		if (!numbers(entry.name,&pid,1) || process(pid,text,sizeof(text))<0) continue;
		if (numbers(line(text,keys[which]),&v,1) && v==who && numbers(line(text,"nice_encoded"),&nice,1) && nice<best) best=nice;
	}
	sys(CALL_CLOSE,fd,0,0);
	return best==40 ? -3 : best;
}
long x_SETPRIO(long which,long who,long value)
{
	struct text t;
	return self(SAY(&t,"nice",value,which,who));
}
long x_CPUTIME(long out,long a,long b)
{
	unsigned long v[2]={own("ticks",0),own("ticks",1)};
	(void)a; (void)b;
	*(struct mx_cpu_time *)out=(struct mx_cpu_time){v[0],v[0]>>32,v[1],v[1]>>32};
	return 0;
}

long x_SIGSEND(long pid,long sig,long unused)
{
	struct text t;
	(void)unused;
	return self(SAY(&t,"kill",(int)sig,(int)pid));
}
long x_KILL(long pid,long sig,long unused) { return x_SIGSEND(pid,sig ? sig : 15,unused); }
struct action { uint64_t handler,mask,restorer; uint32_t flags; };
long x_SIGACTIONX(long sig,long in,long out)
{
	struct text t;
	struct action old={0},*new=(void *)in;
	if (sig<1 || sig>31) return -22;
	if (out) {
		char text[4096];
		long v[5],n=sys(CALL_READ,SELF,(long)text,sizeof(text)-1);
		text[n>0 ? n : 0]=0;
		for (const char *at=line(text,"signal");at;at=line(at,"signal")) {
			if (numbers(at,v,5)!=5 || v[0]!=sig) continue;
			old=(struct action){v[1],v[2],v[4],v[3]};
			break;
		}
	}
	long rc=new ? self(SAY(&t,"signal",sig,new->handler,new->mask,new->flags,new->restorer)) : 0;
	if (!rc && out) *(struct action *)out=old;
	return rc;
}
long x_SIGMASK(long how,long in,long out)
{
	struct text t;
	uint32_t old=0,next=in ? *(uint32_t *)in : 0;
	if ((unsigned long)how>3) return -22;
	if (out || how<2) old=own("mask",0);
	if (out) *(uint32_t *)out=old;
	if (!in) return 0;
	return self(SAY(&t,how==3 ? "hold" : "mask",how==0 ? old|next : how==1 ? old&~next : next));
}
long x_SIGPENDING(long out,long a,long b) { (void)a; (void)b; *(uint32_t *)out=own("pending",0); return 0; }
long x_SIGRETURN(long a,long b,long c) { (void)a; (void)b; (void)c; return sys(CALL_WRITE,SELF,(long)"return",6); }
long x_TIMER(long first,long every,long old)
{
	struct text t;
	if (old) for (int i=0;i<2;i++) ((uint32_t *)old)[i]=own("alarm",i);
	return first<0 ? 0 : self(SAY(&t,"alarm",first,every));
}
long x_ALARM(long seconds,long a,long b)
{
	uint32_t old[2];
	(void)a; (void)b;
	if (seconds<0 || seconds>21474836) return -22;
	long rc=x_TIMER(seconds*100,0,(long)old);
	return rc ? rc : (old[0]+99)/100;
}

long x_POLL(long files,long n,long timeout) { return sys(CALL_POLL,files,n,timeout); }
long x_READY(long fd,long mode,long unused)
{
	struct pollfd p={fd,mode==WR ? POLLOUT : POLLIN,0};
	(void)unused;
	long rc=sys(CALL_POLL,(long)&p,1,0);
	return rc<0 ? rc : p.revents&POLLNVAL ? -9 : !!p.revents;
}
long x_NAP(long ms,long a,long b) { (void)a; (void)b; return sys(CALL_POLL,0,0,ms); }
long x_SLEEP(long ticks,long a,long b)
{
	(void)a; (void)b;
	return ticks<0 || ticks>0x7fffffff ? -22 : sys(CALL_POLL,0,0,ticks*10);
}
long x_CLOCK(long id,long out,long unused)
{
	char text[120];
	long v[4],*time=(long *)out,n=sys(CALL_READ,SELF,(long)text,sizeof(text)-1);
	(void)unused;
	if (id!=1 && id!=4) return -22;
	text[n>0 ? n : 0]=0;
	n=numbers(line(text,"now"),v,4);
	if (id==1 && n<4) return -5;
	time[0]=id==1 ? v[2] : v[0]/100;
	time[1]=id==1 ? v[3] : v[0]%100*10000000+v[1];
	return 0;
}
long x_MONOTICKS(long a,long b,long c) { (void)a; (void)b; (void)c; return own("now",0); }

long x_ISATTY(long fd,long a,long b)
{
	struct mx_statx_request x;
	(void)a; (void)b;
	long rc=x_FSTATX(fd,(long)&x,0);
	return rc ? rc : x.type==7;
}
long x_TTYNAME(long fd,long out,long size)
{
	char text[512];
	long rc=fdask(fd,text,sizeof(text));
	if (rc<0) return rc;
	const char *name=line(text,"name");
	if (!name) return -25;
	size_t n=strchr(name,'\n')-name;
	if (!out || n>=(unsigned long)size) return -34;
	memcpy((void *)out,name,n);
	((char *)out)[n]=0;
	return 0;
}
long x_TTYGET(long fd,long out,long unused)
{
	char text[512];
	long v[14],rc=fdask(fd,text,sizeof(text));
	(void)unused;
	if (rc<0) return rc;
	if (numbers(line(text,"term"),v,14)!=14) return -25;
	struct termios t={v[0],v[1],v[2],v[3],{0},v[12],v[13]};
	for (int i=0;i<8;i++) t.c_cc[i]=v[4+i];
	memcpy((void *)out,&t,sizeof(t));
	return 0;
}
long x_TTYSET(long fd,long in,long when)
{
	const struct termios *p=(void *)in;
	const cc_t *c=p->c_cc;
	struct text t;
	return fdtell(fd,SAY(&t,"term",when,p->c_iflag,p->c_oflag,p->c_cflag,p->c_lflag,
		c[0],c[1],c[2],c[3],c[4],c[5],c[6],c[7],p->c_ispeed,p->c_ospeed));
}
long x_TTYGETPGRP(long fd,long a,long b)
{
	(void)a; (void)b;
	long group=fdfact(fd,"pgrp",-25);
	return group==-1 ? -25 : group;
}
long x_TTYSETPGRP(long fd,long group,long unused) { struct text t; (void)unused; return fdtell(fd,SAY(&t,"pgrp",group)); }
long x_PTYOPEN(long fds,long name,long size)
{
	long rc=pair((int *)fds,"/dev/pty",RW,RW);
	if (rc || !name) return rc;
	rc=x_TTYNAME(((int *)fds)[1],name,size);
	if (!rc) return 0;
	for (int i=0;i<2;i++) sys(CALL_CLOSE,((int *)fds)[i],0,0);
	return -22;
}
long x_PTYWIN(long fd,long arg,long op)
{
	struct text t;
	struct winsize *w=(void *)arg;
	char text[512];
	long v[4],rc;
	switch (op) {
	case 0:
		if ((rc=fdask(fd,text,sizeof(text)))<0) return rc;
		if (numbers(line(text,"size"),v,4)!=4) return -25;
		*w=(struct winsize){v[0],v[1],v[2],v[3]};
		return 0;
	case 1: return fdtell(fd,SAY(&t,"size",w->ws_row,w->ws_col,w->ws_xpixel,w->ws_ypixel));
	case 2: return fdtell(fd,say(&t,"control",0,0));
	case 3: return fdtell(fd,say(&t,"drain",0,0));
	case 4: return fdtell(fd,SAY(&t,"flush",arg));
	default: return -22;
	}
}

static long heldby(long fd,long *lock)
{
	char text[65536];
	long v[4],rc=fdask(fd,text,sizeof(text));
	if (rc<0) return rc;
	if (lock[0]<1 || lock[0]>3 || lock[2]<0 || lock[3]<lock[2]) return -22;
	for (const char *at=line(text,"lock");at;at=line(at,"lock")) {
		if (numbers(at,v,4)!=4 || v[2]<lock[2] || v[1]>lock[3] || lock[0]==3 || (lock[0]!=2 && v[0]!=2)) continue;
		lock[0]=v[0]; lock[1]=v[3]; lock[2]=v[1]; lock[3]=v[2];
		return 0;
	}
	lock[0]=3;
	return 0;
}
long x_FCTL(long fd,long op,long value)
{
	struct text t;
	char path[24];
	long *lock=(void *)value;
	switch (op) {
	case 1: return fdfact(fd,"cloexec",-9);
	case 2: return fdtell(fd,SAY(&t,"cloexec",value));
	case 3: return fdfact(fd,"flags",-9);
	case 4: return fdtell(fd,SAY(&t,"flags",value));
	case 6: case 7: return sys(CALL_OPEN,(long)fdpath(path,fd,""),OPEN_SAME|OPEN_FROM|(op==7 ? CLOEXEC : 0),value);
	case 8: return heldby(fd,lock);
	case 9: case 10: return fdtell(fd,SAY(&t,"lock",op-9,lock[0],lock[2],lock[3]));
	default: return -22;
	}
}
long x_GETFL(long fd,long a,long b) { (void)a; (void)b; return x_FCTL(fd,3,0); }
long x_FLOCK(long fd,long how,long unused) { struct text t; (void)unused; return fdtell(fd,SAY(&t,"flock",how)); }

static void number_address(struct text *t,const struct endpoint *a)
{
	for (int i=0;i<4;i++) { add(t,i ? "." : " "); digits(t,a->ip[i],10); }
	add(t," "); digits(t,(a->port&255)<<8|a->port>>8,10);
}
static int read_address(const char *at,struct endpoint *a)
{
	long v;
	*a=(struct endpoint){.family=2};
	for (int i=0;i<4;i++) {
		if (!numbers(at,&v,1)) return 0;
		a->ip[i]=v;
		at+=strcspn(at,i<3 ? "." : " ")+1;
	}
	if (!numbers(at,&v,1)) return 0;
	a->port=(v&255)<<8|v>>8;
	return 1;
}
static long whereis(long fd,const char *name,long out,long size)
{
	char text[512];
	struct endpoint a;
	unsigned *len=(void *)size;
	long rc=fdask(fd,text,sizeof(text));
	if (rc<0) return rc;
	if (!line(text,"socket")) return -88;
	const char *at=line(text,name);
	if (!at || !read_address(at,&a)) return -107;
	memcpy((void *)out,&a,*len<sizeof(a) ? *len : sizeof(a));
	*len=sizeof(a);
	return 0;
}
static long connection(long fd,const char *verb,const struct endpoint *a,unsigned long size)
{
	struct text t;
	if (size<sizeof(*a)) return -22;
	if (a->family!=2) return -97;
	say(&t,verb,0,0);
	number_address(&t,a);
	return fdtell(fd,&t);
}
static long option(long fd,long level,long name,long value,long size,int set)
{
	struct text t;
	const char *key=level==6 && name==1 ? "nodelay" : level!=1 ? 0 : name==4 && !set ? "error" : name==2 && set ? "reuse" : name==9 && set ? "keepalive" : 0;
	if (!key) return -92;
	if (set) return size!=4 ? -22 : fdtell(fd,SAY(&t,key,!!*(int *)value));
	if (*(unsigned *)size<4) return -22;
	long v=fdfact(fd,key,-88);
	if (v<0) return v;
	if (name==4 && v) fdtell(fd,say(&t,"clear",0,0));
	*(int *)value=v; *(unsigned *)size=4;
	return 0;
}
long x_SOCKETCALL(long op,long fd,long args)
{
	const long *a=(void *)args;
	char path[24];
	struct text t;
	long rc;
	switch (op) {
	case 1: {
		long type=a[0]&~(NONBLOCK|CLOEXEC);
		if (fd!=2) return -97;
		if (type!=1 && type!=2) return -94;
		if (a[1] && a[1]!=(type==1 ? 6 : 17)) return -93;
		return sys(CALL_OPEN,(long)(type==1 ? "/dev/tcp" : "/dev/udp"),RW|(a[0]&(NONBLOCK|CLOEXEC)),0);
	}
	case 2: return connection(fd,"bind",(void *)a[0],a[1]);
	case 3: return fdtell(fd,SAY(&t,"listen",(int)a[0]<1 ? 1 : (int)a[0]));
	case 4:
		rc=sys(CALL_OPEN,(long)fdpath(path,fd,""),RW|OPEN_PEER,0);
		if (rc>=0 && a[0]) whereis(rc,"peer",a[0],a[1]);
		return rc;
	case 5: return connection(fd,"connect",(void *)a[0],a[1]);
	case 6:
		if (a[2]) return -95;
		if (a[3] && (rc=connection(fd,"to",(void *)a[3],a[4]))) return rc;
		return sys(CALL_WRITE,fd,a[0],a[1]);
	case 7:
		if (a[2]) return -95;
		if (a[3]) {
			struct pollfd p={fd,POLLIN,0};
			rc=sys(CALL_POLL,(long)&p,1,fdfact(fd,"flags",0)&NONBLOCK ? 0 : -1);
			if (rc<0) return rc;
			if (whereis(fd,"from",a[3],a[4])) whereis(fd,"peer",a[3],a[4]);
		}
		return sys(CALL_READ,fd,a[0],a[1]);
	case 8: return fdtell(fd,SAY(&t,"shutdown",a[0]));
	case 9: return whereis(fd,"local",a[0],a[1]);
	case 10: return whereis(fd,"peer",a[0],a[1]);
	case 11: return option(fd,a[0],a[1],a[2],a[3],0);
	case 12: return option(fd,a[0],a[1],a[2],a[3],1);
	case 13: {
		char text[32];
		struct endpoint found;
		fd=sys(CALL_OPEN,(long)"/dev/dns",RW|CLOEXEC,0);
		if (fd<0) return fd;
		rc=sys(CALL_WRITE,fd,a[0],strlen((char *)a[0]));
		if (rc>=0) rc=sys(CALL_READ,fd,(long)text,sizeof(text)-1);
		sys(CALL_CLOSE,fd,0,0);
		if (rc<0) return rc;
		strcpy(text+(rc ? rc-1 : 0)," 0");
		if (!read_address(text,&found)) return -2;
		memcpy((void *)a[1],found.ip,4);
		return 0;
	}
	default: return -38;
	}
}
long x_GETENTROPY(long out,long n,long unused)
{
	(void)unused;
	if (n<0 || n>256) return -5;
	long fd=sys(CALL_OPEN,(long)"/dev/urandom",RD|CLOEXEC,0);
	if (fd<0) return fd;
	long rc=sys(CALL_READ,fd,out,n);
	sys(CALL_CLOSE,fd,0,0);
	return rc<0 ? rc : rc<n ? -5 : 0;
}
long x_HOSTNAME(long name,long size,long set)
{
	struct text t;
	char text[1024];
	if (set) {
		if (size<1 || size>64) return -22;
		memcpy(t.s,(void *)name,size);
		t.s[size]='\n';
		long fd=sys(CALL_OPEN,(long)"/kern/hostname",WR|CLOEXEC,0);
		if (fd<0) return fd==-13 ? -1 : fd;
		long rc=done(sys(CALL_WRITE,fd,(long)t.s,size+1));
		sys(CALL_CLOSE,fd,0,0);
		return rc;
	}
	long n=sys(CALL_READ,SELF,(long)text,sizeof(text)-1);
	text[n>0 ? n : 0]=0;
	const char *at=line(text,"host");
	n=at ? strchr(at,'\n')-at : 0;
	if (size<=n) return -36;
	memcpy((void *)name,at,n);
	((char *)name)[n]=0;
	return 0;
}
long x_INSTALL(long disk,long part,long size)
{
	struct text t;
	char text[16];
	long v=0;
	int check=disk&256;
	SAY(&t,check ? "check" : "",disk&~256,part,size);
	if (!check) { memmove(t.s,t.s+1,t.n); t.n--; }
	t.s[t.n]='\n';
	long rc=deliver("/kern/install",&t);
	if (rc || !check) return rc;
	fetch("/kern/install",text,sizeof(text));
	numbers(text,&v,1);
	return v;
}
