#include "u.h"
#include "password.h"
#include "account.h"
#include "../font/unicode.h"
#define CMD(n) static int __attribute__((unused)) u_##n(int ac __attribute__((unused)),char **av __attribute__((unused)))
static void nl(void)
{
	put(1, "\n");
}

CMD(sync)
{
	if (ac != 1)
		return 2;
	int f = open("/dev/storectl", WR);
	if (f < 0)
		return 1;
	int rc = send(f, "sync", 4) < 0;
	if (close(f) < 0)
		rc = 1;
	return rc;
}

CMD(cat)
{
	if (ac == 1)
		return stream(0, 1);
	int r = 0;
	for (int i = 1; i < ac; i++)
		r |= eq(av[i], "-") ? stream(0, 1) : show(av[i]);
	return r;
}

static void mode(struct stat *s)
{
	char m[11];
	m[0] = s->type == DIR ? 'd' : s->type == DEV ? 'c' : s->type == LNK ? 'l' : s->type == FIFO ? 'p' : '-';
	for (int i = 0; i < 9; i++)
		m[i + 1] = s->mode & (0400 >> i) ? "rwx"[i % 3] : '-';
	m[10] = 0;
	put(1, m);
}

static void octal(int n)
{
	char b[5];b[4]=0;for(int i=3;i>=0;i--){b[i]='0'+(n&7);n>>=3;}put(1,b);
}
static int statformat(const char *format,const char *path)
{
	struct mxstatx x;struct mxtime t[3];struct account a;char b[5],*p=b;
	if(S(STATX,path,&x,t)<0){put(2,"stat: ");put(2,path);put(2,": failed\n");return 1;}
	for(int i=9;i>=0;i-=3)if(p!=b||x.st.mode>>i||!i)*p++='0'+(x.st.mode>>i&7);
	*p=0;
	for(;*format;format++){
		if(*format!='%'||!format[1]){write(1,format,1);continue;}
		switch(*++format){
		case 'n':put(1,path);break;
		case 's':number(1,x.st.size);break;
		case 'a':put(1,b);break;
		case 'A':mode(&x.st);break;
		case 'F':put(1,x.st.type==DIR?"directory":x.st.type==LNK?"symbolic link":x.st.type==FIFO?"fifo":
			x.st.type==DEV?"character special file":"regular file");break;
		case 'u':number(1,x.uid);break;
		case 'g':number(1,x.gid);break;
		case 'U':put(1,acc_find(0,x.uid,&a)<0?"UNKNOWN":a.name);break;
		case 'h':number(1,x.st.links);break;
		case 'i':number(1,x.st.ino);break;
		case 'X':number(1,t[0].lo);break;
		case 'Y':number(1,t[1].lo);break;
		case 'Z':number(1,t[2].lo);break;
		default:write(1,format,1);
		}
	}
	nl();
	return 0;
}
CMD(stat)
{
	const char *format=ac>3&&eq(av[1],"-c")?av[2]:0;
	int bad=0;
	for(;format&&ac>3;ac--,av++)bad|=statformat(format,av[3]);
	if(format)return bad;
	if(ac!=2){put(2,"usage: stat [-c format] file ...\n");return 2;}
	struct mxstatx x;struct mxtime t[3];
	if(S(STATX,av[1],&x,t)<0){put(2,"stat: ");put(2,av[1]);put(2,": failed\n");return 1;}
	const char *type=x.st.type==DIR?"directory":x.st.type==LNK?"symlink":x.st.type==FIFO?"fifo":"regular";
	put(1,"file ");put(1,av[1]);put(1,"\ntype ");put(1,type);put(1,"\ninode ");number(1,x.st.ino);
	put(1,"\nsize ");number(1,x.st.size);put(1,"\nlinks ");number(1,x.st.links);
	put(1,"\nmode ");octal(x.st.mode);put(1,"\nuid ");number(1,x.uid);put(1,"\ngid ");number(1,x.gid);
	put(1,"\natime ");number(1,t[0].lo);put(1,"\nmtime ");number(1,t[1].lo);put(1,"\nctime ");number(1,t[2].lo);nl();return 0;
}

