#include <cpuid.h>
#include "platform.h"

static uint32_t key[8];
static unsigned events;
static int hardware;

static uint32_t rotate(uint32_t x,int n) { return x<<n | x>>(32-n); }
static void quarter(uint32_t *x,int a,int b,int c,int d)
{
	x[a]+=x[b]; x[d]=rotate(x[d]^x[a],16);
	x[c]+=x[d]; x[b]=rotate(x[b]^x[c],12);
	x[a]+=x[b]; x[d]=rotate(x[d]^x[a],8);
	x[c]+=x[d]; x[b]=rotate(x[b]^x[c],7);
}
static void step(uint32_t *out,uint64_t a,uint64_t b)
{
	uint32_t x[16]={0x61707865,0x3320646e,0x79622d32,0x6b206574},y[16];
	__builtin_memcpy(x+4,key,sizeof(key));
	__builtin_memcpy(x+12,&a,8);
	__builtin_memcpy(x+14,&b,8);
	__builtin_memcpy(y,x,sizeof(x));
	for (int i=0;i<10;i++) {
		quarter(x,0,4,8,12); quarter(x,1,5,9,13); quarter(x,2,6,10,14); quarter(x,3,7,11,15);
		quarter(x,0,5,10,15); quarter(x,1,6,11,12); quarter(x,2,7,8,13); quarter(x,3,4,9,14);
	}
	for (int i=0;i<16;i++) x[i]+=y[i];
	__builtin_memcpy(key,x,sizeof(key));
	if (out) __builtin_memcpy(out,x+8,32);
}
static int hardware_word(uint64_t *v)
{
	unsigned char ok;
	int left=10;
	do asm volatile("rdrand %0; setc %1":"=r"(*v),"=qm"(ok)::"cc"); while (!ok && --left);
	return ok;
}
void random_init(void)
{
	unsigned a,b,c,d;
	__cpuid(1,a,b,c,d);
	if (!(c&(1u<<30))) return;
	hardware=1;
	for (int i=0;i<8;i++) {
		uint64_t v;
		if (!hardware_word(&v)) hardware=0;
		else step(0,v,cycles());
	}
}
void random_event(unsigned source)
{
	step(0,cycles(),source);
	if (events<256) events++;
}
void random_mix(const void *p,size_t n)
{
	for (size_t i=0;i<n;i+=8) {
		uint64_t v=0;
		__builtin_memcpy(&v,(const char *)p+i,n-i<8 ? n-i : 8);
		step(0,v,cycles());
	}
}
int random_ready(void) { return hardware || events==256; }
void random_fill(void *p,size_t n)
{
	uint32_t block[8];
	uint64_t v=0;
	if (hardware && hardware_word(&v)) step(0,v,cycles());
	for (size_t i=0;i<n;i+=32) {
		step(block,cycles(),i);
		__builtin_memcpy((char *)p+i,block,n-i<32 ? n-i : 32);
	}
	__builtin_memset(block,0,sizeof(block));
}
