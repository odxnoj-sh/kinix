#include <string.h>
#include <sys/stat.h>
#include <poll.h>
#include <termios.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdio-bufio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/time.h>
#include <time.h>
#include <grp.h>
#include <mxabi.h>
#include <xii.h>

static const unsigned char errors[]={
	[36]=ENAMETOOLONG,[38]=ENOSYS,[39]=ENOTEMPTY,[40]=ELOOP,[75]=EOVERFLOW,[84]=EILSEQ,
	[88]=ENOTSOCK,[89]=EDESTADDRREQ,[90]=EMSGSIZE,[92]=ENOPROTOOPT,[93]=EPROTONOSUPPORT,
	[95]=EOPNOTSUPP,[97]=EAFNOSUPPORT,[98]=EADDRINUSE,[99]=EADDRNOTAVAIL,[100]=ENETDOWN,
	[101]=ENETUNREACH,[103]=ECONNABORTED,[104]=ECONNRESET,[105]=ENOBUFS,[106]=EISCONN,
	[107]=ENOTCONN,[110]=ETIMEDOUT,[111]=ECONNREFUSED,[113]=EHOSTUNREACH,[114]=EALREADY,
	[115]=EINPROGRESS,
};
static long result(long n)
{
	if ((unsigned long)n >= (unsigned long)-4095) {
		unsigned error=-n;
		errno=error<sizeof(errors) && errors[error] ? errors[error] : error;
		return -1;
	}
	return n;
}
#define call(name,a,b,c) result(x_##name((long)(a),(long)(b),(long)(c)))
int mx_result(int n) { return result(n); }
int getentropy(void *p,size_t n) { return call(GETENTROPY,(long)p,n,0); }
ssize_t write(int fd,const void *p,size_t n)
{
	size_t done=0;
	do {
		ssize_t put=call(WRITE,fd,(long)p+done,n-done);
		if (put<=0) return done ? (ssize_t)done : put;
		done+=put;
	} while (done<n);
	return done;
}
ssize_t read(int fd, void *p, size_t n) { return call(READ,fd,(long)p,n); }
int open(const char *path,int flags,...)
{
	if (flags&O_CREAT) {
		va_list args; va_start(args,flags); int mode=va_arg(args,int); va_end(args);
		return openat(AT_FDCWD,path,flags,mode);
	}
	return openat(AT_FDCWD,path,flags);
}
struct name { char s[224]; };
static const char *at(int fd,const char *path,struct name *name)
{
	if (fd==AT_FDCWD || *path=='/' || !*path || strlen(path)>=192) return path;
	char *end=stpcpy(name->s,"/dev/fd/");
	unsigned n=fd<0 || fd>255 ? 256 : fd;
	if (n>99) *end++='0'+n/100;
	if (n>9) *end++='0'+n/10%10;
	*end++='0'+n%10; *end++='/';
	strcpy(end,path);
	return name->s;
}
#define AT(fd,path) at(fd,path,&(struct name){0})
int openat(int dirfd,const char *path,int flags,...)
{
	int supported=O_ACCMODE|O_CREAT|O_TRUNC|O_APPEND|O_EXCL|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW|O_DIRECTORY;
	if ((flags&~supported) || ((flags&O_DIRECTORY)&&(flags&O_CREAT))) { errno=EINVAL; return -1; }
	unsigned long native=flags&O_ACCMODE;
	if (flags&O_CREAT) native|=4;
	if (flags&O_TRUNC) native|=8;
	if (flags&O_APPEND) native|=16;
	if (flags&O_EXCL) native|=32;
	if (flags&O_NONBLOCK) native|=64;
	if (flags&O_CLOEXEC) native|=128;
	if (flags&O_NOFOLLOW) native|=OPEN_NOFOLLOW;
	if (flags&O_DIRECTORY) native|=OPEN_DIRECTORY;
	unsigned mode=0;
	if (flags&O_CREAT) {
		va_list args;
		va_start(args,flags);
		mode=va_arg(args,int);
		va_end(args);
	}
	return call(OPENMODE,AT(dirfd,path),native,mode&07777);
}
int close(int fd) { return call(CLOSE,fd,0,0); }
off_t lseek(int fd,off_t pos,int whence) { return call(LSEEK,fd,pos,whence); }
pid_t fork(void) { return call(FORK,0,0,0); }
pid_t waitpid(pid_t pid,int *status,int options) { return call(WAITX,pid,(long)status,options); }
pid_t getppid(void) { return call(GETPPID,0,0,0); }
pid_t getpid(void) { return call(GETPID,0,0,0); }
uid_t getuid(void) { return call(GETCRED,2,0,0); }
uid_t geteuid(void) { return call(GETCRED,0,0,0); }
gid_t getgid(void) { return call(GETCRED,3,0,0); }
gid_t getegid(void) { return call(GETCRED,1,0,0); }
int setuid(uid_t id) { return call(SETCRED,0,id,0); }
int setgid(gid_t id) { return call(SETCRED,1,id,0); }
int seteuid(uid_t id) { return call(SETEID,0,id,0); }
int setegid(gid_t id) { return call(SETEID,1,id,0); }
int setreuid(uid_t real,uid_t effective)
{
	if (real==(uid_t)-1) return seteuid(effective);
	if (real==effective || effective==(uid_t)-1) return setuid(real);
	errno=EINVAL;
	return -1;
}
int setregid(gid_t real,gid_t effective)
{
	if (real==(gid_t)-1) return setegid(effective);
	if (real==effective || effective==(gid_t)-1) return setgid(real);
	errno=EINVAL;
	return -1;
}
int getgroups(int n,gid_t *groups)
{
	if (n<0) { errno=EINVAL; return -1; }
	return call(GETGROUPS,n,(long)groups,0);
}
int setgroups(int n,const gid_t *groups)
{
	if (n<0) { errno=EINVAL; return -1; }
	return call(SETGROUPS,n,(long)groups,0);
}
void *sbrk(ptrdiff_t n) { return (void *)call(SBRK,n,0,0); }
int brk(void *end) { return sbrk((char *)end-(char *)sbrk(0))==(void *)-1 ? -1 : 0; }
pid_t vfork(void) { return call(FORK,1,0,0); }
void _exit(int status) { call(EXIT,status,0,0); __builtin_trap(); }
static char outbuf[4096],inbuf[4096],errbuf[512];
static struct __file_bufio out = FDEV_SETUP_BUFIO(1,outbuf,sizeof(outbuf),read,write,lseek,close,__SWR,0);
static struct __file_bufio err = FDEV_SETUP_BUFIO(2,errbuf,sizeof(errbuf),read,write,lseek,close,__SWR,__BCALL);
static struct __file_bufio in = FDEV_SETUP_BUFIO(0,inbuf,sizeof(inbuf),read,write,lseek,close,__SRD,0);
FILE *const stdout = &out.xfile.cfile.file, *const stderr = &err.xfile.cfile.file, *const stdin = &in.xfile.cfile.file;
extern int main(int, char **, char **);
typedef void (*initializer)(void);
extern initializer __preinit_array_start[],__preinit_array_end[];
extern initializer __init_array_start[],__init_array_end[];
__attribute__((destructor)) static void flush_out(void)
{
	fflush(stdout);
	fflush(stderr);
}
const char *__progname="";
void mx_start(int argc, char **argv, char **env)
{
	environ = env;
	if (argc) {
		char *slash=strrchr(argv[0],'/');
		__progname=slash ? slash+1 : argv[0];
	}
	if (x_ISATTY(1,0,0)>0) out.bflags|=__BLBF;
	for (initializer *p=__preinit_array_start;p!=__preinit_array_end;p++) (*p)();
	for (initializer *p=__init_array_start;p!=__init_array_end;p++) (*p)();
	exit(main(argc,argv,env));
}

