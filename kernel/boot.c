#include "platform.h"
#include <cpuid.h>

#define PAGE 4096ULL
#define WINDOW (1ULL << 32)
#define CAPACITY 512
#define LOW (1ULL<<30)
#define DIRECT 0x400000
struct span { uint64_t lo, hi; };
struct pool { struct span ranges[CAPACITY]; size_t count; };
static struct pool available, reserved;
static uint64_t phys_limit;
extern char kernel_end[];
extern volatile uint64_t window_pt[];

int serial;
static uint8_t inb(uint16_t port)
{
	uint8_t v;
	asm volatile("inb %w1,%0" : "=a"(v) : "Nd"(port));
	return v;
}
static void outb(uint16_t port,uint8_t v)
{
	asm volatile("outb %0,%w1" :: "a"(v), "Nd"(port));
}
static void serial_start(void)
{
	static const uint8_t setup[][2] = {{1,0},{3,128},{0,1},{1,0},{3,3},{2,7},{4,11}};
	uint8_t kept[2];
	for (int i = 0; i < 2; i++) {
		outb(0x3ff, i ? 0xa5 : 0x5a);
		kept[i] = inb(0x3ff);
	}
	if (kept[0] != 0x5a || kept[1] != 0xa5) return;
	for (size_t i = 0; i < sizeof(setup)/sizeof(*setup); i++) outb(0x3f8+setup[i][0], setup[i][1]);
	serial = 1;
}
void serial_out(char c)
{
	for (unsigned i = 0; serial && i < 65536; i++) {
		if (inb(0x3fd) & 0x20) {
			outb(0x3f8, c);
			return;
		}
	}
}
void serial_byte(char c)
{
	framebuffer_put(c);
	if (c == '\n') serial_byte('\r');
	serial_out(c);
}
char bootlog[4096];
void put(const char *s)
{
	static size_t used;
	for (; *s; serial_byte(*s++)) if (used < sizeof(bootlog)-1) bootlog[used++] = *s;
	framebuffer_flush();
}

void hex(uint64_t value)
{
	char buf[17];
	buf[16] = 0;
	for (int i = 15; i >= 0; i--, value >>= 4)
		buf[i] = "0123456789abcdef"[value & 15];
	put(buf);
}

_Noreturn void fail(const char *why)
{
	put("XII amd64 FAIL ");
	put(why);
	put("\n");
	for (;;) asm volatile("cli; hlt");
}


static void include(struct pool *p, uint64_t lo, uint64_t hi)
{
	if (hi <= lo) return;
	size_t i = 0, end;
	while (i < p->count && p->ranges[i].hi < lo) i++;
	for (end = i; end < p->count && p->ranges[end].lo <= hi; end++) {
		if (p->ranges[end].lo < lo) lo = p->ranges[end].lo;
		if (p->ranges[end].hi > hi) hi = p->ranges[end].hi;
	}
	if (end == i) {
		if (p->count == CAPACITY) fail("range capacity");
		for (size_t j = p->count++; j > i; j--) p->ranges[j] = p->ranges[j-1];
	} else {
		size_t dst = i+1;
		for (size_t j = end; j < p->count; j++) p->ranges[dst++] = p->ranges[j];
		p->count = dst;
	}
	p->ranges[i] = (struct span){lo, hi};
}

static void region(uint64_t base, uint64_t size, int usable)
{
	if (!size || base >= phys_limit) return;
	uint64_t end = size > phys_limit-base ? phys_limit : base+size;
	if (usable) include(&available, (base+PAGE-1)&-PAGE, end&-PAGE);
	else include(&reserved, base&-PAGE, (end+PAGE-1)&-PAGE);
}

struct tag { uint32_t type, size; };
struct entry { uint64_t base, length; uint32_t type, reserved; };
struct mmap_tag { struct tag tag; uint32_t stride, version; };

static void boot_map(uintptr_t addr)
{
	if ((addr & 7) || addr > WINDOW-8) fail("boot pointer");
	size_t size = *(uint32_t *)addr;
	if (size < 16 || size > WINDOW-addr || (size & 7)) fail("boot size");
	region(0, (uintptr_t)kernel_end, 0);
	region(addr, size, 0);
	for (size_t off = 8; off <= size-8;) {
		const struct tag *t = (void *)(addr+off);
		if (t->size < 8 || t->size > size-off) fail("tag size");
		if (!t->type) {
			if (t->size != 8 || off+8 != size) fail("end tag");
			return;
		}
		if (t->type == 8) {
			uint64_t bytes, base = framebuffer_init(t,t->size,phys_limit,&bytes);
			if (base) region(base,bytes,0);
		}
		if (t->type == 1) root_option((const char *)(t+1),t->size-8);
		if (t->type == 2) info_loader((const char *)(t+1),t->size-8);
		if (t->type == 12) info_efi();
		if (t->type == 14 || t->type == 15) firmware_root(t+1,t->size-8);
		if (t->type == 3) {
			const uint32_t *m = (void *)(t+1);
			if (t->size < 16 || m[1] < m[0]) fail("module");
			region(m[0], m[1]-m[0], 0);
			if (t->size==21 && m[1]>m[0] && __builtin_memcmp(m+2,"root",5)==0) ramdisk(m[0],m[1]-m[0]);
		}
		if (t->type == 6) {
			const struct mmap_tag *m = (void *)t;
			if (t->size < sizeof(*m) || m->stride < sizeof(struct entry)
			    || (m->stride & 7) || (t->size-sizeof(*m)) % m->stride) fail("memory map");
			for (size_t j = sizeof(*m); j < t->size; j += m->stride) {
				const struct entry *e = (void *)((uintptr_t)t+j);
				region(e->base, e->length, e->type == 1);
			}
		}
		off += ((size_t)t->size+7)&~7ULL;
	}
	fail("missing end tag");
}

