#include "u.h"
#include "password.h"
#include "account.h"

struct setup { const char *host, *user, *upass, *rpass, *autostart, *login, *mode, *wall; int may, nopass; uint disk, part, mib; };

static void usage(void)
{
    put(2, "usage: setup-xii [--wizard] [--hostname NAME] [--user NAME]\n"
           "                   [--user-password PW] [--root-password PW]\n"
           "                   [--may] [--may-nopass] [--disk N] [--size MIB]\n"
           "                   [--partition N|free]\n"
           "                   [--wm] [--login] [--resolution auto|WIDTHxHEIGHT]\n"
           "                   [--wallpaper NAME]\n");
}

static const char *const modes[] = { "auto", "800x600", "1024x768", "1280x720", "1280x800", "1280x1024", "1440x900", "1600x900", "1920x1080", "other", 0 };
static const char *const walls[] = { "weave", "white", "black", "graphite", "slate", "navy", "teal", "forest", "wine", "sand", 0 };

static int listed_in(const char *s, const char *const *list)
{
    while (*list && !eq(s, *list)) list++;
    return !!*list;
}

static void copytext(char *d, int cap, const char *s)
{
    int i = 0;
    while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static int nameok(const char *s)
{
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return 0;
    int n = 0;
    for (; *s; s++, n++) {
        if (n >= 31) return 0;
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '-' || *s == '_')) return 0;
    }
    return 1;
}

static int hostok(const char *s)
{
    int n = 0;
    for (; *s; s++, n++) {
        if (n >= 63) return 0;
        if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == '-')) return 0;
    }
    return n > 0;
}

static int readline(char *b, int cap)
{
    return acc_type(b, cap, 0);
}

static int readsecret(char *b, int cap)
{
    int n = acc_type(b, cap, 1);
    put(1, "\n");
    return n;
}

static void askpass(const char *label, char *out, int cap)
{
    char again[128];
    for (;;) {
        put(1, label);
        if (readsecret(out, cap) < 0) { out[0] = 0; return; }
        if (!out[0]) return;
        put(1, "repeat: ");
        if (readsecret(again, sizeof(again)) < 0) again[0] = 0;
        if (eq(out, again)) return;
        put(1, "no match\n");
    }
}

static int yesno(const char *label, int def)
{
    char b[16];
    for (;;) {
        put(1, label);
        if (readline(b, sizeof(b)) < 0) return def;
        if (!b[0]) return def;
        if (b[0] == 'y' || b[0] == 'Y') return 1;
        if (b[0] == 'n' || b[0] == 'N') return 0;
    }
}

static uint digits(const char **s)
{
    uint v = 0;
    while (**s >= '0' && **s <= '9' && v < 100000000) v = v * 10 + *(*s)++ - '0';
    return v;
}

static int modeok(const char *s)
{
    if (eq(s, "auto")) return 1;
    uint w = digits(&s);
    if (*s++ != 'x') return 0;
    uint h = digits(&s);
    return !*s && w >= 640 && h >= 400 && w <= 7680 && h <= 4320;
}

static int haspassword(struct setup *o)
{
    struct account root;
    return o->rpass || o->upass || (acc_find("root", ~0u, &root) == 0 && root.hash[0] == '$');
}

static char *listed(void)
{
    static char *listing;
    free(listing);
    listing = readfile("/kern/partitions", 0);
    return listing ? listing : "";
}

static const char *entry(char **p, uint *disk, uint *part)
{
    const char *s = acc_line(p);
    if (!s) return 0;
    *disk = digits(&s);
    s++;
    *part = *s == 'f' ? INSTALL_FREE : digits(&s);
    while (*s && *s != ' ') s++;
    return s + 1;
}

static int listdisks(uint only, int show)
{
    char *p = listed();
    const char *text;
    uint disk, part;
    int lines = 0;
    while ((text = entry(&p, &disk, &part))) {
        if (only ? part && disk == only : !part) lines++;
        if (!show) continue;
        put(1, part ? "       " : "  ");
        if (part == INSTALL_FREE) put(1, "free"); else number(1, part ? part : disk);
        put(1, "  "); put(1, text); put(1, "\n");
    }
    return lines;
}

static void describe(struct setup *o)
{
    char *p = listed();
    const char *text;
    uint disk, part;
    if (o->part) { put(1, "partition "); number(1, o->part); put(1, " on "); }
    put(1, "disk "); number(1, o->disk);
    while ((text = entry(&p, &disk, &part)))
        if (disk == o->disk && part == o->part) { put(1, " ("); put(1, text); put(1, ")"); }
}

