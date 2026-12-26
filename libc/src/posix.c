#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <malloc.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/timeb.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <mxabi.h>
#include <xii.h>

#define call(name,a,b,c) mx_result(x_##name((long)(a),(long)(b),(long)(c)))

int gethostname(char *name,size_t size) { return call(HOSTNAME,name,size,0); }
int sethostname(const char *name,size_t size) { return call(HOSTNAME,name,size,1); }
static char *find(const char *file,const char *name,char text[1024])
{
	int fd=open(file,O_RDONLY),n=fd<0 ? 0 : read(fd,text,1023);
	if (fd>=0) close(fd);
	text[n>0 ? n : 0]=0;
	char *at=strstr(text,name);
	return at ? at+strlen(name) : NULL;
}
int uname(struct utsname *u)
{
	char text[1024],*release=find("/kern/version","XII ",text);
	*u=(struct utsname){.sysname="XII",.version="12 calls",.machine="x86_64"};
	if (release) strlcpy(u->release,strsep(&release,"\n"),sizeof(u->release));
	return gethostname(u->nodename,sizeof(u->nodename));
}
static int mark(int fd,int flags)
{
	return (flags&O_CLOEXEC && fcntl(fd,F_SETFD,FD_CLOEXEC)) || (flags&O_NONBLOCK && fcntl(fd,F_SETFL,O_NONBLOCK)) ? -1 : 0;
}
int pipe2(int fds[2],int flags)
{
	if (flags&~(O_CLOEXEC|O_NONBLOCK)) { errno=EINVAL; return -1; }
	if (pipe(fds)) return -1;
	if (!mark(fds[0],flags) && !mark(fds[1],flags)) return 0;
	close(fds[0]); close(fds[1]);
	return -1;
}
int dup3(int fd,int to,int flags)
{
	if (fd==to || flags&~O_CLOEXEC) { errno=EINVAL; return -1; }
	return dup2(fd,to)<0 || mark(to,flags) ? -1 : to;
}
static uint64_t cpu_ticks(int children)
{
	struct mx_cpu_time t;
	if (call(CPUTIME,&t,0,0)<0) return 0;
	return children ? (uint64_t)t.child_hi<<32|t.child_lo : (uint64_t)t.self_hi<<32|t.self_lo;
}
clock_t times(struct tms *t)
{
	struct timespec now;
	if (t) *t=(struct tms){.tms_utime=cpu_ticks(0),.tms_cutime=cpu_ticks(1)};
	if (clock_gettime(CLOCK_MONOTONIC,&now)) return -1;
	return now.tv_sec*100+now.tv_nsec/10000000;
}
int getrusage(int who,struct rusage *usage)
{
	if (who!=RUSAGE_SELF && who!=RUSAGE_CHILDREN) { errno=EINVAL; return -1; }
	uint64_t ticks=cpu_ticks(who==RUSAGE_CHILDREN);
	*usage=(struct rusage){.ru_utime={ticks/100,ticks%100*10000}};
	return 0;
}
int getrlimit(int what,struct rlimit *limit)
{
	rlim_t n;
	switch (what) {
	case RLIMIT_NOFILE: n=256; break;
	case RLIMIT_STACK: n=510*4096; break;
	case RLIMIT_DATA: case RLIMIT_AS: n=1L<<30; break;
	case RLIMIT_CORE: n=0; break;
	case RLIMIT_CPU: case RLIMIT_FSIZE: n=RLIM_INFINITY; break;
	default: errno=EINVAL; return -1;
	}
	limit->rlim_cur=limit->rlim_max=n;
	return 0;
}
int setrlimit(int what,const struct rlimit *limit)
{
	struct rlimit now;
	if (getrlimit(what,&now)) return -1;
	if (limit->rlim_cur==now.rlim_cur && limit->rlim_max==now.rlim_max) return 0;
	errno=ENOSYS;
	return -1;
}
int getpriority(int which,id_t who)
{
	int n=call(GETPRIO,which,who,0);
	return n<0 ? n : n-20;
}
int setpriority(int which,id_t who,int value) { return call(SETPRIO,which,who,value); }
int sched_yield(void) { return usleep(1); }
int nice(int change)
{
	errno=0;
	int now=getpriority(PRIO_PROCESS,0);
	if ((now==-1 && errno) || setpriority(PRIO_PROCESS,0,now+change)) return -1;
	return getpriority(PRIO_PROCESS,0);
}
static long fact(const char *file,const char *name)
{
	char text[1024],*at=find(file,name,text);
	return at ? atol(at) : -1;
}
static long processors(void)
{
	long n=fact("/kern/cpu","\nonline ");
	return n<0 ? 1 : n;
}
int statvfs(const char *restrict path,struct statvfs *restrict out)
{
	long total=fact("/kern/files","\ncapacity_kib ");
	if (access(path,F_OK)) return -1;
	if (total<0) { errno=ENOSYS; return -1; }
	*out=(struct statvfs){.f_bsize=1024,.f_frsize=1024,.f_blocks=total,.f_files=fact("/kern/files","\ninodes "),.f_namemax=60};
	out->f_bfree=out->f_bavail=fact("/kern/files","\nfree_kib ");
	out->f_ffree=out->f_favail=fact("/kern/files","\nfree_inodes ");
	return 0;
}
int fstatvfs(int fd,struct statvfs *out) { struct stat st; return fstat(fd,&st) ? -1 : statvfs("/",out); }
long sysconf(int name)
{
	switch (name) {
	case _SC_ARG_MAX: return 128*1024;
	case _SC_CLK_TCK: return 100;
	case _SC_NGROUPS_MAX: return 16;
	case _SC_OPEN_MAX: return 256;
	case _SC_PAGESIZE: return 4096;
	case _SC_NPROCESSORS_CONF: case _SC_NPROCESSORS_ONLN: return processors();
	case _SC_HOST_NAME_MAX: return 64;
	case _SC_VERSION: return 200809;
	case _SC_LINE_MAX: return 2048;
	default: errno=EINVAL; return -1;
	}
}
long fpathconf(int fd,int name)
{
	(void)fd;
	switch (name) {
	case _PC_NAME_MAX: return 60;
	case _PC_PATH_MAX: return 192;
	case _PC_PIPE_BUF: return 4096;
	case _PC_MAX_CANON: case _PC_MAX_INPUT: return 255;
	default: errno=EINVAL; return -1;
	}
}
long pathconf(const char *path,int name) { return access(path,F_OK) ? -1 : fpathconf(-1,name); }

