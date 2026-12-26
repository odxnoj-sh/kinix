#include "usb.h"

#define CONTROLLERS 4
#define FRAMES 1024
#define END 1u
#define QUEUE 2u
#define CHUNK 16384u
#define PORT_CHANGES 0x2au
enum { COMMAND=0, STATUS=4, FRAME=12, SEGMENT=16, PERIODIC=20, ASYNC=24, CONFIGURED=64, PORT=68 };
enum { OUT, IN, SETUP };
enum { ACTIVE=0x80, HALTED=0x40, BROKEN=0x38 };

struct transfer {
	uint32_t next,shorter,token,page[5],high[5];
} __attribute__((aligned(32)));
struct queue {
	uint32_t link,where,how,current;
	struct { uint32_t next,shorter,token,page[5],high[5]; } now;
} __attribute__((aligned(32)));
struct room {
	struct queue control,pipe[PIPES];
	struct transfer step[3],report[PIPES];
} __attribute__((aligned(1024)));
_Static_assert(sizeof(struct room)==1024,"no queue crosses a page");
struct controller {
	struct usbhost host;
	uint32_t frame[FRAMES] __attribute__((aligned(4096)));
	struct queue head;
	uint64_t base;
	uint32_t operational;
	unsigned ports,rescan;
	uint8_t connected[16];
};
static struct controller controllers[CONTROLLERS];
static struct room rooms[DEVICES];
static uint64_t setup __attribute__((aligned(64)));
static unsigned count;

