#include "u.h"
#include "httpurl.h"
#include "account.h"

#define URLMAX 2048
#define BODYMAX (4*1024*1024)
#define CACHE 256
#define HISTORY 64
#define DEPTH 128
#define FIELDW 24
#define CLASSES 16
#define BUCKETS 1024
#define COOKIES 1000
#define YEAR (400*86400)
#define FIRSTVIEW 8192
#define BOARDS "https://a.4cdn.org/boards.json"
#define JOBS 6
#define CACHEBYTES (32*1024*1024)

enum { BOLD=1, UNDER=2, PRE=4, HIDE=8, CENTER=16, RIGHT=32, FLEX=64, COLUMN=128, BARE=256, TIGHT=512 };
enum { K_LINK, K_TEXT, K_CHECK, K_RADIO, K_SELECT, K_SUBMIT, K_HIDDEN, K_FOLD };
enum { PAGE_LOAD, SHEET_LOAD, PICTURE_LOAD };

struct cell { uint cp; ushort item; uchar attr; };
struct line { int start,n,left,align; };
struct item { int kind,form,href,name,value,line,col,width,checked,options,count,cap; uchar secret,multi; char *text; };
struct form { int action,post,parts; };
struct option { int label,value; };
struct picture { char *url; int spot,line,col,rows,w,h,item,asked,ready; };
struct sheet { char *url; struct rule *rules; int n; };
struct match { uint tag,id,class[2]; };
struct rule { struct match is,in; uint key,weight; int next; ushort set,clear; signed char block; uchar parent; };
struct element { uint tag,id,class[CLASSES]; ushort attr; uchar block; int left,item,ordinal,fold,row,start; };
struct entry { char *url,*body; int n,status,age,cut,post; char type[64]; };
struct visit { char *url,*head,*body; int size,post,top; };
struct text { char *s; int n,cap; };
struct cookie { char *name,*value,*host,*path; int expires; uchar exact,secure,strict; };
struct attribute { const char *name,*value; int nlen,vlen; };
struct job { int active,pid,to,fd,kind,index,redirects,n,cap,left,size,got,next,post,cross,own; char url[URLMAX],host[256],*buf; };

static struct cell *cells;
static struct line *lines;
static struct item *items,*kept;
static struct form *forms;
static struct option *options;
static struct rule *rules;
static struct picture *pictures;
static struct cookie *cookies;
static struct entry cache[CACHE],draft,*page;
static struct visit visits[HISTORY];
static struct element stack[DEPTH];
static struct attribute attributes[24];
static char *pool;
static int cellcount,cellcap,linecount,linecap,itemcount,itemcap,keptcount,formcount,formcap;
static int optioncount,optioncap,rulecount,rulecap,poolcount,poolcap,picturecount,picturecap,sheetcount,sheetcap;
static int cookiecount,cookiecap,buckets[BUCKETS],openform,opened;
static struct sheet *sheets;
static struct text data;
static int visitcount,visit=-1,clock,keptcap,keeping;
static int width=80,height=24,cellw=8,cellh=16,graphic,top,focus=-1,editing,caret,marked,quit,sized,full;
static int depth,attrcount,marker,blank,space,wordlen,tall,latin,refresh;
static ushort attr;
static int left,item,ordinal;
static struct cell word[256];
static char base[URLMAX],address[URLMAX],title[128],status[256],refreshurl[URLMAX],scratch[URLMAX],joined[URLMAX];
static char out[8192];
static int outn;

static struct job jobs[JOBS],*job=jobs;
static int nextsheet,restore,refreshes,landed,dumping,dirty=1,stale,slid,typed,posts;
static uint drawn[500],pictured;
static uint stalesince;

static int lower(int c){return c>='A'&&c<='Z'?c+32:c;}
static int blankchar(int c){return c==' '||c=='\n'||c=='\t'||c=='\r'||c=='\f';}
static int equal(const char *a,int n,const char *b){while(n&&*b&&*a==*b)a++,b++,n--;return !n&&!*b;}
static int same(const char *a,int n,const char *b){while(n&&*b&&lower((uchar)*a)==*b)a++,b++,n--;return !n&&!*b;}
static int begins(const char *a,int n,const char *b){while(*b&&n&&lower((uchar)*a)==*b)a++,b++,n--;return !*b;}
static int find(const char *s,int n,const char *t){for(int i=0;i<n;i++)if(begins(s+i,n-i,t))return i;return -1;}
static uint hash(const char *s,int n){uint h=2166136261u;while(n--)h=(h^lower((uchar)*s++))*16777619;return h;}
static uint mix(uint h,uint v){return (h^v)*16777619;}
static int append(char *d,int cap,const char *s){int n=len(d);if(n+len(s)>=cap)return -1;copybytes(d+n,s,len(s)+1);return 0;}
static int oom(void){full=1;return -1;}
static int grow(void *array,int *cap,int need,int size){
	return reserve(array,cap,need,size)<0?oom():0;
}
static int keep(const char *s,int n){
	if(grow(&pool,&poolcap,poolcount+n+1,1)<0)return 0;
	int at=poolcount;copybytes(pool+at,s,n);pool[at+n]=0;poolcount+=n+1;return at;
}

static void add(struct text *t,const char *s,int n){
	if(grow(&t->s,&t->cap,t->n+n+1,1)<0)return;
	copybytes(t->s+t->n,s,n);t->n+=n;t->s[t->n]=0;
}
static void adds(struct text *t,const char *s){add(t,s,len(s));}

static void flush(void){send(1,out,outn);outn=0;}
static void emit(const char *s,int n){while(n--){if(outn==sizeof(out))flush();out[outn++]=*s++;}}
static void emits(const char *s){emit(s,len(s));}
static void emitn(int v){char t[12];emit(t,fmtint(t,v));}
static void emitcp(uint c){
	char b[4];int n=0;
	if(c<0x80)b[n++]=c;
	else if(c<0x800){b[n++]=0xc0|c>>6;b[n++]=0x80|(c&63);}
	else if(c<0x10000){b[n++]=0xe0|c>>12;b[n++]=0x80|(c>>6&63);b[n++]=0x80|(c&63);}
	else{b[n++]=0xf0|c>>18;b[n++]=0x80|(c>>12&63);b[n++]=0x80|(c>>6&63);b[n++]=0x80|(c&63);}
	emit(b,n);
}
static void moveto(int row,int col){emits("\033[");emitn(row+1);emits(";");emitn(col+1);emits("H");}

static const char entities[]="amp&lt<gt>quot\"apos'nbsp\240copy\251reg\256laquo\253raquo\273middot\267deg\260"
	"pound\243cent\242yen\245sect\247para\266times\327divide\367plusmn\261frac12\275frac14\274sup2\262"
	"eacute\351egrave\350ecirc\352euml\353agrave\340aacute\341acirc\342auml\344aring\345aelig\346ccedil\347"
	"iacute\355icirc\356iuml\357ntilde\361oacute\363ocirc\364ouml\366oslash\370szlig\337uacute\372ugrave\371"
	"ucirc\373uuml\374Eacute\311Agrave\300Auml\304Ouml\326Uuml\334Aring\305Ccedil\307iexcl\241iquest\277shy\255";
static const struct { const char *name; ushort cp; } wideentities[]={
	{"ndash",0x2013},{"mdash",0x2014},{"lsquo",0x2018},{"rsquo",0x2019},{"ldquo",0x201c},{"rdquo",0x201d},
	{"bull",0x2022},{"hellip",0x2026},{"trade",0x2122},{"euro",0x20ac},{"larr",0x2190},{"rarr",0x2192},
	{"uarr",0x2191},{"darr",0x2193},{"ensp",32},{"emsp",32},{"thinsp",32},{"minus",0x2212}
};
static uint entity(const char **p,const char *end){
	const char *s=*p+1;int n=0;
	if(s<end&&*s=='#'){
		uint v=0;int hex=s+1<end&&lower(s[1])=='x',digits=0;
		for(s+=1+hex;s<end;s++,digits++){
			int c=lower(*s),d=c>='0'&&c<='9'?c-'0':hex&&c>='a'&&c<='f'?c-'a'+10:-1;
			if(d<0)break;
			if(v<0x110000)v=v*(hex?16:10)+d;
		}
		if(!digits)return 0;
		*p=s+(s<end&&*s==';');
		return v&&v<0x110000?v:0xfffd;
	}
	while(s+n<end&&n<10&&((lower(s[n])>='a'&&lower(s[n])<='z')||(s[n]>='0'&&s[n]<='9')))n++;
	for(const char *e=entities;*e;){
		int k=0;while((e[k]>='a'&&e[k]<='z')||(e[k]>='A'&&e[k]<='Z')||(e[k]>='0'&&e[k]<='9'))k++;
		char name[12];copybytes(name,e,k);name[k]=0;
		if(equal(s,n,name)){*p=s+n+(s+n<end&&s[n]==';');return (uchar)e[k];}
		e+=k+1;
	}
	for(uint i=0;i<sizeof(wideentities)/sizeof(*wideentities);i++)if(equal(s,n,wideentities[i].name)){
		*p=s+n+(s+n<end&&s[n]==';');return wideentities[i].cp;
	}
	return 0;
}
static const ushort cp1252[32]={
	0x20ac,0xfffd,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,0x2c6,0x2030,0x160,0x2039,0x152,0xfffd,0x17d,0xfffd,
	0xfffd,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,0x2dc,0x2122,0x161,0x203a,0x153,0xfffd,0x17e,0x178
};
static uint single(uint c){return c>=0x80&&c<0xa0?cp1252[c-0x80]:c;}
static uint decode(const char **p,const char *end,int bytes){
	const char *s=*p;uint c=(uchar)*s;
	*p=s+1;
	if(c<0x80)return c;
	int more=c>=0xf0&&c<0xf5?3:c>=0xe0?2:c>=0xc2?1:0;
	if(bytes||!more||c>=0xf5||s+more>=end)return single(c);
	uint v=c&(63>>more);
	for(int i=1;i<=more;i++){if((s[i]&0xc0)!=0x80)return single(c);v=v<<6|(s[i]&63);}
	*p=s+more+1;return v;
}
static uint next(const char **p,const char *end){
	uint c=**p=='&'?entity(p,end):0;
	return c?single(c):decode(p,end,latin);
}
static const char *plain(uint c){
	switch(c){
	case 0x2010:case 0x2011:case 0x2012:case 0x2013:case 0x2212:return "-";
	case 0x2014:case 0x2015:return "--";
	case 0x2018:case 0x2019:case 0x201a:case 0x2032:return "'";
	case 0x201c:case 0x201d:case 0x201e:case 0x2033:return "\"";
	case 0x2022:case 0x25cf:case 0x25aa:return "*";
	case 0x2026:return "...";
	case 0x2122:return "(TM)";
	case 0x20ac:return "EUR";
	case 0x2190:return "<-";
	case 0x2192:return "->";
	case 0x2039:return "<";
	case 0x203a:return ">";
	case 0x2044:return "/";
	}
	return c==0xad||c==0xfeff||(c>=0x200b&&c<=0x200f)||(c>=0x2028&&c<=0x202e)||(c>=0xfe00&&c<=0xfe0f)?"":0;
}

static struct line *current(void){return lines+linecount-1;}
static int room(void){int w=width-left-1;return w>8?w:8;}
static void openline(void){
	if(grow(&lines,&linecap,linecount+1,sizeof(*lines))<0)return;
	lines[linecount++]=(struct line){cellcount,0,left,0};
}
static void newline(void){
	struct line *l=current();
	int shift=l->align==CENTER?(room()-l->n)/2:l->align?room()-l->n:0,row=linecount-1;
	if(shift>0){
		l->left+=shift;
		for(int i=itemcount-1;i>=0&&(items[i].line<0||items[i].line>=row);i--)if(items[i].line==row)items[i].col+=shift;
		for(int i=0;i<picturecount;i++)if(pictures[i].line==row)pictures[i].col+=shift;
	}
	for(int i=1;i<tall;i++)openline();
	tall=space=0;openline();
}
static void put1(uint cp,uchar a,int it){
	if(full||grow(&cells,&cellcap,cellcount+1,sizeof(*cells))<0)return;
	struct line *l=current();
	if(!l->n){
		if(blank&&linecount>1){for(int i=0;i<blank;i++)openline();l=current();}
		blank=0;l->left=left;l->start=cellcount;l->align=attr&(attr&CENTER?CENTER:RIGHT);
	}
	cells[cellcount++]=(struct cell){cp,it+1,a};l->n++;
}
static void flushword(void){
	if(!wordlen)return;
	struct line *l=current();
	if(l->n&&l->n+space+wordlen>room()){newline();l=current();}
	if(space&&l->n){struct cell *p=cells+cellcount-1;int joinedlink=p->item==word[0].item;put1(' ',joinedlink?word[0].attr:0,joinedlink?word[0].item-1:-1);}
	space=0;
	for(int i=0;i<wordlen;i++){
		if(current()->n>=room())newline();
		put1(word[i].cp,word[i].attr,word[i].item-1);
	}
	wordlen=0;
}
static void letter(uint c){
	if(wordlen==256)flushword();
	word[wordlen++]=(struct cell){c,item+1,attr&(BOLD|UNDER)};
}
static void literal(const char *s){while(*s)letter((uchar)*s++);}
static void character(uint c){
	if(attr&HIDE)return;
	if(attr&PRE){
		if(c=='\r')return;
		if(c=='\n'){flushword();newline();return;}
		if(c=='\t'){do letter(' ');while((current()->n+wordlen)%8);return;}
		if(c==' '||c==0xa0){letter(' ');return;}
	}else if(c<128&&blankchar(c)){flushword();if(current()->n)space=1;return;}
	if(c==0xa0){letter(' ');return;}
	if(c<32||c==127)return;
	const char *s=plain(c);
	if(s)literal(s);
	else letter(c);
}
static void breakline(int margin){
	flushword();
	if(current()->n&&marker==cellcount)return;
	if(current()->n||tall)newline();
	if(margin>blank)blank=margin;
	space=0;
}