static int biosboot(void)
{
    char *text = readfile("/kern/boot", 0), *p = text, *line;
    int bios = 0;
    while (text && (line = acc_line(&p))) bios |= eq(line, "firmware bios");
    free(text);
    return bios;
}

static int fits(struct setup *o)
{
    return S(INSTALL, o->disk | INSTALL_CHECK, o->part, o->mib);
}

static const char *reason(int r)
{
    return r == -28 ? "not enough space\n" : r == -22 ? "that disk has no partition table XII can use\n" :
        r == -2 ? "no such partition\n" : r == -19 ? "no such disk\n" :
        r == -16 ? "only the live system can install\n" : r == -1 ? "only root can install\n" : "the disk could not be written\n";
}

static uint asknumber(const char *label, uint def, uint max)
{
    char b[16];
    for (;;) {
        put(1, label);
        if (def) { put(1, " ["); number(1, def); put(1, "]"); }
        put(1, ": ");
        if (readline(b, sizeof(b)) < 0) exit(1);
        const char *s = b;
        uint v = digits(&s);
        if (!b[0] && def) return def;
        if (!*s && v && v <= max) return v;
        put(1, "1-"); number(1, max); put(1, "\n");
    }
}

static void askpart(struct setup *o)
{
    if (!listdisks(o->disk, 0)) return;
    o->part = INSTALL_FREE;
    int free = fits(o);
    put(1, "\n  1  erase the whole disk\n  2  keep the partitions and use the free space");
    if (free < 0) put(1, " (not enough)");
    put(1, "\n  3  replace one partition\n");
    uint way = asknumber("choose", free < 0 ? 1 : 2, 3);
    if (way != 2) o->part = way == 1 ? 0 : asknumber("partition to replace", 0, 128);
}

static void askdisk(struct setup *o)
{
    put(1, "disks\n");
    int n = listdisks(0, 1), max;
    if (!n) { put(1, "no disk found\n"); exit(1); }
    put(1, "\n");
    for (;;) {
        o->mib = o->part = 0;
        o->disk = n > 1 ? asknumber("disk to install to", 1, n) : 1;
        askpart(o);
        max = fits(o);
        if (max > 0) break;
        put(1, reason(max));
        if (n == 1 && !listdisks(1, 0)) exit(1);
    }
    for (;;) {
        o->mib = asknumber("system size in MiB", max, max);
        if (fits(o) > 0) break;
        put(1, "too small for the system\n");
    }
}

static const char *choose(const char *label, const char *const *list)
{
    uint n = 0;
    put(1, label); put(1, "\n");
    for (; list[n]; n++) {
        put(1, n % 5 ? "  " : n ? "\n  " : "  ");
        number(1, n + 1); put(1, " "); put(1, list[n]);
    }
    put(1, "\n");
    return list[asknumber("choose", 1, n) - 1];
}

static void askwm(struct setup *o)
{
    static char custom[16];
    put(1, "\nwindow system\n");
    o->autostart = yesno("start it at boot? [Y/n]: ", 1) ? "yes" : "no";
    if (haspassword(o)) o->login = yesno("ask for a name and password at boot? [Y/n]: ", 1) ? "yes" : "no";
    while (eq(o->mode = choose("screen resolution (auto fits most screens)", modes), "other")) {
        put(1, "WIDTHxHEIGHT: ");
        if (readline(custom, sizeof(custom)) > 0 && modeok(custom)) { o->mode = custom; break; }
        put(1, "invalid resolution\n");
    }
    o->wall = choose("background", walls);
}

static void askwifi(void)
{
    struct stat st;
    char *join[] = { "wifi", "join", 0 };
    if (stat("/net/wifi", &st) < 0 || stat("/etc/wifi.conf", &st) == 0) return;
    while (yesno("connect to Wi-Fi? [Y/n]: ", 1)) {
        int status = 1, p = fork();
        if (!p) { exec("/bin/wifi", join, 0); exit(127); }
        if (p > 0) while (S(WAITX, p, &status, 0) == -4);
        if (!status) break;
    }
    put(1, "\n");
}