pid_t getpgid(pid_t pid) { return call(GETPGID,pid,0,0); }
pid_t getpgrp(void) { return getpgid(0); }
int setpgid(pid_t pid,pid_t group) { return call(SETPGID,pid,group,0); }
pid_t getsid(pid_t pid) { return call(GETSID,pid,0,0); }
pid_t setsid(void) { return call(SETSID,0,0,0); }
int chroot(const char *path) { return call(CHROOT,path,0,0); }
int initgroups(const char *name,gid_t primary)
{
	gid_t ids[16];
	int n=1;
	struct group *group;
	ids[0]=primary;
	setgrent();
	while (n<16 && (group=getgrent()))
		for (char **member=group->gr_mem;*member;member++)
			if (group->gr_gid!=primary && !strcmp(*member,name)) { ids[n++]=group->gr_gid; break; }
	endgrent();
	return setgroups(n,ids);
}
pid_t wait3(int *status,int options,struct rusage *usage)
{
	uint64_t before=cpu_ticks(1);
	pid_t pid=waitpid(-1,status,options);
	if (usage) {
		uint64_t ticks=cpu_ticks(1)-before;
		*usage=(struct rusage){.ru_utime={ticks/100,ticks%100*10000}};
	}
	return pid;
}
int execle(const char *path,const char *arg,...)
{
	va_list args;
	int n=1;
	va_start(args,arg);
	while (va_arg(args,char *)) n++;
	va_end(args);
	char *list[n+1];
	list[0]=(char *)arg;
	va_start(args,arg);
	for (int i=1;i<=n;i++) list[i]=va_arg(args,char *);
	char **env=va_arg(args,char **);
	va_end(args);
	return execve(path,list,env);
}
int clearenv(void)
{
	static char *none[1];
	environ=none;
	return 0;
}