CMD(tac)
{
	int bad = 0;
	for (int i = 1; i < ac || i == 1; i++) {
		const char *path = ac > 1 && !eq(av[i], "-") ? av[i] : "/dev/fd/0";
		int n;
		char *s = readfile(path, &n);
		if (!s) {
			put(2, "tac: cannot read ");
			put(2, path);
			put(2, "\n");
			bad = 1;
			continue;
		}
		for (int end = n; end > 0;) {
			int at = end - 1;
			while (at && s[at - 1] != '\n')
				at--;
			if (send(1, s + at, end - at) < 0 || (s[end - 1] != '\n' && put(1, "\n") < 0))
				return 1;
			end = at;
		}
		free(s);
	}
	return bad;
}

CMD(mem)
{
	return show("/kern/memory");
}

CMD(uptime)
{
	return show("/kern/uptime");
}


CMD(ps)
{
	int f = open("/proc", RD);
	if (f < 0)
		return 1;
	put(1, "PID COMMAND\n");
	struct dirent60 d;
	while (readdir(f, &d) > 0) {
		char dir[64], p[96], s[512];
		join(dir, 64, "/proc", d.name);
		join(p, 96, dir, "cmdline");
		if (readtext(p, s, sizeof(s)) >= 0) {
			put(1, d.name);
			put(1, " ");
			put(1, s);
			nl();
		}
	}
	close(f);
	return 0;
}

static void hexword(const char *s)
{
	uint n = 0;
	char h[11] = "0x00000000";
	while (*s)
		n = n * 10 + *s++ - '0';
	for (int i = 9; i > 1; i--, n >>= 4)
		h[i] = "0123456789abcdef"[n & 15];
	put(1, h);
}

static int prettytrace(void)
{
	char *text = readfile("/kern/trace", 0), *p = text, *s;
	if (!text)
		return 1;
	while ((s = acc_line(&p))) {
		char *v[8];
		int k = 0;
		while (*s && k < 8) {
			v[k++] = s;
			while (*s && *s != ' ')
				s++;
			if (*s)
				*s++ = 0;
		}
		if (k == 2) {
			put(1, v[0]); put(1, " "); put(1, v[1]); nl();
		} else if (k == 8 && eq(v[3], "syscall_exit")) {
			put(1, v[4]); put(1, " = "); put(1, v[5]); nl();
		} else if (k == 8 && eq(v[3], "syscall_enter")) {
			put(1, v[4]); put(1, "("); hexword(v[5]);
			put(1, ", "); hexword(v[6]);
			put(1, ", "); hexword(v[7]); put(1, ")\n");
		}
	}
	free(text);
	return 0;
}

CMD(trace)
{
	int mode=0,first=1;if(ac>1&&eq(av[1],"-s")){mode=1;first++;}else if(ac>1&&eq(av[1],"-r")){mode=2;first++;}
	if (ac <= first)
		return 2;
	int f = open("/kern/tracectl", WR);
	if (f < 0 || send(f, "next", 4) < 0) {
		if (f >= 0)
			close(f);
		put(2, "trace: unavailable\n");
		return 1;
	}
	int p = fork();
	if (!p) {
		close(f);
		run(av + first, env);
		exit(127);
	}
	int s = 1;
	if (p > 0 && wait(p, &s) >= 0) {
		if (mode==1?show("/kern/tracesummary"):mode==2?show("/kern/trace"):prettytrace())
			s = 1;
	}
	if (send(f, "off", 3) < 0)
		s = 1;
	close(f);
	return s;
}

static char *value(char *s, const char *key)
{
	while (*s) {
		char *p = s;
		int i = 0;
		while (key[i] && key[i] == *p)
			p++, i++;
		if (!key[i] && *p == ' ') {
			char *v = ++p;
			while (*p && *p != '\n')
				p++;
			*p = 0;
			return v;
		}
		while (*s && *s != '\n')
			s++;
		if (*s)
			s++;
	}
	return 0;
}

