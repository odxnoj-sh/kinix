#include "bsd.h"
#include "pci.h"

extern void *alloc_block(uint64_t);
extern uint64_t alloc_table(void);
extern void *map_device(uint64_t, uint64_t);
extern void random_fill(void *, size_t);
extern uint64_t kernel_ticks(void);
extern _Noreturn void fail(const char *);
extern void put(const char *);
extern void *file_load(const char *, void *(*)(size_t), size_t *);
extern int msi_vector(void (*)(void));
extern uint32_t cpu_apic(void);
extern void bsd_switch(uint64_t *, uint64_t);
extern void netdrain(void);

const uint8_t etherbroadcastaddr[6] = { 255, 255, 255, 255, 255, 255 }, etheranyaddr[6];

int snprintf(char *out, size_t cap, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(out, cap, fmt, ap);
	va_end(ap);
	return n;
}

int vsnprintf(char *out, size_t cap, const char *fmt, va_list ap)
{
	size_t n = 0;
	for (; *fmt; fmt++) {
		char digits[24], fill = ' ', sign = 0;
		const char *s = digits;
		int width = 0, precision = -1, size = 0, left = 0, len;
		if (*fmt != '%') {
			if (n + 1 < cap)
				out[n] = *fmt;
			n++;
			continue;
		}
		for (fmt++; *fmt == '-' || *fmt == '0' || *fmt == '#'; fmt++)
			if (*fmt == '-')
				left = 1;
			else if (*fmt == '0')
				fill = '0';
		if (*fmt == '*') {
			width = va_arg(ap, int);
			fmt++;
		}
		for (; *fmt >= '0' && *fmt <= '9'; fmt++)
			width = width * 10 + *fmt - '0';
		if (*fmt == '.') {
			precision = 0;
			if (*++fmt == '*') {
				precision = va_arg(ap, int);
				fmt++;
			}
			for (; *fmt >= '0' && *fmt <= '9'; fmt++)
				precision = precision * 10 + *fmt - '0';
		}
		for (; *fmt == 'l' || *fmt == 'z' || *fmt == 'h'; fmt++)
			size += *fmt != 'h';
		if (*fmt == 's') {
			s = va_arg(ap, const char *);
			if (!s)
				s = "(null)";
			for (len = 0; (precision < 0 || len < precision) && s[len]; len++);
		} else if (*fmt == 'c') {
			digits[0] = va_arg(ap, int);
			len = 1;
		} else if (*fmt == '%') {
			digits[0] = '%';
			len = 1;
		} else {
			unsigned base = *fmt == 'd' || *fmt == 'i' || *fmt == 'u' ? 10 : 16;
			uint64_t v;
			if (*fmt == 'p' || size)
				v = va_arg(ap, uint64_t);
			else if (*fmt == 'd' || *fmt == 'i')
				v = va_arg(ap, int);
			else
				v = va_arg(ap, unsigned);
			if ((*fmt == 'd' || *fmt == 'i') && (int64_t)v < 0) {
				sign = '-';
				v = -v;
			}
			char *end = digits + sizeof(digits), *p = end;
			do
				*--p = "0123456789abcdef"[v % base];
			while (v /= base);
			while (end - p < precision && p > digits + 1)
				*--p = '0';
			if (sign && fill == ' ')
				*--p = sign, sign = 0;
			s = p;
			len = end - p;
		}
		if (sign) {
			if (n + 1 < cap)
				out[n] = sign;
			n++;
			width--;
		}
		for (int i = left ? 0 : width - len; i > 0; i--, n++)
			if (n + 1 < cap)
				out[n] = fill;
		for (int i = 0; i < len; i++, n++)
			if (n + 1 < cap)
				out[n] = s[i];
		for (int i = left ? width - len : 0; i > 0; i--, n++)
			if (n + 1 < cap)
				out[n] = ' ';
	}
	if (cap)
		out[n < cap ? n : cap - 1] = 0;
	return n;
}

int printf(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	put(line);
	return n;
}

void bsd_panic(const char *fmt, ...)
{
	static char line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	fail(line);
}

void explicit_bzero(void *p, size_t n)
{
	memset(p, 0, n);
	asm volatile("" :: "r"(p) : "memory");
}

int timingsafe_bcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *x = a, *y = b;
	int diff = 0;
	while (n--)
		diff |= *x++ ^ *y++;
	return diff != 0;
}

struct chunk { uint64_t class, pad; };
static struct chunk *spare[32];

void *malloc(size_t size, int type, int flags)
{
	(void)type;
	unsigned class = 5;
	while (1UL << class < size + sizeof(struct chunk))
		class++;
	if (class >= 32)
		return NULL;
	struct chunk *c = spare[class];
	if (c)
		spare[class] = *(struct chunk **)(c + 1);
	else if (class > 11) {
		if (!(c = alloc_block(1UL << class)))
			return NULL;
	} else {
		char *page = (char *)alloc_table();
		if (!page)
			return NULL;
		for (size_t at = 1UL << class; at < 4096; at += 1UL << class) {
			struct chunk *next = (struct chunk *)(page + at);
			*(struct chunk **)(next + 1) = spare[class];
			spare[class] = next;
		}
		c = (struct chunk *)page;
	}
	c->class = class;
	if (flags & M_ZERO)
		memset(c + 1, 0, size);
	return c + 1;
}