int clock_gettime(clockid_t id,struct timespec *ts) { return call(CLOCK,id,ts,0); }
int gettimeofday(struct timeval *tv,void *zone)
{
	(void)zone;
	struct timespec ts;
	if (clock_gettime(CLOCK_REALTIME,&ts)) return -1;
	tv->tv_sec=ts.tv_sec; tv->tv_usec=ts.tv_nsec/1000;
	return 0;
}
static long timer_ticks(const struct timeval *t) { return t->tv_sec*100+(t->tv_usec+9999)/10000; }
int setitimer(int which,const struct itimerval *value,struct itimerval *old)
{
	uint32_t before[2];
	if (which!=ITIMER_REAL || (value && (value->it_value.tv_sec<0 || value->it_interval.tv_sec<0))) { errno=EINVAL; return -1; }
	if (call(TIMER,value ? timer_ticks(&value->it_value) : -1,value ? timer_ticks(&value->it_interval) : 0,(long)before)<0) return -1;
	if (old) *old=(struct itimerval){.it_value={before[0]/100,before[0]%100*10000},.it_interval={before[1]/100,before[1]%100*10000}};
	return 0;
}
int getitimer(int which,struct itimerval *value) { return setitimer(which,NULL,value); }
int nanosleep(const struct timespec *req,struct timespec *rem)
{
	if (req->tv_sec<0 || req->tv_nsec<0 || req->tv_nsec>=1000000000L ||
	    req->tv_sec>21474835) { errno=EINVAL; return -1; }
	long ms=req->tv_sec*1000+(req->tv_nsec+999999)/1000000;
	struct timespec before;
	if (clock_gettime(CLOCK_MONOTONIC,&before)) return -1;
	if (call(NAP,ms,0,0)<0) {
		int error=errno;
		if (rem && error==EINTR) {
			struct timespec after;
			if (!clock_gettime(CLOCK_MONOTONIC,&after)) {
				int64_t total=req->tv_sec*1000000000LL+req->tv_nsec;
				int64_t elapsed=(after.tv_sec-before.tv_sec)*1000000000LL+after.tv_nsec-before.tv_nsec;
				int64_t left=total>elapsed ? total-elapsed : 0;
				rem->tv_sec=left/1000000000LL; rem->tv_nsec=left%1000000000LL;
			}
		}
		errno=error;
		return -1;
	}
	if (rem) *rem=(struct timespec){0};
	return 0;
}