typedef unsigned long long memval;
#define MEMVAL_MAX (~0ULL)
static int memnumber(const char *s,memval *v)
{
	memval n=0;
	if(!s||!*s)return -1;
	for(;*s;s++){
		unsigned d=*s-'0';
		if(d>9||n>(MEMVAL_MAX-d)/10)return -1;
		n=n*10+d;
	}
	*v=n;return 0;
}
static void memprint(memval v,int unit)
{
	static const char *units[]={"B","KiB","MiB","GiB","TiB"};
	memval scale=1;int u=unit;
	while(u<4&&v/scale>=1024){scale*=1024;u++;}
	memval q=v/scale,r=v%scale;char digits[24];int n=24;
	do{digits[--n]='0'+q%10;q/=10;}while(q);
	send(1,digits+n,24-n);
	if(u){put(1,".");char d=(char)('0'+r*10/scale);send(1,&d,1);}
	put(1," ");put(1,units[u]);
}
CMD(free)
{
	if(ac!=1)return 2;
	char raw[256],a[256],b[256],c[256];memval total,used,avail;
	if(readtext("/kern/memory",raw,sizeof(raw))<0||copystr(a,sizeof(a),raw)<0||copystr(b,sizeof(b),raw)<0||
	   copystr(c,sizeof(c),raw)<0||memnumber(value(a,"total"),&total)<0||
	   memnumber(value(b,"allocated"),&used)<0||memnumber(value(c,"free"),&avail)<0||
	   used>total||avail>total-used)return 1;
	put(1,"total ");memprint(total,0);nl();put(1,"allocated ");memprint(used,0);nl();put(1,"free ");memprint(avail,0);nl();
	return 0;
}
CMD(df)
{
	if(ac!=1)return 2;
	char raw[512],a[512],b[512];memval total,avail;
	if(readtext("/kern/files",raw,sizeof(raw))<0||copystr(a,sizeof(a),raw)<0||copystr(b,sizeof(b),raw)<0||
	   memnumber(value(a,"capacity_kib"),&total)<0||memnumber(value(b,"free_kib"),&avail)<0||avail>total)return 1;
	put(1,"root on ");put(1,value(raw,"device"));put(1,"\ntotal ");memprint(total,1);
	put(1,"\nused ");memprint(total-avail,1);put(1,"\nfree ");memprint(avail,1);nl();
	return 0;
}
static int artwidth(const char *s, int *len)
{
	unsigned char c0 = (unsigned char)*s;
	unsigned cp;
	int need, i;
	if (c0 < 0x80) {
		*len = 1;
		return 1;
	}
	need = c0 >= 0xf0 ? 4 : c0 >= 0xe0 ? 3 : c0 >= 0xc0 ? 2 : 0;
	if (!need) {
		*len = 1;
		return 1;
	}
	cp = c0 & (need == 4 ? 7 : need == 3 ? 0xf : 0x1f);
	for (i = 1; i < need; i++) {
		unsigned char c = (unsigned char)s[i];
		if (!c || (c & 0xc0) != 0x80) {
			*len = 1;
			return 1;
		}
		cp = (cp << 6) | (c & 0x3f);
	}
	if (cp < (need == 4 ? 0x10000U : need == 3 ? 0x800U : 0x80U) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
		*len = 1;
		return 1;
	}
	*len = need;
	return mx_cpwidth(cp);
}

