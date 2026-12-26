#include <arpa/inet.h>
#include <mxabi.h>
#include <netinet/tcp.h>
#include <xii.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>

static int call(int op,int fd,unsigned long a,unsigned long b,unsigned long c,unsigned long d,unsigned long e)
{
    unsigned long args[5]; args[0]=a;args[1]=b;args[2]=c;args[3]=d;args[4]=e;
    int r=mx_call(MX_SYS_SOCKETCALL,op,fd,(unsigned long)args);
    return mx_result(r);
}
int socket(int family,int type,int proto){return call(1,family,type,proto,0,0,0);}
int bind(int fd,const struct sockaddr *a,socklen_t n){return call(2,fd,(unsigned long)a,n,0,0,0);}
int listen(int fd,int backlog){return call(3,fd,backlog,0,0,0,0);}
int accept(int fd,struct sockaddr *a,socklen_t *n){return call(4,fd,(unsigned long)a,(unsigned long)n,0,0,0);}
int connect(int fd,const struct sockaddr *a,socklen_t n){return call(5,fd,(unsigned long)a,n,0,0,0);}
ssize_t sendto(int fd,const void *p,size_t n,int flags,const struct sockaddr *a,socklen_t len)
{return call(6,fd,(unsigned long)p,n,flags,(unsigned long)a,len);}
ssize_t recvfrom(int fd,void *p,size_t n,int flags,struct sockaddr *a,socklen_t *len)
{return call(7,fd,(unsigned long)p,n,flags,(unsigned long)a,(unsigned long)len);}
ssize_t send(int fd,const void *p,size_t n,int flags){return sendto(fd,p,n,flags,0,0);}
ssize_t recv(int fd,void *p,size_t n,int flags){return recvfrom(fd,p,n,flags,0,0);}
int shutdown(int fd,int how){return call(8,fd,how,0,0,0,0);}
int getsockname(int fd,struct sockaddr *a,socklen_t *n){return call(9,fd,(unsigned long)a,(unsigned long)n,0,0,0);}
int getpeername(int fd,struct sockaddr *a,socklen_t *n){return call(10,fd,(unsigned long)a,(unsigned long)n,0,0,0);}
int getsockopt(int fd,int level,int opt,void *v,socklen_t *n){return call(11,fd,level,opt,(unsigned long)v,(unsigned long)n,0);}
int setsockopt(int fd,int level,int opt,const void *v,socklen_t n){return call(12,fd,level,opt,(unsigned long)v,n,0);}
uint16_t htons(uint16_t x){return (x<<8)|(x>>8);}
uint16_t ntohs(uint16_t x){return htons(x);}
uint32_t htonl(uint32_t x){return ((uint32_t)htons(x)<<16)|htons(x>>16);}
uint32_t ntohl(uint32_t x){return htonl(x);}
int inet_pton(int family,const char *s,void *out)
{
    unsigned char bytes[4];int i;
    if(family!=AF_INET){errno=EAFNOSUPPORT;return -1;}
    for(i=0;i<4;i++){
        unsigned n=0;if(*s<'0'||*s>'9')return 0;
        if(*s=='0'&&s[1]>='0'&&s[1]<='9')return 0;
        while(*s>='0'&&*s<='9'){n=n*10+*s++-'0';if(n>255)return 0;}
        bytes[i]=n;if(i!=3&&*s++!='.')return 0;
    }
    if(*s)return 0;
    memcpy(out,bytes,4);return 1;
}
in_addr_t inet_addr(const char *s)
{
    struct in_addr a;
    return inet_pton(AF_INET,s,&a)==1?a.s_addr:INADDR_NONE;
}
char *inet_ntoa(struct in_addr a)
{
    static char text[16];
    return (char *)inet_ntop(AF_INET,&a,text,sizeof(text));
}
const char *inet_ntop(int family,const void *addr,char *out,socklen_t size)
{
    char text[16];const unsigned char *p=addr;
    if(family!=AF_INET){errno=EAFNOSUPPORT;return 0;}
    int n=snprintf(text,sizeof(text),"%u.%u.%u.%u",p[0],p[1],p[2],p[3]);
    if(n<0||(unsigned long)n>=size){errno=ENOSPC;return 0;}
    memcpy(out,text,n+1);return out;
}

