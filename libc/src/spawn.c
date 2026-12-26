#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

struct __posix_spawnattr { short flags; pid_t group; sigset_t mask,defaults; };
struct step { enum { OPEN,DUP,CLOSE,CHDIR,FCHDIR } kind; int fd,to; mode_t mode; char *path; };
struct __posix_spawn_file_actions { int count; struct step *steps; };

int posix_spawnattr_init(posix_spawnattr_t *a) { return (*a=calloc(1,sizeof(**a))) ? 0 : ENOMEM; }
int posix_spawnattr_destroy(posix_spawnattr_t *a) { free(*a); return 0; }
int posix_spawnattr_getflags(const posix_spawnattr_t *restrict a,short *restrict flags) { *flags=(*a)->flags; return 0; }
int posix_spawnattr_setflags(posix_spawnattr_t *a,short flags)
{
	if (flags&~(POSIX_SPAWN_RESETIDS|POSIX_SPAWN_SETPGROUP|POSIX_SPAWN_SETSIGDEF|POSIX_SPAWN_SETSIGMASK)) return EINVAL;
	(*a)->flags=flags;
	return 0;
}
int posix_spawnattr_getpgroup(const posix_spawnattr_t *restrict a,pid_t *restrict group) { *group=(*a)->group; return 0; }
int posix_spawnattr_setpgroup(posix_spawnattr_t *a,pid_t group) { (*a)->group=group; return 0; }
int posix_spawnattr_getsigmask(const posix_spawnattr_t *restrict a,sigset_t *restrict set) { *set=(*a)->mask; return 0; }
int posix_spawnattr_setsigmask(posix_spawnattr_t *restrict a,const sigset_t *restrict set) { (*a)->mask=*set; return 0; }
int posix_spawnattr_getsigdefault(const posix_spawnattr_t *restrict a,sigset_t *restrict set) { *set=(*a)->defaults; return 0; }
int posix_spawnattr_setsigdefault(posix_spawnattr_t *restrict a,const sigset_t *restrict set) { (*a)->defaults=*set; return 0; }

int posix_spawn_file_actions_init(posix_spawn_file_actions_t *a) { return (*a=calloc(1,sizeof(**a))) ? 0 : ENOMEM; }
int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *a)
{
	for (int i=0;i<(*a)->count;i++) free((*a)->steps[i].path);
	free((*a)->steps);
	free(*a);
	return 0;
}
static int add(posix_spawn_file_actions_t *a,struct step step,const char *path)
{
	if (step.fd<0 || step.to<0) return EBADF;
	struct step *steps=realloc((*a)->steps,((*a)->count+1)*sizeof(step));
	if (!steps) return ENOMEM;
	(*a)->steps=steps;
	if (path && !(step.path=strdup(path))) return ENOMEM;
	steps[(*a)->count++]=step;
	return 0;
}
int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *restrict a,int fd,const char *restrict path,int flags,mode_t mode)
{
	return add(a,(struct step){OPEN,fd,flags,mode},path);
}
int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *a,int fd,int to) { return add(a,(struct step){DUP,fd,to},0); }
int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *a,int fd) { return add(a,(struct step){CLOSE,fd},0); }
int posix_spawn_file_actions_addchdir(posix_spawn_file_actions_t *restrict a,const char *restrict path) { return add(a,(struct step){CHDIR},path); }
int posix_spawn_file_actions_addchdir_np(posix_spawn_file_actions_t *restrict a,const char *restrict path) { return add(a,(struct step){CHDIR},path); }
int posix_spawn_file_actions_addfchdir(posix_spawn_file_actions_t *restrict a,int fd) { return add(a,(struct step){FCHDIR,fd},0); }
int posix_spawn_file_actions_addfchdir_np(posix_spawn_file_actions_t *restrict a,int fd) { return add(a,(struct step){FCHDIR,fd},0); }

static int take(const struct step *s)
{
	int fd;
	switch (s->kind) {
	case OPEN:
		close(s->fd);
		if ((fd=open(s->path,s->to,s->mode))<0 || fd==s->fd) return fd;
		return dup2(fd,s->fd)<0 || close(fd) ? -1 : 0;
	case DUP: return s->fd==s->to ? fcntl(s->fd,F_SETFD,0) : dup2(s->fd,s->to);
	case CLOSE: close(s->fd); return 0;
	case CHDIR: return chdir(s->path);
	default: return fchdir(s->fd);
	}
}
static int apply(const struct __posix_spawnattr *a)
{
	if (a->flags&POSIX_SPAWN_SETPGROUP && setpgid(0,a->group)) return -1;
	if (a->flags&POSIX_SPAWN_RESETIDS && (setegid(getgid()) || seteuid(getuid()))) return -1;
	if (a->flags&POSIX_SPAWN_SETSIGDEF)
		for (int i=1;i<NSIG;i++) if (sigismember(&a->defaults,i)==1) signal(i,SIG_DFL);
	return a->flags&POSIX_SPAWN_SETSIGMASK ? sigprocmask(SIG_SETMASK,&a->mask,0) : 0;
}
static int start(pid_t *pid,const char *path,const posix_spawn_file_actions_t *actions,const posix_spawnattr_t *attr,char *const argv[],char *const envp[],
	int (*exec)(const char *,char *const[],char *const[]))
{
	int report[2],error=0;
	if (pipe2(report,O_CLOEXEC)) return errno;
	pid_t child=vfork();
	if (!child) {
		int count=actions && *actions ? (*actions)->count : 0,top=report[1],i;
		for (i=0;i<count;i++) {
			const struct step *s=(*actions)->steps+i;
			if (s->fd>top) top=s->fd;
			if (s->kind==DUP && s->to>top) top=s->to;
		}
		int out=fcntl(report[1],F_DUPFD_CLOEXEC,top+1);
		if (out<0) out=report[1];
		else if (!attr || !*attr || !apply(*attr)) {
			for (i=0;i<count && take((*actions)->steps+i)>=0;i++);
			if (i==count) exec(path,argv,envp ? envp : environ);
		}
		error=errno;
		write(out,&error,sizeof(error));
		_exit(127);
	}
	if (child<0) error=errno;
	close(report[1]);
	if (child>0 && read(report[0],&error,sizeof(error))>0) waitpid(child,0,0);
	close(report[0]);
	if (!error && pid) *pid=child;
	return error;
}
int posix_spawn(pid_t *restrict pid,const char *restrict path,const posix_spawn_file_actions_t *actions,const posix_spawnattr_t *restrict attr,char *const argv[],char *const envp[])
{
	return start(pid,path,actions,attr,argv,envp,execve);
}
int posix_spawnp(pid_t *restrict pid,const char *restrict file,const posix_spawn_file_actions_t *actions,const posix_spawnattr_t *restrict attr,char *const argv[],char *const envp[])
{
	return start(pid,file,actions,attr,argv,envp,execvpe);
}