static char *cpuname(char *s)
{
	char *out = s;
	for (char *p = s; p && *p && !starts(p, " w/ ") && !starts(p, " with ") && !starts(p, " @ ");) {
		int mark = starts(p, "(R)") ? 3 : starts(p, "(TM)") ? 4 : 0;
		p += mark;
		if (!mark)
			*out++ = *p++;
	}
	if (s)
		*out = 0;
	return s;
}
CMD(fetch)
{
	int no = ac == 2 && eq(av[1], "-n"), only = ac == 2 && eq(av[1], "-l");
	int vertical = ac == 2 && eq(av[1], "-v");
	if (ac > 1 && !no && !only && !vertical)
		return 2;
	if (only) {
		int f = open("/usr/share/misc/mascot", RD);
		if(f<0)f=open("/usr/share/misc/mascot-default",RD);
        if(f<0)return 1;
        int rc=stream(f,1);close(f);return rc;
	}
	char host[64], vers[64], arch[32], cpu[128], up[96], mem[256], os[64];
	char *v[] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	const char *label[] =
	    { "", "os:", "kernel:", "arch:", "cpu:", "uptime:", "memory:", "shell:", "procs:" };
	char userhost[128];
	char ident[80];char *u=readtext("/kern/identity",ident,80)<0?0:value(ident,"user");
	if (u && readtext("/kern/hostname", host, 64) >= 0 && len(u) + len(host) + 2 <= 128) {
		copystr(userhost, 128, u);
		int n = len(u);
		userhost[n++] = '@';
		copystr(userhost + n, 128 - n, host);
		v[0] = userhost;
	}
	if (readtext("/etc/version", os, 64) >= 0)
		v[1] = os;
	if (readtext("/kern/version", vers, 64) >= 0)
		v[2] = vers;
	if (readtext("/kern/arch", arch, 32) >= 0)
		v[3] = arch;
	if (readtext("/kern/cpu", cpu, 128) >= 0) {
		v[4] = cpuname(value(cpu, "model"));
		if (!v[4])
			v[4] = value(cpu, "vendor");
	}
	if (readtext("/kern/uptime", up, 96) >= 0)
		v[5] = value(up, "seconds");
	if (readtext("/kern/memory", mem, 256) >= 0)
		v[6] = mem;
	v[7] = getenv("SHELL");
	int f = open("/proc", RD), count = 0;
	if (f >= 0) {
		struct dirent60 d;
		while (readdir(f, &d) > 0)
			count++;
		close(f);
		v[8] = "";
	}
	char art[2048];
	int width = 0;
	if (no || (readtext("/usr/share/misc/mascot",art,sizeof(art))<=0 &&
               readtext("/usr/share/misc/mascot-default",art,sizeof(art))<=0))art[0]=0;
	for (char *p = art; *p;) {
		int n = 0;
		while (*p && *p != '\n') {
			int len;
			n += artwidth(p, &len);
			p += len;
		}
		if (n > width)
			width = n;
		if (*p)
			p++;
	}
	if (vertical && *art) {

		for (char *q = art; *q;) {
			char *start = q;
			while (*q && *q != '\n')
				q++;
			send(1, start, q - start);
			nl();
			if (*q)
				q++;
		}
		width = 0;
		art[0] = 0;
	}
	char *p = art;
	for (int i = 0; i < 9 || *p; i++) {
		int n = 0;
		if (i >= 2) {
			if (*p) {
				put(1, " ");
				n++;
			}
			while (*p && *p != '\n') {
				int len, w = artwidth(p, &len);
				send(1, p, len);
				p += len;
				n += w;
			}
			if (*p)
				p++;
		}
		if (i < 9 && v[i]) {
			if (width)
				while (n++ < width + 4)
					put(1, " ");
			put(1, label[i]);
			if (i) {
				for (int j = len(label[i]); j < 8; j++)
					put(1, " ");
			}
			if (i == 8)
				number(1, count);
			else if(i==6){char duplicate[256];copystr(duplicate,256,mem);char*a=value(duplicate,"allocated"),*t=value(mem,"total");memval used,all;if(!memnumber(a,&used)&&!memnumber(t,&all)){memprint(used,0);put(1," / ");memprint(all,0);}}
 else put(1, v[i]);
			if (i == 5)
				put(1, " s");

		}
		nl();
	}
	return 0;
}