static struct pool free_pages;
static uint64_t total_page_bytes, freed, freed_pages, loose[LOW/PAGE/64], loosest;
#define SHARES (PAGE/sizeof(uint16_t))
static uint16_t **shares;
static int64_t promised;
static uint64_t count_pages(void)
{
	uint64_t pages = 0;
	for (size_t i = 0; i < free_pages.count; i++)
		pages += (free_pages.ranges[i].hi-free_pages.ranges[i].lo)/PAGE;
	return pages;
}

static void init_pages(void)
{
	for (size_t i = 0; i < available.count; i++) {
		struct span a = available.ranges[i];
		for (size_t j = 0; j < reserved.count && a.lo < a.hi; j++) {
			struct span r = reserved.ranges[j];
			if (r.lo >= a.hi) break;
			if (r.hi <= a.lo) continue;
			include(&free_pages, a.lo, r.lo);
			a.lo = r.hi;
		}
		include(&free_pages, a.lo, a.hi);
	}
	total_page_bytes = count_pages() * PAGE;
	uint64_t top = available.ranges[available.count-1].hi/PAGE;
	if (!(shares = alloc_block((top+SHARES-1)/SHARES*sizeof(*shares)))) fail("no memory for page counts");
}
uint64_t free_bytes(void) { return (count_pages()+freed_pages) * PAGE; }
static int spare(uint64_t pages) { return (int64_t)(count_pages()+freed_pages) >= promised+(int64_t)pages; }
void promise(long pages) { promised += pages; }
uint64_t total_bytes(void) { return total_page_bytes; }

static uint64_t *freed_link(uint64_t frame)
{
	window_pt[511] = frame | 3;
	asm volatile("invlpg (%0)" :: "r"(WINDOW+511*PAGE) : "memory");
	return (void *)(WINDOW+511*PAGE);
}
static uint64_t reuse_high(void)
{
	uint64_t frame = freed;
	if (frame) { freed = *freed_link(frame); freed_pages--; }
	return frame;
}
static int is_loose(uint64_t page) { return loose[page/64]>>page%64&1; }
static void take_loose(uint64_t page) { loose[page/64] &= ~(1ULL<<page%64); freed_pages--; }
static uint64_t reuse_low(void)
{
	while (loosest<LOW/PAGE/64 && !loose[loosest]) loosest++;
	if (loosest==LOW/PAGE/64) return 0;
	uint64_t page = loosest*64+__builtin_ctzll(loose[loosest]);
	take_loose(page);
	return page*PAGE;
}
static void *reuse_block(uint64_t pages, uint64_t align)
{
	for (uint64_t at=align;at+pages<=LOW/PAGE;at+=align) {
		uint64_t n = 0;
		while (n<pages && is_loose(at+n)) n++;
		if (n<pages) continue;
		while (n) take_loose(at+--n);
		__builtin_memset((void *)(at*PAGE),0,pages*PAGE);
		return (void *)(at*PAGE);
	}
	return 0;
}
static uint16_t *page_shares(uint64_t frame, int create)
{
	uint64_t n = frame/PAGE;
	uint16_t **table = shares+n/SHARES;
	if (!*table && create && (*table = (uint16_t *)alloc_table())) total_page_bytes -= PAGE;
	return *table ? *table+n%SHARES : NULL;
}
int share_page(uint64_t frame, int lend)
{
	uint16_t *shared = page_shares(frame,1);
	if (!shared || *shared==65535 || (!lend && !spare(1))) return -1;
	++*shared; promised += !lend;
	return 0;
}
uint64_t copy_page(uint64_t frame)
{
	uint16_t *shared = page_shares(frame,0);
	if (!shared || !*shared) return frame;
	promised--;
	frame = alloc_page();
	promised++;
	return frame;
}
void free_page(uint64_t frame)
{
	uint16_t *shared = page_shares(frame,0);
	if (shared && *shared) { --*shared; promised--; return; }
	freed_pages++;
	if (frame >= LOW) { *freed_link(frame) = freed; freed = frame; return; }
	loose[frame/PAGE/64] |= 1ULL<<frame/PAGE%64;
	if (frame/PAGE/64 < loosest) loosest = frame/PAGE/64;
}
uint64_t alloc_table(void)
{
	uint64_t addr=spare(1) ? reuse_low() : 0;
	if (!addr) {
		if (!spare(1) || !free_pages.count || free_pages.ranges[0].lo>=LOW) return 0;
		addr=free_pages.ranges[0].lo;
		if ((free_pages.ranges[0].lo+=PAGE)==free_pages.ranges[0].hi) {
			for (size_t i=1;i<free_pages.count;i++) free_pages.ranges[i-1]=free_pages.ranges[i];
			free_pages.count--;
		}
	}
	void *at=(void *)addr; size_t words=512;
	asm volatile("rep stosq" : "+D"(at),"+c"(words) : "a"(0) : "memory");
	return addr;
}