#include <signal.h>
struct sigwire { uint64_t handler,mask,restorer; uint32_t flags; };
static void (*informed[NSIG])(int,siginfo_t *,void *);
static void sig_restorer(void) { call(SIGRETURN,0,0,0); _exit(127); }
static void inform(int sig)
{
	siginfo_t info={.si_signo=sig,.si_code=SI_USER};
	informed[sig](sig,&info,NULL);
}
int sigaction(int sig,const struct sigaction *in,struct sigaction *out)
{
	struct sigwire w={0},o={0};
	void (*told)(int,siginfo_t *,void *)=sig>0 && sig<NSIG ? informed[sig] : NULL;
	if (in) {
		w.handler=(uint64_t)(in->sa_flags&SA_SIGINFO ? inform : in->sa_handler); w.mask=(uint32_t)(in->sa_mask>>1);
		w.restorer=(uint64_t)sig_restorer;
		if (in->sa_flags&SA_RESTART) w.flags|=1;
		if (in->sa_flags&SA_NODEFER) w.flags|=2;
		if (in->sa_flags&SA_RESETHAND) w.flags|=4;
	}
	if (in && in->sa_flags&SA_SIGINFO && sig>0 && sig<NSIG) informed[sig]=in->sa_sigaction;
	if (call(SIGACTIONX,sig,in?(long)&w:0,out?(long)&o:0)<0) return -1;
	if (out) {
		if (o.handler==(uint64_t)inform) { out->sa_sigaction=told; out->sa_flags=SA_SIGINFO; }
		else { out->sa_handler=(void (*)(int))o.handler; out->sa_flags=0; }
		out->sa_mask=(sigset_t)o.mask<<1;
		if (o.flags&1) out->sa_flags|=SA_RESTART;
		if (o.flags&2) out->sa_flags|=SA_NODEFER;
		if (o.flags&4) out->sa_flags|=SA_RESETHAND;
	}
	return 0;
}
void (*signal(int sig,void (*handler)(int)))(int)
{
	struct sigaction a={0},o={0};
	a.sa_handler=handler;
	if (sigaction(sig,&a,&o)<0) return SIG_ERR;
	return o.sa_handler;
}
int raise(int sig) { return call(SIGSEND,getpid(),sig,0)<0 ? -1 : 0; }
int kill(pid_t pid,int sig) { return call(SIGSEND,pid,sig,0)<0 ? -1 : 0; }
int sigprocmask(int how,const sigset_t *in,sigset_t *out)
{
	if (in && how!=SIG_BLOCK && how!=SIG_UNBLOCK && how!=SIG_SETMASK) { errno=EINVAL; return -1; }
	uint32_t v=in?(uint32_t)(*in>>1):0,o=0;
	int k=how==SIG_BLOCK?0:how==SIG_UNBLOCK?1:2;
	if (call(SIGMASK,k,in?(long)&v:0,out?(long)&o:0)<0) return -1;
	if (out) *out=(sigset_t)o<<1;
	return 0;
}
int sigpending(sigset_t *out)
{
	uint32_t v=0;
	if (call(SIGPENDING,(long)&v,0,0)<0) return -1;
	*out=(sigset_t)v<<1; return 0;
}
unsigned alarm(unsigned seconds) { return call(ALARM,seconds,0,0); }