void free(void *p, int type, size_t size)
{
	(void)type;
	(void)size;
	struct chunk *c = p;
	if (!p || !c[-1].class)
		return;
	c--;
	unsigned class = c->class;
	*(struct chunk **)(c + 1) = spare[class];
	spare[class] = c;
}

uint32_t arc4random(void)
{
	uint32_t v;
	random_fill(&v, sizeof(v));
	return v;
}

void arc4random_buf(void *p, size_t n)
{
	random_fill(p, n);
}

uint32_t arc4random_uniform(uint32_t bound)
{
	uint32_t v, floor = bound ? -bound % bound : 0;
	if (bound < 2)
		return 0;
	do
		v = arc4random();
	while (v < floor);
	return v % bound;
}

void getmicrouptime(struct timeval *tv)
{
	tv->tv_sec = kernel_ticks() / 100;
	tv->tv_usec = kernel_ticks() % 100 * 10000;
}

uint64_t getnsecuptime(void)
{
	return kernel_ticks() * 10000000;
}

time_t getuptime(void)
{
	return kernel_ticks() / 100;
}

int ratecheck(struct timeval *last, const struct timeval *gap)
{
	struct timeval now, since;
	getmicrouptime(&now);
	timersub(&now, last, &since);
	if (timerisset(last) && timercmp(&since, gap, <))
		return 0;
	*last = now;
	return 1;
}

#define STACK 32768
struct taskq { uint64_t sp; const volatile void *channel; uint64_t deadline; int timed_out, ready; struct task *first; uint8_t *stack; };
static struct taskq queues[4], *running;
struct taskq *const systq = queues;
static uint64_t host_sp;
static unsigned queue_count = 1;

int tsleep_nsec(const volatile void *channel, int priority, const char *why, uint64_t nsecs)
{
	(void)priority;
	struct taskq *q = running;
	if (!q)
		panic("sleep outside a driver thread: %s", why);
	q->channel = channel;
	q->deadline = nsecs == INFSLP ? INFSLP : kernel_ticks() + nsecs / 10000000 + 1;
	q->timed_out = q->ready = 0;
	bsd_switch(&q->sp, host_sp);
	return q->timed_out ? EWOULDBLOCK : 0;
}

void wakeup(const volatile void *channel)
{
	for (unsigned i = 0; i < queue_count; i++)
		if (queues[i].channel == channel)
			queues[i].channel = NULL, queues[i].ready = 1;
}

static void worker(void)
{
	struct taskq *q = running;
	for (;;) {
		struct task *t = q->first;
		if (!t) {
			tsleep_nsec(q, 0, "idle", INFSLP);
			continue;
		}
		q->first = t->next;
		t->pending = 0;
		t->t_func(t->t_arg);
	}
}

struct taskq *taskq_create(const char *name, unsigned threads, int ipl, unsigned flags)
{
	(void)name, (void)threads, (void)ipl, (void)flags;
	return queue_count < nitems(queues) ? queues + queue_count++ : NULL;
}

void task_set(struct task *t, void (*fn)(void *), void *arg)
{
	*t = (struct task){ fn, arg, NULL, 0 };
}

int task_add(struct taskq *q, struct task *t)
{
	if (t->pending)
		return 0;
	struct task **at = &q->first;
	while (*at)
		at = &(*at)->next;
	t->pending = 1;
	t->next = NULL;
	*at = t;
	if (q->channel == q)
		wakeup(q);
	return 1;
}

int task_del(struct taskq *q, struct task *t)
{
	for (struct task **at = &q->first; *at; at = &(*at)->next)
		if (*at == t) {
			*at = t->next;
			t->pending = 0;
			return 1;
		}
	return 0;
}

void rw_init(struct rwlock *l, const char *name)
{
	(void)name;
	l->held = 0;
}

int rw_enter(struct rwlock *l, int flags)
{
	(void)flags;
	while (l->held)
		tsleep_nsec(l, 0, "rwlock", INFSLP);
	l->held = 1;
	return 0;
}

void rw_exit(struct rwlock *l)
{
	l->held = 0;
	wakeup(l);
}

void refcnt_rele_wake(struct refcnt *r)
{
	if (refcnt_rele(r))
		wakeup(r);
}

void refcnt_finalize(struct refcnt *r, const char *why)
{
	refcnt_rele(r);
	while (r->r_refs)
		tsleep_nsec(r, 0, why, INFSLP);
}

static struct timeout *timeouts;

void timeout_set(struct timeout *t, void (*fn)(void *), void *arg)
{
	*t = (struct timeout){ .fn = fn, .arg = arg };
}

