#include <bearssl.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <miniz.h>
#define ENCODING "Accept-Encoding: gzip\r\n"

#define CA_FILES 8
#define CA_BYTES 1048576
#define PEERS 2
static br_x509_decoder_context decoder;
static br_x509_trust_anchor *anchors;
static size_t anchor_count;
static unsigned char dn[1024];
static size_t dn_len;
static int dn_error,include,anystatus,serving,persistent,heard,discard;
static struct peer {
    int fd,plain,at,end,ready;unsigned used;
    char host[256],port[8];
    br_ssl_client_context client;br_x509_minimal_context verifier;br_sslio_context io;
    unsigned char buf[8192],iobuf[BR_SSL_BUFSIZE_BIDI];
} peers[PEERS]={{-1},{-1}},*peer=peers;
static char problem[256];
static char response_header[16384],response_line[8192];
static char extra[16384],*payload;
static int extra_len,payload_len=-1;
static char current_url[8192],current_host[256],current_authority[256],current_port[8],current_path[8192],current_location[8192],next_url[8192];

static void append_dn(void *ctx,const void *data,size_t n)
{
    (void)ctx;
    if(n>sizeof(dn)-dn_len){dn_error=1;return;}
    memcpy(dn+dn_len,data,n);dn_len+=n;
}
static unsigned char *keep(const void *data,size_t n)
{
    unsigned char *p=malloc(n);
    if(p)memcpy(p,data,n);
    return p;
}
static int anchor(const unsigned char *cert,size_t len)
{
    if(anchor_count%32==0){
        void *grown=realloc(anchors,(anchor_count+32)*sizeof(*anchors));
        if(!grown)return -1;
        anchors=grown;
    }
    dn_len=0;dn_error=0;
    br_x509_decoder_init(&decoder,append_dn,0);br_x509_decoder_push(&decoder,cert,len);
    br_x509_pkey *key=br_x509_decoder_get_pkey(&decoder);
    if(!key||!br_x509_decoder_isCA(&decoder)||dn_error||!dn_len)return -1;
    br_x509_trust_anchor *a=&anchors[anchor_count];
    a->flags=BR_X509_TA_CA;a->dn.data=keep(dn,dn_len);a->dn.len=dn_len;a->pkey=*key;
    if(key->key_type==BR_KEYTYPE_RSA){
        a->pkey.key.rsa.n=keep(key->key.rsa.n,key->key.rsa.nlen);
        a->pkey.key.rsa.e=keep(key->key.rsa.e,key->key.rsa.elen);
        if(!a->pkey.key.rsa.n||!a->pkey.key.rsa.e)return -1;
    }else{
        a->pkey.key.ec.q=keep(key->key.ec.q,key->key.ec.qlen);
        if(!a->pkey.key.ec.q)return -1;
    }
    if(!a->dn.data)return -1;
    anchor_count++;return 0;
}
static int trust(const char *path)
{
    int fd=open(path,O_RDONLY),n=0,rc=-1;
    struct stat st;
    size_t used=0,off=0;
    unsigned char *buf=0;
    if(fd<0)return -1;
    if(fstat(fd,&st)<0||st.st_size<1||st.st_size>CA_BYTES||!(buf=malloc(st.st_size)))goto done;
    while(used<(size_t)st.st_size&&(n=read(fd,buf+used,st.st_size-used))>0)used+=n;
    if(used!=(size_t)st.st_size)goto done;
    while(off<used){
        if(used-off<2||buf[off]!=0x30)goto done;
        size_t head=2,length=buf[off+1];
        if(length&0x80){size_t bytes=length&0x7f;length=0;if(!bytes||bytes>4||off+head+bytes>used)goto done;
            while(bytes--)length=length*256+buf[off+head++];}
        if(length>used-off-head||anchor(buf+off,head+length)<0)goto done;
        off+=head+length;
    }
    rc=0;
done:
    free(buf);close(fd);return rc;
}
static int transport_error;
static int rd(void *ctx,unsigned char *buf,size_t n)
{
    int r;
    do {r=read(*(int*)ctx,buf,n);} while(r<0&&errno==EINTR);
    if(r<=0)transport_error=r?errno:0;
    return r>0?r:-1;
}
static int wr(void *ctx,const unsigned char *buf,size_t n)
{
    int r;
    do {r=write(*(int*)ctx,buf,n);} while(r<0&&errno==EINTR);
    if(r<=0)transport_error=r?errno:0;
    return r>0?r:-1;
}
static int write_all(int fd,const void *data,size_t len)
{
    const unsigned char *p=data;
    while(len){int n=write(fd,p,len);if(n<=0)return -1;p+=n;len-=n;}
    return 0;
}
static void complain(const char *format,...)
{
    va_list args;
    if(*problem)return;
    va_start(args,format);vsnprintf(problem,sizeof(problem),format,args);va_end(args);
}
static int emit(const void *data,int n)
{
    static struct { int n; char data[8192]; } frame;
    const char *p=data;
    if(discard)return 0;
    if(!serving)return write_all(1,p,n);
    for(;n;p+=frame.n,n-=frame.n){
        frame.n=n<(int)sizeof(frame.data)?n:(int)sizeof(frame.data);
        memcpy(frame.data,p,frame.n);
        if(write_all(1,&frame,sizeof(frame.n)+frame.n)<0)return -1;
    }
    return 0;
}
static int request(const char *authority,const char *path)
{
    static char text[sizeof(current_path)+sizeof(current_authority)+sizeof(extra)+128];
    int n=snprintf(text,sizeof(text),"%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: httpsget/0.1\r\n%s%s\r\n",
        payload_len<0?"GET":"POST",path,authority,serving?ENCODING:"Connection: close\r\n",extra);
    if(peer->plain)return write_all(peer->fd,text,n)<0||(payload_len>0&&write_all(peer->fd,payload,payload_len)<0)?-1:0;
    if(br_sslio_write_all(&peer->io,text,n)||(payload_len>0&&br_sslio_write_all(&peer->io,payload,payload_len)))return -1;
    return br_sslio_flush(&peer->io);
}
static int take(char *out,int n)
{
    if(peer->at==peer->end){
        int r=peer->plain?rd(&peer->fd,peer->buf,sizeof(peer->buf)):br_sslio_read(&peer->io,peer->buf,sizeof(peer->buf));
        if(r<=0)return -1;
        peer->at=0;peer->end=r;heard=1;
    }
    if(n>peer->end-peer->at)n=peer->end-peer->at;
    memcpy(out,peer->buf+peer->at,n);peer->at+=n;return n;
}
static int ended(void)
{
    if(peer->plain)return !transport_error;
    return br_ssl_engine_current_state(&peer->client.eng)==BR_SSL_CLOSED&&br_ssl_engine_last_error(&peer->client.eng)==BR_ERR_OK;
}
static tinfl_decompressor inflater;
static unsigned char window[TINFL_LZ_DICT_SIZE];
static int packed,window_at,head_at,head_flags,head_skip,tail_at;
static unsigned tail[2],sum,length_out;
static int gunzip(const char *data,int n)
{
    static const unsigned char magic[3]={31,139,8};
    const unsigned char *p=(const unsigned char *)data;
    while(n&&(head_at<10||head_flags&30)){
        int c=*p++;n--;
        if(head_at<10){
            if(head_at<3&&c!=magic[head_at])return -1;
            if(head_at==3)head_flags=c;
            head_at++;
        }else if(head_flags&4){
            if(head_at==10)head_skip=c;
            else if(head_at==11)head_skip|=c<<8;
            else head_skip--;
            if(++head_at>=12&&!head_skip)head_flags&=~4;
        }else if(head_flags&24){if(!c)head_flags&=head_flags&8?~8:~16;}
        else head_flags=head_flags&32?0:head_flags|32;
    }
    while(n&&packed==1){
        size_t in=n,out=sizeof(window)-window_at;
        tinfl_status state=tinfl_decompress(&inflater,p,&in,window,window+window_at,&out,TINFL_FLAG_HAS_MORE_INPUT);
        if(state<0||emit(window+window_at,out)<0)return -1;
        sum=mz_crc32(sum,window+window_at,out);length_out+=out;
        p+=in;n-=in;window_at=(window_at+out)%sizeof(window);
        if(state==TINFL_STATUS_DONE)packed=2;
    }
    for(;n&&tail_at<8;n--,tail_at++)tail[tail_at/4]|=(unsigned)*p++<<tail_at%4*8;
    return 0;
}
static int content(const char *data,int n)
{
    if(packed)return gunzip(data,n);
    return emit(data,n);
}
static int getbyte(char *c)
{
    return take(c,1)==1?0:-1;
}
static int readline(char *s,size_t cap)
{
    size_t n=0;char c,prev=0;
    while(n+1<cap){if(getbyte(&c)<0)return -1;s[n++]=c;
        if(c=='\n'&&prev=='\r'){s[n-2]=0;return (int)n-2;}prev=c;}
    return -1;
}
static int number(const char *p,int *out)
{
    int n=0;if(!*p)return -1;
    while(*p){if(*p<'0'||*p>'9'||n>(2147483647-(*p-'0'))/10)return -1;n=n*10+*p++-'0';}
    *out=n;return 0;
}
static int body(int length,int chunked)
{
    char buf[8192],line[128];
    if(chunked){
        for(;;){if(readline(line,sizeof(line))<0)return -1;int size=0,digits=0;
            for(char *p=line;*p&&*p!=';';p++){int d=*p>='0'&&*p<='9'?*p-'0':*p>='a'&&*p<='f'?*p-'a'+10:*p>='A'&&*p<='F'?*p-'A'+10:-1;
                if(d<0||size>(2147483647-d)/16)return -1;size=size*16+d;digits++;}
            if(!digits)return -1;
            if(!size){do{if(readline(line,sizeof(line))<0)return -1;}while(*line);return 0;}
            while(size){int r=take(buf,size<(int)sizeof(buf)?size:(int)sizeof(buf));if(r<0||content(buf,r)<0)return -1;size-=r;}
            char cr,lf;if(getbyte(&cr)<0||getbyte(&lf)<0||cr!='\r'||lf!='\n')return -1;
        }
    }
    while(length){
        int r=take(buf,length<0||length>(int)sizeof(buf)?(int)sizeof(buf):length);
        if(r<0)return length<0&&ended()?0:-1;
        if(content(buf,r)<0)return -1;
        if(length>0)length-=r;
    }
    return 0;
}
static int response(char *location,size_t loccap)
{
    char *header=response_header,*line=response_line;int n=0,status=0,length=-1,chunked=0;
    do{if(n==(int)sizeof(response_header)-1||getbyte(header+n)<0)return -1;n++;}
    while(n<4||memcmp(header+n-4,"\r\n\r\n",4));header[n]=0;
    char *sp=strchr(header,' ');if(!sp||strncmp(header,"HTTP/1.",7)||sp-header>12||strlen(sp+1)<4){complain("bad status line");return -1;}
    if(sp[1]<'0'||sp[1]>'9'||sp[2]<'0'||sp[2]>'9'||sp[3]<'0'||sp[3]>'9'||(sp[4]!=' '&&sp[4]!='\r')){complain("bad status code");return -1;}
    status=(sp[1]-'0')*100+(sp[2]-'0')*10+sp[3]-'0';
    if(include&&(anystatus||status/100==2)&&emit(header,n)<0)return -1;
    int reusable=serving&&!strncmp(header,"HTTP/1.1",8);
    char *p=strstr(header,"\r\n");if(!p)return -1;p+=2;
    while(*p&&*p!='\r'){
        char *end=strstr(p,"\r\n");if(!end){complain("malformed header line");return -1;}int l=end-p;
        if(l>=(int)sizeof(response_line)){complain("header line too long");return -1;}memcpy(line,p,l);line[l]=0;
        if(!strncasecmp(line,"Content-Length:",15)){char *v=line+15;while(*v==' '||*v=='\t')v++;int x;
            if(number(v,&x)<0||(length>=0&&length!=x)){complain("invalid Content-Length");return -1;}length=x;
        }else if(!strncasecmp(line,"Transfer-Encoding:",18)){char *v=line+18;while(*v==' '||*v=='\t')v++;
            if(strcasecmp(v,"chunked")){complain("unsupported transfer coding");return -1;}chunked=1;
        }else if(!strncasecmp(line,"Connection:",11)){char *v=line+11;while(*v==' '||*v=='\t')v++;
            if(!strcasecmp(v,"close"))reusable=0;
        }else if(!strncasecmp(line,"Content-Encoding:",17)){char *v=line+17;while(*v==' '||*v=='\t')v++;
            if(!strcasecmp(v,"gzip"))packed=1;
        }else if(!strncasecmp(line,"Location:",9)){char *v=line+9;while(*v==' '||*v=='\t')v++;size_t z=strlen(v);
            while(z&&(v[z-1]==' '||v[z-1]=='\t'))v[--z]=0;if(z>=loccap){complain("Location too long");return -1;}memcpy(location,v,z+1);
        }
        *end=0;p=end+2;
    }
    if(chunked&&length>=0){complain("conflicting body framing");return -1;}
    if(!anystatus&&(status==301||status==302||status==303||status==307||status==308)){
        discard=1;
        persistent=reusable&&(chunked||length>=0)&&!body(length,chunked);
        discard=0;
        return *location?1:-1;
    }
    if(!anystatus&&(status<200||status>=300)){complain("HTTP status %d",status);return -status;}
    if(status!=204&&status!=304){
        if(body(length,chunked)<0)return -1;
        if(packed&&head_at&&(tail_at!=8||tail[0]!=sum||tail[1]!=length_out))return -1;
        if(!chunked&&length<0)reusable=0;
    }
    persistent=reusable;
    return 0;
}
static int parseurl(const char *url,char *host,size_t hcap,char *authority,size_t acap,char *port,size_t pcap,char *path,size_t pathcap)
{
    int plain=serving&&!strncmp(url,"http://",7);
    if(!plain&&strncmp(url,"https://",8))return -1;const char *p=url+(plain?7:8),*end=p;
    for(const unsigned char*q=(const unsigned char*)url;*q;q++)if(*q<33||*q>126||*q=='#')return -1;
    while(*end&&*end!='/'&&*end!='?'&&*end!='#')end++;
    if(end==p||(size_t)(end-p)>=acap)return -1;memcpy(authority,p,end-p);authority[end-p]=0;
    if(*end=='#')return -1;
    char hostpart[256];if(strlen(authority)>=sizeof(hostpart))return -1;strcpy(hostpart,authority);
    char *colon=strchr(hostpart,':');if(colon){*colon++=0;if(strlen(colon)>=pcap)return -1;strcpy(port,colon);}
    else strcpy(port,plain?"80":"443");
    if(strlen(hostpart)>=hcap||!*hostpart||!*port)return -1;strcpy(host,hostpart);
    for(const char *q=port;*q;q++)if(*q<'0'||*q>'9')return -1;
    int pv=0;if(number(port,&pv)<0||pv<1||pv>65535)return -1;
    int letters=0;for(const char*q=host;*q;q++){if((*q>='a'&&*q<='z')||(*q>='A'&&*q<='Z'))letters++;
        else if(!(*q>='0'&&*q<='9')&&*q!='.'&&*q!='-')return -1;}
    if(!letters&&!plain)return -1;
    if(!*end||*end=='#')strcpy(path,"/");else if(*end=='?'){if(snprintf(path,pathcap,"/%s",end)<0)return -1;}
    else{if(strlen(end)>=pathcap)return -1;strcpy(path,end);}
    return 0;
}
#include "../../user/httpurl.h"
static int dial(const struct addrinfo *peer)
{
    for(int attempt=0;attempt<3;attempt++){
        int fd=socket(AF_INET,SOCK_STREAM,0),error=0;socklen_t n=sizeof(error);
        if(fd<0)return -1;
        struct pollfd ready={fd,POLLOUT,0};
        if(!fcntl(fd,F_SETFL,O_NONBLOCK)&&(!connect(fd,peer->ai_addr,peer->ai_addrlen)||errno==EINPROGRESS)&&
           poll(&ready,1,6000)==1&&!getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&n)&&!error&&!fcntl(fd,F_SETFL,0))return fd;
        close(fd);
    }
    return -1;
}
static void hangup(void)
{
    if(peer->fd>=0)close(peer->fd);
    peer->fd=-1;persistent=0;
}
static int secure(const char *host,int resume)
{
    if(!peer->ready){
        br_ssl_client_init_full(&peer->client,&peer->verifier,anchors,anchor_count);
        br_ssl_engine_set_versions(&peer->client.eng,BR_TLS12,BR_TLS12);
        static const uint16_t suites[]={
            BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
            BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
            BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384
        };
        br_ssl_engine_set_suites(&peer->client.eng,suites,sizeof(suites)/sizeof(suites[0]));
        unsigned char seed[32];if(getentropy(seed,sizeof(seed)))return -1;
        br_ssl_engine_inject_entropy(&peer->client.eng,seed,sizeof(seed));memset(seed,0,sizeof(seed));
        br_ssl_engine_set_buffer(&peer->client.eng,peer->iobuf,sizeof(peer->iobuf),1);
        peer->ready=1;
    }
    time_t now=time(0);if(now<0)return -1;
    br_x509_minimal_set_time(&peer->verifier,719528+(uint32_t)(now/86400),(uint32_t)(now%86400));
    if(!br_ssl_client_reset(&peer->client,host,resume)){complain("TLS initialization failed");return -1;}
    return 0;
}
static int reach(int plain,const char *address)
{
    static unsigned clock;
    int same=0;
    for(struct peer *p=peers;p<peers+PEERS&&!same;p++)
        if(!strcmp(current_host,p->host)&&!strcmp(current_port,p->port)&&plain==p->plain){peer=p;same=1;}
    if(!same)for(struct peer *p=peers;p<peers+PEERS;p++)if(p->used<peer->used)peer=p;
    peer->used=++clock;
    if(peer->fd>=0&&same&&payload_len<0)return 1;
    hangup();
    struct in_addr ip;if(address&&inet_pton(AF_INET,address,&ip)!=1)return -1;
    if(!plain&&secure(current_host,same)<0)return -1;
    strcpy(peer->host,current_host);strcpy(peer->port,current_port);
    peer->plain=plain;peer->at=peer->end=0;
    struct addrinfo hints={0},*res=0;hints.ai_socktype=SOCK_STREAM;
    if(getaddrinfo(address?address:current_host,current_port,&hints,&res)){complain("DNS lookup failed");return -1;}
    peer->fd=dial(res);freeaddrinfo(res);
    if(peer->fd<0){complain("connection failed");return -1;}
    if(!plain)br_sslio_init(&peer->io,&peer->client.eng,rd,&peer->fd,wr,&peer->fd);
    return 0;
}
static int exchange(int plain,const char *address)
{
    for(int again=0;;again=1){
        int reused=reach(plain,address);
        if(reused<0)return -1;
        heard=transport_error=0;current_location[0]=0;
        packed=window_at=head_at=head_flags=head_skip=tail_at=0;tail[0]=tail[1]=length_out=0;sum=MZ_CRC32_INIT;tinfl_init(&inflater);
        int handshake=reused||plain?0:br_sslio_flush(&peer->io);
        int r=handshake?handshake:request(current_authority,current_path);
        if(!r)r=response(current_location,sizeof(current_location));
        if(r<0&&reused&&!heard&&!again){hangup();continue;}
        int tls=plain?0:br_ssl_engine_last_error(&peer->client.eng);
        if(!persistent||r<0)hangup();
        if(r<0&&r>-400){
            if(tls==BR_ERR_X509_NOT_TRUSTED)complain("certificate chain is not trusted");
            else if(tls==BR_ERR_X509_BAD_SERVER_NAME)complain("certificate hostname mismatch");
            else if(tls==BR_ERR_X509_EXPIRED)complain("certificate is outside its validity period");
            else if(tls==BR_ERR_X509_TIME_UNKNOWN)complain("certificate time cannot be checked");
            else if(tls==BR_ERR_IO||(plain&&transport_error))complain("%s during %s with %s",
                transport_error?strerror(transport_error):"unexpected TCP EOF",handshake?"TLS handshake":"HTTP exchange",current_host);
            else if(tls)complain("TLS failure %d",tls);
            else complain("incomplete or malformed response");
        }
        return r;
    }
}
static int fetch(const char *url,const char *address,int limit)
{
    char *current=current_url;
    if(strlen(url)>=sizeof(current_url))return -1;strcpy(current,url);
    for(int redirects=0;redirects<=limit;redirects++){
        if(parseurl(current,current_host,sizeof(current_host),current_authority,sizeof(current_authority),current_port,sizeof(current_port),current_path,sizeof(current_path))<0){complain("invalid or insecure redirect URL");return -1;}
        int r=exchange(!strncmp(current,"http://",7),address);
        if(r<=0)return r;
        if(redirects==limit){complain("redirect limit exceeded");return -1;}
        if(httpredirect(next_url,sizeof(next_url),current,current_location)<0||strncmp(next_url,"https://",8)){complain("invalid or insecure redirect");return -1;}
        strcpy(current,next_url);
    }
    return -1;
}
static int line(char *s,int cap)
{
    for(int n=0;n<cap;n++){
        int r=read(0,s+n,1);
        if(r!=1)return r||n?-1:-2;
        if(s[n]=='\n'){s[n]=0;return n;}
    }
    return -1;
}
static int details(void)
{
    int n,got=0;
    extra_len=0;payload_len=-1;extra[0]=0;
    while((n=line(extra+extra_len,sizeof(extra)-extra_len-2))>0){
        if(!strncmp(extra+extra_len,"Content-Length: ",16)&&number(extra+extra_len+16,&payload_len)<0)return -1;
        extra_len+=n;
        strcpy(extra+extra_len,"\r\n");extra_len+=2;
    }
    if(n<0)return -1;
    extra[extra_len]=0;
    if(payload_len<0)return 0;
    free(payload);
    if(!(payload=malloc(payload_len+1)))return -1;
    while(got<payload_len&&(n=read(0,payload+got,payload_len-got))>0)got+=n;
    return got==payload_len?0:-1;
}
static int serve(const char *address,int limit)
{
    int r;
    serving=1;include=anystatus=!limit;
    while((r=line(next_url,sizeof(next_url)))>=0){
        if(details()<0)return 1;
        problem[0]=0;
        int end=fetch(next_url,address,limit)?-1:0;
        if(end&&!*problem)complain("request failed");
        if(end)end=-(int)strlen(problem);
        if(write_all(1,&end,sizeof(end))<0||(end&&write_all(1,problem,-end)<0))return 1;
    }
    return r!=-2;
}
int main(int argc,char **argv)
{
    const char *ca[CA_FILES]={"/etc/ca.der"},*address=0;int ca_count=1,explicit_ca=0,i=1,limit=-1;
    while(i<argc-1){
        if(!strcmp(argv[i],"-C")&&i+1<argc){if(!explicit_ca){ca_count=0;explicit_ca=1;}if(ca_count==CA_FILES){fprintf(stderr,"httpsget: too many CA files\n");return 2;}ca[ca_count++]=argv[i+1];i+=2;}
        else if(!strcmp(argv[i],"-a")&&i+1<argc){address=argv[i+1];i+=2;}
        else if(!strcmp(argv[i],"-R")&&i+1<argc){
            if(number(argv[i+1],&limit)<0||limit>5)return 2;
            i+=2;
        }else if(!strcmp(argv[i],"-i")){include=1;i++;}
        else if(!strcmp(argv[i],"-n")){anystatus=1;i++;}
        else if(!strcmp(argv[i],"-k"))break;
        else break;
    }
    if(i+1!=argc||(strcmp(argv[i],"-")&&strcmp(argv[i],"-k")&&strncmp(argv[i],"https://",8))){
        fprintf(stderr,"usage: httpsget [-i] [-n] [-C ca.der ...] [-a IPv4] [-R 0..5] URL|-|-k\n");return 2;
    }
    for(int j=0;j<ca_count;j++)if(trust(ca[j])<0){fprintf(stderr,"httpsget: cannot load CA certificate: %s\n",ca[j]);return 1;}
    const char *url=argv[i];
    if(!strcmp(url,"-k"))return serve(address,limit<0?0:limit);
    if(!strcmp(url,"-")){
        int used=0;
        while(used<(int)sizeof(next_url)-1){
            int n=read(0,next_url+used,sizeof(next_url)-1-used);
            if(n<0)return 1;
            if(!n)break;
            used+=n;
        }
        if(used==(int)sizeof(next_url)-1||!used)return 1;
        next_url[used]=0;url=next_url;
    }
    int r=fetch(url,address,limit<0?5:limit);
    if(*problem)fprintf(stderr,"httpsget: %s\n",problem);
    return r?1:0;
}