int unlink(const char *path) { return call(UNLINK,(long)path,0,0); }
int rmdir(const char *path) { return call(RMDIR,(long)path,0,0); }
int rename(const char *old,const char *new) { return call(RENAME,(long)old,(long)new,0); }
int link(const char *old,const char *new) { return call(LINK,(long)old,(long)new,0); }
int symlink(const char *target,const char *path) { return call(SYMLINK,(long)path,(long)target,0); }
ssize_t readlink(const char *path,char *buf,size_t cap) { return call(READLINK,(long)path,(long)buf,cap); }
static int interpret(const char *path,char *const argv[],char *const envp[])
{
	char text[256];
	int fd=open(path,O_RDONLY|O_CLOEXEC);
	ssize_t size=fd<0 ? -1 : read(fd,text,sizeof(text)-1);
	if (fd>=0) close(fd);
	errno=ENOEXEC;
	if (size<3 || memcmp(text,"#!",2)) return -1;
	text[size]=0;
	char *end=strchr(text,'\n');
	if (!end) return -1;
	while (end>text+2 && strchr(" \t\r",end[-1])) end--;
	*end=0;
	char *program=text+2+strspn(text+2," \t"),*option=strpbrk(program," \t");
	if (option) {
		*option++=0;
		option+=strspn(option," \t");
	}
	int count=0,n=0;
	while (argv[count]) count++;
	char *args[count+3];
	args[n++]=program;
	if (option) args[n++]=option;
	args[n++]=(char *)path;
	for (int i=1;i<count;i++) args[n++]=argv[i];
	args[n]=NULL;
	call(EXEC,(long)program,(long)args,(long)envp);
	return -1;
}
int execve(const char *path,char *const argv[],char *const envp[])
{
	call(EXEC,(long)path,(long)argv,(long)envp);
	return errno==ENOEXEC ? interpret(path,argv,envp) : -1;
}
char *getcwd(char *buf,size_t size)
{
	int allocated=!buf;
	if (!size) {
		if (buf) { errno=EINVAL; return NULL; }
		size=192;
	}
	if (allocated && !(buf=malloc(size))) return NULL;
	if (call(GETCWD,(long)buf,size,0)<0) {
		int error=errno;
		if (allocated) free(buf);
		errno=error;
		return NULL;
	}
	return buf;
}

int chdir(const char *path) { return call(CHDIR,(long)path,0,0); }
int isatty(int fd)
{
	if (call(ISATTY,fd,0,0)>0) return 1;
	errno=ENOTTY;
	return 0;
}
int dup(int fd) { return call(DUP,fd,-1,0); }
int dup2(int fd,int to)
{
	if (to<0) { errno=EBADF; return -1; }
	return call(DUP,fd,to,0);
}
int pipe(int fd[2]) { return call(PIPE,(long)fd,0,0); }
int ftruncate(int fd,off_t size)
{
	if (size<0) { errno=EINVAL; return -1; }
	return call(FTRUNCATE,fd,size,0);
}
int truncate(const char *path,off_t size)
{
	if (size<0) { errno=EINVAL; return -1; }
	int fd=open(path,O_WRONLY);
	if (fd<0) return -1;
	int rc=ftruncate(fd,size),error=errno;
	if (close(fd)<0 && rc==0) return -1;
	if (rc<0) { errno=error; return -1; }
	return 0;
}
int access(const char *path,int mode)
{
	if (mode&~7) { errno=EINVAL; return -1; }
	return call(ACCESSX,(long)path,mode,0);
}
int chown(const char *path,uid_t uid,gid_t gid)
{ return call(CHOWN,(long)path,uid,gid); }
int fchmod(int fd,mode_t mode) { return call(FCHMOD,fd,mode&07777,0); }
int chmod(const char *path,mode_t mode) { return call(CHMOD,(long)path,mode&07777,0); }
int mkdir(const char *path,mode_t mode) { return call(MKDIRMODE,(long)path,mode&07777,0); }
int flock(int fd,int operation) { return call(FLOCK,fd,operation,0); }