CMD(id)
{
    uint uid = (uint)S(GETCRED, 2, 0, 0), gid = (uint)S(GETCRED, 3, 0, 0);
    uint euid = (uint)S(GETCRED, 0, 0, 0), egid = (uint)S(GETCRED, 1, 0, 0);
    struct account a;
    if (ac == 2 && (eq(av[1], "-un") || eq(av[1], "-nu"))) {
        if (acc_find(0, euid, &a) < 0) return 1;
        put(1, a.name); nl();
        return 0;
    }
    if (ac == 2 && (eq(av[1], "-u") || eq(av[1], "-g") || eq(av[1], "-G"))) {
        number(1, av[1][1] == 'u' ? euid : egid); nl();
        return 0;
    }
    if (ac != 1) { put(2, "usage: id [-u | -g | -G | -un]\n"); return 2; }
    put(1, "uid "); number(1, uid); nl();
    put(1, "euid "); number(1, euid); nl();
    put(1, "gid "); number(1, gid); nl();
    put(1, "egid "); number(1, egid); nl();
    if (acc_find(0, uid, &a) == 0) { put(1, "user "); put(1, a.name); nl(); }
    return 0;
}
CMD(clear){(void)ac;(void)av;return put(1,"\033[2J\033[H")<0;}
CMD(man){char path[96];if(ac!=2){put(2,"usage: man topic\n");return 2;}int valid=1;for(char*p=av[1];*p;p++)if(*p=='/')valid=0;if(valid&&join(path,96,"/usr/share/man",av[1])==0&&!show(path))return 0;put(2,"man: no entry for ");put(2,av[1]);nl();return 1;}
static int helpmanual(const char *name)
{
	char path[96];
	if (join(path, sizeof(path), "/usr/share/man", name) != 0)
		return 0;
	int f = open(path, RD);
	if (f < 0)
		return 0;
	close(f);
	return 1;
}

static void helpword(int *col, const char *name, int mark)
{
	int width = len(name) + mark;
	if (*col && *col + 2 + width > 78) {
		nl();
		*col = 0;
	}
	if (*col) {
		put(1, "  ");
		*col += 2;
	}
	put(1, name);
	if (mark)
		put(1, "*");
	*col += width;
}

static char helpnames[160][61];

CMD(help)
{
	if (ac == 2)
		return u_man(ac, av);
	if (ac != 1) {
		put(2, "usage: help [topic]\n");
		return 2;
	}
	int count = 0, f = open("/bin", RD);
	struct dirent60 d;
	while (f >= 0 && readdir(f, &d) > 0 && count < 160) {
		int i = 0;
		while (i < 60 && d.name[i]) {
			helpnames[count][i] = d.name[i];
			i++;
		}
		helpnames[count][i] = 0;
		count++;
	}
	if (f >= 0)
		close(f);
	for (int i = 0; i < count; i++) {
		int min = i;
		for (int j = i + 1; j < count; j++)
			if (cmp(helpnames[j], helpnames[min]) < 0)
				min = j;
		if (min != i) {
			char tmp[61];
			copystr(tmp, sizeof(tmp), helpnames[i]);
			copystr(helpnames[i], sizeof(helpnames[i]), helpnames[min]);
			copystr(helpnames[min], sizeof(helpnames[min]), tmp);
		}
	}
	int col = 0;
	for (int i = 0; i < count; i++) {
		helpword(&col, helpnames[i], helpmanual(helpnames[i]));
	}
	nl();
	const char *builtins[] = { "cd", "exit", "export" };
	put(1, "\nShell builtins:");
	for (uint i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++) {
		put(1, i ? "  " : " ");
		put(1, builtins[i]);
		if (helpmanual(builtins[i]))
			put(1, "*");
	}
	nl();
	return 0;
}
CMD(more){if(!S(ISATTY,1,0,0))return u_cat(ac,av);char name[16];if(S(TTYNAME,1,name,sizeof(name))<0)return 1;
	int f=ac>1?open(av[1],RD):0,k=open(name,RD),rows=0,r;char b,key=0;
	struct mxtermios saved,raw;S(TTYGET,1,&saved,0);raw=saved;raw.lflag=0;S(TTYSET,1,&raw,0);
	while(key!='q'&&(r=read(f,&b,1))>0){send(1,&b,1);if(b=='\n'&&++rows==23){put(1,"--More--");if(read(k,&key,1)!=1)key='q';put(1,"\r        \r");rows=0;}}
	S(TTYSET,1,&saved,0);return key!='q'&&r<0;}