uint64_t low_page(void)
{
	for (size_t i=0;i<available.count && available.ranges[i].lo<0x9f000;i++) {
		uint64_t at=available.ranges[i].lo<0x8000 ? 0x8000 : available.ranges[i].lo;
		if (at<0x9f000 && at+PAGE<=available.ranges[i].hi) return at;
	}
	return 0;
}
void *alloc_block(uint64_t bytes)
{
	bytes=(bytes+PAGE-1)&-PAGE;
	if (!spare(bytes/PAGE)) return 0;
	uint64_t align=PAGE;
	while (align<bytes) align<<=1;
	for (size_t i=0;i<free_pages.count && free_pages.ranges[i].lo<LOW;i++) {
		struct span *s=free_pages.ranges+i;
		uint64_t at=(s->lo+align-1)&-align,end=s->hi;
		if (at+bytes>end || at+bytes>LOW) continue;
		s->hi=at;
		if (s->lo==at) {
			for (size_t j=i+1;j<free_pages.count;j++) free_pages.ranges[j-1]=free_pages.ranges[j];
			free_pages.count--;
		}
		include(&free_pages,at+bytes,end);
		__builtin_memset((void *)at,0,bytes);
		return (void *)at;
	}
	return reuse_block(bytes/PAGE,align/PAGE);
}

int grow_table(void *table, int *count, size_t size)
{
	uint8_t **old=table;
	uint64_t was=(*count*size+PAGE-1)&-PAGE,now=was ? 2*was : PAGE;
	uint8_t *p=alloc_block(now);
	if (!p) return -12;
	if (was) __builtin_memcpy(p,*old,was);
	for (uint64_t i=0;i<was;i+=PAGE) free_page((uintptr_t)*old+i);
	*old=p; *count=now/size;
	return 0;
}

uint64_t alloc_page(void)
{
	if (!spare(1)) return 0;
	uint64_t frame = reuse_high();
	if (!frame && (!free_pages.count || free_pages.ranges[free_pages.count-1].hi <= LOW)) frame = reuse_low();
	if (frame || !free_pages.count) return frame;
	struct span *s = &free_pages.ranges[free_pages.count-1];
	s->hi -= PAGE;
	if (s->hi == s->lo) free_pages.count--;
	return s->hi;
}


void *physical_window(uint64_t physical, int device)
{
	if (physical >= phys_limit) return NULL;
	if (!device && physical >= DIRECT && physical < LOW) return (void *)physical;
	window_pt[0] = (physical&-PAGE) | 3 | (device ? 0x18 : 0);
	asm volatile("invlpg (%0)" :: "r"(WINDOW) : "memory");
	return (void *)(WINDOW+(physical & (PAGE-1)));
}

void *map_device(uint64_t physical, uint64_t size)
{
	static size_t next = 1;
	uint64_t first = physical&-PAGE;
	size_t pages = (physical-first+size+PAGE-1)/PAGE, slot = next;
	if (!size || physical >= phys_limit || size > phys_limit-physical || pages > 511-next) return NULL;
	for (size_t i = 0; i < pages; i++) window_pt[next++] = (first+i*PAGE) | 0x1b;
	return (void *)(WINDOW+slot*PAGE+(physical-first));
}

void amd64_boot(uintptr_t info)
{
	serial_start();
	unsigned a,b,c,d;
	unsigned bits = 36;
	if (__get_cpuid(0x80000008,&a,&b,&c,&d)) bits = a & 255;
	if (bits < 32 || bits > 52) fail("physical address width");
	phys_limit = 1ULL << bits;
	boot_map(info);
	init_pages();
	framebuffer_text();
	uint64_t pages = count_pages(), frame = alloc_page();
	if (!frame || count_pages()+1 != pages) fail("allocation");
	volatile uint64_t *p = (void *)WINDOW;
	window_pt[0] = frame | 3;
	asm volatile("invlpg (%0)" :: "r"(p) : "memory");
	for (size_t i = 0; i < PAGE/8; i++) p[i] = frame+i;
	for (size_t i = 0; i < PAGE/8; i++) if (p[i] != frame+i) fail("frame access");
	window_pt[0] = 0;
	asm volatile("invlpg (%0)" :: "r"(p) : "memory");
	include(&free_pages, frame, frame+PAGE);
	if (count_pages() != pages) fail("free count");
	put("XII amd64 PASS frame="); hex(frame); put(" pages="); hex(pages); put("\n");
	info_init();
	random_init();
	discover_firmware();
	run_userspace();
}