static struct attribute *attribute(const char *name){
	for(int i=0;i<attrcount;i++)if(same(attributes[i].name,attributes[i].nlen,name))return attributes+i;
	return 0;
}
static int utf8(char *d,uint c){
	int before=outn,n;char saved[4];
	if(outn+4>(int)sizeof(out)){flush();before=0;}
	copybytes(saved,out+before,4);
	emitcp(c);n=outn-before;copybytes(d,out+before,n);outn=before;copybytes(out+before,saved,4);
	return n;
}
static int value(const char *name,char *d,int cap){
	struct attribute *a=attribute(name);
	int n=0;d[0]=0;
	if(!a)return -1;
	for(const char *p=a->value,*end=p+a->vlen;p<end&&n<cap-5;)n+=utf8(d+n,next(&p,end));
	d[n]=0;return n;
}
static int keeptext(const char *p,const char *end){
	if(grow(&pool,&poolcap,poolcount+(end-p)*3+1,1)<0)return 0;
	int at=poolcount;
	while(p<end)poolcount+=utf8(pool+poolcount,next(&p,end));
	pool[poolcount++]=0;return at;
}
static int keepvalue(const char *name){
	struct attribute *a=attribute(name);
	return a?keeptext(a->value,a->value+a->vlen):-1;
}
static int number10(const char *name,int def){
	char t[16];int v=0;
	if(value(name,t,sizeof(t))<1)return def;
	for(char *p=t;*p>='0'&&*p<='9';p++)v=v*10+*p-'0';
	return v;
}
static int resolve(const char *ref,char *d,int cap){
	static char clean[URLMAX];int n=0;
	static const char digits[]="0123456789ABCDEF";
	while(blankchar(*ref))ref++;
	for(;*ref&&*ref!='#';ref++){
		uchar c=*ref;
		if(c=='\n'||c=='\t'||c=='\r')continue;
		if(n+4>=(int)sizeof(clean))return -1;
		if(c<=32||c>=127){clean[n++]='%';clean[n++]=digits[c>>4];clean[n++]=digits[c&15];}
		else clean[n++]=c;
	}
	while(n>=3&&clean[n-1]=='0'&&clean[n-2]=='2'&&clean[n-3]=='%')n-=3;
	clean[n]=0;
	return httpredirect(d,cap,base,clean);
}
static int link(const char *ref){return ref[0]=='#'?keep(ref,len(ref)):resolve(ref,joined,sizeof(joined))<0?-1:keep(joined,len(joined));}

static int additem(int kind){
	if(itemcount==65534||grow(&items,&itemcap,itemcount+1,sizeof(*items))<0)return -1;
	struct item *t=items+itemcount;
	*t=(struct item){.kind=kind,.form=openform,.href=-1,.name=-1,.value=-1,.line=-1};
	return itemcount++;
}
static int restored(int i){
	if(!keeping||i>=keptcount||kept[i].kind!=items[i].kind)return 0;
	items[i].checked=kept[i].checked;items[i].text=kept[i].text;items[i].cap=kept[i].cap;kept[i].text=0;return 1;
}
static void hold(int i){
	const char *text=pool+items[i].value;
	int n=len(text)+1;
	if(grow(&items[i].text,&items[i].cap,n,1)==0)copybytes(items[i].text,text,n);
}
static void anchor(int i,int w){
	flushword();
	if(current()->n&&current()->n+space+w>room())newline();
	if(space&&current()->n)put1(' ',0,-1);
	space=0;
	int start=current()->n;
	for(int k=0;k<w;k++)put1(' ',0,i);
	items[i].line=linecount-1;items[i].col=current()->left+start;items[i].width=w;
}
static void control(void){
	char type[16];
	value("type",type,sizeof(type));
	int n=len(type),kind=same(type,n,"checkbox")?K_CHECK:same(type,n,"radio")?K_RADIO:same(type,n,"hidden")?K_HIDDEN:
		same(type,n,"submit")||same(type,n,"image")?K_SUBMIT:K_TEXT;
	if(openform<0||same(type,n,"button")||same(type,n,"reset")||same(type,n,"file"))return;
	int i=additem(kind);
	if(i<0)return;
	items[i].name=keepvalue("name");items[i].value=keepvalue("value");items[i].secret=same(type,n,"password");
	if(items[i].value<0)items[i].value=kind==K_SUBMIT?keep("Submit",6):kind==K_CHECK||kind==K_RADIO?keep("on",2):keep("",0);
	if(!restored(i)){if(kind==K_TEXT)hold(i);items[i].checked=!!attribute("checked");}
	if(kind==K_HIDDEN||(attr&HIDE))return;
	anchor(i,kind==K_TEXT?clamp(number10("size",FIELDW),4,room()-2)+2:kind==K_SUBMIT?clamp(len(pool+items[i].value),1,room()-4)+4:3);
}
static void image(void){
	char alt[128];
	int picked=-1,w=0,h=0;
	if((attr&HIDE)||value("src",scratch,sizeof(scratch))<1||begins(scratch,len(scratch),"data:"))return;
	int named=value("alt",alt,sizeof(alt));
	if(resolve(scratch,joined,sizeof(joined))==0){
		for(int i=0;i<picturecount&&picked<0;i++)if(pictures[i].spot<0&&eq(pictures[i].url,joined))picked=i;
		if(picked<0&&grow(&pictures,&picturecap,picturecount+1,sizeof(*pictures))==0&&number10("width",9)>4&&number10("height",9)>4){
			char *url=duplicate(joined);
			if(url){picked=picturecount++;pictures[picked]=(struct picture){.url=url,.spot=-1,.line=-1,.item=-1};}
		}
	}
	if(picked>=0)pictures[picked].spot=linecount-1;
	if(picked>=0&&pictures[picked].ready){
		struct picture *p=pictures+picked;
		w=(p->w+cellw-1)/cellw;h=(p->h+cellh-1)/cellh;
		flushword();
		if(current()->n&&current()->n+w>room())newline();
		space=0;
		int at=current()->n;
		for(int k=0;k<w&&k<room();k++)put1(' ',0,item);
		p->line=linecount-1;p->col=current()->left+at;p->rows=h;p->item=item;
		if(h>tall)tall=h;
		return;
	}
	if(named<0)copystr(alt,sizeof(alt),"image");
	if(alt[0]){letter('[');for(const char *p=alt,*e=p+len(alt);p<e;)character(decode(&p,e,0));letter(']');}
}

static const char blocks[]=" address article aside blockquote body center dd details dialog dir div dl dt fieldset figcaption figure footer form"
	" frameset h1 h2 h3 h4 h5 h6 header hr html legend li main menu nav noframes ol p pre section summary table tbody tfoot thead tr ul ";
static const char voids[]=" area base basefont br col embed frame hr img input link meta param source track wbr ";
static const char hidden[]=" head script style template title object audio video canvas svg map datalist noembed ";
static uint tagof(const char *s){return hash(s,len(s));}
enum { BLOCK=1, VOID=2, CONCEAL=4 };
static int traits(uint tag){
	static struct { uint tag; int bits; } known[256];
	static const char *const lists[]={blocks,voids,hidden};
	if(!known[tagof("p")&255].tag)for(int i=0;i<3;i++)for(const char *p=lists[i]+1;*p;p++){
		int n=0;while(p[n]!=' ')n++;
		uint t=hash(p,n),at=t&255;
		while(known[at].tag&&known[at].tag!=t)at=(at+1)&255;
		known[at].tag=t;known[at].bits|=1<<i;p+=n;
	}
	uint at=tag&255;
	while(known[at].tag&&known[at].tag!=tag)at=(at+1)&255;
	return known[at].tag?known[at].bits:0;
}
static void pop(int to){
	int block=0;
	for(int i=to;i<depth;i++)block|=stack[i].block;
	if(block){
		flushword();
		if(current()->n&&marker==cellcount&&stack[to].start<marker)newline();
		else breakline(0);
	}
	depth=to;attr=stack[to].attr;left=stack[to].left;item=stack[to].item;ordinal=stack[to].ordinal;
}
static int within(const char *name,const char *stop,const char *stop2){
	uint want=tagof(name),a=tagof(stop),b=tagof(stop2);
	for(int i=depth-1;i>=0;i--){
		if(stack[i].tag==want)return i;
		if(stack[i].tag==a||stack[i].tag==b)return -1;
	}
	return -1;
}
static void closeopen(const char *name,const char *stop,const char *stop2){int i=within(name,stop,stop2);if(i>=0)pop(i);}

