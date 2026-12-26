#include <inner.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define CARD "/net/wifi"
#define SAVED "/etc/wifi.conf"
#define KNOWN 32
#define KEY 192

struct network { char key[KEY + 1], name[33]; };
typedef uint32_t field[10];

static struct network known[KNOWN];
static int count;
static field prime, one;
static uint32_t prime0;

static void add(field d, const field a, const field b)
{
	field t;
	memcpy(t, a, sizeof(t));
	uint32_t carry = br_i31_add(t, b, 1);
	br_i31_sub(t, prime, carry | NOT(br_i31_sub(t, prime, 0)));
	memcpy(d, t, sizeof(t));
}

static void subtract(field d, const field a, const field b)
{
	field t;
	memcpy(t, a, sizeof(t));
	br_i31_add(t, prime, br_i31_sub(t, b, 1));
	memcpy(d, t, sizeof(t));
}

static void multiply(field d, const field a, const field b)
{
	field t;
	br_i31_montymul(t, a, b, prime, prime0);
	memcpy(d, t, sizeof(t));
}

static void power(field d, const field a, const unsigned char exponent[32])
{
	field t1, t2;
	memmove(d, a, sizeof(field));
	br_i31_from_monty(d, prime, prime0);
	br_i31_modpow(d, exponent, 32, prime, prime0, t1, t2);
	br_i31_to_monty(d, prime);
}

static void load(field d, const unsigned char *bytes, size_t n)
{
	br_i31_decode_reduce(d, bytes, n, prime);
	br_i31_to_monty(d, prime);
}

static void store(unsigned char out[32], const field a)
{
	field t;
	memcpy(t, a, sizeof(t));
	br_i31_from_monty(t, prime, prime0);
	br_i31_encode(out, 32, t);
}

static uint32_t same(const field a, const field b)
{
	field t;
	subtract(t, a, b);
	return br_i31_iszero(t);
}

static void curve(field d, const field x, const field b)
{
	field t, three;
	add(three, one, one);
	add(three, three, one);
	multiply(t, x, x);
	subtract(t, t, three);
	multiply(t, t, x);
	add(d, t, b);
}

static void map(unsigned char point[65], const unsigned char value[48])
{
	static const unsigned char order[32] = {
		0xff,0xff,0xff,0xff,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff };
	static const unsigned char inverse[32] = {
		0xff,0xff,0xff,0xff,0,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xfd };
	static const unsigned char root[32] = {
		0x3f,0xff,0xff,0xff,0xc0,0,0,0,0x40,0,0,0,0,0,0,0,0,0,0,0,0x40 };
	static const unsigned char beta[32] = {
		0x5a,0xc6,0x35,0xd8,0xaa,0x3a,0x93,0xe7,0xb3,0xeb,0xbd,0x55,0x76,0x98,0x86,0xbc,
		0x65,0x1d,0x06,0xb0,0xcc,0x53,0xb0,0xf6,0x3b,0xce,0x3c,0x3e,0x27,0xd2,0x60,0x4b };
	static const unsigned char unit[1] = { 1 }, ten[1] = { 10 }, three[1] = { 3 };
	field u, b, z, a, m, t, x1, x2, g1, g2, y1, y2, zero;
	unsigned char low[32];

	br_i31_decode(prime, order, sizeof(order));
	prime0 = br_i31_ninv31(prime[1]);
	load(one, unit, 1);
	subtract(zero, one, one);
	load(z, ten, 1);
	subtract(z, zero, z);
	load(a, three, 1);
	subtract(a, zero, a);
	load(b, beta, sizeof(beta));
	load(u, value, 48);

	multiply(t, u, u);
	multiply(x2, z, t);
	multiply(m, x2, x2);
	add(m, m, x2);
	power(t, m, inverse);
	add(t, t, one);
	power(x1, a, inverse);
	multiply(x1, x1, b);
	subtract(x1, zero, x1);
	multiply(x1, x1, t);
	multiply(t, z, a);
	power(t, t, inverse);
	multiply(t, t, b);
	br_ccopy(br_i31_iszero(m), x1, t, sizeof(field));
	multiply(x2, x2, x1);
	curve(g1, x1, b);
	curve(g2, x2, b);
	power(y1, g1, root);
	power(y2, g2, root);
	multiply(t, y1, y1);
	uint32_t square = same(t, g1);
	br_ccopy(square, x2, x1, sizeof(field));
	br_ccopy(square, y2, y1, sizeof(field));
	store(low, u);
	store(point + 33, y2);
	subtract(t, zero, y2);
	br_ccopy((low[31] ^ point[64]) & 1, y2, t, sizeof(field));
	point[0] = 4;
	store(point + 1, x2);
	store(point + 33, y2);
}

