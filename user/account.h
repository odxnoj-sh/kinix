#ifndef XII_ACCOUNT_H
#define XII_ACCOUNT_H

struct account {
    char name[33];
    uint uid, gid;
    char home[96], shell[96], hash[160];
};

static inline int acc_write(const char *path, const char *data, int n, uint mode)
{
    char tmp[196];
    if (copystr(tmp, 192, path) < 0) return -1;
    copystr(tmp + len(tmp), 5, ".new");
    S(UNLINK, tmp, 0, 0);
    int f = S(OPENMODE, tmp, WR | CREATE | EXCL, mode);
    if (f < 0) return -1;
    int rc = send(f, data, n);
    if (close(f) < 0 || rc < 0 || S(RENAME, tmp, path, 0) < 0) { S(UNLINK, tmp, 0, 0); return -1; }
    return 0;
}

static inline char *acc_line(char **p)
{
    if (!**p) return 0;
    char *s = *p;
    while (**p && **p != '\n') (*p)++;
    if (**p) { **p = 0; (*p)++; }
    return s;
}

static inline char *acc_tok(char **p)
{
    char *s = *p;
    if (!*s) return 0;
    while (**p && **p != ':' && **p != '\n') (*p)++;
    if (**p) { **p = 0; (*p)++; }
    return s;
}

static inline int acc_find(const char *name, uint uid, struct account *a)
{
    char *pw = readfile("/etc/passwd", 0), *sh, *p = pw;
    if (!pw) return -1;
    int found = 0;
    while (*p) {
        char *line = acc_line(&p), *q = line;
        char *nm = acc_tok(&q), *pwf = acc_tok(&q), *u = acc_tok(&q), *g = acc_tok(&q);
        char *ge = acc_tok(&q), *hm = acc_tok(&q), *sf = acc_tok(&q);
        (void)pwf; (void)ge;
        if (!nm || !u || !g || !hm || !sf) continue;
        int id = integer(u);
        if (id < 0) continue;
        if (name ? !eq(nm, name) : (uint)id != uid) continue;
        a->uid = (uint)id;
        int gid = integer(g);
        a->gid = gid < 0 ? 0 : (uint)gid;
        copystr(a->name, sizeof(a->name), nm);
        copystr(a->home, sizeof(a->home), hm);
        copystr(a->shell, sizeof(a->shell), sf);
        a->hash[0] = 0;
        found = 1;
        break;
    }
    free(pw);
    if (!found) return -1;
    if ((sh = readfile("/etc/shadow", 0))) {
        p = sh;
        while (*p) {
            char *line = acc_line(&p), *q = line;
            char *nm = acc_tok(&q), *h = acc_tok(&q);
            if (nm && h && eq(nm, a->name)) { copystr(a->hash, sizeof(a->hash), h); break; }
        }
        free(sh);
    }
    return 0;
}

static inline void acc_put(char *out, int *o, const char *s)
{
    while (*s) out[(*o)++] = *s++;
}

static inline int acc_sethash(const char *name, const char *hash)
{
    int n, o = 0, found = 0;
    char *in = readfile("/etc/shadow", &n), *p = in;
    char *out = in ? malloc(3 * n + len(hash) + 4) : 0;
    if (!out) { free(in); return -1; }
    while (*p) {
        char *line = acc_line(&p), *q = line;
        char *nm = acc_tok(&q), *h = acc_tok(&q), *rest = q;
        if (!nm) continue;
        int mine = !found && eq(nm, name);
        found |= mine;
        acc_put(out, &o, nm); acc_put(out, &o, ":");
        acc_put(out, &o, mine ? hash : h ? h : ""); acc_put(out, &o, ":");
        acc_put(out, &o, rest); acc_put(out, &o, "\n");
    }
    int rc = found ? acc_write("/etc/shadow", out, o, 0600) : -1;
    free(in); free(out);
    return rc;
}

static inline uint acc_nextid(void)
{
    char *pw = readfile("/etc/passwd", 0), *p = pw;
    uint best = 999;
    if (!pw) return 1000;
    while (*p) {
        char *line = acc_line(&p), *q = line;
        acc_tok(&q); acc_tok(&q);
        char *u = acc_tok(&q);
        int id = u ? integer(u) : -1;
        if (id > 0 && (uint)id > best) best = (uint)id;
    }
    free(pw);
    return best + 1;
}

static inline void acc_putnum(char *out, int *o, uint v)
{
    *o += fmtint(out + *o, v);
}

static inline int acc_append(const char *path, const char *entry, uint mode)
{
    int n = 0;
    struct stat st;
    char *text = readfile(path, &n);
    if (!text && stat(path, &st) == 0) return -1;
    char *out = realloc(text, n + len(entry) + 2);
    if (!out) { free(text); return -1; }
    if (n && out[n-1] != '\n') out[n++] = '\n';
    acc_put(out, &n, entry);
    int rc = acc_write(path, out, n, mode);
    free(out);
    return rc;
}

