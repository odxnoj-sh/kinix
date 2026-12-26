#include "usb.h"

#define RING 16
#define EVENTS 256
#define CONTROLLERS 4
#define PORT_KEEP 0x0e00c200u
#define PORT_CHANGES 0x00fe0000u
enum { NORMAL=1, SETUP, DATA, STATUS, RELOAD=6, ENABLE_SLOT=9, DISABLE_SLOT, ADDRESS_DEVICE,
	CONFIGURE_ENDPOINT, EVALUATE_CONTEXT, RESET_ENDPOINT, STOP_ENDPOINT, SET_DEQUEUE, TRANSFER=32, COMPLETION, PORT_CHANGE };

struct trb { uint64_t ptr; uint32_t status,control; };
struct ring {
	struct trb trb[RING] __attribute__((aligned(256)));
	unsigned at,cycle;
};
struct controller {
	struct usbhost host;
	uint64_t slots[256] __attribute__((aligned(4096)));
	uint64_t scratch[512] __attribute__((aligned(4096)));
	volatile struct trb event[EVENTS] __attribute__((aligned(4096)));
	struct { uint64_t base; uint32_t size,reserved; } segment __attribute__((aligned(64)));
	struct ring command;
	uint8_t connected[256];
	uint64_t base;
	uint32_t operational,runtime,doorbell;
	unsigned ports,stride,head,cycle,slot,left,changed;
};
struct room {
	uint8_t context[2048] __attribute__((aligned(2048)));
	struct ring control,pipe[PIPES];
};
static struct controller controllers[CONTROLLERS];
static struct room rooms[DEVICES];
static uint8_t input[33*64] __attribute__((aligned(4096)));
static unsigned count;

