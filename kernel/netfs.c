#include "platform.h"
#include "k.h"
#include "nic.h"

enum { ROOT = 1, ETHER, PROTO, CONN = PROTO + 3 };
static const struct { const char *name; int id; } root[] = {
	{ "ether0", ETHER }, { "ip", NIP }, { "route", NROUTE }, { "dns", NDNS },
	{ "tcp", PROTO }, { "udp", PROTO + 1 }, { "icmp", PROTO + 2 }, { "wifi", NWIFI }
}, ether[] = {
	{ "addr", NADDR }, { "status", NSTATUS }, { "stats", NSTATS }, { "type", NTYPE },
	{ "ip", NIP }, { "route", NROUTE }, { "dns", NDNS }
};
static const char *const fields[] = { "ctl", "data", "local", "remote", "status" };
static struct { int kind; uint uid; } conns[NETSLOTS];

int netdir(int slot, int kind, int opening)
{
	conns[slot].kind = opening ? kind : 0;
	conns[slot].uid = task_uid();
	return 0;
}

int net_name(int id, uint64_t index, char *out)
{
	if (id == ROOT && ethernet && index < sizeof(root) / sizeof(*root) - !netwifi())
		return copy(out, root[index].name, 32), 1;
	if (id == ETHER && index < sizeof(ether) / sizeof(*ether))
		return copy(out, ether[index].name, 32), 1;
	if (id >= CONN && index < NFIELDS)
		return copy(out, fields[index], 32), 1;
	if (id >= PROTO && id < CONN) {
		if (!index)
			return copy(out, "clone", 32), 1;
		for (int i = 0; i < NETSLOTS; i++)
			if (conns[i].kind == NTCP + id - PROTO && !--index) {
				if (i > 9)
					*out++ = '0' + i / 10;
				out[0] = '0' + i % 10;
				out[1] = 0;
				return 1;
			}
	}
	return 0;
}

static int child(int id, const char *name)
{
	char entry[32];
	for (uint64_t i = 0; net_name(id, i, entry); i++) {
		if (!eq(entry, name))
			continue;
		if (id == ROOT)
			return root[i].id;
		if (id == ETHER)
			return ether[i].id;
		if (id >= CONN)
			return NEND + (id - CONN) * NFIELDS + i;
		return !i ? NTCP + id - PROTO : CONN + (name[1] ? (name[0] - '0') * 10 + name[1] : name[0]) - '0';
	}
	return -2;
}

int net_type(int id, const char *name)
{
	return child(id, name) < NADDR ? DIR : NET;
}

void net_meta(int id, unsigned *mode, uint32_t *uid)
{
	*uid = 0;
	*mode = id < NADDR ? 0555 : id == NIP || id == NROUTE || id == NDNS || id == NWIFI ? 0644 : 0444;
	if (id >= NEND) {
		*uid = conns[(id - NEND) / NFIELDS].uid;
		*mode = (id - NEND) % NFIELDS < 2 ? 0600 : 0400;
	} else if (id >= CONN && id < NADDR) {
		*uid = conns[id - CONN].uid;
		*mode = 0500;
	}
}

int net_open(const char *path, unsigned need, int bypass, uint32_t uid, uint32_t gid, int *id, int *slot)
{
	unsigned mode;
	uint32_t owner;
	int at = ROOT;
	path += 4;
	while (at > 0) {
		char name[32];
		uint n = 0;
		while (*path == '/')
			path++;
		if (!*path)
			break;
		net_meta(at, &mode, &owner);
		if (at >= NADDR)
			return -20;
		if (file_mode_access(mode, owner, 0, 1, uid, gid))
			return -13;
		while (*path && *path != '/' && n < sizeof(name) - 1)
			name[n++] = *path++;
		name[n] = 0;
		at = child(at, name);
	}
	if (at < 0)
		return at;
	*id = at;
	*slot = -1;
	if (at < NADDR)
		return need & 2 ? -21 : 1;
	if (bypass)
		return 0;
	net_meta(at, &mode, &owner);
	if (file_mode_access(mode, owner, 0, need, uid, gid))
		return -13;
	*slot = netopen(at);
	return *slot == -1 ? -23 : 0;
}