static struct controller *host(struct usbdev *d) { return (struct controller *)d->hc; }
static struct room *room(struct usbdev *d) { return rooms+(d-devices); }
static uint32_t rd(struct controller *h,uint32_t off)
{
	return *(volatile uint32_t *)physical_window(h->base+h->operational+off,1);
}
static void wr(struct controller *h,uint32_t off,uint32_t v)
{
	*(volatile uint32_t *)physical_window(h->base+h->operational+off,1)=v;
}
static uint32_t load(const uint32_t *at) { return *(const volatile uint32_t *)at; }
static void store(uint32_t *at,uint32_t v)
{
	asm volatile("sfence" ::: "memory");
	*(volatile uint32_t *)at=v;
}
static int settle(struct controller *h,uint32_t off,uint32_t mask,uint32_t want)
{
	for (unsigned i=0;i<250000;i++) {
		if ((rd(h,off)&mask)==want) return 1;
		delay(1);
	}
	return 0;
}
static void insert(struct controller *h,struct queue *q,int periodic)
{
	q->link=periodic ? h->frame[0] : h->head.link;
	uint32_t at=(uint32_t)(uintptr_t)q|QUEUE;
	if (!periodic) store(&h->head.link,at);
	else for (int i=0;i<FRAMES;i++) store(h->frame+i,at);
}
static void take(struct controller *h,struct queue *q,int periodic)
{
	uint32_t at=(uint32_t)(uintptr_t)q|QUEUE,*from=periodic ? h->frame : &h->head.link;
	while (*from!=at) {
		if (*from&END || *from==((uint32_t)(uintptr_t)&h->head|QUEUE)) return;
		from=&((struct queue *)(uintptr_t)(*from&~31u))->link;
	}
	if (from==h->frame) for (int i=0;i<FRAMES;i++) store(h->frame+i,q->link);
	else store(from,q->link);
	if (periodic) { delay(2000); return; }
	wr(h,COMMAND,rd(h,COMMAND)|64);
	if (!settle(h,STATUS,32,32)) h->host.alive=0;
	wr(h,STATUS,32);
}
static void clean(struct queue *q)
{
	q->now.next=q->now.shorter=END;
	q->now.token=0;
}
static void aim(struct usbdev *d,struct queue *q,unsigned id,unsigned size,int periodic)
{
	unsigned speed=d->speed==3 ? 2 : d->speed-1;
	__builtin_memset(q,0,sizeof(*q));
	q->where=d->slot|(id>>1)<<8|speed<<12|size<<16;
	if (id==1) q->where=d->slot|speed<<12|1u<<14|size<<16|(speed!=2 ? 1u<<27 : 0);
	q->how=1u<<30;
	if (speed!=2) q->how|=(d->translator&127)<<16|(d->translator>>8&127)<<23;
	if (periodic) q->how|=speed==2 ? 1 : 0x1c01;
	clean(q);
	insert(host(d),q,periodic);
}
static void fill(struct transfer *t,unsigned kind,const void *data,unsigned n,unsigned toggle,struct transfer *next)
{
	uintptr_t at=(uintptr_t)data;
	__builtin_memset(t,0,sizeof(*t));
	t->next=next ? (uint32_t)(uintptr_t)next : END;
	t->shorter=END;
	for (int i=0;i<5;i++) t->page[i]=i ? (uint32_t)((at&~4095ULL)+4096*i) : (uint32_t)at;
	t->token=toggle<<31|n<<16|3u<<10|kind<<8|ACTIVE;
}
static void run(struct queue *q,struct transfer *t)
{
	q->now.shorter=END;
	store(&q->now.next,(uint32_t)(uintptr_t)t);
}
static int finish(struct usbdev *d,struct queue *q,struct transfer *t,unsigned ms)
{
	uint32_t token=0;
	for (unsigned i=0;i<ms*1000;i++) {
		token=load(&t->token);
		if (!(token&ACTIVE)) break;
		if ((token=load(&q->now.token))&HALTED) break;
		delay(1);
	}
	if (!(token&(ACTIVE|HALTED))) return token>>16&0x7fff;
	take(host(d),q,0);
	clean(q);
	insert(host(d),q,0);
	return (token&(ACTIVE|HALTED|BROKEN))==HALTED ? USB_STALLED : USB_FAILED;
}
static int request(struct usbdev *d,uint64_t packet,unsigned length)
{
	struct room *r=room(d);
	struct transfer *last=r->step+2;
	int in=packet>>7&1;
	setup=packet;
	fill(last,length && in ? OUT : IN,0,0,1,0);
	if (length) fill(r->step+1,in ? IN : OUT,usbbuffer,length,1,last);
	fill(r->step,SETUP,&setup,8,0,length ? r->step+1 : last);
	run(&r->control,r->step);
	return finish(d,&r->control,last,1000)>=0;
}
static int bulk(struct usbdev *d,struct pipe *p,void *data,unsigned n)
{
	struct queue *q=room(d)->pipe+(p-d->pipe);
	struct transfer *t=room(d)->step;
	unsigned done=0;
	do {
		unsigned k=n-done<CHUNK ? n-done : CHUNK;
		fill(t,p->id&1 ? IN : OUT,(uint8_t *)data+done,k,0,0);
		run(q,t);
		int left=finish(d,q,t,30000);
		if (left<0) return left;
		done+=k-left;
		if (left) break;
	} while (done<n);
	return done;
}
static void listen(struct usbdev *d,struct pipe *p)
{
	unsigned i=p-d->pipe;
	fill(room(d)->report+i,IN,p->report,p->size,0,0);
	run(room(d)->pipe+i,room(d)->report+i);
}
static int restart(struct usbdev *d,struct pipe *p)
{
	struct queue *q=room(d)->pipe+(p-d->pipe);
	take(host(d),q,1);
	clean(q);
	insert(host(d),q,1);
	return request(d,2|1<<8|(uint64_t)(p->id>>1|128)<<32,0);
}
static int open(struct usbdev *d)
{
	unsigned address=d-devices+1;
	__builtin_memset(room(d),0,sizeof(struct room));
	aim(d,&room(d)->control,1,d->speed==3 ? 64 : 8,0);
	if (!request(d,5<<8|address<<16,0)) return 0;
	delay(2000);
	d->slot=address;
	return d->hc->resize(d,d->speed==3 ? 64 : 8);
}
static int resize(struct usbdev *d,unsigned size)
{
	take(host(d),&room(d)->control,0);
	aim(d,&room(d)->control,1,size,0);
	return d->hc->alive;
}
static int ready(struct usbdev *d)
{
	for (unsigned i=0;i<d->pipes && !d->ports;i++)
		aim(d,room(d)->pipe+i,d->pipe[i].id,d->pipe[i].size,d->pipe[i].protocol!=STORAGE);
	return 1;
}
static void close(struct usbdev *d)
{
	take(host(d),&room(d)->control,0);
	for (unsigned i=0;i<d->pipes;i++) take(host(d),room(d)->pipe+i,d->pipe[i].protocol!=STORAGE);
}
static void rootport(struct controller *h,unsigned port)
{
	uint32_t off=PORT+4*(port-1),s;
	delay(100000);
	s=rd(h,off)&~PORT_CHANGES;
	if (!(s&1)) return;
	if ((s>>10&3)!=1) {
		wr(h,off,(s&~4u)|256);
		delay(50000);
		wr(h,off,s&~(4u|256));
		if (!settle(h,off,256,0)) return;
		delay(10000);
		s=rd(h,off)&~PORT_CHANGES;
	}
	if (s&4) usb_attach(&h->host,0,port,3);
	else wr(h,off,s|1u<<13);
}
static void poll(struct usbhost *host)
{
	struct controller *h=(struct controller *)host;
	if (h->rescan || (rd(h,STATUS)&4)) {
		h->rescan=0;
		wr(h,STATUS,4);
		for (unsigned port=1;port<=h->ports && h->host.alive;port++) {
			uint32_t off=PORT+4*(port-1),s=rd(h,off);
			if ((s&1)==h->connected[port] && !(s&2)) continue;
			wr(h,off,s);
			usb_unplug(host,0,port);
			h->connected[port]=s&1;
			if (s&1) rootport(h,port);
		}
	}
	for (struct usbdev *d=devices;d<devices+DEVICES;d++)
		for (unsigned i=0;d->hc==host && i<d->pipes;i++) {
			struct pipe *p=d->pipe+i;
			struct transfer *t=room(d)->report+i;
			uint32_t token=load(&t->token);
			if (p->protocol==STORAGE || p->halted || !t->next || (token&ACTIVE)) continue;
			unsigned left=token>>16&0x7fff;
			t->next=0;
			usb_report(d,p,left<p->size ? p->size-left : 0,token&HALTED);
		}
}
static void handoff(const struct pcidev *dev,unsigned at)
{
	while (at>=64) {
		uint32_t cap=pciread(dev,at);
		if ((cap&255)==1) {
			pciwrite(dev,at,cap|1u<<24);
			for (int i=0;i<1000 && (pciread(dev,at)&1u<<16);i++) delay(1000);
			pciwrite(dev,at+4,0);
		}
		at=cap>>8&255;
	}
}
static int start(struct controller *h,const struct pcidev *dev)
{
	uint32_t lo=pciread(dev,16);
	h->base=lo&~15u;
	if ((lo&6)==4) h->base|=(uint64_t)pciread(dev,20)<<32;
	if ((lo&1) || !h->base || !physical_window(h->base+0x3ff,1)) return 0;
	pcicommand(dev,6);
	uint32_t caps=rd(h,0)&255,shape=rd(h,4),features=rd(h,8);
	h->ports=shape&15;
	handoff(dev,features>>8&255);
	h->operational=caps;
	wr(h,COMMAND,rd(h,COMMAND)&~0x31u);
	if (!settle(h,STATUS,1u<<12,1u<<12)) return 0;
	wr(h,COMMAND,2);
	if (!settle(h,COMMAND,2,0)) return 0;
	h->head.link=(uint32_t)(uintptr_t)&h->head|QUEUE;
	h->head.where=1u<<15|2u<<12;
	h->head.how=1u<<30;
	clean(&h->head);
	h->head.now.token=HALTED;
	for (int i=0;i<FRAMES;i++) h->frame[i]=END;
	if (features&1) wr(h,SEGMENT,0);
	wr(h,PERIODIC,(uint32_t)(uintptr_t)h->frame);
	wr(h,ASYNC,(uint32_t)(uintptr_t)&h->head);
	wr(h,COMMAND,8u<<16|0x31);
	if (!settle(h,STATUS,1u<<12|3u<<14,3u<<14)) return 0;
	wr(h,CONFIGURED,1);
	for (unsigned port=0;port<h->ports && (shape&16);port++)
		wr(h,PORT+4*port,(rd(h,PORT+4*port)&~PORT_CHANGES)|1u<<12);
	delay(100000);
	return 1;
}
struct usbhost *ehci_start(const struct pcidev *d)
{
	if (count==CONTROLLERS) return 0;
	struct controller *h=&controllers[count++];
	h->host=(struct usbhost){open,resize,ready,close,request,bulk,listen,restart,poll,1};
	h->rescan=1;
	h->host.alive=start(h,d);
	return h->host.alive ? &h->host : 0;
}