int timeout_del(struct timeout *t)
{
	for (struct timeout **at = &timeouts; *at; at = &(*at)->next)
		if (*at == t) {
			*at = t->next;
			t->pending = 0;
			return 1;
		}
	return 0;
}

int timeout_add(struct timeout *t, int delta)
{
	int again = timeout_del(t);
	t->due = (int)kernel_ticks() + (delta > 0 ? delta : 1);
	t->pending = 1;
	t->next = timeouts;
	timeouts = t;
	return !again;
}

int timeout_add_sec(struct timeout *t, int s)
{
	return timeout_add(t, s * 100);
}

int timeout_add_msec(struct timeout *t, int ms)
{
	return timeout_add(t, (ms + 9) / 10);
}

int timeout_add_usec(struct timeout *t, int us)
{
	return timeout_add(t, (us + 9999) / 10000);
}

static struct ifnet *interfaces[5];
static const char *wanted;
static void *firmware;
static size_t firmware_size;
static void *firmware_space(size_t n)
{
	return malloc(n, M_DEVBUF, M_NOWAIT);
}

void bsd_run(void)
{
	static int busy;
	static uint64_t second;
	if (busy || !interfaces[0])
		return;
	busy = 1;
	ticks = kernel_ticks();
	for (struct timeout *t = timeouts, *next; t; t = next) {
		next = t->next;
		if (ticks - t->due < 0)
			continue;
		timeout_del(t);
		t->fn(t->arg);
		next = timeouts;
	}
	if (kernel_ticks() / 100 != second) {
		second = kernel_ticks() / 100;
		for (unsigned i = 0; i < nitems(interfaces); i++) {
			struct ifnet *ifp = interfaces[i];
			if (ifp && ifp->if_timer && !--ifp->if_timer)
				ifp->if_watchdog(ifp);
		}
	}
	for (int again = 1; again;) {
		again = 0;
		if (wanted) {
			char path[64];
			snprintf(path, sizeof(path), "/usr/share/firmware/%s", wanted);
			firmware = file_load(path, firmware_space, &firmware_size);
			wakeup(&wanted);
			wanted = NULL;
		}
		for (struct taskq *q = queues; q < queues + queue_count; q++) {
			if (!q->stack) {
				if (!(q->stack = alloc_block(STACK)))
					panic("driver stack");
				uint64_t *sp = (uint64_t *)(q->stack + STACK) - 1;
				*--sp = (uint64_t)worker;
				q->sp = (uint64_t)(sp - 6);
				q->ready = 1;
			}
			if (!q->ready && q->channel && kernel_ticks() >= q->deadline)
				q->channel = NULL, q->timed_out = q->ready = 1;
			if (!q->ready)
				continue;
			q->ready = 0;
			running = q;
			bsd_switch(&host_sp, q->sp);
			running = NULL;
			again = 1;
		}
	}
	busy = 0;
}

int loadfirmware(const char *name, u_char **data, size_t *size)
{
	wanted = name;
	tsleep_nsec(&wanted, 0, "firmware", INFSLP);
	*data = firmware;
	*size = firmware_size;
	return firmware ? 0 : ENOENT;
}

void config_mountroot(struct device *dev, void (*fn)(struct device *))
{
	struct task *t = malloc(sizeof(*t), M_DEVBUF, M_ZERO);
	if (!t)
		panic("driver task");
	task_set(t, (void (*)(void *))fn, dev);
	task_add(systq, t);
}

static struct device *device_new(const struct cfattach *ca, const struct cfdriver *driver, struct device *parent)
{
	struct { struct cfdata data; struct device dev; } *d = malloc(sizeof(struct cfdata) + ca->ca_devsize, M_DEVBUF, M_ZERO);
	if (!d)
		return NULL;
	unsigned unit = 0;
	for (unsigned i = 0; i < nitems(interfaces); i++)
		unit += interfaces[i] && !strncmp(interfaces[i]->if_xname, driver->cd_name, strlen(driver->cd_name));
	d->data.cf_driver = driver;
	d->dev.dv_cfdata = &d->data;
	d->dev.dv_parent = parent;
	d->dev.dv_flags = DVF_ACTIVE;
	snprintf(d->dev.dv_xname, sizeof(d->dev.dv_xname), "%s%u", driver->cd_name, unit);
	return &d->dev;
}

struct device *config_found_sm(struct device *parent, void *aux, int (*print)(void *, const char *), int (*match)(struct device *, void *, void *))
{
	extern const struct cfattach rgephy_ca, ukphy_ca;
	extern struct cfdriver rgephy_cd, ukphy_cd;
	(void)print, (void)match;
	int realtek = rgephy_ca.ca_match(parent, NULL, aux);
	const struct cfattach *ca = realtek ? &rgephy_ca : &ukphy_ca;
	struct device *self = device_new(ca, realtek ? &rgephy_cd : &ukphy_cd, parent);
	if (self)
		ca->ca_attach(parent, self, aux);
	return self;
}

static void *clusters[5];