static void stat_convert(const struct mx_statx_request *x,const struct mx_time_request *t,struct stat *out)
{
	mode_t type;
	switch (x->type) {
	case 1: type=S_IFREG; break;
	case 2: type=S_IFDIR; break;
	case 3: case 7: type=S_IFCHR; break;
	case 5: type=S_IFIFO; break;
	case 8: type=S_IFLNK; break;
	case 9: type=S_IFSOCK; break;
	default: type=S_IFREG; break;
	}
	uint64_t at=((uint64_t)t[0].hi<<32)|t[0].lo;
	uint64_t mt=((uint64_t)t[1].hi<<32)|t[1].lo;
	uint64_t ct=((uint64_t)t[2].hi<<32)|t[2].lo;
	*out=(struct stat){.st_dev=1,.st_ino=x->ino,.st_mode=type|(x->mode&07777),
		.st_nlink=x->links,.st_uid=x->uid,.st_gid=x->gid,.st_rdev=0,
		.st_size=x->size,.st_blksize=512,.st_blocks=(x->size+511)/512,
		.st_atim={(time_t)at,t[0].ns},.st_mtim={(time_t)mt,t[1].ns},
		.st_ctim={(time_t)ct,t[2].ns}};
	return;
}
static int stat_call(long (*ask)(long,long,long),long key,struct stat *out)
{
	struct mx_statx_request x; struct mx_time_request t[3];
	if (result(ask(key,(long)&x,(long)t))<0) return -1;
	stat_convert(&x,t,out); return 0;
}
int stat(const char *path,struct stat *out) { return stat_call(x_STATX,(long)path,out); }
int fstat(int fd,struct stat *out) { return stat_call(x_FSTATX,fd,out); }
int lstat(const char *path,struct stat *out) { return stat_call(x_LSTATX,(long)path,out); }
int fstatat(int fd,const char *path,struct stat *out,int flags)
{
	if (flags&~AT_SYMLINK_NOFOLLOW) { errno=EINVAL; return -1; }
	return stat_call(flags ? x_LSTATX : x_STATX,(long)AT(fd,path),out);
}
int mkdirat(int fd,const char *path,mode_t mode) { return call(MKDIRMODE,AT(fd,path),mode&07777,0); }
int unlinkat(int fd,const char *path,int flags)
{
	if (flags&~AT_REMOVEDIR) { errno=EINVAL; return -1; }
	return flags ? rmdir(AT(fd,path)) : unlink(AT(fd,path));
}
int renameat(int fd,const char *path,int fd2,const char *to)
{ return rename(AT(fd,path),AT(fd2,to)); }
int linkat(int fd,const char *path,int fd2,const char *to,int flags)
{
	if (flags&~AT_SYMLINK_FOLLOW) { errno=EINVAL; return -1; }
	return flags ? call(LINKFILE,AT(fd,path),AT(fd2,to),0) : link(AT(fd,path),AT(fd2,to));
}
int symlinkat(const char *target,int fd,const char *path)
{ return symlink(target,AT(fd,path)); }
ssize_t readlinkat(int fd,const char *path,char *buf,size_t size)
{
	if (!size || size>0x7fffffff) { errno=EINVAL; return -1; }
	return readlink(AT(fd,path),buf,size);
}
int faccessat(int fd,const char *path,int mode,int flags)
{
	if ((mode&~7) || (flags&~(AT_EACCESS|AT_SYMLINK_NOFOLLOW))) { errno=EINVAL; return -1; }
	return call(ACCESSX,AT(fd,path),mode,(flags&AT_EACCESS ? OPEN_EFFECTIVE : 0)|(flags&AT_SYMLINK_NOFOLLOW ? OPEN_NOFOLLOW : 0));
}
int fchmodat(int fd,const char *path,mode_t mode,int flags)
{
	if (flags&~AT_SYMLINK_NOFOLLOW) { errno=EINVAL; return -1; }
	return flags ? call(LCHMOD,AT(fd,path),mode&07777,0) : chmod(AT(fd,path),mode);
}
int fchownat(int fd,const char *path,uid_t uid,gid_t gid,int flags)
{
	const int empty_path=0x0010;
	int supported=AT_SYMLINK_NOFOLLOW|empty_path;
	if (flags&~supported) { errno=EINVAL; return -1; }
	if ((flags&empty_path) && !*path) return fchown(fd,uid,gid);
	return flags&AT_SYMLINK_NOFOLLOW ? lchown(AT(fd,path),uid,gid) : chown(AT(fd,path),uid,gid);
}
int lchown(const char *path,uid_t uid,gid_t gid)
{ return call(LCHOWN,path,uid,gid); }
int fchown(int fd,uid_t uid,gid_t gid)
{ return call(FCHOWN,fd,uid,gid); }
int fchdir(int fd) { return chdir(AT(fd,".")); }
static int times_to_wire(const struct timespec *src,struct mx_time_request out[2])
{
	if (!src) {
		out[0]=(struct mx_time_request){0,0,MX_UTIME_NOW};
		out[1]=out[0]; return 0;
	}
	for (int i=0;i<2;i++) {
		if (src[i].tv_nsec==MX_UTIME_NOW || src[i].tv_nsec==MX_UTIME_OMIT) {
			out[i]=(struct mx_time_request){0,0,(unsigned)src[i].tv_nsec}; continue;
		}
		if (src[i].tv_nsec<0 || src[i].tv_nsec>=1000000000L) { errno=EINVAL; return -1; }
		if (src[i].tv_sec<0) { errno=EOVERFLOW; return -1; }
		uint64_t seconds=(uint64_t)src[i].tv_sec;
		out[i]=(struct mx_time_request){(unsigned)seconds,(unsigned)(seconds>>32),(unsigned)src[i].tv_nsec};
	}
	return 0;
}
int utimensat(int fd,const char *path,const struct timespec times[2],int flags)
{
	if (flags&~AT_SYMLINK_NOFOLLOW) { errno=EINVAL; return -1; }
	struct mx_time_request wire[2];
	if (times_to_wire(times,wire)) return -1;
	return flags ? call(LUTIMENS,AT(fd,path),wire,0) : call(UTIMENS,AT(fd,path),wire,0);
}
int futimens(int fd,const struct timespec times[2])
{
	struct mx_time_request wire[2];
	if (times_to_wire(times,wire)) return -1;
	return call(FUTIMENS,fd,(long)wire,0);
}

