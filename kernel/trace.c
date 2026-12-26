#include "k.h"
const char *sysnames[NCALLS] = {
	CALL_NAMES
};
struct record {
	uint seq, tick, pid, type, a, b, c, d;
};
static struct record ring[80];
static uint seq, head, count, lost, target, owner;
static int pending;
void tracefork(int pid)
{
	if (pending && owner == (uint)curpid()) {
		target = pid;
		pending = 0;
	}
}

void traceend(int pid)
{
	if (owner == (uint)pid) {
		if (target == ~0u)
			owner = 0;
		else
			target = owner = pending = 0;
	}
}
static const char *events[] =
    { "syscall_enter", "syscall_exit", "fork", "exec", "exit", "context_switch", "page_fault",
"irq" };
static uint summary[NCALLS];
void event(int type, uint a, uint b, uint c, uint d)
{
	if (!target || !curpid() || (target != (uint)curpid() && target != 0xffffffff))
		return;
	if(type==TENTER&&a<NCALLS)summary[a]++;
	ring[head] = (struct record) { seq + 1, ticks, curpid(), type, a, b, c, d };
	head = (head + 1) % 80;
	seq++;
	if (count == 80)
		lost++;
	else
		count++;
}

int control(const char *s, int n)
{
	int size = n;
	while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r'))
		n--;
	if (owner && owner != (uint)curpid())
		return -1;
	char cmd[8];
	if (n < 1 || n > 7)
		return -1;
	memcpy(cmd, s, n);
	cmd[n] = 0;
	if (eq(cmd, "off")) {
		target = owner = pending = 0;
		return size;
	}
	if (owner)
		return -1;
	if (eq(cmd, "next")) {
		pending = 1;
		target = 0;
	} else if (eq(cmd, "self"))
		target = curpid();
	else if (eq(cmd, "all"))
		target = ~0u;
	else
		return -1;
	owner = curpid();
	memset(summary,0,sizeof(summary));seq = head = count = lost = 0;
	return size;
}

void traceinfo(struct buf *out)
{
	char *s = out->p;
	int at = out->cap;
	uint omitted = count;
	while (omitted) {
		struct record *r = &ring[(head + 80 - count + omitted - 1) % 80];
		char line[128];
		struct buf linebuf = { line, 0, sizeof(line) };
		struct buf *b = &linebuf;
		num(b, r->seq);
		word(b, " ");
		num(b, r->tick);
		word(b, " ");
		num(b, r->pid);
		word(b, " ");
		word(b, events[r->type]);
		word(b, " ");
		if (r->type <= TRETURN && r->a < NCALLS)
			word(b, sysnames[r->a]);
		else
			num(b, r->a);
		word(b, " ");
		if (r->type == TRETURN && (int)r->b < 0) {
			word(b, "-");
			num(b, 0 - r->b);
		} else
			num(b, r->b);
		word(b, " ");
		num(b, r->c);
		word(b, " ");
		num(b, r->d);
		word(b, "\n");
		if (at - b->n < 64)
			break;
		at -= b->n;
		memcpy(s + at, line, b->n);
		omitted--;
	}
	field(out, "lost", lost);
	field(out, "snapshot_omitted", omitted);
	for (int j = at; j < out->cap; j++)
		s[out->n++] = s[j];
}

void tracesummary(struct buf *b)
{
	for (int i = 1; i < NCALLS; i++)
		if (summary[i])
			field(b, sysnames[i], summary[i]);
}

void tracetarget(struct buf *b)
{
	field(b, "target", target);
}