static void *cluster_get(unsigned size)
{
	unsigned order = 0;
	while (order < nitems(clusters) && 4096u << order < size)
		order++;
	if (order == nitems(clusters))
		return NULL;
	void *p = clusters[order];
	if (!p)
		return alloc_block(4096 << order);
	clusters[order] = *(void **)p;
	return p;
}

static void cluster_put(void *p, unsigned size)
{
	unsigned order = 0;
	while (4096u << order < size)
		order++;
	*(void **)p = clusters[order];
	clusters[order] = p;
}

struct mbuf *m_get(int how, int type)
{
	(void)how;
	struct mbuf *m = malloc(sizeof(*m), M_DEVBUF, M_NOWAIT);
	if (!m)
		return NULL;
	memset(m, 0, offsetof(struct mbuf, m_dat));
	m->m_type = type;
	m->m_data = m->m_dat;
	return m;
}

struct mbuf *m_gethdr(int how, int type)
{
	struct mbuf *m = m_get(how, type);
	if (m)
		m->m_flags = M_PKTHDR;
	return m;
}

struct mbuf *m_clget(struct mbuf *m, int how, unsigned size)
{
	(void)how;
	struct mbuf *fresh = m ? m : m_gethdr(how, MT_DATA);
	if (!fresh)
		return NULL;
	struct cluster *c = malloc(sizeof(*c), M_DEVBUF, M_NOWAIT);
	if (!c || !(c->ext_buf = cluster_get(size))) {
		free(c, M_DEVBUF, 0);
		if (!m)
			m_free(fresh);
		return NULL;
	}
	c->refs = 1;
	c->ext_size = size;
	fresh->m_ext_ref = c;
	fresh->m_data = c->ext_buf;
	fresh->m_flags |= M_EXT;
	return fresh;
}

static void unshare(struct cluster *c)
{
	if (--c->refs)
		return;
	cluster_put(c->ext_buf, c->ext_size);
	free(c, M_DEVBUF, 0);
}

struct mbuf *m_free(struct mbuf *m)
{
	struct mbuf *next = m->m_next;
	if (m->m_flags & M_EXT)
		unshare(m->m_ext_ref);
	free(m, M_DEVBUF, 0);
	return next;
}

void m_freem(struct mbuf *m)
{
	while (m)
		m = m_free(m);
}

static char *start_of(struct mbuf *m)
{
	return m->m_flags & M_EXT ? m->m_ext_ref->ext_buf : m->m_dat;
}

static unsigned room_of(struct mbuf *m)
{
	return m->m_flags & M_EXT ? m->m_ext_ref->ext_size : MLEN;
}

static int shared(struct mbuf *m)
{
	return (m->m_flags & M_EXT) && m->m_ext_ref->refs > 1;
}

int m_leadingspace(struct mbuf *m)
{
	return shared(m) ? 0 : m->m_data - start_of(m);
}

int m_trailingspace(struct mbuf *m)
{
	return shared(m) ? 0 : start_of(m) + room_of(m) - (m->m_data + m->m_len);
}

struct mbuf *m_prepend(struct mbuf *m, int len, int how)
{
	if (m_leadingspace(m) >= len) {
		m->m_data -= len;
		m->m_len += len;
	} else {
		struct mbuf *head = m_gethdr(how, m->m_type);
		if (!head) {
			m_freem(m);
			return NULL;
		}
		m_dup_pkthdr(head, m, how);
		m->m_flags &= ~M_PKTHDR;
		head->m_next = m;
		head->m_len = len;
		m_align(head, len);
		m = head;
	}
	m->m_pkthdr.len += len;
	return m;
}

void m_align(struct mbuf *m, int len)
{
	m->m_data = start_of(m) + ((room_of(m) - len) & ~7UL);
}

void m_adj(struct mbuf *head, int len)
{
	struct mbuf *m = head;
	if (!m)
		return;
	if (len >= 0) {
		for (int left = len; m && left > 0; m = m->m_next) {
			int n = min(left, m->m_len);
			m->m_data += n;
			m->m_len -= n;
			left -= n;
			if (head->m_flags & M_PKTHDR)
				head->m_pkthdr.len -= n;
		}
		return;
	}
	int total = 0;
	for (; m; m = m->m_next)
		total += m->m_len;
	int keep = max(total + len, 0) > (unsigned)total ? 0 : total + len;
	if (head->m_flags & M_PKTHDR)
		head->m_pkthdr.len = keep;
	for (m = head; m; m = m->m_next) {
		if ((int)m->m_len > keep)
			m->m_len = keep;
		keep -= m->m_len;
	}
}

void m_cat(struct mbuf *m, struct mbuf *n)
{
	while (m->m_next)
		m = m->m_next;
	m->m_next = n;
}

void m_copydata(struct mbuf *m, int off, int len, void *out)
{
	for (; m && len > 0; m = m->m_next) {
		if (off >= (int)m->m_len) {
			off -= m->m_len;
			continue;
		}
		int n = min(m->m_len - off, len);
		memcpy(out, m->m_data + off, n);
		out = (char *)out + n;
		len -= n;
		off = 0;
	}
	KASSERT(len <= 0);
}

