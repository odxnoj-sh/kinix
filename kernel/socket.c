#include "k.h"
#include "nic.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "lwip/dns.h"

#define UDP_QUEUE 32
struct packet {struct pbuf *data;ip_addr_t from;ushort port;};
struct endpoint {
    int used, listening, connecting, connected, error, eof, shutread, shutwrite;
    int child, nextchild, backlog;
    uint connect_until;
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
    struct inflow rx;
    uint query;
    int dns,dnsdone;
    uint dnsread;
    ip_addr_t result,to;
    ushort toport;
    struct packet packets[UDP_QUEUE];
    unsigned head, count;
};
static struct endpoint ep[NETSLOTS];

static int allocslot(void)
{
    for(int i=0;i<NETSLOTS;i++)if(!ep[i].used){ep[i].used=1;return i;}
    return -23;
}
static int errnum(err_t e)
{
    switch(e){
    case ERR_OK:return 0;
    case ERR_USE:return 98;
    case ERR_MEM:case ERR_BUF:return 105;
    case ERR_RTE:return 101;
    case ERR_RST:return 104;
    case ERR_TIMEOUT:return 110;
    case ERR_CONN:return 107;
    default:return 103;
    }
}
static void failed(void *arg,err_t e)
{
    struct endpoint *s=arg;
    s->tcp=0;s->error=s->connecting&&e==ERR_RST?111:errnum(e);s->connecting=0;s->connected=0;s->eof=1;
    wakeio();
}
static err_t streamin(void *arg,struct tcp_pcb *pcb,struct pbuf *p,err_t err)
{
    struct endpoint *s=arg;
    (void)err;
    if(!p)s->eof=1;
    else if(s->shutread){tcp_recved(pcb,p->tot_len);pbuf_free(p);}
    else inflow_add(&s->rx,p);
    wakeio();return ERR_OK;
}
static err_t sent(void *arg,struct tcp_pcb *pcb,u16_t n)
{
    (void)arg;(void)pcb;(void)n;wakeio();return ERR_OK;
}
static void destroyed(u8_t id,void *arg)
{
    (void)id;
    if(arg){struct endpoint *s=arg;s->tcp=0;s->eof=1;wakeio();}
}
static const struct tcp_ext_arg_callbacks life={.destroy=destroyed};
static void stream(struct endpoint *s,struct tcp_pcb *pcb)
{
    tcp_ext_arg_set_callbacks(pcb,0,&life);tcp_ext_arg_set(pcb,0,s);
    s->tcp=pcb;tcp_arg(pcb,s);tcp_err(pcb,failed);tcp_recv(pcb,streamin);tcp_sent(pcb,sent);
}
static err_t accepted(void *arg,struct tcp_pcb *pcb,err_t err)
{
    struct endpoint *s=arg;
    if(!pcb||err!=ERR_OK)return ERR_MEM;
    int *tail=&s->child,queued=0;
    while(*tail){queued++;tail=&ep[*tail-1].nextchild;}
    int slot=queued<s->backlog?allocslot():-1;
    if(slot<0){tcp_abort(pcb);return ERR_ABRT;}
    stream(ep+slot,pcb);ep[slot].connected=1;*tail=slot+1;wakeio();return ERR_OK;
}
static err_t established(void *arg,struct tcp_pcb *pcb,err_t err)
{
    struct endpoint *s=arg;(void)pcb;
    s->connecting=0;s->connected=err==ERR_OK;s->error=errnum(err);wakeio();return ERR_OK;
}
static void datagram(void *arg,struct udp_pcb *pcb,struct pbuf *p,const ip_addr_t *ip,u16_t port)
{
    struct endpoint *s=arg;(void)pcb;
    if(s->count==UDP_QUEUE){pbuf_free(p);return;}
    struct packet *packet=&s->packets[(s->head+s->count)%UDP_QUEUE];
    packet->data=p;packet->from=*ip;packet->port=port;
    s->count++;wakeio();
}
static void connectexpire(struct endpoint *s)
{
    if(!s->connecting||(int)(ticks-s->connect_until)<0)return;
    if(s->tcp){tcp_ext_arg_set(s->tcp,0,0);tcp_arg(s->tcp,0);tcp_recv(s->tcp,0);tcp_err(s->tcp,0);tcp_sent(s->tcp,0);tcp_abort(s->tcp);}
    s->tcp=0;s->connecting=0;s->connected=0;s->error=110;s->eof=1;wakeio();
}
void socktimeouts(void)
{
    for(int i=0;i<NETSLOTS;i++)connectexpire(&ep[i]);
}
void sockclose(int slot)
{
    struct endpoint *s=ep+slot;
    while(s->child){
        int child=s->child-1;
        s->child=ep[child].nextchild;sockclose(child);
    }
    inflow_drop(&s->rx);
    if(s->udp){
        while(s->count){
            pbuf_free(s->packets[s->head].data);
            s->head=(s->head+1)%UDP_QUEUE;s->count--;
        }
        udp_remove(s->udp);
    }
    if(s->tcp){
        tcp_ext_arg_set(s->tcp,0,0);
        tcp_arg(s->tcp,0);
        if(s->listening)tcp_accept(s->tcp,0);
        else {tcp_recv(s->tcp,0);tcp_err(s->tcp,0);tcp_sent(s->tcp,0);}
        if(tcp_close(s->tcp)!=ERR_OK)tcp_abort(s->tcp);
    }
    memset(s,0,sizeof(*s));
}
int sockevents(int slot,int mask)
{
    struct endpoint *s=ep+slot;
    connectexpire(s);
    int flags=s->error?MPOLLERR:0;
    if(s->eof)flags|=MPOLLHUP;
    if(s->rx.count||s->count||s->child||s->eof||s->shutread||(s->query&&s->dnsdone))flags|=mask&MPOLLIN;
    if(s->udp||s->dns||s->error||(s->connected&&!s->shutwrite&&s->tcp&&tcp_sndbuf(s->tcp)&&tcp_sndqueuelen(s->tcp)<TCP_SND_QUEUELEN))flags|=mask&MPOLLOUT;
    return flags;
}
static int waitio(int flags){return flags&NONBLOCK?-11:retry();}
static int transfer(struct endpoint *s,int wr,char *buf,uint size,int flags,const ip_addr_t *ip,ushort port)
{
    if(!wr&&s->udp&&s->count){
        struct pbuf *p=s->packets[s->head].data;
        uint n=size<p->tot_len?size:p->tot_len;
        pbuf_copy_partial(p,buf,n,0);pbuf_free(p);
        s->head=(s->head+1)%UDP_QUEUE;s->count--;
        return n;
    }
    if(!wr&&s->rx.count){
        uint n=inflow_take(&s->rx,buf,size);
        if(s->tcp)tcp_recved(s->tcp,n);
        return n;
    }
    if(s->error)return -s->error;
    if(!wr&&(s->eof||s->shutread))return 0;
    if(!s->udp&&!s->connected)return -107;
    if(!wr)return !size&&!s->udp?0:waitio(flags);
    if(s->shutwrite||(!s->udp&&!s->tcp))return -32;
    if(s->udp){
        if(!ip&&!s->connected)return -89;
        if(size>1472)return -90;
        struct pbuf *p=pbuf_alloc(PBUF_TRANSPORT,size,PBUF_RAM);
        if(!p)return -105;
        pbuf_take(p,buf,size);
        err_t e=ip?udp_sendto(s->udp,p,ip,port):udp_send(s->udp,p);
        pbuf_free(p);return e?-errnum(e):(int)size;
    }
    if(ip)return -106;
    if(!size)return 0;
    if(size>tcp_sndbuf(s->tcp))size=tcp_sndbuf(s->tcp);
    if(!size)return waitio(flags);
    if(size>0xffff)size=0xffff;
    err_t e=tcp_write(s->tcp,buf,size,TCP_WRITE_FLAG_COPY);
    if(e==ERR_MEM)return flags&NONBLOCK?-11:retryat(ticks+25);
    if(e)return -errnum(e);
    tcp_output(s->tcp);return size;
}
static uint nextquery;
static void resolved(const char *name,const ip_addr_t *addr,void *arg)
{
    (void)name;
    for(int i=0;i<NETSLOTS;i++)if(ep[i].query==(unsigned long)arg){
        ep[i].dnsdone=addr?1:-1;
        if(addr)ep[i].result=*addr;
        wakeio();return;
    }
}
static void ask(struct endpoint *s,const char *host)
{
    do {s->query=++nextquery;}while(!s->query);
    s->dnsdone=0;
    err_t err=dns_gethostbyname(host,&s->result,resolved,(void*)(unsigned long)s->query);
    if(err!=ERR_INPROGRESS)s->dnsdone=err==ERR_OK?1:-1;
}
static int create(int udp)
{
    int i=allocslot();if(i<0)return i;
    struct endpoint *s=ep+i;
    if(!udp){struct tcp_pcb *p=tcp_new();if(p)stream(s,p);}
    else {s->udp=udp_new();if(s->udp)udp_recv(s->udp,datagram,s);}
    if(s->tcp||s->udp)return i;
    sockclose(i);return -105;
}
static int setoption(struct endpoint *s,uint option,int on)
{
    if(!s->tcp&&!s->udp)return -22;
    u8_t *options=s->tcp?&s->tcp->so_options:&s->udp->so_options;
    if(on)*options|=option;else *options&=~option;
    return 0;
}
static int nodelay(struct endpoint *s,int on)
{
    if(!s->tcp||s->listening)return -92;
    if(on)tcp_nagle_disable(s->tcp);else tcp_nagle_enable(s->tcp);
    return 0;
}
static int listento(struct endpoint *s,int limit)
{
    if(!s->tcp||s->connected||s->connecting)return -22;
    s->backlog=limit<1?1:limit>=NETSLOTS?NETSLOTS-1:limit;
    if(s->listening)return 0;
    tcp_ext_arg_set(s->tcp,0,0);
    struct tcp_pcb *p=tcp_listen_with_backlog(s->tcp,1);
    if(!p){tcp_ext_arg_set(s->tcp,0,s);return -105;}
    s->tcp=p;s->listening=1;tcp_arg(p,s);tcp_accept(p,accepted);return 0;
}
static int caller(struct endpoint *s,int flags)
{
    if(!s->listening)return -22;
    if(!s->child)return waitio(flags);
    int child=s->child-1;
    if(ep[child].tcp)return child;
    s->child=ep[child].nextchild;sockclose(child);return -103;
}
static void take(struct endpoint *s)
{
    int child=s->child-1;
    s->child=ep[child].nextchild;ep[child].nextchild=0;
}
static int address(struct endpoint *s,int peer,ip_addr_t *ip,ushort *port)
{
    if((peer&&!s->connected)||(!s->udp&&!s->tcp))return -107;
    *ip=s->udp?(peer?s->udp->remote_ip:s->udp->local_ip):(peer?s->tcp->remote_ip:s->tcp->local_ip);
    *port=s->udp?(peer?s->udp->remote_port:s->udp->local_port):(peer?s->tcp->remote_port:s->tcp->local_port);
    return 0;
}
static int hangup(struct endpoint *s,uint how)
{
    if(!s->tcp||!s->connected)return -107;
    if(how>2)return -22;
    if(how!=0&&!s->shutwrite){
        err_t e=tcp_shutdown(s->tcp,0,1);
        if(e)return -errnum(e);
        s->shutwrite=1;
    }
    if(how!=1){
        s->shutread=1;
        for(uint n=inflow_drop(&s->rx),m;n;n-=m)tcp_recved(s->tcp,m=n<0xffff?n:0xffff);
    }
    wakeio();return 0;
}
static int bindto(struct endpoint *s,ip_addr_t ip,ushort port)
{
    if(s->listening||s->connected||s->connecting||(!s->udp&&!s->tcp))return -22;
    return -errnum(s->udp?udp_bind(s->udp,&ip,port):tcp_bind(s->tcp,&ip,port));
}
static int connectto(struct endpoint *s,ip_addr_t ip,ushort port,int flags)
{
    if(s->udp){err_t e=udp_connect(s->udp,&ip,port);s->connected=!e;return -errnum(e);}
    if(s->listening||!s->tcp)return -22;
    if(s->connected)return flags&NONBLOCK?-106:0;
    if(s->connecting)return flags&NONBLOCK?-114:retryat(s->connect_until);
    err_t e=tcp_connect(s->tcp,&ip,port,established);
    if(e)return -errnum(e);
    s->connecting=1;s->connect_until=ticks+1500;return flags&NONBLOCK?-115:retryat(s->connect_until);
}
int sockopen(int kind)
{
    if(kind<2)return create(kind);
    int i=allocslot();if(i>=0)ep[i].dns=1;
    return i;
}
int sockaccept(int slot,int flags)
{
    struct endpoint *s=ep+slot;
    int child=caller(s,flags);
    if(child>=0)take(s);
    return child;
}
static int change(int slot,int op,uint addr,uint value,int flags)
{
    struct endpoint *s=ep+slot;ip_addr_t ip={addr};
    connectexpire(s);
    if(op==NS_CLEAR){s->error=0;return 0;}
    if(op==NS_REUSE||op==NS_KEEPALIVE)return setoption(s,op==NS_REUSE?SOF_REUSEADDR:SOF_KEEPALIVE,value);
    if(op==NS_NODELAY)return nodelay(s,value);
    if(s->error)return -s->error;
    if(op==NS_LISTEN)return listento(s,value);
    if(op==NS_SHUTDOWN)return hangup(s,value);
    if(value>65535)return -22;
    if(op==NS_BIND)return bindto(s,ip,value);
    if(op==NS_CONNECT)return connectto(s,ip,value,flags);
    if(!s->udp)return s->connected?-106:-107;
    s->to=ip;s->toport=value;return 0;
}
int sockset(int slot,int op,uint addr,uint value,int flags)
{
    int rc=change(slot,op,addr,value,flags);
    netif_poll_all();
    return rc==retry()?change(slot,op,addr,value,flags):rc;
}
static int resolve(struct endpoint *s,int wr,char *buf,uint n,int flags)
{
    char text[20];struct buf b={text,0,sizeof(text)};
    if(wr){
        char host[DNS_MAX_NAME_LENGTH];uint len=n&&buf[n-1]=='\n'?n-1:n;
        if(!len||len>=sizeof(host))return -22;
        memcpy(host,buf,len);host[len]=0;s->dnsread=0;ask(s,host);return n;
    }
    if(!s->query)return 0;
    if(!s->dnsdone)return waitio(flags);
    if(s->dnsdone<0){s->query=0;return -2;}
    netaddress(&b,&s->result);word(&b,"\n");
    if(n>b.n-s->dnsread)n=b.n-s->dnsread;
    memcpy(buf,text+s->dnsread,n);s->dnsread+=n;
    if(s->dnsread==(uint)b.n)s->query=0;
    return n;
}
int sockdata(int slot,int wr,char *buf,uint n,int flags)
{
    struct endpoint *s=ep+slot;
    if(s->dns)return resolve(s,wr,buf,n,flags);
    ushort port=wr?s->toport:0;
    if(wr)s->toport=0;
    int rc=transfer(s,wr,buf,n,flags,port?&s->to:0,port);
    netif_poll_all();return rc;
}
static void showaddress(struct buf *b,const char *name,const ip_addr_t *ip,uint port)
{
    word(b,name);word(b," ");netaddress(b,ip);field(b,"",port);
}
void sockinfo(int slot,struct buf *b)
{
    struct endpoint *s=ep+slot;ip_addr_t ip;ushort port;
    connectexpire(s);
    word(b,s->dns?"socket dns\n":s->udp?"socket udp\n":"socket tcp\n");
    if(!address(s,0,&ip,&port))showaddress(b,"local",&ip,port);
    if(!address(s,1,&ip,&port))showaddress(b,"peer",&ip,port);
    if(s->count)showaddress(b,"from",&s->packets[s->head].from,s->packets[s->head].port);
    field(b,"error",s->error);
    field(b,"nodelay",s->tcp&&!s->listening&&tcp_nagle_disabled(s->tcp));
}