#include <netdb.h>
#include <stdlib.h>
void freeaddrinfo(struct addrinfo *r)
{
    while(r){struct addrinfo *next=r->ai_next;free(r);r=next;}
}
static int unaddressed(void)
{
    char text[9]="";
    int fd=open("/net/ip",O_RDONLY);
    if(fd<0)return 0;
    int n=read(fd,text,8);
    close(fd);
    return n==8&&!strcmp(text,"0.0.0.0 ");
}
int getaddrinfo(const char *name,const char *service,const struct addrinfo *hint,struct addrinfo **out)
{
    unsigned port=0;
    int type=hint?hint->ai_socktype:0, flags=hint?hint->ai_flags:0;
    int proto=hint?hint->ai_protocol:0;
    struct in_addr ip;
    if(!out||(!name&&!service))return EAI_NONAME;
    *out=0;
    if(flags&~(AI_PASSIVE|AI_NUMERICHOST))return EAI_BADFLAGS;
    if(hint&&hint->ai_family&&hint->ai_family!=AF_INET)return EAI_FAMILY;
    if(type&&type!=SOCK_STREAM&&type!=SOCK_DGRAM)return EAI_SOCKTYPE;
    if(proto){
        int need=proto==6?SOCK_STREAM:proto==17?SOCK_DGRAM:0;
        if(!need||(type&&need!=type))return EAI_SOCKTYPE;
        type=need;
    }
    if(service){
        if(!strcmp(service,"http")||!strcmp(service,"https")){
            if(type==SOCK_DGRAM)return EAI_SERVICE;
            port=!strcmp(service,"http")?80:443;type=SOCK_STREAM;
        }else {
            if(!*service)return EAI_SERVICE;
            while(*service){if(*service<'0'||*service>'9')return EAI_SERVICE;
                port=port*10+*service++-'0';if(port>65535)return EAI_SERVICE;}
        }
    }
    if(!name)ip.s_addr=htonl(flags&AI_PASSIVE?INADDR_ANY:INADDR_LOOPBACK);
    else if(!inet_pton(AF_INET,name,&ip)){
        if(flags&AI_NUMERICHOST)return EAI_NONAME;
        int fd=socket(AF_INET,SOCK_DGRAM,0);if(fd<0)return EAI_SYSTEM;
        int r;
        for(int tries=0;(r=call(13,fd,(unsigned long)name,(unsigned long)&ip,0,0,0))<0&&tries<32&&unaddressed();tries++)usleep(250000);
        int saved=errno;close(fd);if(r<0){errno=saved;return errno==ENOENT?EAI_NONAME:EAI_SYSTEM;}
    }
    struct addrinfo **link=out;
    for(int t=1;t<=2;t++){
        if(type&&type!=t)continue;
        struct addrinfo *r=calloc(1,sizeof(*r)+sizeof(struct sockaddr_in));
        if(!r){freeaddrinfo(*out);*out=0;return EAI_MEMORY;}
        struct sockaddr_in *a=(struct sockaddr_in*)(r+1);
        a->sin_family=AF_INET;a->sin_port=htons(port);a->sin_addr=ip;
        r->ai_family=AF_INET;r->ai_socktype=t;r->ai_protocol=t==1?6:17;
        r->ai_addr=(struct sockaddr*)a;r->ai_addrlen=sizeof(*a);*link=r;link=&r->ai_next;
    }
    return 0;
}
const char *gai_strerror(int error)
{
    switch(error){
    case 0:return "Success";
    case EAI_NONAME:return "Unknown host or service";
    case EAI_FAMILY:return "Address family not supported";
    case EAI_SERVICE:return "Service not supported";
    case EAI_MEMORY:return "Out of memory";
    case EAI_SYSTEM:return strerror(errno);
    default:return "Invalid request";
    }
}
int getnameinfo(const struct sockaddr *addr,socklen_t size,char *host,socklen_t hostsize,char *service,socklen_t servicesize,int flags)
{
    const struct sockaddr_in *in=(const void *)addr;
    (void)flags;
    if(size<sizeof(*in)||in->sin_family!=AF_INET)return EAI_FAMILY;
    if(host&&hostsize&&!inet_ntop(AF_INET,&in->sin_addr,host,hostsize))return EAI_OVERFLOW;
    if(service&&servicesize&&(socklen_t)snprintf(service,servicesize,"%u",ntohs(in->sin_port))>=servicesize)return EAI_OVERFLOW;
    return 0;
}
int h_errno;
struct hostent *gethostbyname(const char *name)
{
    static struct in_addr found[8];static char *list[9],*none,full[NI_MAXHOST];
    static struct hostent host={full,&none,AF_INET,sizeof(struct in_addr),list};
    struct addrinfo hint={0},*all,*a;int n=0;
    hint.ai_family=AF_INET;hint.ai_socktype=SOCK_STREAM;
    if(strlen(name)>=sizeof(full)||getaddrinfo(name,0,&hint,&all)){h_errno=HOST_NOT_FOUND;return 0;}
    for(a=all;a&&n<8;a=a->ai_next){found[n]=((struct sockaddr_in *)a->ai_addr)->sin_addr;list[n]=(char *)(found+n);n++;}
    list[n]=0;strcpy(full,name);freeaddrinfo(all);
    return &host;
}
int socketpair(int family,int type,int proto,int *pair)
{
    struct sockaddr_in at={0},from={0},to={0};socklen_t n=sizeof(at);int door,now=1;
    if(family!=AF_UNIX||(type&~(SOCK_NONBLOCK|SOCK_CLOEXEC))!=SOCK_STREAM||proto){errno=EPROTONOSUPPORT;return -1;}
    at.sin_family=AF_INET;at.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if((door=socket(AF_INET,SOCK_STREAM,0))<0)return -1;
    pair[0]=pair[1]=-1;
    if(!bind(door,(struct sockaddr *)&at,n)&&!listen(door,1)&&!getsockname(door,(struct sockaddr *)&at,&n)&&
       (pair[0]=socket(AF_INET,SOCK_STREAM|(type&SOCK_CLOEXEC),0))>=0&&!connect(pair[0],(struct sockaddr *)&at,n)&&
       (pair[1]=accept(door,(struct sockaddr *)&from,&n))>=0&&!getsockname(pair[0],(struct sockaddr *)&to,&n)&&
       from.sin_port==to.sin_port&&from.sin_addr.s_addr==to.sin_addr.s_addr&&
       !setsockopt(pair[0],IPPROTO_TCP,TCP_NODELAY,&now,sizeof(now))&&!setsockopt(pair[1],IPPROTO_TCP,TCP_NODELAY,&now,sizeof(now))&&
       (!(type&SOCK_CLOEXEC)||!fcntl(pair[1],F_SETFD,FD_CLOEXEC))&&
       (!(type&SOCK_NONBLOCK)||(!fcntl(pair[0],F_SETFL,O_NONBLOCK)&&!fcntl(pair[1],F_SETFL,O_NONBLOCK)))){close(door);return 0;}
    int saved=errno;
    close(door);if(pair[0]>=0)close(pair[0]);if(pair[1]>=0)close(pair[1]);
    errno=saved?saved:ECONNABORTED;return -1;
}