static void declare(struct rule *r,const char *s,int n){
	const char *end=s+n;
	while(s<end){
		const char *p=s,*v,*e;
		while(s<end&&*s!=';'&&*s!='{')s++;
		if(s<end&&*s=='{'){
			for(int nest=0;s<end;){nest+=*s=='{';nest-=*s++=='}';if(!nest)break;}
			continue;
		}
		e=s;if(s<end)s++;
		while(p<e&&blankchar(*p))p++;
		if(e-p>3&&p[0]=='/'&&p[1]=='*'){int k=find(p,e-p,"*/");for(p=k<0?e:p+k+2;p<e&&blankchar(*p);p++);}
		for(v=p;v<e&&*v!=':';v++);
		if(v==e)continue;
		int k=v-p;while(k&&blankchar(p[k-1]))k--;
		for(v++;v<e&&blankchar(*v);v++);
		int m=e-v,on=0,off=0,strong=find(v,m,"!important");
		if(strong>=0)m=strong;
		struct rule *to=r+(strong>=0);
		while(m&&blankchar(v[m-1]))m--;
		if(same(p,k,"display")){
			int inside=begins(v,m,"inline");
			if(begins(v,m,"none"))on=HIDE;
			else if(!begins(v,m,"contents")){
				off=HIDE|FLEX;to->block=inside?-1:begins(v,m,"block")||begins(v,m,"flex")||begins(v,m,"grid")||begins(v,m,"list-item")?1:0;
				if(begins(inside?v+6:v,inside?m-6:m,inside?"-flex":"flex")){on=FLEX;off&=~FLEX;}
			}
		}else if(same(p,k,"flex-direction")||same(p,k,"flex-flow")){on=find(v,m,"column")>=0?COLUMN:0;off=on^COLUMN;}
		else if(same(p,k,"visibility"))on=begins(v,m,"hidden")?HIDE:0;
		else if((same(p,k,"clip")||same(p,k,"clip-path"))&&(begins(v,m,"rect(0")||begins(v,m,"rect(1px")||begins(v,m,"inset(50%")||begins(v,m,"inset(100%")))on=HIDE;
		else if((same(p,k,"list-style")||same(p,k,"list-style-type")))on=find(v,m,"none")>=0?BARE:0;
		else if(same(p,k,"font-weight")){
			int heavy=begins(v,m,"bold")||(m>=3&&*v>='6'&&*v<='9');
			on=heavy?BOLD:0;off=heavy?0:BOLD;
		}else if(same(p,k,"text-decoration")){on=begins(v,m,"underline")?UNDER:0;off=begins(v,m,"none")?UNDER:0;}
		else if(same(p,k,"text-align")){
			off=CENTER|RIGHT;on=begins(v,m,"center")?CENTER:begins(v,m,"right")||begins(v,m,"end")?RIGHT:0;off&=~on;
		}else if(same(p,k,"white-space")){on=begins(v,m,"pre")?PRE:0;off=on?0:PRE;}
		to->set=(to->set&~off)|on;to->clear=(to->clear&~on)|off;
	}
}
static int compound(struct match *m,const char *s,int n,uint *weight){
	int classes=0;
	for(int i=0;i<n;){
		char name[96];
		int kind=s[i]=='.'||s[i]=='#'?s[i++]:0,k=0;
		if(!kind&&s[i]=='*'){i++;continue;}
		if(!kind&&(begins(s+i,n-i,":not(:focus")||begins(s+i,n-i,":not(:active)")||begins(s+i,n-i,":not(:hover)"))){while(i<n&&s[i++]!=')');continue;}
		for(;i<n&&k<(int)sizeof(name);i++){
			int c=lower((uchar)s[i]);
			if(c=='\\'&&i+1<n)c=s[++i];
			else if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c>=128))break;
			name[k++]=c;
		}
		uint *to=kind=='.'?classes<2?&m->class[classes++]:0:kind=='#'?&m->id:&m->tag;
		if(!k||!to||*to)return -1;
		*to=hash(name,k);*weight+=kind=='#'?1<<16:kind?1<<8:1;
	}
	return 0;
}
static int selector(struct rule *r,const char *s,int n){
	while(n&&blankchar(*s))s++,n--;
	while(n&&blankchar(s[n-1]))n--;
	if(!n)return -1;
	int at=n,up;
	while(at&&!blankchar(s[at-1])&&s[at-1]!='>')at--;
	for(up=at;up&&(blankchar(s[up-1])||s[up-1]=='>');up--)r->parent|=s[up-1]=='>';
	return compound(&r->is,s+at,n-at,&r->weight)||compound(&r->in,s,up,&r->weight)?-1:0;
}
static void addrule(const struct rule *r){
	if(grow(&rules,&rulecap,rulecount+1,sizeof(*rules))<0)return;
	int *head=buckets+r->key%BUCKETS;
	rules[rulecount]=*r;rules[rulecount].next=*head;*head=++rulecount;
}
static int nested;
static int pixels(const char **at,const char *end){
	const char *p=*at;int v=0;
	while(p<end&&blankchar(*p))p++;
	if(nested<32&&begins(p,end-p,"calc(")){
		nested++;p+=5;v=pixels(&p,end);
		while(p<end&&blankchar(*p))p++;
		if(p<end&&(*p=='-'||*p=='+')){int less=*p++=='-',by=pixels(&p,end);v+=less?-by:by;}
		nested--;*at=p;return v;
	}
	while(p<end&&*p>='0'&&*p<='9'){if(v<100000)v=v*10+*p-'0';p++;}
	v*=100;
	if(p<end&&*p=='.')for(int unit=10;++p<end&&*p>='0'&&*p<='9';unit/=10)v+=(*p-'0')*unit;
	if(begins(p,end-p,"rem")||begins(p,end-p,"em"))v*=16;
	while(p<end&&lower(*p)>='a'&&lower(*p)<='z')p++;
	*at=p;return v;
}
static int compare(int a,const char **at,const char *end,int *result){
	const char *p=*at;
	while(p<end&&blankchar(*p))p++;
	if(p==end||(*p!='<'&&*p!='>'))return a;
	int more=*p++=='>',equals=p<end&&*p=='=';
	if(equals)p++;
	while(p<end&&blankchar(*p))p++;
	int b=begins(p,end-p,"width")?(p+=5,width*800):pixels(&p,end);
	*result&=(more?a>b:a<b)||(equals&&a==b);*at=p;return b;
}
static int feature(const char *s,int n){
	const char *end=s+n;int here=width*800,yes=1;
	while(s<end&&blankchar(*s))s++;
	n=end-s;
	if(begins(s,n,"min-width:")){s+=10;return here>=pixels(&s,end);}
	if(begins(s,n,"max-width:")){s+=10;return here<=pixels(&s,end);}
	if(begins(s,n,"width")||(n&&(*s=='.'||(*s>='0'&&*s<='9')))){
		int a=*s=='w'?(s+=5,here):pixels(&s,end);
		a=compare(a,&s,end,&yes);compare(a,&s,end,&yes);return yes;
	}
	if(begins(s,n,"prefers-color-scheme"))return find(s,n,"light")>=0;
	if(begins(s,n,"prefers-reduced-motion"))return find(s,n,"no-pref")<0;
	if(begins(s,n,"hover")||begins(s,n,"any-hover"))return find(s,n,"none")<0;
	return begins(s,n,"min-height")||(begins(s,n,"pointer")&&find(s,n,"fine")>=0)||find(s,n,"landscape")>=0;
}
static int media(const char *s,int n){
	int any=0,ok=1,not=0;
	for(int i=0;i<=n;){
		if(i==n||s[i]==','){any|=ok^not;ok=1;not=0;if(i++==n)break;continue;}
		if(blankchar(s[i])){i++;continue;}
		int k=i;
		if(s[i]=='('){
			for(int nest=0;i<n;){nest+=s[i]=='(';nest-=s[i++]==')';if(!nest)break;}
			nested++;
			ok&=nested<32&&(s[k+1]=='('?media(s+k+1,i-k-2):feature(s+k+1,i-k-2));
			nested--;
			continue;
		}
		while(i<n&&!blankchar(s[i])&&s[i]!='('&&s[i]!=',')i++;
		if(same(s+k,i-k,"not"))not=1;
		else if(same(s+k,i-k,"or")){any|=ok^not;ok=1;not=0;}
		else if(!same(s+k,i-k,"and")&&!same(s+k,i-k,"only")&&!same(s+k,i-k,"screen")&&!same(s+k,i-k,"all"))ok=0;
	}
	return any;
}
static const char *closing(const char *s,const char *end){
	for(int nest=1;s<end;s++){
		if(*s=='"'||*s=='\''){char q=*s;while(++s<end&&*s!=q)if(*s=='\\')s++;}
		else if(*s=='/'&&s+1<end&&s[1]=='*'){int k=find(s+2,end-s-2,"*/");if(k<0)return end;s+=k+3;}
		else if(*s=='{')nest++;
		else if(*s=='}'&&!--nest)return s;
	}
	return end;
}
static void stylesheet(const char *s,int n){
	const char *end=s+n;
	while(s<end){
		while(s<end&&(blankchar(*s)||*s=='}'))s++;
		if(end-s>1&&s[0]=='/'&&s[1]=='*'){int k=find(s+2,end-s-2,"*/");s=k<0?end:s+k+4;continue;}
		if(end-s>3&&s[0]=='<'&&s[1]=='!'){s+=4;continue;}
		const char *head=s;
		while(s<end&&*s!='{'&&*s!=';')s++;
		if(s==end)return;
		int heads=s-head;
		if(*s++==';')continue;
		if(*head=='@'&&(begins(head,heads,"@media")?media(head+6,heads-6):begins(head,heads,"@supports")?find(head,heads,"not")<0:begins(head,heads,"@layer")))continue;
		const char *body=s;
		s=closing(s,end);
		if(*head=='@')continue;
		struct rule style[2]={{.key=0}};
		declare(style,body,s-body);
		for(int i=0,k=0;i<=heads;i++)if(i==heads||head[i]==','){
			for(int strong=0;strong<2;strong++){
				struct rule r=style[strong];
				if((!r.set&&!r.clear&&!r.block)||selector(&r,head+k,i-k)<0)continue;
				r.weight+=strong<<24;r.key=r.is.id?r.is.id:r.is.class[0]?r.is.class[0]:r.is.tag;
				addrule(&r);
			}
			k=i+1;
		}
	}
}
static void describe(struct element *e,uint tag){
	struct attribute *c=attribute("class"),*d=attribute("id");int n=0;
	*e=(struct element){.tag=tag,.id=d?hash(d->value,d->vlen):0,.row=-1};
	for(int i=0;c&&i<c->vlen&&n<CLASSES;){
		while(i<c->vlen&&blankchar(c->value[i]))i++;
		int k=i;while(i<c->vlen&&!blankchar(c->value[i]))i++;
		if(i>k)e->class[n++]=hash(c->value+k,i-k);
	}
}
static int matches(const struct match *m,const struct element *e){
	if((m->tag&&m->tag!=e->tag)||(m->id&&m->id!=e->id))return 0;
	for(int i=0;i<2&&m->class[i];i++){
		int k=0;while(k<CLASSES&&e->class[k]!=m->class[i])k++;
		if(k==CLASSES)return 0;
	}
	return 1;
}
static int applies(const struct rule *r,const struct element *e){
	if(!matches(&r->is,e))return 0;
	if(!r->in.tag&&!r->in.id&&!r->in.class[0])return 1;
	for(int i=depth-1;i>0;i--){if(matches(&r->in,stack+i))return 1;if(r->parent)return 0;}
	return 0;
}
static void applyrules(const struct element *e,ushort *a,int *block){
	int hits[128],hit=0;
	struct attribute *style=attribute("style");
	for(int k=-3;k<CLASSES;k++){
		uint key=k==-3?0:k==-2?e->tag:k==-1?e->id:e->class[k];
		if(!key&&k!=-3)continue;
		for(int i=buckets[key%BUCKETS];i&&hit<128;i=rules[i-1].next){
			if(rules[i-1].key!=key||!applies(rules+i-1,e))continue;
			int at=hit++;
			for(;at&&(rules[hits[at-1]].weight>rules[i-1].weight||(rules[hits[at-1]].weight==rules[i-1].weight&&hits[at-1]>i-1));at--)hits[at]=hits[at-1];
			hits[at]=i-1;
		}
	}
	struct rule own[2]={{.key=0}};
	if(style)declare(own,style->value,style->vlen);
	for(int i=0,inlined=!style;i<hit||!inlined;){
		struct rule *r=i<hit&&(inlined||!(rules[hits[i]].weight>>24))?rules+hits[i++]:(inlined=1,own);
		*a=(*a&~r->clear)|r->set;if(r->block)*block=r->block>0;
	}
	*a=(*a&~own[1].clear)|own[1].set;if(own[1].block)*block=own[1].block>0;
}