static void wizard(struct setup *o)
{
    static char host[64], user[33], upass[128], rpass[128];
    askwifi();
    askdisk(o);
    put(1, "\n");
    for (;;) {
        put(1, "hostname [xii]: ");
        if (readline(host, sizeof(host)) < 0 || !host[0]) { copytext(host, sizeof(host), "xii"); break; }
        if (hostok(host)) break;
        put(1, "invalid hostname\n");
    }
    o->host = host;
    put(1, "root password: ");
    askpass("", rpass, sizeof(rpass));
    o->rpass = rpass[0] ? rpass : 0;
    if (yesno("user? [y/N]: ", 0)) {
        for (;;) {
            put(1, "name: ");
            if (readline(user, sizeof(user)) < 0 || !user[0]) { user[0] = 0; break; }
            if (nameok(user)) break;
            put(1, "invalid user name\n");
        }
        if (user[0]) {
            o->user = user;
            put(1, "password: ");
            askpass("", upass, sizeof(upass));
            o->upass = upass[0] ? upass : 0;
            if (yesno("may? [Y/n]: ", 1)) {
                o->may = 1;
                o->nopass = !yesno("may asks for a password? [Y/n]: ", 1);
            }
        }
    }
    askwm(o);
    put(1, "\nhostname: "); put(1, o->host); put(1, "\n");
    put(1, "root password: "); put(1, o->rpass ? "set" : "locked"); put(1, "\n");
    put(1, "user: "); put(1, o->user ? o->user : "none"); put(1, "\n");
    if (o->user) { put(1, "may: "); put(1, o->may ? (o->nopass ? "enabled without password\n" : "enabled\n") : "disabled\n"); }
    put(1, "window system: "); put(1, eq(o->autostart, "yes") ? "starts at boot, " : "started with wm, ");
    put(1, o->mode); put(1, ", "); put(1, o->wall); put(1, "\n");
    put(1, "login at boot: "); put(1, o->login ? o->login : "no"); put(1, "\n");
    put(1, "system: "); number(1, o->mib); put(1, " MiB on disk "); number(1, o->disk); put(1, "\n\n");
    if (o->part != INSTALL_FREE) {
        if (!o->part) put(1, "everything on ");
        describe(o);
        put(1, " will be erased\n");
    }
    if (o->part && biosboot()) put(1, "boot code will be replaced, other systems there stop starting by themselves\n");
    if (!yesno("install? [y/N]: ", 0)) {
        exit(1);
    }
}

static int mkhash(const char *pass, char *out, int cap)
{
    char salt[17];
    pwsalt(salt);
    return pwmkhash(pass, salt, out, cap);
}

static int setkey(const char *key, const char *value)
{
    int n = 0, size;
    if (!value) return 0;
    char *in = readfile("/etc/wm.conf", &size), *p = in, *line;
    char *out = in ? malloc(size + len(key) + len(value) + 8) : 0;
    if (!out) { free(in); return -1; }
    while ((line = acc_line(&p))) {
        int k = 0;
        while (key[k] && line[k] == key[k]) k++;
        if (!key[k] && (line[k] == ' ' || line[k] == '=')) continue;
        acc_put(out, &n, line); out[n++] = '\n';
    }
    acc_put(out, &n, key); acc_put(out, &n, " = "); acc_put(out, &n, value); acc_put(out, &n, "\n");
    int rc = acc_write("/etc/wm.conf", out, n, 0644);
    free(in); free(out);
    return rc;
}

static int setmode(const char *mode)
{
    char text[128];
    int n = 0;
    if (!mode) return 0;
    acc_put(text, &n, "# GRUB Environment Block\ngfxpayload="); acc_put(text, &n, mode);
    acc_put(text, &n, eq(mode, "auto") ? "\n" : "x32,auto\n");
    return acc_write("/boot/grubenv", text, n, 0644);
}

static int configure(struct setup *o)
{
    if (setkey("autostart", o->autostart) < 0 || setkey("login", o->login) < 0 || setmode(o->mode) < 0 ||
        setkey("wallpaper", o->wall) < 0) {
        put(2, "setup-xii: window system settings failed\n"); return -1;
    }
    if (o->host) {
        char line[80];
        int n = 0;
        acc_put(line, &n, o->host); acc_put(line, &n, "\n");
        if (acc_write("/etc/hostname", line, n, 0644) < 0) { put(2, "setup-xii: hostname failed\n"); return -1; }
    }
    if (o->rpass) {
        char hash[160];
        if (mkhash(o->rpass, hash, sizeof(hash)) < 0 || acc_sethash("root", hash) < 0) {
            put(2, "setup-xii: root password failed\n"); return -1;
        }
    }
    if (o->user) {
        uint id = acc_nextid();
        char hash[160];
        if (o->upass) { if (mkhash(o->upass, hash, sizeof(hash)) < 0) { put(2, "setup-xii: password failed\n"); return -1; } }
        else { hash[0] = '*'; hash[1] = 0; }
        if (acc_adduser(o->user, id, hash) < 0) { put(2, "setup-xii: user failed\n"); return -1; }
        char home[96];
        join(home, sizeof(home), "/home", o->user);
        if (S(MKDIR, home, 0755, 0) < 0) { put(2, "setup-xii: home failed\n"); return -1; }
        S(CHOWN, home, id, id);
    }
    if (o->may) {
        char conf[96];
        int n = 0;
        acc_put(conf, &n, o->nopass ? "permit nopass " : "permit "); acc_put(conf, &n, o->user); acc_put(conf, &n, "\n");
        if (acc_write("/etc/may.conf", conf, n, 0644) < 0) { put(2, "setup-xii: may config failed\n"); return -1; }
    }
    return 0;
}