struct mbuf *m_copym(struct mbuf *m, int off, int len, int how)
{
	struct mbuf *head = NULL, **at = &head, *from = m;
	int first = !off && (m->m_flags & M_PKTHDR);
	while (m && off >= (int)m->m_len) {
		off -= m->m_len;
		m = m->m_next;
	}
	for (int left = len; m && left > 0; m = m->m_next) {
		struct mbuf *n = m_get(how, m->m_type);
		if (!n) {
			m_freem(head);
			return NULL;
		}
		n->m_len = min(m->m_len - off, left);
		if (m->m_flags & M_EXT) {
			n->m_ext_ref = m->m_ext_ref;
			n->m_ext_ref->refs++;
			n->m_flags |= M_EXT;
			n->m_data = m->m_data + off;
		} else
			memcpy(n->m_data, m->m_data + off, n->m_len);
		if (left != M_COPYALL)
			left -= n->m_len;
		off = 0;
		*at = n;
		at = &n->m_next;
	}
	if (head && first) {
		m_dup_pkthdr(head, from, how);
		if (len != M_COPYALL)
			head->m_pkthdr.len = len;
	}
	return head;
}

int m_dup_pkthdr(struct mbuf *to, struct mbuf *from, int how)
{
	(void)how;
	to->m_flags = (to->m_flags & M_EXT) | (from->m_flags & ~M_EXT) | M_PKTHDR;
	to->m_pkthdr = from->m_pkthdr;
	return 0;
}

struct mbuf *m_dup_pkt(struct mbuf *m, unsigned adjust, int how)
{
	unsigned len = m->m_pkthdr.len + adjust;
	struct mbuf *n = m_gethdr(how, m->m_type);
	if (!n)
		return NULL;
	if (len > MHLEN && !m_clget(n, how, len)) {
		m_free(n);
		return NULL;
	}
	m_dup_pkthdr(n, m, how);
	n->m_data += adjust;
	n->m_len = m->m_pkthdr.len;
	m_copydata(m, 0, m->m_pkthdr.len, n->m_data);
	return n;
}

int m_defrag(struct mbuf *m, int how)
{
	if (!m->m_next)
		return 0;
	struct mbuf *n = m_dup_pkt(m, 0, how);
	if (!n)
		return ENOBUFS;
	m_freem(m->m_next);
	m->m_next = NULL;
	if (m->m_flags & M_EXT) {
		unshare(m->m_ext_ref);
		m->m_flags &= ~M_EXT;
	}
	if (n->m_flags & M_EXT) {
		m->m_ext_ref = n->m_ext_ref;
		m->m_ext_ref->refs++;
		m->m_flags |= M_EXT;
		m->m_data = n->m_data;
	} else {
		m->m_data = m->m_dat;
		memcpy(m->m_data, n->m_data, n->m_len);
	}
	m->m_len = n->m_len;
	m_freem(n);
	return 0;
}

struct mbuf *m_pullup(struct mbuf *m, int len)
{
	if ((int)m->m_len >= len)
		return m;
	if (m->m_pkthdr.len < len || m_defrag(m, M_NOWAIT)) {
		m_freem(m);
		return NULL;
	}
	return m;
}

struct mbuf *m_split(struct mbuf *m, int at, int how)
{
	struct mbuf *tail = m_copym(m, at, M_COPYALL, how);
	if (!tail)
		return NULL;
	int len = m->m_pkthdr.len - at;
	m_dup_pkthdr(tail, m, how);
	tail->m_pkthdr.len = len;
	m_adj(m, -len);
	return tail;
}

void ml_init(struct mbuf_list *l)
{
	*l = (struct mbuf_list)MBUF_LIST_INITIALIZER();
}

void ml_enqueue(struct mbuf_list *l, struct mbuf *m)
{
	m->m_nextpkt = NULL;
	if (l->ml_tail)
		l->ml_tail->m_nextpkt = m;
	else
		l->ml_head = m;
	l->ml_tail = m;
	l->ml_len++;
}

struct mbuf *ml_dequeue(struct mbuf_list *l)
{
	struct mbuf *m = l->ml_head;
	if (!m)
		return NULL;
	if (!(l->ml_head = m->m_nextpkt))
		l->ml_tail = NULL;
	m->m_nextpkt = NULL;
	l->ml_len--;
	return m;
}

unsigned ml_purge(struct mbuf_list *l)
{
	unsigned n = l->ml_len;
	for (struct mbuf *m; (m = ml_dequeue(l));)
		m_freem(m);
	return n;
}

void mq_init(struct mbuf_queue *q, unsigned limit, int ipl)
{
	(void)ipl;
	ml_init(&q->list);
	q->max = limit;
}

