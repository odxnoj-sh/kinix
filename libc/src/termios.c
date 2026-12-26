#include <termios.h>
#include <xii.h>
#include <mxabi.h>
#include <errno.h>
static int res(int r){if(r<0){errno=r==-25?ENOTTY:r==-22?EINVAL:r==-4?EINTR:EIO;return -1;}return r;}
int tcgetattr(int f,struct termios*t){return res(mx_call(MX_SYS_TTYGET,f,(unsigned long)t,0));}
int tcsetattr(int f,int action,const struct termios*t){struct termios v=*t;v.c_iflag&=IGNCR|ICRNL|INLCR;v.c_oflag&=OPOST|ONLCR;v.c_cflag=0;v.c_lflag&=63;
 if(!(v.c_lflag&ICANON))v.c_iflag|=MX_VTKEY;
 return res(mx_call(MX_SYS_TTYSET,f,(unsigned long)&v,action));}
pid_t tcgetpgrp(int f){return res(mx_call(MX_SYS_TTYGETPGRP,f,0,0));}
int tcsetpgrp(int f,pid_t p){return res(mx_call(MX_SYS_TTYSETPGRP,f,p,0));}
int ttyname_r(int f,char*b,size_t n){if(!b||!n)return ERANGE;int r=mx_call(MX_SYS_TTYNAME,f,(unsigned long)b,n);return r<0?-r:0;}
char *ttyname(int f){static char b[32];int r=ttyname_r(f,b,sizeof(b));if(r){errno=r;return 0;}return b;}
speed_t cfgetispeed(const struct termios*t){return t->c_ispeed;}
speed_t cfgetospeed(const struct termios*t){return t->c_ospeed;}
int cfsetispeed(struct termios*t,speed_t s){if(s!=B115200){errno=EINVAL;return -1;}t->c_ispeed=s;return 0;}
int cfsetospeed(struct termios*t,speed_t s){if(s!=B115200){errno=EINVAL;return -1;}t->c_ospeed=s;return 0;}
void cfmakeraw(struct termios*t){t->c_iflag=t->c_oflag=t->c_cflag=t->c_lflag=0;t->c_cc[VMIN]=1;t->c_cc[VTIME]=0;}

int tcdrain(int f){return mx_result(mx_call(MX_SYS_PTYWIN,f,0,3));}
int tcflush(int f,int queue){if(queue<0||queue>2){errno=EINVAL;return -1;}return mx_result(mx_call(MX_SYS_PTYWIN,f,queue,4));}