static int record_lock(int fd,int command,struct flock *l)
{
	if (l->l_whence<SEEK_SET || l->l_whence>SEEK_END) { errno=EINVAL; return -1; }
	off_t base=l->l_whence==SEEK_SET ? 0 : lseek(fd,0,SEEK_CUR);
	if (l->l_whence==SEEK_END) {
		struct stat st;
		if (fstat(fd,&st)) return -1;
		base=st.st_size;
	}
	if (base<0) return -1;
	long start=base+l->l_start,end=l->l_len ? start+l->l_len-1 : LONG_MAX;
	if (l->l_len<0) { end=start-1; start+=l->l_len; }
	long wire[4]={l->l_type,0,start,end};
	if (call(FCTL,fd,command==F_GETLK ? 8 : command==F_SETLK ? 9 : 10,(long)wire)<0) return -1;
	if (command!=F_GETLK) return 0;
	if (wire[0]==F_UNLCK) l->l_type=F_UNLCK;
	else *l=(struct flock){wire[0],SEEK_SET,wire[2],wire[3]==LONG_MAX ? 0 : wire[3]-wire[2]+1,wire[1],0};
	return 0;
}

int lockf(int fd,int command,off_t size)
{
	struct flock l={command==F_ULOCK ? F_UNLCK : F_WRLCK,SEEK_CUR,0,size,0,0};
	if (command!=F_TEST) return fcntl(fd,command==F_LOCK ? F_SETLKW : F_SETLK,&l);
	if (fcntl(fd,F_GETLK,&l)) return -1;
	if (l.l_type==F_UNLCK) return 0;
	errno=EACCES;
	return -1;
}

int fcntl(int fd,int command,...)
{
	unsigned native;
	switch (command) {
	case F_GETFD: return call(FCTL,fd,1,0);
	case F_GETFL: {
		long flags=call(FCTL,fd,3,0);
		if (flags<0) return -1;
		return (flags&3)|((flags&16)?O_APPEND:0)|((flags&64)?O_NONBLOCK:0);
	}
	case F_DUPFD: native=6; break;
	case F_DUPFD_CLOEXEC: native=7; break;
	case F_SETFD: native=2; break;
	case F_SETFL: native=4; break;
	case F_GETLK: case F_SETLK: case F_SETLKW: native=0; break;
	default: errno=EINVAL; return -1;
	}
	va_list args;
	va_start(args,command);
	if (!native) {
		struct flock *lock=va_arg(args,struct flock *);
		va_end(args);
		return record_lock(fd,command,lock);
	}
	int value=va_arg(args,int);
	va_end(args);
	if (command==F_SETFL)
		value=(value&3)|((value&O_APPEND)?16:0)|((value&O_NONBLOCK)?64:0);
	return call(FCTL,fd,native,value);
}

mode_t umask(mode_t mode) { return call(UMASK,mode,0,0); }

int poll(struct pollfd *fds,nfds_t count,int timeout)
{
	return call(POLL,(long)fds,count,timeout);
}