static void meta(void){
	char kind[32];
	if(value("charset",kind,sizeof(kind))>0)latin=begins(kind,len(kind),"iso-8859")||begins(kind,len(kind),"windows-125");
	if(value("http-equiv",kind,sizeof(kind))<1||value("content",scratch,sizeof(scratch))<1)return;
	int n=len(scratch),at=find(scratch,n,"charset=");
	if(same(kind,len(kind),"content-type")&&at>=0)latin=begins(scratch+at+8,n-at-8,"iso-8859")||begins(scratch+at+8,n-at-8,"windows-125");
	at=find(scratch,n,"url=");
	if(same(kind,len(kind),"refresh")&&at>=0&&scratch[0]=='0'){
		char *u=scratch+at+4;
		if(*u=='\''||*u=='"'){u++;int e=len(u);if(e&&(u[e-1]=='\''||u[e-1]=='"'))u[e-1]=0;}
		if(resolve(u,refreshurl,sizeof(refreshurl))==0)refresh=1;
	}
}
static void sheetlink(void){
	char rel[32];struct attribute *only=attribute("media");
	if(value("rel",rel,sizeof(rel))<1||!begins(rel,len(rel),"stylesheet")||(only&&!media(only->value,only->vlen)))return;
	if(value("href",scratch,sizeof(scratch))<1||resolve(scratch,joined,sizeof(joined))<0)return;
	int i=0;while(i<sheetcount&&!eq(sheets[i].url,joined))i++;
	if(i<sheetcount){
		for(int k=0;k<sheets[i].n;k++)addrule(sheets[i].rules+k);
		return;
	}
	char *url=grow(&sheets,&sheetcap,sheetcount+1,sizeof(*sheets))<0?0:duplicate(joined);
	if(url)sheets[sheetcount++]=(struct sheet){url,0,0};
}
static void bookmark(void){
	struct attribute *a=attribute("id");
	if(!a)a=attribute("name");
	if(!a||visit<0)return;
	const char *f=visits[visit].url;
	while(*f&&*f!='#')f++;
	if(*f&&len(f+1)==a->vlen&&hash(f+1,a->vlen)==hash(a->value,a->vlen)&&restore==-1){
		flushword();restore=linecount-1+(current()->n?0:blank);
	}
}
static int beside(struct element *parent){
	flushword();
	struct line *l=lines+linecount-2;
	if(!current()->n&&linecount>1&&parent->row>=l->start&&parent->row<cellcount&&l->n&&!tall&&!l->align&&l->left==left&&l->n<room()-8){linecount--;blank=0;}
	int joined=current()->n>0;
	if(joined&&marker!=cellcount){put1(' ',0,-1);space=1;marker=cellcount;}
	parent->row=cellcount;return joined;
}
static void begin(const char *name,int n){
	char text[256];
	uint tag=hash(name,n);
	int kinds=traits(tag),block=kinds&BLOCK,empty=kinds&VOID;
	bookmark();
	if(same(name,n,"base")){if(value("href",text,sizeof(text))>0&&resolve(text,joined,sizeof(joined))==0)copystr(base,sizeof(base),joined);return;}
	if(same(name,n,"meta")){meta();return;}
	if(same(name,n,"link")){sheetlink();return;}
	if(block)closeopen("head","html","html");
	if(same(name,n,"li"))closeopen("li","ul","ol");
	else if(same(name,n,"dt")||same(name,n,"dd")){closeopen("dt","dl","table");closeopen("dd","dl","table");}
	else if(same(name,n,"tr"))closeopen("tr","table","table");
	else if(same(name,n,"td")||same(name,n,"th")){closeopen("td","tr","table");closeopen("th","tr","table");}
	else if(block)closeopen("p","td","table");
	struct element self,*parent=stack+depth-1;
	struct attribute *named=attribute("class");
	int summary=parent->fold&&same(name,n,"summary"),cell=same(name,n,"td")||same(name,n,"th"),gone=(kinds&CONCEAL)||(same(name,n,"dialog")&&!attribute("open"))||attribute("hidden")||attribute("popover")||(!cell&&named&&find(named->value,named->vlen,"line-number")>=0);
	ushort outer=summary?parent->attr:attr,a=outer&~(FLEX|COLUMN);
	describe(&self,tag);
	int heading=n==2&&lower(name[0])=='h'&&name[1]>='1'&&name[1]<='6';
	if(heading||same(name,n,"b")||same(name,n,"strong")||same(name,n,"th"))a|=BOLD;
	if(same(name,n,"pre")||same(name,n,"textarea")||same(name,n,"listing"))a|=PRE;
	if(same(name,n,"center"))a|=CENTER;
	if(same(name,n,"table"))a&=~(CENTER|RIGHT);
	if(same(name,n,"u")||same(name,n,"ins"))a|=UNDER;
	int href=-1;
	if(same(name,n,"a")&&value("href",scratch,sizeof(scratch))>0){a|=UNDER;href=link(scratch);}
	if(block&&value("align",text,sizeof(text))>0&&!same(name,n,"table"))a=(a&~(CENTER|RIGHT))|(begins(text,len(text),"center")?CENTER:begins(text,len(text),"right")?RIGHT:0);
	applyrules(&self,&a,&block);
	a|=gone?HIDE:outer&HIDE;
	if(a&HIDE)block=0;
	int flows=!(a&HIDE)&&(cell||(attr&(FLEX|COLUMN))==FLEX);
	if(same(name,n,"button"))a|=TIGHT;
	if((a&TIGHT)&&(block||flows)&&!same(name,n,"button")){flushword();space=cellcount>opened;block=flows=0;}
	if((flows&&!cell)||(a&TIGHT))a&=~(CENTER|RIGHT);
	else if(!block&&!cell)a=(a&~(CENTER|RIGHT))|(outer&(CENTER|RIGHT));
	if(empty){
		if(a&HIDE)return;
		if(flows&&!same(name,n,"br")){flushword();space=current()->n>0;}
		if(same(name,n,"br")){flushword();newline();}
		else if(same(name,n,"hr")){breakline(0);for(int i=0;i<room();i++)put1('-',0,-1);breakline(0);}
		else if(same(name,n,"img"))image();
		else if(same(name,n,"input"))control();
		else if(same(name,n,"frame")&&value("src",scratch,sizeof(scratch))>0){
			int i=additem(K_LINK);
			if(i<0)return;
			items[i].href=link(scratch);breakline(0);item=i;attr|=UNDER;
			literal("[frame: ");literal(value("name",text,sizeof(text))>0?text:scratch);letter(']');
			breakline(0);item=-1;attr&=~UNDER;
		}
		return;
	}
	if(depth==DEPTH-1)return;
	if(flows){if(!beside(parent)&&!cell)breakline(0);block|=!cell;}
	else if(block){
		int margin=heading||same(name,n,"p")||same(name,n,"pre")||same(name,n,"blockquote")||same(name,n,"table")||
			same(name,n,"dl")||((same(name,n,"ul")||same(name,n,"ol"))&&within("ul","body","table")<0&&within("ol","body","table")<0);
		breakline(margin);
	}
	self.attr=attr;self.block=block;self.left=left;self.item=item;self.ordinal=ordinal;self.start=cellcount;
	stack[depth++]=self;
	attr=a;
	if(href>=0){int i=additem(K_LINK);if(i>=0){items[i].href=href;item=i;}}
	if(same(name,n,"form")&&grow(&forms,&formcap,formcount+1,sizeof(*forms))==0){
		value("action",scratch,sizeof(scratch));
		value("method",text,sizeof(text));
		int action=resolve(scratch,joined,sizeof(joined))<0?-1:keep(joined,len(joined));
		int post=same(text,len(text),"post");
		value("enctype",text,sizeof(text));
		openform=formcount;forms[formcount++]=(struct form){action,post,same(text,len(text),"multipart/form-data")};
	}
	if(same(name,n,"details")){
		int i=additem(K_FOLD);
		if(i>=0){
			if(!restored(i))items[i].checked=!!attribute("open");
			stack[depth-1].fold=i+1;
			if(!items[i].checked)attr|=HIDE;
		}
	}
	if(summary&&!(attr&HIDE)){item=parent->fold-1;literal(items[item].checked?"[-]":"[+]");space=1;character(' ');}
	if(same(name,n,"ul")||same(name,n,"ol")||same(name,n,"menu")||same(name,n,"dir")){if(!(attr&BARE))left+=4;ordinal=same(name,n,"ol")?number10("start",1):0;}
	if(same(name,n,"blockquote")||same(name,n,"dd"))left+=4;
	if(left>width/2)left=width/2;
	if(same(name,n,"li")&&!flows&&!(attr&(HIDE|BARE))){
		int in=left,mark=stack[depth-1].ordinal;
		left=left>=4?left-4:0;
		if(mark){
			char t[12];int k=fmtint(t,mark);
			for(int i=k;i<2;i++)put1(' ',0,-1);
			for(int i=0;i<k;i++)put1(t[i],0,-1);
			put1('.',0,-1);put1(' ',0,-1);
			stack[depth-1].ordinal++;
		}else{put1(' ',0,-1);put1(' ',0,-1);put1('*',0,-1);put1(' ',0,-1);}
		left=in;marker=cellcount;
	}
	if(same(name,n,"button")&&openform>=0&&!(attr&HIDE)){
		value("type",text,sizeof(text));
		int i=same(text,len(text),"button")||same(text,len(text),"reset")?-1:additem(K_SUBMIT);
		if(i>=0){
			items[i].name=keepvalue("name");items[i].value=keepvalue("value");
			if(items[i].value<0)items[i].value=keep("",0);
			items[i].href=keepvalue(attribute("aria-label")?"aria-label":"title");
			item=i;letter('[');opened=cellcount+wordlen;
		}
	}
	if((same(name,n,"iframe")||same(name,n,"include-fragment"))&&value("src",scratch,sizeof(scratch))>0&&!(attr&HIDE)){
		int i=additem(K_LINK);
		if(i>=0){items[i].href=link(scratch);item=i;literal(same(name,n,"iframe")?"[frame]":"[load]");}
	}
}
static void finish(const char *name,int n){
	uint tag=hash(name,n),table=tagof("table");
	int i=depth-1;
	while(i>0&&stack[i].tag!=tag&&stack[i].tag!=table)i--;
	if(i<=0||stack[i].tag!=tag){if(same(name,n,"p"))breakline(1);return;}
	if(same(name,n,"form"))openform=-1;
	if(same(name,n,"button")&&item>=0&&items[item].kind==K_SUBMIT){
		if(cellcount+wordlen==opened&&items[item].href>=0)literal(pool+items[item].href);
		letter(']');
	}
	int seen=!(attr&HIDE);
	pop(i);
	if(!seen)return;
	if((same(name,n,"p")||(n==2&&lower(name[0])=='h'))&&!blank)blank=1;
	if(same(name,n,"ul")||same(name,n,"ol")||same(name,n,"pre")||same(name,n,"table")||same(name,n,"blockquote")||same(name,n,"dl"))if(left==0&&!blank)blank=1;
}
static const char *tagattributes(const char *p,const char *end){
	attrcount=0;
	while(p<end&&*p!='>'){
		while(p<end&&(blankchar(*p)||*p=='/'))p++;
		const char *n=p;
		while(p<end&&!blankchar(*p)&&*p!='='&&*p!='>'&&*p!='/')p++;
		struct attribute a={n,"",p-n,0};
		while(p<end&&blankchar(*p))p++;
		if(p<end&&*p=='='){
			for(p++;p<end&&blankchar(*p);p++);
			char q=p<end&&(*p=='"'||*p=='\'')?*p++:0;
			a.value=p;
			while(p<end&&(q?*p!=q:!blankchar(*p)&&*p!='>'))p++;
			a.vlen=p-a.value;
			if(q&&p<end)p++;
		}
		if(a.nlen&&attrcount<24)attributes[attrcount++]=a;
		else if(!a.nlen&&p<end&&*p!='>')p++;
	}
	return p<end?p+1:p;
}
static void select(const char *p,const char *end){
	char text[128];
	int i=openform<0?-1:additem(K_SELECT),widest=1,chosen=0;
	if(i<0)return;
	items[i].name=keepvalue("name");
	items[i].options=optioncount;
	while(p<end){
		int at=find(p,end-p,"<option");
		if(at<0)break;
		p=tagattributes(p+at+7,end);
		int n=0,has=keepvalue("value");
		if(attribute("selected"))chosen=items[i].count;
		while(p<end&&blankchar(*p))p++;
		while(p<end&&*p!='<'&&n<(int)sizeof(text)-5){uint c=next(&p,end);n+=utf8(text+n,c<128&&blankchar(c)?' ':c);}
		while(n&&text[n-1]==' ')n--;
		text[n]=0;if(n>widest)widest=n;
		if(grow(&options,&optioncap,optioncount+1,sizeof(*options))<0)break;
		int label=keep(text,n);
		options[optioncount++]=(struct option){label,has<0?label:has};items[i].count++;
	}
	if(!restored(i))items[i].checked=chosen;
	if(!(attr&HIDE)&&items[i].count)anchor(i,clamp(widest,1,room()-4)+4);
}
static void textarea(const char *p,const char *end){
	int i=openform<0?-1:additem(K_TEXT);
	if(i<0)return;
	items[i].name=keepvalue("name");items[i].value=keeptext(p,end);items[i].multi=1;
	if(!restored(i))hold(i);
	if(!(attr&HIDE))anchor(i,clamp(number10("cols",FIELDW),4,room()-2)+2);
}
static void markup(const char *p,const char *end){
	while(p<end&&!full){
		if(*p!='<'){character(next(&p,end));continue;}
		if(end-p>=4&&p[1]=='!'&&p[2]=='-'&&p[3]=='-'){int k=find(p+4,end-p-4,"-->");p=k<0?end:p+k+7;continue;}
		int closing=p+1<end&&p[1]=='/',n=0;
		const char *name=p+1+closing;
		while(name+n<end&&((lower(name[n])>='a'&&lower(name[n])<='z')||(n&&((name[n]>='0'&&name[n]<='9')||name[n]=='-'))))n++;
		if(!n){
			if(p+1<end&&(p[1]=='!'||p[1]=='?'||p[1]=='/')){while(p<end&&*p!='>')p++;if(p<end)p++;}
			else{character('<');p++;}
			continue;
		}
		p=tagattributes(name+n,end);
		if(closing){finish(name,n);continue;}
		static const char *const raw[]={"script","style","title","select","textarea",0};
		int k=0;while(raw[k]&&!same(name,n,raw[k]))k++;
		if(!raw[k]){begin(name,n);continue;}
		char stop[16]="</";append(stop,sizeof(stop),raw[k]);
		int m=find(p,end-p,stop);
		const char *last=m<0?end:p+m;
		struct attribute *only=attribute("media");
		if(k==1&&(!only||media(only->value,only->vlen)))stylesheet(p,last-p);
		else if(k==2&&!title[0]){int t=0;while(p<last&&t<(int)sizeof(title)-5){uint c=next(&p,last);const char *s=plain(c);if(s){for(;*s&&t<(int)sizeof(title)-5;s++)title[t++]=*s;}else t+=utf8(title+t,c<32?' ':c);}title[t]=0;}
		else if(k==3)select(p,last);
		else if(k==4)textarea(p,last);
		p=last;
	}
	flushword();
}

static void layout(int preserve){
	struct item *swap=kept;int cap=keptcap;
	if(!page)return;
	kept=items;keptcap=itemcap;keptcount=itemcount;items=swap;itemcap=cap;keeping=preserve;
	cellcount=linecount=itemcount=formcount=optioncount=poolcount=rulecount=0;
	for(int i=0;i<BUCKETS;i++)buckets[i]=0;
	openform=-1;depth=attr=marker=blank=space=wordlen=tall=left=ordinal=full=refresh=0;item=-1;title[0]=0;
	for(int i=0;i<picturecount;i++)pictures[i].line=pictures[i].spot=-1;
	copystr(base,sizeof(base),page->url);
	int typed=len(page->type),html=begins(page->type,typed,"text/html")||begins(page->type,typed,"application/xhtml");
	latin=find(page->type,typed,"charset=iso-8859")>=0||find(page->type,typed,"charset=windows-125")>=0;
	openline();
	if(!linecount)return;
	stack[0]=(struct element){.block=1,.item=-1,.row=-1};depth=1;
	if(html)markup(page->body,page->body+page->n);
	else{
		attr=PRE;
		for(const char *p=page->body,*e=p+page->n;p<e&&!full;)character(decode(&p,e,latin));
		flushword();
	}
	if(linecount>1&&!current()->n)linecount--;
	for(int i=0;i<keptcount;i++)free(kept[i].text);
	keptcount=0;
	if(focus>=itemcount||(editing==1&&items[focus].kind!=K_TEXT)){focus=-1;if(editing==1)editing=0;}
	dirty=1;stale=0;
	if(full)copystr(status,sizeof(status),"page truncated: out of memory");
}

static int view(void){return height>3?height-2:1;}
static void scroll(int to){top=clamp(to,0,linecount>view()?linecount-view():0);}
static void temporary(char *d,const char *kind,int i){
	int n=8;
	copybytes(d,"/tmp/stray",n);n+=fmtint(d+n,S(GETPID,0,0,0));
	copybytes(d+n,kind,1);n++;d[n+fmtint(d+n,i)]=0;
}
static void picturefile(char *d,int i){temporary(d,"p",i);}
static struct entry *cached(const char *url,int post){
	for(int i=0;i<CACHE;i++)if(cache[i].url&&!cache[i].cut&&cache[i].post==post&&eq(cache[i].url,url)){cache[i].age=++clock;return cache+i;}
	return 0;
}
static void drop(struct entry *e){free(e->url);free(e->body);*e=(struct entry){0};}
static struct entry *store(const char *url,char *body,int n,const char *type,int code,int post){
	struct entry *slot=cached(url,post);
	if(slot&&slot!=page)drop(slot);
	else if(slot)slot->cut=1;
	for(;;){
		struct entry *old=0;int bytes=n;
		slot=0;
		for(int i=0;i<CACHE;i++){
			if(!cache[i].url){slot=cache+i;continue;}
			bytes+=cache[i].n;
			if(cache+i!=page&&(!old||cache[i].age<old->age))old=cache+i;
		}
		if((slot&&bytes<=CACHEBYTES)||!old)break;
		drop(old);
	}
	char *name=slot?duplicate(url):0;
	if(!name){free(body);return 0;}
	*slot=(struct entry){.url=name,.body=body,.n=n,.status=code,.age=++clock,.post=post};
	copystr(slot->type,sizeof(slot->type),type);
	return slot;
}
static void leave(void){
	char path[48];
	for(int i=0;i<sheetcount;i++){free(sheets[i].url);free(sheets[i].rules);}
	for(int i=0;i<picturecount;i++){if(pictures[i].ready){picturefile(path,i);S(UNLINK,path,0,0);}free(pictures[i].url);}
	sheetcount=picturecount=nextsheet=stale=pictured=0;focus=-1;if(editing==1)editing=0;
}
static void escape(char *d,int cap,const char *s){
	for(;*s;s++)if(append(d,cap,*s=='<'?"&lt;":*s=='&'?"&amp;":*s=='"'?"&quot;":(char[]){*s,0})<0)return;
}
static void message(const char *heading,const char *detail){
	int cap=8192;char *body=malloc(cap),url[URLMAX];
	if(!body)return;
	copystr(body,cap,"<title>");append(body,cap,heading);append(body,cap,"</title><h1>");append(body,cap,heading);append(body,cap,"</h1><p>");
	escape(body,cap,detail);append(body,cap,"<p>");escape(body,cap,job->url);
	copystr(url,sizeof(url)-8,job->url);append(url,sizeof(url),"#error");
	leave();
	struct entry *e=store(url,body,len(body),"text/html",0,0);
	if(e){page=e;top=0;layout(0);}
}

