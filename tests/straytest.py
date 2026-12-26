#!/usr/bin/env python3
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parent.parent
STUB = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define main web_main
#include "user/stray.c"
#undef main
static char seen[1<<20];static int seenn;
static char wire[1<<20];static int wirein,wireout,forks,burst=1;
static char sent[1<<20],saved[1<<16];static int sentn,savedn,taken;
long sys(int n,syscall_arg a,syscall_arg b,syscall_arg c){
	if(n==WRITE&&a==2)return c;
	if(n==WRITE&&a==101){memcpy(sent+sentn,(char *)b,c);sentn+=c;sent[sentn]=0;return c;}
	if(n==WRITE&&a==60){memcpy(saved+savedn,(char *)b,c);savedn+=c;return c;}
	if(n==OPENMODE){assert(c==0600);savedn=0;return 60;}
	if(n==RENAME)return 0;
	if(n==OPEN){taken=0;return !strcmp((char *)a,"/kern/rtc")?50:strstr((char *)a,".straycookies")?61:-1;}
	if(n==READ&&a==50){if(taken)return 0;taken=20;memcpy((char *)b,"2026-12-25 12:00:00\n",20);return 20;}
	if(n==READ&&a==61){int k=savedn-taken;if(k>(int)c)k=c;memcpy((char *)b,saved+taken,k);taken+=k;return k;}
	if(n==WRITE){assert(seenn+c<sizeof(seen));memcpy(seen+seenn,(char *)b,c);seenn+=c;return c;}
	if(n==FORK)return forks?++forks:-1;
	if(n==READY)return wireout<wirein;
	if(n==READ&&a==100){
		int k=1+(burst=burst*7919%104729)%5000;
		if(k>(int)c)k=c;
		if(k>wirein-wireout)k=wirein-wireout;
		memcpy((char *)b,wire+wireout,k);wireout+=k;return k;
	}
	if(n==PIPE){((int *)a)[0]=100;((int *)a)[1]=101;return 0;}
	if(n==GETPID)return 7;
	if(n==UNLINK||n==CLOSE)return 0;
	return -1;
}
static void render(const char *type,const char *body,int wide){
	char *copyof=malloc(strlen(body)+!*body);
	memcpy(copyof,body,strlen(body));
	width=wide;visit=0;visitcount=1;free(visits[0].url);visits[0].url=duplicate("https://site.test/dir/page.html#mark");
	job=jobs;job->kind=PAGE_LOAD;
	show_page(store("https://site.test/dir/page.html",copyof,strlen(body),type,200,0));
}
static void text(void){seenn=0;dump();seen[seenn]=0;}
static void expect(const char *body,int wide,const char *want){
	render("text/html",body,wide);text();
	if(strcmp(seen,want)){printf("HTML %s\n--- got\n%s--- want\n%s",body,seen,want);exit(1);}
}
static int linkto(const char *want){
	for(int i=0;i<itemcount;i++)if(items[i].kind==K_LINK&&items[i].href>=0&&!strcmp(pool+items[i].href,want))return i;
	return -1;
}
static void frame(const void *data,int n){
	int most=8192;
	for(const char *p=data;n>0;p+=most,n-=most){
		if(most>n)most=n;
		memcpy(wire+wirein,&most,4);memcpy(wire+wirein+4,p,most);wirein+=4+most;
	}
}
static void finished(const char *why){int n=-(int)strlen(why);memcpy(wire+wirein,&n,4);memcpy(wire+wirein+4,why,-n);wirein+=4-n;}
static void arrive(void){while(wireout<wirein)receive();wirein=wireout=0;}
static void fetching(void){
	static char body[60000];
	const char *head="HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n";
	int n=0;
	while(n<50000)n+=sprintf(body+n,"<p>line %d",n);
	forks=1;height=20;
	navigate("https://a.test/long",1);assert(job->active&&job->pid>0&&!strcmp(job->host,"https://a.test"));
	frame(head,strlen(head));frame(body,20000);arrive();
	int some=linecount;
	assert(page==&draft&&some>1000&&!cached("https://a.test/long",0));
	key(KEY_PGDN);key(KEY_PGDN);int at=top;assert(at>0);
	frame(body+20000,n-20000);finished("");arrive();
	assert(page!=&draft&&!page->cut&&page->n==n&&linecount>some&&top==at&&cached("https://a.test/long",0)==page&&!loading(-1));
	struct job *first=job;
	navigate("https://b.test/cut",1);assert(job==first);
	frame(head,strlen(head));frame(body,30000);arrive();finished("connection lost");arrive();
	assert(page->cut&&page->n==30000&&!strcmp(status,"stopped: connection lost")&&!cached("https://b.test/cut",0));
	static const char list[]="<title>x</title><script>var catalog = {\"threads\":{\"12\":{\"file\":\"a.jpg\",\"sub\":\"One\"},\"13\":{\"file\":\"b.jpg\",\"sub\":\"Two\"}}};</script>";
	for(int cut=1;cut<(int)sizeof(list)-1;cut+=7){
		char url[64];sprintf(url,"https://boards.4chan.org/x%d/catalog",cut);
		navigate(url,1);job->next=0;
		frame(head,strlen(head));frame(list,cut);arrive();
		frame(list+cut,sizeof(list)-1-cut);arrive();finished("");arrive();
		text();assert(page==cached(url,0)&&strstr(seen,"One")&&strstr(seen,"Two"));
	}
	navigate("https://a.test/moved",1);
	const char *moved="HTTP/1.1 302 Found\r\nLocation: /long\r\n\r\n";
	frame(moved,strlen(moved));finished("");
	while(wireout<wirein)receive();
	assert(!strcmp(visits[visit].url,"https://a.test/long")&&job->active&&!strcmp(job->url,"https://a.test/long"));
	cancel();assert(!loading(-1));wirein=wireout=0;
	navigate("https://a.test/none",1);finished("DNS lookup failed");arrive();text();assert(strstr(seen,"DNS lookup failed"));
	const char *styled="HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<link rel=stylesheet href=/s.css><p class=x>gone<p>stays";
	const char *css="HTTP/1.1 200 OK\r\nContent-Type: text/css\r\n\r\n.x{display:none}";
	navigate("https://a.test/styled",1);frame(styled,strlen(styled));finished("");arrive();
	text();assert(!strcmp(seen,"gone\n\nstays\n"));
	background();assert(loading(SHEET_LOAD)==1);frame(css,strlen(css));finished("");arrive();
	assert(stale);layout(1);text();assert(!strcmp(seen,"stays\n"));
	focusaddress();assert(editing==2&&marked);
	for(const char *c="kernel.orgg";*c;c++)key(*c);
	key(8);assert(!strcmp(address,"kernel.org")&&visits[visit].url[8]=='a');
	key(KEY_HOME);for(const char *c="www.";*c;c++)key(*c);
	key(KEY_RIGHT);key(KEY_DEL);key('e');assert(!strcmp(address,"www.kernel.org"));
	key('\n');assert(!editing&&!strcmp(visits[visit].url,"https://www.kernel.org"));
	cancel();
	char local1[]="localhost:8000/a",local2[]="10.0.2.2/b",remote[]="10.example.org";
	open_address(local1);assert(!strcmp(visits[visit].url,"http://localhost:8000/a"));cancel();
	open_address(local2);assert(!strcmp(visits[visit].url,"http://10.0.2.2/b"));cancel();
	open_address(remote);assert(!strcmp(visits[visit].url,"https://10.example.org"));cancel();
	forks=0;for(int i=0;i<JOBS;i++)jobs[i].pid=0;
	while(visitcount>1)free(visits[--visitcount].url);
	visit=0;width=80;height=24;
}
static void styles(void){
	expect("<style>.d-none{display:none!important}@media (min-width:768px){.d-md-block{display:block!important}}.d-none{display:block}</style>"
		"<div class='d-none d-md-block'>wide</div><div class=d-none>never</div>end",100,"wide\nend\n");
	text();render("text/html","<style>.d-none{display:none!important}@media (min-width:768px){.d-md-block{display:block!important}}</style>"
		"<div class='d-none d-md-block'>wide</div>end",60);text();assert(!strcmp(seen,"end\n"));
	expect("<style>@media (width<=calc(48rem - .02px)){.a{display:none}}@media (width>=48rem) and (hover:hover){.b{display:none}}"
		"@media not print{.c{display:none}}@media print,(max-width:10px){.d{display:none}}@media (400px<=width<=900px){.e{display:none}}</style>"
		"<p class=a>a<p class=b>b<p class=c>c<p class=d>d<p class=e>e",50,"b\n\nd\n");
	expect("<style>.x .y{display:none}#m>.y{text-decoration:underline}.p.q{display:none}.md\\:hide{display:none}.s:not(:focus){clip:rect(0 0 0 0)}"
		".t:hover{display:none}@supports (a:b){.u{display:none}}.v{color:red;&:hover{display:none}}</style>"
		"<div class=x><b><i class=y>no</i></b>1</div><i class=y>2</i><i class=p>3</i><i class='q p'>no</i><i class=md:hide>no</i>"
		"<i class=s>no</i><i class=t>4</i><i class=u>no</i><i class=v>5</i>",60,"1\n2345\n");
	expect("<div style='display:none'><p style='display:block'>no</p></div><p hidden style='display:flex'>no</p>yes",40,"yes\n");
	expect("<style>ul{display:flex;list-style:none}</style><ul><li>one<li>two</ul><div style='display:flex'><div><p>a</p></div><div>b</div></div>"
		"<div style='display:flex;flex-direction:column'><div>c</div><div>d</div></div>",40,"one  two\n\na  b\nc\nd\n");
	expect("<style>.r{display:flex}</style><section><div class=r><div>1</div><div></div></div></section><section>next</section>"
		"<div class=r><div class=r><i>a</i><div></div></div><div><div></div>b</div></div>",40,"1\nnext\na b\n");
	expect("<ul><li></li><li><div></div>x</li></ul>",40,"  *\n  * x\n");
	expect("<table><tr><td><div>a</div><td><div>b</div><tr><td>c<td>d</table>",40,"a  b\nc  d\n");
	expect("<div style='text-align:center'><form>x <input name=a size=4><a href=q>l</a></form></div>",21,"     x [____]l\n");
	assert(items[0].col==7);
	expect("<button>dead</button><form action=/a><button type=button>dead</button><button aria-label=Find><svg></svg></button>"
		"<button><div>Go</div><div>on</div></button></form>",60,"dead\ndead[Find][Go on]\n");
}
static void folding(void){
	expect("<details><summary>More</summary><p>inside <a href=x>x</a></p></details>after",40,"[+] More\nafter\n");
	assert(items[0].kind==K_FOLD);activate(0);text();assert(!strcmp(seen,"[-] More\n\ninside x\n\nafter\n"));
	activate(0);text();assert(!strcmp(seen,"[+] More\nafter\n"));
	expect("<details open><summary>a</summary>b<details><summary>c</summary>d</details></details>",40,"[-] a\nb\n[+] c\n");
}
static void sites(void){
	static const char body[]="<script>var catalog = {\"threads\":{\"12\":{\"file\":\"a.jpg\",\"r\":3,\"i\":2,\"lr\":{\"id\":5},\"imgurl\":\"99\",\"sub\":\"Hi \\/po\\/\",\"teaser\":\"it\\u2019s {\\\"x\\\"}\"},"
		"\"7\":{\"r\":0,\"i\":0,\"sub\":\"\",\"teaser\":\"t\"}},\"count\":2};</script>";
	render("text/html","x",60);
	struct entry *e=store("https://boards.4chan.org/po/catalog",duplicate(body),sizeof(body)-1,"text/html",200,0);
	show_page(e);text();
	assert(strstr(seen,"[a.jpg]\nHi /po/\nit's {\"x\"}\n3 replies, 2 pictures\n")&&strstr(seen,"[no picture]\nNo.7\nt\n0 replies, 0 pictures\n"));
	assert(linkto("https://boards.4chan.org/po/thread/12")>=0&&linkto("https://boards.4chan.org/po/thread/7")>=0&&!strcmp(pictures[0].url,"https://i.4cdn.org/po/99s.jpg"));
	static const char list[]="{\"boards\":[{\"board\":\"g\",\"title\":\"Tech\",\"ws_board\":1,\"cooldowns\":{\"a\":1}},{\"board\":\"b\",\"title\":\"A \\u0026 B\",\"ws_board\":0}]}";
	show_page(store(BOARDS,duplicate(list),sizeof(list)-1,"application/json",200,0));text();
	assert(strstr(seen,"  * /g/ - Tech *\n  * /b/ - A & B\n")&&linkto("https://boards.4chan.org/g/")>=0);
	static const char *const broken[]={"{","{\"boards\"","{\"boards\":[{\"board\":\"a","{\"boards\":[{","]"};
	for(unsigned i=0;i<sizeof(broken)/sizeof(*broken);i++)show_page(store(BOARDS,duplicate(broken[i]),strlen(broken[i]),"application/json",200,0));
	for(int n=20;n<(int)sizeof(body)-1;n++){
		char *part=malloc(n);memcpy(part,body,n);
		show_page(store("https://boards.4chan.org/po/catalog",part,n,"text/html",200,0));
	}
}
static void answer_(const char *head,const char *body){frame(head,strlen(head));frame(body,strlen(body));finished("");arrive();}
static int asked(const char *what){return strstr(sent,what)!=0;}
static void go(const char *url){sentn=0;sent[0]=0;typed=1;navigate(url,1);}
#define OK200 "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n"
static void posting(void){
	static char long_[3001];memset(long_,'k',3000);
	char page_[8192];
	forks=1;wirein=wireout=0;
	sprintf(page_,"<form method=post action=/login><input type=hidden name=token value=%s><input name=user value=me><input type=password name=pw>"
		"<textarea name=t>a\nb</textarea><button name=go value=1>In</button></form>",long_);
	go("https://shop.test/start");
	assert(!asked("Cookie"));
	answer_(OK200 "Set-Cookie: sid=abc; Path=/; HttpOnly; Secure\r\nset-cookie: strict=1; SameSite=Strict\r\nSet-Cookie: gone=1; Max-Age=0\r\n"
		"Set-Cookie: wide=2; Domain=.shop.test; Expires=Wed, 21 Oct 2027 07:28:00 GMT\r\nSet-Cookie: bad=1; Domain=other.test\r\nSet-Cookie: tld=1; Domain=test\r\n\r\n",page_);
	assert(cookiecount==3&&items[1].kind==K_TEXT&&items[2].secret);
	activate(1);key('!');activate(2);for(const char *c="p w";*c;c++)key(*c);
	text();assert(strstr(seen,"[***____")&&!strstr(seen,"p w"));
	activate(3);key('\n');key('c');assert(!strcmp(items[3].text,"a\nb\nc")&&editing==1);editing=0;
	sentn=0;sent[0]=0;activate(2);key('\n');
	assert(asked("https://shop.test/login\nCookie: sid=abc; strict=1; wide=2\nContent-Type: application/x-www-form-urlencoded\nOrigin: https://shop.test\nContent-Length: 3047\n\ntoken=kkk"));
	assert(asked("k&user=me%21&pw=p+w&t=a%0D%0Ab%0D%0Ac&go=1")&&sentn>3000);
	sentn=0;answer_("HTTP/1.1 302 Found\r\nSet-Cookie: sid=new; Path=/; Secure\r\nLocation: /home\r\n\r\n","");
	assert(asked("https://shop.test/home\nCookie: strict=1; wide=2; sid=new\n\n")&&!visits[visit].post);
	answer_(OK200 "\r\n","<form method=post action=/say enctype=multipart/form-data><input name='a\"b' value=v><input type=submit value=S></form>");
	sentn=0;activate(1);
	assert(asked("Content-Type: multipart/form-data; boundary=XIIform7gQ2mZ1xK9\n")&&asked("\n\n--XIIform7gQ2mZ1xK9\r\nContent-Disposition: form-data; name=\"ab\"\r\n\r\nv\r\n--XIIform7gQ2mZ1xK9--\r\n"));
	answer_(OK200 "\r\n","said");
	int posted=visit;assert(visits[posted].post);
	reload();assert(!loading(-1)&&strstr(status,"again"));
	sentn=0;reload();assert(loading(PAGE_LOAD)&&asked("form-data; name"));answer_(OK200 "\r\n","said twice");
	travel(-1);assert(visit==posted-1);cancel();
	sentn=0;travel(1);assert(!loading(-1)&&!sentn);text();assert(!strcmp(seen,"said twice\n"));
	go("https://evil.test/");assert(!asked("Cookie"));
	answer_(OK200 "\r\n","<a href=https://shop.test/x>x</a><form method=post action=https://shop.test/pay><button>b</button></form><form method=post action=http://evil.test/y><button>c</button></form>");
	sentn=0;activate(0);assert(asked("Cookie: wide=2; sid=new\n"));cancel();travel(-1);cancel();wirein=wireout=0;
	sentn=0;activate(1);assert(asked("https://shop.test/pay\nContent-Type"));cancel();travel(-1);cancel();
	sentn=0;activate(2);assert(!sentn&&strstr(status,"HTTPS to HTTP"));
	go("http://shop.test/");assert(asked("Cookie: strict=1; wide=2\n"));cancel();
	go("https://a.shop.test/");assert(asked("Cookie: wide=2\n"));cancel();
	go("https://myshop.test/");assert(!asked("Cookie"));cancel();
	while(cookiecount)forget(0);
	loadcookies();assert(cookiecount==1&&!strcmp(cookies->name,"wide")&&!cookies->exact&&!strcmp(cookies->value,"2"));
	char c1[]="n=v; Path=/a/b",c2[]="a\tb=1",c3[]="=x",c4[]="uk=1; Domain=co.uk",c5[]="ok=1; Domain=site.co.uk; Expires=Sun, 06-Nov-94 08:49:37 GMT";
	setcookie(c1,"https://p.test/");setcookie(c2,"https://p.test/");setcookie(c3,"https://p.test/");setcookie(c4,"https://site.co.uk/");setcookie(c5,"https://site.co.uk/");
	assert(cookiecount==2);
	go("https://p.test/a/b/c");assert(asked("Cookie: n=v\n"));cancel();go("https://p.test/a/bc");assert(!asked("Cookie"));cancel();
	int day[3]={7,28,0};assert(seconds(2015,10,21,day)==1445412480&&seconds(2000,2,29,day)==951809280&&seconds(1970,1,1,day)==26880);
	while(cookiecount)forget(0);
	savedn=0;forks=0;for(int i=0;i<JOBS;i++)jobs[i].pid=0;
	wirein=wireout=0;while(visitcount>1)drop_visit(visits+--visitcount);
	visit=0;
}
int main(void){
	expect("<p>one two three four five six",20,"one two three four\nfive six\n");
	expect("<h1>Title</h1><p>a<p>b</p>c",40,"Title\n\na\n\nb\n\nc\n");
	expect("<ul><li>x<li>y<ul><li>z</ul></ul><ol start=9><li>p<li>q</ol>",40,"  * x\n  * y\n      * z\n\n 9. p\n10. q\n");
	expect("a &amp; b &lt;c&gt; &copy;&#65;&#x42;&nbsp;&bogus; caf\xc3\xa9 caf\xe9",60,"a & b <c> \xc2\xa9""AB &bogus; caf\xc3\xa9 caf\xc3\xa9\n");
	expect("\xe2\x80\x9cq\xe2\x80\x9d &mdash; &hellip;&#146;",40,"\"q\" -- ...'\n");
	expect("<pre>a  b\n\tc</pre>d",40,"a  b\n        c\n\nd\n");
	expect("<center>mid</center><div align=right>end</div>",21,"        mid\n                 end\n");
	expect("<style>.gone{display:none} #x{text-align:center}/*c*/ @media print{p{display:none}} nav a{display:none}</style>"
		"<p class='k gone'>no<p>yes<nav><a href=q>nav</a></nav><div id=x>ab</div>",20,"yes\n        ab\n");
	expect("<div style='display:none'>no<b>no</b></div><div style=\"display:inline\">a</div> <span hidden>b</span>c",20,"a c\n");
	expect("<script>if(a<b)document.write('<p>x')</script><!-- <p>no --><noscript>plain</noscript>",40,"plain\n");
	expect("<table><tr><td>a<td>b<tr><th>c</th><td>d</table>",40,"a  b\nc  d\n");
	expect("<ul><li><div>in</div><p>next<li><p>two</ul>",40,"  * in\n\n    next\n  * two\n");
	expect("one two three [<a href=q>four</a>] <b>f</b>ive",20,"one two three\n[four] five\n");
	expect("<head><title>T &amp; U</title><p>no head close",40,"no head close\n");
	assert(!strcmp(title,"T & U"));
	expect("<p>x</b></i></div>y<b>z",40,"xyz\n");
	expect("averyveryverylongwordindeed",20,"averyveryverylongwo\nrdindeed\n");
	expect("",20,"\n");expect("<",20,"<\n");expect("<a href=",20,"\n");expect("<!--",20,"\n");expect("&#",20,"&#\n");
	expect("<a href=../up?q=1#f>u</a> <a href='//other.test/z'>o</a> <a href='a b'>s</a> <a href=mailto:x>m</a> <a href=#in>i</a>",60,"u o s m i\n");
	assert(linkto("https://site.test/up?q=1")>=0&&linkto("https://other.test/z")>=0&&linkto("https://site.test/dir/a%20b")>=0&&linkto("#in")>=0);
	expect("<form action=/s><input name=q value='a b'><input type=hidden name=h value=&amp;><input type=checkbox name=c checked>"
		"<input type=radio name=r value=1><input type=radio name=r value=2 checked><select name=o><option value=v1>one<option selected>two</select>"
		"<input type=submit name=go value=Find></form>",100,"[a b_____________________][x]( )(*)< two >[ Find ]\n");
	int find_=itemcount-1;
	activate(3);assert(items[3].checked&&!items[4].checked);
	activate(5);assert(items[5].checked==0);
	strcpy(items[0].text,"x&y z");layout(1);assert(!strcmp(items[0].text,"x&y z")&&items[3].checked);
	activate(find_);assert(!strcmp(visits[visit].url,"https://site.test/s?q=x%26y+z&h=%26&c=on&r=1&o=v1&go=Find"));
	while(visitcount>1)free(visits[--visitcount].url);
	styles();folding();sites();
	render("text/html","top<br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><a name=mark>here</a><br><br><br>"
		"<br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br><br>end",40);
	assert(top==25);
	render("text/plain; charset=iso-8859-1","a\n <b>\xe9",40);text();assert(!strcmp(seen,"a\n <b>\xc3\xa9\n"));
	render("text/html; charset=iso-8859-1","<title>\xe9</title><img src=x alt=\xe9>",40);text();
	assert(!strcmp(title,"\xc3\xa9")&&strstr(seen,"\xc3\xa9")&&!strstr(seen,"\xc3\x83"));
	place(0,title,2,0);assert(screen[0].cp==0xe9);
	render("application/pdf","x",40);text();assert(strstr(seen,"Press s to save"));
	fetching();
	posting();
	render("text/html","x",40);
	char address1[]="rio window system",address2[]="kernel.org";
	open_address(address1);assert(!strcmp(visits[visit].url,"https://wiby.me/?q=rio+window+system"));
	open_address(address2);assert(!strcmp(visits[visit].url,"https://kernel.org"));
	travel(-1);assert(visit==1);travel(-5);assert(visit==1);
	for(int i=0;i<200;i++){char u[64];snprintf(u,sizeof(u),"https://h.test/%d",i);navigate(u,1);}
	assert(visitcount==HISTORY&&visit==HISTORY-1);
	for(int i=0;i<400;i++){char *b=malloc(65536);char u[64];snprintf(u,sizeof(u),"https://c.test/%d",i);assert(store(u,b,65536,"text/html",200,0));}
	int bytes=0;for(int i=0;i<CACHE;i++)bytes+=cache[i].n;assert(bytes<=CACHEBYTES+65536);
	unsigned seed=1;
	for(int round=0;round<4000;round++){
		static const char *const bits[]={"<","</",">","<p","<td>","<table>","</table>","<select name=a>","<option","</select>","<ul><li>","</ul>","<form action=x>","<input type=","checkbox ","\"","'","=","&#x","&amp",";","<style>","{display:none}",".a","@media (","calc(9rem","width>=","){","!important}",".b>.a{display:none","/*","<details>","<summary>","style=display:flex ","</style>","<img src=a.png alt=b>","<textarea>","<!--","-->"," ","word","\xe2\x80","\xff","<center>","<pre>","\n","\t","<a href=b>","<button>","<br>","<hr>","<title>"};
		char body[4096]="";
		for(int i=0;i<60;i++){seed=seed*1103515245+12345;strcat(body,bits[(seed>>16)%(sizeof(bits)/sizeof(*bits))]);}
		render("text/html",body,20+round%90);text();
	}
	for(int i=0;i<2;i++){
		int n=1<<19;
		char *deep=malloc(n+64),*p=deep+sprintf(deep,i?"<style>@media (min-width:":"<style>@media ");
		while(p<deep+n){if(i)p+=sprintf(p,"calc(");else *p++='(';}
		strcpy(p,"{b{color:red}}</style>ok");
		render("text/html",deep,60);text();assert(!strcmp(seen,"ok\n"));free(deep);
	}
	assert(!setting("search","brave")&&!setting("home","https://a.test/"));
	char words1[]="cats";open_address(words1);assert(!strcmp(visits[visit].url,"https://search.brave.com/search?q=cats"));
	assert(!setting("search","https://b.test/?w="));
	char words2[]="cats";open_address(words2);assert(!strcmp(visits[visit].url,"https://b.test/?w=cats"));
	assert(setting("search","nonsense")<0&&setting("home","wiby")<0&&setting("colour","https://a.test/")<0&&!setting("search","wiby"));
	puts("browser HTML, CSS, entities, forms, POST, cookies, folds, 4chan lists, links, history, cache, address bar, search engines, partial and malformed input: PASS");
	return 0;
}
'''
if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as t:
        src = Path(t) / 'stray.c'
        src.write_text(STUB)
        exe = Path(t) / 'straytest'
        subprocess.run(['gcc', '-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-builtin', '-I' + str(ROOT / 'tests/host'), '-w',
                        '-I' + str(ROOT), str(src), str(ROOT / 'user/rt.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, env={'ASAN_OPTIONS': 'detect_leaks=0', 'HOME': '/home/test'})
