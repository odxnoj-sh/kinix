#include "platform.h"
#include "k.h"
#include <cpuid.h>

static struct { uint32_t addr,first; } controllers[8];
static size_t count;
static struct { uint32_t gsi; uint16_t flags; } isa[16]={[1]={1,0},[12]={12,0}};
static volatile uint32_t *local;
static int x2;
static uint32_t ids[CPUS];
static size_t found;

void irq_controller(uint32_t addr,uint32_t first)
{
	if (addr && !(addr&4095) && count<8) {
		controllers[count].addr=addr;
		controllers[count++].first=first;
	}
}
void irq_override(unsigned irq,uint32_t gsi,uint16_t flags)
{
	if (irq<16) { isa[irq].gsi=gsi; isa[irq].flags=flags; }
}
static uint32_t io_read(volatile uint32_t *io,unsigned index)
{
	io[0]=index;
	return io[4];
}
static void io_write(volatile uint32_t *io,unsigned index,uint32_t value)
{
	io[0]=index;
	io[4]=value;
}
void cpu_add(uint32_t id)
{
	for (size_t i=0;i<found;i++) if (ids[i]==id) return;
	if (found<CPUS) ids[found++]=id;
}
int cpu_found(unsigned i,uint32_t *id)
{
	if (i>=found) return 0;
	*id=ids[i];
	return 1;
}
static uint32_t apic_read(unsigned reg)
{
	unsigned a,d;
	if (!x2) return local[reg/4];
	asm volatile("rdmsr":"=a"(a),"=d"(d):"c"(0x800+reg/16));
	return a;
}
static void apic_write(unsigned reg,uint32_t value)
{
	if (!x2) local[reg/4]=value;
	else asm volatile("wrmsr"::"a"(value),"d"(0),"c"(0x800+reg/16));
}
uint32_t cpu_apic(void)
{
	return x2 ? apic_read(0x20) : apic_read(0x20)>>24;
}
void cpu_send(uint32_t id,unsigned command)
{
	if (x2) {
		asm volatile("mfence; wrmsr"::"a"(command),"d"(id),"c"(0x830));
		return;
	}
	while (local[0x300/4]&(1u<<12)) asm volatile("pause");
	local[0x310/4]=id<<24;
	local[0x300/4]=command;
}
static uint32_t pm_ticks(void)
{
	uint32_t value;
	asm volatile("inl %w1,%0":"=a"(value):"Nd"(pm_timer));
	return value;
}
void delay(unsigned us)
{
	if (!pm_timer) { while (us--) in(0x80); return; }
	uint32_t start=pm_ticks();
	while (((pm_ticks()-start)&0xffffff)<us*3579ULL/1000) asm volatile("pause");
}
void cpu_start(uint32_t id,uint64_t page,volatile int *started)
{
	if (!x2 && id>254) return;
	cpu_send(id,0x4500);
	delay(10000);
	for (int i=0;i<2 && !*started;i++) {
		cpu_send(id,0x4600|page>>12);
		for (int n=0;n<1000 && !*started;n++) delay(i ? 100 : 1);
	}
}
static uint32_t alarm_rate;
uint64_t tick_cycles;
uint64_t cycles(void)
{
	uint32_t a,d;
	asm volatile("rdtsc":"=a"(a),"=d"(d));
	return (uint64_t)d<<32|a;
}
void timer_cpu(void)
{
	unsigned a,d;
	asm volatile("rdmsr":"=a"(a),"=d"(d):"c"(0x1b));
	if (x2 && (a&0xc00)!=0xc00) asm volatile("wrmsr"::"a"(a|0xc00),"d"(d),"c"(0x1b));
	apic_write(0xf0,0x1ff);
	apic_write(0x80,0);
	if (alarm_rate) { apic_write(0x3e0,3); apic_write(0x320,35); }
}
static uint32_t local_rate(void)
{
	apic_write(0x3e0,3);
	apic_write(0x320,1u<<16);
	uint64_t start=cycles();
	apic_write(0x380,~0u);
	delay(10000);
	uint32_t count=~0u-apic_read(0x390);
	tick_cycles=cycles()-start;
	return count;
}
void timer_alarm(uint64_t ns)
{
	if (alarm_rate) apic_write(0x380,ns*alarm_rate/10000000+1);
}
static int local_timer(void)
{
	if (!pm_timer) return 0;
	uint32_t count=local_rate();
	apic_write(0x320,32|1u<<17);
	apic_write(0x380,count);
	put("timer local\n");
	return count>0;
}
static int timer_works(void)
{
	if (!pm_timer) return 1;
	for (int i=0;i<30;i++) {
		if (apic_read(0x210)&1) return 1;
		delay(1000);
	}
	return 0;
}
static volatile uint32_t *io_pin(unsigned irq,unsigned *index)
{
	for (size_t i=0;i<count;i++) {
		volatile uint32_t *io=physical_window(controllers[i].addr,1);
		if (!io || isa[irq].gsi<controllers[i].first) continue;
		unsigned pin=isa[irq].gsi-controllers[i].first;
		if (pin>((io_read(io,1)>>16)&255) || pin>119) continue;
		*index=0x10+2*pin;
		return io;
	}
	return 0;
}
static uint32_t io_trigger(unsigned irq)
{
	unsigned flags=isa[irq].flags;
	return ((flags&3)==3 ? 1u<<13 : 0)|(((flags>>2)&3)==3 ? 1u<<15 : 0);
}
void irq_route(unsigned irq,unsigned vector)
{
	unsigned index;
	volatile uint32_t *io=io_pin(irq,&index);
	if (!io) return;
	io_write(io,index+1,cpu_apic()<<24);
	io_write(io,index,vector|io_trigger(irq));
}
static void io_quiet(void)
{
	for (size_t i=0;i<count;i++) {
		volatile uint32_t *io=physical_window(controllers[i].addr,1);
		for (unsigned pin=0,last=io ? (io_read(io,1)>>16)&255 : 0;io && pin<=last && pin<120;pin++)
			io_write(io,0x10+2*pin,1u<<16);
	}
}
int timer_start(void)
{
	unsigned a,b,c,d;
	__cpuid(1,a,b,c,d);
	if (!(d&(1u<<9))) return 0;
	asm volatile("rdmsr":"=a"(a),"=d"(d):"c"(0x1b));
	x2=(a&0xc00)==0xc00;
	if (!(a&0x800)) asm volatile("wrmsr"::"a"(a|0x800),"d"(d),"c"(0x1b));
	if (!x2 && !(local=map_device((((uint64_t)d<<32)|a)&0x000ffffffffff000ULL,4096))) return 0;
	timer_cpu();
	out(0x20,0x11); out(0xa0,0x11); out(0x21,48); out(0xa1,56);
	out(0x21,4); out(0xa1,2); out(0x21,1); out(0xa1,1);
	out(0x21,255); out(0xa1,255);
	apic_write(0x350,0x700);
	io_quiet();
	if ((isa[0].flags&3)==2 || ((isa[0].flags>>2)&3)==2) return local_timer();
	unsigned index;
	volatile uint32_t *io=io_pin(0,&index);
	if (io) {
		uint32_t route=32|io_trigger(0);
		io_write(io,index,route|(1u<<16)); io_write(io,index+1,cpu_apic()<<24);
		out(0x43,0x34); out(0x40,11932&255); out(0x40,11932>>8);
		io_write(io,index,route);
		if (timer_works()) {
			if (pm_timer) alarm_rate=local_rate();
			timer_cpu();
			return 1;
		}
		io_write(io,index,route|(1u<<16));
	}
	return local_timer();
}
void timer_ack(void)
{
	apic_write(0xb0,0);
}
void line_ack(unsigned line)
{
	if (line>=8) out(0xa0,0x20);
	out(0x20,0x20);
}

int kbd_ready(void)
{
	usb_poll();
	keyirq();
	return keyready();
}
int kbd_get(void)
{
	kbd_ready();
	return keyget();
}
int mouse_ready(void)
{
	kbd_ready();
	return mouseready();
}