static inline int acc_adduser(const char *name, uint id, const char *hash)
{
    char user[160], group[80], shadow[256];
    int u = 0, g = 0, s = 0;
    if (len(name) > 32 || len(hash) > 160) return -1;
    acc_put(user, &u, name); acc_put(user, &u, ":x:"); acc_putnum(user, &u, id);
    acc_put(user, &u, ":"); acc_putnum(user, &u, id); acc_put(user, &u, ":"); acc_put(user, &u, name);
    acc_put(user, &u, ":/home/"); acc_put(user, &u, name); acc_put(user, &u, ":/bin/sh\n");
    acc_put(group, &g, name); acc_put(group, &g, ":x:"); acc_putnum(group, &g, id); acc_put(group, &g, ":\n");
    acc_put(shadow, &s, name); acc_put(shadow, &s, ":"); acc_put(shadow, &s, hash); acc_put(shadow, &s, ":0:0:99999:7:::\n");
    user[u] = group[g] = shadow[s] = 0;
    return acc_append("/etc/passwd", user, 0644) < 0 || acc_append("/etc/group", group, 0644) < 0 ? -1 :
        acc_append("/etc/shadow", shadow, 0600);
}

static inline int acc_groups(const char *name, uint gid, uint *ids, int max)
{
    char *gr, *p;
    int n = 0;
    if (max < 1) return 0;
    ids[n++] = gid;
    if (!(gr = p = readfile("/etc/group", 0))) return n;
    while (*p) {
        char *line = acc_line(&p), *q = line;
        char *nm = acc_tok(&q), *pw = acc_tok(&q), *g = acc_tok(&q), *mem = acc_tok(&q);
        (void)nm; (void)pw;
        int id = g ? integer(g) : -1;
        if (id < 0 || (uint)id == gid) continue;
        if (!mem) continue;
        char *s = mem;
        while (*s) {
            char *item = s;
            while (*s && *s != ',') s++;
            if (*s) *s++ = 0;
            if (eq(item, name)) {
                int known = 0;
                for (int i = 0; i < n; i++) if (ids[i] == (uint)id) known = 1;
                if (!known && n < max) ids[n++] = (uint)id;
                break;
            }
        }
    }
    free(gr);
    return n;
}

static inline int acc_type(char *b, int cap, int hidden)
{
    struct mxtermios saved;
    int tty = S(TTYGET, 0, &saved, 0) == 0;
    int echo = tty && !hidden && !(saved.lflag & 2u);
    if (tty && hidden && (saved.lflag & 2u)) {
        struct mxtermios quiet = saved;
        quiet.lflag &= ~2u;
        S(TTYSET, 0, &quiet, 0);
    }
    int n = 0;
    for (;;) {
        char c;
        int r = read(0, &c, 1);
        if (r <= 0) { b[n] = 0; if (!n) n = -1; break; }
        if (c == '\n' || c == '\r') {
            b[n] = 0;
            if (echo) put(1, "\n");
            break;
        }
        if (c == 8 || c == 127) {
            if (n) { n--; if (echo) put(1, "\b \b"); }
            continue;
        }
        if (n < cap - 1) {
            b[n++] = c;
            if (echo) write(1, &c, 1);
        }
    }
    if (tty && hidden && (saved.lflag & 2u)) S(TTYSET, 0, &saved, 0);
    return n;
}

static inline char **acc_become(struct account *a)
{
    static char home[128], user[64], shell[128];
    static char *envp[] = { home, user, shell, "ENV=/etc/shrc", "PATH=/bin:/usr/local/bin", "LANG=C", "TERM=xii", "TMPDIR=/tmp", 0 };
    const char *prefix[] = { "HOME=", "USER=", "SHELL=" };
    const char *value[] = { a->home, a->name, a->shell[0] ? a->shell : "/bin/sh" };
    uint ids[16];
    int n = acc_groups(a->name, a->gid, ids, 16);
    if (S(SETCRED, 1, a->gid, 0) < 0 || S(SETGROUPS, n, ids, 0) < 0 || S(SETCRED, 0, a->uid, 0) < 0) return 0;
    for (int i = 0; i < 3; i++) {
        copystr(envp[i], 32, prefix[i]);
        copystr(envp[i] + len(prefix[i]), i == 1 ? 58 : 121, value[i]);
    }
    return envp;
}

static inline char **acc_login(struct account *a)
{
    static const char *const seat[] = { "/dev/kbd", "/dev/mouse", "/dev/fb", "/dev/mic" };
    for (int i = 0; i < 4; i++) S(CHOWN, seat[i], a->uid, a->gid);
    char **envp = acc_become(a);
    if (envp && S(CHDIR, a->home, 0, 0) < 0) S(CHDIR, "/", 0, 0);
    return envp;
}

#endif