static struct { const char *path; uint mode; char *text; int n; } kept[] = {
    { "/etc/passwd", 0644, 0, 0 }, { "/etc/group", 0644, 0, 0 }, { "/etc/shadow", 0600, 0, 0 }, { "/etc/may.conf", 0644, 0, 0 }
};

static void restore(const char *user)
{
    char home[96];
    for (int i = 0; i < 4; i++)
        if (kept[i].text) acc_write(kept[i].path, kept[i].text, kept[i].n, kept[i].mode);
        else S(UNLINK, kept[i].path, 0, 0);
    if (user && join(home, sizeof(home), "/home", user) == 0) S(RMDIR, home, 0, 0);
}

static int numeric(const char *s, uint *v)
{
    *v = digits(&s);
    return *v && !*s;
}

int main(int ac, char **av)
{
    struct setup o = { 0 };
    int wizardmode = 0;
    for (int i = 1; i < ac; i++) {
        if (eq(av[i], "--hostname") && i + 1 < ac) o.host = av[++i];
        else if (eq(av[i], "--user") && i + 1 < ac) o.user = av[++i];
        else if (eq(av[i], "--user-password") && i + 1 < ac) o.upass = av[++i];
        else if (eq(av[i], "--root-password") && i + 1 < ac) o.rpass = av[++i];
        else if (eq(av[i], "--may")) o.may = 1;
        else if (eq(av[i], "--may-nopass")) { o.may = 1; o.nopass = 1; }
        else if (eq(av[i], "--wizard")) wizardmode = 1;
        else if (eq(av[i], "--wm")) o.autostart = "yes";
        else if (eq(av[i], "--login")) o.login = "yes";
        else if (eq(av[i], "--resolution") && i + 1 < ac && modeok(av[i + 1])) o.mode = av[++i];
        else if (eq(av[i], "--wallpaper") && i + 1 < ac && listed_in(av[i + 1], walls)) o.wall = av[++i];
        else if (eq(av[i], "--disk") && i + 1 < ac && numeric(av[i + 1], &o.disk)) i++;
        else if (eq(av[i], "--size") && i + 1 < ac && numeric(av[i + 1], &o.mib)) i++;
        else if (eq(av[i], "--partition") && i + 1 < ac && eq(av[i + 1], "free")) { o.part = INSTALL_FREE; i++; }
        else if (eq(av[i], "--partition") && i + 1 < ac && numeric(av[i + 1], &o.part) && o.part <= 128) i++;
        else if (eq(av[i], "--help")) { usage(); return 0; }
        else { usage(); return 2; }
    }
    if (o.host && !hostok(o.host)) { put(2, "setup-xii: invalid hostname\n"); return 2; }
    if (o.user && !nameok(o.user)) { put(2, "setup-xii: invalid user name\n"); return 2; }
    if (o.may && !o.user) { put(2, "setup-xii: --may requires --user\n"); return 2; }
    if (o.login && !wizardmode && !haspassword(&o)) { put(2, "setup-xii: --login needs --root-password or --user-password\n"); return 2; }
    if (!wizardmode && ac == 1 && S(ISATTY, 0, 0, 0) > 0) wizardmode = 1;
    if (wizardmode) wizard(&o);
    struct account a;
    if (o.user && acc_find(o.user, ~0u, &a) == 0) { put(2, "setup-xii: user exists\n"); return 1; }
    if (!o.disk) {
        if (listdisks(0, 0) > 1) { put(2, "setup-xii: more than one disk, choose with --disk\n"); return 1; }
        o.disk = 1;
    }
    int r = fits(&o);
    if (r > 0) {
        for (int i = 0; i < 4; i++) kept[i].text = readfile(kept[i].path, &kept[i].n);
        int ready = configure(&o) == 0;
        if (ready) r = S(INSTALL, o.disk, o.part, o.mib);
        if (!ready || r < 0) restore(o.user);
        if (!ready) return 1;
    }
    if (r < 0) { put(2, "setup-xii: "); put(2, reason(r)); return 1; }
    put(1, "XII installed to disk "); number(1, o.disk);
    put(1, ".\n");
    S(UNLINK, "/bin/setup-xii", 0, 0);
    return 0;
}