static int hold(const sigset_t *mask) { return call(SIGMASK,3,&(uint32_t){*mask>>1},0); }
int sigsuspend(const sigset_t *mask) { return hold(mask) ? -1 : poll(NULL,0,-1); }
int pause(void) { return poll(NULL,0,-1); }
int usleep(useconds_t us) { return nanosleep(&(struct timespec){us/1000000,us%1000000*1000L},NULL); }
int clock_settime(clockid_t id,const struct timespec *t)
{
	if (id!=CLOCK_REALTIME) { errno=EINVAL; return -1; }
	int fd=open("/kern/rtc",O_WRONLY);
	if (fd<0) return -1;
	int bad=dprintf(fd,"%lld",(long long)t->tv_sec)<0;
	return close(fd) || bad ? -1 : 0;
}
int clock_getres(clockid_t id,struct timespec *res)
{
	struct timespec now;
	if (clock_gettime(id,&now)) return -1;
	if (res) *res=(struct timespec){.tv_nsec=1};
	return 0;
}
int utimes(const char *path,const struct timeval t[2])
{
	if (!t) return utimensat(AT_FDCWD,path,NULL,0);
	return utimensat(AT_FDCWD,path,(struct timespec[2]){{t[0].tv_sec,t[0].tv_usec*1000},{t[1].tv_sec,t[1].tv_usec*1000}},0);
}
int futimes(int fd,const struct timeval t[2])
{
	if (!t) return futimens(fd,NULL);
	return futimens(fd,(struct timespec[2]){{t[0].tv_sec,t[0].tv_usec*1000},{t[1].tv_sec,t[1].tv_usec*1000}});
}
int utime(const char *path,const struct utimbuf *t)
{
	if (!t) return utimensat(AT_FDCWD,path,NULL,0);
	return utimensat(AT_FDCWD,path,(struct timespec[2]){{.tv_sec=t->actime},{.tv_sec=t->modtime}},0);
}