static int element(unsigned char out[64], const char *name, const char *password)
{
	static const char *const info[] = { "SAE Hash to Element u1 P1", "SAE Hash to Element u2 P2" };
	static const unsigned char unit[1] = { 1 };
	unsigned char point[2][65], value[48];
	for (int i = 0; i < 2; i++) {
		br_hkdf_context hkdf;
		br_hkdf_init(&hkdf, &br_sha256_vtable, name, strlen(name));
		br_hkdf_inject(&hkdf, password, strlen(password));
		br_hkdf_flip(&hkdf);
		br_hkdf_produce(&hkdf, info[i], strlen(info[i]), value, sizeof(value));
		map(point[i], value);
	}
	if (!br_ec_get_default()->muladd(point[0], point[1], 65, unit, 1, unit, 1, BR_EC_secp256r1))
		return -1;
	memcpy(out, point[0] + 1, 64);
	return 0;
}

static void shared(unsigned char out[32], const char *name, const char *password)
{
	br_hmac_key_context key;
	br_hmac_context mac;
	unsigned char block[40], digest[20];
	br_hmac_key_init(&key, &br_sha1_vtable, password, strlen(password));
	for (int part = 0; part < 2; part++) {
		size_t n = strlen(name), keep = part ? 12 : 20;
		memcpy(block, name, n);
		br_enc32be(block + n, part + 1);
		n += 4;
		memset(out + part * 20, 0, keep);
		for (int i = 0; i < 4096; i++) {
			br_hmac_init(&mac, &key, 0);
			br_hmac_update(&mac, block, n);
			br_hmac_out(&mac, digest);
			for (size_t j = 0; j < keep; j++)
				out[part * 20 + j] ^= digest[j];
			memcpy(block, digest, n = sizeof(digest));
		}
	}
}

static int derive(char key[KEY + 1], const char *name, const char *password)
{
	unsigned char raw[96];
	size_t n = strlen(password);
	if (n == 64 && strspn(password, "0123456789abcdef") == 64) {
		strcpy(key, password);
		return 0;
	}
	if (n < 8 || n > 63 || element(raw + 32, name, password))
		return -1;
	shared(raw, name, password);
	for (size_t i = 0; i < sizeof(raw); i++)
		sprintf(key + i * 2, "%02x", raw[i]);
	return 0;
}

static int tell(const char *text)
{
	int fd = open(CARD, O_WRONLY);
	if (fd < 0)
		return -1;
	int bad = write(fd, text, strlen(text)) != (ssize_t)strlen(text);
	return close(fd) || bad ? -1 : 0;
}

static int enter(const struct network *n)
{
	char line[KEY + 48];
	snprintf(line, sizeof(line), "join %s %s", n->key, n->name);
	return tell(line);
}

static void recall(void)
{
	char line[KEY + 48];
	FILE *f = fopen(SAVED, "r");
	if (!f)
		return;
	while (count < KNOWN && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		char *name = strchr(line, ' ');
		if (!name || name - line > KEY || !name[1] || strlen(name + 1) > 32)
			continue;
		*name++ = 0;
		strcpy(known[count].key, line);
		strcpy(known[count++].name, name);
	}
	fclose(f);
}

static int save(void)
{
	int fd = open(SAVED ".new", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	FILE *f = fd < 0 ? 0 : fdopen(fd, "w");
	if (!f)
		return -1;
	for (int i = 0; i < count; i++)
		fprintf(f, "%s %s\n", known[i].key, known[i].name);
	int bad = ferror(f);
	return fclose(f) || bad || rename(SAVED ".new", SAVED) ? -1 : 0;
}

static struct network *find(const char *name)
{
	for (int i = 0; i < count; i++)
		if (!strcmp(known[i].name, name))
			return known + i;
	return 0;
}

static int look(const char *name, char security[8])
{
	char line[128], seen[8], state[24] = "";
	int at, connected = 0;
	FILE *f = fopen(CARD, "r");
	if (!f)
		return -1;
	*security = 0;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		if (!strncmp(line, "state ", 6))
			snprintf(state, sizeof(state), "%s", line + 6);
		int current = !strncmp(line, "network ", 8);
		at = 0;
		if (sscanf(line + 8 * current, "%*s %*s %7s %*s %n", seen, &at) != 1 || !at || strcmp(line + 8 * current + at, name))
			continue;
		strcpy(security, seen);
		connected |= current && !strcmp(state, "connected");
	}
	fclose(f);
	return connected;
}

static int fail(const char *what)
{
	fprintf(stderr, "wifi: %s\n", what);
	return 1;
}

static int choose(char name[33])
{
	struct { char name[33], security[8]; int signal; } list[KNOWN];
	char line[128];
	int n = 0;
	for (int i = 0; i < 40 && (i < 16 || !n); i++) {
		poll(0, 0, 250);
		FILE *f = fopen(CARD, "r");
		if (!f)
			return -1;
		while (fgets(line, sizeof(line), f)) {
			char seen[8];
			int at = 0, signal, k = 0;
			line[strcspn(line, "\n")] = 0;
			if (sscanf(line, "%d%% %*s %7s %*s %n", &signal, seen, &at) != 2 || !at || !line[at] || strlen(line + at) > 32)
				continue;
			while (k < n && strcmp(list[k].name, line + at))
				k++;
			if (k == KNOWN || (k < n && list[k].signal >= signal))
				continue;
			strcpy(list[k].name, line + at);
			strcpy(list[k].security, seen);
			list[k].signal = signal;
			n += k == n;
		}
		fclose(f);
	}
	if (!n)
		return fail("no network in range");
	for (int i = 0; i < n; i++)
		printf("%2d  %3d%%  %-5s  %s\n", i + 1, list[i].signal, list[i].security, list[i].name);
	printf("network: ");
	fflush(stdout);
	int k = fgets(line, sizeof(line), stdin) ? atoi(line) : 0;
	if (k < 1 || k > n)
		return 1;
	strcpy(name, list[k - 1].name);
	return 0;
}

