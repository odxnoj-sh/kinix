#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int main(int argc,char **argv)
{
	int n=0,at[2],pid;
	char *p,block[65536];
	if (*argv[1]=='m') while ((p=malloc(1<<20))) { memset(p,1,1<<20); n++; }
	if (*argv[1]=='f') {
		while ((pid=fork())>0) n++;
		if (!pid) { sleep(4); return 0; }
		while (wait(0)>0);
	}
	if (*argv[1]=='p') while (!pipe(at)) {
		fcntl(at[1],F_SETFL,O_NONBLOCK);
		while (write(at[1],block,sizeof(block))>0);
		n++;
	}
	printf("%d\n",n);
	return 0;
}
