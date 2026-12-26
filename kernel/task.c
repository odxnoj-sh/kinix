#include "platform.h"
#include "k.h"
#undef TOP
#undef BASE
#undef PAGE
#include <elf.h>
#include <cpuid.h>

#define BASE 0x40000000ULL
#define PAGE 4096ULL
#define HEAP_LIMIT (BASE+(1ULL<<30))
#define TOP 0x00007fffffffe000ULL
#define STACK (TOP-510*PAGE)
#define FRAME_MASK 0x000ffffffffff000ULL
#define TABLE(name) static uint64_t name[512] __attribute__((aligned(4096)))
static uint64_t low[1024] __attribute__((aligned(4096)));
struct context {
	uint64_t ax,cx,dx,bx,bp,si,di,r8,r9,r10,r12,r13,r14,r15,irq,r11;
	uint64_t ip,cs,flags,sp,ss;
};
enum { UNUSED, RUNNABLE, WAITING, IO_WAIT, SLEEPING, SUSPENDED, DEAD, PARKED, FROZEN };
#define SHARED 0x200u
#define NGROUPS 16
#define SIGBIT(n) (1u<<((n)-1))
#define STOP_SIGNALS (SIGBIT(19)|SIGBIT(20)|SIGBIT(21)|SIGBIT(22))
struct sigact { uint64_t handler, mask, restorer; uint32_t flags; };
struct sigctx { struct context frame; uint32_t mask; unsigned char fp[576] __attribute__((aligned(64))); };
struct task {
	struct task *next;
	uint64_t *pages,*stack_pt;
	unsigned char fp[576] __attribute__((aligned(64)));
	struct context frame;
	uint64_t heap, end, tls, wake,cpu_ticks,child_ticks;
	struct cpu *cpu;
	int pid,parent,pgid,sid,state,resume,status,waitstatus,jobevent,didexec,retrying,fd[NFD];
	int fifo,fifo_ready,tty_active,tty_handle;
	uint64_t waits;
	uint32_t tty_count,tty_until;
	uint32_t sigpending,sigmask,heldmask,alarm_at,alarm_every;
	uint64_t poll_at;
	int lent,heldby,alarm_active,sigdepth,held,poll_active,poll_timed,sleeping;
	uint32_t uid,gid,ruid,rgid,suid,sgid,umask,root,ngroups,groups[NGROUPS];
	int nice,quantum,session,forced_exit;
	int freezing,thawed,guarded;
	unsigned index;
	uint32_t thaw_at;
	uint64_t age;
	uint16_t fdstate[NFD];
	struct sigact sigaction[32];
	struct sigctx sigctx[4];
	char cwd[192],cmdline[192],name[32];
};
struct tss {
	uint32_t zero;
	uint64_t rsp[3], reserved1, ist[7], reserved2;
	uint16_t reserved3, iomap;
} __attribute__((packed));
struct cpu {
	union {
		struct {
			struct task *now;
			uint64_t top,user_sp;
			uint32_t apic;
			int idle;
			struct task *last;
			uint64_t gdt[7];
			struct tss tss;
			uint64_t pml4[512] __attribute__((aligned(4096)));
			uint64_t pdpt[512],stack_pdpt[512],stack_directory[512];
			uint8_t fault_stack[8192];
		};
		uint8_t stack[65536];
	};
} __attribute__((aligned(65536)));
_Static_assert(offsetof(struct cpu,top)==8 && offsetof(struct cpu,user_sp)==16 && sizeof(struct cpu)==65536,"entry layout");
static struct task first,*const tasks=&first,idle={.state=DEAD};
#define each(p) (struct task *p=tasks;p;p=p->next)
struct cpu boot_cpu={.last=&first};
static struct cpu *cpus[CPUS]={&boot_cpu};
static unsigned cpu_count=1;
static int waking;
static struct cpu *this_cpu(void)
{
	uint64_t sp;
	asm("mov %%rsp,%0":"=r"(sp));
	return (struct cpu *)(sp&~65535ULL);
}
#define current (this_cpu()->now)
unsigned cpus_online(void) { return cpu_count; }
static uint8_t kernel_lock=1;
static void lock(void)
{
	while (__atomic_test_and_set(&kernel_lock,__ATOMIC_ACQUIRE))
		while (__atomic_load_n(&kernel_lock,__ATOMIC_RELAXED)) asm volatile("pause");
}
static void unlock(void)
{
	struct task *next=tasks;
	for (unsigned i=0;waking && i<cpu_count;i++) {
		if (!cpus[i]->idle) continue;
		while (next && (next->state!=RUNNABLE || next->cpu)) next=next->next;
		if (!next) break;
		next=next->next;
		cpus[i]->idle=0;
		cpu_send(cpus[i]->apic,34);
	}
	waking=0;
	__atomic_clear(&kernel_lock,__ATOMIC_RELEASE);
}
static void ready(struct task *p) { p->state=RUNNABLE; waking=1; }
static void thaw(struct task *);
static int task_live(struct task *p) { return p->state!=UNUSED && p->state!=DEAD; }
static void sig_queue(struct task *,int);
#define heap_start (current->heap)
#define brk (current->end)
static int next_pid=2;
static uint64_t uptime,noexec;
uint64_t kernel_ticks(void) { return uptime; }
#define TICK 10000000ULL
static uint64_t tick_tsc,rate_tsc;
static uint64_t clock_ns(void)
{
	static uint64_t last;
	uint64_t now=cycles(),part=tick_cycles && now>tick_tsc ? (now-tick_tsc)*TICK/tick_cycles : 0;
	now=uptime*TICK+(part<TICK ? part : TICK-1);
	return last=now>last ? now : last;
}
int task_nextpid(int least)
{
	if (next_pid<least) next_pid=least;
	return next_pid;
}
int task_pid_at(unsigned i)
{
	struct task *p=tasks;
	while (p && i--) p=p->next;
	return !p ? -1 : task_live(p) ? p->pid : 0;
}
int task_pid(void) { return current->pid; }
int curpid(void) { return current->pid; }
uint64_t task_heaps(void)
{
	uint64_t n=0;
	for each(p) if (task_live(p)) n+=p->end-p->heap;
	return n;
}
static unsigned epoch;
static int epoch_valid;
int task_walltime(uint32_t *seconds)
{
	if (!epoch_valid) return -5;
	*seconds=epoch+(uint32_t)(uptime/100);
	return 0;
}
void task_setclock(uint32_t seconds) { epoch=seconds-(uint32_t)(uptime/100); epoch_valid=1; }
uint32_t task_uid(void) { return current->uid; }
uint32_t task_gid(void) { return current->gid; }
uint32_t task_ruid(void) { return current->ruid; }
uint32_t task_rgid(void) { return current->rgid; }
uint task_root(void) { return current->root; }
int task_member(uint32_t gid)
{
	for (uint i=0;i<current->ngroups;i++) if (current->groups[i]==gid) return 1;
	return 0;
}
int task_root_used(uint ino)
{
	for each(p) if (task_live(p) && p->root==ino) return 1;
	return 0;
}
extern int rtcepoch(unsigned *);
extern char nmi_entry[],key_entry[],mouse_entry[],timer_entry[],tick_entry[],kick_entry[],alarm_entry[],spurious_entry[],ap_start[],ap_flags[],ap_end[];
extern uint64_t ap_stack;
extern uint64_t lines[];
extern uint64_t pml4[],pdpt[], directories[], gdt[], vectors[];
extern char kernel_readonly_end[], syscall_entry[];
extern _Noreturn void resume(struct context *);
struct gate {
	uint16_t lo, cs;
	uint8_t ist, attr;
	uint16_t mid;
	uint32_t hi, zero;
} __attribute__((packed));
static struct gate idt[256];
static void msr(uint32_t reg, uint64_t val)
{
	asm volatile("wrmsr" :: "c"(reg), "a"((uint32_t)val), "d"((uint32_t)(val>>32)));
}
static unsigned char clean_fp[576] __attribute__((aligned(64)));
static int xsave;
static void reset_fp(void)
{
	clean_fp[0] = 0x7f; clean_fp[1] = 3;
	clean_fp[24] = 0x80; clean_fp[25] = 0x1f;
	clean_fp[512] = 3;
	if (xsave)
		asm volatile("xrstor64 %0" :: "m"(clean_fp), "a"(3), "d"(0) : "memory");
	else
		asm volatile("fxrstor64 %0" :: "m"(clean_fp) : "memory");
}

static void cpu_setup(void)
{
	struct cpu *me=this_cpu();
	uintptr_t t = (uintptr_t)&me->tss;
	me->top = me->tss.rsp[0] = (uintptr_t)(me+1);
	me->tss.ist[0] = (uintptr_t)(me->fault_stack+sizeof(me->fault_stack));
	me->tss.ist[1] = (uintptr_t)(me->fault_stack+sizeof(me->fault_stack)/2);
	me->tss.iomap = sizeof(me->tss);
	for (int i=0;i<5;i++) me->gdt[i]=gdt[i];
	me->gdt[5] = (sizeof(me->tss)-1) | ((t&0xffffff)<<16) | (0x89ULL<<40) | ((t&0xff000000)<<32);
	me->gdt[6] = t>>32;
	struct { uint16_t limit; uint64_t addr; } __attribute__((packed)) gates = {sizeof(idt)-1,(uintptr_t)idt},
		segments = {sizeof(me->gdt)-1,(uintptr_t)me->gdt};
	asm volatile("lgdt %0; lidt %1; ltr %w2" :: "m"(segments),"m"(gates),"r"(40) : "memory");
	unsigned a,b,c,d;
	asm volatile("rdmsr" : "=a"(a),"=d"(d) : "c"(0xc0000080));
	uint64_t efer=((uint64_t)d<<32)|a|1;
	if (noexec) efer|=1ULL<<11;
	msr(0xc0000080,efer);
	msr(0xc0000081, (8ULL<<32)|(19ULL<<48));
	msr(0xc0000082, (uintptr_t)syscall_entry);
	msr(0xc0000084, 0x47700);
	msr(0xc0000102, (uintptr_t)me);
	uint64_t cr;
	asm volatile("mov %%cr0,%0" : "=r"(cr));
	cr = (cr & ~12ULL) | 2;
	asm volatile("mov %0,%%cr0" :: "r"(cr));
	asm volatile("mov %%cr4,%0" : "=r"(cr));
	if (xsave) cr |= 1u<<18;
	cr |= 0x600;
	if (__get_cpuid_count(7,0,&a,&b,&c,&d)) cr |= (b>>7&1)<<20 | (c>>2&1)<<11;
	asm volatile("mov %0,%%cr4; fninit" :: "r"(cr));
	if (xsave) {
		asm volatile("xsetbv" :: "a"(3),"d"(0),"c"(0));
	}
	framebuffer_cpu();
	for (int i=0;i<512;i++) { me->pml4[i]=pml4[i]; me->pdpt[i]=pdpt[i]; }
	me->pml4[0]=(uintptr_t)me->pdpt|7;
	me->pml4[(STACK>>39)&511]=(uintptr_t)me->stack_pdpt|7;
	me->stack_pdpt[(STACK>>30)&511]=(uintptr_t)me->stack_directory|7;
	asm volatile("mov %0,%%cr3" :: "r"(me->pml4) : "memory");
}
static void gate(unsigned vector,uint64_t addr)
{
	idt[vector] = (struct gate){addr,8,vector==8 ? 1 : vector==2 ? 2 : 0,0x8e,addr>>16,addr>>32,0};
}
static void setup(void)
{
	for (size_t i = 0; i < 32; i++) gate(i,vectors[i]);
	gate(2,(uintptr_t)nmi_entry);
	for (size_t i = 32; i < 255; i++) gate(i,(uintptr_t)kick_entry);
	for (size_t i = 0; i < 20; i++) gate(48+i,lines[i]);
	gate(32,(uintptr_t)timer_entry); gate(33,(uintptr_t)tick_entry);
	gate(34,(uintptr_t)kick_entry); gate(35,(uintptr_t)alarm_entry);
	gate(36,(uintptr_t)key_entry); gate(37,(uintptr_t)mouse_entry); gate(255,(uintptr_t)spurious_entry);
	unsigned a,b,c,d;
	__cpuid(0x80000001,a,b,c,d);
	if (!(d & (1u<<11))) fail("no syscall");
	if (d & (1u<<20)) noexec = 1ULL<<63;
	__cpuid(1,a,b,c,d);
	xsave = !!(c & (1u<<26));
	for (size_t i = 1; i < 1024; i++) {
		uint64_t va = i*PAGE;
		int text = va >= 0x100000 && va < (uintptr_t)kernel_readonly_end;
		low[i] = va | (text ? 1 : 3|noexec);
	}
	directories[0] = (uintptr_t)low|3;
	directories[1] = (uintptr_t)(low+512)|3;
	for (size_t i = 2; i < 2048; i++) directories[i] |= noexec;
	cpu_setup();
}
static struct context *schedule(void);
static volatile int started;
_Noreturn void ap_main(void)
{
	cpu_setup();
	timer_cpu();
	started=1;
	lock();
	struct context *f=schedule();
	unlock();
	resume(f);
}
static void start_cpus(void)
{
	uint32_t id;
	uint64_t page=low_page();
	if (!page) return;
	__builtin_memcpy((void *)page,ap_start,ap_end-ap_start);
	*(uint32_t *)(page+(ap_flags-ap_start))=noexec ? 0x900 : 0x100;
	low[page/PAGE]=page|1;
	asm volatile("invlpg (%0)"::"r"(page):"memory");
	for (unsigned i=0;cpu_count<CPUS && cpu_found(i,&id);i++) {
		if (id==boot_cpu.apic) continue;
		struct cpu *c=alloc_block(sizeof(*c));
		if (!c) break;
		c->now=&idle; c->last=tasks; c->apic=id;
		ap_stack=(uintptr_t)(c+1);
		started=0;
		cpu_start(id,page,&started);
		if (started) cpus[cpu_count++]=c;
	}
	low[page/PAGE]=page|3|noexec;
	asm volatile("invlpg (%0)"::"r"(page):"memory");
}

