#include "u.h"

int len(const char *s)
{
	int n = 0;
	while (s[n])
		n++;
	return n;
}

int cmp(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return (uchar)*a - (uchar)*b;
}

int eq(const char *a, const char *b)
{
	return !cmp(a, b);
}

int send(int f, const void *s, int n)
{
	if (n < 0)
		return -1;
	while (n) {
		int m = write(f, s, n);
		if (m <= 0 || m > n)
			return -1;
		s = (char *)s + m;
		n -= m;
	} return 0;
}

int put(int f, const char *s)
{
	return send(f, s, len(s));
}

void number(int f, uint v)
{
	char buf[16];
	int n = 16;
	do {
		buf[--n] = '0' + v % 10;
		v /= 10;
	} while (v);
	send(f, buf + n, 16 - n);
}

int integer(const char *s)
{
	int v = 0;
	if (!*s)
		return -1;
	while (*s) {
		int d = *s++ - '0';
		if (d < 0 || d > 9 || v > (2147483647 - d) / 10)
			return -1;
		v = v * 10 + d;
	}
	return v;
}

int stream(int in, int out)
{
	char b[4096];
	int n;
	while ((n = read(in, b, sizeof(b))) > 0)
		if (send(out, b, n) < 0)
			return 1;
	return n < 0;
}

int show(const char *s)
{
	int f = open(s, RD);
	if (f < 0)
		return 1;
	int r = stream(f, 1);
	close(f);
	return r;
}


int join(char *d, int cap, const char *a, const char *b)
{
	int n = len(a), m = len(b);
	if (n + m + 2 > cap)
		return -1;
	while (*a)
		*d++ = *a++;
	if (n && d[-1] != '/')
		*d++ = '/';
	while ((*d++ = *b++));
	return 0;
}

int starts(const char *s, const char *prefix)
{
	while (*prefix)
		if (*s++ != *prefix++)
			return 0;
	return 1;
}

int clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

int fmtint(char *d, int v)
{
	char t[12];
	int n = 0;
	if (v < 0) {
		d[0] = '-';
		return 1 + fmtint(d + 1, -v);
	}
	do {
		t[n++] = '0' + v % 10;
		v /= 10;
	} while (v);
	for (int i = 0; i < n; i++)
		d[i] = t[n - 1 - i];
	return n;
}

int copystr(char *d, int cap, const char *s)
{
	int n = 0;
	while (s && s[n] && n < cap - 1) {
		d[n] = s[n];
		n++;
	}
	d[n] = 0;
	return s && s[n] ? -1 : 0;
}

void copybytes(void *d, const void *s, int n)
{
	for (int i = 0; i < n; i++)
		((char *)d)[i] = ((const char *)s)[i];
}

int readn(int f, void *buf, int n)
{
	int used = 0, m;
	while (used < n && (m = read(f, (char *)buf + used, n - used)) > 0)
		used += m;
	return used;
}

int reserve(void *array, int *cap, int need, int size)
{
	void **p = array, *more;
	int next = *cap ? *cap : 32;
	if (need <= *cap)
		return 0;
	while (next < need)
		next *= 2;
	if (!(more = realloc(*p, (unsigned long)next * size)))
		return -1;
	*p = more;
	*cap = next;
	return 0;
}

char *duplicate(const char *s)
{
	int n = len(s) + 1;
	char *d = malloc(n);
	if (d)
		copybytes(d, s, n);
	return d;
}

char *readfile(const char *path, int *size)
{
	int f = open(path, RD), cap = 0, n = 0, m = 0;
	char *s = 0;
	if (f < 0)
		return 0;
	do {
		n += m;
		if (reserve(&s, &cap, n + 1024, 1) < 0) {
			m = -1;
			break;
		}
	} while ((m = read(f, s + n, cap - n - 1)) > 0);
	close(f);
	if (m < 0) {
		free(s);
		return 0;
	}
	s[n] = 0;
	if (size)
		*size = n;
	return s;
}

static int gap(int c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

int readtext(const char *path, char *b, int cap)
{
	int f = open(path, RD);
	if (f < 0)
		return -1;
	int n = read(f, b, cap - 1);
	close(f);
	if (n >= 0) {
		if (n && b[n - 1] == '\n')
			n--;
		b[n] = 0;
	}
	return n;
}
int confline(char **at, char **key, char **value)
{
	char *p = *at, *end = p;
	while (*end && *end != '\n')
		end++;
	*at = *end ? end + 1 : end;
	*end = 0;
	while (gap(*p))
		p++;
	if (!*p || *p == '#')
		return 0;
	*key = p;
	while (*p && !gap(*p) && *p != '=')
		p++;
	if (!*p)
		return -1;
	*p++ = 0;
	while (gap(*p) || *p == '=')
		p++;
	*value = p;
	while (*p && !gap(*p))
		p++;
	if (*p)
		*p++ = 0;
	while (gap(*p))
		p++;
	return *p && *p != '#' ? -1 : 1;
}

void closerest(void)
{
	for (int i = 3; i < 256; i++)
		close(i);
}

int run(char **av, char **ev)
{
	if (!av || !av[0] || !*av[0])
		return -1;
	for (char *s = av[0]; *s; s++)
		if (*s == '/')
			return exec(av[0], av, ev);
	char *path = getenv("PATH");
	if (!path)
		path = "/bin";
	while (1) {
		char dir[128], p[192];
		int n = 0;
		while (*path && *path != ':') {
			if (n == 127)
				return -1;
			dir[n++] = *path++;
		}
		dir[n] = 0;
		if (join(p, sizeof(p), *dir ? dir : ".", av[0]) == 0)
			exec(p, av, ev);
		if (!*path++)
			break;
	}
	return -1;
}
