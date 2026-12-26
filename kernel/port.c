#include "platform.h"
#include "k.h"
#include "nic.h"

uint ticks;
const struct nic *const nics[] = { &em, &em1, &re, &re1, &rtl8139, &wifi, 0 };
extern void bsd_run(void);
int msis;
static void (*msi[4])(void);

int msi_vector(void (*fn)(void))
{
	if (msis == sizeof(msi) / sizeof(*msi))
		return -1;
	msi[msis] = fn;
	return 64 + msis++;
}

void msi_deliver(unsigned n)
{
	msi[n]();
}

void panic(const char *why)
{
	fail(why);
}

uint *page(void)
{
	return (uint *)alloc_table();
}

void *mapio(uint physical, uint size)
{
	return map_device(physical, size);
}

int valid(unsigned long addr, unsigned long n, int write)
{
	return !n || task_accessible(addr, n, write);
}

int ustr(unsigned long addr, char *out, int cap)
{
	for (int i = 0; i < cap; i++) {
		if (!task_accessible(addr + i, 1, 0))
			return -1;
		if (!(out[i] = *(char *)(addr + i)))
			return 0;
	}
	return -1;
}

int retry(void)
{
	return -4096;
}

int retryat(uint until)
{
	(void)until;
	return -4096;
}

void device_tick(void)
{
	ticks = kernel_ticks();
	bsd_run();
	netpoll();
	audiotick();
}

