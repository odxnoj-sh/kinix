#include "abi.h"
#include "../calls.h"
#define NCALLS CALLS
#define PAGE 4096u
#define TCANON 1u
#define TECHO 2u
#define TSIG 4u
#define TTOSTOP 8u
extern uint ticks, irqs[16], calls[NCALLS], switches, used, limit;
extern char cpu[16];
void cpubrand(char *);
extern char hostname[65];
extern uint signature;
static inline void out(ushort p, uchar v)
{
	asm volatile ("outb %0,%1"::"a" (v), "Nd"(p));
}
static inline uchar in(ushort p)
{
	uchar v;
	asm volatile ("inb %1,%0":"=a" (v):"Nd"(p));
	return v;
}
void *memset(void *, int, __SIZE_TYPE__);
void *memcpy(void *, const void *, __SIZE_TYPE__);
int len(const char *);
int eq(const char *, const char *);
void copy(char *, const char *, int);
void panic(const char *) __attribute__((noreturn));
extern int kbd_available;
void kbdraw(int);
uint *page(void);
int valid(unsigned long, unsigned long, int);
int ustr(unsigned long, char *, int);
int rtcepoch(uint *);
int contents(int, uint, void *, uint);
void wakeio(void);
void keyirq(void);
void keybyte(int);
void mousemove(int, int, int, int);
void inputinit(void);
int keyready(void);
int keyget(void);
int keybreak(void);
int dropbreak(void);
int mouseready(void);
int retry(void);
int retryat(uint);
void event(int, uint, uint, uint, uint);
int control(const char *, int);
enum { TENTER, TRETURN, TFORK, TEXEC, TEXIT, TSWITCH, TFAULT, TIRQ };
extern const char *sysnames[NCALLS];
struct buf {
	char *p;
	int n, cap;
};
void word(struct buf *, const char *);
void num(struct buf *, uint);
void field(struct buf *, const char *, uint);
void tracefork(int);
void traceend(int);
void traceinfo(struct buf *);
void tracesummary(struct buf *);
void tracetarget(struct buf *);
extern int hasaudio, hasmic;
void audioinit(void);
void audiotick(void);
int audioopen(void);
void audioclose(void);
int audioready(void);
int audiowrite(const uchar *, uint, int);
int micopen(void);
void micclose(void);
int micready(void);
int micread(uchar *, uint, int);
int curpid(void);
uint ataprobe(uint);
uint ataselect(uint);
const char *atamodel(uint);
void atastring(const void *, char *);
void diskline(struct buf *, uint, uint, const char *, const char *);
void partline(struct buf *, uint, uint, uint, const char *);
void mbrlines(struct buf *, uint, const uchar *);
void partition_text(struct buf *);
int ataio(uint, void *, uint, int);
int ataflush(void);
int installrun(uint, uint, uint);
int formatroot(uint,int (*)(uint,void *),int (*)(uint,const void *));
#include "netabi.h"
extern int ethernet;
void netinit(void);void netpoll(void);int netopen(int);void netclose(int);
int netio(int,int,int,char*,uint,int*);void netinfo(struct buf*);
int netdir(int,int,int);
void netirq(uint);
const char *netdriver(void);
int sockopen(int);
int sockaccept(int,int);
int sockset(int,int,uint,uint,int);
void sockinfo(int,struct buf *);
void netaddress(struct buf *,const void *);
void sockclose(int);
int sockevents(int,int);
void socktimeouts(void);
int sockdata(int,int,char *,uint,int);
extern uint schedules;
int memcmp(const void*,const void*,__SIZE_TYPE__);void rtcinfo(struct buf*);
extern int hasmouse,graphics;
int mouseread(void*,uint);
void *mapio(uint, uint);
struct vfsmeta { int type, mode; uint size, uid, gid, atime, mtime, ctime; };
int vfsmeta(int, struct vfsmeta *);
int vfsdir(int, int, char *, int *);
