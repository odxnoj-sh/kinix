#include "u.h"
#include "account.h"

static uint backoff(uint delay,uint elapsed,int failed)
{
    if (!failed && elapsed>=500) return 0;
    if (!delay) return 25;
    return delay>=400?400:delay*2;
}
static void cooloff(uint ticks)
{
    uint until=(uint)S(MONOTICKS,0,0,0)+ticks;
    for (;;) {
        int status;
        while (S(WAITX,-1,&status,1)>0) ;
        int left=(int)(until-(uint)S(MONOTICKS,0,0,0));
        if (left<=0) break;
        S(SLEEP,left>10?10:left,0,0);
    }
}
static int setting(const char *key)
{
    char *text=readfile("/etc/wm.conf",0),*p=text,*name,*value;
    int on=0;
    while (text&&*p) if (confline(&p,&name,&value)>0&&eq(name,key)) on=eq(value,"yes");
    free(text);
    return on;
}
static void endsession(void)
{
    struct dirent60 d;
    int f=open("/proc",RD);
    if (f<0) return;
    while (readdir(f,&d)>0) {
        char dir[64],path[96],*text,*p,*line;
        int user=0,pid=integer(d.name);
        if (pid<=1||join(dir,sizeof(dir),"/proc",d.name)<0||join(path,sizeof(path),dir,"status")<0) continue;
        if (!(text=p=readfile(path,0))) continue;
        while ((line=acc_line(&p))) if (starts(line,"uid ")) user=!eq(line,"uid 0");
        free(text);
        if (user) S(KILL,pid,9,0);
    }
    close(f);
}
static int newestpid(const char *home)
{
    char dir[128],path[192];
    struct dirent60 d;
    struct stat st;
    uint head[16];
    int best=0,f=join(dir,sizeof(dir),home,".lives")<0?-1:open(dir,RD);
    while (f>=0&&readdir(f,&d)>0) {
        if (join(path,sizeof(path),dir,d.name)<0||stat(path,&st)<0||st.type!=REG) continue;
        int in=open(path,RD);
        if (in>=0&&readn(in,head,sizeof(head))==sizeof(head)&&head[0]==0x464c457f&&head[12]<1u<<30&&(int)head[12]>best) best=head[12];
        if (in>=0) close(in);
    }
    if (f>=0) close(f);
    return best;
}
static void reservepids(void)
{
    char *text=readfile("/etc/passwd",0),*p=text,*line,number[16];
    int best=newestpid("/home"),f;
    while (text&&(line=acc_line(&p))) {
        for (int i=0;i<5;i++) acc_tok(&line);
        char *home=acc_tok(&line);
        int pid=home?newestpid(home):0;
        if (pid>best) best=pid;
    }
    free(text);
    if (best&&(f=open("/kern/nextpid",WR))>=0) {
        send(f,number,fmtint(number,best+1));
        close(f);
    }
}
#define UPGRADE "/upgrade"
#define KERNEL "/boot/kernel-amd64.elf"
static void settle(const char *from)
{
    char path[192];
    struct dirent60 d;
    struct stat st;
    int f=open(from,RD);
    while (f>=0&&readdir(f,&d)>0) {
        if (eq(d.name,".")||eq(d.name,"..")||join(path,sizeof(path),from,d.name)<0||stat(path,&st)<0) continue;
        const char *to=path+sizeof(UPGRADE)-1;
        if (st.type==DIR) {S(MKDIR,to,0755,0);settle(path);S(RMDIR,path,0,0);}
        else if (!eq(to,"/bin/init")) S(RENAME,path,to,0);
    }
    if (f>=0) close(f);
}
static void upgrade(void)
{
    struct stat st;
    int f;
    if (stat(UPGRADE,&st)<0) return;
    if (S(RENAME,UPGRADE KERNEL,KERNEL,0)==0&&(f=open("/kern/power",WR))>=0) put(f,"reboot");
    put(1,"finishing the upgrade\n");
    settle(UPGRADE);
    S(RENAME,UPGRADE "/bin/init","/bin/init",0);
    S(RMDIR,UPGRADE "/bin",0,0);
    S(RMDIR,UPGRADE,0,0);
}
int main(int ac,char **av)
{
    (void)ac;(void)av;
    char *environment[]={"PATH=/bin:/usr/local/bin","USER=root","SHELL=/bin/sh","ENV=/etc/shrc","HOME=/home","LANG=C","TERM=xii","TMPDIR=/tmp",0};
    uint delay=0;
    int text=0;
    struct mxtermios baseline;
    int have_tty=S(TTYGET,0,&baseline,0)==0;
    upgrade();
    char host[65];
    int hf=open("/etc/hostname",RD);
    if(hf>=0){
        int n=read(hf,host,sizeof(host)-1);
        close(hf);
        while(n>0&&(host[n-1]=='\n'||host[n-1]=='\r'||host[n-1]==' '))n--;
        int ok=n>0;
        for(int i=0;i<n;i++)if((uchar)host[i]<33||(uchar)host[i]>126)ok=0;
        if(ok)S(HOSTNAME,host,n,1);
    }
    if(have_tty)put(1,VERSION "\n");
    reservepids();
    struct stat st;
    int rc=stat("/etc/rc",&st)?-1:fork();
    if(!rc){char *startup[]={"/bin/sh","/etc/rc",0};exec(startup[0],startup,environment);exit(127);}
    while(rc>0&&S(WAITX,-1,0,0)!=rc);
    for (;;) {
        if(have_tty){S(TTYSETPGRP,0,S(GETPID,0,0,0),0);S(TTYSET,0,&baseline,delay?2:0);}
        int login=setting("login"),window=!text&&setting("autostart");
        char *args[]={window?"/bin/wm":login?"/bin/login":"/bin/sh",window&&login?"--login":0,0};
        uint start=(uint)S(MONOTICKS,0,0,0);
        int p=fork();
        if (!p) {exec(args[0],args,environment);exit(127);}
        int status=0,child=-1;
        if (p>0) {
            do {child=S(WAITX,-1,&status,0);} while ((child>0 && child!=p)||child==-4);
        }
        if (login) endsession();
        text=window&&(!login||child!=p||status);
        delay=text?0:backoff(delay,(uint)S(MONOTICKS,0,0,0)-start,p<0||child!=p||status!=0);
        if (delay) cooloff(delay);
    }
}
