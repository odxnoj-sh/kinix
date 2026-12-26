#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

static void quiet(int sig) { (void)sig; }

int main(void)
{
	int bad=0;
	for (int i=0;i<20;i++) {
		int status=0,child=fork();
		if (!child) {
			sigset_t some,none;
			signal(SIGUSR1,quiet);
			sigemptyset(&some); sigemptyset(&none);
			sigaddset(&some,SIGTERM);
			sigprocmask(SIG_SETMASK,&some,0);
			sigsuspend(&none);
			_exit(0);
		}
		usleep(20000);
		kill(child,SIGKILL);
		waitpid(child,0,0);
		if (!(child=fork())) {
			sigset_t now;
			usleep(1000);
			sigprocmask(SIG_SETMASK,0,&now);
			_exit(sigismember(&now,SIGTERM));
		}
		waitpid(child,&status,0);
		bad+=WEXITSTATUS(status);
	}
	printf("%d inherited\n",bad);
	return 0;
}
