#include "usb.h"

#define CONTROLLERS 8
enum { CLEAR=1, SET=3, PORT_RESET, PORT_POWER=8, NEW_CONNECTION=16, NEW_RESET=20 };
struct usbdev devices[DEVICES];
uint8_t usbbuffer[512] __attribute__((aligned(512)));
static struct usbhost *controllers[CONTROLLERS];
static unsigned count,repeat;
static uint64_t repeat_at;

static const uint8_t scancodes[] = {
	0x1e,0x30,0x2e,0x20,0x12,0x21,0x22,0x23,0x17,0x24,0x25,0x26,0x32,
	0x31,0x18,0x19,0x10,0x13,0x1f,0x14,0x16,0x2f,0x11,0x2d,0x15,0x2c,
	0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,
	0x1c,0x01,0x0e,0x0f,0x39,0x0c,0x0d,0x1a,0x1b,0x2b,0x2b,0x27,0x28,0x29,0x33,0x34,0x35,0x3a,
	0x3b,0x3c,0x3d,0x3e,0x3f,0x40,0x41,0x42,0x43,0x44,0x57,0x58,
	0xb7,0x46,0,0xd2,0xc7,0xc9,0xd3,0xcf,0xd1,0xcd,0xcb,0xd0,0xc8,
	0x45,0xb5,0x37,0x4a,0x4e,0x9c,0x4f,0x50,0x51,0x4b,0x4c,0x4d,0x47,0x48,0x49,0x52,0x53,0x56,0xdd
};
static const uint8_t modifiers[] = { 0x1d,0x2a,0x38,0xdb,0x9d,0x36,0xb8,0xdc };