int mkfifo(const char *path,mode_t mode) { return call(MKFIFO,path,mode&0777,0); }
int mknod(const char *path,mode_t mode,dev_t dev)
{
	if (!S_ISFIFO(mode) || dev) { errno=EINVAL; return -1; }
	return mkfifo(path,mode);
}
int fsync(int fd)
{
	if (fcntl(fd,F_GETFD)<0) return -1;
	int control=open("/dev/storectl",O_WRONLY|O_CLOEXEC);
	if (control<0) return -1;
	int rc=write(control,"sync",4)==4 ? 0 : -1,error=errno;
	close(control);
	errno=error;
	return rc;
}
static ssize_t positioned(int fd,void *data,size_t n,off_t at,int out)
{
	off_t old=lseek(fd,0,SEEK_CUR);
	if (old<0 || lseek(fd,at,SEEK_SET)<0) return -1;
	ssize_t rc=out ? write(fd,data,n) : read(fd,data,n);
	int error=errno;
	lseek(fd,old,SEEK_SET);
	errno=error;
	return rc;
}
ssize_t pread(int fd,void *data,size_t n,off_t at) { return positioned(fd,data,n,at,0); }
ssize_t pwrite(int fd,const void *data,size_t n,off_t at) { return positioned(fd,(void *)data,n,at,1); }
void *mmap(void *at,size_t n,int access,int flags,int fd,off_t offset)
{
	(void)at; (void)access;
	if (!n || !(flags&MAP_PRIVATE) || (flags&MAP_FIXED)) { errno=ENODEV; return MAP_FAILED; }
	char *p=memalign(4096,n);
	if (!p) return MAP_FAILED;
	memset(p,0,n);
	for (size_t done=0;!(flags&MAP_ANONYMOUS) && done<n;) {
		ssize_t got=pread(fd,p+done,n-done,offset+done);
		if (got<0) { int error=errno; free(p); errno=error; return MAP_FAILED; }
		if (!got) break;
		done+=got;
	}
	return p;
}
int munmap(void *p,size_t n) { (void)n; free(p); return 0; }
int killpg(pid_t group,int sig) { return kill(-group,sig); }
int ftime(struct timeb *t)
{
	struct timeval now;
	gettimeofday(&now,0);
	*t=(struct timeb){.time=now.tv_sec,.millitm=now.tv_usec/1000};
	return 0;
}
int fdatasync(int fd) { return fsync(fd); }
void sync(void) { fsync(STDOUT_FILENO); }
char *mkdtemp(char *path)
{
	size_t n=strlen(path);
	if (n<6 || strcmp(path+n-6,"XXXXXX")) { errno=EINVAL; return NULL; }
	for (int tries=0;tries<100;tries++) {
		uint32_t v=arc4random();
		for (int i=1;i<=6;i++,v/=36) path[n-i]="abcdefghijklmnopqrstuvwxyz0123456789"[v%36];
		if (!mkdir(path,0700)) return path;
		if (errno!=EEXIST) break;
	}
	return NULL;
}
static ssize_t vector(int fd,const struct iovec *v,int count,int out)
{
	ssize_t total=0;
	for (int i=0;i<count;i++) {
		ssize_t n=out ? write(fd,v[i].iov_base,v[i].iov_len) : read(fd,v[i].iov_base,v[i].iov_len);
		if (n<0) return total ? total : -1;
		total+=n;
		if ((size_t)n<v[i].iov_len) break;
	}
	return total;
}
ssize_t readv(int fd,const struct iovec *v,int count) { return vector(fd,v,count,0); }
ssize_t writev(int fd,const struct iovec *v,int count) { return vector(fd,v,count,1); }

int pselect(int count,fd_set *in,fd_set *out,fd_set *other,const struct timespec *timeout,const sigset_t *mask)
{
	struct timeval t;
	if (timeout) t=(struct timeval){timeout->tv_sec,(timeout->tv_nsec+999)/1000};
	if (mask && hold(mask)) return -1;
	return select(count,in,out,other,timeout ? &t : NULL);
}

extern const char *__progname;
const char *getprogname(void) { return __progname; }
void setprogname(const char *path)
{
	const char *slash=strrchr(path,'/');
	__progname=slash ? slash+1 : path;
}
static void complain(int error,const char *format,va_list args)
{
	fprintf(stderr,"%s: ",__progname);
	if (format) vfprintf(stderr,format,args);
	if (error) fprintf(stderr,"%s%s",format ? ": " : "",strerror(error));
	fputc('\n',stderr);
}
void vwarn(const char *format,va_list args) { complain(errno,format,args); }
void vwarnx(const char *format,va_list args) { complain(0,format,args); }
void verr(int status,const char *format,va_list args) { vwarn(format,args); exit(status); }
void verrx(int status,const char *format,va_list args) { vwarnx(format,args); exit(status); }
void warn(const char *format,...) { va_list args; va_start(args,format); vwarn(format,args); va_end(args); }
void warnx(const char *format,...) { va_list args; va_start(args,format); vwarnx(format,args); va_end(args); }
void err(int status,const char *format,...) { va_list args; va_start(args,format); verr(status,format,args); }
void errx(int status,const char *format,...) { va_list args; va_start(args,format); verrx(status,format,args); }
