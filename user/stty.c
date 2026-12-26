#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <sys/ioctl.h>

static const struct { const char *name; int group; tcflag_t bit; } flags[] = {
	{"icrnl",0,ICRNL}, {"inlcr",0,INLCR}, {"igncr",0,IGNCR}, {"opost",1,OPOST}, {"onlcr",1,ONLCR},
	{"isig",2,ISIG}, {"icanon",2,ICANON}, {"echo",2,ECHO}
};

int main(int argc,char **argv)
{
	struct termios t;
	struct winsize size;
	if (tcgetattr(0,&t)<0 || ioctl(0,TIOCGWINSZ,&size)<0) {
		perror("stty");
		return 1;
	}
	tcflag_t *groups[]={&t.c_iflag,&t.c_oflag,&t.c_lflag};
	if (argc==1) {
		printf("rows %d columns %d\n",size.ws_row,size.ws_col);
		for (size_t i=0;i<sizeof(flags)/sizeof(*flags);i++)
			printf("%s%s ",*groups[flags[i].group]&flags[i].bit ? "" : "-",flags[i].name);
		putchar('\n');
		return 0;
	}
	for (int i=1;i<argc;i++) {
		const char *arg=argv[i];
		int off=*arg=='-';
		size_t n=0;
		while (n<sizeof(flags)/sizeof(*flags) && strcmp(arg+off,flags[n].name)) n++;
		if (n<sizeof(flags)/sizeof(*flags)) {
			if (off) *groups[flags[n].group]&=~flags[n].bit;
			else *groups[flags[n].group]|=flags[n].bit;
		} else if (!strcmp(arg,"sane") || !strcmp(arg,"cooked") || !strcmp(arg,"-raw")) {
			t.c_iflag=ICRNL;
			t.c_oflag=OPOST|ONLCR;
			t.c_lflag|=ISIG|ICANON|ECHO;
			t.c_cc[VMIN]=1;
			t.c_cc[VTIME]=0;
		} else if (!strcmp(arg,"raw")) cfmakeraw(&t);
		else if (!strcmp(arg,"size")) printf("%d %d\n",size.ws_row,size.ws_col);
		else if (i+1<argc && (!strcmp(arg,"rows") || !strcmp(arg,"cols") || !strcmp(arg,"columns"))) {
			int value=atoi(argv[++i]);
			if (*arg=='r') size.ws_row=value;
			else size.ws_col=value;
			if (ioctl(0,TIOCSWINSZ,&size)<0) {
				perror("stty");
				return 1;
			}
		} else {
			fprintf(stderr,"usage: stty [sane | raw | size | rows n | cols n | [-]setting ...]\n");
			return 2;
		}
	}
	if (tcsetattr(0,TCSANOW,&t)<0) {
		perror("stty");
		return 1;
	}
	return 0;
}