static void flush(uint64_t va)
{
	asm volatile("invlpg (%0)" :: "r"(va) : "memory");
}
static uint64_t *slot(struct task *p,uint64_t va,int create)
{
	size_t i=(va>>12)&511;
	if (!p->pages) return NULL;
	if (va>=STACK && va<TOP) return p->stack_pt+i;
	if (va<BASE || va>=HEAP_LIMIT) return NULL;
	uint64_t *dir=p->pages+((va>>21)&511);
	if (!*dir && create) {
		uint64_t table=alloc_table();
		if (table) *dir=table|7;
	}
	return *dir ? (uint64_t *)(*dir&FRAME_MASK)+i : NULL;
}
static int new_page(uint64_t va)
{
	uint64_t *pte=slot(current,va,1);
	if (!pte || *pte) return 0;
	uint64_t frame=alloc_page();
	if (!frame) return 0;
	*pte=frame|7|noexec;
	flush(va);
	for (size_t j=0;j<PAGE/8;j++) ((uint64_t *)va)[j]=0;
	return 1;
}
static int own_page(uint64_t va)
{
	uint64_t *pte=slot(current,va,0);
	if (!pte || !(*pte&SHARED)) return 0;
	uint64_t old=*pte&FRAME_MASK,frame=copy_page(old);
	if (!frame) return 0;
	if (frame!=old) {
		uint64_t *dst=physical_window(frame,0),*src=(void *)va;
		for (size_t j=0;j<PAGE/8;j++) dst[j]=src[j];
		free_page(old);
	}
	*pte=frame|(*pte&~(FRAME_MASK|SHARED))|2;
	flush(va);
	return 1;
}
static void unmap(uint64_t va)
{
	uint64_t *pte=slot(current,va,0);
	uint64_t frame=*pte&FRAME_MASK;
	*pte=0; flush(va); free_page(frame);
}
static int accessible(uint64_t a,uint64_t n,int write)
{
	uint64_t limit=a>=STACK ? TOP : HEAP_LIMIT;
	if (a<BASE || a>=limit || n>limit-a) return 0;
	for (uint64_t va=a&-PAGE; n && va<a+n; va+=PAGE) {
		uint64_t *pte=slot(current,va,0);
		if (va>=STACK && !*pte && !new_page(va)) return 0;
		if (!pte || !(*pte&1) || (write && !(*pte&2) && !own_page(va))) return 0;
	}
	return 1;
}
int task_accessible(uint64_t a,uint64_t n,int write)
{
	return accessible(a,n,write);
}
int task_copy_in(uint64_t addr,void *dst,size_t n)
{
	if (!accessible(addr,n,0)) return -1;
	__builtin_memcpy(dst,(void *)addr,n);
	return 0;
}
static void hexword(struct buf *b,uint64_t v)
{
	char s[]="0x000000000000";
	for (int i=13;i>1;i--,v>>=4) s[i]="0123456789abcdef"[v&15];
	word(b,s);
}
static void maps(struct buf *b,struct task *p)
{
	uint64_t start=0,flags=0,va=BASE;
	while (va<=TOP) {
		if (va==HEAP_LIMIT) va=STACK;
		uint64_t *pte=va<TOP ? slot(p,va,0) : 0,now=pte && (*pte&1) ? (*pte&6)|(*pte&SHARED ? 2 : 0)|(*pte&noexec) : 0;
		if (now!=flags) {
			if (flags) {
				hexword(b,start); word(b," "); hexword(b,va);
				word(b,flags&2 ? " rw" : " r"); word(b,flags&noexec ? " user\n" : "x user\n");
			}
			start=va; flags=now;
		}
		va+=PAGE;
	}
}
static int settings(struct task *,char *,size_t);
int task_info(int pid,int what,char *out,size_t cap)
{
	static const char *const states[]={"unused","runnable","blocked","blocked","sleeping","stopped","zombie","blocked","frozen"};
	struct buf buf={out,0,cap-1},*b=&buf;
	struct task *p=tasks;
	while (p && (p->state==UNUSED || p->pid!=pid)) p=p->next;
	if (!pid || !p) return -2;
	if (what<0) return 0;
	if (what<2) {
		uint pages=0;
		for (unsigned d=0;p->pages && d<=512;d++) {
			if (d<512 && !p->pages[d]) continue;
			uint64_t *table=d==512 ? p->stack_pt : (void *)(p->pages[d]&FRAME_MASK);
			for (unsigned i=0;i<512;i++) pages+=!!table[i];
		}
		field(b,"pid",p->pid); field(b,"ppid",p->parent); field(b,"pgid",p->pgid); field(b,"sid",p->sid);
		field(b,"uid",p->uid); field(b,"gid",p->gid); field(b,"ruid",p->ruid); field(b,"rgid",p->rgid);
		field(b,"suid",p->suid); field(b,"sgid",p->sgid);
		word(b,"name "); word(b,p->name); word(b,"\nstate "); word(b,states[p->state]); word(b,"\n");
		field(b,"cpu_ticks",p->cpu_ticks); field(b,"cpu_ticks_hi",p->cpu_ticks>>32);
		field(b,"nice_encoded",p->nice+20); field(b,"mapped_bytes",pages*PAGE);
	} else if (what==2) maps(b,p);
	else if (what==3) {
		for (int i=0;i<NFD;i++) if (p->fd[i]) { num(b,i); field(b," handle",p->fd[i]-1); }
	} else if (what==4) { word(b,p->cmdline); word(b,"\n"); }
	else return settings(p,out,cap);
	out[b->n]=0;
	return b->n;
}
static long heap_grow(long delta)
{
	uint64_t old = brk, end = old+delta;
	if (end < heap_start || end > HEAP_LIMIT-PAGE) return -12;
	uint64_t first = (old+PAGE-1)&-PAGE, last = (end+PAGE-1)&-PAGE;
	for (uint64_t va = first; va < last; va += PAGE)
		if (!new_page(va)) {
			while (va > first) { va -= PAGE; unmap(va); }
			return -12;
		}
	for (uint64_t va = last; va < first; va += PAGE) unmap(va);
	brk = end;
	return old;
}
static int slot_fd(long fd)
{
	if ((unsigned long)fd>=NFD || !current->fd[fd]) return -1;
	return current->fd[fd]-1;
}
#define PIPES (1<<20)
#define NPTY (1<<16)
#define PIPE_HANDLE FILES
#define PTY_HANDLE (PIPE_HANDLE+4*PIPES)
#define CONSOLE_HANDLE (PTY_HANDLE+1)
#define DEV_HANDLE (PTY_HANDLE+2*NPTY)
#define KBD_HANDLE (DEV_HANDLE+0)
#define MOUSE_HANDLE (DEV_HANDLE+1)
#define FB_HANDLE (DEV_HANDLE+2)
#define CONS_HANDLE (DEV_HANDLE+3)
#define NULL_HANDLE (DEV_HANDLE+4)
#define ZERO_HANDLE (DEV_HANDLE+5)
#define STORE_HANDLE (DEV_HANDLE+6)
#define SERIAL_HANDLE (DEV_HANDLE+7)
#define VGA_HANDLE (DEV_HANDLE+8)
#define TTY_HANDLE (DEV_HANDLE+9)
#define RANDOM_HANDLE (DEV_HANDLE+10)
#define URANDOM_HANDLE (DEV_HANDLE+11)
#define AUDIO_HANDLE (DEV_HANDLE+12)
#define MIC_HANDLE (DEV_HANDLE+13)
#define LOST_HANDLE (DEV_HANDLE+14)
#define PIPE_DEVICE (DEV_HANDLE+15)
#define PTY_DEVICE (DEV_HANDLE+16)
#define TCP_DEVICE (DEV_HANDLE+17)
#define UDP_DEVICE (DEV_HANDLE+18)
#define DNS_DEVICE (DEV_HANDLE+19)
#define SOCK_HANDLE (DEV_HANDLE+20)
#define FD_NONBLOCK 4
#define FD_CLOEXEC 8
#define FD_APPEND 16
#define FD_STALE 32
static int pty_slot(const char *);
static int pty_access(int,unsigned,uint32_t,uint32_t);
static int dev_of(const char *);
static int dev_access(int,unsigned,uint32_t,uint32_t);
static int dev_handle(int);
static void reference(int,int);
static int audio_refs,mic_refs,fb_refs,kbd_refs;
static int sock_refs[NETSLOTS];
static int sock_handle(int h)
{
	return h>=SOCK_HANDLE;
}
static long sock_io(long fd,char *buf,size_t len,int write)
{
	return sockdata(slot_fd(fd)-SOCK_HANDLE,write,buf,len>65536 ? 65536 : len,current->fdstate[fd]&FD_NONBLOCK ? NONBLOCK : 0);
}
#define EVERY_TICK (1ULL<<63)
static uint64_t waits;
static uint64_t wait_bit(int handle)
{
	return handle<PIPE_HANDLE || handle>=DEV_HANDLE ? EVERY_TICK : 1ULL<<(handle/(handle<PTY_HANDLE ? 4 : 2)%63);
}
static long wait_on(int handle)
{
	waits=wait_bit(handle);
	return -4096L;
}
static void wake(int handle)
{
	for each(p) if (p->state==IO_WAIT && (p->waits&wait_bit(handle))) ready(p);
}
void wakeio(void)
{
	for each(p) if (p->state==IO_WAIT) ready(p);
}
#define PIPE_PAGES 16
#define PIPE_SIZE (PIPE_PAGES*PAGE)
#define PTY_SIZE 4096
#define RETRY_IO (-4096L)
#define PIPE_READ 2
#define PIPE_WRITE 1
#define PIPE_OF(h) (pipes+((h)-PIPE_HANDLE)/4)
#define PTY_OF(h) (ptys+((h)-PTY_HANDLE)/2)
#define PTY_HANDLE_OF(p) (PTY_HANDLE+((p)-ptys)*2)
static struct pipe {
	unsigned readers,writers,start,count;
	int file,saved;
	uint8_t *page[PIPE_PAGES];
} *pipes;
static int npipes,nptys;
struct ring { unsigned head,count; uint8_t *data; };
static struct pty {
	unsigned used,mrefs,srefs,ready,eof,tail;
	int sid,fg;
	uint32_t uid,gid,mode;
	struct ring out,in;
	struct mxtermios term;
	struct mxwinsize win;
	int saved,oldsid,oldfg;
} *ptys;
#define console ptys
static const struct mxtermios cooked={.iflag=MX_ICRNL,.lflag=TSIG|TECHO|TCANON,.cc={3,28,8,21,4,1,0,26},.ispeed=115200,.ospeed=115200};
static void console_open(void)
{
	if (grow_table(&ptys,&nptys,sizeof(*ptys)) || !(console->in.data=(uint8_t *)alloc_table())) fail("no memory for the console");
	console->used=console->mrefs=console->sid=console->fg=1;
	console->term=cooked;
	console->win=(struct mxwinsize){.rows=25,.cols=80};
}
static int tty_of(int h)
{
	if (h>=0 && h<3) return CONSOLE_HANDLE;
	return h>=PTY_HANDLE && h<DEV_HANDLE ? h : -1;
}
static struct pipe *pipe_slot(void)
{
	for (struct pipe *p=pipes;p<pipes+npipes;p++) if (!p->readers && !p->writers) return p;
	int at=npipes;
	return at<PIPES/2 && !grow_table(&pipes,&npipes,sizeof(*pipes)) ? pipes+at : 0;
}
static int fifo_open(int file,unsigned flags)
{
	uint ino=file_fifo(file);
	int mode=(flags&3)==RD ? PIPE_READ : (flags&3)==WR ? PIPE_WRITE : PIPE_READ|PIPE_WRITE;
	struct pipe *p=pipes;
	while (p<pipes+npipes && (!p->file || file_fifo(p->file)!=ino)) p++;
	int found=p<pipes+npipes;
	if (mode==PIPE_WRITE && (flags&NONBLOCK) && (!found || !p->readers)) { file_close(file); return -6; }
	if (found) file_close(file);
	else {
		if (!(p=pipe_slot())) { file_close(file); return -23; }
		p->start=p->count=0; p->file=file;
	}
	int handle=PIPE_HANDLE+(p-pipes)*4+mode;
	reference(handle,1);
	for each(q) if (q->fifo) {
		int other=q->fd[q->fifo-1]-1;
		if (PIPE_OF(other)==p && (other&3)!=mode) q->fifo_ready=1;
	}
	return handle;
}
static long fifo_resume(void)
{
	if (!current->fifo_ready) return wait_on(current->fd[current->fifo-1]-1);
	int fd=current->fifo-1;
	current->fifo=0;
	return fd;
}
static char message[512],answer[16*PAGE];
static const char *words,*message_end;
static int garbled;
static int take(const char *src,size_t n)
{
	if (!n || n>=sizeof(message)) return -22;
	__builtin_memcpy(message,src,n);
	if (message[n-1]=='\n') n--;
	message[n]=0;
	words=message; message_end=message+n; garbled=0;
	return 0;
}
static int said(const char *verb)
{
	size_t n=__builtin_strlen(verb);
	if (__builtin_strncmp(words,verb,n) || (words[n] && words[n]!=' ')) return 0;
	words+=n+(words[n]==' ');
	return 1;
}
static int64_t figure(unsigned base)
{
	int minus=*words=='-';
	uint64_t value=0;
	words+=minus;
	const char *from=words;
	for (;*words>='0' && *words<'0'+(int)base;words++)
		if (__builtin_mul_overflow(value,base,&value) || __builtin_add_overflow(value,*words-'0',&value)) garbled=1;
	if (words==from || (*words && *words!=' ')) garbled=1;
	if (*words==' ') words++;
	return minus ? -value : value;
}
static int64_t amount(void) { return figure(10); }
static uint32_t address(void)
{
	uint8_t part[4];
	for (int i=0;i<4;i++) {
		unsigned value=0,digits=0;
		for (;*words>='0' && *words<='9' && digits<4;digits++) value=value*10+*words++-'0';
		if (!digits || value>255 || (i<3 && *words++!='.')) { garbled=1; return 0; }
		part[i]=value;
	}
	if (*words==' ') words++;
	uint32_t ip;
	__builtin_memcpy(&ip,part,4);
	return ip;
}
void facts(struct buf *b,const char *name,size_t n,const int64_t *value)
{
	if (b->n==b->cap) return;
	word(b,name);
	for (size_t i=0;i<n;i++) {
		char s[23];
		int at=22;
		uint64_t v=value[i]<0 ? -(uint64_t)value[i] : (uint64_t)value[i];
		s[at]=0;
		for (;v>>32;v/=10) s[--at]='0'+v%10;
		uint32_t low=v;
		do { s[--at]='0'+low%10; low/=10; } while (low);
		if (value[i]<0) s[--at]='-';
		s[--at]=' ';
		word(b,s+at);
	}
	word(b,"\n");
}
#define FACTS(b,name,...) facts(b,name,sizeof((int64_t[]){__VA_ARGS__})/8,(int64_t[]){__VA_ARGS__})
static int fd_path(const char *path,int *ctl)
{
	static const char prefix[]="/dev/fd/";
	int fd=0;
	*ctl=0;
	if (__builtin_strncmp(path,prefix,sizeof(prefix)-1)) return -1;
	path+=sizeof(prefix)-1;
	if (*path<'0' || *path>'9') return -1;
	while (*path>='0' && *path<='9' && fd<NFD) fd=fd*10+*path++-'0';
	*ctl=eq(path,"ctl");
	return fd>=NFD || (*path && !*ctl) ? NFD : fd;
}
static int full_path(const char *name,char path[192])
{
	static const char prefix[]="/dev/fd/";
	size_t n=0,at=sizeof(prefix)-1;
	if (!*name) return -2;
	if (!__builtin_strncmp(name,prefix,at)) {
		int fd=0,rc;
		while (name[at]>='0' && name[at]<='9' && fd<NFD) fd=fd*10+name[at++]-'0';
		if (name[at]=='/' && at>=sizeof(prefix)) {
			if ((rc=file_fdpath(slot_fd(fd),path,192))) return rc;
			n=__builtin_strlen(path);
			name+=at+1;
			while (*name=='/') name++;
			if (!*name) return 0;
			if (n>1) path[n++]='/';
		}
	} else if (*name!='/') {
		n=__builtin_strlen(current->cwd);
		__builtin_memcpy(path,current->cwd,n);
		if (n>1) path[n++]='/';
	}
	size_t len=__builtin_strlen(name)+1;
	if (n+len>192) return -36;
	__builtin_memcpy(path+n,name,len);
	return 0;
}
static int user_string(uint64_t,char *,size_t);
static int user_path(uint64_t src,char path[192])
{
	char name[208];
	int rc=user_string(src,name,sizeof(name));
	return rc ? rc==-7 ? -36 : rc : full_path(name,path);
}
static int pty_new(void);
static int open_device(int h,unsigned flags)
{
	if (h==PIPE_DEVICE) {
		struct pipe *p=(flags&3)==RW ? 0 : pipe_slot();
		if (!p) return (flags&3)==RW ? -22 : -23;
		p->start=p->count=0;
		h=PIPE_HANDLE+(p-pipes)*4+((flags&3)==WR ? PIPE_WRITE : PIPE_READ);
	} else if (h==PTY_DEVICE) {
		if ((h=pty_new())<0) return h;
	} else if (h>=TCP_DEVICE && h<=DNS_DEVICE) {
		if ((h=sockopen(h-TCP_DEVICE))<0) return h;
		h+=SOCK_HANDLE;
	}
	if (h==FB_HANDLE) {
		if (fb_refs) return -16;
		fb_device_open();
	}
	if ((h==AUDIO_HANDLE && audioopen()<0) || (h==MIC_HANDLE && micopen()<0)) return -16;
	if (h==CONS_HANDLE) h=0;
	if (h==TTY_HANDLE) {
		int i=0;
		while (i<nptys && (!ptys[i].used || ptys[i].sid!=current->sid)) i++;
		if (i==nptys) return -6;
		h=i ? PTY_HANDLE+i*2+1 : 0;
	}
	reference(h,1);
	return h;
}
static int open_peer(int fd)
{
	int h=slot_fd(fd);
	if (sock_handle(h)) {
		h=sockaccept(h-SOCK_HANDLE,current->fdstate[fd]&FD_NONBLOCK ? NONBLOCK : 0);
		if (h<0) return h;
		h+=SOCK_HANDLE;
	} else if (h>=PIPE_HANDLE && h<PTY_HANDLE && (h&3)!=(PIPE_READ|PIPE_WRITE)) h^=PIPE_READ|PIPE_WRITE;
	else if (h>=PTY_HANDLE && h<DEV_HANDLE && !(h&1)) h++;
	else return -22;
	reference(h,1);
	return h;
}
static int path_access(char *,unsigned,int,uint32_t,uint32_t);
static int close_fd(long);
static int fd_text(int,size_t);
static long open_path(char *path,uint64_t flags,uint64_t arg)
{
	int ctl,from=fd_path(path,&ctl),handle,slot,fd=0;
	unsigned mode=flags&3,need=mode==WR ? 2 : mode==RW ? 6 : 4;
	unsigned state=mode|(flags&APPEND ? FD_APPEND : 0)|(flags&NONBLOCK ? FD_NONBLOCK : 0)|(flags&CLOEXEC ? FD_CLOEXEC : 0);
	if (mode==3 || flags>=OPEN_FROM*2 || ((flags&CREATE) && arg>07777)) return -22;
	if (flags&OPEN_TEST) {
		int effective=!!(flags&OPEN_EFFECTIVE);
		if (from>=0) return slot_fd(from)<0 ? -9 : 0;
		return arg>7 ? -22 : path_access(path,arg,!!(flags&OPEN_NOFOLLOW),effective ? current->uid : current->ruid,
			effective ? current->gid : current->rgid);
	}
	if (flags&(OPEN_AT|OPEN_FROM)) {
		if ((flags&CREATE) || arg>=NFD) return flags&OPEN_AT ? -9 : -22;
		fd=arg;
	}
	if (!(flags&OPEN_AT)) while (fd<NFD && current->fd[fd]) fd++;
	if (fd==NFD) return -24;
	if (from>=0) {
		if (slot_fd(from)<0) return -9;
		if ((flags&OPEN_DIRECTORY) && (ctl || file_listing(slot_fd(from)))) return -20;
		if (ctl) {
			if ((slot=mode==WR ? 0 : fd_text(from,PAGE))<0) return slot;
			handle=file_text(answer,slot,from,mode);
		}
		else if (flags&OPEN_PEER) handle=open_peer(from);
		else {
			unsigned old=current->fdstate[from];
			if (!(flags&OPEN_SAME) && (old&3)!=RW && (old&3)!=mode) return -13;
			if (flags&OPEN_SAME) state=(old&~FD_CLOEXEC)|(state&FD_CLOEXEC);
			state|=old&FD_STALE;
			if (fd==from) return fd;
			handle=slot_fd(from);
			reference(handle,1);
		}
	} else {
		unsigned options=(flags&OPEN_NOFOLLOW ? MX_AT_NOFOLLOW : 0)|(flags&OPEN_DIRECTORY ? MX_AT_DIRECTORY : 0)|
			(flags&OPEN_LINK ? MX_AT_EMPTY : 0);
		handle=file_open_options(path,flags&(3|CREATE|TRUNC|APPEND|EXCL),arg&~current->umask,options);
		if (handle>=0 && file_fifo(handle)) handle=fifo_open(handle,flags);
		else if (handle==-2 && ((slot=pty_slot(path))>=0 || (slot=dev_of(path))>=0)) {
			int device=slot>=DEV_HANDLE;
			if (options) return flags&OPEN_DIRECTORY ? -20 : -22;
			if (!device && (flags&(CREATE|TRUNC|EXCL))) return -22;
			if (device ? dev_access(slot,need,current->uid,current->gid) : pty_access(slot,need,current->uid,current->gid)) return -13;
			if (device) handle=open_device(slot,flags);
			else { handle=PTY_HANDLE+slot*2+1; reference(handle,1); }
		}
	}
	if (handle<0) return handle;
	close_fd(fd);
	current->fd[fd]=handle+1;
	current->fdstate[fd]=state;
	if (from<0 && handle>=PIPE_HANDLE && handle<PTY_HANDLE && PIPE_OF(handle)->file && !(flags&NONBLOCK) &&
	    !((handle&PIPE_READ) ? PIPE_OF(handle)->writers : PIPE_OF(handle)->readers)) {
		current->fifo=fd+1; current->fifo_ready=0;
		return wait_on(handle);
	}
	return fd;
}
int pty_index_used(unsigned i)
{
	return i+1<(unsigned)nptys ? !!ptys[i+1].used : -1;
}
static void tty_signal(int,int,int);
static void con_poll(void);
static void pty_reference(int handle,int delta)
{
	struct pty *p=PTY_OF(handle);
	if (handle&1) p->srefs+=delta;
	else if (!(p->mrefs+=delta) && p->sid) {
		int sid=p->sid,fg=p->fg;
		p->sid=p->fg=0;
		tty_signal(sid,fg,1); tty_signal(sid,fg,18);
	}
	if (!p->mrefs && !p->srefs) {
		p->used=0;
		free_page((uintptr_t)p->in.data); free_page((uintptr_t)p->out.data);
	}
	wake(handle);
}
static struct { const char *name; int mode; uint32_t uid; } devices[]={
	[KBD_HANDLE-DEV_HANDLE]={"kbd",0600},[MOUSE_HANDLE-DEV_HANDLE]={"mouse",0400},
	[FB_HANDLE-DEV_HANDLE]={"fb",0600},[CONS_HANDLE-DEV_HANDLE]={"cons",0622},
	[NULL_HANDLE-DEV_HANDLE]={"null",0666},[ZERO_HANDLE-DEV_HANDLE]={"zero",0666},
	[STORE_HANDLE-DEV_HANDLE]={"storectl",0222},
	[PIPE_DEVICE-DEV_HANDLE]={"pipe",0666},[PTY_DEVICE-DEV_HANDLE]={"pty",0666},[TCP_DEVICE-DEV_HANDLE]={"tcp",0666},
	[UDP_DEVICE-DEV_HANDLE]={"udp",0666},[DNS_DEVICE-DEV_HANDLE]={"dns",0666},[SERIAL_HANDLE-DEV_HANDLE]={"serial",0600},
	[VGA_HANDLE-DEV_HANDLE]={"vga",0200},[TTY_HANDLE-DEV_HANDLE]={"tty",0666},
	[RANDOM_HANDLE-DEV_HANDLE]={"random",0666},[URANDOM_HANDLE-DEV_HANDLE]={"urandom",0666},
	[AUDIO_HANDLE-DEV_HANDLE]={"audio",0666},[MIC_HANDLE-DEV_HANDLE]={"mic",0400},[LOST_HANDLE-DEV_HANDLE]={"",0},
};
#define DEVICES (sizeof(devices)/sizeof(*devices))
static int dev_present(unsigned h)
{
	return h!=LOST_HANDLE && (h!=SERIAL_HANDLE || serial) && (h!=AUDIO_HANDLE || hasaudio) && (h!=MIC_HANDLE || hasmic);
}
const char *dev_name(uint64_t *i)
{
	while (*i<DEVICES && !dev_present(DEV_HANDLE+*i)) ++*i;
	return *i<DEVICES ? devices[*i].name : *i==DEVICES ? "pts" : 0;
}
static int dev_of(const char *path)
{
	if (__builtin_strncmp(path,"/dev/",5)) return -1;
	for (unsigned h=DEV_HANDLE;h<DEV_HANDLE+DEVICES;h++) {
		int everywhere=h>=PIPE_DEVICE || h==STORE_HANDLE || h==URANDOM_HANDLE;
		if (dev_present(h) && (current->root==1 || everywhere) && eq(path+5,devices[h-DEV_HANDLE].name)) return h;
	}
	return -1;
}
static int dev_handle(int h)
{
	return h>=DEV_HANDLE && h<SOCK_HANDLE;
}
static void dev_status(int h,struct mxstatx *x)
{
	x->st=(struct stat){.type=h==CONS_HANDLE ? PTY : DEV,.mode=devices[h-DEV_HANDLE].mode,.links=1,.ino=VIRTUAL|h};
	x->uid=devices[h-DEV_HANDLE].uid;
}
static int dev_access(int h,unsigned need,uint32_t uid,uint32_t gid)
{
	return file_mode_access(devices[h-DEV_HANDLE].mode,devices[h-DEV_HANDLE].uid,0,need,uid,gid);
}
static long dev_read(int h,char *buf,size_t len)
{
	size_t done=0;
	switch (h) {
	case KBD_HANDLE:
		for (int c;done<len && (c=kbd_get())>=0;) buf[done++]=c;
		return done || !len ? (long)done : RETRY_IO;
	case MOUSE_HANDLE: return mouseread(buf,len);
	case FB_HANDLE: return fb_device_read(buf,len);
	case MIC_HANDLE: return micread((uchar *)buf,len,0);
	case NULL_HANDLE: return 0;
	case ZERO_HANDLE: __builtin_memset(buf,0,len); return len;
	case RANDOM_HANDLE: case URANDOM_HANDLE:
		if (!random_ready()) return RETRY_IO;
		if (len>65536) len=65536;
		random_fill(buf,len);
		return len;
	case LOST_HANDLE: return -5;
	default: return -9;
	}
}
static long dev_write(int h,const char *buf,size_t len,int nowait)
{
	switch (h) {
	case KBD_HANDLE:
		if (len!=1 || *buf<'0' || *buf>'2') return -22;
		kbdraw(*buf-'0'); return 1;
	case FB_HANDLE: return fb_device_write(buf,len);
	case SERIAL_HANDLE: for (size_t i=0;i<len;i++) serial_out(buf[i]); return len;
	case VGA_HANDLE: if (graphics) return -1; for (size_t i=0;i<len;i++) framebuffer_put(buf[i]); return len;
	case AUDIO_HANDLE: return audiowrite((const uchar *)buf,len,nowait);
	case NULL_HANDLE: case ZERO_HANDLE: return len;
	case RANDOM_HANDLE: case URANDOM_HANDLE: random_mix(buf,len>4096 ? 4096 : len); return len;
	case LOST_HANDLE: return -5;
	default: return -9;
	}
}
static void reference(int handle,int delta)
{
	if (sock_handle(handle)) {
		int slot=handle-SOCK_HANDLE;
		if (!(sock_refs[slot]+=delta)) { sockclose(slot); netif_poll_all(); }
		return;
	}
	if (handle>=DEV_HANDLE) {
		if (handle==KBD_HANDLE && !(kbd_refs+=delta)) kbdraw(0);
		if (handle==AUDIO_HANDLE && !(audio_refs+=delta)) audioclose();
		if (handle==MIC_HANDLE && !(mic_refs+=delta)) micclose();
		if (handle==FB_HANDLE) {
			if (delta>0) fb_refs+=delta;
			else {
				fb_refs+=delta;
				if (fb_refs<=0) { fb_refs=0; fb_device_close(); }
			}
		}
		return;
	}
	if (handle>=PTY_HANDLE) pty_reference(handle,delta);
	else if (handle>=PIPE_HANDLE) {
		struct pipe *p=PIPE_OF(handle);
		if (handle&PIPE_WRITE) p->writers+=delta;
		if (handle&PIPE_READ) p->readers+=delta;
		if (!p->readers && !p->writers) {
			for (int i=0;i<PIPE_PAGES;i++) if (p->page[i]) { free_page((uintptr_t)p->page[i]); p->page[i]=0; }
			if (p->file) { file_close(p->file); p->file=0; }
		}
		wake(handle);
	} else if (handle>=3) {
		if (delta==1) file_retain(handle);
		else file_close(handle);
	}
}
static int pty_slot(const char *path)
{
	static const char prefix[]="/dev/pts/";
	if (current->root!=1 || __builtin_strncmp(path,prefix,sizeof(prefix)-1)) return -2;
	const char *s=path+sizeof(prefix)-1;
	int i=0;
	if (!*s || (*s=='0' && s[1])) return -2;
	for (;*s;s++) {
		if (*s<'0' || *s>'9' || i>=NPTY) return -2;
		i=i*10+*s-'0';
	}
	return ++i<nptys && ptys[i].used && ptys[i].mrefs ? i : -2;
}
unsigned decimal(char *out,unsigned value)
{
	struct buf b={out,0,11};
	num(&b,value);
	out[b.n]=0;
	return b.n;
}
static int pty_access(int slot,unsigned need,uint32_t uid,uint32_t gid)
{
	return file_mode_access(ptys[slot].mode,ptys[slot].uid,ptys[slot].gid,need,uid,gid);
}
static void ring_put(struct ring *r,int c)
{
	r->data[(r->head+r->count++)%PTY_SIZE]=c;
}
static unsigned pty_width(struct pty *p,int c)
{
	return c=='\n' && (p->term.oflag&(MX_OPOST|MX_ONLCR))==(MX_OPOST|MX_ONLCR) ? 2 : 1;
}
static void pty_emit(struct pty *p,int c)
{
	if (p==console) serial_byte(c); else ring_put(&p->out,c);
}
static void pty_output(struct pty *p,int c)
{
	if (pty_width(p,c)==2) pty_emit(p,'\r');
	pty_emit(p,c);
}
static int tty_key(const struct mxtermios *t,int i,int c)
{
	return t->cc[i] && c==t->cc[i];
}
static int tty_break(const struct mxtermios *t,int c)
{
	if (!(t->lflag&TSIG)) return 0;
	return tty_key(t,0,c) ? 2 : tty_key(t,1,c) ? 3 : tty_key(t,7,c) ? 20 : 0;
}
static int sig_blocked(int sig)
{
	return current->sigaction[sig].handler==1 || (current->sigmask&SIGBIT(sig));
}
static int pty_background(struct pty *p,int sig)
{
	if (p==console && !(p->term.lflag&TSIG)) return 0;
	if (p==console && (current->sid!=1 || current==tasks)) return sig==22 || current->pgid==p->fg ? 0 : -5;
	if (!p->sid || current->sid!=p->sid || current->pgid==p->fg) return 0;
	if (sig_blocked(sig)) return sig==22 ? 0 : -5;
	tty_signal(p->sid,current->pgid,sig);
	return -4;
}
static void pty_flush(struct pty *p)
{
	p->in.count=p->ready=p->eof=0;
}
static long pty_input(struct pty *p,const uint8_t *buf,size_t len)
{
	const struct mxtermios *t=&p->term;
	unsigned canon=t->lflag&TCANON,echo=t->lflag&TECHO,room;
	size_t i=0;
	for (;i<len;i++) {
		int c=buf[i],sig=tty_break(t,c);
		if (sig) {
			if (!(t->lflag&MX_NOFLSH)) { pty_flush(p); p->out.count=0; }
			if (echo) { pty_emit(p,'^'); pty_emit(p,c^64); }
			tty_signal(p->sid,p->fg,sig);
			continue;
		}
		if (canon && p->eof) break;
		if (t->iflag&MX_VTKEY) {
			static const char keys[][4]={"A","B","D","C","H","F","5~","6~","3~","2~"};
			if (c>=KEY_UP && c<=KEY_INS && !p->tail) {
				if (PTY_SIZE-p->in.count<4) break;
				ring_put(&p->in,27); ring_put(&p->in,'[');
				for (const char *k=keys[c-KEY_UP];*k;k++) ring_put(&p->in,*k);
				continue;
			}
			if (c=='\n' && !(t->iflag&MX_ICRNL)) c='\r';
			p->tail=c>=0xf0 ? 3 : c>=0xe0 ? 2 : c>=0xc0 ? 1 : p->tail && c>=128 ? p->tail-1 : 0;
		}
		if (c=='\r' && (t->iflag&MX_IGNCR)) continue;
		if (c=='\r' && (t->iflag&MX_ICRNL)) c='\n';
		else if (c=='\n' && (t->iflag&MX_INLCR)) c='\r';
		room=PTY_SIZE-p->out.count;
		if (canon && tty_key(t,2,c)) {
			if (p->in.count<=p->ready) continue;
			if (echo && room<3) break;
			p->in.count--;
			if (echo) { pty_emit(p,8); pty_emit(p,' '); pty_emit(p,8); }
			continue;
		}
		if (canon && tty_key(t,3,c)) {
			if (p->in.count<=p->ready) continue;
			if (echo && room<pty_width(p,'\n')) break;
			p->in.count=p->ready;
			if (echo) pty_output(p,'\n');
			continue;
		}
		if (canon && tty_key(t,4,c)) {
			if (p->in.count>p->ready) p->ready=p->in.count;
			else p->eof=1;
			continue;
		}
		int show=echo || (canon && (t->lflag&MX_ECHONL) && c=='\n');
		if (show && room<pty_width(p,c)) break;
		if (canon && p->in.count==PTY_SIZE-1 && c!='\n') continue;
		if (p->in.count==PTY_SIZE) break;
		ring_put(&p->in,c);
		if (show) pty_output(p,c);
		if (canon && c=='\n') p->ready=p->in.count;
	}
	if (!i) return wait_on(PTY_HANDLE_OF(p));
	wake(PTY_HANDLE_OF(p));
	return i;
}
static int pty_ready(struct pty *p,int handle,size_t len,int nowait)
{
	unsigned count=p->in.count,min=p->term.cc[5],time=p->term.cc[6];
	if (min>len) min=len;
	if (nowait || (count>=min && (min || count || !time)) || !time || (min && !count)) {
		current->tty_active=0;
		return nowait ? count : count>=min && (min || count || !time);
	}
	if (!current->tty_active || current->tty_handle!=handle || (min && current->tty_count!=count)) {
		current->tty_active=1; current->tty_handle=handle; current->tty_count=count;
		current->tty_until=uptime+time*10;
	}
	if ((int32_t)(uptime-current->tty_until)<0) return 0;
	current->tty_active=0;
	return 1;
}
static long pty_io(int handle,uint8_t *buf,size_t len,int write,int nowait)
{
	struct pty *p=PTY_OF(handle);
	int master=!(handle&1),canon=!master && (p->term.lflag&TCANON);
	int peer=master ? p->srefs : p->mrefs,rc=0;
	if (!len) return 0;
	if (write && !peer) return -5;
	if (!master && write && (p->term.lflag&TTOSTOP)) rc=pty_background(p,22);
	else if (!master && !write) rc=pty_background(p,21);
	if (rc) return rc;
	if (write && master) return pty_input(p,buf,len);
	if (write) {
		size_t i=0;
		while (i<len && pty_width(p,buf[i])<=PTY_SIZE-p->out.count) pty_output(p,buf[i++]);
		if (!i) return wait_on(handle);
		wake(handle);
		return i;
	}
	struct ring *r=master ? &p->out : &p->in;
	if (!master && !canon && peer) {
		if (!pty_ready(p,handle,len,nowait)) return wait_on(handle);
		if (!r->count) return 0;
	}
	if (canon && p->eof && !p->ready) { p->eof=0; wake(handle); return 0; }
	unsigned avail=canon && peer ? p->ready : r->count;
	if (!avail) return peer ? wait_on(handle) : master ? -5 : 0;
	if (len>avail) len=avail;
	for (size_t i=0;i<len;i++) if ((buf[i]=r->data[(r->head+i)%PTY_SIZE])=='\n' && canon && peer) len=i+1;
	r->head=(r->head+len)%PTY_SIZE; r->count-=len;
	if (canon) p->ready-=p->ready>len ? len : p->ready;
	wake(handle);
	return len;
}
static int pty_events(int handle,int events,int nowait)
{
	struct pty *p=PTY_OF(handle);
	int master=!(handle&1),canon=p->term.lflag&TCANON,out=0;
	int peer=master ? p->srefs : p->mrefs,busy=p->ready || p->eof;
	int readable=master ? p->out.count : p->in.count,writable=(master ? p->in.count : p->out.count)<PTY_SIZE;
	if (!master && canon && peer) readable=busy;
	else if (!master && peer && !nowait && !p->term.cc[6] && p->term.cc[5]>1) readable=p->in.count>=p->term.cc[5];
	if (master && ((canon && p->eof) || ((p->term.lflag&TECHO) && p->out.count==PTY_SIZE))) writable=0;
	if (!peer) out|=MPOLLHUP;
	if ((events&MPOLLIN) && readable) out|=MPOLLIN;
	if ((events&MPOLLOUT) && peer && writable) out|=MPOLLOUT;
	return out;
}
static int foreground(int sid,uint64_t group,int *fg)
{
	for each(p) if (task_live(p) && p->sid==sid && (uint64_t)p->pgid==group) {
		*fg=group; wakeio(); return 0;
	}
	return -22;
}
static long pty_control(int handle)
{
	struct pty *p=PTY_OF(handle);
	int master=!(handle&1),bg=0;
	if (said("pgrp")) {
		uint64_t group=amount();
		if (garbled) return -22;
		if (!p->sid || p->sid!=current->sid) return -25;
		if (!master) bg=pty_background(p,22);
		return bg ? bg : foreground(p->sid,group,&p->fg);
	}
	if (said("term")) {
		struct mxtermios t={0};
		uint64_t when=amount();
		t.iflag=amount(); t.oflag=amount(); t.cflag=amount(); t.lflag=amount();
		for (int i=0;i<8;i++) t.cc[i]=amount();
		t.ispeed=amount(); t.ospeed=amount();
		if (p==console && current->sid!=1) return -25;
		if (garbled || when>2 || (t.iflag&~15u) || (t.oflag&~3u) || t.cflag || (t.lflag&~63u) ||
		    t.ispeed!=115200 || t.ospeed!=115200) return -22;
		if (!master && (bg=pty_background(p,22))) return bg;
		if (when && p->out.count && p->mrefs) return wait_on(handle);
		if (when==2) { con_poll(); pty_flush(p); }
		else if ((p->term.lflag^t.lflag)&TCANON) { p->ready=p->in.count; p->eof=0; }
		p->term=t;
		for each(q) if (q->tty_active && PTY_OF(q->tty_handle)==p) q->tty_active=0;
		wakeio();
		return 0;
	}
	if (said("size")) {
		struct mxwinsize next={0};
		next.rows=amount(); next.cols=amount(); next.xpixels=amount(); next.ypixels=amount();
		if (garbled || p==console) return -22;
		if (!__builtin_memcmp(&next,&p->win,sizeof(next))) return 0;
		p->win=next;
		tty_signal(p->sid,p->fg,MX_SIGWINCH);
		return 0;
	}
	if (said("control")) {
		if (p==console || master || !p->mrefs || current->pid!=current->sid || current->sid==1) return -13;
		if (p->sid && p->sid!=current->sid) return -13;
		for (int i=1;i<nptys;i++) if (ptys+i!=p && ptys[i].used && ptys[i].sid==current->sid) return -13;
		p->sid=current->sid; p->fg=current->pgid;
		return 0;
	}
	if (said("drain")) {
		if (!master && (bg=pty_background(p,22))) return bg;
		return p->out.count && p->mrefs ? wait_on(handle) : 0;
	}
	if (said("flush")) {
		uint64_t queue=amount();
		if (garbled || queue>2) return -22;
		if (!master && (bg=pty_background(p,22))) return bg;
		if (queue!=1) pty_flush(p);
		if (queue) p->out.count=0;
		wakeio();
		return 0;
	}
	return -22;
}
static void pty_text(struct buf *b,int handle)
{
	struct pty *p=PTY_OF(handle);
	const struct mxtermios *t=&p->term;
	int master=!(handle&1);
	if (p==console) {
		framebuffer_size(&p->win.rows,&p->win.cols);
		word(b,"name /dev/cons\n");
	} else if (!master) { word(b,"name /dev/pts/"); num(b,p-ptys-1); word(b,"\n"); }
	FACTS(b,"term",t->iflag,t->oflag,t->cflag,t->lflag,t->cc[0],t->cc[1],t->cc[2],t->cc[3],
		t->cc[4],t->cc[5],t->cc[6],t->cc[7],t->ispeed,t->ospeed);
	FACTS(b,"size",p->win.rows,p->win.cols,p->win.xpixels,p->win.ypixels);
	FACTS(b,"pgrp",p->sid && (master || p->sid==current->sid) ? p->fg : -1);
}
static int pty_new(void)
{
	int slot=1;
	while (slot<nptys && ptys[slot].used) slot++;
	if (slot==nptys && (nptys>=NPTY/2 || grow_table(&ptys,&nptys,sizeof(*ptys)))) return -24;
	struct pty *p=ptys+slot;
	__builtin_memset(p,0,sizeof(*p));
	if (!(p->in.data=(uint8_t *)alloc_table())) return -12;
	if (!(p->out.data=(uint8_t *)alloc_table())) { free_page((uintptr_t)p->in.data); return -12; }
	p->used=1; p->uid=current->uid; p->gid=current->gid; p->mode=0620;
	p->term=cooked;
	p->term.oflag=MX_OPOST|MX_ONLCR;
	p->win.rows=25; p->win.cols=80;
	return PTY_HANDLE+slot*2;
}
static void pty_status(int slot,struct mxstatx *x)
{
	x->st=(struct stat){.type=PTY,.mode=ptys[slot].mode,.links=1,.ino=VIRTUAL|(PTY_HANDLE+slot*2)};
	x->uid=ptys[slot].uid; x->gid=ptys[slot].gid;
}
static int handle_status(int h,struct mxstatx *x,struct mxtime *times)
{
	int file=h>=PIPE_HANDLE && h<PTY_HANDLE ? PIPE_OF(h)->file : h>=3 && h<PIPE_HANDLE ? h : 0;
	if (h<0) return -9;
	if (file) return file_statx(file,x,times);
	__builtin_memset(x,0,sizeof(*x));
	if (times) __builtin_memset(times,0,3*sizeof(*times));
	if (h<3) dev_status(CONS_HANDLE,x);
	else if (h<PTY_HANDLE) x->st=(struct stat){.type=FIFO,.mode=0600,.size=PIPE_OF(h)->count,.links=1,.ino=VIRTUAL|(PIPE_HANDLE+(PIPE_OF(h)-pipes)*4)};
	else if (h<DEV_HANDLE) pty_status((h-PTY_HANDLE)/2,x);
	else if (h<SOCK_HANDLE) dev_status(h,x);
	else x->st=(struct stat){.type=SOCK,.mode=0600,.links=1,.ino=VIRTUAL|h};
	return 0;
}
static int path_status(char *path,struct mxstatx *x,struct mxtime *times,int nofollow)
{
	int slot,rc=file_statx_path(path,x,times,nofollow);
	if (rc!=-2) return rc;
	__builtin_memset(x,0,sizeof(*x));
	if (times) __builtin_memset(times,0,3*sizeof(*times));
	if ((slot=pty_slot(path))>=0) pty_status(slot,x);
	else if ((slot=dev_of(path))>=0) dev_status(slot,x);
	else return -2;
	return 0;
}
static int path_access(char *path,unsigned need,int nofollow,uint32_t uid,uint32_t gid)
{
	int slot,rc=file_access_path(path,need,nofollow,uid,gid);
	if (rc!=-2) return rc;
	if ((slot=pty_slot(path))>=0) return pty_access(slot,need,uid,gid);
	if ((slot=dev_of(path))>=0) return dev_access(slot,need,uid,gid);
	return -2;
}
static long pipe_io(int handle,uint8_t *buf,size_t len,int write)
{
	if (!(handle&(write ? PIPE_WRITE : PIPE_READ))) return -9;
	struct pipe *p=PIPE_OF(handle);
	if (!len) return 0;
	if (write && !p->readers) { sig_queue(current,13); return -32; }
	size_t least=current->retrying ? PIPE_SIZE/2 : PAGE;
	if (least>len) least=len;
	if (write ? PIPE_SIZE-p->count<least : !p->count) {
		if (!write && !p->writers) return 0;
		wait_on(handle);
		if (write) waits|=EVERY_TICK;
		return RETRY_IO;
	}
	size_t avail=write ? PIPE_SIZE-p->count : p->count;
	if (len>avail) len=avail;
	for (size_t done=0,n;done<len;done+=n) {
		size_t at=(p->start+(write ? p->count : 0))%PIPE_SIZE;
		uint8_t **page=p->page+at/PAGE;
		if (write && !*page && !(*page=(uint8_t *)alloc_table())) {
			if (!done) return -12;
			len=done;
			break;
		}
		n=PAGE-at%PAGE;
		if (n>len-done) n=len-done;
		if (write) { __builtin_memcpy(*page+at%PAGE,buf+done,n); p->count+=n; }
		else { __builtin_memcpy(buf+done,*page+at%PAGE,n); p->start=(p->start+n)%PIPE_SIZE; p->count-=n; }
	}
	if (!p->count) p->start=0;
	size_t space=PIPE_SIZE-p->count;
	if (write ? p->count==len : space-len<PAGE || (space-len<PIPE_SIZE/2 && space>=PIPE_SIZE/2)) wake(handle);
	return len;
}
static int close_fd(long fd)
{
	int handle=slot_fd(fd);
	if (handle<0) return -9;
	file_unrecord(handle,current->pid);
	current->fd[fd]=0;
	current->fdstate[fd]=0;
	reference(handle,-1);
	return 0;
}
static void fp_save(unsigned char *);
static void retire(int,int);
static void restore_fp(unsigned char *p)
{
	if (xsave) asm volatile("xrstor64 (%0)"::"r"(p),"a"(3),"d"(0):"memory");
	else asm volatile("fxrstor64 (%0)"::"r"(p):"memory");
}
static void notify_parent(struct task *p)
{
	for each(q) {
		if (q==p || !task_live(q) || q->pid!=p->parent) continue;
		if (q->state==WAITING) ready(q);
		sig_queue(q,17);
	}
}
static void suspend(struct task *p,int sig)
{
	if (p==tasks || p->state==SUSPENDED) return;
	if (p->cpu && p!=current) { p->sigpending|=SIGBIT(sig); return; }
	p->resume=p->state==SLEEPING || p->state==PARKED ? p->state : RUNNABLE;
	p->state=SUSPENDED; p->jobevent=(sig<<8)|127;
	notify_parent(p);
}
static void sig_queue(struct task *p,int sig)
{
	thaw(p);
	uint64_t handler=p->sigaction[sig].handler;
	if (sig==18) {
		p->sigpending&=~STOP_SIGNALS;
		if (p->state==SUSPENDED) {
			if (p->resume==RUNNABLE) ready(p); else p->state=p->resume;
			p->jobevent=0xffff;
			notify_parent(p);
		}
		if (!handler) return;
	}
	if (STOP_SIGNALS&SIGBIT(sig)) p->sigpending&=~SIGBIT(18);
	if (sig==19) { suspend(p,sig); return; }
	if (handler==1 || (!handler && (sig==17 || sig==MX_SIGWINCH || p==tasks))) return;
	p->sigpending|=SIGBIT(sig);
	if (sig==9 || (!(p->sigmask&SIGBIT(sig)) &&
	    (p->state==SLEEPING || p->state==IO_WAIT || p->state==WAITING))) ready(p);
}
static void tty_signal(int sid,int pgid,int sig)
{
	if (sid<=0 || pgid<=0) return;
	for each(p) if (p!=tasks && task_live(p) && p->sid==sid && p->pgid==pgid) sig_queue(p,sig);
}
static void fifo_abort(void)
{
	if (!current->fifo) return;
	int fd=current->fifo-1;
	current->fifo=0;
	close_fd(fd);
}
static int sig_deliver(void)
{
	if (!current || current->state!=RUNNABLE) return 0;
	if (current->freezing) {
		current->freezing=0; current->thawed=RUNNABLE; current->state=FROZEN;
		wakeio();
		return 1;
	}
	if (current->sigpending&SIGBIT(9)) { retire(128+9,9); return 1; }
	if (current->held==1) return 0;
	for (int sig=1;sig<32 && (current->sigpending&~current->sigmask);sig++) {
		uint32_t bit=SIGBIT(sig);
		if (!(current->sigpending&bit) || (current->sigmask&bit)) continue;
		struct sigact a=current->sigaction[sig];
		if (a.handler==1 || (!a.handler && (sig==17||sig==18||sig==MX_SIGWINCH))) {
			current->sigpending&=~bit; continue;
		}
		if (!a.handler) {
			current->sigpending&=~bit;
			if (current==tasks) continue;
			if (STOP_SIGNALS&bit) suspend(current,sig);
			else retire(128+sig,sig);
			return 1;
		}
		while (current->sigdepth && current->frame.sp>=current->sigctx[current->sigdepth-1].frame.sp) current->sigdepth--;
		if (current->sigdepth==4) continue;
		if (current->sleeping) {
			current->frame.ax=-4;
			current->sleeping=0;
		}
		if (current->retrying) {
			long op=current->frame.ax;
			int restart=(a.flags&1) &&
				(op==CALL_READ || op==CALL_WRITE || op==CALL_WAIT);
			if (!restart) {
				fifo_abort();
				current->frame.ip+=2;
				current->frame.ax=-4;
				current->poll_active=0;
			}
			current->retrying=0;
		}
		uint64_t sp=current->frame.sp;
		if (sp<STACK+256 || sp>TOP) { retire(139,11); return 1; }
		sp=((sp-128)&~15ULL)-8;
		if (!accessible(sp,8,1)) { retire(139,11); return 1; }
		*(uint64_t *)sp=a.restorer;
		struct sigctx *c=current->sigctx+current->sigdepth++;
		c->frame=current->frame;
		c->mask=current->held ? current->heldmask : current->sigmask;
		current->held=0;
		fp_save(c->fp);
		current->sigpending&=~bit;
		current->sigmask|=a.mask;
		if (!(a.flags&2)) current->sigmask|=bit;
		if (a.flags&4) current->sigaction[sig]=(struct sigact){0};
		current->frame.ip=a.handler;
		current->frame.sp=sp;
		current->frame.di=(uint64_t)sig;
		current->frame.flags&=~0x500ULL;
		return 0;
	}
	if (current->sleeping && current->state==RUNNABLE) {
		if (clock_ns()>=current->wake) {
			current->sleeping=0;
			current->frame.ax=0;
		} else {
			current->state=SLEEPING;
			return 1;
		}
	}
	return 0;
}
static void sig_unhold(void)
{
	if (current->held) current->sigmask=current->heldmask;
	current->held=0;
}
static int resumed;
static long sig_return(void)
{
	if (!current->sigdepth) return -22;
	struct sigctx *c=current->sigctx+--current->sigdepth;
	current->frame=c->frame;
	current->sigmask=c->mask;
	restore_fp(c->fp);
	resumed=1;
	return 0;
}
static int sig_send(int pid,int sig)
{
	if (sig<0 || sig>=32) return -22;
	int found=0,self=0,denied=0;
	for each(p) {
		if (!task_live(p)) continue;
		if (pid>0 && p->pid!=pid) continue;
		if (!pid && p->pgid!=current->pgid) continue;
		if (pid<-1 && p->pgid!=-(int64_t)pid) continue;
		if (pid==-1 && (p==current || p==tasks)) continue;
		if (sig && p==tasks && p->sigaction[sig].handler<2) { denied=1; continue; }
		if (current->uid && current->uid!=p->ruid && current->uid!=p->suid &&
		    current->ruid!=p->ruid && current->ruid!=p->suid && !(sig==18 && current->sid==p->sid)) {
			denied=1; continue;
		}
		found=1;
		if (p==current) self=sig;
		else if (sig) sig_queue(p,sig);
	}
	if (self) sig_queue(current,self);
	return found ? 0 : denied ? -1 : -3;
}
static long set_group(uint64_t pid,uint64_t group)
{
	struct task *p=tasks;
	while (p && (!task_live(p) || (uint64_t)p->pid!=(pid ? pid : (uint64_t)current->pid))) p=p->next;
	if (!p) return -3;
	if (group>0x7fffffff) return -22;
	if (p!=current && p->parent!=current->pid) return -3;
	if (p!=current && p->didexec) return -13;
	if (p->sid==p->pid || p->sid!=current->sid) return -1;
	if (!group || group==(uint64_t)p->pid) { p->pgid=p->pid; return 0; }
	return foreground(p->sid,group,&p->pgid) ? -1 : 0;
}
static int quantum(int nice)
{
	return 1+(19-nice)/8;
}
static int priority_match(struct task *p,uint64_t which,uint64_t who)
{
	if (!task_live(p)) return 0;
	if (which==0) return (uint64_t)p->pid==(who ? who : (uint64_t)current->pid);
	if (which==1) return (uint64_t)p->pgid==(who ? who : (uint64_t)current->pgid);
	return p->ruid==(who ? who : current->ruid);
}
static int set_priority(uint64_t which,uint64_t who,int64_t value)
{
	if (which>2 || who>0x7fffffff) return -22;
	if (value<-20) value=-20;
	if (value>19) value=19;
	int found=0;
	for each(p) {
		if (!priority_match(p,which,who)) continue;
		found=1;
		if (current->uid) {
			if (current->uid!=p->ruid && current->uid!=p->uid) return -1;
			if (value<p->nice) return -13;
		}
	}
	if (!found) return -3;
	for each(p) if (priority_match(p,which,who)) {
		p->nice=value;
		if (p->quantum>quantum(value)) p->quantum=quantum(value);
	}
	return 0;
}
static unsigned char conq[512];
static unsigned csr, csw;
static void con_push(unsigned char c)
{
	if (csw - csr < sizeof(conq))
		conq[csw++ % sizeof(conq)] = c;
}
static void con_poll(void)
{
	int kb;
	while ((kb = kbd_get()) >= 0)
		con_push((unsigned char)kb);
	static int last_cr;
	for (int i = 0; serial && i < 64 && csw - csr < sizeof(conq); i++) {
		unsigned char st, byte;
		asm volatile("inb %w1,%0" : "=a"(st) : "Nd"(0x3fd));
		if (!(st & 1))
			break;
		asm volatile("inb %w1,%0" : "=a"(byte) : "Nd"(0x3f8));
		if (byte == '\r') {
			last_cr = 1;
			con_push('\n');
		} else if (byte == '\n' && last_cr) {
			last_cr = 0;
			continue;
		} else {
			last_cr = 0;
			con_push(byte);
		}
	}
	while (csr!=csw && pty_input(console,conq+csr%sizeof(conq),1)==1) csr++;
}
static void terminate_task(struct task *p, int status)
{
	p->forced_exit = status;
	ready(p);
}
static int settings(struct task *p,char *out,size_t cap)
{
	struct buf buf={out,0,cap-1},*b=&buf;
	int32_t left=p->alarm_at-uptime;
	int64_t groups[NGROUPS];
	char mask[]="umask 0000\n";
	for (unsigned i=0;i<p->ngroups;i++) groups[i]=p->groups[i];
	for (int i=0;i<3;i++) mask[9-i]+=p->umask>>(3*i)&7;
	FACTS(b,"pid",p->pid,p->parent,p->pgid,p->sid);
	uint64_t ns=clock_ns(),part=ns%TICK;
	if (epoch_valid) FACTS(b,"now",uptime+p->age,part,epoch+uptime/100,ns%(100*TICK));
	else FACTS(b,"now",uptime+p->age,part);
	FACTS(b,"uid",p->uid,p->ruid,p->suid);
	FACTS(b,"gid",p->gid,p->rgid,p->sgid);
	FACTS(b,"break",p->end);
	FACTS(b,"nice",p->nice);
	word(b,mask);
	FACTS(b,"mask",p->sigmask);
	FACTS(b,"pending",p->sigpending);
	FACTS(b,"alarm",p->alarm_active ? left>0 ? left : 1 : 0,p->alarm_active ? p->alarm_every : 0);
	FACTS(b,"ticks",p->cpu_ticks,p->child_ticks);
	if (b->n==b->cap) return b->n;
	facts(b,"groups",p->ngroups,groups);
	word(b,"host "); word(b,hostname); word(b,"\n");
	for (int i=1;i<32;i++) if (p->sigaction[i].handler) {
		struct sigact *a=p->sigaction+i;
		FACTS(b,"signal",i,a->handler,a->mask,a->flags,a->restorer);
	}
	word(b,"cd "); word(b,p->cwd); word(b,"\n");
	out[b->n]=0;
	return b->n;
}
static int own_id(uint32_t id,uint32_t real,uint32_t saved)
{
	return !current->uid || id==real || id==saved;
}
static long identity(int group,int effective,uint64_t id)
{
	uint32_t *now=group ? &current->gid : &current->uid,*real=group ? &current->rgid : &current->ruid;
	uint32_t *old=group ? &current->sgid : &current->suid;
	if (garbled || id>65535) return -22;
	if (!own_id(id,*real,*old)) return -1;
	if (!current->uid && !effective) *real=*old=id;
	*now=id;
	if (!group) current->guarded=1;
	return 0;
}
static long set_groups(void)
{
	uint32_t ids[NGROUPS],n=0;
	if (current->uid || current==tasks) return -1;
	while (*words && !garbled) {
		uint64_t id=amount();
		if (n==NGROUPS || id>65535) return -22;
		ids[n++]=id;
	}
	if (garbled) return -22;
	__builtin_memcpy(current->groups,ids,n*4);
	current->ngroups=n;
	return 0;
}
static long set_directory(int root)
{
	char path[192];
	struct mxstatx x;
	int rc=full_path(words,path);
	if (root && current->uid) return -1;
	if (rc || (rc=path_status(path,&x,0,0))) return rc;
	if (x.st.type!=DIR) return -20;
	if ((rc=file_access_path(path,1,0,current->uid,current->gid))) return rc;
	if (root) {
		if (!(rc=file_resolve(path))) return -22;
		if (rc<0) return rc;
		current->root=rc; path[1]=0;
	}
	__builtin_strcpy(current->cwd,path);
	return 0;
}
static long end_job(int pid)
{
	for each(leader) {
		if (!task_live(leader) || leader->parent!=current->pid || leader->pid!=pid) continue;
		for each(p) if (p!=leader && p!=current && task_live(p) && p->session==pid) terminate_task(p,143);
		terminate_task(leader,143);
		return 0;
	}
	return -3;
}
static long task_message(struct task *p)
{
	if (said("kill")) {
		int64_t sig=amount(),pid=*words ? amount() : p->pid;
		return garbled || pid!=(int)pid || sig!=(int)sig ? -22 : sig_send(pid,sig);
	}
	if (said("nice")) {
		int64_t value=amount(),which=*words ? amount() : 0,who=*words ? amount() : p->pid;
		return garbled ? -22 : set_priority(which,who,value);
	}
	if (said("pgid")) {
		int64_t group=amount(),pid=*words ? amount() : p->pid;
		return garbled ? -22 : set_group(pid,group);
	}
	if (p!=current) return -1;
	if (said("mask") || said("hold")) {
		int hold=message[0]=='h';
		uint32_t next=amount();
		if (garbled) return -22;
		if (hold) { current->heldmask=current->sigmask; current->held=1; }
		current->sigmask=next&~(SIGBIT(9)|SIGBIT(19));
		return 0;
	}
	if (said("signal")) {
		uint64_t sig=amount();
		struct sigact next={0};
		next.handler=amount(); next.mask=(uint32_t)amount()&~(SIGBIT(9)|SIGBIT(19));
		next.flags=amount(); next.restorer=amount();
		if (garbled || !sig || sig>=32 || sig==9 || sig==19 || (next.flags&~7u)) return -22;
		if (next.handler>1 && (!accessible(next.handler,1,0) || !accessible(next.restorer,1,0))) return -14;
		current->sigaction[sig]=next;
		return 0;
	}
	if (said("return")) return sig_return();
	if (said("break")) { uint64_t end=amount(); return garbled ? -22 : heap_grow(end-brk); }
	if (said("cd")) return set_directory(0);
	if (said("root")) return set_directory(1);
	if (said("umask")) {
		uint64_t mask=figure(8);
		if (garbled) return -22;
		current->umask=mask&0777;
		return 0;
	}
	if (said("alarm")) {
		uint64_t first=amount(),every=amount();
		if (garbled || first>0x7fffffff || every>0x7fffffff) return -22;
		current->alarm_active=first>0; current->alarm_at=uptime+first; current->alarm_every=every;
		return 0;
	}
	if (said("session")) {
		for each(q) if (task_live(q) && q->pgid==current->pid) return -1;
		current->pgid=current->sid=current->pid;
		return 0;
	}
	if (said("job")) { current->session=current->pid; return 0; }
	if (said("end")) { int64_t pid=amount(); return garbled ? -22 : end_job(pid); }
	if (said("uid")) return identity(0,0,amount());
	if (said("gid")) return identity(1,0,amount());
	if (said("euid")) return identity(0,1,amount());
	if (said("egid")) return identity(1,1,amount());
	if (said("groups")) return set_groups();
	return -22;
}
long task_control(int pid,const char *text,size_t n)
{
	struct task *p=tasks;
	while (p && (!task_live(p) || p->pid!=pid)) p=p->next;
	if (!p) return -3;
	long rc=take(text,n);
	if (!rc) rc=task_message(p);
	return rc ? rc : (long)n;
}
static long name_message(void)
{
	static const struct { const char *verb; int op,nofollow,numbers; } verbs[]={
		{"mkdir",MKDIR,0,1},{"mkfifo",MKFIFO,0,1},{"chmod",CHMOD,0,1},{"lchmod",CHMOD,1,1},
		{"chown",CHOWN,0,2},{"lchown",CHOWN,1,2},{"times",UTIMENS,0,4},{"ltimes",UTIMENS,1,4},
		{"rename",RENAME,0,0},{"link",LINK,0,0},{"linkfile",LINK,1,0},{"symlink",SYMLINK,0,0}
	};
	int64_t v[4]={0};
	char path[192],other[192];
	int i=0,rc,ctl,fd;
	if (said("sync") && !*words) return file_sync() ? -5 : 0;
	while (i<12 && !said(verbs[i].verb)) i++;
	if (i==12) return -22;
	for (int k=0;k<verbs[i].numbers;k++) v[k]=figure(verbs[i].numbers==1 ? 8 : 10);
	if (garbled) return -22;
	int op=verbs[i].op,nofollow=verbs[i].nofollow;
	const char *second=words+__builtin_strlen(words)+1;
	if (op==RENAME || op==LINK || op==SYMLINK) {
		if (second>message_end || !*second) return -2;
		if (op!=SYMLINK && (rc=full_path(second,other))) return rc;
	}
	if (op==SYMLINK) return *words ? (rc=full_path(second,path)) ? rc : file_symlink(words,path) : -2;
	if ((rc=full_path(words,path))) return rc;
	fd=fd_path(path,&ctl);
	int handle=slot_fd(fd),file=handle>=3 && handle<PIPE_HANDLE;
	if (fd>=0 && op!=RENAME && op!=LINK && (ctl || handle<0)) return -9;
	switch (op) {
	case MKDIR: case MKFIFO:
		if (v[0]<0 || v[0]>07777) return -22;
		return op==MKDIR ? file_mkdir(path,v[0]&~current->umask) : file_mkfifo(path,v[0]&0777&~current->umask);
	case RENAME: return file_rename(path,other);
	case LINK: return file_link(path,other,nofollow);
	case CHMOD: {
		if (v[0]<0 || v[0]>07777) return -22;
		if (fd>=0) return file ? file_chmod(handle,v[0]) : -9;
		if (dev_of(path)>=0) return -13;
		if ((rc=pty_slot(path))>=0) {
			if (current->uid && current->uid!=ptys[rc].uid) return -1;
			ptys[rc].mode=v[0];
			return 0;
		}
		long h=file_open_meta(path,nofollow ? MX_AT_NOFOLLOW : 0);
		if (h<0) return h;
		rc=file_chmod(h,v[0]); file_close(h);
		return rc;
	}
	case CHOWN:
		if (v[0]!=(int)v[0] || v[1]!=(int)v[1]) return -22;
		if (fd>=0) return file ? file_chown_fd(handle,v[0],v[1]) : -9;
		if ((rc=pty_slot(path))>=0) {
			if (current->uid) return -1;
			if (v[0]!=-1) ptys[rc].uid=v[0];
			if (v[1]!=-1) ptys[rc].gid=v[1];
			return 0;
		}
		if ((rc=dev_of(path))>=0) {
			if (current->uid) return -1;
			if (v[0]!=-1) devices[rc-DEV_HANDLE].uid=v[0];
			return 0;
		}
		return file_chown_path(path,v[0],v[1],nofollow);
	default: {
		struct mxtime times[2]={{v[0],(uint64_t)v[0]>>32,v[1]},{v[2],(uint64_t)v[2]>>32,v[3]}};
		if (fd>=0) return file ? file_utimens(handle,times) : -9;
		return file_utimens_path(path,times,nofollow);
	}
	}
}
static long fd_message(int fd)
{
	int h=slot_fd(fd),file=h>=3 && h<PIPE_HANDLE;
	if (h<0) return -9;
	if (said("cloexec")) {
		uint64_t on=amount();
		if (garbled || on>1) return -22;
		current->fdstate[fd]=(current->fdstate[fd]&~FD_CLOEXEC)|(on ? FD_CLOEXEC : 0);
		return 0;
	}
	if (said("flags")) {
		uint64_t flags=amount();
		if (garbled || (flags&~(uint64_t)(3|APPEND|NONBLOCK))) return -22;
		if (file) { file_flags(h,flags,1); return 0; }
		current->fdstate[fd]=(current->fdstate[fd]&~(FD_APPEND|FD_NONBLOCK))|
			(flags&APPEND ? FD_APPEND : 0)|(flags&NONBLOCK ? FD_NONBLOCK : 0);
		return 0;
	}
	if (said("flock")) { uint64_t how=amount(); return garbled ? -22 : file ? file_lock(h,how) : -9; }
	if (said("lock")) {
		uint64_t wait=amount();
		int64_t lock[4]={amount()};
		lock[2]=amount(); lock[3]=amount();
		return garbled || wait>1 ? -22 : file ? file_record(h,wait+1,lock,current->pid) : -9;
	}
	if (sock_handle(h)) {
		static const struct { const char *verb; int op; } verbs[]={
			{"bind",NS_BIND},{"connect",NS_CONNECT},{"to",NS_SEND},{"listen",NS_LISTEN},{"shutdown",NS_SHUTDOWN},
			{"reuse",NS_REUSE},{"keepalive",NS_KEEPALIVE},{"nodelay",NS_NODELAY},{"clear",NS_CLEAR}
		};
		for (int i=0;i<9;i++) if (said(verbs[i].verb)) {
			uint32_t ip=i<3 ? address() : 0,value=i<8 ? amount() : 0;
			return garbled ? -22 : sockset(h-SOCK_HANDLE,verbs[i].op,ip,value,current->fdstate[fd]&FD_NONBLOCK ? NONBLOCK : 0);
		}
		return -22;
	}
	return tty_of(h)<0 ? -25 : pty_control(tty_of(h));
}
long fd_control(int fd,const char *text,size_t n)
{
	long rc=take(text,n);
	return rc || (rc=fd_message(fd)) ? rc : (long)n;
}
static int fd_text(int fd,size_t cap)
{
	struct buf buf={answer,0,cap},*b=&buf;
	int h=slot_fd(fd),state;
	if (h<0) return -9;
	state=current->fdstate[fd];
	FACTS(b,"cloexec",!!(state&FD_CLOEXEC));
	FACTS(b,"flags",h>=3 && h<PIPE_HANDLE ? file_flags(h,0,0) :
		(state&3)|(state&FD_APPEND ? APPEND : 0)|(state&FD_NONBLOCK ? NONBLOCK : 0));
	if (sock_handle(h)) sockinfo(h-SOCK_HANDLE,b);
	else if (tty_of(h)>=0) pty_text(b,tty_of(h));
	else if (h<PIPE_HANDLE) file_records(h,b,current->pid);
	return b->n;
}
static int handle_events(int h,int events,int nowait)
{
	int out=0,in=events&MPOLLIN,write=events&MPOLLOUT;
	if (sock_handle(h)) return sockevents(h-SOCK_HANDLE,events);
	if (h==SERIAL_HANDLE) h=CONSOLE_HANDLE;
	if (tty_of(h)==CONSOLE_HANDLE) con_poll();
	if (tty_of(h)>=0) return pty_events(tty_of(h),events,nowait);
	if (h>=PIPE_HANDLE && h<PTY_HANDLE) {
		struct pipe *p=PIPE_OF(h);
		if (h&PIPE_WRITE) {
			if (!p->readers) out|=MPOLLERR;
			else if (write && p->count<=PIPE_SIZE-PAGE) out|=MPOLLOUT;
		}
		if (h&PIPE_READ) {
			if (in && p->count) out|=MPOLLIN;
			if (!p->writers) out|=MPOLLHUP;
		}
		return out;
	}
	switch (h) {
	case KBD_HANDLE: return kbd_ready() ? in : 0;
	case MOUSE_HANDLE: return mouse_ready() ? in : 0;
	case FB_HANDLE: return write;
	case AUDIO_HANDLE: return audioready() ? write : 0;
	case MIC_HANDLE: return micready() ? in : 0;
	case LOST_HANDLE: return in|MPOLLERR|MPOLLHUP;
	case RANDOM_HANDLE: case URANDOM_HANDLE: return write|(random_ready() ? in : 0);
	default: return in|write;
	}
}
static void set_alarm(void)
{
	uint64_t now=clock_ns(),next=(uptime+1)*TICK,first=next;
	for each(p) {
		uint64_t at=p->state==SLEEPING ? p->wake : p->poll_active && p->poll_timed ? p->poll_at : next;
		if (at>now && at<first) first=at;
	}
	if (first<next) timer_alarm(first-now);
}
static long poll_files(uint64_t src,uint64_t count,int64_t timeout)
{
	if (count>NFD || timeout<-1 || timeout>0x7fffffffLL*10) return -22;
	if (count && !accessible(src,count*8,1)) return -14;
	if (!count && timeout>0 && !current->held) {
		current->sleeping=1; current->state=SLEEPING;
		current->wake=clock_ns()+timeout*1000000;
		set_alarm();
		return 0;
	}
	struct mxpollfd *pf=(void *)src;
	int ready=0;
	for (uint64_t i=0;i<count;i++) {
		int fd=pf[i].fd,h=slot_fd(fd);
		pf[i].revents=fd<0 ? 0 : h<0 ? 32 : handle_events(h,pf[i].events,current->fdstate[fd]&FD_NONBLOCK);
		if (fd>=0) waits|=wait_bit(tty_of(h)<0 ? h : tty_of(h));
		ready+=!!pf[i].revents;
	}
	if (ready || !timeout) { current->poll_active=0; return ready; }
	if (!current->poll_active) {
		current->poll_active=1; current->poll_timed=timeout>0;
		current->poll_at=clock_ns()+timeout*1000000;
		if (timeout>0) set_alarm();
	}
	if (current->poll_timed && clock_ns()>=current->poll_at) { current->poll_active=0; return 0; }
	return RETRY_IO;
}
static int ctl_of(int fd) { return fd<=CTL(0) && fd>CTL(NFD) ? CTL(fd) : -1; }
static long read_call(int fd,char *buf,size_t len)
{
	int h=slot_fd(fd),ctl=ctl_of(fd);
	long n;
	if (len && !accessible((uint64_t)buf,len,1)) return -14;
	if (fd==SELF || ctl>=0) {
		if (len>=sizeof(answer)) len=sizeof(answer)-1;
		if ((n=fd==SELF ? settings(current,answer,len+1) : fd_text(ctl,len))<0) return n;
		if (len>(size_t)n) len=n;
		__builtin_memcpy(buf,answer,len);
		return len;
	}
	if (h<0) return -9;
	int state=current->fdstate[fd],nowait=state&FD_NONBLOCK;
	if ((h<3 || h>=DEV_HANDLE) && (state&3)==WR) return -9;
	if (h<3 || h==SERIAL_HANDLE) { con_poll(); h=CONSOLE_HANDLE; }
	if (h>=3 && h<PIPE_HANDLE) return file_read(h,buf,len);
	n=sock_handle(h) ? sock_io(fd,buf,len,0) : dev_handle(h) ? dev_read(h,buf,len) :
		h>=PTY_HANDLE ? pty_io(h,(void *)buf,len,0,nowait) : pipe_io(h,(void *)buf,len,0);
	return n==RETRY_IO && nowait ? -11 : n;
}
static long write_call(int fd,const char *buf,size_t len)
{
	int h=slot_fd(fd),ctl=ctl_of(fd);
	long n;
	if (len && !accessible((uint64_t)buf,len,0)) return -14;
	if (fd==SELF || fd==STORE || ctl>=0)
		return (n=take(buf,len)) || (n=fd==SELF ? task_message(current) : fd==STORE ? name_message() : fd_message(ctl)) ? n : (long)len;
	if (h<0) return -9;
	int state=current->fdstate[fd],nowait=state&FD_NONBLOCK;
	if ((h<3 || h>=DEV_HANDLE) && !(state&3)) return -9;
	if (state&FD_STALE) return -1;
	if (h==STORE_HANDLE) return (n=take(buf,len)) || (n=name_message()) ? n : (long)len;
	if (h>=3 && h<PIPE_HANDLE) return file_write(h,buf,len);
	n=sock_handle(h) ? sock_io(fd,(char *)buf,len,1) : dev_handle(h) ? dev_write(h,buf,len,nowait) :
		h<3 || h>=PTY_HANDLE ? pty_io(h<3 ? CONSOLE_HANDLE : h,(void *)buf,len,1,nowait) : pipe_io(h,(void *)buf,len,1);
	return n==RETRY_IO && nowait ? -11 : n;
}
static long stat_call(uint64_t name,uint64_t dst,uint64_t flags)
{
	char path[192];
	struct mxstatx x; struct mxtime t[3];
	int ctl,rc=user_path(name,path),fd;
	if (rc) return rc;
	if (flags&~(uint64_t)OPEN_NOFOLLOW) return -22;
	if (!accessible(dst,sizeof(x)+sizeof(t),1)) return -14;
	fd=fd_path(path,&ctl);
	rc=fd>=0 && !ctl ? handle_status(slot_fd(fd),&x,t) : path_status(path,&x,t,!!flags);
	if (rc) return rc;
	__builtin_memcpy((void *)dst,&x,sizeof(x));
	__builtin_memcpy((void *)(dst+sizeof(x)),t,sizeof(t));
	return 0;
}
static long dispatch(long nr,long a,uint64_t b,uint64_t c)
{
	char path[192]={0};
	int rc,h;
	switch (nr) {
	case CALL_READ: return read_call(a,(char *)b,c);
	case CALL_WRITE: return write_call(a,(char *)b,c);
	case CALL_OPEN: return (rc=user_path(a,path)) ? rc : open_path(path,b,c);
	case CALL_CLOSE: return close_fd(a);
	case CALL_SEEK:
		h=slot_fd(a);
		if (h>=0 && (h<3 || h>=PIPE_HANDLE)) return c==SEEK_CUT ? -22 : -29;
		return c!=SEEK_CUT ? file_seek(h,b,c) : (int64_t)b<0 ? -22 : file_truncate(h,b);
	case CALL_STAT: return stat_call(a,b,c);
	case CALL_POLL: return poll_files(a,b,c);
	case CALL_REMOVE:
		if (b>1) return -22;
		return (rc=user_path(a,path)) ? rc : b ? file_rmdir(path) : file_unlink(path);
	default: return -38;
	}
}
static void fp_save(unsigned char *p)
{
	if (xsave) asm volatile("xsave64 (%0)" ::"r"(p),"a"(3),"d"(0):"memory");
	else asm volatile("fxsave64 (%0)" ::"r"(p):"memory");
}
static uint64_t table_entry(uint64_t *table) { return table ? (uintptr_t)table|7 : 0; }
static int task_tables(struct task *p)
{
	if (!p->pages) p->pages=(uint64_t *)alloc_table();
	if (!p->stack_pt) p->stack_pt=(uint64_t *)alloc_table();
	return p->pages && p->stack_pt;
}
static void drop_tables(struct task *p)
{
	if (p->pages) free_page((uintptr_t)p->pages);
	if (p->stack_pt) free_page((uintptr_t)p->stack_pt);
	p->pages=p->stack_pt=0;
}
static void load_tables(uint64_t *pages,uint64_t *stack)
{
	struct cpu *me=this_cpu();
	me->pdpt[1]=table_entry(pages);
	me->stack_directory[(STACK>>21)&511]=table_entry(stack);
	uint64_t cr;
	asm volatile("mov %%cr3,%0; mov %0,%%cr3":"=r"(cr)::"memory");
}
static void switch_to(struct task *p)
{
	this_cpu()->now=p;
	load_tables(p->pages,p->stack_pt);
	msr(0xc0000100,p->tls);
}
static void clear_pages(struct task *p)
{
	for (unsigned d=0;d<=512;d++) {
		if (d<512 && !p->pages[d]) continue;
		uint64_t *table=d==512 ? p->stack_pt : (void *)(p->pages[d]&FRAME_MASK);
		for (unsigned i=0;i<512;i++) if (table[i]) {
			free_page(table[i]&FRAME_MASK); table[i]=0;
		}
		if (d<512) { free_page((uintptr_t)table); p->pages[d]=0; }
	}
	promise(p->lent); p->lent=0;
}
static void unhold(struct task *p)
{
	for each(q) if (q->heldby==p->pid) {
		thaw(q);
		q->heldby=0;
		if (q->state==PARKED) ready(q); else q->resume=RUNNABLE;
	}
}
static int fork_task(int lend)
{
	struct task *p=tasks;
	if (next_pid==0x7fffffff) return -11;
	while (p->state!=UNUSED) if (!p->next && !(p->next=alloc_block(sizeof(*p)))) return -12; else p=p->next;
	if (!task_tables(p)) return -12;
	for (unsigned d=0;d<=512;d++) {
		if (d<512 && !current->pages[d]) continue;
		uint64_t base=d==512 ? STACK&~0x1fffffULL : BASE+((uint64_t)d<<21);
		uint64_t *table=d==512 ? current->stack_pt : (void *)(current->pages[d]&FRAME_MASK);
		for (size_t i=0;i<512;i++) if (table[i]) {
			uint64_t *dest=slot(p,base+i*PAGE,1);
			if (!dest || share_page(table[i]&FRAME_MASK,lend)) { clear_pages(p); load_tables(current->pages,current->stack_pt); return -12; }
			if (table[i]&2) table[i]=(table[i]&~2ULL)|SHARED;
			*dest=table[i];
			p->lent+=lend;
		}
	}
	load_tables(current->pages,current->stack_pt);
	for (size_t i=0;i<sizeof(p->fp);i++) p->fp[i]=0;
	fp_save(p->fp);
	p->frame=current->frame; p->frame.ax=0;
	p->sigpending=0; p->sigmask=current->sigmask; p->sigdepth=current->sigdepth;
	for (int i=0;i<p->sigdepth;i++) p->sigctx[i]=current->sigctx[i];
	for (unsigned i=1;i<32;i++){p->sigaction[i]=current->sigaction[i];}

	p->wake=p->cpu_ticks=p->child_ticks=p->poll_at=0;
	p->status=p->waitstatus=0;
	p->retrying=0;
	p->alarm_at=0; p->alarm_active=0; p->fifo=0; p->tty_active=0; p->jobevent=0; p->didexec=0;
	p->poll_active=p->poll_timed=0;
	p->sleeping=0;
	p->heap=heap_start; p->end=brk; p->tls=current->tls;
	__builtin_memcpy(p->cwd,current->cwd,sizeof(p->cwd));
	__builtin_memcpy(p->cmdline,current->cmdline,sizeof(p->cmdline));
	__builtin_memcpy(p->name,current->name,sizeof(p->name));
	p->pid=next_pid++; p->parent=current->pid;
	for (int i=0;i<NFD;i++) {
		p->fd[i]=current->fd[i];
		p->fdstate[i]=current->fdstate[i];
		reference(slot_fd(i),1);
	}
	p->uid=current->uid; p->gid=current->gid; p->ruid=current->ruid; p->rgid=current->rgid;
	p->suid=current->suid; p->sgid=current->sgid; p->umask=current->umask; p->nice=current->nice;
	p->root=current->root; p->ngroups=current->ngroups;
	__builtin_memcpy(p->groups,current->groups,sizeof(p->groups));
	p->pgid=current->pgid; p->sid=current->sid;
	p->session=current->session; p->forced_exit=0;
	p->held=p->heldby=0;
	p->freezing=0; p->guarded=current->guarded; p->age=current->age;
	ready(p);
	if (lend) { current->heldby=p->pid; current->state=PARKED; }
	tracefork(p->pid);
	event(TFORK,p->pid,0,0,0);
	return p->pid;
}
static void run(struct task *p)
{
	struct cpu *me=this_cpu();
	if (me->now->state!=DEAD && me->now->state!=UNUSED) fp_save(me->now->fp);
	me->now->cpu=0;
	switch_to(p);
	if (p==&idle) return;
	p->cpu=me;
	switches++;
	event(TSWITCH,p->pid,0,0,0);
	restore_fp(p->fp);
}
static struct context *schedule(void)
{
	struct cpu *me=this_cpu();
	schedules++;
	again:
	struct task *p=me->last;
	do {
		p=p->next ? p->next : tasks;
		if (p->state!=RUNNABLE || (p->cpu && p->cpu!=me)) continue;
		me->last=p;
		if (p!=current) run(p);
		p->quantum=quantum(p->nice);
		if (p->forced_exit) { retire(p->forced_exit,0); goto again; }
		if (sig_deliver()) goto again;
		return &p->frame;
	} while (p!=me->last);
	if (!task_live(tasks)) fail("init exited");
	if (current!=&idle) run(&idle);
	me->idle=1;
	unsigned busy=0;
	for (unsigned i=0;i<cpu_count;i++) busy+=cpus[i]->now!=&idle;
	if (!busy) storage_commit(2);
	unlock();
	asm volatile("sti; hlt; cli" ::: "memory");
	lock();
	me->idle=0;
	goto again;
}
static void session_exit(void)
{
	if (current->pid!=current->sid) return;
	for (struct pty *p=ptys+1;p<ptys+nptys;p++) if (p->used && p->sid==current->sid) {
		int fg=p->fg;
		p->sid=p->fg=0;
		tty_signal(current->sid,fg,1); tty_signal(current->sid,fg,18);
	}
}
static void retire(int status,int signal)
{
	current->fifo=0;
	for (int i=0;i<NFD;i++) close_fd(i);
	storage_commit(0);
	clear_pages(current);
	unhold(current);
	load_tables(0,0);
	drop_tables(current);
	event(TEXIT,current->pid,status,0,0);
	traceend(current->pid);
	current->status=status; current->waitstatus=signal ? signal : (status&255)<<8;
	current->forced_exit=0; current->jobevent=0;
	current->state=DEAD;
	session_exit();
	for each(p) if (p!=tasks && p->state!=UNUSED && p->parent==current->pid) {
		p->parent=current!=tasks;
		if (p->state==DEAD && !p->parent) p->state=UNUSED;
		else if (p->state==DEAD) notify_parent(p);
	}
	if (current->parent) notify_parent(current);
	else if (current!=tasks) current->state=UNUSED;
}
static struct context *finish(int status,int signal)
{
	retire(status,signal);
	return schedule();
}
static long wait_task(int pid,uint64_t dest,uint64_t options)
{
	if (options&~7ull) return -22;
	if (dest && !accessible(dest,sizeof(int),1)) return -14;
	int any=0;
	for each(p) {
		if (p==tasks || p->state==UNUSED || p->parent!=current->pid || (pid>0 && p->pid!=pid) ||
		    (!pid && p->pgid!=current->pgid) || (pid<-1 && p->pgid!=-(int64_t)pid)) continue;
		any=1;
		if (p->jobevent && (options&(p->jobevent==0xffff ? 4 : 2))) {
			if (dest) *(int *)dest=p->jobevent;
			p->jobevent=0;
			return p->pid;
		}
		if (p->state==DEAD) {
			if (dest) *(int *)dest=p->waitstatus;
			current->child_ticks+=p->cpu_ticks+p->child_ticks;
			p->state=UNUSED;
			return p->pid;
		}
	}
	if (!any) return -10;
	if (options&1) return 0;
	current->state=WAITING;
	current->retrying=1;
	current->frame.ip-=2;
	return CALL_WAIT;
}
static int replace_image(uint64_t,uint64_t,uint64_t);
static void wake_sleepers(void)
{
	uint64_t now=clock_ns();
	for each(p)
		if (p->state==SLEEPING && now>=p->wake) { ready(p); p->sleeping=0; }
		else if (p->state==IO_WAIT && p->poll_active && p->poll_timed && now>=p->poll_at) ready(p);
	set_alarm();
}
static void clock_tick(void)
{
	uptime++;
	tick_tsc=cycles();
	if (!pm_timer && !(uptime%64)) { tick_cycles=(tick_tsc-rate_tsc)/64; rate_tsc=tick_tsc; }
	wake_sleepers();
	for (unsigned i=1;i<cpu_count;i++) if (cpus[i]->now!=&idle) cpu_send(cpus[i]->apic,33);
	device_tick();
	storage_commit(20);
	uint64_t due=EVERY_TICK|(graphics ? wait_bit(CONSOLE_HANDLE) : 0);
	for each(p) {
		if (p->state==IO_WAIT && (p->waits&due || p->tty_active)) ready(p);
		if (p->state==FROZEN && (int32_t)(uptime-p->thaw_at)>=0) thaw(p);
		if (p->alarm_active && (int32_t)(uptime-p->alarm_at)>=0) {
			p->alarm_active=p->alarm_every>0;
			p->alarm_at=uptime+p->alarm_every;
			sig_queue(p,14);
		}
	}
	if (!graphics) {
		con_poll();
		framebuffer_flush();
	}
}
static void service(unsigned vector)
{
	random_event(vector);
	if (vector>=64) { msi_deliver(vector-64); timer_ack(); }
	else if (vector<48) timer_ack();
	else { irqs[vector-48]++; netirq(vector-48); line_ack(vector-48); }
	if (vector==32) { irqs[0]++; clock_tick(); }
	if (vector==35) wake_sleepers();
	if (vector==36 || vector==37) {
		irqs[vector==36 ? 1 : 12]++;
		keyirq();
		if (keyready() || mouseready()) wakeio();
	}
}
void interrupt(unsigned vector)
{
	lock();
	service(vector);
	unlock();
}
static struct context *handle(const struct context *f)
{
	current->frame=*f;
	if (f->irq) {
		int tick=f->irq==32 || f->irq==33;
		if (tick) current->cpu_ticks++;
		service(f->irq);
		if (tick && current->state==RUNNABLE && !current->forced_exit && current->quantum>1) {
			current->quantum--;
			if (!sig_deliver()) return &current->frame;
		}
		return schedule();
	}
	if (f->ax<CALLS && !current->retrying) { calls[f->ax]++; event(TENTER,f->ax,f->di,f->si,f->dx); }
	if (f->ax!=CALL_READ) current->tty_active=0;
	if (f->ax==CALL_POLL && current->held) current->held=2;
	else sig_unhold();
	if (f->ax==CALL_EXIT) return finish(f->di&255,0);
	long result;
	resumed=0; waits=0;
	if (f->ax==CALL_FORK) result=fork_task(f->di==1);
	else if (f->ax==CALL_EXEC) { if ((result=replace_image(f->di,f->si,f->dx))==1) goto woken; }
	else if (f->ax==CALL_WAIT) result=wait_task(f->di,f->si,f->dx);
	else if (current->fifo && f->ax==CALL_OPEN) result=fifo_resume();
	else result=dispatch(f->ax,f->di,f->si,f->dx);
	if (resumed) goto woken;
	if (result==RETRY_IO) {
		current->frame.ip-=2; current->state=IO_WAIT; current->retrying=1; current->waits=waits ? waits : EVERY_TICK;
	} else {
		current->frame.ax=result;
		if (current->held==2) sig_unhold();
		if (current->state==RUNNABLE) { current->retrying=0; event(TRETURN,f->ax,result,0,0); }
	}
	woken:
	if ((current->sigpending&~current->sigmask) &&
	    (current->state==SLEEPING || current->state==IO_WAIT || current->state==WAITING)) current->state=RUNNABLE;
	if (current->state==RUNNABLE && current->forced_exit) return finish(current->forced_exit,0);
	if (current->state==RUNNABLE && sig_deliver()) return schedule();
	return current->state==RUNNABLE ? &current->frame : schedule();
}
struct context *handle_context(const struct context *f)
{
	lock();
	struct context *next=handle(f);
	unlock();
	return next;
}
struct context *exception(struct context *f,uint64_t error)
{
	uint64_t addr;
	asm volatile("mov %%cr2,%0" : "=r"(addr));
	int user=(f->cs&3)==3;
	if (user) lock();
	if (user && f->irq==14 && ((error&3)==3 ? own_page(addr&-PAGE) : !(error&1) && addr>=STACK && addr<TOP && new_page(addr&-PAGE))) { unlock(); return f; }
	int sig=!f->irq || f->irq==16 || f->irq==19 ? 8 : f->irq==1 || f->irq==3 ? 5 : f->irq==6 ? 4 : 11;
	if (user && current->sigaction[sig].handler>1 && !(current->sigmask&SIGBIT(sig))) {
		current->frame=*f;
		sig_queue(current,sig);
		f=sig_deliver() ? schedule() : &current->frame;
		unlock();
		return f;
	}
	put("exception vector="); hex(f->irq); put(" rip="); hex(f->ip);
	put(" error="); hex(error); put(" cr2="); hex(addr); put(" cs="); hex(f->cs); put(" fl="); hex(f->flags);
	uint64_t c0,c4; asm volatile("mov %%cr0,%0":"=r"(c0)); asm volatile("mov %%cr4,%0":"=r"(c4));
	put(" cr0="); hex(c0); put(" cr4="); hex(c4); put("\n");
	if (user) {
		f=finish(current==tasks ? 256+(int)f->irq : 128+sig,sig);
		unlock();
		return f;
	}
	fail("kernel exception");
}
static int within(uint64_t off, uint64_t n, size_t size) { return off <= size && n <= size-off; }
#define MAX_ARGS 2048
static struct {
	unsigned count[2],used;
	unsigned at[2][MAX_ARGS];
	char text[128*1024];
} args;
static int user_string(uint64_t src,char *dst,size_t cap)
{
	for (size_t i=0;i<cap;i++) {
		if ((!i || !((src+i)%PAGE)) && !accessible(src+i,1,0)) return -14;
		if (!(dst[i]=*(const char *)(src+i))) return 0;
	}
	return -7;
}
static int copy_args(uint64_t vec,unsigned k)
{
	args.count[k]=0;
	if (!k) args.used=0;
	if (!vec) return 0;
	for (unsigned i=0;i<=MAX_ARGS;i++) {
		if (!accessible(vec,8,0)) return -14;
		uint64_t addr;
		__builtin_memcpy(&addr,(void *)vec,8);
		if (!addr) return 0;
		if (i==MAX_ARGS) return -7;
		int rc=user_string(addr,args.text+args.used,sizeof(args.text)-args.used);
		if (rc) return rc;
		args.at[k][args.count[k]++]=args.used; vec+=8;
		while (args.text[args.used++]);
	}
	return -7;
}
static const unsigned char ident[] = {0x7f,'E','L','F',2,1,1,ELFOSABI_STANDALONE,2};
#define IMAGE_NOTE 0x58494933
#define SHOT_WAIT 20
enum { HELD_NONE, HELD_LOST, HELD_TTY, HELD_DEVICE, HELD_FILE, HELD_PIPE, HELD_SAME, HELD_FIFO, HELD_PTY, HELD_UNNAMED, HELD_TWIN };
#define HELD_LOCKS 4096
struct held { int kind,index; uint32_t flags,lock,at,size,records; uint64_t pos; };
static struct saved {
	unsigned char fp[576] __attribute__((aligned(64)));
	struct context frame;
	uint64_t heap,end,tls,clock,cpu_ticks,child_ticks;
	int pid,parent,pgid,sid,session,state,retrying,heldby,status,waitstatus,jobevent,didexec,nice;
	int held,sigdepth,sleeping,poll_active,poll_timed,alarm_active,tty,fg,ready,eof,tail;
	uint32_t sigpending,sigmask,heldmask,umask,sleep_left,poll_left,alarm_left,alarm_every,typed,shown,rings;
	uint32_t uid,gid,ruid,rgid,suid,sgid,ngroups,groups[NGROUPS];
	struct mxtermios term;
	struct sigact sigaction[32];
	struct sigctx sigctx[4];
	uint16_t fdstate[NFD];
	struct held file[NFD];
	char cwd[192],cmdline[192],name[32];
} saved;
static uint64_t *shot_slot(uint64_t *table,uint64_t n,int create)
{
	for (int shift=18;shift;shift-=9) {
		uint64_t *next=table+((n>>shift)&511);
		if (!*next && (!create || !(*next=alloc_table()))) return 0;
		table=(uint64_t *)*next;
	}
	return table+(n&511);
}
static int shot_put(uint64_t *shot,uint64_t pos,const void *src,size_t len)
{
	for (size_t done=0,n;done<len;done+=n) {
		uint64_t at=pos+done,*page=shot_slot(shot,at/PAGE,1);
		if (!page || (!*page && !(*page=alloc_table()))) return -12;
		n=PAGE-at%PAGE;
		if (n>len-done) n=len-done;
		__builtin_memcpy((char *)*page+at%PAGE,(const char *)src+done,n);
	}
	return 0;
}
void image_free(void *shot)
{
	uint64_t *top=shot;
	if (!top) return;
	for (unsigned i=0;i<512 && top[i];i++) {
		uint64_t *next=(uint64_t *)top[i];
		for (unsigned j=0;j<512 && next[j];j++) {
			uint64_t *pages=(uint64_t *)next[j];
			for (unsigned k=0;k<512;k++) if (pages[k]) free_page(pages[k]);
			free_page(next[j]);
		}
		free_page(top[i]);
	}
	free_page((uintptr_t)top);
}
void image_read(void *shot,uint64_t pos,char *out,size_t len)
{
	for (size_t done=0,n;done<len;done+=n) {
		uint64_t at=pos+done,*page=shot_slot(shot,at/PAGE,0);
		n=PAGE-at%PAGE;
		if (n>len-done) n=len-done;
		if (page && *page) __builtin_memcpy(out+done,(char *)physical_window(*page,0)+at%PAGE,n);
		else __builtin_memset(out+done,0,n);
	}
}
static uint32_t page_flags(uint64_t pte)
{
	uint32_t w=pte&(2|SHARED) ? PF_W : 0;
	return !(pte&1) ? 0 : PF_R|w|((noexec ? !(pte&noexec) : !w) ? PF_X : 0);
}
static int next_run(struct task *p,Elf64_Phdr *run)
{
	uint64_t va=run->p_vaddr+run->p_memsz;
	if (va<BASE) va=BASE;
	run->p_memsz=run->p_flags=0;
	for (;va<TOP;va+=PAGE) {
		if (va==HEAP_LIMIT) {
			if (run->p_flags) break;
			va=STACK;
		}
		uint64_t *pte=slot(p,va,0);
		uint32_t flags=pte ? page_flags(*pte) : 0;
		if (run->p_flags && flags!=run->p_flags) break;
		if (!pte) va+=511*PAGE;
		if (!flags) continue;
		if (!run->p_flags) { run->p_vaddr=va; run->p_flags=flags; }
		run->p_memsz+=PAGE;
	}
	return !!run->p_flags;
}
static struct task *find_task(int pid)
{
	struct task *p=tasks;
	while (p && (!task_live(p) || p->pid!=pid)) p=p->next;
	return p;
}
static int may_copy(struct task *p)
{
	return !current->uid || (!p->guarded && p->uid==current->uid && p->ruid==current->uid && p->suid==current->uid);
}
int image_access(int pid,uint32_t *owner)
{
	struct task *p=find_task(pid);
	if (!p) return -2;
	*owner=p->guarded ? 0 : p->uid;
	return may_copy(p) ? 0 : -13;
}
static int left_out(struct task *p)
{
	return p==current || p->state==DEAD || !may_copy(p);
}
static struct task *member(unsigned index)
{
	struct task *p=tasks;
	while (p && p->index!=index) p=p->next;
	return p;
}
static unsigned family(struct task *root)
{
	unsigned n=1;
	for each(p) p->index=0;
	root->index=1;
	for (unsigned i=1;i<=n;i++) {
		struct task *q=member(i);
		if (left_out(q)) continue;
		for each(p) if (!p->index && p->state!=UNUSED && p->parent==q->pid) p->index=++n;
	}
	return n;
}
static void thaw(struct task *p)
{
	p->freezing=0;
	if (p->state!=FROZEN) return;
	p->state=p->thawed;
	if (p->state==RUNNABLE || p->state==IO_WAIT || p->state==WAITING || (p->sigpending&~p->sigmask)) ready(p);
}
static int freeze(unsigned n)
{
	int waiting=0;
	for (unsigned i=1;i<=n;i++) {
		struct task *p=member(i);
		if (left_out(p)) continue;
		p->thaw_at=uptime+SHOT_WAIT;
		if (p->cpu) { p->freezing=waiting=1; cpu_send(p->cpu->apic,34); }
		else if (p->state!=FROZEN) { p->thawed=p->state; p->state=FROZEN; }
	}
	return waiting;
}
static uint32_t left_ns(int active,uint64_t at)
{
	uint64_t now=clock_ns();
	return active && at>now ? (at-now+TICK-1)/TICK : 0;
}
static uint32_t left(int active,uint32_t at)
{
	return active && (int32_t)(at-(uint32_t)uptime)>0 ? at-(uint32_t)uptime : 0;
}
static struct pty *terminal(struct task *p)
{
	for (struct pty *t=ptys;t<ptys+nptys;t++) if (t->used && t->sid==p->sid) return t;
	for (int i=0;i<3;i++) {
		int h=tty_of(p->fd[i]-1);
		if (h>=0 && (h&1)) return PTY_OF(h);
	}
	return 0;
}
static int same_file(struct task *p,int fd,int twin)
{
	for (unsigned i=1;i<=p->index;i++) {
		struct task *q=member(i);
		if (left_out(q)) continue;
		for (int j=0;j<(q==p ? fd : NFD);j++) if (twin ? file_same(q->fd[j]-1,p->fd[fd]-1) : q->fd[j]==p->fd[fd]) return (i-1)*NFD+j;
	}
	return -1;
}
static int save_ring(uint64_t *shot,uint64_t at,struct ring *r)
{
	for (unsigned i=0;i<r->count;i++) if (shot_put(shot,at+i,r->data+(r->head+i)%PTY_SIZE,1)) return -12;
	return 0;
}
static int save_pipe(uint64_t *shot,uint64_t at,struct pipe *p)
{
	for (unsigned done=0,n;done<p->count;done+=n) {
		unsigned from=(p->start+done)%PIPE_SIZE;
		n=PAGE-from%PAGE;
		if (n>p->count-done) n=p->count-done;
		if (shot_put(shot,at+done,p->page[from/PAGE]+from%PAGE,n)) return -12;
	}
	return 0;
}
static long save_pty(uint64_t *shot,uint64_t at,struct pty *p)
{
	struct pty t=*p;
	t.in.data=t.out.data=0; t.in.head=t.out.head=0;
	if (shot_put(shot,at,&t,sizeof(t)) || save_ring(shot,at+sizeof(t),&p->in) || save_ring(shot,at+sizeof(t)+t.in.count,&p->out)) return -12;
	return sizeof(t)+t.in.count+t.out.count;
}
static int save_unnamed(uint64_t *shot,uint64_t at,int fd,uint64_t size)
{
	static uint8_t part[PAGE];
	for (uint64_t done=0;done<size;done+=PAGE) {
		size_t n=size-done<PAGE ? size-done : PAGE;
		if (file_contents(fd,done,part,n)!=(int)n) return -5;
		if (shot_put(shot,at+done,part,n)) return -12;
	}
	return 0;
}
static long save_files(uint64_t *shot,uint64_t at,struct task *p,struct pty *tty)
{
	uint64_t data=at+sizeof(saved);
	for (int i=0;i<NFD;i++) {
		struct held *f=saved.file+i;
		int h=p->fd[i]-1,same,rc;
		int64_t size,lock[4];
		char path[192];
		if (h<0 || i==p->fifo-1) continue;
		f->kind=HELD_LOST;
		f->at=data-at;
		if (tty_of(h)>=0) {
			struct pty *t=PTY_OF(tty_of(h));
			if (t==tty && (tty_of(h)&1)) f->kind=HELD_TTY;
			else if (t->saved) {
				f->kind=HELD_PTY; f->index=t-ptys; f->flags=h&1;
				if (t->saved==1 && (size=save_pty(shot,data,t))<0) return size;
				else if (t->saved==1) f->size=size;
				t->saved=2;
			}
		} else if (dev_handle(h)) {
			struct fbstate screen;
			int raw=rawkeys;
			f->kind=HELD_DEVICE; f->index=h-DEV_HANDLE;
			f->size=h==FB_HANDLE ? sizeof(screen) : h==KBD_HANDLE ? sizeof(raw) : 0;
			fb_device_save(&screen);
			if (shot_put(shot,data,h==FB_HANDLE ? (void *)&screen : (void *)&raw,f->size)) return -12;
		}
		else if (h>=PIPE_HANDLE && h<PTY_HANDLE) {
			struct pipe *q=PIPE_OF(h);
			if (q->file && !file_held(q->file,path,&f->flags,&f->lock,&f->pos)) {
				f->kind=HELD_FIFO; f->size=sizeof(path);
				if (shot_put(shot,data,path,sizeof(path))) return -12;
			} else f->kind=HELD_PIPE;
			f->index=q-pipes; f->flags=h&3;
			if (!q->saved && save_pipe(shot,data+f->size,q)) return -12;
			if (!q->saved) f->size+=q->count;
			q->saved=1;
		} else if (h<PIPE_HANDLE && (same=same_file(p,i,0))>=0) { f->kind=HELD_SAME; f->index=same; }
		else if (h<PIPE_HANDLE && !file_held(h,path,&f->flags,&f->lock,&f->pos)) {
			f->kind=HELD_FILE; f->size=__builtin_strlen(path)+1;
			if (shot_put(shot,data,path,f->size)) return -12;
		} else if (h<PIPE_HANDLE && (size=file_unlinked(h))>=0) {
			if ((same=same_file(p,i,1))>=0) { f->kind=HELD_TWIN; f->index=same; }
			else if ((uint64_t)size<=free_bytes()/4 && size<=INT32_MAX) {
				f->kind=HELD_UNNAMED; f->size=size;
				if ((rc=save_unnamed(shot,data,h,size))) return rc;
			}
		}
		data+=f->size;
		for (int k=0;h>=3 && h<PIPE_HANDLE && f->records<HELD_LOCKS && file_next_record(h,p->pid,&k,lock);data+=sizeof(lock),f->records++)
			if (shot_put(shot,data,lock,sizeof(lock))) return -12;
	}
	return data;
}
static long save_note(uint64_t *shot,uint64_t at,struct task *p,struct pty *tty)
{
	__builtin_memset(&saved,0,sizeof(saved));
	saved.pid=p->pid; saved.parent=p->parent; saved.pgid=p->pgid; saved.sid=p->sid; saved.session=p->session;
	saved.uid=p->uid; saved.gid=p->gid; saved.ruid=p->ruid; saved.rgid=p->rgid; saved.suid=p->suid; saved.sgid=p->sgid;
	saved.ngroups=p->ngroups; __builtin_memcpy(saved.groups,p->groups,sizeof(saved.groups));
	copy(saved.name,p->name,sizeof(saved.name));
	saved.state=DEAD; saved.cpu_ticks=p->cpu_ticks; saved.child_ticks=p->child_ticks;
	if (p->state==DEAD) { saved.status=p->status; saved.waitstatus=p->waitstatus; }
	else if (p!=current) { saved.status=137; saved.waitstatus=9; }
	if (left_out(p)) return shot_put(shot,at,&saved,sizeof(saved)) ? -12 : (long)(at+sizeof(saved));
	saved.state=p->thawed; saved.heldby=p->heldby; saved.retrying=p->retrying;
	saved.jobevent=p->jobevent; saved.didexec=p->didexec; saved.nice=p->nice;
	saved.frame=p->frame; saved.heap=p->heap; saved.end=p->end; saved.tls=p->tls; saved.clock=uptime+p->age;
	__builtin_memcpy(saved.fp,p->fp,sizeof(saved.fp));
	saved.sigpending=p->sigpending; saved.sigmask=p->sigmask; saved.held=p->held; saved.heldmask=p->heldmask; saved.umask=p->umask;
	for each(q) if (q->index && q->parent==p->pid && q->state!=DEAD && left_out(q)) saved.sigpending|=SIGBIT(17);
	saved.sleeping=p->sleeping; saved.sleep_left=left_ns(p->sleeping,p->wake);
	saved.poll_active=p->poll_active; saved.poll_timed=p->poll_timed; saved.poll_left=left_ns(p->poll_timed,p->poll_at);
	saved.alarm_active=p->alarm_active; saved.alarm_every=p->alarm_every; saved.alarm_left=left(p->alarm_active,p->alarm_at);
	saved.sigdepth=p->sigdepth;
	__builtin_memcpy(saved.sigaction,p->sigaction,sizeof(saved.sigaction));
	__builtin_memcpy(saved.sigctx,p->sigctx,sizeof(saved.sigctx));
	__builtin_memcpy(saved.fdstate,p->fdstate,sizeof(saved.fdstate));
	copy(saved.cwd,p->cwd,sizeof(saved.cwd)); copy(saved.cmdline,p->cmdline,sizeof(saved.cmdline));
	long end=save_files(shot,at,p,tty);
	if (end>=0 && p->index==1 && tty) {
		saved.tty=1; saved.term=tty->term; saved.fg=tty->fg; saved.ready=tty->ready; saved.eof=tty->eof; saved.tail=tty->tail;
		saved.typed=tty->in.count; saved.rings=end-at;
		if (save_ring(shot,end,&tty->in)) return -12;
		end+=saved.typed;
		if (tty!=console) {
			saved.shown=tty->out.count;
			if (save_ring(shot,end,&tty->out)) return -12;
			end+=saved.shown;
		}
	}
	return end<0 || shot_put(shot,at,&saved,sizeof(saved)) ? -12 : end;
}
static int save_pages(uint64_t *shot,struct task *p,const Elf64_Phdr *run)
{
	for (uint64_t off=0;off<run->p_memsz;off+=PAGE) {
		uint64_t *pte=slot(p,run->p_vaddr+off,0),*page=shot_slot(shot,(run->p_offset+off)/PAGE,1);
		if (!page || share_page(*pte&FRAME_MASK,0)) return -12;
		if (*pte&2) *pte=(*pte&~2ULL)|SHARED;
		*page=*pte&FRAME_MASK;
	}
	return 0;
}
static long save_family(uint64_t *shot,unsigned n)
{
	struct pty *tty=terminal(member(1));
	unsigned parts=n;
	int last=0;
	for (struct pty *t=ptys;t<ptys+nptys;t++) t->saved=0;
	for (unsigned i=1;i<=n;i++) {
		Elf64_Phdr run={0};
		struct task *p=member(i);
		int ids[]={p->pid,p->pgid,p->sid};
		for (int j=0;j<3;j++) if (last<ids[j]) last=ids[j];
		if (left_out(p)) continue;
		while (next_run(p,&run)) parts++;
		for (int j=0;j<NFD;j++) if (p->fd[j]>PTY_HANDLE+2 && p->fd[j]<=DEV_HANDLE && (p->fd[j]&1)==1) PTY_OF(p->fd[j]-1)->saved=1;
	}
	if (tty && tty->saved) tty=0;
	for (struct pipe *q=pipes;q<pipes+npipes;q++) q->saved=0;
	if (parts>65535) return -27;
	Elf64_Ehdr h={.e_type=ET_CORE,.e_machine=EM_X86_64,.e_version=1,
		.e_phoff=sizeof(h),.e_flags=last,.e_ehsize=sizeof(h),.e_phentsize=sizeof(Elf64_Phdr),.e_phnum=parts};
	uint64_t entry=sizeof(h),at=(sizeof(h)+parts*sizeof(Elf64_Phdr)+PAGE-1)&-PAGE;
	__builtin_memcpy(h.e_ident,ident,sizeof(ident));
	if (shot_put(shot,0,&h,sizeof(h))) return -12;
	for (unsigned i=1;i<=n;i++) {
		struct task *p=member(i);
		Elf64_Phdr run={0};
		long end=save_note(shot,at,p,tty);
		if (end<0) return end;
		Elf64_Phdr note={.p_type=PT_NOTE,.p_flags=IMAGE_NOTE,.p_offset=at,.p_filesz=end-at};
		if (shot_put(shot,entry,&note,sizeof(note))) return -12;
		entry+=sizeof(note); at=(end+PAGE-1)&-PAGE;
		if (!left_out(p)) while (next_run(p,&run)) {
			run.p_type=PT_LOAD; run.p_offset=at; run.p_filesz=run.p_memsz; run.p_align=PAGE;
			if (shot_put(shot,entry,&run,sizeof(run)) || save_pages(shot,p,&run)) return -12;
			entry+=sizeof(run); at+=run.p_memsz;
		}
	}
	return at;
}
long image_take(int pid,void **shot)
{
	struct task *root=find_task(pid);
	if (!root) return -3;
	if (root==current || root==tasks) return -22;
	if (!may_copy(root)) return -13;
	unsigned n=family(root);
	if (freeze(n)) return RETRY_IO;
	uint64_t *top=(uint64_t *)alloc_table();
	long size=top ? save_family(top,n) : -12;
	for (unsigned i=1;i<=n;i++) thaw(member(i));
	if (size<0) { image_free(top); return size; }
	*shot=top;
	return size;
}
static int code(uint64_t va) { return va>=BASE && va<HEAP_LIMIT; }
static int clean_frame(struct context *f,unsigned char *fp)
{
	f->cs=35; f->ss=27; f->irq=0; f->flags=(f->flags&0xcd5)|0x202;
	fp[26]=fp[27]=0; fp[512]&=3;
	__builtin_memset(fp+513,0,63);
	return code(f->ip) && f->sp<=TOP;
}
static int check_note(void)
{
	if (saved.pid<2 || saved.pid>=1<<30 || saved.pgid<0 || saved.pgid>=1<<30 || saved.sid<0 || saved.sid>=1<<30 ||
	    saved.nice<-20 || saved.nice>19 || saved.ngroups>NGROUPS || saved.state<RUNNABLE || saved.state>PARKED) return 0;
	saved.cwd[sizeof(saved.cwd)-1]=saved.cmdline[sizeof(saved.cmdline)-1]=saved.name[sizeof(saved.name)-1]=0;
	if (saved.state==DEAD) return 1;
	if (!clean_frame(&saved.frame,saved.fp) || saved.tls>TOP || saved.heap<BASE || saved.heap%PAGE || saved.heap>saved.end ||
	    saved.end>HEAP_LIMIT-PAGE || (unsigned)saved.sigdepth>4 || (unsigned)saved.held>2) return 0;
	for (int i=0;i<saved.sigdepth;i++) if (!clean_frame(&saved.sigctx[i].frame,saved.sigctx[i].fp)) return 0;
	for (int i=1;i<32;i++) {
		struct sigact *a=saved.sigaction+i;
		if (a->handler>1 && (!code(a->handler) || !code(a->restorer))) return 0;
		a->flags&=7;
	}
	return 1;
}
static int pid_taken(int pid)
{
	for each(p) if (p->state!=UNUSED && !p->index && (p->pid==pid || p->pgid==pid || p->sid==pid)) return 1;
	return 0;
}
static void blank(struct task *p)
{
	struct task *next=p->next;
	uint64_t *pages=p->pages,*stack=p->stack_pt;
	__builtin_memset(p,0,sizeof(*p));
	p->next=next; p->pages=pages; p->stack_pt=stack;
}
static struct task *new_task(void)
{
	struct task *p=tasks;
	while (p->state!=UNUSED) if (!p->next && !(p->next=alloc_block(sizeof(*p)))) return 0; else p=p->next;
	blank(p);
	return p;
}
static int read_at(long fd,uint64_t pos,void *dst,size_t len)
{
	return file_seek(fd,pos,0)<0 || file_read(fd,dst,len)!=(long)len ? -5 : 0;
}
static int fill_pipe(long fd,struct pipe *p,unsigned size,uint64_t at)
{
	int rc=0;
	p->start=0; p->count=size;
	for (unsigned done=0,n;done<size && !rc;done+=n) {
		n=size-done<PAGE ? size-done : PAGE;
		if (!p->page[done/PAGE] && !(p->page[done/PAGE]=(uint8_t *)alloc_table())) rc=-12;
		else rc=read_at(fd,at+done,p->page[done/PAGE],n);
	}
	return rc;
}
static int wake_pipe(long fd,struct held *f,uint64_t at)
{
	struct pipe *p=pipes;
	if (f->index<0) return -8;
	while (p<pipes+npipes && ((!p->readers && !p->writers) || p->saved!=f->index+1)) p++;
	if (p<pipes+npipes) return PIPE_HANDLE+(p-pipes)*4;
	if (f->size>PIPE_SIZE) return -8;
	if (!(p=pipe_slot())) return -23;
	int h=PIPE_HANDLE+(p-pipes)*4,rc=fill_pipe(fd,p,f->size,at);
	p->saved=f->index+1;
	if (!rc) return h;
	reference(h|PIPE_READ,1); reference(h|PIPE_READ,-1);
	return rc;
}
static int wake_fifo(long fd,struct held *f,uint64_t at)
{
	char path[192];
	int mode=(f->flags&3)==PIPE_READ ? RD : (f->flags&3)==PIPE_WRITE ? WR : RW,rc=0;
	unsigned size=f->size-sizeof(path);
	if (f->size<sizeof(path) || size>PIPE_SIZE || read_at(fd,at,path,sizeof(path))) return -8;
	path[sizeof(path)-1]=0;
	int h=file_open_options(path,mode,0,0);
	if (h<0) return LOST_HANDLE;
	if (!file_fifo(h)) { file_close(h); return LOST_HANDLE; }
	if ((h=fifo_open(h,mode))<0) return h;
	if (size && !PIPE_OF(h)->count) rc=fill_pipe(fd,PIPE_OF(h),size,at+sizeof(path));
	if (rc) reference(h,-1);
	return rc ? rc : h;
}
static void wake_ring(long fd,uint64_t at,unsigned len,struct ring *r)
{
	if (!r->data || r->count || len>PTY_SIZE || read_at(fd,at,r->data,len)) return;
	r->head=0; r->count=len;
}
static int wake_pty(long fd,struct held *f,uint64_t at)
{
	struct pty s,*t=ptys;
	int h=0;
	if (f->index<0) return -8;
	while (t<ptys+nptys && (!t->used || t->saved!=f->index+1)) t++;
	if (t==ptys+nptys) {
		if (f->size<sizeof(s) || read_at(fd,at,&s,sizeof(s))) return -8;
		if ((h=pty_new())<0) return h;
		t=PTY_OF(h);
		t->saved=f->index+1; t->oldsid=s.sid; t->oldfg=s.fg;
		t->mode=s.mode&0777; t->win=s.win; t->term=s.term;
		t->term.ispeed=t->term.ospeed=115200;
		wake_ring(fd,at+sizeof(s),s.in.count,&t->in);
		wake_ring(fd,at+sizeof(s)+s.in.count,s.out.count,&t->out);
		t->ready=s.ready<t->in.count ? s.ready : t->in.count; t->eof=!!s.eof; t->tail=s.tail&3;
	}
	h=PTY_HANDLE_OF(t)|(f->flags&1);
	reference(h,1);
	return h;
}
static void wake_sessions(struct task *root)
{
	for (struct pty *t=ptys;t<ptys+nptys;t++) {
		int sid=0,fg=0;
		if (!t->used || !t->saved) continue;
		for each(q) if (q->index>1 && q->state!=DEAD && q->sid==t->oldsid && q->sid!=root->sid) {
			sid=q->sid;
			if (q->pgid==t->oldfg) fg=q->pgid;
		}
		for (struct pty *o=ptys;o<ptys+nptys;o++) if (o->sid==sid) sid=0;
		t->sid=sid; t->fg=sid && fg ? fg : sid;
	}
}
static int wake_unnamed(long fd,struct held *f,uint64_t at)
{
	static uint8_t part[PAGE];
	int h=file_unnamed(0);
	if (h<0) return LOST_HANDLE;
	for (uint64_t done=0;done<f->size;done+=PAGE) {
		size_t n=f->size-done<PAGE ? f->size-done : PAGE;
		int rc=read_at(fd,at+done,part,n);
		if (!rc && file_write(h,part,n)!=(long)n) rc=-28;
		if (rc) { file_close(h); return rc; }
	}
	return h;
}
static int wake_device(long fd,struct held *f,uint64_t at,unsigned need)
{
	int h=DEV_HANDLE+f->index,raw;
	struct fbstate screen;
	if ((unsigned)f->index>=DEVICES || dev_access(h,need,current->uid,current->gid) || (h=open_device(h,need==2 ? WR : need==6 ? RW : RD))<0) return LOST_HANDLE;
	if (h==FB_HANDLE && !read_at(fd,at,&screen,sizeof(screen))) fb_device_restore(&screen);
	if (h==KBD_HANDLE && !read_at(fd,at,&raw,sizeof(raw))) kbdraw(raw);
	return h;
}
static int wake_file(long fd,struct held *f,uint64_t at)
{
	char path[192];
	if (!f->size || f->size>sizeof(path) || read_at(fd,at,path,f->size)) return -8;
	path[f->size-1]=0;
	int h=file_open_options(path,f->flags&(3|APPEND),0,0);
	if (h<0) return LOST_HANDLE;
	if (file_fifo(h)) { file_close(h); return LOST_HANDLE; }
	file_flags(h,f->flags,1);
	file_seek(h,f->pos,0);
	if (f->lock) file_lock(h,(f->lock&3)|4);
	return h;
}
static int wake_files(long fd,uint64_t at,struct task *p,int tty,struct task *root)
{
	for (int i=0;i<NFD;i++) {
		struct held *f=saved.file+i;
		struct task *q;
		unsigned mode=saved.fdstate[i]&3;
		int h=LOST_HANDLE;
		switch (f->kind) {
		case HELD_NONE: continue;
		case HELD_TTY:
			h=i<3 && slot_fd(i)>=0 ? slot_fd(i) : tty<0 ? LOST_HANDLE : tty;
			reference(h,1);
			break;
		case HELD_PIPE:
			if ((h=wake_pipe(fd,f,at+f->at))>=0) reference(h|=f->flags&PIPE_READ ? PIPE_READ : PIPE_WRITE,1);
			break;
		case HELD_SAME: case HELD_TWIN:
			q=f->index<0 ? 0 : f->index<NFD ? root : member(f->index/NFD+1);
			if (!q || !q->fd[f->index%NFD]) break;
			if (f->kind==HELD_SAME) reference(h=q->fd[f->index%NFD]-1,1);
			else if ((h=file_unnamed(q->fd[f->index%NFD]-1))<0) h=LOST_HANDLE;
			break;
		case HELD_FIFO: h=wake_fifo(fd,f,at+f->at); break;
		case HELD_PTY: h=wake_pty(fd,f,at+f->at); break;
		case HELD_UNNAMED: h=wake_unnamed(fd,f,at+f->at); break;
		case HELD_DEVICE: h=wake_device(fd,f,at+f->at,mode==WR ? 2 : mode==RW ? 6 : 4); break;
		case HELD_FILE: h=wake_file(fd,f,at+f->at);
		}
		if (h<0) return h;
		p->fd[i]=h+1;
		if ((f->kind==HELD_UNNAMED || f->kind==HELD_TWIN) && h!=LOST_HANDLE) {
			file_resume(h,f->flags,f->pos);
			if (f->lock) file_lock(h,(f->lock&3)|4);
		}
		if (f->records>HELD_LOCKS) return -8;
		for (unsigned k=0;k<f->records && h>=3 && h<PIPE_HANDLE;k++) {
			int64_t lock[4];
			if (read_at(fd,at+f->at+f->size+k*sizeof(lock),lock,sizeof(lock))) return -8;
			file_record(h,1,lock,p->pid);
		}
		p->fdstate[i]=saved.fdstate[i]&(3|FD_NONBLOCK|FD_CLOEXEC|FD_APPEND);
	}
	return 0;
}
static int wake_name(int id,int was,int now)
{
	return id==was ? now : pid_taken(id) ? -1 : id;
}
static int wake_names(struct task *p,struct task *old,const struct saved *first)
{
	int lead=old->pid==old->sid && first->pid==first->sid,pid=lead ? first->pid : old->pid;
	if (p->index==1) {
		p->pid=pid; p->parent=old->parent;
		p->pgid=lead ? pid : old->pgid; p->sid=lead ? pid : old->sid;
		p->session=saved.session==saved.pid ? pid : old->session;
		return lead && pid!=old->pid && pid_taken(pid) ? -16 : 0;
	}
	int found=saved.parent==first->pid;
	for each(q) if (q->index && q!=p) {
		if (q->pid==saved.pid) return -8;
		found|=q->pid==saved.parent && q->state!=DEAD;
	}
	if (!found || saved.pid==first->pid) return -8;
	p->pid=saved.pid; p->parent=saved.parent==first->pid ? pid : saved.parent;
	p->pgid=wake_name(saved.pgid,first->pgid,lead ? pid : old->pgid);
	p->sid=wake_name(saved.sid,first->sid,lead ? pid : old->sid);
	p->session=saved.session==first->pid ? pid : saved.session==first->session ? old->session : saved.session;
	return pid_taken(p->pid) || p->pgid<0 || p->sid<0 ? -16 : 0;
}
static void wake_state(struct task *p,struct task *old)
{
	int root=!old->uid;
	p->uid=root ? saved.uid : old->uid; p->gid=root ? saved.gid : old->gid;
	p->ruid=root ? saved.ruid : old->uid; p->rgid=root ? saved.rgid : old->gid;
	p->suid=root ? saved.suid : old->uid; p->sgid=root ? saved.sgid : old->gid;
	p->ngroups=root ? saved.ngroups : old->ngroups;
	__builtin_memcpy(p->groups,root ? saved.groups : old->groups,sizeof(p->groups));
	p->nice=!root && saved.nice<old->nice ? old->nice : saved.nice;
	p->root=old->root; p->guarded=old->guarded;
	copy(p->name,saved.name,sizeof(p->name));
	p->status=saved.status; p->waitstatus=saved.waitstatus;
	p->cpu_ticks=saved.cpu_ticks; p->child_ticks=saved.child_ticks;
	if (saved.state==DEAD) { p->state=DEAD; return; }
	p->state=FROZEN; p->thaw_at=uptime+SHOT_WAIT;
	p->thawed=saved.state; p->heldby=saved.heldby; p->retrying=!!saved.retrying;
	p->jobevent=saved.jobevent; p->didexec=saved.didexec;
	p->frame=saved.frame; p->heap=saved.heap; p->end=saved.end; p->tls=saved.tls; p->age=saved.clock-uptime;
	__builtin_memcpy(p->fp,saved.fp,sizeof(p->fp));
	p->sigpending=saved.sigpending&~STOP_SIGNALS; p->sigmask=saved.sigmask&~(SIGBIT(9)|SIGBIT(19));
	p->held=saved.held; p->heldmask=saved.heldmask&~(SIGBIT(9)|SIGBIT(19)); p->umask=saved.umask&0777; p->sigdepth=saved.sigdepth;
	p->sleeping=!!saved.sleeping; p->wake=clock_ns()+saved.sleep_left*TICK;
	p->poll_active=saved.poll_active; p->poll_timed=saved.poll_timed; p->poll_at=clock_ns()+saved.poll_left*TICK;
	p->alarm_active=saved.alarm_active; p->alarm_every=saved.alarm_every; p->alarm_at=uptime+saved.alarm_left;
	__builtin_memcpy(p->sigaction,saved.sigaction,sizeof(p->sigaction));
	__builtin_memcpy(p->sigctx,saved.sigctx,sizeof(p->sigctx));
	copy(p->cmdline,saved.cmdline,sizeof(p->cmdline));
	char path[192];
	struct mxstatx x;
	copy(path,saved.cwd,sizeof(path));
	int lost=file_statx_path(path,&x,0,0) || x.st.type!=DIR || file_access_path(path,1,0,old->uid,old->gid);
	copy(p->cwd,lost ? old->cwd : path,sizeof(p->cwd));
}
static int wake_pages(long fd,const Elf64_Phdr *p,size_t size)
{
	uint64_t limit=p->p_vaddr>=STACK ? TOP : HEAP_LIMIT;
	if (p->p_vaddr<BASE || p->p_vaddr%PAGE || p->p_memsz%PAGE || p->p_filesz!=p->p_memsz || p->p_vaddr>=limit ||
	    p->p_memsz>limit-p->p_vaddr || !within(p->p_offset,p->p_filesz,size) || (p->p_flags&3)==3) return -8;
	for (uint64_t va=p->p_vaddr;va<p->p_vaddr+p->p_memsz;va+=PAGE) if (!new_page(va)) return -12;
	if (read_at(fd,p->p_offset,(void *)p->p_vaddr,p->p_filesz)) return -5;
	for (uint64_t va=p->p_vaddr;va<p->p_vaddr+p->p_memsz;va+=PAGE) {
		uint64_t *pte=slot(current,va,0);
		if (!(p->p_flags&PF_W)) *pte&=~2ULL;
		if (p->p_flags&PF_X) *pte&=~noexec;
		flush(va);
	}
	return 0;
}
static int whole_heap(struct task *p)
{
	for (uint64_t va=p->heap;va<p->end;va+=PAGE) {
		uint64_t *pte=slot(p,va,0);
		if (!pte || !*pte) return 0;
	}
	return 1;
}
static void wake_held(struct task *p)
{
	int found=0;
	for each(q) found|=q->index>p->index && q->state!=DEAD && q->pid==p->heldby;
	if (!found) {
		p->heldby=0;
		if (p->thawed==PARKED) p->thawed=RUNNABLE;
	}
	p->resume=found ? PARKED : RUNNABLE;
	if (p->index==1 && p->thawed==SUSPENDED) p->thawed=p->resume;
}
static void wake_terminal(long fd,uint64_t at,const struct saved *s,struct pty *tty,struct task *old)
{
	if (tty->sid!=old->sid || tty->fg!=old->pgid) return;
	tty->term=s->term;
	tty->term.ispeed=tty->term.ospeed=115200;
	wake_ring(fd,at,s->typed,&tty->in);
	if (tty!=console) wake_ring(fd,at+s->typed,s->shown,&tty->out);
	tty->ready=(unsigned)s->ready<tty->in.count ? (unsigned)s->ready : tty->in.count; tty->eof=!!s->eof; tty->tail=s->tail&3;
	for each(p) if (p->index && task_live(p)) {
		if (p->pgid==s->fg && p->sid==tty->sid) tty->fg=s->fg;
		if (p->sigaction[MX_SIGWINCH].handler>1) sig_queue(p,MX_SIGWINCH);
	}
	wakeio();
}
static void rename_task(int was,int now)
{
	for each(p) {
		if (p->parent==was) p->parent=now;
		if (p->pgid==was) p->pgid=now;
		if (p->sid==was) p->sid=now;
		if (p->session==was) p->session=now;
	}
	for (struct pty *t=ptys;t<ptys+nptys;t++) {
		if (t->sid==was) t->sid=now;
		if (t->fg==was) t->fg=now;
	}
}
static void scrap(struct task *p)
{
	for (int i=0;i<NFD;i++) if (p->fd[i]) { file_unrecord(p->fd[i]-1,p->pid); reference(p->fd[i]-1,-1); }
	if (p->pages && p->stack_pt) clear_pages(p);
	drop_tables(p);
	p->state=UNUSED;
}
static int wake_family(long fd,struct task *temp)
{
	static struct saved first;
	struct task *old=current,*p=0;
	struct pty *term=terminal(old);
	int tty=!term ? -1 : term==console ? 0 : PTY_HANDLE+(term-ptys)*2+1,last=0,rc=-8;
	uint64_t top=0;
	unsigned n=0;
	size_t size=file_seek(fd,0,2);
	Elf64_Ehdr h;
	if (read_at(fd,0,&h,sizeof(h)) || h.e_phentsize!=sizeof(Elf64_Phdr) ||
	    !within(h.e_phoff,(uint64_t)h.e_phnum*sizeof(Elf64_Phdr),size)) return -8;
	for each(q) q->index=0;
	for (struct pipe *q=pipes;q<pipes+npipes;q++) q->saved=0;
	for (struct pty *t=ptys;t<ptys+nptys;t++) t->saved=0;
	blank(temp);
	for (unsigned i=0;i<h.e_phnum;i++) {
		Elf64_Phdr ph;
		if ((rc=read_at(fd,h.e_phoff+i*sizeof(ph),&ph,sizeof(ph)))) goto fail;
		rc=-8;
		if (ph.p_type==PT_LOAD) {
			if (!p || p->state==DEAD) goto fail;
			switch_to(p);
			rc=wake_pages(fd,&ph,size);
			switch_to(old);
			if (rc) goto fail;
			continue;
		}
		if (ph.p_type!=PT_NOTE || ph.p_flags!=IMAGE_NOTE || ph.p_filesz<sizeof(saved) || !within(ph.p_offset,ph.p_filesz,size) ||
		    read_at(fd,ph.p_offset,&saved,sizeof(saved)) || !check_note() || (!n && saved.state==DEAD)) goto fail;
		if (!n) { first=saved; top=ph.p_offset; }
		rc=-12;
		if (!(p=n ? new_task() : temp)) goto fail;
		p->index=++n;
		if (saved.state!=DEAD && !task_tables(p)) { drop_tables(p); goto fail; }
		wake_state(p,old);
		if ((rc=wake_names(p,old,&first))) goto fail;
		if (saved.state!=DEAD && (rc=wake_files(fd,ph.p_offset,p,tty,temp))) goto fail;
		if (saved.pid>last) last=saved.pid;
		if (saved.pgid>last) last=saved.pgid;
		if (saved.sid>last) last=saved.sid;
	}
	rc=-8;
	if (!n || !whole_heap(temp)) goto fail;
	for each(q) if (q->index && q->state!=DEAD && !whole_heap(q)) goto fail;
	wake_held(temp);
	for each(q) if (q->index && q->state!=DEAD) wake_held(q);
	wake_sessions(temp);
	task_nextpid(last+1);
	clear_pages(old);
	unhold(old);
	for (int i=0;i<NFD;i++) close_fd(i);
	if (temp->pid!=old->pid) rename_task(old->pid,temp->pid);
	uint64_t *pages=old->pages,*stack=old->stack_pt;
	temp->next=old->next; temp->cpu=old->cpu; temp->quantum=old->quantum; temp->state=temp->thawed;
	*old=*temp;
	temp->pages=pages; temp->stack_pt=stack;
	if (old->state==WAITING || old->state==IO_WAIT) old->state=RUNNABLE;
	switch_to(old);
	restore_fp(old->fp);
	if (first.tty && term) wake_terminal(fd,top+first.rings,&first,term,old);
	for each(q) if (q->index>1) thaw(q);
	return 1;
	fail:
	for each(q) if (q->index) scrap(q);
	if (n) scrap(temp);
	return rc;
}
static int saved_image(long fd)
{
	Elf64_Ehdr h;
	return !read_at(fd,0,&h,sizeof(h)) && !__builtin_memcmp(h.e_ident,ident,sizeof(ident)) &&
		h.e_type==ET_CORE && h.e_machine==EM_X86_64;
}
static int load(long fd)
{
	static union { Elf64_Ehdr header; unsigned char byte[PAGE]; } image;
	const Elf64_Ehdr *h = &image.header;
	size_t size = file_seek(fd,0,2);
	long got = file_seek(fd,0,0) ? -5 : file_read(fd,&image,sizeof(image));
	if (got < (long)sizeof(*h)) return -8;
	if (__builtin_memcmp(h->e_ident,ident,sizeof(ident))) return -8;
	if (h->e_machine != EM_X86_64 || h->e_type != ET_EXEC || h->e_version != 1 ||
	    h->e_ehsize != sizeof(*h) || h->e_phentsize != sizeof(Elf64_Phdr) ||
	    !within(h->e_phoff,h->e_phnum*sizeof(Elf64_Phdr),got)) return -8;
	const Elf64_Phdr *ph = (void *)(image.byte+h->e_phoff);
	int entry = 0;
	heap_start = BASE;
	uint64_t tls = 0, tlsfile = 0, tlsmem = 0, tlsalign = 1;
	for (size_t i = 0; i < h->e_phnum; i++) {
		Elf64_Phdr p = ph[i];
		if (p.p_type == PT_DYNAMIC || p.p_type == PT_INTERP) return -8;
		if (p.p_type != PT_LOAD && p.p_type != PT_TLS) continue;
		if (!within(p.p_offset,p.p_filesz,size) || p.p_filesz > p.p_memsz ||
		    (p.p_align > 1 && ((p.p_align & (p.p_align-1)) ||
		    (p.p_type == PT_LOAD && ((p.p_offset^p.p_vaddr)&(p.p_align-1)))))) return -8;
		if (p.p_type == PT_TLS) {
			if (p.p_align > PAGE || p.p_memsz > PAGE-16) return -8;
			tls = p.p_offset; tlsfile = p.p_filesz; tlsmem = p.p_memsz;
			tlsalign = p.p_align ? p.p_align : 1;
			continue;
		}
		if (!p.p_memsz) continue;
		if (p.p_vaddr < BASE || p.p_vaddr >= HEAP_LIMIT-3*PAGE ||
		    p.p_memsz > HEAP_LIMIT-3*PAGE-p.p_vaddr || (p.p_flags & 3)==3) return -8;
		uint64_t end = p.p_vaddr+p.p_memsz, start = p.p_vaddr&-PAGE;
		for (uint64_t va = start; va < end; va += PAGE)
			if (!new_page(va)) return -12;
		if (file_seek(fd,p.p_offset,0)<0 || file_read(fd,(void *)p.p_vaddr,p.p_filesz)!=(long)p.p_filesz) return -5;
		for (uint64_t va = start; va < end; va += PAGE) {
			uint64_t *pte = slot(current,va,0);
			if (!(p.p_flags&PF_W)) *pte &= ~2ULL;
			if (p.p_flags&PF_X) *pte &= ~noexec;
			flush(va);
		}
		if ((p.p_flags&PF_X) && h->e_entry >= p.p_vaddr && h->e_entry-p.p_vaddr < p.p_filesz) entry = 1;
		if (heap_start < end) heap_start = (end+PAGE-1)&-PAGE;
	}
	if (!entry || !new_page(heap_start)) return -8;
	uint64_t tp = heap_start+((tlsmem+tlsalign-1)&-tlsalign);
	if (tp+8 > heap_start+PAGE) return -8;
	if (tlsfile && (file_seek(fd,tls,0)<0 || file_read(fd,(void *)heap_start,tlsfile)!=(long)tlsfile)) return -5;
	*(uint64_t *)tp = tp;
	current->tls=tp;
	msr(0xc0000100,tp);
	brk = heap_start += PAGE;
	uint64_t text=TOP-args.used,sp=(text-(args.count[0]+args.count[1]+5)*8)&~15ULL;
	if (!accessible(sp,TOP-sp,1)) return -12;
	__builtin_memcpy((void *)text,args.text,args.used);
	uint64_t *v=(void *)sp;
	*v++=args.count[0];
	for (unsigned k=0;k<2;k++) {
		for (unsigned i=0;i<args.count[k];i++) *v++=text+args.at[k][i];
		*v++=0;
	}
	*v++=0; *v=0;
	size_t used=0;
	for (unsigned i=0;i<args.count[0] && used<sizeof(current->cmdline)-1;i++) {
		if (i) current->cmdline[used++]=' ';
		const char *arg=args.text+args.at[0][i];
		while (*arg && used<sizeof(current->cmdline)-1) current->cmdline[used++]=*arg++;
	}
	current->cmdline[used]=0;
	const char *leaf=args.count[0] ? args.text : "";
	for (const char *s=leaf;*s;s++) if (*s=='/') leaf=s+1;
	copy(current->name,leaf,sizeof(current->name));
	current->frame=(struct context){.ip=h->e_entry,.sp=sp,.cs=35,.ss=27,.flags=0x202};
	return 0;
}
static struct mxstatx program_file;
static long open_program(const char *path)
{
	struct mxtime times[3];
	long fd=file_open_exec(path);
	if (fd<0) return fd;
	int rc=!file_executable(fd) ? -13 : file_statx(fd,&program_file,times) ? -8 : 0;
	if (!rc) return fd;
	file_close(fd);
	return rc;
}
static int run_init(void)
{
	static const char name[]="init";
	long fd=open_program("/upgrade/bin/init");
	if (fd<0) fd=open_program("/bin/init");
	if (fd<0) return fd;
	current->cwd[0]='/'; current->cwd[1]=0; current->state=RUNNABLE;
	current->pid=current->pgid=current->sid=1; current->parent=0; current->forced_exit=0;
	for (int i=0;i<3;i++) { current->fd[i]=i+1; current->fdstate[i]=i ? WR : RD; }
	args.count[0]=1; args.used=sizeof(name);
	__builtin_memcpy(args.text,name,sizeof(name));
	int rc=load(fd);
	file_close(fd);
	if (rc) return rc;
	reset_fp();
	current->cpu=this_cpu();
	unlock();
	resume(&current->frame);
}
static int replace_image(uint64_t pathname,uint64_t argv,uint64_t env)
{
	static struct task temp;
	char path[192];
	int rc=user_path(pathname,path);
	if (!rc) rc=copy_args(argv,0);
	if (!rc) rc=copy_args(env,1);
	if (rc) return rc;
	long fd=open_program(path);
	if (fd<0) return fd;
	struct task *old=current;
	if (!task_tables(&temp)) { file_close(fd); return -12; }
	int guarded=(program_file.st.mode&06000) ||
		file_mode_access(program_file.st.mode,program_file.uid,program_file.gid,4,old->uid,old->gid);
	if (saved_image(fd)) {
		rc=wake_family(fd,&temp);
		file_close(fd);
		if (rc>0) old->guarded=guarded;
		return rc;
	}
	switch_to(&temp);
	rc=load(fd);
	file_close(fd);
	if (!rc) {
		clear_pages(old);
		unhold(old);
		uint64_t *pages=old->pages,*stack=old->stack_pt;
		old->pages=temp.pages; old->stack_pt=temp.stack_pt;
		temp.pages=pages; temp.stack_pt=stack;
		old->heap=temp.heap; old->end=temp.end; old->tls=temp.tls; old->frame=temp.frame;
		__builtin_memcpy(old->cmdline,temp.cmdline,sizeof(old->cmdline));
		__builtin_memcpy(old->name,temp.name,sizeof(old->name));
		for (unsigned i=1;i<32;i++) if (old->sigaction[i].handler>1) old->sigaction[i]=(struct sigact){0};
		old->sigdepth=0; old->didexec=1; old->guarded=guarded;
		if (program_file.st.mode&04000) old->uid=program_file.uid;
		if (program_file.st.mode&02000) old->gid=program_file.gid;
		if (program_file.st.mode&06000) for (int i=0,h;i<NFD;i++) {
			h=old->fd[i]-1;
			if (h==STORE_HANDLE || file_control(h)) old->fdstate[i]|=FD_STALE;
		}
		old->suid=old->uid; old->sgid=old->gid;
		reset_fp();
	} else clear_pages(&temp);
	switch_to(old);
	if (!rc) for (int fd=0;fd<NFD;fd++)
		if (old->fdstate[fd]&FD_CLOEXEC) close_fd(fd);
	return rc;
}
void run_userspace(void)
{
	boot_cpu.now=tasks;
	setup();
	console_open();
	if (!task_tables(tasks)) fail("out of memory");
	switch_to(tasks);
	epoch_valid=rtcepoch(&epoch)==0;
	if (!timer_start()) fail("PIT routing unavailable");
	netinit();
	audioinit();
	inputinit();
	if (kbd_available) irq_route(1,36);
	if (hasmouse) irq_route(12,37);
	int usb=usb_start();
	for (int i=0;usb && !root_found() && i<1000;i++) { usb_poll(); delay(10000); }
	current->root=1; current->uid=current->ruid=current->suid=0;
	current->gid=current->rgid=current->sgid=0;
	if (!mount_boot_root()) fail("no XII root");
	current->umask=022;
	boot_cpu.apic=cpu_apic();
	start_cpus();
	run_init();
	fail("init exited");
}