static int origin(const char *url){
	int n=0;
	for(int bars=0;url[n]&&(bars+=url[n]=='/')<3;)n++;
	return n;
}
static void stop(struct job *j){
	int rc;
	if(j->pid<=0)return;
	close(j->to);close(j->fd);S(KILL,j->pid,15,0);wait(j->pid,&rc);
	free(j->buf);j->buf=0;j->cap=j->pid=j->active=0;dirty=1;
}
static int start(struct job *j){
	int down[2],up[2];
	if(S(PIPE,down,0,0)<0)return -1;
	if(S(PIPE,up,0,0)<0){close(down[0]);close(down[1]);return -1;}
	int pid=vfork();
	if(!pid){
		int null=open("/dev/null",WR);
		if(dup(down[0],0)<0||dup(up[1],1)<0||dup(null,2)<0)exit(126);
		closerest();
		char *args[]={"/bin/httpsget","-k",0};
		exec(args[0],args,env);exit(127);
	}
	close(down[0]);close(up[1]);
	if(pid<0){close(down[1]);close(up[0]);return -1;}
	j->pid=pid;j->to=down[1];j->fd=up[0];j->host[0]=0;return 0;
}
static struct job *vacant(const char *url){
	struct job *best=0;int most=0;
	for(int i=0;i<JOBS;i++){
		struct job *j=jobs+i;
		int score=j->active?0:j->pid<=0?1:equal(url,origin(url),j->host)?3:2;
		if(score>most){most=score;best=j;}
	}
	return best;
}
static int loading(int kind){int n=0;for(int i=0;i<JOBS;i++)n+=jobs[i].active&&(kind<0||jobs[i].kind==kind);return n;}
static struct entry *accept(struct job *j,int head,const char *type,int code){
	int n=j->n-head;
	copybytes(j->buf,j->buf+head,n);
	char *body=realloc(j->buf,n+1);
	if(!body)body=j->buf;
	j->buf=0;j->cap=0;
	return store(j->url,body,n,type,code,j->post);
}
static void settle(struct job *j){
	if(page!=&draft||j->kind!=PAGE_LOAD)return;
	page=accept(j,draft.body-j->buf,draft.type,200);
	if(page)page->cut=1;
}
static void cancel(void){
	for(int i=0;i<JOBS;i++)if(jobs[i].active){settle(jobs+i);stop(jobs+i);}
}
static int convert(struct entry *e,int index){
	char source[48],middle[48],target[48],text[16];int rc=1,f,ok=-1,used=0;
	temporary(source,"s",0);temporary(middle,"m",0);picturefile(target,index);
	f=open(source,WR|CREATE|TRUNC);
	if(f<0)return -1;
	int written=send(f,e->body,e->n);
	close(f);
	int pid=written<0?-1:vfork();
	if(!pid){
		int null=open("/dev/null",WR);
		dup(null,1);dup(null,2);
		char size[24],*args[]={"/bin/img2ppm","-m",size,source,middle,0};
		int n=fmtint(size,(width-2)*cellw);
		size[n++]='x';size[n+fmtint(size+n,65535)]=0;
		exec(args[0],args,env);exit(127);
	}
	if(pid>0)wait(pid,&rc);
	S(UNLINK,source,0,0);
	f=rc?-1:open(middle,RD);
	if(f<0)return -1;
	int size[3]={0,0,0};
	for(int i=-1;i<3;i++){
		used=0;
		while(used<(int)sizeof(text)-1&&read(f,text+used,1)==1&&!blankchar(text[used]))used++;
		text[used]=0;
		if(i>=0)size[i]=integer(text);
	}
	int w=size[0],h=size[1],o=open(target,WR|CREATE|TRUNC);
	uchar *row=w>0&&w<=65535&&h<=65535?malloc(w*3):0;
	if(o>=0&&row&&h>0&&size[2]==255){
		static const uchar bayer[4][4]={{0,8,2,10},{12,4,14,6},{3,11,1,9},{15,7,13,5}};
		struct {uint magic;ushort w,h;} head={0x31474d49,w,h};
		ok=send(o,&head,sizeof(head));
		for(int y=0;y<h&&!ok;y++){
			for(used=0;used<w*3;){int k=read(f,row+used,w*3-used);if(k<=0){ok=-1;break;}used+=k;}
			for(int x=0;x<w;x++){
				int v[3];
				for(int k=0;k<3;k++)v[k]=(row[x*3+k]*5*16+255*bayer[y&3][x&3]+127)/(255*16);
				row[x]=v[0]*36+v[1]*6+v[2];
			}
			if(!ok)ok=send(o,row,w);
		}
	}
	free(row);close(f);if(o>=0)close(o);
	S(UNLINK,middle,0,0);
	if(ok){S(UNLINK,target,0,0);return -1;}
	pictures[index].w=w;pictures[index].h=h;pictures[index].ready=1;return 0;
}
static int readable(const char *type){
	static const char *const kinds[]={"text/","application/xhtml","application/json","application/xml","application/javascript",0};
	for(int i=0;kinds[i];i++)if(begins(type,len(type),kinds[i]))return 1;
	return !type[0];
}
static void navigate(const char *url,int push);
static void reflow(void);
static int unescape(struct text *t,const char *s,const char *end){
	for(;s<end&&*s!='"';s++){
		if(*s!='\\'){add(t,s,1);continue;}
		if(++s==end)break;
		if(*s=='u'&&end-s>4){
			char hex[12]="&#x",*d=hex+3;
			for(int i=1;i<5;i++)*d++=s[i];
			*d++=';';add(t,hex,d-hex);s+=4;
		}else add(t,*s=='n'||*s=='t'?" ":s,1);
	}
	return s<end;
}
static int member(struct text *t,const char *name,const char *s,const char *end){
	char key[32]="\"";
	append(key,sizeof(key),name);append(key,sizeof(key),"\":");
	int at=find(s,end-s,key);
	if(at<0)return 0;
	s+=at+len(key);
	if(s<end&&*s=='"')return unescape(t,s+1,end);
	while(s<end&&*s>='0'&&*s<='9')add(t,s++,1);
	return 1;
}
static const char *object(const char **at,const char *end){
	const char *s=*at;
	while(s<end&&*s!='{'&&*s!=']'&&*s!='}')s++;
	if(s==end||*s!='{')return 0;
	*at=closing(s+1,end);return s;
}
static void replace(struct entry *e,struct text *t){
	if(full||!t->s){free(t->s);return;}
	free(e->body);e->body=t->s;e->n=t->n;copystr(e->type,sizeof(e->type),"text/html; charset=utf-8");
}
static void boards(struct entry *e){
	const char *s=e->body,*end=s+e->n,*o;struct text t={0};
	if(!eq(e->url,BOARDS)||!e->n||*s!='{')return;
	adds(&t,"<title>4chan</title><h1>4chan</h1><p>Boards for work are marked with a star.<ul>");
	for(s++;(o=object(&s,end));s+=s<end){
		struct text name={0},work={0};
		if(member(&name,"board",o,s)){
			member(&work,"ws_board",o,s);
			adds(&t,"<li><a href=https://boards.4chan.org/");adds(&t,name.s);adds(&t,"/>/");adds(&t,name.s);adds(&t,"/ - ");
			member(&t,"title",o,s);adds(&t,work.s&&*work.s=='1'?"</a> *":"</a>");
		}
		free(name.s);free(work.s);
	}
	adds(&t,"</ul>");replace(e,&t);
}
static const char threads[]="var catalog = {\"threads\":{",site[]="https://boards.4chan.org/";
static int listed(struct entry *e){return starts(e->url,site)?find(e->body,e->n,threads):-1;}
static void catalog(struct entry *e){
	const char *s=e->body,*end=s+e->n,*board=e->url+sizeof(site)-1,*o;
	int at=listed(e),n=0;
	if(at<0)return;
	while(board[n]&&board[n]!='/')n++;
	struct text t={0};
	adds(&t,"<title>/");add(&t,board,n);adds(&t,"/ - Catalog - 4chan</title><h1>/");add(&t,board,n);
	adds(&t,"/ - Catalog</h1><p><a href=./>Index</a> <a href=archive>Archive</a>");
	for(s+=at+sizeof(threads)-1;(o=object(&s,end));s+=s<end){
		const char *id=o;int digits=0;
		while(id>e->body&&(*id<'0'||*id>'9'))id--;
		for(id++;id[-1]>='0'&&id[-1]<='9';id--)digits++;
		adds(&t,"<hr><p><a href=thread/");add(&t,id,digits);adds(&t,"><img alt=\"");
		if(!member(&t,"file",o,s))adds(&t,"no picture");
		adds(&t,"\" src=\"//i.4cdn.org/");add(&t,board,n);adds(&t,"/");member(&t,"imgurl",o,s);
		adds(&t,"s.jpg\"></a><br><a href=thread/");add(&t,id,digits);adds(&t,"><b>");
		int before=t.n;
		member(&t,"sub",o,s);
		if(t.n==before){adds(&t,"No.");add(&t,id,digits);}
		adds(&t,"</b></a><br>");member(&t,"teaser",o,s);
		adds(&t,"<br>");member(&t,"r",o,s);adds(&t," replies, ");member(&t,"i",o,s);adds(&t," pictures");
	}
	replace(e,&t);
}
static void show_page(struct entry *e){
	char url[URLMAX];
	if(e!=&draft){boards(e);catalog(e);}
	if(!readable(e->type)){
		int cap=len(e->url)+len(e->type)+256,picture=begins(e->type,len(e->type),"image/");char *body=malloc(cap);
		if(!body)return;
		copystr(body,cap,picture?"<title>image</title><img alt=\"unsupported image\" src=\"":"<title>file</title><p>Press s to save this file.<p>");
		if(picture){escape(body,cap,e->url);append(body,cap,"\">");}
		else append(body,cap,e->type);
		copystr(url,sizeof(url)-8,e->url);append(url,sizeof(url),"#view");
		e=store(url,body,len(body),"text/html",200,0);
		if(!e)return;
	}
	int again=page==&draft;
	if(!again)leave();
	page=e;
	if(again&&top!=landed){restore=0;reflow();landed=-1;}
	else{
		const char *f=visits[visit].url;
		while(*f&&*f!='#')f++;
		restore=*f&&!visits[visit].top?-1:visits[visit].top;
		layout(again);scroll(restore<0?0:restore);landed=top;
	}
	if(page!=&draft&&refresh&&refreshes++<5){copystr(scratch,sizeof(scratch),refreshurl);navigate(scratch,1);}
}
static void relayout(void){if(!stale){stale=1;stalesince=S(MONOTICKS,0,0,0);}}
static void deliver(struct entry *e){
	if(job->kind==PAGE_LOAD){if(e)show_page(e);else if(page==&draft)page=0;return;}
	if(job->kind==SHEET_LOAD){
		if(e&&e->status==200){
			struct sheet *t=sheets+job->index;
			int from=rulecount;
			stylesheet(e->body,e->n);
			t->n=rulecount-from;t->rules=malloc(t->n*sizeof(*rules)+1);rulecount=from;
			if(t->rules)copybytes(t->rules,rules+from,t->n*sizeof(*rules));
			else t->n=0;
		}
		int styles=0;
		for(int i=0;i<sheetcount;i++)styles+=sheets[i].n;
		if(styles&&nextsheet==sheetcount&&!loading(SHEET_LOAD))relayout();
	}else if(e&&e->status==200&&convert(e,job->index)==0)relayout();
}
static void failed(const char *why){
	if(job->kind!=PAGE_LOAD){deliver(0);return;}
	if(page==&draft){settle(job);copystr(status,sizeof(status),"stopped: ");append(status,sizeof(status),why);dirty=1;}
	else message("Cannot open page",why);
}
static void local(void){
	const char *path=job->url+16,*dot=0;struct stat st;int f,n=0,k;char *body;
	if(stat(path,&st)<0||st.type!=REG||st.size>BODYMAX||(f=open(path,RD))<0){failed("no such file");return;}
	body=malloc(st.size+1);
	while(body&&n<st.size&&(k=read(f,body+n,st.size-n))>0)n+=k;
	close(f);
	if(!body){failed("out of memory");return;}
	for(const char *p=path;*p;p++)if(*p=='.')dot=p;
	int html=dot&&(eq(dot,".html")||eq(dot,".htm")),image=dot&&(eq(dot,".png")||eq(dot,".jpg")||eq(dot,".jpeg")||eq(dot,".gif")||eq(dot,".ppm"));
	deliver(store(job->url,body,n,html?"text/html":image?"image/local":"text/plain",200,0));
}
static int numbers(const char *s,int *v,int most){
	int n=0;
	while(*s&&n<most){
		if(*s<'0'||*s>'9'){s++;continue;}
		for(v[n]=0;*s>='0'&&*s<='9';s++)if(v[n]<100000)v[n]=v[n]*10+*s-'0';
		n++;
	}
	return n;
}
static int seconds(int year,int month,int day,const int *clock){
	if(year<1970)return 1;
	if(year>2037)return 0x7fffffff;
	if(month<3){month+=12;year--;}
	return (year*365+year/4-year/100+year/400+(month*153-457)/5+day-719469)*86400+clock[0]*3600+clock[1]*60+clock[2];
}
static int now(void){
	char t[64];int v[6];
	return readtext("/kern/rtc",t,sizeof(t))<0||numbers(t,v,6)<6?0:seconds(v[0],v[1],v[2],v+3);
}
static int date(const char *s){
	static const char months[]="janfebmaraprmayjunjulaugsepoctnovdec";
	int v[5];
	if(numbers(s,v,5)<5)return 0;
	for(int i=0;i<12;i++){
		char name[4]={months[i*3],months[i*3+1],months[i*3+2],0};
		if(find(s,len(s),name)>=0)return seconds(v[1]+(v[1]<70?2000:v[1]<100?1900:0),i+1,v[0],v+2);
	}
	return 0;
}
static const char *hostof(const char *url,char *host,int cap){
	int at=find(url,len(url),"://"),n=0;
	host[0]=0;
	if(at<0)return url;
	for(url+=at+3;*url&&*url!='/'&&*url!=':'&&*url!='?'&&*url!='#';url++)if(n<cap-1)host[n++]=lower(*url);
	host[n]=0;
	while(*url&&*url!='/'&&*url!='?'&&*url!='#')url++;
	return *url=='/'?url:"/";
}
static int under(const char *host,const char *domain){
	int n=len(host)-len(domain);
	return n>=0&&eq(host+n,domain)&&(!n||host[n-1]=='.');
}
static int related(const char *a,const char *b){
	char one[256],two[256];
	hostof(a,one,sizeof(one));hostof(b,two,sizeof(two));
	return under(one,two)||under(two,one);
}
static int shared(const char *domain){
	int dots=0,last=0,n=len(domain);
	for(int i=0;i<n;i++)if(domain[i]=='.'){dots++;last=i;}
	return !dots||(domain[n-1]>='0'&&domain[n-1]<='9')||(dots==1&&n-last==3&&last<4);
}
static char *piece(char **at,char stop){
	char *s=*at,*e;
	while(*s==' ')s++;
	for(e=s;*e&&*e!=stop;e++);
	*at=e+!!*e;
	while(e>s&&e[-1]==' ')e--;
	*e=0;return s;
}
static void forget(int i){
	struct cookie *c=cookies+i;
	free(c->name);free(c->value);free(c->host);free(c->path);
	copybytes(c,c+1,(--cookiecount-i)*sizeof(*c));
}
static void remember(const struct cookie *c){
	for(int i=0;i<cookiecount;i++){
		struct cookie *o=cookies+i;
		if(eq(o->name,c->name)&&eq(o->host,c->host)&&eq(o->path,c->path)&&o->exact==c->exact){forget(i);break;}
	}
	if(c->expires&&c->expires<=now())return;
	if(cookiecount==COOKIES)forget(0);
	if(grow(&cookies,&cookiecap,cookiecount+1,sizeof(*cookies))<0)return;
	struct cookie *o=cookies+cookiecount;
	*o=*c;o->name=duplicate(c->name);o->value=duplicate(c->value);o->host=duplicate(c->host);o->path=duplicate(c->path);
	cookiecount++;
	if(!o->name||!o->value||!o->host||!o->path)forget(cookiecount-1);
}
static void setcookie(char *s,const char *url){
	char host[256],path[URLMAX];
	struct cookie c={.exact=1,.host=host,.path=path};
	int https=begins(url,8,"https://"),age=0,cut=0;
	for(char *p=s;*p;p++)if((uchar)*p<32||*p==127)return;
	copystr(path,sizeof(path),hostof(url,host,sizeof(host)));
	for(int i=0;path[i]&&path[i]!='?'&&path[i]!='#';i++)if(path[i]=='/')cut=i;
	path[cut?cut:1]=0;
	c.value=piece(&s,';');c.name=piece(&c.value,'=');
	while(*s){
		char *v=piece(&s,';'),*k=piece(&v,'=');int n=len(k);
		if(same(k,n,"secure"))c.secure=1;
		else if(same(k,n,"samesite"))c.strict=same(v,len(v),"strict");
		else if(same(k,n,"path")){if(*v=='/')c.path=v;}
		else if(same(k,n,"max-age")){
			int left=integer(v),t=now();
			age=1;c.expires=*v=='-'||!left?1:t+(left<0||left>YEAR?YEAR:left);
		}else if(same(k,n,"expires")){
			int at=date(v),t=now();
			if(!age)c.expires=at>t+YEAR?t+YEAR:at;
		}else if(same(k,n,"domain")){
			while(*v=='.')v++;
			for(char *p=v;*p;p++)*p=lower(*p);
			if(!*v)continue;
			if(!under(host,v)||(shared(v)&&!eq(host,v)))return;
			if(!shared(v)){c.host=v;c.exact=0;}
		}
	}
	if(*c.name&&(https||!c.secure))remember(&c);
}
static int jar(char *path,int cap){char *home=getenv("HOME");return home&&!join(path,cap,home,".straycookies");}
static void savecookies(void){
	char path[192];struct text t={0};
	if(!jar(path,sizeof(path)))return;
	add(&t,"",0);
	for(int i=0;i<cookiecount;i++){
		struct cookie *c=cookies+i;char v[16];
		if(!c->expires)continue;
		v[fmtint(v,c->expires)]=0;
		adds(&t,c->host);adds(&t,"\t");adds(&t,c->exact?"e":"");adds(&t,c->secure?"s":"");adds(&t,c->strict?"t":"");adds(&t,"\t");
		adds(&t,v);adds(&t,"\t");adds(&t,c->path);adds(&t,"\t");adds(&t,c->name);adds(&t,"\t");adds(&t,c->value);adds(&t,"\n");
	}
	if(t.s&&acc_write(path,t.s,t.n,0600)<0)copystr(status,sizeof(status),"cannot save cookies");
	free(t.s);
}
static void loadcookies(void){
	char path[192],*s=jar(path,sizeof(path))?readfile(path,0):0,*at=s;
	while(at&&*at){
		char *l=piece(&at,'\n'),*host=piece(&l,'\t'),*flags=piece(&l,'\t');int expires=integer(piece(&l,'\t'));
		struct cookie c={.host=host,.expires=expires};
		c.path=piece(&l,'\t');c.name=piece(&l,'\t');c.value=l;
		for(;*flags;flags++){c.exact|=*flags=='e';c.secure|=*flags=='s';c.strict|=*flags=='t';}
		if(*host&&*c.name&&expires>0)remember(&c);
	}
	free(s);
}
static void addcookies(struct text *t,struct job *j){
	char host[256];const char *path=hostof(j->url,host,sizeof(host));
	int https=begins(j->url,8,"https://"),any=0,t0=now();
	for(int i=0;i<cookiecount&&j->own;i++){
		struct cookie *c=cookies+i;int n=len(c->path);
		if((c->expires&&c->expires<=t0)||(c->secure&&!https)||(j->cross&&(j->post||c->strict)))continue;
		if(!(c->exact?eq(host,c->host):under(host,c->host))||!starts(path,c->path))continue;
		if(c->path[n-1]!='/'&&path[n]&&path[n]!='/'&&path[n]!='?')continue;
		adds(t,any++?"; ":"Cookie: ");adds(t,c->name);adds(t,"=");adds(t,c->value);
	}
	if(any)adds(t,"\n");
}
static int request(struct job *j){
	struct visit *v=visits+visit;struct text t={0};char size[16];
	adds(&t,j->url);adds(&t,"\n");addcookies(&t,j);
	if(j->post){adds(&t,v->head);size[fmtint(size,v->size)]=0;adds(&t,"Content-Length: ");adds(&t,size);adds(&t,"\n");}
	adds(&t,"\n");
	int bad=full||send(j->to,t.s,t.n)||(j->post&&send(j->to,v->body,v->size));
	full=0;free(t.s);return bad;
}
static void ask(void){
	struct job *j=job;
	if(j->pid>0&&S(READY,j->fd,RD,0)>0)stop(j);
	j->n=j->left=j->got=0;j->next=FIRSTVIEW;
	if((j->pid<=0&&start(j)<0)||request(j)){failed("cannot start httpsget");return;}
	copystr(j->host,clamp(origin(j->url)+1,1,sizeof(j->host)),j->url);
	j->active=1;dirty=1;
}
static void load(int kind,int index,const char *url,int again){
	if(kind==PAGE_LOAD)cancel();
	job=vacant(url);
	job->kind=kind;job->index=index;job->redirects=0;copystr(job->url,sizeof(job->url),url);
	job->post=kind==PAGE_LOAD?visits[visit].post:0;
	job->own=kind==PAGE_LOAD||(page&&related(page->url,url));
	job->cross=kind==PAGE_LOAD&&!typed&&page&&!related(page->url,url);
	if(kind==PAGE_LOAD)typed=0;
	for(char *p=job->url;*p;p++)if(*p=='#')*p=0;
	if(kind==PAGE_LOAD&&(eq(job->url,"https://4chan.org/")||eq(job->url,"https://4chan.org")||eq(job->url,"https://www.4chan.org/")||eq(job->url,"https://www.4chan.org")))copystr(job->url,sizeof(job->url),BOARDS);
	struct entry *e=again?0:cached(job->url,job->post);
	if(e)deliver(e);
	else if(begins(job->url,len(job->url),"file://localhost/"))local();
	else ask();
}
static int headerfield(const char *name,char *d,int cap,int head){
	d[0]=0;
	for(int i=0;i<head;i++)if(job->buf[i]=='\n'&&begins(job->buf+i+1,head-i-1,name)){
		int k=i+1+len(name),n=0;
		while(k<head&&job->buf[k]==' ')k++;
		while(k<head&&job->buf[k]!='\r'&&n<cap-1)d[n++]=job->buf[k++];
		d[n]=0;return n;
	}
	return -1;
}
static void takecookies(int head){
	static char line[4200];int any=0;
	for(int i=0;i<head&&job->own;i++)if(job->buf[i]=='\n'&&begins(job->buf+i+1,head-i-1,"set-cookie:")){
		int k=i+12,n=0;
		while(k<head&&job->buf[k]!='\r'&&n<(int)sizeof(line)-1)line[n++]=job->buf[k++];
		line[n]=0;
		if(n<(int)sizeof(line)-1){setcookie(line,job->url);any=1;}
	}
	if(any)savecookies();
}
static int answer(char *type,int cap,int *code){
	int head=find(job->buf,clamp(job->n,0,20480),"\r\n\r\n");
	if(head<12)return -1;
	*code=(job->buf[9]-'0')*100+(job->buf[10]-'0')*10+job->buf[11]-'0';
	headerfield("content-type:",type,cap,head);
	return head;
}
static void received(void){
	char type[64];int code,head=answer(type,sizeof(type),&code);
	job->active=0;dirty=1;
	if(head<0){failed("no response");return;}
	takecookies(head);
	if((code==301||code==302||code==303||code==307||code==308)&&headerfield("location:",scratch,sizeof(scratch),head)>0){
		if(++job->redirects>5){failed("too many redirects");return;}
		copystr(base,sizeof(base),job->url);
		if(resolve(scratch,joined,sizeof(joined))<0){failed("invalid redirect");return;}
		if(begins(job->url,8,"https://")&&!begins(joined,8,"https://")){failed("refused a redirect from HTTPS to HTTP");return;}
		job->cross|=!related(job->url,joined);
		copystr(job->url,sizeof(job->url),joined);
		if(job->kind==PAGE_LOAD){
			struct visit *v=visits+visit;
			free(v->url);v->url=duplicate(joined);
			if(code<304){free(v->head);free(v->body);v->head=v->body=0;v->post=job->post=0;}
		}
		ask();return;
	}
	deliver(accept(job,head+4,type,code));
}
static void preview(void){
	char type[64];int code,head=answer(type,sizeof(type),&code);
	job->next=job->n*4;
	if(head<0||code!=200||!begins(type,len(type),"text/html"))return;
	draft.url=job->url;draft.body=job->buf+head+4;draft.n=job->n-head-4;draft.status=200;
	copystr(draft.type,sizeof(draft.type),type);
	if(listed(&draft)<0)show_page(&draft);
}
static void broken(const char *why){job->active=0;failed(why);stop(job);}
static void receive(void){
	do{
		if(!job->left){
			int k=read(job->fd,(char *)&job->size+job->got,4-job->got);
			if(k<=0){broken("httpsget stopped");return;}
			if((job->got+=k)<4)continue;
			job->got=0;
			if(!job->size){received();return;}
			if(job->size<0){
				char why[256];int n=0,want=clamp(-job->size,1,(int)sizeof(why)-1);
				while(n<want&&(k=read(job->fd,why+n,want-n))>0)n+=k;
				why[n]=0;job->active=0;dirty=1;failed(why);return;
			}
			job->left=job->size;
		}
		int shift=page==&draft&&job->kind==PAGE_LOAD?draft.body-job->buf:-1;
		if(job->n>BODYMAX||grow(&job->buf,&job->cap,job->n+job->left,1)<0){full=0;broken("the response is too large");return;}
		if(shift>=0)draft.body=job->buf+shift;
		int k=read(job->fd,job->buf+job->n,job->left);
		if(k<=0){broken("httpsget stopped");return;}
		job->n+=k;job->left-=k;
	}while(S(READY,job->fd,RD,0)>0);
	if(job->kind==PAGE_LOAD&&job->n>=job->next&&!dumping)preview();
}
static void background(void){
	if(!page)return;
	while(nextsheet<sheetcount&&vacant("")){int i=nextsheet++;load(SHEET_LOAD,i,sheets[i].url,0);}
	for(int i=0;graphic&&nextsheet==sheetcount&&i<picturecount&&vacant("");i++){
		if(pictures[i].asked||pictures[i].spot<top||pictures[i].spot>=top+3*view())continue;
		pictures[i].asked=1;load(PICTURE_LOAD,i,pictures[i].url,0);
	}
}
static int itemline(int i){
	if(items[i].line>=0)return items[i].line;
	for(int r=0;r<linecount;r++)for(int k=0;k<lines[r].n;k++)if(cells[lines[r].start+k].item==i+1)return r;
	for(int k=0;k<picturecount;k++)if(pictures[k].item==i&&pictures[k].line>=0)return pictures[k].line;
	return -1;
}
static void drop_visit(struct visit *v){free(v->url);free(v->head);free(v->body);*v=(struct visit){0};}
static void post(const char *url,int push,char *head,char *body,int size){
	char *copyurl=duplicate(url);
	if(!copyurl){free(head);free(body);return;}
	status[0]=0;
	if(visit>=0)visits[visit].top=top;
	if(push){
		while(visitcount>visit+1)drop_visit(visits+--visitcount);
		if(visitcount==HISTORY){drop_visit(visits);copybytes(visits,visits+1,(HISTORY-1)*sizeof(*visits));visitcount--;}
		visit=visitcount++;
	}else drop_visit(visits+visit);
	visits[visit]=(struct visit){.url=copyurl,.head=head,.body=body,.size=size,.post=head?++posts:0};
	if(editing!=2)copystr(address,sizeof(address),copyurl);
	load(PAGE_LOAD,0,copyurl,0);
}
static void navigate(const char *url,int push){post(url,push,0,0,0);}
static void reload(void){
	static const char warning[]="Press again to send the form again";
	if(visit<0)return;
	if(visits[visit].post&&!eq(status,warning)){copystr(status,sizeof(status),warning);return;}
	typed=1;load(PAGE_LOAD,0,visits[visit].url,1);
}
static void reflow(void){
	int mark=0,line=top,from=top;
	for(;top&&line<linecount&&!mark;line+=!mark)for(int k=0;k<lines[line].n&&!mark;k++)mark=cells[lines[line].start+k].item;
	layout(1);
	int now=mark&&mark<=itemcount?itemline(mark-1):-1;
	scroll(now<0?from:from+now-line);
}
static void travel(int by){
	int to=visit+by;
	if(to<0||to>=visitcount)return;
	visits[visit].top=top;visit=to;status[0]=0;
	if(visits[to].post&&!cached(visits[to].url,visits[to].post)){cancel();job=jobs;copystr(job->url,sizeof(job->url),visits[to].url);message("The answer to this form is gone","Reload the page to send the form again.");return;}
	load(PAGE_LOAD,0,visits[visit].url,0);
}
static void encode(struct text *t,const char *s){
	static const char digits[]="0123456789ABCDEF";
	for(;*s;s++){
		uchar c=*s;int l=lower(c);
		char hex[3]={'%',digits[c>>4],digits[c&15]};
		if(c=='\n')adds(t,"%0D%0A");
		else if((l>='a'&&l<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~')add(t,s,1);
		else if(c==' ')add(t,"+",1);
		else add(t,hex,3);
	}
}
static const char *const engines[][2]={
	{"wiby","https://wiby.me/?q="},
	{"brave","https://search.brave.com/search?q="},
	{"duckduckgo","https://html.duckduckgo.com/html/?q="},
	{"marginalia","https://old-search.marginalia.nu/search?query="},
	{"mwmbl","https://mwmbl.org/?q="},
	{"rightdao","https://rightdao.com/search?q="},
	{"wikipedia","https://en.wikipedia.org/w/index.php?search="}
};
static const char *home="https://wiby.me/",*search="https://wiby.me/?q=";
static int setting(const char *k,const char *v){
	int address=begins(v,len(v),"https://")||begins(v,len(v),"http://");
	if(eq(k,"home")){home=v;return address?0:-1;}
	if(!eq(k,"search"))return -1;
	search=v;
	for(uint i=0;i<sizeof(engines)/sizeof(*engines);i++)if(eq(v,engines[i][0])){search=engines[i][1];return 0;}
	return address?0:-1;
}
static int config(const char *path){
	char *p=readfile(path,0),*k,*v;
	for(int row=1;p&&*p;row++){
		int got=confline(&p,&k,&v);
		if(got<0||(got&&setting(k,v)<0)){put(2,"stray: ");put(2,path);put(2,":");number(2,row);put(2,": invalid setting\n");return -1;}
	}
	return 0;
}
static void open_address(char *s){
	static char url[URLMAX];
	int dot=0,gap=0;
	while(*s==' ')s++;
	for(int n=len(s);n&&s[n-1]==' ';)s[--n]=0;
	if(!*s)return;
	for(char *p=s;*p;p++){dot|=*p=='.';gap|=*p==' ';}
	refreshes=0;typed=1;url[0]=0;
	if(*s=='/')append(url,sizeof(url),"file://localhost");
	else if(find(s,len(s),"://")>0);
	else if(gap||(!dot&&!begins(s,len(s),"localhost"))){data.n=0;encode(&data,s);append(url,sizeof(url),search);append(url,sizeof(url),data.s);navigate(url,1);return;}
	else{
		int local=begins(s,len(s),"localhost"),n=0;
		while(!local&&s[n]&&s[n]!='/'&&s[n]!=':')n++;
		for(local=local||n;n--;)if((s[n]<'0'||s[n]>'9')&&s[n]!='.')local=0;
		append(url,sizeof(url),local?"http://":"https://");
	}
	append(url,sizeof(url),s);navigate(url,1);
}
static void submit(int by){
	static const char edge[]="--XIIform7gQ2mZ1xK9";
	static char url[URLMAX];
	int f=items[by].form;
	if(f<0||f>=formcount||forms[f].action<0)return;
	int parts=forms[f].post&&forms[f].parts;
	for(int i=0;items[by].kind!=K_SUBMIT&&i<itemcount;i++)if(items[i].form==f&&items[i].kind==K_SUBMIT)by=i;
	copystr(url,sizeof(url),pool+forms[f].action);
	data.n=0;add(&data,"",0);
	for(int i=0;i<itemcount;i++){
		struct item *t=items+i;
		if(t->form!=f||t->name<0||!pool[t->name]||t->kind==K_LINK||t->kind==K_FOLD||(t->kind==K_SUBMIT&&i!=by)||((t->kind==K_CHECK||t->kind==K_RADIO)&&!t->checked)||(t->kind==K_SELECT&&!t->count))continue;
		const char *name=pool+t->name,*text=t->kind==K_TEXT?t->text?t->text:"":pool+(t->kind==K_SELECT?options[t->options+t->checked].value:t->value);
		if(!parts){if(data.n)adds(&data,"&");encode(&data,name);adds(&data,"=");encode(&data,text);continue;}
		adds(&data,edge);adds(&data,"\r\nContent-Disposition: form-data; name=\"");
		for(;*name;name++)if(*name!='"'&&(uchar)*name>=32)add(&data,name,1);
		adds(&data,"\"\r\n\r\n");
		for(;*text;text++){if(*text=='\n')adds(&data,"\r");add(&data,text,1);}
		adds(&data,"\r\n");
	}
	if(full){full=0;copystr(status,sizeof(status),"out of memory");return;}
	refreshes=0;
	if(!forms[f].post){
		for(char *p=url;*p;p++)if(*p=='?'||*p=='#')*p=0;
		if(append(url,sizeof(url),"?")<0||append(url,sizeof(url),data.s)<0)copystr(status,sizeof(status),"this form is too long for an address");
		else navigate(url,1);
		return;
	}
	if(begins(page->url,8,"https://")&&!begins(url,8,"https://")){copystr(status,sizeof(status),"refused to send a form from HTTPS to HTTP");return;}
	if(parts){adds(&data,edge);adds(&data,"--\r\n");}
	struct text head={0};
	adds(&head,"Content-Type: ");adds(&head,parts?"multipart/form-data; boundary=":"application/x-www-form-urlencoded");
	if(parts)adds(&head,edge+2);
	adds(&head,"\nOrigin: ");add(&head,page->url,origin(page->url));adds(&head,"\n");
	struct text body=data;
	data=(struct text){0};
	post(url,1,head.s,body.s,body.n);
}
static void activate(int i){
	struct item *t=items+i;
	focus=i;editing=0;status[0]=0;
	switch(t->kind){
	case K_LINK:
		if(t->href<0){copystr(status,sizeof(status),"unsupported link");return;}
		refreshes=0;
		if(pool[t->href]=='#'){
			copystr(scratch,sizeof(scratch),visits[visit].url);
			for(char *p=scratch;*p;p++)if(*p=='#')*p=0;
			append(scratch,sizeof(scratch),pool+t->href);navigate(scratch,1);return;
		}
		copystr(scratch,sizeof(scratch),pool+t->href);navigate(scratch,1);return;
	case K_TEXT:if(t->text){editing=1;marked=0;caret=len(t->text);}return;
	case K_FOLD:t->checked^=1;reflow();return;
	case K_CHECK:t->checked^=1;return;
	case K_RADIO:
		for(int k=0;k<itemcount;k++)if(items[k].kind==K_RADIO&&items[k].form==t->form&&items[k].name>=0&&t->name>=0&&eq(pool+items[k].name,pool+t->name))items[k].checked=0;
		t->checked=1;return;
	case K_SELECT:t->checked=(t->checked+1)%t->count;return;
	case K_SUBMIT:submit(i);
	}
}
static void save(void){
	char name[64]="page.html";int n=0;
	if(visit<0)return;
	copystr(scratch,sizeof(scratch),visits[visit].url);
	for(char *p=scratch;*p;p++)if(*p=='#'||*p=='?')*p=0;
	struct entry *e=page;
	for(char *p=scratch+8;*p;p++){if(*p=='/')n=0;else if(n<63&&*p>32)name[n++]=*p;}
	if(n)name[n]=0;
	int f=e?open(name,WR|CREATE|EXCL):-1,bad=f<0||send(f,e->body,e->n);
	if(f>=0)close(f);
	copystr(status,sizeof(status),bad?"cannot save ":"saved ");append(status,sizeof(status),name);
}

#define INVERT 64
static struct cell screen[1024];
static void place(int col,const char *s,int n,uchar a){const char *end=s+len(s);for(;n-->0&&s<end;col++){uint c=decode(&s,end,0);if(col>=0&&col<width&&col<1024)screen[col]=(struct cell){c,screen[col].item,a};}}
static void paintrow(int row,int cols){
	uchar now=0;uint h=1;
	while(cols&&screen[cols-1].cp==' '&&!screen[cols-1].attr)cols--;
	for(int i=0;i<cols;i++)h=mix(mix(h,screen[i].cp),screen[i].attr);
	h|=1u<<31;
	if(drawn[row]==h)return;
	drawn[row]=h;moveto(row,0);
	for(int i=0;i<cols;i++){
		uchar a=screen[i].attr,on=a&~now,off=now&~a;
		if(off&BOLD)emits("\033[22m");
		if(off&UNDER)emits("\033[24m");
		if(off&INVERT)emits("\033[27m");
		if(on&BOLD)emits("\033[1m");
		if(on&UNDER)emits("\033[4m");
		if(on&INVERT)emits("\033[7m");
		now=a;emitcp(screen[i].cp);
	}
	if(now)emits("\033[m");
	emits("\033[K");
}
static void drawitem(struct item *t,int focused){
	char text[260];int n,w=t->width-2,from=focused&&editing==1&&caret>w-1?caret-w+1:0;uchar a=focused?INVERT:0;
	copystr(text,sizeof(text),t->kind==K_CHECK?t->checked?"[x]":"[ ]":t->kind==K_RADIO?t->checked?"(*)":"( )":"[");
	if(t->kind==K_TEXT){
		const char *s=t->text?t->text+from:"";
		for(n=1;n<w+1&&n<(int)sizeof(text)-2;s+=!!*s)text[n++]=!*s?'_':t->secret?'*':*s=='\n'?'|':*s;
		text[n++]=']';text[n]=0;
	}else if(t->kind==K_SELECT||t->kind==K_SUBMIT){
		const char *s=pool+(t->kind==K_SELECT?options[t->options+t->checked].label:t->value);
		copystr(text,sizeof(text),t->kind==K_SELECT?"<":"[");append(text,sizeof(text)," ");
		n=len(text);copystr(text+n,clamp(t->width-3,1,(int)sizeof(text)-n-4),s);
		while(len(text)<t->width-2)append(text,sizeof(text)," ");
		append(text,sizeof(text),t->kind==K_SELECT?" >":" ]");
	}
	place(t->col,text,t->width,a);
}
static void clearrow(uchar a){for(int i=0;i<width&&i<1024;i++)screen[i]=(struct cell){' ',0,a};}
static int fieldat(void){return width<50?7:25;}
static int fieldroom(void){return clamp(width-fieldat()-(width<50?0:4),2,1023);}
static void toolbar(void){
	int at=fieldat(),room=fieldroom();
	const char *shown=editing==2||visit<0?address:visits[visit].url;
	slid=editing==2&&caret>room-2?caret-room+2:0;
	clearrow(INVERT);
	place(0," <  >  Reload  Home  URL ",at,INVERT);
	for(int i=0;i<room;i++)place(at+i," ",1,0);
	place(at+1,shown+slid,room-1,editing==2&&marked?INVERT:0);
	if(width>=50)place(width-4," Go ",4,INVERT);
	paintrow(0,width);
}
static void draw(void){
	char path[48];
	toolbar();
	for(int r=0;r<view();r++){
		int row=top+r;
		clearrow(0);
		if(row<linecount){
			struct line *l=lines+row;
			for(int i=0;i<l->n&&l->left+i<width&&l->left+i<1024;i++){
				struct cell c=cells[l->start+i];
				if(focus>=0&&c.item==focus+1)c.attr|=INVERT;
				screen[l->left+i]=c;
			}
			for(int i=0;i<itemcount;i++)if(items[i].line==row&&items[i].kind!=K_LINK)drawitem(items+i,i==focus);
		}
		paintrow(r+1,width);
	}
	clearrow(0);
	char line[256]="";
	if(loading(PAGE_LOAD)){
		append(line,sizeof(line),page==&draft?"receiving ":"loading ");
		for(int i=0;i<JOBS;i++)if(jobs[i].active&&jobs[i].kind==PAGE_LOAD)copystr(scratch,200,jobs[i].url);
		append(line,sizeof(line),scratch);
	}else if(status[0])append(line,sizeof(line),status);
	else if(focus>=0&&items[focus].kind==K_LINK&&items[focus].href>=0){copystr(scratch,200,pool+items[focus].href);append(line,sizeof(line),scratch);}
	else append(line,sizeof(line),title);
	place(0,line,width-1,0);
	paintrow(height-1,width);
	for(int pass=0;graphic&&pass<2;pass++){
		uint h=1;
		if(pass)emits("\033]noimage\007");
		for(int i=0;i<picturecount;i++){
			struct picture *p=pictures+i;
			int first=p->line-top;
			if(!p->ready||p->line<0||first>=view()||first+p->rows<=0)continue;
			int above=first<0?-first*cellh:0,at=first<0?0:first,rows=(view()-at)*cellh;
			if(rows>p->h-above)rows=p->h-above;
			if(rows<=0)continue;
			h=mix(mix(mix(mix(mix(h,i),above),at),rows),p->col);
			if(!pass)continue;
			picturefile(path,i);
			moveto(at+1,p->col);emits("\033]image;");emitn(above);emits(";");emitn(rows);emits(";");emits(path);emits("\007");
		}
		if(h==pictured)break;
		if(pass)pictured=h;
	}
	if(editing==2)moveto(0,clamp(fieldat()+1+caret-slid,0,width-1));
	else if(editing&&focus>=0)moveto(clamp(items[focus].line-top+1,0,height-1),items[focus].col+1+clamp(caret,0,items[focus].width-3));
	else moveto(height-1,width-1);
	flush();
}

static void step(int by){
	int i=focus,line;
	editing=0;status[0]=0;
	if(i<0&&itemcount){
		i=by>0?-1:itemcount;
		if(by>0)while(i+1<itemcount&&((line=itemline(i+1))<top))i++;
	}
	for(i+=by;i>=0&&i<itemcount;i+=by)if(items[i].kind!=K_HIDDEN&&(line=itemline(i))>=0){
		focus=i;
		if(line<top||line>=top+view())scroll(line-view()/2);
		return;
	}
	focus=-1;
}
static void focusaddress(void){
	copystr(address,sizeof(address),visit>=0?visits[visit].url:"");
	editing=2;focus=-1;caret=len(address);marked=caret>0;
}
static int backward(const char *s,int i){while(i>0&&(s[--i]&0xc0)==0x80);return i;}
static int forward(const char *s,int i){if(s[i])do i++;while((s[i]&0xc0)==0x80);return i;}
static void edit(int c){
	char *s=editing==2?address:items[focus].text;
	int n=len(s),select=marked,multi=editing==1&&items[focus].multi;
	int adds=(multi&&(c=='\n'||c=='\r'))||(c>=32&&c!=127&&(c<KEY_UP||c>=KEY_WM_BIND_BASE)),erase=c==8||c==127||c==21||c==KEY_DEL;
	caret=clamp(caret,0,n);marked=0;
	if((c=='\n'||c=='\r')&&!multi){
		int which=editing;
		editing=0;
		if(which==2)open_address(address);
		else submit(focus);
	}else if(c==27)editing=0;
	else if(c=='\t')step(1);
	else if(c==KEY_LEFT)caret=select?0:backward(s,caret);
	else if(c==KEY_RIGHT)caret=select?n:forward(s,caret);
	else if(c==KEY_HOME)caret=0;
	else if(c==KEY_END)caret=n;
	else if(!adds&&!erase)marked=select;
	else{
		int from=caret,to=caret;
		if(select||c==21){from=0;to=n;}
		else if(c==KEY_DEL)to=forward(s,caret);
		else if(erase)from=backward(s,caret);
		else if(editing==2?n+1>=(int)sizeof(address):grow(&items[focus].text,&items[focus].cap,n+2,1)<0)return;
		if(editing==1)s=items[focus].text;
		copybytes(s+from,s+to,n-to+1);n-=to-from;caret=from;
		if(!adds)return;
		for(int i=n;i>=caret;i--)s[i+1]=s[i];
		s[caret++]=c=='\r'?'\n':c;
	}
}
static void click(int col,int row){
	status[0]=0;
	if(row==0){
		int at=fieldat();
		if(col<4)travel(-1);
		else if(col<7)travel(1);
		else if(col>=at&&col<at+fieldroom()){
			if(editing==2){caret=clamp(col-at-1+slid,0,len(address));marked=0;}
			else focusaddress();
		}else if(col>=at){if(editing==2)edit('\n');else reload();}
		else if(col<14)reload();
		else if(col>=15&&col<20)navigate(home,1);
		return;
	}
	int line=top+row-1,hit=-1;
	editing=0;focus=-1;
	if(row>view()||line>=linecount)return;
	struct line *l=lines+line;
	if(col>=l->left&&col<l->left+l->n)hit=cells[l->start+col-l->left].item-1;
	for(int i=0;i<picturecount;i++){
		struct picture *p=pictures+i;
		if(p->line>=0&&p->item>=0&&line>=p->line&&line<p->line+p->rows&&col>=p->col&&col<p->col+(p->w+cellw-1)/cellw)hit=p->item;
	}
	if(hit>=0)activate(hit);
}
static void key(int c){
	if(c==17){quit=1;return;}
	if(c==12){focusaddress();return;}
	if(editing&&c!=KEY_UP&&c!=KEY_DOWN&&c!=KEY_PGUP&&c!=KEY_PGDN){edit(c);return;}
	switch(c){
	case 'q':quit=1;break;
	case KEY_DOWN:case 'j':scroll(top+1);break;
	case KEY_UP:case 'k':scroll(top-1);break;
	case KEY_PGDN:case ' ':scroll(top+view()-1);break;
	case KEY_PGUP:scroll(top-view()+1);break;
	case KEY_HOME:scroll(0);break;
	case KEY_END:scroll(linecount);break;
	case KEY_LEFT:case 'b':case 8:case 127:travel(-1);break;
	case KEY_RIGHT:case 'f':travel(1);break;
	case '\t':case 'n':step(1);break;
	case 'p':step(-1);break;
	case '\n':case '\r':if(focus>=0)activate(focus);break;
	case 'g':focusaddress();address[0]=caret=marked=0;break;
	case 'e':focusaddress();break;
	case 'h':navigate(home,1);break;
	case 'r':reload();break;
	case 's':save();break;
	case 27:cancel();status[0]=0;focus=-1;break;
	}
}
static void resize(int rows,int cols){
	int wide=clamp(cols,20,1023),tallest=clamp(rows,4,500);
	sized=1;
	if(wide==width&&tallest==height)return;
	width=wide;height=tallest;reflow();
	for(int i=0;i<500;i++)drawn[i]=0;
	pictured=0;
}
static void sequence(const uchar *s,int n,int f){
	int v[3]={0,0,0},k=0,mouse=n&&s[0]=='<';
	for(int i=mouse;i<n;i++){
		if(s[i]>='0'&&s[i]<='9'&&v[k]<10000)v[k]=v[k]*10+s[i]-'0';
		else if(s[i]==';'&&k<2)k++;
	}
	if(mouse){
		if(v[0]==64||v[0]==65)scroll(top+(v[0]==64?-3:3));
		else if(v[0]==0&&f=='M')click(v[1]-1,v[2]-1);
	}else if(f=='t'&&v[0]==8)resize(v[1],v[2]);
	else if(f=='t'&&v[0]==6&&v[1]>0&&v[2]>0){cellh=v[1];cellw=v[2];graphic=1;}
	else if(f>='A'&&f<='D')key(f=='A'?KEY_UP:f=='B'?KEY_DOWN:f=='C'?KEY_RIGHT:KEY_LEFT);
	else if(f=='~')key(v[0]==5?KEY_PGUP:v[0]==6?KEY_PGDN:v[0]==1?KEY_HOME:v[0]==4?KEY_END:0);
}
static void feed(void){
	static uchar in[512];static int n;
	int got=read(0,in+n,sizeof(in)-n),i=0;
	if(got<=0){quit=1;return;}
	n+=got;dirty=1;
	while(i<n){
		if(in[i]!=27||(i+1==n&&got==1)){key(in[i++]);continue;}
		if(i+1==n)break;
		if(in[i+1]!='['){key(in[i++]);continue;}
		int k=i+2;
		while(k<n&&(in[k]<0x40||in[k]>0x7e))k++;
		if(k==n&&n-i<64)break;
		if(k<n)sequence(in+i+2,k-i-2,in[k]);
		i=k<n?k+1:n;
	}
	copybytes(in,in+i,n-i);n-=i;
}
static void dump(void){
	for(int r=0;r<linecount;r++){
		clearrow(0);
		int last=lines[r].left+lines[r].n;
		for(int i=0;i<lines[r].n;i++)screen[clamp(lines[r].left+i,0,1023)]=cells[lines[r].start+i];
		for(int i=0;i<itemcount;i++)if(items[i].line==r)drawitem(items+i,0);
		while(last>0&&screen[last-1].cp==' ')last--;
		for(int i=0;i<last;i++)emitcp(screen[i].cp);
		emits("\n");
	}
	flush();
}
static int usage(void){put(2,"usage: stray [-d [-w columns]] [URL]\n");return 2;}
int main(int ac,char **av){
	int i=1,tty=0;struct mxtermios saved,raw;
	for(;i<ac&&av[i][0]=='-';i++){
		if(eq(av[i],"-d"))dumping=1;
		else if(eq(av[i],"-w")&&i+1<ac)width=clamp(integer(av[++i]),20,1023);
		else return usage();
	}
	if(i+1<ac)return usage();
	char own[192],*dir=getenv("HOME");
	if(config("/etc/stray.conf")<0||(dir&&!join(own,sizeof(own),dir,".strayrc")&&config(own)<0))return 2;
	loadcookies();
	start(jobs);
	if(!dumping){
		tty=!S(TTYGET,0,&saved,0);
		if(tty){raw=saved;raw.lflag=0;S(TTYSET,0,&raw,0);}
		emits("\033[?9001h\033[?1000h\033[?1006h\033[2J\033[18t\033[16t");flush();
		for(int t=0;t<50&&!(sized&&graphic);t++){
			if(S(READY,0,RD,0)>0)feed();
			else S(SLEEP,1,0,0);
		}
	}
	copystr(address,sizeof(address),i<ac?av[i]:home);
	open_address(address);
	if(!dumping&&i==ac){focusaddress();copystr(status,sizeof(status),"Type an address and press Enter. Esc: page keys, Ctrl-L: address, Ctrl-Q: quit");}
	while(!quit&&!(dumping&&!loading(-1)&&nextsheet==sheetcount&&!stale)){
		background();
		if(stale&&(uint)S(MONOTICKS,0,0,0)-stalesince>=10)reflow();
		if(dirty&&!dumping){dirty=0;draw();}
		struct mxpollfd fd[1+JOBS]={{dumping?-1:0,MPOLLIN,0}};
		for(int k=0;k<JOBS;k++)fd[1+k]=(struct mxpollfd){jobs[k].active?jobs[k].fd:-1,MPOLLIN,0};
		int ready=S(POLL,fd,1+JOBS,stale?20:dumping&&!loading(-1)?0:-1);
		if(!ready&&stale)reflow();
		if(ready<=0)continue;
		if(fd[0].revents)feed();
		for(int k=0;k<JOBS;k++)if(jobs[k].active&&S(READY,jobs[k].fd,RD,0)>0){job=jobs+k;receive();}
	}
	if(dumping)dump();
	else{emits("\033[m\033[?1006l\033[?1000l\033[?9001l\033[2J\033[H");flush();if(tty)S(TTYSET,0,&saved,0);}
	cancel();leave();
	for(int k=0;k<JOBS;k++)stop(jobs+k);
	return dumping&&page&&!page->status;
}