static int status(void)
{
	char line[128];
	FILE *f = fopen(CARD, "r");
	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f))
		fputs(line, stdout);
	return fclose(f);
}

static int ask(char *password, size_t cap)
{
	struct termios old, quiet;
	if (tcgetattr(0, &old))
		return -1;
	quiet = old;
	quiet.c_lflag &= ~ECHO;
	tcsetattr(0, TCSAFLUSH, &quiet);
	fputs("password: ", stdout);
	fflush(stdout);
	char *got = fgets(password, cap, stdin);
	tcsetattr(0, TCSAFLUSH, &old);
	putchar('\n');
	if (!got)
		return -1;
	password[strcspn(password, "\n")] = 0;
	return 0;
}

static int restart(const struct network *joined)
{
	for (int i = 0; i < count; i++)
		if (known + i != joined && enter(known + i))
			return -1;
	return tell("on");
}

static int join(const char *name, const char *given)
{
	struct network wanted = { "-", "" };
	struct network *old = find(name);
	char security[8] = "", password[66];
	int up = 0;
	if (!*name || strlen(name) > 32 || strpbrk(name, "\r\n"))
		return fail("a network name has 1 to 32 characters");
	strcpy(wanted.name, name);
	if (tell("on"))
		return fail("cannot control the card");
	for (int i = 0; i < 40 && !*security; i++) {
		poll(0, 0, 250);
		look(name, security);
	}
	if (!*security)
		return fail("no such network in range");
	if (!strcmp(security, "wep") || !strcmp(security, "wpa") || !strcmp(security, "8021x"))
		return fail("this kind of network security is not supported");
	if (strcmp(security, "open")) {
		if (!given && old)
			strcpy(wanted.key, old->key);
		else {
			if (!given && ask(password, sizeof(password)))
				return fail("no password");
			if (derive(wanted.key, name, given ? given : password))
				return fail("a password has 8 to 63 characters");
		}
	}
	if (!old && count == KNOWN)
		return fail("too many saved networks");
	if (tell("clear") || enter(&wanted) || tell("on"))
		return fail("cannot control the card");
	for (int i = 0; i < 80 && !up; i++) {
		poll(0, 0, 250);
		up = look(name, security) > 0;
	}
	if (!up) {
		tell("clear");
		restart(0);
		return fail(strcmp(wanted.key, "-") ? "wrong password or no answer" : "cannot connect");
	}
	if (!old)
		old = known + count++;
	*old = wanted;
	if (save())
		return fail("cannot save " SAVED);
	if (restart(old))
		return fail("cannot control the card");
	printf("connected to %s\n", name);
	fflush(stdout);
	execl("/bin/dhclient", "dhclient", (char *)0);
	return fail("cannot run dhclient");
}

static int forget(const char *name)
{
	struct network *n = find(name);
	if (!n)
		return fail("not a saved network");
	memmove(n, n + 1, (known + --count - n) * sizeof(*n));
	if (save())
		return fail("cannot save " SAVED);
	return tell("clear") || restart(0) ? fail("cannot control the card") : 0;
}

int main(int argc, char **argv)
{
	const char *command = argc > 1 ? argv[1] : "status";
	if (access(CARD, F_OK))
		return fail("no working wireless card, see /kern/log");
	recall();
	if (!strcmp(command, "status") && argc < 3)
		return status() ? fail("cannot read the card") : 0;
	if (!strcmp(command, "scan") && argc == 2) {
		if (tell("on"))
			return fail("cannot control the card");
		sleep(4);
		return status() ? fail("cannot read the card") : 0;
	}
	if (!strcmp(command, "join") && argc == 2) {
		char name[33];
		setvbuf(stdin, 0, _IONBF, 0);
		if (tell("on"))
			return fail("cannot control the card");
		return choose(name) ? 1 : join(name, 0);
	}
	if (!strcmp(command, "join") && (argc == 3 || argc == 4))
		return join(argv[2], argv[3]);
	if (!strcmp(command, "forget") && argc == 3)
		return forget(argv[2]);
	if (!strcmp(command, "on") && argc == 2 && !count)
		puts("wifi: no saved network");
	if (!strcmp(command, "on") && argc == 2)
		return restart(0) ? fail("cannot control the card") : 0;
	if (!strcmp(command, "off") && argc == 2)
		return tell("off") ? fail("cannot control the card") : 0;
	fputs("usage: wifi [scan | join [NAME [PASSWORD]] | forget NAME | on | off]\n", stderr);
	return 2;
}