int mq_enqueue(struct mbuf_queue *q, struct mbuf *m)
{
	if (q->list.ml_len >= q->max) {
		m_freem(m);
		return 1;
	}
	ml_enqueue(&q->list, m);
	return 0;
}

struct mbuf *mq_dequeue(struct mbuf_queue *q)
{
	return ml_dequeue(&q->list);
}

int ifq_enqueue(struct ifqueue *q, struct mbuf *m)
{
	if (q->list.ml_len >= IFQ_MAXLEN) {
		m_freem(m);
		return ENOBUFS;
	}
	ml_enqueue(&q->list, m);
	return 0;
}

void if_attach(struct ifnet *ifp)
{
	ifp->if_snd.ifq_if = ifp;
	for (unsigned i = 0; i < nitems(interfaces); i++)
		if (!interfaces[i]) {
			interfaces[i] = ifp;
			ifp->if_index = i + 1;
			return;
		}
}

void if_detach(struct ifnet *ifp)
{
	interfaces[ifp->if_index - 1] = NULL;
}

void if_start(struct ifnet *ifp)
{
	if (ifp->if_qstart)
		ifp->if_qstart(&ifp->if_snd);
	else
		ifp->if_start(ifp);
}

int if_enqueue(struct ifnet *ifp, struct mbuf *m)
{
	int err = ifq_enqueue(&ifp->if_snd, m);
	if (!err)
		if_start(ifp);
	return err;
}

void if_input(struct ifnet *ifp, struct mbuf_list *ml)
{
	for (struct mbuf *m; (m = ml_dequeue(ml));)
		if (ifp->input.ml_len < IFQ_MAXLEN)
			ml_enqueue(&ifp->input, m);
		else
			m_freem(m);
}

int if_setlladdr(struct ifnet *ifp, uint8_t *mac)
{
	memcpy(((struct arpcom *)ifp)->ac_enaddr, mac, 6);
	return 0;
}

void ether_ifattach(struct ifnet *ifp)
{
	ifp->if_hdrlen = ETHER_HDR_LEN;
	ifp->if_mtu = ETHERMTU;
	ifp->if_output = ether_output;
}

void ether_ifdetach(struct ifnet *ifp)
{
	ml_purge(&ifp->input);
}

int ether_ioctl(struct ifnet *ifp, struct arpcom *ac, u_long cmd, caddr_t data)
{
	(void)ifp, (void)ac, (void)cmd, (void)data;
	return ENOTTY;
}

int ether_output(struct ifnet *ifp, struct mbuf *m, struct sockaddr *to, struct rtentry *rt)
{
	(void)to, (void)rt;
	return if_enqueue(ifp, m);
}

void in_delayed_cksum(struct mbuf *m)
{
	(void)m;
	panic("checksum offload was not requested");
}

char *ether_sprintf(uint8_t *a)
{
	static char text[18];
	snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
	return text;
}

uint32_t ether_crc32_le_update(uint32_t crc, const uint8_t *p, size_t n)
{
	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = crc >> 1 ^ (0xedb88320 & -(crc & 1));
	}
	return crc;
}

uint32_t ether_crc32_be(const uint8_t *p, size_t n)
{
	uint32_t crc = ~0u;
	while (n--) {
		uint8_t c = *p++;
		for (int i = 0; i < 8; i++, c >>= 1) {
			unsigned carry = (crc >> 31) ^ (c & 1);
			crc <<= 1;
			if (carry)
				crc = (crc ^ 0x04c11db6) | carry;
		}
	}
	return crc;
}

int bus_dmamap_create(bus_dma_tag_t t, bus_size_t size, int max, bus_size_t part, bus_size_t bound, int flags, bus_dmamap_t *out)
{
	(void)t, (void)size, (void)part, (void)bound, (void)flags;
	bus_dmamap_t map = malloc(sizeof(*map) + max * sizeof(map->dm_segs[0]), M_DEVBUF, M_ZERO);
	if (!map)
		return ENOMEM;
	map->max = max;
	*out = map;
	return 0;
}

void bus_dmamap_destroy(bus_dma_tag_t t, bus_dmamap_t map)
{
	(void)t;
	free(map, M_DEVBUF, 0);
}

int bus_dmamap_load(bus_dma_tag_t t, bus_dmamap_t map, void *p, bus_size_t size, struct proc *proc, int flags)
{
	(void)t, (void)proc, (void)flags;
	map->dm_segs[0] = (bus_dma_segment_t){ (bus_addr_t)p, size };
	map->dm_nsegs = 1;
	map->dm_mapsize = size;
	return 0;
}

int bus_dmamap_load_mbuf(bus_dma_tag_t t, bus_dmamap_t map, struct mbuf *m, int flags)
{
	(void)t, (void)flags;
	map->dm_nsegs = 0;
	map->dm_mapsize = 0;
	for (; m; m = m->m_next) {
		if (!m->m_len)
			continue;
		if (map->dm_nsegs == map->max)
			return EFBIG;
		map->dm_segs[map->dm_nsegs++] = (bus_dma_segment_t){ (bus_addr_t)m->m_data, m->m_len };
		map->dm_mapsize += m->m_len;
	}
	return 0;
}