static void key(unsigned code,int up)
{
	if (!code) return;
	if (code&128) keybyte(0xe0);
	keybyte((code&127)|(up?128:0));
	if (!up) { repeat=code; repeat_at=kernel_ticks()+50; }
	else if (repeat==code) repeat=0;
}
static unsigned scancode(unsigned usage)
{
	return usage>=4 && usage-4<sizeof(scancodes) ? scancodes[usage-4] : 0;
}
static int holds(const uint8_t *report,uint8_t usage)
{
	for (int i=2;i<8;i++) if (report[i]==usage) return 1;
	return 0;
}
static void keyboard(struct pipe *p,const uint8_t *now)
{
	if (now[2]==1) return;
	for (int i=0;i<8;i++)
		if ((now[0]^p->held[0])&(1u<<i)) key(modifiers[i],!(now[0]&(1u<<i)));
	for (int i=2;i<8;i++) if (!holds(now,p->held[i])) key(scancode(p->held[i]),1);
	for (int i=2;i<8;i++) if (!holds(p->held,now[i])) key(scancode(now[i]),0);
	__builtin_memcpy(p->held,now,8);
}
void usb_report(struct usbdev *d,struct pipe *p,unsigned n,int failed)
{
	if (p->protocol==STORAGE) return;
	if (failed) { p->halted=1; return; }
	if (p->protocol==KEYBOARD && n>=8) keyboard(p,p->report);
	if (p->protocol==HUB) d->changed=1;
	if (p->protocol==MOUSE && n>=3)
		mousemove((int8_t)p->report[1],(int8_t)p->report[2],p->report[0]&7,n>3?(int8_t)p->report[3]:0);
	d->hc->listen(d,p);
}
static int request(struct usbdev *d,unsigned type,unsigned name,unsigned value,unsigned index,unsigned length)
{
	return d->hc->request(d,type|name<<8|value<<16|(uint64_t)index<<32|(uint64_t)length<<48,length);
}
int usb_bulk(unsigned dev,int in,void *data,unsigned n)
{
	struct usbdev *d=devices+dev;
	struct pipe *p=d->pipe;
	while (p<d->pipe+d->pipes && (p->protocol!=STORAGE || (p->id&1)!=(unsigned)in)) p++;
	if (!d->hc || !d->hc->alive || p==d->pipe+d->pipes) return USB_FAILED;
	int got=d->hc->bulk(d,p,data,n);
	return got==USB_STALLED && !request(d,2,1,0,p->id>>1|(in?128:0),0) ? USB_FAILED : got;
}
static void describe(struct usbdev *d,unsigned total)
{
	unsigned interface=0,protocol=0;
	for (unsigned at=0;at+7<=total && usbbuffer[at]>=2;at+=usbbuffer[at]) {
		const uint8_t *b=usbbuffer+at;
		if (b[1]==4 && at+9<=total) {
			interface=b[2];
			protocol=0;
			if (!b[3] && b[5]==3 && b[6]==1 && (b[7]==KEYBOARD || b[7]==MOUSE)) protocol=b[7];
			if (!b[3] && b[5]==HUB && d->speed<4) protocol=HUB;
			if (!b[3] && b[5]==STORAGE && b[6]==6 && b[7]==0x50) protocol=STORAGE;
		}
		unsigned size=(b[4]|b[5]<<8)&0x7ff;
		if (b[1]!=5 || !protocol || !size || d->pipes==PIPES) continue;
		if (protocol==STORAGE ? (b[3]&3)!=2 : !(b[2]&128) || (b[3]&3)!=3 || size>64) continue;
		struct pipe *p=&d->pipe[d->pipes++];
		unsigned interval=b[6]?b[6]:1,shift=0;
		while (interval>>(shift+1)) shift++;
		__builtin_memset(p,0,sizeof(*p));
		p->id=(b[2]&15)*2+(b[2]>>7); p->size=size;
		p->interface=interface; p->protocol=protocol;
		p->interval=d->speed>2 ? (interval>16?15:interval-1) : shift+3;
		if (protocol!=STORAGE) protocol=0;
	}
}
static int feature(struct usbdev *hub,unsigned action,unsigned name,unsigned port)
{
	return request(hub,0x23,action,name,port,0);
}
static uint32_t portstatus(struct usbdev *hub,unsigned port)
{
	uint32_t s;
	if (!request(hub,0xa3,0,0,port,4)) return 0;
	__builtin_memcpy(&s,usbbuffer,4);
	return s;
}
static int openhub(struct usbdev *d)
{
	if (!request(d,0xa0,6,0x2900,0,8)) return 0;
	d->ports=usbbuffer[2]<15?usbbuffer[2]:15;
	unsigned power=usbbuffer[5]*2;
	if (!d->hc->ready(d)) return 0;
	for (unsigned port=1;port<=d->ports;port++) feature(d,SET,PORT_POWER,port);
	delay(power*1000);
	d->changed=1;
	return 1;
}
static int configure(struct usbdev *d)
{
	if (!d->hc->open(d)) return 0;
	delay(10000);
	if (!request(d,0x80,6,0x100,0,8)) return 0;
	if (d->speed<3 && usbbuffer[7]!=8 && !d->hc->resize(d,usbbuffer[7])) return 0;
	if (!request(d,0x80,6,0x200,0,9)) return 0;
	unsigned total=usbbuffer[2]|usbbuffer[3]<<8;
	if (total>sizeof(usbbuffer)) total=sizeof(usbbuffer);
	if (!request(d,0x80,6,0x200,0,total)) return 0;
	unsigned value=usbbuffer[5];
	describe(d,total);
	if (!d->pipes || !d->hc->ready(d) || !request(d,0,9,value,0,0)) return 0;
	for (unsigned i=0;i<d->pipes;i++) {
		struct pipe *p=&d->pipe[i];
		if (p->protocol==STORAGE) continue;
		if (p->protocol==HUB) {
			if (!openhub(d)) return 0;
		} else {
			request(d,0x21,11,0,p->interface,0);
			request(d,0x21,10,0,p->interface,0);
		}
		d->hc->listen(d,p);
	}
	return 1;
}
static void detach(struct usbdev *d)
{
	static const uint8_t released[8];
	for (struct usbdev *child=devices;child<devices+DEVICES;child++)
		if (child->hc && child->parent==d) detach(child);
	for (unsigned i=0;i<d->pipes;i++) {
		if (d->pipe[i].protocol==KEYBOARD) keyboard(&d->pipe[i],released);
		if (d->pipe[i].protocol==MOUSE) mousemove(0,0,0,0);
	}
	usbdisk_remove(d-devices);
	d->hc->close(d);
	d->hc=0;
}
void usb_attach(struct usbhost *h,struct usbdev *parent,unsigned port,unsigned speed)
{
	struct usbdev *d=devices;
	while (d<devices+DEVICES && d->hc) d++;
	if (d==devices+DEVICES || (parent && parent->depth==5)) return;
	__builtin_memset(d,0,sizeof(*d));
	d->hc=h; d->speed=speed; d->port=d->root=port;
	if (parent) {
		d->parent=parent; d->root=parent->root; d->depth=parent->depth+1;
		d->route=parent->route|port<<(4*parent->depth);
		if (speed<3) d->translator=parent->speed==3?parent->slot|port<<8:parent->translator;
	}
	if (!configure(d)) { detach(d); return; }
	for (unsigned i=0;i<d->pipes;i++) if (d->pipe[i].protocol==STORAGE) {
		usbdisk_add(d-devices,request(d,0xa1,0xfe,0,d->pipe[i].interface,1)?usbbuffer[0]+1:1);
		return;
	}
}
void usb_unplug(struct usbhost *h,struct usbdev *parent,unsigned port)
{
	for (struct usbdev *d=devices;d<devices+DEVICES;d++)
		if (d->hc==h && d->parent==parent && d->port==port) detach(d);
}
static void hubscan(struct usbdev *hub)
{
	hub->changed=0;
	for (unsigned port=1;port<=hub->ports && hub->hc->alive;port++) {
		uint32_t s=portstatus(hub,port);
		if (!(s>>NEW_CONNECTION&1)) continue;
		feature(hub,CLEAR,NEW_CONNECTION,port);
		usb_unplug(hub->hc,hub,port);
		if (!(s&1)) continue;
		delay(100000);
		feature(hub,SET,PORT_RESET,port);
		for (int i=0;i<50 && !(s>>NEW_RESET&1);i++) { delay(10000); s=portstatus(hub,port); }
		feature(hub,CLEAR,NEW_RESET,port);
		delay(10000);
		if (s&2) usb_attach(hub->hc,hub,port,s&1u<<9?2:s&1u<<10?3:1);
	}
}
int usb_start(void)
{
	static struct usbhost *(*const start[])(const struct pcidev *)={xhci_start,ehci_start};
	for (int kind=0;kind<2;kind++) {
		unsigned class=kind ? 0x0c0320 : 0x0c0330;
		for (const struct pcidev *d=pcifind(class,0);d && count<CONTROLLERS;d=pcifind(class,d))
			if ((controllers[count]=start[kind](d))) { controllers[count]->poll(controllers[count]); count++; }
	}
	return count;
}
void usb_poll(void)
{
	for (unsigned i=0;i<count;i++) if (controllers[i]->alive) controllers[i]->poll(controllers[i]);
	for (struct usbdev *d=devices;d<devices+DEVICES;d++) {
		if (d->hc && d->hc->alive && d->changed) hubscan(d);
		for (unsigned i=0;d->hc && d->hc->alive && i<d->pipes;i++) {
			struct pipe *p=&d->pipe[i];
			if (!p->halted) continue;
			p->halted=0;
			if (d->hc->restart(d,p)) d->hc->listen(d,p);
		}
	}
	usbdisk_poll();
	if (repeat && kernel_ticks()>=repeat_at) {
		if (repeat&128) keybyte(0xe0);
		keybyte(repeat&127);
		repeat_at=kernel_ticks()+3;
	}
}
int usb_present(unsigned protocol)
{
	for (struct usbdev *d=devices;d<devices+DEVICES;d++)
		for (unsigned i=0;d->hc && i<d->pipes;i++)
			if (d->pipe[i].protocol==protocol) return 1;
	return 0;
}