static struct controller *host(struct usbdev *d) { return (struct controller *)d->hc; }
static struct room *room(struct usbdev *d) { return rooms+(d-devices); }
static struct ring *ringof(struct usbdev *d,struct pipe *p) { return room(d)->pipe+(p-d->pipe); }
static uint32_t rd(struct controller *h,uint32_t off)
{
	return h->base ? *(volatile uint32_t *)physical_window(h->base+off,1) : 0;
}
static void wr(struct controller *h,uint32_t off,uint32_t v)
{
	if (h->base) *(volatile uint32_t *)physical_window(h->base+off,1)=v;
}
static void wr64(struct controller *h,uint32_t off,uint64_t v)
{
	wr(h,off,(uint32_t)v);
	wr(h,off+4,(uint32_t)(v>>32));
}
static int settle(struct controller *h,uint32_t off,uint32_t mask,uint32_t want)
{
	for (unsigned i=0;i<1000000;i++) {
		if ((rd(h,off)&mask)==want) return 1;
		delay(1);
	}
	return 0;
}
static void empty(struct ring *r)
{
	__builtin_memset(r,0,sizeof(*r));
	r->cycle=1;
}
static uint64_t push(struct ring *r,uint64_t ptr,uint32_t status,uint32_t control)
{
	struct trb *t=&r->trb[r->at];
	t->ptr=ptr; t->status=status;
	asm volatile("sfence" ::: "memory");
	*(volatile uint32_t *)&t->control=control|r->cycle;
	if (++r->at==RING-1) {
		r->trb[r->at].ptr=(uintptr_t)r->trb;
		asm volatile("sfence" ::: "memory");
		*(volatile uint32_t *)&r->trb[r->at].control=RELOAD<<10|2|r->cycle;
		r->at=0; r->cycle^=1;
	}
	asm volatile("sfence" ::: "memory");
	return (uintptr_t)t;
}
static void listen(struct usbdev *d,struct pipe *p)
{
	push(ringof(d,p),(uintptr_t)p->report,p->size,NORMAL<<10|1u<<5);
	wr(host(d),host(d)->doorbell+4*d->slot,p->id);
}
static unsigned events(struct controller *h,uint64_t wanted)
{
	for (;;) {
		volatile struct trb *e=&h->event[h->head];
		uint32_t control=e->control;
		if ((control&1)!=h->cycle) return 0;
		asm volatile("lfence" ::: "memory");
		uint64_t ptr=e->ptr;
		uint32_t status=e->status;
		if (++h->head==EVENTS) { h->head=0; h->cycle^=1; }
		wr64(h,h->runtime+0x38,(uintptr_t)&h->event[h->head]|8);
		unsigned type=(control>>10)&63,slot=control>>24,id=(control>>16)&31,code=status>>24;
		if (type==PORT_CHANGE) h->changed=1;
		if (type==COMPLETION && ptr==wanted) { h->slot=slot; return code; }
		if (type!=TRANSFER) continue;
		if (wanted && (ptr==wanted || (id==1 && code!=1 && code!=13))) { h->left=status&0xffffff; return code; }
		for (struct usbdev *d=devices;d<devices+DEVICES;d++)
			for (unsigned i=0;d->hc==&h->host && d->slot==slot && i<d->pipes;i++) {
				struct pipe *p=&d->pipe[i];
				unsigned left=status&0xffffff;
				if (p->id==id) usb_report(d,p,left<p->size ? p->size-left : 0,code!=1 && code!=13);
			}
	}
}
static unsigned complete(struct controller *h,uint64_t ptr)
{
	for (unsigned i=0;i<1000000;i++) {
		unsigned code=events(h,ptr);
		if (code) return code;
		delay(1);
	}
	return 0;
}
static int command(struct controller *h,uint64_t ptr,uint32_t control)
{
	if (!h->base) return 0;
	uint64_t t=push(&h->command,ptr,0,control);
	wr(h,h->doorbell,0);
	unsigned code=complete(h,t);
	if (!code) h->base=h->host.alive=0;
	return code==1;
}
static int reset(struct usbdev *d,struct ring *r,unsigned id)
{
	uint32_t target=d->slot<<24|id<<16;
	return command(host(d),0,RESET_ENDPOINT<<10|target) &&
		command(host(d),(uintptr_t)&r->trb[r->at]|r->cycle,SET_DEQUEUE<<10|target);
}
static int restart(struct usbdev *d,struct pipe *p) { return reset(d,ringof(d,p),p->id); }
static int request(struct usbdev *d,uint64_t packet,unsigned length)
{
	struct ring *r=&room(d)->control;
	push(r,packet,8,SETUP<<10|1u<<6|(length?3u<<16:0));
	if (length) push(r,(uintptr_t)usbbuffer,length,DATA<<10|1u<<16);
	uint64_t t=push(r,0,0,STATUS<<10|1u<<5|(length?0:1u<<16));
	wr(host(d),host(d)->doorbell+4*d->slot,1);
	unsigned code=complete(host(d),t);
	if (code==1 || code==13) return 1;
	reset(d,r,1);
	return 0;
}
static int bulk(struct usbdev *d,struct pipe *p,void *data,unsigned n)
{
	struct controller *h=host(d);
	unsigned code=0;
	uint64_t t=push(ringof(d,p),(uintptr_t)data,n,NORMAL<<10|1u<<5);
	wr(h,h->doorbell+4*d->slot,p->id);
	for (int i=0;i<30 && !code;i++) code=complete(h,t);
	if (code==1 || code==13) return n-h->left;
	if (!code) command(h,0,STOP_ENDPOINT<<10|d->slot<<24|p->id<<16);
	return code==6 && restart(d,p) ? USB_STALLED : USB_FAILED;
}
static uint32_t *context(struct usbdev *d,unsigned i)
{
	return (uint32_t *)(input+i*host(d)->stride);
}
static void prepare(struct usbdev *d,uint32_t added,unsigned entries)
{
	__builtin_memset(input,0,sizeof(input));
	context(d,0)[1]=added;
	context(d,1)[0]=entries<<27|(d->ports?1u<<26:0)|d->speed<<20|d->route;
	context(d,1)[1]=d->ports<<24|d->root<<16;
	context(d,1)[2]=d->translator;
}
static void endpoint(struct usbdev *d,unsigned id,unsigned type,unsigned size,struct ring *r)
{
	uint32_t *c=context(d,id+1);
	c[1]=size<<16|type<<3|3u<<1;
	c[2]=(uint32_t)(uintptr_t)r->trb|1;
	c[4]=type==7?size<<16|size:id==1?8:4096;
}
static int openslot(struct usbdev *d)
{
	struct controller *h=host(d);
	if (!command(h,0,ENABLE_SLOT<<10)) return 0;
	__builtin_memset(room(d),0,sizeof(struct room));
	d->slot=h->slot;
	empty(&room(d)->control);
	h->slots[d->slot]=(uintptr_t)room(d)->context;
	prepare(d,3,1);
	endpoint(d,1,4,d->speed==3?64:d->speed>3?512:8,&room(d)->control);
	return command(h,(uintptr_t)input,ADDRESS_DEVICE<<10|d->slot<<24);
}
static int resize(struct usbdev *d,unsigned size)
{
	prepare(d,2,1);
	endpoint(d,1,4,size,&room(d)->control);
	return command(host(d),(uintptr_t)input,EVALUATE_CONTEXT<<10|d->slot<<24);
}
static int ready(struct usbdev *d)
{
	unsigned last=1;
	uint32_t added=1;
	for (unsigned i=0;i<d->pipes;i++) {
		if (!d->ports) added|=1u<<d->pipe[i].id;
		if (d->pipe[i].id>last) last=d->pipe[i].id;
	}
	prepare(d,added,last);
	for (unsigned i=0;i<d->pipes && !d->ports;i++) {
		struct pipe *p=&d->pipe[i];
		empty(ringof(d,p));
		endpoint(d,p->id,p->protocol!=STORAGE?7:p->id&1?6:2,p->size,ringof(d,p));
		if (p->protocol!=STORAGE) context(d,p->id+1)[0]=p->interval<<16;
	}
	return command(host(d),(uintptr_t)input,CONFIGURE_ENDPOINT<<10|d->slot<<24);
}
static void closeslot(struct usbdev *d)
{
	if (!d->slot) return;
	command(host(d),0,DISABLE_SLOT<<10|d->slot<<24);
	host(d)->slots[d->slot]=0;
}
static void rootport(struct controller *h,unsigned port)
{
	uint32_t off=h->operational+0x3f0+16*port,s;
	delay(100000);
	s=rd(h,off);
	if (!(s&1)) return;
	if (!(s&2)) {
		wr(h,off,(s&PORT_KEEP)|1u<<4);
		if (!settle(h,off,1u<<21,1u<<21)) return;
		delay(10000);
		s=rd(h,off);
	}
	wr(h,off,(s&PORT_KEEP)|PORT_CHANGES);
	if (s&2) usb_attach(&h->host,0,port,(s>>10)&15);
}
static void rescan(struct controller *h)
{
	h->changed=0;
	for (unsigned port=1;port<=h->ports && h->base;port++) {
		uint32_t off=h->operational+0x3f0+16*port,s=rd(h,off);
		if ((s&1)==h->connected[port] && !(s&1u<<17)) continue;
		wr(h,off,(s&PORT_KEEP)|PORT_CHANGES);
		usb_unplug(&h->host,0,port);
		h->connected[port]=s&1;
		if (s&1) rootport(h,port);
	}
}
static void handoff(struct controller *h,uint32_t off)
{
	for (uint32_t next=off;next;off+=next) {
		uint32_t cap=rd(h,off);
		next=(cap>>8&255)*4;
		if ((cap&255)!=1) continue;
		wr(h,off,cap|1u<<24);
		settle(h,off,1u<<16,0);
		wr(h,off+4,(rd(h,off+4)&0x000e1feeu)|0xe0000000u);
	}
}
static int start(struct controller *h,const struct pcidev *dev)
{
	uint32_t lo=pciread(dev,16);
	h->base=lo&~15u;
	if ((lo&6)==4) h->base|=(uint64_t)pciread(dev,20)<<32;
	if ((lo&1) || !h->base || !physical_window(h->base+0xffff,1)) return 0;
	if (dev->vendor==0x8086 && (dev->device==0x1e31 || (dev->device&~0x1080)==0x8c31)) {
		pciwrite(dev,0xd8,pciread(dev,0xdc));
		pciwrite(dev,0xd0,pciread(dev,0xd4));
	}
	pcicommand(dev,6);
	uint32_t shape=rd(h,4),limits=rd(h,8),features=rd(h,16),op;
	op=h->operational=rd(h,0)&255;
	h->doorbell=rd(h,20)&~3u; h->runtime=rd(h,24)&~31u;
	h->ports=shape>>24; h->stride=features&4?64:32;
	handoff(h,(features>>16)*4);
	wr(h,op,rd(h,op)&~1u);
	if (!settle(h,op+4,1,1)) return 0;
	wr(h,op,2);
	if (!settle(h,op,2,0) || !settle(h,op+4,1u<<11,0)) return 0;
	unsigned pages=(limits>>21&31)<<5|limits>>27;
	if (pages>512 || !(rd(h,op+8)&1)) return 0;
	for (unsigned i=0;i<pages;i++) {
		h->scratch[i]=alloc_page();
		if (!h->scratch[i] || (!(features&1) && h->scratch[i]>>32)) return 0;
		__builtin_memset(physical_window(h->scratch[i],0),0,4096);
	}
	if (pages) h->slots[0]=(uintptr_t)h->scratch;
	unsigned slots=shape&255;
	wr(h,op+0x38,slots<DEVICES?slots:DEVICES);
	wr64(h,op+0x30,(uintptr_t)h->slots);
	empty(&h->command);
	wr64(h,op+0x18,(uintptr_t)h->command.trb|1);
	h->cycle=1;
	h->segment.base=(uintptr_t)h->event; h->segment.size=EVENTS;
	wr(h,h->runtime+0x28,1);
	wr64(h,h->runtime+0x38,(uintptr_t)h->event);
	wr64(h,h->runtime+0x30,(uintptr_t)&h->segment);
	wr(h,op,1);
	if (!settle(h,op+4,1,0)) return 0;
	for (unsigned port=1;port<=h->ports;port++) {
		uint32_t off=op+0x3f0+16*port,s=rd(h,off);
		if (!(s&1u<<9)) wr(h,off,(s&PORT_KEEP)|1u<<9);
	}
	delay(100000);
	return 1;
}
static void poll(struct usbhost *host)
{
	struct controller *h=(struct controller *)host;
	events(h,0);
	if (h->changed) rescan(h);
}
struct usbhost *xhci_start(const struct pcidev *d)
{
	if (count==CONTROLLERS) return 0;
	struct controller *h=&controllers[count++];
	h->host=(struct usbhost){openslot,resize,ready,closeslot,request,bulk,listen,restart,poll,start(h,d)};
	h->changed=1;
	return h->host.alive ? &h->host : 0;
}
