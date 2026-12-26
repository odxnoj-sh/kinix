#include <bearssl.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define DB "/var/db/cpkg/"
#define CACHE "/var/cache/cpkg/"
#define LIMIT 1048576
#define PACKED_MAX 16777216
#define UNPACKED_MAX 33554432
#define LINE 512
#define WORKERS 6
#define PROGRAM_MAX 16777216
#define ARCH "x86_64"
#define NOLIST "no package list yet, run cpkg update"
#define ABI 2
#define ELF "\177ELF\2\1\1"
#define EHDR 64
#define MACHINE 62
struct pkg {char line[LINE],fields[LINE],*v[12];int version[4],visit,color,manual;char address[16];};
static struct pkg *catalog,*installed,**order;
static int nc,ni,no,catalogcap,installedcap,envcap,downgrade;
static unsigned char *envelope,block[65536];
static char cache[192],path[192],record[192],owner[192],license[96],previous[96];
static char staged[96],metadata[96],notice[96],superseded[96];
static void fail(const char *s){fprintf(stderr,"cpkg: %s\n",s);exit(1);}
static void namecheck(const char *p){
    if(*p<'a'||*p>'z'||strlen(p)>24)fail("invalid name");
    for(;*p;p++)if(!((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='-'))fail("invalid name");
}
static int numeric(const char *s){
    int n=0;if(!*s)fail("missing number");
    for(;*s;s++){int k=*s-'0';if(k<0||k>9||n>(2147483647-k)/10)fail("invalid number");n=n*10+k;}return n;
}
static void version(const char *s,int *v){
    char b[40];if(strlen(s)>=sizeof(b))fail("version too long");strcpy(b,s);
    char *p=b;for(int i=0;i<3;i++){char *q=strchr(p,'.');if((i<2)!=!!q)fail("expected major.minor.patch");if(q)*q=0;v[i]=numeric(p);if(q)p=q+1;}
}
static int compare(int *a,int *b,int count){for(int i=0;i<count;i++)if(a[i]!=b[i])return a[i]<b[i]?-1:1;return 0;}
static int split(char *s,char **v,int n){
    for(int i=0;i<n;i++){v[i]=s;char *q=strchr(s,'|');if((i+1<n)!=!!q)return -1;if(q)*q=0;if(!*s)return -1;if(q)s=q+1;}return 0;
}
static int load(const char *p,void *buf,int cap){
    int fd=open(p,O_RDONLY);if(fd<0)fail(p);int off=0,n;
    while(off<cap&&(n=read(fd,(char*)buf+off,cap-off))>0)off+=n;
    char c;if(off==cap)n=read(fd,&c,1);if(n!=0||close(fd))fail(p);return off;
}
static void growpkg(struct pkg **p,int *cap,int need){
    if(need<=*cap)return;
    int n=*cap?*cap*2:16;
    while(n<need)n*=2;
    *p=realloc(*p,n*sizeof(**p));
    if(!*p)fail("out of memory");
    for(int i=0;i<need-1;i++){strcpy((*p)[i].fields,(*p)[i].line);split((*p)[i].fields,(*p)[i].v,12);}
    *cap=n;
}
static int loadindex(const char *file){
    struct stat st;
    if(lstat(file,&st)||!S_ISREG(st.st_mode)||st.st_size<257||st.st_size>LIMIT)fail("invalid index size");
    if(st.st_size+1>envcap){envcap=(int)st.st_size+1;envelope=realloc(envelope,envcap);if(!envelope)fail("out of memory");}
    return load(file,envelope,envcap);
}
static void save(const char *p,void *buf,int len,int mode){
    int fd=open(p,O_CREAT|O_EXCL|O_WRONLY,mode);if(fd<0)fail(p);
    for(int off=0;off<len;){int n=write(fd,(char*)buf+off,len-off);if(n<=0){close(fd);unlink(p);fail(p);}off+=n;}
    if(fchmod(fd,mode)||close(fd))fail(p);
}
static void drop(const char *p){if(unlink(p)&&errno!=ENOENT)fail(p);}
static void move(const char *a,const char *b){if(rename(a,b))fail(b);}
static void hexsum(br_sha256_context *c,char *out){
    unsigned char h[32];br_sha256_out(c,h);for(int i=0;i<32;i++)sprintf(out+2*i,"%02x",(unsigned)h[i]);
}
static int hashfile(const char *p,char *out){
    br_sha256_context c;br_sha256_init(&c);int fd=open(p,O_RDONLY),n,total=0;if(fd<0)fail(p);
    while((n=read(fd,block,sizeof(block)))>0){br_sha256_update(&c,block,n);total+=n;}
    if(n<0||close(fd))fail(p);hexsum(&c,out);return total;
}
static int intact(const char *p,int size,const char *hex){
    char sum[65];int n=hashfile(p,sum);return (size<0||size==n)&&!strcmp(sum,hex);
}
static void copy(const char *from,const char *to){
    int in=open(from,O_RDONLY),out=open(to,O_CREAT|O_EXCL|O_WRONLY,0600),n;if(in<0||out<0)fail(from);
    while((n=read(in,block,sizeof(block)))>0)if(write(out,block,n)!=n)fail(to);
    if(n<0||close(in)||close(out))fail(from);
}
static int drawn;
static void progress(const char *what,int done,int size){
    static int last;int percent=done==size?100:done*100/size;
    if(done&&percent==last)return;
    last=percent;drawn=done<size;fprintf(stderr,"\r%s %d%%%s",what,percent,done==size?"\n":"");
}
struct job{const char *url,*address,*hash;char dest[64];int size,taken;};
static struct worker{
    int pid,in,out,fd,have,left,at;struct job *job;char part[72],problem[256];unsigned char head[4];br_sha256_context sum;
} workers[WORKERS];
static void lost(struct worker *w,const char *why){
    if(drawn)fputc('\n',stderr);
    if(*w->problem)fprintf(stderr,"cpkg: %s: %s\n",w->job->url,w->problem);
    drop(w->part);fail(why);
}
static void spawn(struct worker *w,const char *address){
    int in[2],out[2];
    if(pipe(in)||pipe(out)||fcntl(in[1],F_SETFD,FD_CLOEXEC)||fcntl(out[0],F_SETFD,FD_CLOEXEC))fail("download pipe");
    w->pid=fork();
    if(!w->pid){
        if(dup2(in[0],0)<0||dup2(out[1],1)<0)_exit(126);
        close(in[0]);close(out[1]);
        if(*address)execl("/bin/httpsget","httpsget","-a",address,"-R","5","-k",(char*)0);
        else execl("/bin/httpsget","httpsget","-R","5","-k",(char*)0);
        _exit(127);
    }
    if(w->pid<0)fail("download failed");
    close(in[0]);close(out[1]);w->in=in[1];w->out=out[0];
}
static void begin(struct worker *w,struct job *job){
    char request[LINE+2];int n=sprintf(request,"%s\n\n",job->url);
    w->job=job;job->taken=1;w->have=w->left=w->at=0;*w->problem=0;br_sha256_init(&w->sum);
    sprintf(w->part,"%s.part",job->dest);drop(w->part);
    w->fd=open(w->part,O_CREAT|O_EXCL|O_WRONLY,0600);if(w->fd<0)fail(w->part);
    if(write(w->in,request,n)!=n)lost(w,"download failed");
}
static int receive(struct worker *w){
    unsigned char *p=block;int n=read(w->out,block,sizeof(block));
    if(n<=0)lost(w,"download failed");
    while(n){
        if(!w->left){
            w->head[w->at++]=*p++;n--;
            if(w->at<4)continue;
            memcpy(&w->left,w->head,4);w->at=0;
            if(!w->left)return 1;
            continue;
        }
        if(w->left<0){
            if(w->at<(int)sizeof(w->problem)-1){w->problem[w->at++]=*p;w->problem[w->at]=0;}
            p++;n--;
            if(!++w->left)lost(w,"download failed");
            continue;
        }
        int k=n<w->left?n:w->left;
        if(k>w->job->size-w->have)lost(w,"download failed");
        for(int off=0;off<k;){int m=write(w->fd,p+off,k-off);if(m<=0)lost(w,errno==ENOSPC?"not enough disk space":"download failed");off+=m;}
        br_sha256_update(&w->sum,p,k);w->have+=k;w->left-=k;p+=k;n-=k;
    }
    return 0;
}
static void complete(struct worker *w){
    char sum[65];hexsum(&w->sum,sum);
    if(close(w->fd))lost(w,"download failed");
    if(w->job->hash&&(w->have!=w->job->size||strcmp(sum,w->job->hash)))lost(w,"asset hash or size mismatch");
    move(w->part,w->job->dest);
}
static struct job *next(struct job *jobs,int count,const char *address){
    for(struct job *j=jobs;j<jobs+count;j++)if(!j->taken&&!strcmp(j->address,address))return j;
    return 0;
}
static void download(struct job *jobs,int count,const char *what){
    int done=0,total=0;what=isatty(2)?what:0;
    signal(SIGPIPE,SIG_IGN);
    for(int i=0;i<count;i++)total+=jobs[i].size/1024+1;
    if(what)progress(what,0,total);
    for(int i=0;i<count;i++){
        const char *address=jobs[i].address;struct job *job;int active=0;
        while(active<WORKERS&&(job=next(jobs,count,address))){spawn(workers+active,address);begin(workers+active++,job);}
        while(active){
            struct pollfd ready[WORKERS];
            for(int k=0;k<active;k++){ready[k].fd=workers[k].out;ready[k].events=POLLIN;}
            if(poll(ready,active,-1)<0)fail("download failed");
            for(int k=active-1;k>=0;k--){
                struct worker *w=workers+k;int before=w->have/1024;
                if(!ready[k].revents)continue;
                int ended=receive(w);
                done+=w->have/1024-before+ended;
                if(what&&w->job->hash)progress(what,done,total);
                if(!ended)continue;
                complete(w);
                if((job=next(jobs,count,address))){begin(w,job);continue;}
                close(w->in);close(w->out);waitpid(w->pid,0,0);
                *w=workers[--active];
            }
        }
    }
}
static void trusted(const char *path,int directory){
    struct stat st;if(lstat(path,&st)||st.st_uid||(st.st_mode&022)||
       (directory?!S_ISDIR(st.st_mode):!S_ISREG(st.st_mode)))fail(path);
}
static void parse(struct pkg *p,const char *line){
    for(const char *t=line;*t;t++)if((unsigned char)*t<32||(unsigned char)*t>126)fail("invalid record character");
    if(strlen(line)>=LINE)fail("record too long");
    strcpy(p->line,line);strcpy(p->fields,line);p->visit=p->color=p->manual=0;*p->address=0;
    if(split(p->fields,p->v,12))fail("bad package record");
    char dependencies[LINE];strcpy(dependencies,p->v[5]);
    if(strcmp(dependencies,"-")){
        char *dep=dependencies;while(dep){
            char *next=strchr(dep,',');if(next)*next++=0;
            char *op=strstr(dep,">=");if(!op)fail("invalid dependency");
            *op=0;namecheck(dep);int min[3];version(op+2,min);dep=next;
        }
    }
    namecheck(p->v[0]);version(p->v[1],p->version);p->version[3]=numeric(p->v[2]);
    if((strcmp(p->v[3],"i686")&&strcmp(p->v[3],"x86_64")&&strcmp(p->v[3],"any"))||numeric(p->v[4])>84)fail("incompatible package");
    if(numeric(p->v[8])>PACKED_MAX||strlen(p->v[9])!=64||strlen(p->v[10])!=64||strncmp(p->v[11],"https://",8))fail("invalid asset record");
    for(int j=9;j<=10;j++)if(strspn(p->v[j],"0123456789abcdef")!=64)fail("invalid hash");
}
static int native(struct pkg *p){return !strcmp(p->v[3],ARCH)||!strcmp(p->v[3],"any");}
static void names(const char *name,const char *arch){
    namecheck(name);sprintf(record,DB"%s",name);sprintf(owner,DB".own-%s",name);sprintf(path,"/usr/local/%s/%s",strcmp(arch,"any")?"bin":"share",name);sprintf(license,DB".license-%s",name);
    sprintf(staged,DB".pkg-%s",name);sprintf(metadata,DB".rec-%s",name);sprintf(notice,DB".lic-%s",name);
    sprintf(previous,DB".old-%s",name);sprintf(superseded,DB".was-%s",name);
}
static int exists(const char *p){struct stat st;if(!lstat(p,&st))return 1;if(errno!=ENOENT)fail(p);return 0;}
static int same(const char *a,const char *b){
    struct stat x,y;return !lstat(a,&x)&&!lstat(b,&y)&&S_ISREG(x.st_mode)&&S_ISREG(y.st_mode)&&x.st_ino==y.st_ino&&x.st_dev==y.st_dev;
}
static void recover(void){
    if(!exists(DB".journal"))return;
    char j[32];int n=load(DB".journal",j,31);if(n<2||memchr(j,0,n))fail("invalid transaction");j[n]=0;
    char *arch=strchr(j,' ');if(arch)*arch++=0;names(j+1,arch?arch:ARCH);
    if(*j=='-'){
        if(exists(path)){if(!same(path,owner))fail("ownership changed during removal");drop(path);}
        drop(record);drop(owner);drop(license);drop(previous);
    }else if(*j=='+'){
        if(exists(staged)){
            if(!same(path,staged)){
                if(exists(path)&&!same(path,owner))fail("unmanaged destination");
                if(!exists(DB".link")&&link(staged,DB".link"))fail("cannot stage link");
                move(DB".link",path);
            }
            move(staged,owner);
        }
        if(exists(notice))move(notice,license);
        if(exists(superseded))move(superseded,previous);
        if(exists(metadata))move(metadata,record);
        if(!same(owner,path)||!exists(record))fail("inconsistent journal");
    }else fail("bad journal");
    drop(DB".journal");
}
static void journal(char op,const char *name,const char *arch){
    char j[32];sprintf(j,"%c%s %s",op,name,arch);drop(DB".intent");save(DB".intent",j,strlen(j),0600);
    move(DB".intent",DB".journal");recover();
}
static int find(struct pkg *p,int count,const char *name){
    int best=-1;for(int i=0;i<count;i++)if(!strcmp(p[i].v[0],name)&&(best<0||compare(p[i].version,p[best].version,4)>0))best=i;return best;
}
static void inventory(void){
    DIR *d=opendir(DB);if(!d)fail(DB);struct dirent *e;ni=0;
    while((e=readdir(d))){if(e->d_name[0]=='.')continue;
        names(e->d_name,ARCH);char b[514];int n=load(record,b,sizeof(b)-1);b[n]=0;
        if(n<3||(b[0]!='M'&&b[0]!='A')||b[1]!='|')fail("invalid inventory");
        growpkg(&installed,&installedcap,ni+1);
        parse(&installed[ni],b+2);if(!native(&installed[ni]))fail("incompatible package");if(strcmp(installed[ni].v[0],e->d_name))fail("inventory name mismatch");
        installed[ni++].visit=b[0];
    }closedir(d);
}
static int foreign;
static int indexfile(const char *file,const char *repo,const char *key,int collect,int authenticate){
    int n=loadindex(file);
    if(n<=256)fail("short index");
    char kpath[96];sprintf(kpath,"/etc/cpkg/keys/%s",key);
    unsigned char modulus[256],exp[3]={1,0,1},got[32],want[32];
    trusted(kpath,0);if(load(kpath,modulus,256)!=256||!(modulus[0]&128))fail("invalid RSA modulus");
    br_rsa_public_key pub={modulus,256,exp,3};
    br_sha256_context c;br_sha256_init(&c);br_sha256_update(&c,envelope+256,n-256);br_sha256_out(&c,want);
    if(authenticate&&(!br_rsa_i31_pkcs1_vrfy(envelope,256,BR_HASH_OID_SHA256,32,&pub,got)||memcmp(got,want,32)))fail("invalid index signature");
    envelope[n]=0;char *line=(char*)envelope+256,*q=strchr(line,'\n'),*v[3];
    if(strlen(line)!=(unsigned)n-256||!q)fail("invalid index");*q=0;
    if(split(line,v,3)||(strcmp(v[0],"CPKG1")&&strcmp(v[0],"MXP1"))||strcmp(v[1],repo))fail("wrong repository");
    int seq=numeric(v[2]);
    while(*(line=q+1)){
        q=strchr(line,'\n');if(!q)fail("unterminated index");*q=0;
        struct pkg tmp,*p=&tmp;
        if(collect){growpkg(&catalog,&catalogcap,nc+1);p=&catalog[nc];}
        parse(p,line);
        if(collect){if(native(p)&&(!strcmp(p->v[3],"any")||numeric(p->v[4])>=ABI))nc++;else foreign++;}
    }return seq;
}
static void repos(int update){
    FILE *f=fopen("/etc/cpkg/repos.conf","r");if(!f)fail("repos.conf");
    char line[LINE],seen[16][25];int count=0;
    while(fgets(line,sizeof(line),f)){
        char *end=strchr(line,'\n');if(!end)fail("invalid repos.conf");*end=0;
        if(!*line||*line=='#')continue;
        char *ip=strrchr(line,'|');int bars=0;
        for(char *s=line;*s;s++)if(*s=='|')bars++;
        if(bars==4){*ip++=0;if(!*ip||strlen(ip)>15||strspn(ip,"0123456789.")!=strlen(ip))fail("invalid address");}else ip="";
        int first=nc;foreign=0;char *v[4];if(split(line,v,4))fail("bad repository configuration");
        namecheck(v[1]);namecheck(v[3]);if(!strcmp(v[0],"off"))continue;
        if(strcmp(v[0],"on")||strncmp(v[2],"https://",8)||count==16)fail("bad repository");
        for(int i=0;i<count;i++)if(!strcmp(seen[i],v[1]))fail("duplicate repository");
        strcpy(seen[count++],v[1]);char file[96];sprintf(file,DB".idx-%s",v[1]);
        if(update){
            struct job job={v[2],ip,0,DB".download",LIMIT,0};drop(DB".download");download(&job,1,0);
            int next=indexfile(DB".download",v[1],v[3],1,1);
            if(exists(file)){
                int old=indexfile(file,v[1],v[3],0,0);
                if(next<old)fail("repository rollback");
                if(next==old){
                    int n=loadindex(file),m;unsigned char *current=envelope;
                    envelope=0;envcap=0;m=loadindex(DB".download");
                    if(n!=m||memcmp(envelope,current,n))fail("sequence reused");
                    free(current);
                }
            }
            move(DB".download",file);printf("%s: %d packages for "ARCH,v[1],nc-first);if(nc==first&&foreign)printf(", %d for other systems",foreign);puts("");
        }else if(exists(file))indexfile(file,v[1],v[3],1,1);
        for(int i=first;i<nc;i++)strcpy(catalog[i].address,ip);
    }
    if(ferror(f))fail("repos.conf read");fclose(f);
    if(update&&!count)fail("no enabled repositories");
}
static int octal(unsigned char *p,int n){
    int value=0,i=0;while(i<n&&p[i]==' ')i++;int start=i;
    while(i<n&&p[i]>='0'&&p[i]<='7'){if(value>UNPACKED_MAX)fail("tar size overflow");value=value*8+p[i++]-'0';}
    if(i==start)fail("invalid tar number");while(i<n){if(p[i]&&p[i]!=' ')fail("invalid tar field");i++;}return value;
}
static int tar,inflater;
static void take(void *buf,int n){
    for(int off=0;off<n;){int r=read(tar,(char*)buf+off,n-off);if(r<=0)fail("damaged package archive");off+=r;}
}
static int member(const char *name,int limit){
    unsigned char h[512];take(h,512);
    int len=strlen(name);if(memcmp(h,name,len)||h[len]||h[345]||h[157]||h[156]!='0'||memcmp(h+257,"ustar\0",6))fail("unexpected tar member");
    int sum=0;for(int i=0;i<512;i++)sum+=i>=148&&i<156?32:h[i];
    if(octal(h+148,8)!=sum)fail("bad tar checksum");
    int n=octal(h+124,12);if(n>limit)fail("package member too large");return n;
}
static void extract(int n,const char *dest,int mode,const char *hex,int program){
    br_sha256_context c;br_sha256_init(&c);
    int fd=open(dest,O_CREAT|O_EXCL|O_WRONLY,mode);if(fd<0)fail(dest);
    for(int off=0,k;off<n;off+=k){
        k=n-off<(int)sizeof(block)?n-off:(int)sizeof(block);take(block,k);
        if(program&&!off&&(k<EHDR||memcmp(block,ELF,7)||block[16]!=2||block[17]||block[18]!=MACHINE||block[19]))fail("invalid executable");
        br_sha256_update(&c,block,k);if(write(fd,block,k)!=k){close(fd);unlink(dest);fail(dest);}
    }
    if(fchmod(fd,mode)||close(fd))fail(dest);
    char sum[65];hexsum(&c,sum);if(hex&&strcmp(sum,hex))fail("invalid payload");
    take(block,-n&511);
}
static void expand(const char *source){
    int out[2];if(pipe(out))fail("inflate pipe");
    inflater=fork();
    if(!inflater){
        close(out[0]);if(dup2(out[1],1)<0)_exit(126);close(out[1]);
        execl("/bin/mz","mz","d",source,"-",(char*)0);_exit(127);
    }
    close(out[1]);tar=out[0];if(inflater<0)fail("package inflation failed");
}
static void finish(void){
    int n,total=0,status;
    while((n=read(tar,block,sizeof(block)))>0){for(int i=0;i<n;i++)if(block[i])fail("unexpected archive entries");total+=n;}
    close(tar);if(n<0||waitpid(inflater,&status,0)!=inflater||status)fail("package inflation failed");
    if(total<1024)fail("damaged package archive");
}
static void check(struct pkg *p){
    char *name=p->v[0];names(name,p->v[3]);
    char base[48];sprintf(base,"/bin/%s",name);if(strcmp(p->v[3],"any")&&exists(base))fail("base command conflict");
    if(exists(path)&&!same(owner,path))fail("unmanaged file conflict");
    int old=find(installed,ni,name);
    if(old>=0){
        if(!same(owner,path))fail("installed file missing");
        if(!intact(path,-1,installed[old].v[10]))fail("modified installed file");
        if(!downgrade&&compare(p->version,installed[old].version,4)<0)fail("package downgrade");
        if(installed[old].visit=='M')p->manual=1;
    }else if(exists(owner))fail("inventory inconsistent");
}
static void obtain(const char *local){
    struct job *jobs=calloc(no,sizeof(*jobs));int count=0;char what[80];
    if(!jobs)fail("out of memory");
    for(int i=0;i<no;i++){
        struct pkg *p=order[i];struct stat st;struct job *j=jobs+count;
        j->url=p->v[11];j->address=p->address;j->hash=p->v[9];j->size=numeric(p->v[8]);
        sprintf(j->dest,CACHE"%.32s",j->hash);
        if(exists(j->dest)){
            if(lstat(j->dest,&st)||!S_ISREG(st.st_mode))fail("invalid cache entry");
            if(intact(j->dest,j->size,j->hash))continue;
            drop(j->dest);
        }
        if(local&&i==no-1){
            drop(CACHE".partial");copy(local,CACHE".partial");
            if(!intact(CACHE".partial",j->size,j->hash))fail("asset hash or size mismatch");
            move(CACHE".partial",j->dest);
        }else if(!count++)sprintf(what,"%s %s-%s",p->v[0],p->v[1],p->v[2]);
    }
    if(count>1)sprintf(what,"%d packages",count);
    if(count)download(jobs,count,what);
    free(jobs);
}
static void prepare(struct pkg *p){
    int program=strcmp(p->v[3],"any"),old=find(installed,ni,p->v[0]);names(p->v[0],p->v[3]);
    sprintf(cache,CACHE"%.32s",p->v[9]);
    drop(staged);drop(metadata);drop(notice);drop(superseded);drop(DB".link");
    expand(cache);
    char text[LINE+2],rel[80],manifest[160];
    const char *after=p->line;for(int i=0;i<8;i++)after=strchr(after,'|')+1;
    int n=member("META",LINE);take(text,n);take(block,-n&511);
    if(n!=after-p->line||text[n-1]!='\n'||memcmp(text,p->line,n-1))fail("metadata mismatch");
    n=member("LICENSE",LIMIT);if(!n)fail("missing license");extract(n,notice,0644,0,0);
    sprintf(rel,"%s",path+1);sprintf(manifest,"%s %s\n",p->v[10],rel);
    n=member("MANIFEST",LINE);take(text,n);take(block,-n&511);
    if((unsigned)n!=strlen(manifest)||memcmp(text,manifest,n))fail("invalid manifest");
    extract(member(rel,program?PROGRAM_MAX:UNPACKED_MAX),staged,program?0755:0644,p->v[10],program);
    finish();
    if(old>=0&&compare(p->version,installed[old].version,4))save(superseded,installed[old].line,strlen(installed[old].line),0644);
    sprintf(text,"%c|%s",p->manual?'M':'A',p->line);save(metadata,text,strlen(text),0644);
}
static void resolve(struct pkg *p,int manual);
static void deps(struct pkg *p,const char *remove){
    char buf[LINE];strcpy(buf,p->v[5]);if(!strcmp(buf,"-"))return;
    char *s=buf;while(s){
        char *end=strchr(s,',');if(end)*end++=0;
        char *q=strstr(s,">=");if(!q)fail("expected dependency name>=version");
        *q=0;namecheck(s);int ver[4];version(q+2,ver);
        if(remove){if(!strcmp(remove,s))fail("package is required");}
        else{
            int i=find(installed,ni,s);
            if(i<0||compare(installed[i].version,ver,3)<0){
                int j=find(catalog,nc,s);if(j<0||compare(catalog[j].version,ver,3)<0)fail("unsatisfied dependency");
                resolve(&catalog[j],0);
            }
        }
        s=end;
    }
}
static void resolve(struct pkg *p,int manual){
    if(p->visit==1)fail("dependency cycle");
    p->manual|=manual;if(p->visit==2)return;
    p->visit=1;deps(p,0);p->visit=2;
    if(!(order=realloc(order,(no+1)*sizeof(*order))))fail("out of memory");
    order[no++]=p;
}
static void checkgraph(struct pkg *p){
    if(p->color==1)fail("dependency cycle");
    if(p->color==2)return;
    p->color=1;
    char buf[LINE];strcpy(buf,p->v[5]);
    char *s=strcmp(buf,"-")?buf:0;
    while(s){
        char *end=strchr(s,',');if(end)*end++=0;
        char *q=strstr(s,">=");*q=0;
        int min[3];version(q+2,min);
        struct pkg *target=0;
        for(int i=0;i<nc;i++)if(catalog[i].visit==2&&!strcmp(catalog[i].v[0],s))target=catalog+i;
        if(!target){int i=find(installed,ni,s);if(i>=0)target=installed+i;}
        if(!target||compare(target->version,min,3)<0)fail("unsatisfied dependency");
        checkgraph(target);s=end;
    }
    p->color=2;
}
static int replaced(const char *name){
    for(int i=0;i<no;i++)if(!strcmp(order[i]->v[0],name))return 1;
    return 0;
}
static void install(const char *local){
    for(int i=0;i<no;i++)checkgraph(order[i]);
    for(int i=0;i<ni;i++)if(!replaced(installed[i].v[0]))checkgraph(installed+i);
    for(int i=0;i<no;i++)check(order[i]);
    obtain(local);
    for(int i=0;i<no;i++)prepare(order[i]);
    for(int i=0;i<no;i++){
        journal('+',order[i]->v[0],order[i]->v[3]);
        printf("installed %s %s-%s\n",order[i]->v[0],order[i]->v[1],order[i]->v[2]);
    }
}
static void rollback(const char *name){
    int i=find(installed,ni,name),j=find(catalog,nc,name);if(i<0)fail("package not installed");
    names(name,installed[i].v[3]);if(!exists(previous))fail("no previous version");
    char b[LINE];b[load(previous,b,LINE-1)]=0;
    growpkg(&catalog,&catalogcap,nc+1);parse(&catalog[nc],b);
    if(j>=0)strcpy(catalog[nc].address,catalog[j].address);
    downgrade=1;resolve(&catalog[nc++],installed[i].visit=='M');install(0);
}
static void info(const char *name){
    static const char *label[]={"Name","Version","Revision","Architecture","Minimum ABI","Dependencies","License","Description","Download","SHA-256","File SHA-256","URL"};
    int i=find(catalog,nc,name),j=find(installed,ni,name);if(i<0&&j<0)fail("unknown package");
    struct pkg *p=i<0?installed+j:catalog+i;
    for(i=0;i<12;i++)printf("%-14s%s%s\n",label[i],p->v[i],i==8?" bytes":"");
    if(j<0)puts("Installed     no");else printf("Installed     %s-%s\n",installed[j].v[1],installed[j].v[2]);
}
static int byname(const void *a,const void *b){return strcmp((*(struct pkg **)a)->v[0],(*(struct pkg **)b)->v[0]);}
static int has(const char *s,const char *text){int n=strlen(text);while(*s&&strncasecmp(s,text,n))s++;return *s||!n;}
static void show(const char *text,int brief){
    struct pkg **hit=malloc((nc+1)*sizeof(*hit));struct winsize w={0};
    int hits=0,name=0,version=0,rows=1,tty=isatty(1);
    if(!hit)fail("out of memory");
    for(int i=0;i<nc;i++){
        struct pkg *p=catalog+i;int a=strlen(p->v[0]),b=strlen(p->v[1]);
        if(text&&!has(p->v[0],text)&&!has(p->v[7],text))continue;
        hit[hits++]=p;if(a>name)name=a;if(b>version)version=b;
    }
    if(!hits)fail(nc?"no package matches":NOLIST);
    qsort(hit,hits,sizeof(*hit),byname);
    if(!brief){for(int i=0;i<hits;i++)printf("%-*s  %-*s  %s\n",name,hit[i]->v[0],version,hit[i]->v[1],hit[i]->v[7]);free(hit);return;}
    if(!tty){for(int i=0;i<hits;i++)puts(hit[i]->v[0]);free(hit);return;}
    if(ioctl(1,TIOCGWINSZ,&w)||!w.ws_col)w.ws_col=80;
    int *wide=malloc((hits+1)*sizeof(*wide));if(!wide)fail("out of memory");
    for(;;rows++){
        int total=0;
        for(int c=0;c*rows<hits;c++){
            wide[c]=0;
            for(int i=c*rows;i<hits&&i<(c+1)*rows;i++){int n=strlen(hit[i]->v[0])+3;if(n>wide[c])wide[c]=n;}
            total+=wide[c];
        }
        if(total<=w.ws_col||rows>=hits)break;
    }
    for(int r=0;r<rows;r++){
        for(int c=0;c*rows+r<hits;c++){const char *s=hit[c*rows+r]->v[0];printf("%s%-*s",find(installed,ni,s)<0?" ":"*",(c+1)*rows+r<hits?wide[c]-1:0,s);}
        putchar('\n');
    }
    printf("%d packages, * is installed\n",hits);
    free(wide);free(hit);
}
static void migrate(const char *old,const char *new){
    struct stat a,b;
    if(lstat(new,&b)==0||lstat(old,&a))return;
    if(rename(old,new))fail("legacy package path migration failed");
}
int main(int argc,char **argv){
    const char *cmd=argc>1?argv[1]:"help";char *arg=argc>2?argv[2]:0;
    if(!strcmp(cmd,"help")){puts("cpkg update            fetch the list of packages\n"
        "cpkg list              show all packages\ncpkg search [text]     find packages by name or description\n"
        "cpkg info name         show one package\ncpkg install name ...  install packages, or one local .cpkg file\n"
        "cpkg installed         show what is installed\ncpkg upgrade           install newer versions\n"
        "cpkg rollback name     go back to the version before\ncpkg remove name ...   remove packages\n"
        "cpkg verify            check the installed files\ncpkg clean             empty the download cache");return 0;}
    int mutate=!strcmp(cmd,"update")||!strcmp(cmd,"install")||!strcmp(cmd,"remove")||!strcmp(cmd,"upgrade")||!strcmp(cmd,"rollback")||!strcmp(cmd,"clean");
    migrate("/etc/mxp","/etc/cpkg");migrate("/var/db/mxp","/var/db/cpkg");migrate("/var/cache/mxp","/var/cache/cpkg");
    const char *dirs[]={"/etc","/etc/cpkg","/etc/cpkg/keys","/var","/var/db","/var/db/cpkg","/var/cache","/var/cache/cpkg","/usr","/usr/local","/usr/local/bin","/usr/local/share",0};
    for(int i=0;dirs[i];i++)trusted(dirs[i],1);
    trusted("/etc/cpkg/repos.conf",0);
    if(mutate){
        if(geteuid())fail("root required");
        int lock=open(DB".lock",O_CREAT|O_RDWR,0600);if(lock<0||fcntl(lock,F_SETFD,FD_CLOEXEC)||flock(lock,LOCK_EX|LOCK_NB))fail("database busy or unavailable");
        recover();
    }else if(exists(DB".journal"))fail("pending transaction");
    inventory();
    if(!strcmp(cmd,"update")&&!arg){repos(1);return 0;}
    if(!strcmp(cmd,"installed")&&!arg){for(int i=0;i<ni;i++)printf("%s %s-%s %c\n",installed[i].v[0],installed[i].v[1],installed[i].v[2],installed[i].visit);return 0;}
    if(!strcmp(cmd,"verify")&&!arg){for(int i=0;i<ni;i++){names(installed[i].v[0],installed[i].v[3]);if(!same(path,owner)||!intact(path,-1,installed[i].v[10]))fail(path);}return 0;}
    if(!strcmp(cmd,"clean")&&!arg){
        DIR *d=opendir(CACHE);if(!d)fail(CACHE);struct dirent *e;
        while((e=readdir(d))){
            if(strspn(e->d_name,"0123456789abcdef")!=32||(e->d_name[32]&&strcmp(e->d_name+32,".part")))continue;
            sprintf(cache,CACHE"%s",e->d_name);drop(cache);
        }
        closedir(d);
        d=opendir(DB);if(!d)fail(DB);
        while((e=readdir(d))){
            if(strncmp(e->d_name,".pkg-",5)&&strncmp(e->d_name,".rec-",5)&&strncmp(e->d_name,".lic-",5)&&strncmp(e->d_name,".was-",5))continue;
            sprintf(cache,DB"%s",e->d_name);drop(cache);
        }
        closedir(d);drop(CACHE".partial");drop(DB".intent");drop(DB".link");
        drop(DB".tar");drop(DB".packed");drop(DB".download");drop(DB".download.part");return 0;
    }
    if(!strcmp(cmd,"remove")&&arg){
        for(int k=2;k<argc;k++){int i=find(installed,ni,argv[k]);if(i<0)fail("package not installed");installed[i].color=1;}
        for(int i=0;i<ni;i++){
            if(!installed[i].color)continue;
            for(int j=0;j<ni;j++)if(!installed[j].color)deps(&installed[j],installed[i].v[0]);
            names(installed[i].v[0],installed[i].v[3]);if(!same(owner,path)||!intact(path,-1,installed[i].v[10]))fail("modified package");
        }
        for(int i=0;i<ni;i++)if(installed[i].color){journal('-',installed[i].v[0],installed[i].v[3]);printf("removed %s\n",installed[i].v[0]);}
        return 0;
    }
    repos(0);
    if(!strcmp(cmd,"list")&&!arg){show(0,1);return 0;}
    if(!strcmp(cmd,"search")&&argc<=3){show(arg,0);return 0;}
    if(!strcmp(cmd,"info")&&argc==3){info(arg);return 0;}
    if(!strcmp(cmd,"rollback")&&argc==3){rollback(arg);return 0;}
    if(!strcmp(cmd,"install")&&arg){
        const char *file=0;
        for(int k=2;k<argc;k++){
            int i=find(catalog,nc,argv[k]);
            if(i<0){char sum[65];if(argc>3||!exists(arg))fail(nc?"no such package":NOLIST);hashfile(file=arg,sum);for(i=0;i<nc;i++)if(!strcmp(sum,catalog[i].v[9]))break;if(i==nc)fail("package absent from trusted catalog");}
            resolve(&catalog[i],1);
        }
        install(file);return 0;
    }
    if(!strcmp(cmd,"upgrade")&&!arg){
        for(int j=0;j<ni;j++){
            int i=find(catalog,nc,installed[j].v[0]);
            if(i>=0&&compare(catalog[i].version,installed[j].version,4)>0)resolve(&catalog[i],installed[j].visit=='M');
        }
        install(0);return 0;
    }
    fail("invalid command");return 1;
}