CMD(panic)
{
	if (ac != 1) {
		put(2, "usage: panic\n");
		return 2;
	}
	int f = open("/kern/power", WR);
	if (f >= 0) {
		int rc = send(f, "panic", 5) < 0;
		if (close(f) < 0)
			rc = 1;
		if (!rc)
			return 0;
	}
	put(2, "panic: disabled (build with PANIC_TEST=1)\n");
	return 1;
}
CMD(shutdown){(void)ac;(void)av;int f=open("/kern/power",WR);return f<0||put(f,"halt")<0;}
CMD(reboot){(void)ac;(void)av;int f=open("/kern/power",WR);return f<0||put(f,"reboot")<0;}
static int readpass(const char *prompt, char *out, int cap)
{
    put(2, prompt);
    int n = acc_type(out, cap, 1);
    put(2, "\n");
    return n;
}
CMD(passwd)
{
    uint ruid = (uint)S(GETCRED, 2, 0, 0);
    int privileged = ruid == 0;
    struct account self, target;
    if (acc_find(0, ruid, &self) < 0) { put(2, "passwd: unknown user\n"); return 1; }
    const char *name = ac > 1 ? av[1] : self.name;
    if (ac > 2) { put(2, "usage: passwd [user]\n"); return 2; }
    if (acc_find(name, ~0u, &target) < 0) { put(2, "passwd: no such user\n"); return 1; }
    if (!privileged && !eq(name, self.name)) { put(2, "passwd: permission denied\n"); return 1; }
    if (!privileged) {
        char old[128];
        if (target.hash[0] == '*' || !target.hash[0]) { put(2, "passwd: password locked\n"); return 1; }
        readpass("Current password: ", old, sizeof(old));
        if (pwcheck(old, target.hash) < 0) { put(2, "passwd: incorrect password\n"); return 1; }
    }
    char first[128], second[128], salt[17], hash[160];
    if (readpass("New password: ", first, sizeof(first)) < 0) return 1;
    if (!first[0]) { put(2, "passwd: empty password\n"); return 1; }
    readpass("Repeat password: ", second, sizeof(second));
    if (!eq(first, second)) { put(2, "passwd: passwords do not match\n"); return 1; }
    pwsalt(salt);
    if (pwmkhash(first, salt, hash, sizeof(hash)) < 0 || acc_sethash(name, hash) < 0) {
        put(2, "passwd: cannot update password\n"); return 1;
    }
    put(1, "password updated\n");
    return 0;
}
CMD(su)
{
    const char *name = "root", *command = 0;
    int named = 0;
    for (int i = 1; i < ac; i++) {
        if (eq(av[i], "-c") && i + 1 < ac) command = av[++i];
        else if (!named && av[i][0] != '-') { name = av[i]; named = 1; }
        else { put(2, "usage: su [-c command] [user]\n"); return 2; }
    }
    struct account a;
    if (acc_find(name, ~0u, &a) < 0) { put(2, "su: no such user\n"); return 1; }
    if ((uint)S(GETCRED, 2, 0, 0) != 0) {
        char pass[128];
        if (a.hash[0] == '*' || !a.hash[0]) { put(2, "su: password locked\n"); return 1; }
        readpass("password: ", pass, sizeof(pass));
        if (pwcheck(pass, a.hash) < 0) { put(2, "su: incorrect password\n"); return 1; }
    }
    char **envp = acc_become(&a);
    if (!envp) { put(2, "su: cannot change user\n"); return 1; }
    char *args[4] = { envp[2] + 6 };
    if (command) { args[1] = "-c"; args[2] = (char *)command; }
    exec(args[0], args, envp);
    put(2, "su: cannot execute shell\n");
    return 1;
}
CMD(login)
{
    (void)ac; (void)av;
    if (S(GETCRED, 0, 0, 0)) { put(2, "login: only root can start a session\n"); return 1; }
    for (;;) {
        char host[65], name[33], pass[128];
        struct account a;
        int n = S(HOSTNAME, host, sizeof(host), 0);
        if (n >= 0) put(1, host);
        put(1, " login: ");
        if (acc_type(name, sizeof(name), 0) < 0) return 1;
        if (!name[0]) continue;
        readpass("password: ", pass, sizeof(pass));
        if (acc_find(name, ~0u, &a) < 0 || pwcheck(pass, a.hash) < 0) {
            S(SLEEP, 200, 0, 0);
            put(1, "wrong name or password\n");
            continue;
        }
        char **envp = acc_login(&a);
        if (!envp) return 1;
        char *args[] = { envp[2] + 6, 0 };
        exec(args[0], args, envp);
        put(2, "login: cannot execute shell\n");
        return 1;
    }
}
static int maypermit(const char *user, const char *cmd, int *nopass)
{
    char *p = readfile("/etc/may.conf", 0);
    if (!p) return 0;
    while (*p) {
        char *line = acc_line(&p), *w[16];
        int nw = 0;
        char *s = line;
        while (*s && nw < 16) {
            while (*s == ' ' || *s == '\t') s++;
            if (!*s) break;
            w[nw++] = s;
            while (*s && *s != ' ' && *s != '\t') s++;
            if (*s) *s++ = 0;
        }
        if (nw < 2 || w[0][0] == '#' || !eq(w[0], "permit")) continue;
        int np = 0, k = 1;
        for (; k < nw; k++) {
            if (eq(w[k], "nopass")) { np = 1; continue; }
            if (eq(w[k], "keepenv") || eq(w[k], "persist") || eq(w[k], "setenv")) continue;
            break;
        }
        if (k >= nw || w[k][0] == ':') continue;
        if (!eq(w[k], user)) continue;
        k++;
        if (k + 1 < nw && eq(w[k], "as")) { if (!eq(w[k+1], "root")) continue; k += 2; }
        if (k + 1 < nw && eq(w[k], "cmd")) { if (!eq(w[k+1], cmd)) continue; }
        *nopass = np;
        return 1;
    }
    return 0;
}
CMD(may)
{
    if (ac < 2) { put(2, "usage: may command [args]\n"); return 2; }
    uint ruid = (uint)S(GETCRED, 2, 0, 0), euid = (uint)S(GETCRED, 0, 0, 0);
    struct account a;
    if (acc_find(0, ruid, &a) < 0) { put(2, "may: unknown user\n"); return 1; }
    if (euid != 0) { put(2, "may: not setuid root\n"); return 1; }
    int nopass = 0;
    if (!maypermit(a.name, av[1], &nopass)) { put(2, "may: not permitted\n"); return 1; }
    if (!nopass) {
        char pass[128];
        if (a.hash[0] == '*' || !a.hash[0]) { put(2, "may: password locked\n"); return 1; }
        readpass("may: password: ", pass, sizeof(pass));
        if (pwcheck(pass, a.hash) < 0) { put(2, "may: incorrect password\n"); return 1; }
    }
    if (acc_find("root", ~0u, &a) < 0 || !(env = acc_become(&a))) { put(2, "may: cannot become root\n"); return 1; }
    run(av + 1, env);
    put(2, "may: cannot execute command\n");
    return 1;
}
int main(int ac, char **av)
{
	int r = PROGRAM(ac, av);
	return r;
}