int bus_dmamem_alloc(bus_dma_tag_t t, bus_size_t size, bus_size_t align, bus_size_t bound, bus_dma_segment_t *seg, int max, int *n, int flags)
{
	(void)t, (void)align, (void)bound, (void)max, (void)flags;
	void *p = alloc_block(size);
	if (!p)
		return ENOMEM;
	*seg = (bus_dma_segment_t){ (bus_addr_t)p, size };
	*n = 1;
	return 0;
}

void bus_dmamem_free(bus_dma_tag_t t, bus_dma_segment_t *seg, int n)
{
	(void)t, (void)seg, (void)n;
}

int bus_dmamem_map(bus_dma_tag_t t, bus_dma_segment_t *seg, int n, size_t size, caddr_t *out, int flags)
{
	(void)t, (void)n, (void)size, (void)flags;
	*out = (caddr_t)seg->ds_addr;
	return 0;
}

pcireg_t pci_conf_read(pci_chipset_tag_t pc, pcitag_t tag, int reg)
{
	(void)pc;
	return pciread(tag, reg);
}

void pci_conf_write(pci_chipset_tag_t pc, pcitag_t tag, int reg, pcireg_t v)
{
	(void)pc;
	pciwrite(tag, reg, v);
}

int pci_get_capability(pci_chipset_tag_t pc, pcitag_t tag, int id, int *off, pcireg_t *value)
{
	if (!(pci_conf_read(pc, tag, 4) & 0x100000))
		return 0;
	int at = pci_conf_read(pc, tag, 0x34) & 0xfc;
	for (int n = 0; at && n < 48; n++) {
		pcireg_t v = pci_conf_read(pc, tag, at);
		if ((v & 255) == (unsigned)id) {
			if (off)
				*off = at;
			if (value)
				*value = v;
			return 1;
		}
		at = v >> 8 & 0xfc;
	}
	return 0;
}

int pci_mapreg_type(pci_chipset_tag_t pc, pcitag_t tag, int reg)
{
	return pci_conf_read(pc, tag, reg) & 7;
}

static char *map_bar(pcitag_t tag, int reg, uint64_t *size)
{
	uint32_t lo = pciread(tag, reg), hi = 0, command = pciread(tag, 4);
	int wide = (lo & 6) == 4;
	if (wide)
		hi = pciread(tag, reg + 4);
	if ((lo & 1) || !(hi | (lo & ~15u)))
		return NULL;
	pciwrite(tag, 4, command & 0xffff & ~3u);
	pciwrite(tag, reg, ~0u);
	uint32_t mask = pciread(tag, reg) & ~15u;
	pciwrite(tag, reg, lo);
	pcicommand(tag, (command & 0xffff) | 6);
	*size = -mask;
	return map_device((uint64_t)hi << 32 | (lo & ~15u), *size);
}

int pci_mapreg_map(struct pci_attach_args *pa, int reg, pcireg_t type, int flags, bus_space_tag_t *tag, bus_space_handle_t *handle, bus_addr_t *base, bus_size_t *size, bus_size_t cap)
{
	(void)flags, (void)cap;
	uint64_t bytes = 0;
	uint32_t bar = pciread(pa->pa_tag, reg);
	char *at = type & 1 ? bar & 1 ? (char *)(uint64_t)(bar & ~3u) : NULL : map_bar(pa->pa_tag, reg, &bytes);
	if (!at)
		return EINVAL;
	if (tag)
		*tag = !(type & 1);
	if (base)
		*base = 0;
	if (size)
		*size = bytes;
	*handle = at;
	return 0;
}

static struct handler { int (*fn)(void *); void *arg; } handlers[5];
static pcitag_t routed;

static void deliver(unsigned i)
{
	handlers[i].fn(handlers[i].arg);
	bsd_run();
	netdrain();
}

static void first(void) { deliver(0); }
static void second(void) { deliver(1); }
static void third(void) { deliver(2); }
static void fourth(void) { deliver(3); }
static void fifth(void) { deliver(4); }

int bsd_interrupt(void *arg)
{
	int seen = 0;
	for (unsigned i = 0; i < nitems(handlers); i++)
		if (handlers[i].fn && handlers[i].arg == arg)
			seen |= handlers[i].fn(arg);
	bsd_run();
	return seen;
}

int pci_intr_map_msix(struct pci_attach_args *pa, int vector, pci_intr_handle_t *ih)
{
	routed = pa->pa_tag;
	return vector || !pci_get_capability(pa->pa_pc, pa->pa_tag, PCI_CAP_MSIX, ih, NULL);
}

int pci_intr_map_msi(struct pci_attach_args *pa, pci_intr_handle_t *ih)
{
	routed = pa->pa_tag;
	return !pci_get_capability(pa->pa_pc, pa->pa_tag, PCI_CAP_MSI, ih, NULL);
}

int pci_intr_map(struct pci_attach_args *pa, pci_intr_handle_t *ih)
{
	routed = pa->pa_tag;
	*ih = 0;
	return 0;
}

const char *pci_intr_string(pci_chipset_tag_t pc, pci_intr_handle_t ih)
{
	return !ih ? "irq" : (pci_conf_read(pc, routed, ih) & 255) == PCI_CAP_MSIX ? "msix" : "msi";
}

void *pci_intr_establish(pci_chipset_tag_t pc, pci_intr_handle_t ih, int level, int (*fn)(void *), void *arg, const char *name)
{
	static void (*const entry[])(void) = { first, second, third, fourth, fifth };
	(void)level, (void)name;
	struct handler *h = handlers;
	while (h < handlers + nitems(handlers) && h->fn)
		h++;
	if (h == handlers + nitems(handlers))
		return NULL;
	*h = (struct handler){ fn, arg };
	if (!ih)
		return h;
	uint32_t where = 0xfee00000 | cpu_apic() << 12;
	int vector = msi_vector(entry[h - handlers]);
	pcireg_t cap = pci_conf_read(pc, routed, ih);
	if (vector < 0)
		return NULL;
	if ((cap & 255) == PCI_CAP_MSIX) {
		uint64_t size;
		pcireg_t table = pci_conf_read(pc, routed, ih + 4);
		char *bar = map_bar(routed, PCI_MAPREG_START + (table & 7) * 4, &size);
		if (!bar)
			return NULL;
		volatile uint32_t *row = (volatile uint32_t *)(bar + (table & ~7u));
		for (unsigned i = 0; i <= (cap >> 16 & 0x7ff); i++) {
			row[i * 4] = where;
			row[i * 4 + 1] = 0;
			row[i * 4 + 2] = vector;
			row[i * 4 + 3] = i != 0;
		}
		pci_conf_write(pc, routed, ih, (cap & ~(1u << 30)) | 1u << 31);
	} else {
		pci_conf_write(pc, routed, ih + 4, where);
		if (cap & 1u << 23)
			pci_conf_write(pc, routed, ih + 8, 0);
		pci_conf_write(pc, routed, ih + (cap & 1u << 23 ? 12 : 8), vector);
		pci_conf_write(pc, routed, ih, (cap & ~(7u << 20)) | 1u << 16);
	}
	pci_conf_write(pc, routed, 4, (pci_conf_read(pc, routed, 4) & 0xffff) | 0x400);
	return h;
}

int pci_matchbyid(struct pci_attach_args *pa, const struct pci_matchid *ids, int n)
{
	for (; n--; ids++)
		if (PCI_VENDOR(pa->pa_id) == ids->pm_vid && PCI_PRODUCT(pa->pa_id) == ids->pm_pid)
			return 1;
	return 0;
}

struct ifnet *bsd_attach(const struct cfattach *ca, const struct cfdriver *driver, const struct pcidev *d)
{
	struct pci_attach_args pa = { .pa_tag = d, .pa_id = d->device << 16 | d->vendor, .pa_class = pciread(d, 8), .pa_bus = d->bus, .pa_device = d->slot, .pa_function = d->fn };
	if (!ca->ca_match(NULL, NULL, &pa))
		return NULL;
	pci_conf_write(0, d, 4, (pci_conf_read(0, d, 4) & 0xffff) | 7);
	struct device *self = device_new(ca, driver, NULL);
	if (!self)
		return NULL;
	printf("%s: %04x:%04x", self->dv_xname, d->vendor, d->device);
	unsigned n = 0;
	while (n < nitems(interfaces) && interfaces[n])
		n++;
	if (n == nitems(interfaces))
		return NULL;
	ca->ca_attach(NULL, self, &pa);
	if (!interfaces[n]) {
		const struct pcidev *b = pcibridge(d);
		printf("%s: failed, bar %08x %08x command %08x bridge %08x %08x\n", self->dv_xname, pciread(d, 16), pciread(d, 20), pciread(d, 4), b ? pciread(b, 4) : 0, b ? pciread(b, 32) : 0);
	}
	return interfaces[n];
}

int bsd_send(struct ifnet *ifp, const void *p, size_t n)
{
	if (!LINK_STATE_IS_UP(ifp->if_link_state) || ifq_len(&ifp->if_snd) >= IFQ_MAXLEN)
		return -1;
	struct mbuf *m = m_clget(NULL, M_DONTWAIT, MCLBYTES);
	if (!m)
		return -1;
	memcpy(m->m_data, p, n);
	m->m_len = m->m_pkthdr.len = n;
	return if_enqueue(ifp, m) ? -1 : (int)n;
}

int bsd_receive(struct ifnet *ifp, void *p, size_t cap)
{
	struct mbuf *m = ml_dequeue(&ifp->input);
	if (!m)
		return 0;
	int n = m->m_pkthdr.len;
	if (n > (int)cap)
		n = -1;
	else
		m_copydata(m, 0, n, p);
	m_freem(m);
	return n;
}
