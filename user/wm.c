#include "u.h"
#include "password.h"
#include "account.h"
#include "../font/vt.h"
static int W,H,scale,termscale,COLS;
static struct fbinfo screen;
enum {AUTO=-1,BUNIX,CONSOLE,TERMINAL,FIXEDSYS,GALLANT};
struct face {const uchar *bits;int w,h,cw,ch,top;uchar own[95*24*2];};
static struct face ui,term;
extern uchar _binary_build_consolefont_start[];
extern uchar _binary_build_unicodefont_start[];
extern uchar _binary_build_font_start[];
extern uchar _binary_build_gallant_start[];
#define U(n) ((n)*scale)
#define TS(n) ((n)*termscale)
#define CW TS(term.cw)
#define CH TS(term.ch)
#define TITLE U(ui.ch+4)
#define FRAME U(4)
#define TBAR (FRAME+TITLE+U(1))
#define EDGE FRAME
#define KEYQ 1024
#define SETTLE_TICKS 200
#define PATHMAX 192
#define BLACK 0
#define DARK 1
#define ACTIVE 2
#define BORDER 3
#define FACE 4
#define LIGHT 5
#define WHITE 7
#define SBAR U(12)
#define TEXTX (FRAME+SBAR+U(2))
#define IMAGE_MAGIC 0x31474d49u
#define CUBE 32
static uchar *pixels;
static struct {int l,t,r,b;} clip;
static uchar cube[216];
static uchar shade[256];
static const char *notice;
struct rect {int x,y,w,h;};
struct image {char path[PATHMAX];int row,col,skip,rows;};
struct window {
	int x,y,w,h,pid,tty,hidden;
	int col,row,scroll,firstrow,bottom;
	int khead,ktail;
	int first,total,selected,autoscroll,paste;
	struct pos {int row,col;} anchor,extent;
	struct vtparser parser;
	struct vtpen pen;
	struct vt vt;
	int mousemode,rawmode,sizereport,sizepending;
	int traffic,seenfg,settling,savedfg,savedcpu;
	uint saveat;
	char keys[KEYQ];
	int depth,span,room,changed;
	ushort *length;
	uchar *soft;
	struct vtcell *lines,*cells;
	char name[16];
	int imagecount,imagecap;
	struct image *images;
	int keymode,owner,framew,frameh,frameleft;
	uchar *frame;
};
static struct window *windows;
static struct mxpollfd *polled;
static int *order,capacity,count,focus=-1,mx,my,buttons;
static int fwdwin=-1,fwdbuttons;
static int keywin=-1,chord;
static int dirty=1,running=1,failed;
static int state;
enum { S_IDLE,S_MENU,S_TEXTMENU,S_NEW,S_PICK,S_RESIZEBAND,S_MOVEDRAG,S_RESIZEDRAG,S_SELECT,S_SCROLL,S_LOGIN };
enum { OP_NEW,OP_RESIZE,OP_MOVE,OP_DELETE,OP_HIDE,OP_SAVE,OP_LIVES };
static int menux,menuy,menuw,menuh,menurow,menucount,menuhover;
static struct item {char text[24];int window;} *menu;
static struct rect opstart,rubber;
static int opwin,opx,opy,opedges,rubberon,rubberstarted,pickop,dragbutton;
static char *snarf;
static int snarflen,snarfcap;
enum {BA_NONE,BA_TERM,BA_CLOSE,BA_HIDE,BA_NEXT,BA_PREV,BA_MENU,BA_UP,BA_DOWN,BA_LEFT,BA_RIGHT,BA_RUP,BA_RDOWN,BA_RLEFT,BA_RRIGHT,BA_LAUNCH,BA_RELOAD,BA_QUIT,BA_SAVE,BA_WAKE};
struct settings {
	int w,h,scale,termscale,termfont,uifont,wallpaper,plain,wallmode,scrollback,autosave,ownframe,ownactive;
	const char *wallpath,*startup;
	struct fbpalette palette;
	struct binding {uchar action;const char *program;} bind[256];
	char *text[2];
};
static const struct settings defaults={
	.termfont=AUTO,.uifont=AUTO,.wallpaper=-1,.scrollback=10000,.autosave=30,
	.palette={FB_PALETTE_MAGIC,{
		[DARK]={85,85,85},[ACTIVE]={128,0,0},[FACE]={170,170,170},[LIGHT]={255,255,255},[WHITE]={255,255,255},[8]={0,0,0},{36,36,36},{48,60,72},{16,28,56},
		{16,56,56},{24,48,32},{64,24,36},{100,88,68}
	}},
#define BIND(c) KEY_WM_BIND_BASE+(c)-'a'
#define SHIFTED(c) BIND(c)+37
	.bind={
		[KEY_WM_BIND_BASE+36]={BA_TERM,0},[BIND('r')]={BA_RELOAD,0},[BIND('q')]={BA_CLOSE,0},[BIND('m')]={BA_HIDE,0},
		[BIND('j')]={BA_NEXT,0},[BIND('k')]={BA_PREV,0},[SHIFTED('q')]={BA_QUIT,0},
		[BIND('c')]={BA_SAVE,0},[BIND('z')]={BA_WAKE,0},
		[BIND('h')]={BA_LEFT,0},[BIND('l')]={BA_RIGHT,0},[BIND('u')]={BA_UP,0},[BIND('s')]={BA_DOWN,0},
		[SHIFTED('h')]={BA_RLEFT,0},[SHIFTED('l')]={BA_RRIGHT,0},[SHIFTED('u')]={BA_RUP,0},[SHIFTED('s')]={BA_RDOWN,0},
	}
};
static struct settings conf;
static struct fbpalette palette;
static int reloadpending,plainlook,borrowed;
static struct {int field,entered;char text[2][128];const char *why;struct account who;} login;
static struct vtcell *line(struct window*q,int row){return q->lines+(row%q->depth)*q->span;}
static int oldest(struct window*q){return q->firstrow;}

static void fill(int x,int y,int w,int h,int color){
	int right=clamp(x+w,clip.l,clip.r),bottom=clamp(y+h,clip.t,clip.b);
	int left=clamp(x,clip.l,clip.r);if(right<=left)return;
	y=clamp(y,clip.t,clip.b);if(y>=bottom)return;
	for(;y<bottom;y++){
		uchar *dst=pixels+y*W+left;uint n=right-left;
		for(uint i=0;i<n;i++)dst[i]=color;
	}
}
static void outline(int x,int y,int w,int h,int color){
	fill(x,y,w,1,color);fill(x,y+h-1,w,1,color);
	fill(x,y,1,h,color);fill(x+w-1,y,1,h,color);
}
static void bevel(int x,int y,int w,int h,int top,int bottom){
	fill(x,y,w,U(1),top);fill(x,y,U(1),h,top);
	fill(x,y+h-U(1),w,U(1),bottom);fill(x+w-U(1),y,U(1),h,bottom);
}
static void raised(int x,int y,int w,int h,int face){
	fill(x,y,w,h,face);bevel(x,y,w,h,face==FACE?LIGHT:DARK,DARK);
}
static void weave(int x,int y,int w,int h,int color,int thread){
	static const uchar at[4]={3,1,2,0};
	fill(x,y,w,h,color);
	int left=clamp(x,clip.l,clip.r),right=clamp(x+w,clip.l,clip.r),bottom=clamp(y+h,clip.t,clip.b);
	for(int j=clamp(y,clip.t,clip.b);j<bottom;j++)
		for(int i=left/(4*scale)*4*scale+at[j/scale%4]*scale;i<right;i+=4*scale)
			for(int k=0;k<scale;k++)if(i+k>=left&&i+k<right)pixels[j*W+i+k]=thread;
}
static void bitmaprow(int x,int y,const uchar *p,int w,int color,int mag){
	int i=0;while(i<w){
		if(!(p[i/8]&(128>>(i%8)))){i++;continue;}
		int first=i++;while(i<w&&(p[i/8]&(128>>(i%8))))i++;
		fill(x+first*mag,y,(i-first)*mag,mag,color);
	}
}
static void glyph(const struct face *f,int x,int y,int c,int color,int mag){
	if(c<32||c>126)return;
	for(int j=0;j<f->h;j++)bitmaprow(x,y+(f->top+j)*mag,f->bits+((c-32)*f->h+j)*2,f->w,color,mag);
}
static void text(int x,int y,const char*s,int color){
	for(;*s;s++,x+=U(ui.cw))glyph(&ui,x,y,(uchar)*s,color,scale);
}
static int textw(const char *s){return len(s)*U(ui.cw);}
static void termcell(int x,int y,struct vtcell e,int selected){
	uint cp=e.cp?e.cp:' ';
	int a=e.attr,bright=a&VT_BG&&a&VT_BOLD&&e.fg<8?8:0;
	int color=a&VT_FG?shade[e.fg+bright]:BLACK,paper=a&VT_BG?shade[e.bg]:WHITE;
	if(!!(a&VT_INVERSE)!=selected){int swap=color;color=paper;paper=swap;}
	if(paper!=WHITE)fill(x,y,CW,CH,paper);
	if(a&VT_UNDER)fill(x,y+TS(term.ch-2),CW,termscale,color);
	if(cp<128){
		glyph(&term,x,y,cp,color,termscale);
		if(a&VT_BOLD)glyph(&term,x+termscale,y,cp,color,termscale);
		return;
	}
	const struct mxuglyph *g=mx_unicode_find(_binary_build_unicodefont_start,cp);
	int half=!!(a&VT_RIGHT);
	if(g&&term.bits==_binary_build_gallant_start){
		const uchar *p=term.bits+(95+(g-mxu_entry(_binary_build_unicodefont_start,0))*2+half)*term.h*2;
		for(int j=0;j<term.h;j++)bitmaprow(x,y+j*termscale,p+j*2,term.w,color,termscale);
		return;
	}
	for(int j=0;j<16;j++){
		uchar bits;
		if(g)bits=g->bits[j*2+half];
		else if(!j||j==15)bits=0xff;
		else bits=(half?0:0x80)|((a&VT_WIDE)&&!half?0:1);
		bitmaprow(x,y+j*termscale,&bits,8,color,termscale);
	}
}
static int fontnamed(const char *s){
	static const char *const names[]={"bunix","console","terminal","fixedsys","gallant","sony","dos","notepad"};
	for(int i=0;i<8;i++)if(eq(s,names[i]))return i<5?i:i-4;
	return -1;
}
static int loadface(struct face *f,int font,int terminal){
	int bunix=font==BUNIX,fd,rc;
	f->bits=f->own;f->top=0;
	if(font==GALLANT){f->bits=_binary_build_gallant_start;f->w=f->cw=12;f->h=f->ch=22;return 0;}
	if(font==TERMINAL||font==FIXEDSYS){
		uchar head[6],extra;
		if((fd=open(font==TERMINAL?"/usr/share/fonts/terminal.mxf":"/usr/share/fonts/fixedsys.mxf",RD))<0)return -1;
		rc=readn(fd,head,6)==6&&head[0]=='M'&&head[1]=='X'&&head[2]=='F'&&head[3]=='1'&&head[4]>=1&&head[4]<=16&&head[5]>=1&&head[5]<=24&&
			readn(fd,f->own,95*head[5]*2)==95*head[5]*2&&read(fd,&extra,1)==0?0:-1;
		close(fd);
		f->w=f->cw=head[4];f->h=head[5];f->ch=f->h+(terminal?2:0);
		return rc;
	}
	f->w=bunix?5:8;f->h=bunix?7:16;
	f->cw=bunix&&!terminal?6:8;f->ch=terminal?bunix?16:18:f->h;f->top=bunix&&terminal?4:0;
	for(int i=0;i<95;i++)for(int j=0;j<f->h;j++){
		uchar *p=f->own+(i*f->h+j)*2;
		p[0]=bunix?_binary_build_font_start[i*16+1+2*j]<<1:_binary_build_consolefont_start[i*16+j];p[1]=0;
	}
	return 0;
}
static int cols(struct window*q){return clamp((q->w-TEXTX-FRAME-U(2))/CW,1,COLS);}
static int rows(struct window*q){return clamp((q->h-TBAR-FRAME-U(2))/CH,0,H/CH);}
static int minw(void){return TEXTX+FRAME+U(6)+CW;}
static int minh(void){return TBAR+FRAME+CH+U(2);}
static void title(char*s,int i){
	static const struct{int value;const char*digits;}roman[]={{1000,"M"},{900,"CM"},{500,"D"},{400,"CD"},{100,"C"},{90,"XC"},
		{50,"L"},{40,"XL"},{10,"X"},{9,"IX"},{5,"V"},{4,"IV"},{1,"I"}};
	const char*p=windows[i].name;while(*p)*s++=*p++;*s++=' ';
	int n=i+1;
	for(uint k=0;k<sizeof(roman)/sizeof(*roman);k++)
		for(;n>=roman[k].value;n-=roman[k].value)for(p=roman[k].digits;*p;)*s++=*p++;
	*s=0;
}
static int rowcells(struct window*q,int row){
	int n=q->length[row%q->depth];
	return row==q->row&&q->col>=n?q->col+1:n;
}
static int chunks(struct window*q,int row){
	int n=rowcells(q,row),c=cols(q);
	return n?(n+c-1)/c:1;
}
static int visualrows(struct window*q){
	int n=0;for(int r=oldest(q);r<=q->bottom;r++)n+=chunks(q,r);return n;
}
static int maxscroll(struct window*q){int n=visualrows(q)-rows(q);return n>0?n:0;}

static int before(struct pos a,struct pos b){return a.row<b.row||(a.row==b.row&&a.col<b.col);}
static void selection(struct window*q,struct pos*lo,struct pos*hi){
	int swap=before(q->extent,q->anchor);
	*lo=swap?q->extent:q->anchor;*hi=swap?q->anchor:q->extent;
}
static int selectedcell(struct window*q,int row,int col){
	struct pos lo,hi,at={row,col};
	if(!q->selected)return 0;
	selection(q,&lo,&hi);
	return !before(at,lo)&&before(at,hi);
}
static struct pos locate(struct window*q){
	int c=cols(q),nr=rows(q),k=0;
	int want=q->first+clamp((my-q->y-TBAR-U(1))/CH,0,nr?nr-1:0);
	int col=clamp((mx-q->x-TEXTX+CW/2)/CW,0,c);
	for(int row=oldest(q);row<=q->bottom;row++){
		int n=chunks(q,row);
		if(want<k+n){int at=(want-k)*c+col,len=q->length[row%q->depth];return (struct pos){row,at<len?at:len};}
		k+=n;
	}
	return (struct pos){q->bottom,q->length[q->bottom%q->depth]};
}
static void scrollbar(struct window*q){
	int x=q->x+FRAME,y=q->y+TBAR,h=q->h-TBAR-FRAME,nr=rows(q);
	weave(x,y,SBAR,h,FACE,DARK);
	int top=q->total?q->first*h/q->total:0,size=q->total>nr?nr*h/q->total:h;
	if(size<U(8))size=U(8);
	if(top+size>h)top=h-size;
	raised(x,y+top,SBAR,size,FACE);
	fill(x+SBAR,y,U(1),h,BORDER);
}
static void drawimage(struct window*q,struct image*m,int y){
	struct {uint magic;ushort w,h;} head;
	int mag=termscale,x=q->x+TEXTX+m->col*CW;
	uchar *row=0;
	int fd=open(m->path,RD);
	if(fd<0)return;
	if(read(fd,&head,sizeof(head))==sizeof(head)&&head.magic==IMAGE_MAGIC&&(row=malloc(head.w))&&m->skip<head.h&&
	   S(LSEEK,fd,sizeof(head)+m->skip*head.w,0)>=0){
		int wide=clamp((q->x+q->w-FRAME-x)/mag,0,head.w),high=clamp(m->rows,0,head.h-m->skip);
		high=clamp(high,0,(q->y+q->h-FRAME-y)/mag);
		for(int j=0;j<high&&read(fd,row,head.w)==head.w;j++)
			for(int i=0;i<wide;i++)if(row[i]<sizeof(cube))fill(x+i*mag,y+j*mag,mag,mag,cube[row[i]]);
	}
	free(row);
	close(fd);
}
static void drawframe(struct window*q){
	int x=q->x+FRAME+SBAR+U(1),y=q->y+TBAR,w=q->x+q->w-FRAME-x,h=q->y+q->h-FRAME-y;
	int wide=w*q->frameh<h*q->framew?w:h*q->framew/q->frameh,high=wide*q->frameh/q->framew;
	uint step=wide?(q->framew<<16)/wide:0;
	fill(x,y,w,h,BLACK);
	x+=(w-wide)/2;y+=(h-high)/2;
	int left=clamp(x,clip.l,clip.r),right=clamp(x+wide,clip.l,clip.r),bottom=clamp(y+high,clip.t,clip.b);
	for(int row=clamp(y,clip.t,clip.b);row<bottom;row++){
		uchar *from=q->frame+(row-y)*q->frameh/high*q->framew,*to=pixels+row*W;
		for(int i=left;i<right;i++){uchar c=from[(i-x)*step>>16];to[i]=c<sizeof(cube)?cube[c]:BLACK;}
	}
}
static void drawscreen(struct window*q){
	struct vt*v=&q->vt;
	for(int i=0;i<v->rows*v->cols;i++)
		termcell(q->x+TEXTX+i%v->cols*CW,q->y+TBAR+U(1)+i/v->cols*CH,v->cell[i],0);
	if(!v->hidden&&q==windows+focus)
		fill(q->x+TEXTX+vt_clamp(v->pen.x,v->cols)*CW,q->y+TBAR+U(1)+v->pen.y*CH+TS(term.ch-2),TS(term.w),TS(1),ACTIVE);
}
static void frame(int i){
	struct window*q=windows+i;int x=q->x,y=q->y,w=q->w,h=q->h;
	int active=i==focus;
	fill(x,y,w,h,FACE);
	bevel(x,y,w,h,BORDER,BORDER);
	bevel(x+U(1),y+U(1),w-U(2),h-U(2),LIGHT,DARK);
	bevel(x+FRAME-U(1),y+FRAME-U(1),w-2*FRAME+U(2),h-2*FRAME+U(2),BORDER,BORDER);
	raised(x+FRAME,y+FRAME,w-2*FRAME,TITLE,active?ACTIVE:FACE);
	fill(x+FRAME,y+TBAR-U(1),w-2*FRAME,U(1),BORDER);
	fill(x+FRAME,y+TBAR,w-2*FRAME,h-TBAR-FRAME,WHITE);
	char label[64];title(label,i);
	label[clamp((w-2*FRAME-U(4))/U(ui.cw),0,(int)sizeof(label)-1)]=0;
	text(x+(w-textw(label))/2,y+FRAME+U(2),label,active?WHITE:BLACK);
	if(q->frame){q->total=q->first=0;scrollbar(q);drawframe(q);return;}
	if(q->vt.alternate){q->total=q->vt.rows;q->first=q->scroll=0;scrollbar(q);drawscreen(q);return;}
	int c=cols(q),nr=rows(q),total=visualrows(q),k=0;
	q->scroll=clamp(q->scroll,0,total>nr?total-nr:0);
	q->total=total;q->first=total-q->scroll>nr?total-q->scroll-nr:0;
	scrollbar(q);
	for(int row=oldest(q);row<=q->bottom&&k<q->first+nr;row++){
		int n=chunks(q,row),len=q->length[row%q->depth];
		for(int part=0;part<n;part++,k++){
			if(k<q->first||k>=q->first+nr)continue;
			int py=y+TBAR+U(1)+(k-q->first)*CH;
			for(int j=0,at=part*c;j<c&&at<len;j++,at++)termcell(x+TEXTX+j*CW,py,line(q,row)[at],selectedcell(q,row,at));
			if(active&&row==q->row&&q->col/c==part)
				fill(x+TEXTX+q->col%c*CW,py+TS(term.ch-2),TS(term.w),TS(1),BLACK);
			for(int j=0;!part&&j<q->imagecount;j++)if(q->images[j].row==row)drawimage(q,q->images+j,py);
		}
	}
}

static int pointerdirty,region,rl,rt,rr,rb;
static struct fbupdate update;
static void damage(int x,int y,int w,int h){
	if(w<=0||h<=0)return;
	if(update.count==1&&update.rect[0].w==(uint)W&&update.rect[0].h==(uint)H)return;
	if((w==W&&h==H)||update.count==FB_DAMAGE_MAX){update.count=1;update.rect[0]=(struct fbrect){0,0,W,H};return;}
	update.rect[update.count++]=(struct fbrect){x,y,w,h};
}
static void expose(int x,int y,int w,int h){
	int r=clamp(x+w,0,W),b=clamp(y+h,0,H);
	x=clamp(x,0,W);y=clamp(y,0,H);
	if(x>=r||y>=b)return;
	if(!region){rl=x;rt=y;rr=r;rb=b;region=1;return;}
	if(x<rl)rl=x;
	if(y<rt)rt=y;
	if(r>rr)rr=r;
	if(b>rb)rb=b;
}
static void exposewin(struct window*q){expose(q->x,q->y,q->w,q->h);}

static int hitwindow(void){
	for(int z=count-1;z>=0;z--){
		struct window*q=windows+order[z];
		if(q->pid>0&&!q->hidden&&mx>=q->x&&mx<q->x+q->w&&my>=q->y&&my<q->y+q->h)return order[z];
	}
	return -1;
}
static void raisewin(int i){
	int at=-1;for(int z=0;z<count;z++)if(order[z]==i)at=z;
	if(at<0)return;
	for(int z=at;z+1<count;z++)order[z]=order[z+1];
	order[count-1]=i;
}
static void selectwin(int i){
	if(i<0||i>=capacity||windows[i].pid<=0)return;
	windows[i].hidden=0;
	raisewin(i);
	focus=i;
	dirty=1;
}
static void nextfocus(void){
	focus=-1;
	for(int z=count-1;z>=0;z--){int i=order[z];if(windows[i].pid>0&&!windows[i].hidden){focus=i;break;}}
}

static int cursorstate(void){
	switch(state){
	case S_NEW:return 1;
	case S_PICK:return 4;
	case S_MOVEDRAG:return 2;
	case S_RESIZEBAND:case S_RESIZEDRAG:return 3;
	}
	return 0;
}
static const char *paw[]={
	"......###...###......",
	".....#ooo#.#ooo#.....",
	"....#o##o#.#o##o#....",
	".##.#o##o#.#o##o#.##.",
	"#oo##o##o###o##o##oo#",
	"#o##o#oo#ooo#oo#o##o#",
	"#o##ooooooooooooo##o#",
	"#oo#oooo#####oooo#oo#",
	".#ooooo#######ooooo#.",
	"..#ooo#########ooo#..",
	"...#oo#########oo#...",
	"...#o###########o#...",
	"...#o###########o#...",
	"...#oo###ooo###oo#...",
	"....#ooooooooooo#....",
	".....###########....."
};
static const char *cross[]={
	".......#........",
	".......#........",
	".......#........",
	".......#........",
	".......#........",
	"................",
	"................",
	"#####.....#####.",
	"................",
	"................",
	".......#........",
	".......#........",
	".......#........",
	".......#........",
	".......#........",
	"................",
};
static const char *target[]={
	"....#####.......",
	"..##..#..##.....",
	".#....#....#....",
	".#....#....#....",
	"#.....#.....#...",
	"#...........#...",
	"####..#..####...",
	"#...........#...",
	"#.....#.....#...",
	".#....#....#....",
	".#....#....#....",
	"..##..#..##.....",
	"....#####.......",
	"................",
	"................",
	"................"
};
static const char *moveart[3]={".#.","###",".#."};
static const char *resizeart[3]={"..#","..#","###"};
static const struct art {const char *const *rows;int w,h,x,y;} arts[]={
	{paw,21,16,7,0},{cross,15,15,7,7},{moveart,3,3,-14,-13},{resizeart,3,3,-14,-13},{target,13,13,6,6}
};
static int artink(const struct art *a,int i,int j){
	int c=i<0||j<0||i>=a->w||j>=a->h?'.':a->rows[j][i];
	return c=='#'?BLACK:c=='o'?WHITE:-1;
}
static void artdraw(const struct art *a){
	for(int j=-1;j<=a->h;j++)for(int i=-1;i<=a->w;i++){
		int ink=artink(a,i,j);
		for(int k=0;ink<0&&k<9;k++)if(artink(a,i+k%3-1,j+k/3-1)>=0)ink=WHITE;
		if(ink>=0)fill(mx+U(i-a->x),my+U(j-a->y),scale,scale,ink);
	}
}
static void cursor(void){
	int st=cursorstate();
	clip.l=clip.t=0;clip.r=W;clip.b=H;
	if(st==2||st==3)artdraw(arts);
	artdraw(arts+st);
}
#define UNDER_W U(27)
#define UNDER_H U(26)
static uchar *under;
static int savedcursor,savedx,savedy,savedw,savedh;
static void restorecursor(void){
	if(!savedcursor)return;
	for(int j=0;j<savedh;j++)for(int i=0;i<savedw;i++)pixels[(savedy+j)*W+savedx+i]=under[j*savedw+i];
	damage(savedx,savedy,savedw,savedh);savedcursor=0;
}
static void savecursor(void){
	savedx=clamp(mx-U(8),0,W);
	savedy=clamp(my-U(8),0,H);
	savedw=clamp(UNDER_W,0,W-savedx);
	savedh=clamp(UNDER_H,0,H-savedy);
	for(int j=0;j<savedh;j++)for(int i=0;i<savedw;i++)under[j*savedw+i]=pixels[(savedy+j)*W+savedx+i];
	savedcursor=1;
	cursor();
	damage(savedx,savedy,savedw,savedh);
}

static const char *wallnames[]={"black","graphite","slate","navy","teal","forest","wine","sand"};
static const uchar wallframe[8][3]={{152,152,152},{164,164,160},{156,166,178},{158,166,184},{154,176,172},{164,176,156},{184,164,166},{190,178,150}};
static const uchar wallactive[8][3]={{0,0,0},{64,64,64},{56,76,104},{0,0,112},{0,88,88},{24,84,36},{120,0,32},{112,72,32}};
static int wallcolor(void){return conf.wallpaper<0?WHITE:8+conf.wallpaper;}
static uchar *wall;
static struct {int w,h,left,top,dw,dh;} fit;
static int hex(int c){
	if(c>='0'&&c<='9')return c-'0';
	if(c>='a'&&c<='f')return c-'a'+10;
	if(c>='A'&&c<='F')return c-'A'+10;
	return -1;
}
static int rgb(const char *s,uchar *out){
	if(*s=='#')s++;
	if(len(s)!=6)return -1;
	uchar v[3];
	for(int j=0;j<3;j++){int a=hex(s[2*j]),b=hex(s[2*j+1]);if(a<0||b<0)return -1;v[j]=a*16+b;}
	for(int j=0;j<3;j++)out[j]=v[j];
	return 0;
}
static void setframe(uchar (*color)[3]){
	for(int i=0;i<3;i++){int c=color[FACE][i];color[LIGHT][i]=clamp(c*3/2,0,255);color[DARK][i]=c/2;}
}
static void matchwall(void){
	if(conf.wallpath||conf.wallpaper<0||conf.wallpaper>7)return;
	if(!conf.ownactive)for(int i=0;i<3;i++)palette.rgb[ACTIVE][i]=wallactive[conf.wallpaper][i];
	if(conf.ownframe)return;
	for(int i=0;i<3;i++)palette.rgb[FACE][i]=wallframe[conf.wallpaper][i];
	setframe(palette.rgb);
}
static int setwall(const char *s){
	conf.wallpath=0;
	if(eq(s,"weave")||eq(s,"none")||eq(s,"white")){conf.wallpaper=-1;conf.plain=!eq(s,"weave");return 0;}
	if(*s=='/'){conf.wallpath=s;return 0;}
	if(rgb(s,conf.palette.rgb[16])==0){conf.wallpaper=8;return 0;}
	for(int i=0;i<8;i++)if(eq(s,wallnames[i])){conf.wallpaper=i;return 0;}
	return -1;
}
static int pnmspace(int c){return c==' '||c=='\t'||c=='\n'||c=='\r';}
static int ppmword(int fd,char *s,int cap){
	char c;int n=0;
	for(;;){
		if(read(fd,&c,1)!=1)return -1;
		if(c=='#'){do{if(read(fd,&c,1)!=1)return -1;}while(c!='\n');continue;}
		if(!pnmspace(c))break;
	}
	do{if(n==cap-1)return -1;s[n++]=c;if(read(fd,&c,1)!=1)return -1;}while(!pnmspace(c));
	s[n]=0;return (uchar)c;
}
static int wallsize(int w,int h){
	if(w<1||h<1||w>65535||h>65535)return -1;
	fit.w=w;fit.h=h;fit.dw=W;fit.dh=H;
	int wide=W*h>H*w;
	if((conf.wallmode==1&&wide)||(conf.wallmode==2&&!wide))fit.dw=clamp(H*w/h,1,1<<20);
	else if(conf.wallmode==1||conf.wallmode==2)fit.dh=clamp(W*h/w,1,1<<20);
	else if(conf.wallmode==3){fit.dw=w;fit.dh=h;}
	fit.left=(W-fit.dw)/2;fit.top=(H-fit.dh)/2;
	if(!(wall=malloc(W*H)))return -1;
	for(int i=0;i<W*H;i++)wall[i]=wallcolor();
	return 0;
}
static int source(int at,int size,int start,int span){
	if(conf.wallmode==4)return at%size;
	return at<start||at>=start+span?-1:(int)((double)(at-start)*size/span);
}
static void wallrow(int sy,const uchar *row,int step){
	static const uchar bayer[16]={0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};
	for(int y=0;y<H;y++){
		if(source(y,fit.h,fit.top,fit.dh)!=sy)continue;
		for(int x=0;x<W;x++){
			int sx=source(x,fit.w,fit.left,fit.dw),level=bayer[y%4*4+x%4]*16+8;
			if(sx<0)continue;
			const uchar *p=row+sx*step;
			wall[y*W+x]=step==1?*p:CUBE+(p[0]*5+level)/255*36+(p[1]*5+level)/255*6+(p[2]*5+level)/255;
		}
	}
}
struct wallreader {int fd,pos,end;uchar buf[512];};
static int wallbyte(struct wallreader *r){
	if(r->pos==r->end){r->end=read(r->fd,r->buf,sizeof(r->buf));r->pos=0;if(r->end<=0){r->end=0;return -1;}}
	return r->buf[r->pos++];
}
static int walldecode(struct wallreader *r,uchar *dst,int size){
	int at=0;
	while(at<size){
		int t=wallbyte(r);if(t<0)return -1;
		if(t<128){
			int n=t+1;if(n>size-at)return -1;
			while(n--){int c=wallbyte(r);if(c<0||c>=224)return -1;dst[at++]=(uchar)(c+32);}
		}else{
			int lo=wallbyte(r),hi=wallbyte(r),n=(t&127)+3;
			if(lo<0||hi<0)return -1;
			int distance=lo+256*hi;
			if(!distance||distance>at||n>size-at)return -1;
			while(n--){dst[at]=dst[at-distance];at++;}
		}
	}
	if(r->pos!=r->end)return -1;
	uchar extra;
	return read(r->fd,&extra,1)==0?0:-1;
}
static void colorcube(int custom){
	for(int i=0;i<216;i++){
		int want[3]={i/36*51,i/6%6*51,i%6*51},best=0x7fffffff;
		cube[i]=CUBE+i;
		for(int j=CUBE;custom&&j<256;j++){
			int d=0;
			for(int k=0;k<3;k++){int e=palette.rgb[j][k]-want[k];d+=e*e;}
			if(d<best){best=d;cube[i]=j;}
		}
		if(!custom)for(int k=0;k<3;k++)palette.rgb[CUBE+i][k]=want[k];
	}
	for(int i=0;i<256;i++){
		uchar c[3];
		vt_rgb(i,c);
		shade[i]=cube[(c[0]+25)/51*36+(c[1]+25)/51*6+(c[2]+25)/51];
	}
}
static int loadindexed(int f){
	struct wallreader r={.fd=f};
	int a=wallbyte(&r),b=wallbyte(&r),c=wallbyte(&r),d=wallbyte(&r);
	if(a<0||b<0||c<0||d<0||wallsize(a+256*b,c+256*d)<0)return -1;
	for(int i=32;i<256;i++)for(int j=0;j<3;j++){int k=wallbyte(&r);if(k<0)return -1;palette.rgb[i][j]=k;}
	uchar *image=fit.w<=(1<<30)/fit.h?malloc(fit.w*fit.h):0;
	int rc=image?walldecode(&r,image,fit.w*fit.h):-1;
	for(int y=0;!rc&&y<fit.h;y++)wallrow(y,image+y*fit.w,1);
	free(image);
	if(!rc)colorcube(1);
	return rc;
}
static int loadpixels(int f){
	char s[16];uchar extra;int w,h,rc=-1;
	if(ppmword(f,s,sizeof(s))<0)return -1;
	if(eq(s,"MXW1"))return loadindexed(f);
	int ascii=eq(s,"P3");
	if((!ascii&&!eq(s,"P6"))||ppmword(f,s,sizeof(s))<0||(w=integer(s))<0||ppmword(f,s,sizeof(s))<0||(h=integer(s))<0)return -1;
	int sep=ppmword(f,s,sizeof(s));
	if(sep<0||sep=='\r'||!eq(s,"255")||wallsize(w,h)<0)return -1;
	uchar *row=malloc(3*w);
	for(int y=0;row&&y<h;y++){
		if(!ascii&&readn(f,row,3*w)!=3*w)goto done;
		for(int i=0;ascii&&i<3*w;i++){
			int v=ppmword(f,s,sizeof(s))<0?-1:integer(s);
			if(v<0||v>255)goto done;
			row[i]=v;
		}
		wallrow(y,row,3);
	}
	if(row&&read(f,&extra,1)==0)rc=0;
	done:
	free(row);
	return rc;
}
static int converter(int *pid){
	int p[2];
	if(S(PIPE,p,0,0)<0)return -1;
	if(!(*pid=vfork())){
		static char *const modes[]={"-s","-m","-c"};
		char size[24],*args[]={"img2ppm",modes[conf.wallmode%3],size,(char*)conf.wallpath,"-",0};
		int n=fmtint(size,W);size[n++]='x';size[n+fmtint(size+n,H)]=0;
		if(conf.wallmode>=3){args[1]=(char*)conf.wallpath;args[2]="-";args[3]=0;}
		if(borrowed){S(SETEID,0,0,0);if(!acc_become(&login.who))exit(126);}
		dup(p[1],1);closerest();exec("/bin/img2ppm",args,env);exit(127);
	}
	close(p[1]);
	if(*pid>0)return p[0];
	close(p[0]);return -1;
}
static void become(const struct account *a){
	if(!a){S(SETEID,0,0,0);S(SETEID,1,0,0);return;}
	S(SETEID,1,a->gid,0);S(SETEID,0,a->uid,0);
}
static int loadwall(void){
	struct stat st;char magic[4]={0};int rc=-1,pid=0;
	free(wall);wall=0;
	if(!conf.wallpath)return 0;
	if(borrowed)become(&login.who);
	int f=stat(conf.wallpath,&st)<0||st.type!=REG?-1:open(conf.wallpath,RD);
	if(f>=0&&readn(f,magic,4)==4&&!(magic[0]=='P'&&(magic[1]=='3'||magic[1]=='6'))&&!(magic[0]=='M'&&magic[1]=='X'&&magic[2]=='W')){close(f);f=converter(&pid);}
	else if(f>=0)S(LSEEK,f,0,0);
	if(f>=0){rc=loadpixels(f);close(f);}
	if(pid>0){int status;wait(pid,&status);}
	if(borrowed)become(0);
	if(rc<0){free(wall);wall=0;}
	return rc;
}
static void background(int x,int y,int w,int h){
	if(!wall&&conf.wallpaper<0&&!conf.plain){weave(x,y,w,h,WHITE,FACE);return;}
	if(!wall){fill(x,y,w,h,wallcolor());return;}
	int left=clamp(x,0,W),right=clamp(x+w,0,W),bottom=clamp(y+h,0,H);
	for(int j=clamp(y,0,H);j<bottom;j++)copybytes(pixels+j*W+left,wall+j*W+left,right-left);
}

static void menuadd(const char *s,int window){
	copystr(menu[menucount].text,sizeof(menu->text),s);
	menu[menucount++].window=window;
}
static void menuopen(int next){
	int maxw=0;
	for(int i=0;i<menucount;i++)if(textw(menu[i].text)>maxw)maxw=textw(menu[i].text);
	menurow=U(ui.ch+4);
	menuw=maxw+U(10);
	menuh=menucount*menurow+U(2);
	menux=clamp(mx,0,W>menuw?W-menuw:0);
	menuy=clamp(my,0,H>menuh?H-menuh:0);
	menuhover=-1;
	state=next;dirty=1;
}
static void openmenu(void){
	static const char *const ops[]={"New","Resize","Move","Delete","Hide","Save","Lives"};
	menucount=0;
	for(int i=0;i<7;i++)menuadd(ops[i],-1);
	for(int z=count-1;z>=0&&(menucount+1)*U(ui.ch+4)+U(2)<=H;z--){
		int i=order[z];if(!windows[i].hidden||windows[i].pid<=0)continue;
		char label[64];title(label,i);menuadd(label,i);
	}
	menuopen(S_MENU);
}
static void opentextmenu(int i){
	menucount=0;
	menuadd("snarf",i);menuadd("paste",i);menuadd("send",i);
	menuadd(windows[i].autoscroll?"noscroll":"scroll",i);
	menuopen(S_TEXTMENU);
}
static void closemenu(void){state=S_IDLE;menuhover=-1;dirty=1;}
static struct rect loginpart(int i){
	int gap=U(8),tall=U(ui.ch+8),w=clamp(U(ui.cw*36),0,W),h=TITLE+4*(tall+gap)+gap,x=(W-w)/2,y=(H-h)/2,label=U(ui.cw*10);
	if(i<0)return (struct rect){x,y,w,h};
	y+=TITLE+gap+(i<2?i:3)*(tall+gap);
	if(i<2)return (struct rect){x+label,y,w-label-gap,tall};
	w=U(ui.cw*11);
	return (struct rect){i==2?x+(W-2*x)-gap-w:x+gap,y,w,tall};
}
static void loginbox(void){
	static const char *const labels[]={"Name","Password","Log in","Shut down"};
	struct rect b=loginpart(-1);
	char host[65];
	int n=S(HOSTNAME,host,sizeof(host),0);
	if(n<0)host[0]=0;
	raised(b.x,b.y,b.w,b.h,FACE);
	outline(b.x-1,b.y-1,b.w+2,b.h+2,BORDER);
	fill(b.x+U(2),b.y+U(2),b.w-U(4),TITLE-U(2),ACTIVE);
	text(b.x+(b.w-textw(host))/2,b.y+U(3),host,WHITE);
	for(int i=0;i<4;i++){
		struct rect r=loginpart(i);
		if(i>1){raised(r.x,r.y,r.w,r.h,FACE);text(r.x+(r.w-textw(labels[i]))/2,r.y+U(4),labels[i],BLACK);continue;}
		char shown[128];int from=0,at=0,room=(r.w-U(8))/U(ui.cw)-1;
		text(b.x+U(8),r.y+U(4),labels[i],BLACK);
		fill(r.x,r.y,r.w,r.h,WHITE);bevel(r.x,r.y,r.w,r.h,DARK,LIGHT);
		if(len(login.text[i])>room)from=len(login.text[i])-room;
		for(;login.text[i][from+at];at++)shown[at]=i?'*':login.text[i][from+at];
		shown[at]=0;
		text(r.x+U(4),r.y+U(4),shown,BLACK);
		if(login.field==i)fill(r.x+U(4)+textw(shown),r.y+U(3),U(2),r.h-U(6),BLACK);
	}
	if(login.why){struct rect r=loginpart(1);text(b.x+U(8),r.y+r.h+U(12),login.why,BLACK);}
}
static void loginenter(void){
	char *pass=login.text[1];
	login.entered=acc_find(login.text[0],~0u,&login.who)==0&&pwcheck(pass,login.who.hash)==0;
	for(int i=0;i<(int)sizeof(login.text[1]);i++)pass[i]=0;
	if(login.entered){running=0;return;}
	S(SLEEP,100,0,0);
	login.why="Wrong name or password";
}
static void loginkey(int k){
	char *s=login.text[login.field];int n=len(s);
	login.why=0;dirty=1;
	if(k=='\t'||k==KEY_UP||k==KEY_DOWN)login.field^=1;
	else if(k=='\n'||k=='\r'){if(!login.text[0][0])login.field=0;else if(login.field)loginenter();else login.field=1;}
	else if((k==8||k==127)&&n)s[n-1]=0;
	else if(k==21)s[0]=0;
	else if(k>=32&&k<127&&n<(int)sizeof(login.text[0])-1){s[n]=k;s[n+1]=0;}
}
static void loginclick(void){
	for(int i=0;i<4;i++){
		struct rect r=loginpart(i);
		if(mx<r.x||mx>=r.x+r.w||my<r.y||my>=r.y+r.h)continue;
		if(i<2)login.field=i;
		else if(i==2)loginenter();
		else{int f=open("/kern/power",WR);if(f<0||put(f,"halt")<0)login.why="Cannot shut down";}
		dirty=1;
	}
}
static int session(void){
	char line[40],*args[]={"wm",0};int n=0;
	acc_put(line,&n,login.who.name);acc_put(line,&n,"\n");
	acc_write("/etc/wm.last",line,n,0644);
	char **envp=acc_login(&login.who);
	if(envp)exec("/bin/wm",args,envp);
	put(2,"wm: cannot start the session\n");
	return 1;
}
static void overlay(void){
	if(state==S_LOGIN)loginbox();
	if(state==S_MENU||state==S_TEXTMENU){
		raised(menux,menuy,menuw,menuh,FACE);
		outline(menux-1,menuy-1,menuw+2,menuh+2,BORDER);
		for(int i=0;i<menucount;i++){
			int y=menuy+U(1)+i*menurow;
			if(i==menuhover)fill(menux+U(1),y,menuw-U(2),menurow,ACTIVE);
			text(menux+U(5),y+U(2),menu[i].text,i==menuhover?WHITE:BLACK);
		}
	}
	if(rubberon){
		int x=rubber.x,y=rubber.y,w=rubber.w,h=rubber.h;
		if(w<1)w=1;if(h<1)h=1;
		outline(x,y,w,h,BLACK);
	}
}
static void draw(int fb){
	update.count=0;update.pixels=(uint)(unsigned long)pixels;
	if(dirty)expose(0,0,W,H);
	for(int i=0;i<capacity;i++){
		if(windows[i].changed&&windows[i].pid>0&&!windows[i].hidden)exposewin(windows+i);
		windows[i].changed=0;
	}
	restorecursor();
	if(region){
		clip.l=rl;clip.t=rt;clip.r=rr;clip.b=rb;
		background(rl,rt,rr-rl,rb-rt);
		for(int z=0;z<count;z++){
			struct window*q=windows+order[z];
			if(q->pid>0&&!q->hidden&&q->x<rr&&q->x+q->w>rl&&q->y<rb&&q->y+q->h>rt)frame(order[z]);
		}
		overlay();
		if(notice){int y=H-U(ui.ch)-U(4);raised(0,y,W,U(ui.ch)+U(4),FACE);text(U(4),y+U(2),notice,BLACK);}
		damage(rl,rt,rr-rl,rb-rt);
	}
	savecursor();
	if(update.count&&write(fb,&update,sizeof(update))!=sizeof(update)){running=0;failed=1;notice="wm: frame write failed";}
	dirty=pointerdirty=region=0;
}

static void send_size(struct window*q);
static int failterm(const char*s){notice=s;dirty=1;return -1;}
static struct rect fitrect(struct rect r){
	if(r.w<minw())r.w=minw();
	if(r.h<minh())r.h=minh();
	if(r.w>W)r.w=W;
	if(r.h>H)r.h=H;
	if(r.x<0)r.x=0;
	if(r.y<0)r.y=0;
	if(r.x+r.w>W)r.x=W-r.w;
	if(r.y+r.h>H)r.y=H-r.h;
	return r;
}
static int makeroom(void){
	int n=capacity?2*capacity:8;
	void *w=realloc(windows,n*sizeof(*windows));if(w)windows=w;
	void *o=realloc(order,n*sizeof(*order));if(o)order=o;
	void *f=realloc(polled,(n+2)*sizeof(*polled));if(f)polled=f;
	void *m=realloc(menu,(n+7)*sizeof(*menu));if(m)menu=m;
	if(!w||!o||!f||!m)return -1;
	for(;capacity<n;capacity++)windows[capacity]=(struct window){.tty=-1};
	return 0;
}
static int deepen(struct window*q,int depth){
	int span=q->span>COLS?q->span:COLS,kept=q->bottom-q->firstrow+1;
	struct vtcell *lines=malloc(depth*(span*sizeof(*lines)+sizeof(ushort)+1));
	if(!lines)return -1;
	ushort *length=(ushort*)(lines+depth*span);uchar *soft=(uchar*)(length+depth);
	for(int i=0;i<depth;i++)length[i]=soft[i]=0;
	if(!q->lines)kept=0;
	if(kept>depth){kept=depth;q->firstrow=q->bottom-depth+1;}
	for(int row=q->firstrow;row<q->firstrow+kept;row++){
		length[row%depth]=q->length[row%q->depth];soft[row%depth]=q->soft[row%q->depth];
		copybytes(lines+row%depth*span,line(q,row),length[row%depth]*sizeof(*lines));
	}
	free(q->lines);
	q->lines=lines;q->length=length;q->soft=soft;q->depth=depth;q->span=span;
	return 0;
}
static int deepest(void){return conf.scrollback>H/CH?conf.scrollback:H/CH+1;}
static int storage(struct window*q){
	int cells=COLS*(H/CH);
	if(cells>q->room){
		struct vtcell *grown=realloc(q->cells,cells*sizeof(*grown));
		if(!grown)return -1;
		q->cells=q->vt.screen[0]=q->vt.screen[1]=q->vt.cell=grown;q->room=cells;
	}
	return q->span<COLS||q->depth<=H/CH?deepen(q,q->depth>H/CH?q->depth:clamp(deepest(),1,4*(H/CH+1))):0;
}
static void discard(struct window*q){
	free(q->lines);free(q->cells);free(q->images);free(q->frame);
	*q=(struct window){.tty=-1};
}
static uint ticks(void){return (uint)S(MONOTICKS,0,0,0);}
static struct window *slot(void){
	int i=0;
	while(i<capacity&&windows[i].pid>0)i++;
	if(i==capacity&&makeroom()<0){failterm("wm: no memory for a window");return 0;}
	windows[i]=(struct window){.tty=-1,.paste=-1,.saveat=ticks()+100*conf.autosave};
	return windows+i;
}
static int start(struct window *q,const char *file,char **args){
	int tty[2];
	if(S(PTYOPEN,tty,0,0)<0)return failterm("wm: no terminal for a window");
	int p=vfork();
	if(!p){
		if(S(SETSID,0,0,0)<0||S(PTYWIN,tty[1],0,2)<0||dup(tty[1],0)<0||dup(tty[1],1)<0||dup(tty[1],2)<0)exit(126);
		closerest();
		if(S(JOBCTL,JOB_REGISTER,0,0)<0)exit(126);
		exec(file,args,env);
		put(2,"wm: exec failed\n");exit(127);
	}
	close(tty[1]);
	if(p<0){close(tty[0]);return failterm("wm: no process for a window");}
	q->pid=p;q->tty=tty[0];
	return 0;
}
static void place(struct window *q,struct rect r){
	r=fitrect(r);
	q->x=r.x;q->y=r.y;q->w=r.w;q->h=r.h;
	send_size(q);
	order[count++]=q-windows;
	selectwin(q-windows);
	notice=0;
}
static int newterm(struct rect r,const char *program){
	char *args[]={program?(char*)program:"sh",program?0:"-i",0};
	struct window *q=slot();
	if(!q)return -1;
	if(storage(q)<0){discard(q);return failterm("wm: no memory for a window");}
	if(start(q,program?program:"/bin/sh",args)<0){discard(q);return -1;}
	const char *base=program?program:"sh";
	for(const char *c=base;*c;c++)if(*c=='/')base=c+1;
	copystr(q->name,sizeof(q->name),base);
	place(q,r);
	return 0;
}
static void cascaderect(struct rect*r){
	static int cascade;
	int w=W*3/5*term.cw/8,h=H*3/5*term.ch/18;
	h-=(h-minh())%CH;
	if(w<minw())w=minw();if(h<minh())h=minh();
	int span=TBAR;
	int maxx=W-w,maxy=H-h;
	int k=++cascade;
	r->x=maxx>0?(k*span)%(maxx+1):0;
	r->y=maxy>0?(k*span)%(maxy+1):0;
	r->w=w;r->h=h;
	*r=fitrect(*r);
}
static void emptyrow(struct window*q,int row){q->length[row%q->depth]=0;q->soft[row%q->depth]=0;}
static void nextrow(struct window*q){
	if(q->bottom-q->firstrow+1==q->depth&&(q->depth>=deepest()||deepen(q,clamp(2*q->depth,1,deepest()))<0))q->firstrow++;
	emptyrow(q,++q->bottom);
	if(q->anchor.row<q->firstrow)q->anchor=(struct pos){q->firstrow,0};
	if(q->extent.row<q->firstrow)q->extent=(struct pos){q->firstrow,0};
	if(!before(q->anchor,q->extent)&&!before(q->extent,q->anchor))q->selected=0;
	if(q->autoscroll)q->scroll=0;
	else if(q->scroll)q->scroll++;
}
static void newline(struct window*q){
	if(q->bottom>=0x40000000){
		int shift=(q->firstrow/q->depth)*q->depth;
		q->row-=shift;q->bottom-=shift;q->firstrow-=shift;q->selected=0;
	}
	if(q->row==q->bottom)nextrow(q);
	q->row++;q->col=0;
}
static void clearscreen(struct window*q){
	for(int i=0;i<q->depth;i++)emptyrow(q,i);
	q->row=q->col=q->firstrow=q->bottom=q->scroll=q->selected=0;
	q->anchor=q->extent=(struct pos){0,0};
	q->imagecount=0;
}
static int screentop(struct window*q){
	int top=q->bottom-rows(q)+1;
	return top>q->firstrow?top:q->firstrow;
}
static int termrow(struct window*q,int r){
	int top=screentop(q),nr=rows(q);
	r=top+clamp(r,0,nr?nr-1:0);
	while(q->bottom<r)nextrow(q);
	return r;
}
static void erase(struct window*q,int row,int from,int to){
	int slot=row%q->depth;
	struct vtcell *cells=line(q,row);
	if(q->pen.attr&VT_BG){
		if(to>cols(q))to=cols(q);
		while(q->length[slot]<to)cells[q->length[slot]++]=(struct vtcell){.cp=' '};
	}else if(to>=q->length[slot]){if(from<q->length[slot])q->length[slot]=from;return;}
	for(int i=from;i<to;i++)cells[i]=(struct vtcell){' ',q->pen.attr&VT_BG,0,q->pen.bg,0};
}
static void putcell(struct window*q,uint cp,int attr){
	int slot=q->row%q->depth;
	struct vtcell *cells=line(q,q->row);
	while(q->length[slot]<q->col)cells[q->length[slot]++]=(struct vtcell){.cp=' '};
	cells[q->col++]=(struct vtcell){cp,q->pen.attr|attr,q->pen.fg,q->pen.bg,0};
	if(q->col>q->length[slot])q->length[slot]=q->col;
}
static void report(struct window*q,int kind,int a,int b,int end);
static void enqueue(struct window*q,uchar c);
static void setkeymode(struct window*q,int on){
	q->keymode=on;q->owner=S(TTYGETPGRP,q->tty,0,0);
	if(on){enqueue(q,0xff);return;}
	S(PTYWIN,q->tty,0,4);q->khead=q->ktail;
	free(q->frame);q->frame=0;q->frameleft=0;q->changed=1;
}
static void termcsi(struct window*q){
	const struct vtparser*p=&q->parser;
	int f=p->final;
	if(p->private){
		if(f=='h'||f=='l'){
			int on=f=='h';
			for(int i=0;i<p->n;i++){
				int v=p->param[i];
				if(v==47||v==1047||v==1049)q->selected=0;
				else if(v==1000)q->mousemode=on?(q->mousemode|1):(q->mousemode&~1);
				else if(v==1006)q->mousemode=on?(q->mousemode|2):(q->mousemode&~2);
				else if(v==9001)q->rawmode=on;
				else if(v==9002)setkeymode(q,on);
			}
		}
		return;
	}
	int mode=p->param[0],last=cols(q)-1,at=q->row-screentop(q);
	switch(f){
	case 'H':case 'f':q->row=termrow(q,vt_arg(p,0,1)-1);q->col=clamp(vt_arg(p,1,1)-1,0,last);break;
	case 'J':
		if(mode==2){clearscreen(q);mode=0;}
		if(!mode&&q->pen.attr&VT_BG)termrow(q,rows(q)-1);
		if(mode==1)for(int r=screentop(q);r<q->row;r++){emptyrow(q,r);erase(q,r,0,q->span);}
		else for(int r=q->row+1;r<=q->bottom;r++){emptyrow(q,r);erase(q,r,0,q->span);}
		__attribute__((fallthrough));
	case 'K':erase(q,q->row,mode?0:q->col,mode==1?q->col+1:q->span);break;
	case 'A':q->row=termrow(q,at-vt_arg(p,0,1));break;
	case 'B':q->row=termrow(q,at+vt_arg(p,0,1));break;
	case 'C':q->col=clamp(q->col+vt_arg(p,0,1),0,last);break;
	case 'D':q->col=clamp(q->col-vt_arg(p,0,1),0,last);break;
	case 'G':q->col=clamp(vt_arg(p,0,1)-1,0,last);break;
	case 'd':q->row=termrow(q,vt_arg(p,0,1)-1);break;
	case 'm':vt_style(&q->pen,p);break;
	case 'n':
		if(vt_arg(p,0,0)!=6)break;
		if(q->vt.alternate)report(q,0,q->vt.pen.y+1,vt_clamp(q->vt.pen.x,q->vt.cols)+1,'R');
		else report(q,0,at+1,vt_clamp(q->col,last+1)+1,'R');
		break;
	case 't':
		if(vt_arg(p,0,0)==18){q->sizereport=1;report(q,8,rows(q),cols(q),'t');}
		else if(vt_arg(p,0,0)==16)report(q,6,term.ch,term.cw,'t');
		break;
	default:break;
	}
}
static int oscnumber(char **p){
	int n=0;
	while(**p>='0'&&**p<='9'&&n<100000)n=n*10+*(*p)++-'0';
	if(**p==';')(*p)++;
	return n;
}
static void osc(struct window*q){
	char *p=q->parser.osc+6;
	if(eq(q->parser.osc,"noimage")){q->imagecount=0;return;}
	if(q->keymode&&starts(q->parser.osc,"frame;")){
		int w=oscnumber(&p),h=oscnumber(&p);
		if(w<1||h<1||w>4096||h>4096)return;
		if(!q->frame||w!=q->framew||h!=q->frameh){
			free(q->frame);q->framew=w;q->frameh=h;
			if((q->frame=malloc(w*h)))for(int i=0;i<w*h;i++)q->frame[i]=0;
		}
		if(q->frame)q->frameleft=w*h;
		return;
	}
	if(!starts(q->parser.osc,"image;"))return;
	if(q->imagecount==q->imagecap){
		int cap=q->imagecap?2*q->imagecap:4;
		struct image *more=realloc(q->images,cap*sizeof(*more));
		if(!more)return;
		q->images=more;q->imagecap=cap;
	}
	struct image *m=q->images+q->imagecount;
	m->row=q->row;m->col=q->col;m->skip=oscnumber(&p);m->rows=oscnumber(&p);
	if(*p=='/'&&copystr(m->path,sizeof(m->path),p)==0)q->imagecount++;
}
static void output(struct window*q,uchar c){
	int event=vt_parse(&q->parser,c);
	uint cp=q->parser.cp;
	if(event==VT_OSC){osc(q);return;}
	if(event==VT_CSI&&(q->parser.private||q->parser.final=='t'||q->parser.final=='n'||!q->vt.alternate))termcsi(q);
	if(q->vt.alternate||(event==VT_CSI&&q->parser.private)){vt_event(&q->vt,&q->parser,event);return;}
	if(event!=VT_CHAR)return;
	switch(cp){
	case '\n':newline(q);return;
	case '\r':q->col=0;return;
	case 8:
		if(q->col)q->col--;
		else if(q->row>oldest(q)){q->row--;q->col=q->length[q->row%q->depth];}
		return;
	case '\t':{int n=8-q->col%8;while(n--&&q->col<cols(q))putcell(q,' ',0);return;}
	case 12:clearscreen(q);return;
	}
	if(cp<32||cp==127)return;
	int width=mx_cpwidth(cp);
	if(!width)return;
	if(q->col+width>cols(q)){q->soft[q->row%q->depth]=1;newline(q);}
	putcell(q,cp,width==2?VT_WIDE:0);
	if(width==2&&cols(q)>1)putcell(q,cp,VT_WIDE|VT_RIGHT);
}
static void enqueue(struct window*q,uchar c){
	int next=(q->ktail+1)%KEYQ;if(next==q->khead){notice="wm: input queue full";dirty=1;return;}q->keys[q->ktail]=c;q->ktail=next;
}
static void snarfcp(uint cp){
	char b[4];int n=0;
	if(cp<0x80)b[n++]=cp;
	else{
		if(cp<0x800)b[n++]=0xc0|cp>>6;
		else{
			if(cp<0x10000)b[n++]=0xe0|cp>>12;
			else{b[n++]=0xf0|cp>>18;b[n++]=0x80|(cp>>12&63);}
			b[n++]=0x80|(cp>>6&63);
		}
		b[n++]=0x80|(cp&63);
	}
	if(snarflen+n>snarfcap){
		char *more=realloc(snarf,2*snarfcap+4096);
		if(!more){notice="wm: no memory for the snarf buffer";return;}
		snarf=more;snarfcap=2*snarfcap+4096;
	}
	for(int i=0;i<n;i++)snarf[snarflen++]=b[i];
}
static void snarfselection(struct window*q){
	struct pos lo,hi;
	if(!q->selected)return;
	for(int i=0;i<capacity;i++)windows[i].paste=-1;
	selection(q,&lo,&hi);snarflen=0;
	for(int row=lo.row;row<=hi.row;row++){
		int end=row==hi.row?hi.col:q->length[row%q->depth];
		for(int col=row==lo.row?lo.col:0;col<end;col++){
			struct vtcell e=line(q,row)[col];
			if(!(e.attr&VT_RIGHT))snarfcp(e.cp);
		}
		if(row<hi.row&&!q->soft[row%q->depth])snarfcp('\n');
	}
}
static void textaction(int item,int i){
	struct window*q=windows+i;
	if(q->pid<=0)return;
	if(item==0)snarfselection(q);
	else if(item==3)q->autoscroll^=1;
	else{
		if(item==2){
			snarfselection(q);
			if(snarflen&&snarf[snarflen-1]!='\n')snarfcp('\n');
		}
		q->scroll=0;q->paste=snarflen?0:-1;
	}
	dirty=1;
}
static void report(struct window*q,int kind,int a,int b,int end){
	char s[40]="\033[";int n=2;
	if(kind){n+=fmtint(s+n,kind);s[n++]=';';}
	n+=fmtint(s+n,a);s[n++]=';';
	n+=fmtint(s+n,b);s[n++]=end;
	for(int k=0;k<n;k++)enqueue(q,(uchar)s[k]);
}
static void send_size(struct window*q){
	struct mxwinsize size={rows(q),cols(q),0,0};
	struct vt*v=&q->vt;
	if(!size.rows)size.rows=1;
	S(PTYWIN,q->tty,&size,1);
	if(v->rows!=size.rows||v->cols!=size.cols){
		int on=v->alternate;
		v->rows=size.rows;v->cols=size.cols;
		vt_reset(v);vt_alternate(v,on);
	}
	if(q->sizereport)report(q,8,size.rows,size.cols,'t');
}
static void mousecell(struct window*q,int *x,int *y){
	int ox=mx-(q->x+TEXTX),oy=my-(q->y+TBAR+U(1));
	int px=ox<0?0:ox/CW,py=oy<0?0:oy/CH;
	int c=cols(q),r=rows(q);
	if(px>=c)px=c-1;if(py>=r)py=r-1;
	*x=px;*y=py;
}
static void sendmouse(struct window*q,int code,int release){
	int x,y;mousecell(q,&x,&y);
	char b[48];int n=0;
	b[n++]='\033';b[n++]='[';
	if(q->mousemode&2){
		b[n++]='<';n+=fmtint(b+n,code);b[n++]=';';n+=fmtint(b+n,x+1);b[n++]=';';n+=fmtint(b+n,y+1);
		b[n++]=release?'m':'M';
	}else{
		b[n++]='M';b[n++]=(char)(32+(release?3:code));b[n++]=(char)(32+x+1);b[n++]=(char)(32+y+1);
	}
	for(int k=0;k<n;k++)enqueue(q,(uchar)b[k]);
}
static void flush(struct window*q){
	while(q->paste>=0&&(q->ktail+1)%KEYQ!=q->khead){
		enqueue(q,snarf[q->paste++]);
		if(q->paste==snarflen)q->paste=-1;
	}
	while(q->khead!=q->ktail&&S(READY,q->tty,WR,0)>0){
		int n=q->ktail>q->khead?q->ktail-q->khead:KEYQ-q->khead;
		int sent=write(q->tty,q->keys+q->khead,n);
		if(sent<=0){q->khead=q->ktail;break;}q->khead=(q->khead+sent)%KEYQ;
	}
}
#define LIVES 9
#define LIFE_MAGIC 0x4145464cu
struct footer {uint magic,size,sum;char label[20];};
enum {SAVE_AUTO,SAVE_LIFE,SAVE_CLOSE};
static char lives[PATHMAX];
static int saver,savegap;
static uint savestart;
static void lifepath(char *out,const char *kind,int n){
	char name[24];int k=0;
	acc_put(name,&k,kind);k+=fmtint(name+k,n);name[k]=0;
	join(out,PATHMAX,lives,name);
}
static int exists(const char *path){struct stat st;return stat(path,&st)==0&&st.type==REG;}
static uint checksum(const uchar *p,uint n){
	uint sum=2166136261u;
	while(n--)sum=(sum^*p++)*16777619u;
	return sum;
}
static int procfile(char *out,int pid,const char *name){
	char base[20]="/proc/";
	base[6+fmtint(base+6,pid)]=0;
	return join(out,PATHMAX,base,name);
}
static int field(const char *path,const char *key){
	char *text=readfile(path,0),*p=text,*s;int n=-1;
	while(text&&(s=acc_line(&p)))if(starts(s,key))n=integer(s+len(key));
	free(text);
	return n;
}
static void pushlife(const char *from){
	char a[PATHMAX],b[PATHMAX];int n=1;
	if(!exists(from))return;
	for(;n<LIVES;n++){lifepath(a,"",n);if(!exists(a))break;}
	for(;n>1;n--){lifepath(a,"",n-1);lifepath(b,"",n);S(RENAME,a,b,0);}
	lifepath(b,"",1);S(RENAME,from,b,0);
}
static uchar *pack(struct window *q,struct footer *end){
	struct vt *v=&q->vt;
	int cells=v->rows*v->cols*sizeof(*v->cell),images=q->imagecount*sizeof(*q->images),frame=q->frame?q->framew*q->frameh:0;
	uint size=sizeof(*q)+cells+images+frame,at=0;
	for(int row=q->firstrow;row<=q->bottom;row++)size+=sizeof(uint)+q->length[row%q->depth]*sizeof(struct vtcell);
	uchar *b=malloc(size+sizeof(*end));
	if(!b)return 0;
#define PACK(p,n) (copybytes(b+at,p,n),at+=(n))
	PACK(q,sizeof(*q));
	for(int row=q->firstrow;row<=q->bottom;row++){
		uint head=q->length[row%q->depth]|q->soft[row%q->depth]<<16;
		PACK(&head,sizeof(head));PACK(line(q,row),(head&0xffff)*sizeof(struct vtcell));
	}
	PACK(v->cell,cells);PACK(q->images,images);PACK(q->frame,frame);
	end->magic=LIFE_MAGIC;end->size=size;end->sum=checksum(b,size);
	PACK(end,sizeof(*end));
	return b;
}
static int unpack(struct window *q,const uchar *b,uint size){
	struct window old;uint at=sizeof(old),head;
	copybytes(&old,b,sizeof(old));
	int kept=old.bottom-old.firstrow+1,cells=old.vt.rows*old.vt.cols,frame=old.frame?old.framew*old.frameh:0,from=old.bottom-deepest()+1;
	*q=old;
	q->tty=-1;q->lines=0;q->cells=0;q->images=0;q->frame=0;q->depth=q->room=q->imagecap=0;
	q->paste=-1;q->hidden=q->settling=q->savedfg=0;q->saveat=ticks()+100*conf.autosave;
	if(from<old.firstrow)from=old.firstrow;
	if(deepen(q,clamp(kept,clamp(deepest(),1,4*(H/CH+1)),deepest()))<0||storage(q)<0)return -1;
	q->firstrow=from;
	if(q->row<from)q->row=from;
	for(int row=old.firstrow;row<=old.bottom;row++){
		if(size-at<sizeof(head))return -1;
		copybytes(&head,b+at,sizeof(head));at+=sizeof(head);
		uint n=head&0xffff;
		if(n>(uint)q->span||(size-at)/sizeof(struct vtcell)<n)return -1;
		if(row>=from){q->length[row%q->depth]=n;q->soft[row%q->depth]=head>>16;copybytes(line(q,row),b+at,n*sizeof(struct vtcell));}
		at+=n*sizeof(struct vtcell);
	}
	if(cells<0||(size-at)/sizeof(*q->cells)<(uint)cells)return -1;
	if(cells<=q->room)copybytes(q->cells,b+at,cells*sizeof(*q->cells));
	else q->vt.rows=q->vt.cols=0;
	at+=cells*sizeof(*q->cells);
	int images=q->imagecount*sizeof(*q->images);
	if(size-at!=(uint)(images+frame))return -1;
	if((images&&!(q->images=malloc(images)))||(frame&&!(q->frame=malloc(frame))))return -1;
	copybytes(q->images,b+at,images);q->imagecap=q->imagecount;
	copybytes(q->frame,b+at+images,frame);
	return 0;
}
static int store(struct window *q,int in,const char *temp,struct footer *end){
	static char buf[65536];
	int n,out,room=field("/kern/files","free_kib "),size=S(LSEEK,in,0,2)/1024;
	if((room>=0&&size>room/4)||S(LSEEK,in,0,0)<0)return -1;
	uchar *b=pack(q,end);
	S(MKDIRMODE,lives,0700,0);S(UNLINK,temp,0,0);
	if(!b||(out=S(OPENMODE,temp,WR|CREATE|EXCL,0700))<0)return -1;
	while((n=read(in,buf,sizeof(buf)))>0)if(send(out,buf,n)<0)return -1;
	if(n<0||send(out,b,end->size+sizeof(*end))<0||close(out)<0)return -1;
	int f=open("/dev/storectl",WR);
	return f<0||send(f,"sync",4)<0?-1:0;
}
static void forget(int pid){char now[PATHMAX];lifepath(now,"now.",pid);S(UNLINK,now,0,0);}
static void savewait(void){int rc;if(saver>0)wait(saver,&rc);saver=0;}
static int save(struct window *q,int kind,const char *label){
	char path[PATHMAX],temp[PATHMAX],now[PATHMAX];struct footer end={0};
	savewait();
	int in=procfile(path,q->pid,"image")<0?-1:open(path,RD);
	if(in<0)return -1;
	savestart=ticks();
	if((saver=fork())){close(in);return saver<0?-1:0;}
	for(int i=3;i<256;i++)if(i!=in)close(i);
	join(temp,sizeof(temp),lives,"new");lifepath(now,"now.",q->pid);
	copystr(end.label,sizeof(end.label),label);
	int rc=store(q,in,temp,&end);
	if(rc<0)S(UNLINK,temp,0,0);
	else if(kind==SAVE_AUTO)S(RENAME,temp,now,0);
	else pushlife(temp);
	if(kind==SAVE_CLOSE){if(rc<0)pushlife(now);else S(UNLINK,now,0,0);}
	exit(rc<0);
}
static int program(struct window *q,char *label,int cap){
	char path[PATHMAX],*text=0,*word;int fg=S(TTYGETPGRP,q->tty,0,0);
	copystr(label,cap,q->name);
	if(fg>0&&procfile(path,fg,"cmdline")==0&&(text=readfile(path,0))){
		char *s=word=text;
		for(;*s&&*s!=' '&&*s!='\n';s++)if(*s=='/')word=s+1;
		*s=0;
		if(*word)copystr(label,cap,word);
	}
	free(text);
	return fg;
}
static void ended(struct window *q,int fg){
	char now[PATHMAX];
	if(q->savedfg<=0||q->savedfg==q->pid||q->savedfg==fg)return;
	savewait();lifepath(now,"now.",q->pid);pushlife(now);
	q->savedfg=0;
}
static void autosave(void){
	char path[PATHMAX],label[20];uint now=ticks();
	if(saver>0){
		if(!S(WAITX,saver,0,1))return;
		saver=0;savegap=20*(int)(now-savestart);
	}
	for(int i=0;conf.autosave&&i<capacity;i++){
		struct window *q=windows+i;
		if(q->pid<=0||(int)(now-q->saveat)<0)continue;
		int fg=program(q,label,sizeof(label)),used=procfile(path,fg,"status")<0?-1:field(path,"cpu_ticks ");
		ended(q,fg);
		if(fg!=q->seenfg&&!q->settling){q->seenfg=fg;q->settling=1;q->saveat=now+SETTLE_TICKS;continue;}
		q->settling=0;q->saveat=now+clamp(savegap,100*conf.autosave,1<<30);
		if(!q->traffic&&fg==q->savedfg&&used==q->savedcpu)continue;
		q->traffic=0;q->savedfg=fg==q->seenfg?fg:0;q->savedcpu=used;
		save(q,SAVE_AUTO,label);
		return;
	}
}
static void retire(int i,int terminate){
	char now[PATHMAX],label[20];
	if(i<0||i>=capacity)return;
	struct window*q=windows+i;
	int at=-1;for(int z=0;z<count;z++)if(order[z]==i)at=z;
	if(at<0)return;
	if(q->pid>0&&program(q,label,sizeof(label))&&save(q,SAVE_CLOSE,label)<0){savewait();lifepath(now,"now.",q->pid);pushlife(now);}
	if(q->pid>0){int rc=0;if(terminate)S(JOBCTL,JOB_CLOSE,q->pid,0);if(wait(q->pid,&rc)>0&&(rc==126||rc==127))notice="wm: shell startup failed";q->pid=0;}
	close(q->tty);discard(q);
	if(fwdwin==i){fwdwin=-1;fwdbuttons=0;}
	for(;at+1<count;at++)order[at]=order[at+1];count--;
	if(focus==i)nextfocus();
	dirty=1;
}
static void hidewin(int i){
	if(i<0||i>=capacity||!windows[i].pid)return;
	windows[i].hidden=1;
	if(focus==i)nextfocus();
	dirty=1;
}
static void restorewin(int i){
	if(i<0||i>=capacity||!windows[i].pid)return;
	windows[i].hidden=0;
	selectwin(i);
}
static void cycle(int delta){
	int at=0;
	for(int z=0;z<count;z++)if(order[z]==focus)at=z;
	for(int j=1;j<=count;j++){
		struct window*q=windows+order[((at+delta*j)%count+count)%count];
		if(q->pid>0&&!q->hidden){selectwin(q-windows);return;}
	}
}
static void moverect(int i,int dx,int dy){
	struct window*q=windows+i;
	int x=clamp(q->x+dx,0,W-q->w),y=clamp(q->y+dy,0,H-q->h);
	if(x==q->x&&y==q->y)return;
	exposewin(q);
	q->x=x;q->y=y;
	exposewin(q);
}
static void resizewin(int i,int dx,int dy,int edges){
	struct window*q=windows+i;
	int x=q->x,y=q->y,w=q->w,h=q->h;
	if(edges&1){x+=dx;w-=dx;}
	if(edges&2){w+=dx;}
	if(edges&4){y+=dy;h-=dy;}
	if(edges&8){h+=dy;}
	if(w<minw()){if(edges&1)x=q->x+q->w-minw();w=minw();}
	if(h<minh()){if(edges&4)y=q->y+q->h-minh();h=minh();}
	if(x<0){w+=x;x=0;}
	if(y<0){h+=y;y=0;}
	if(x+w>W)w=W-x;
	if(y+h>H)h=H-y;
	if(w<minw()||h<minh())return;
	if(x==q->x&&y==q->y&&w==q->w&&h==q->h)return;
	exposewin(q);
	q->x=x;q->y=y;q->w=w;q->h=h;
	exposewin(q);
	q->sizepending=1;
}
static struct rect geometry(int i){return (struct rect){windows[i].x,windows[i].y,windows[i].w,windows[i].h};}
static uchar *lifestate(const char *path,struct footer *end){
	int fd=open(path,RD),tail=sizeof(*end);uchar *b=0;
	if(fd<0)return 0;
	if(S(LSEEK,fd,-tail,2)>=0&&read(fd,end,tail)==tail&&end->magic==LIFE_MAGIC&&end->size>=sizeof(struct window)&&end->size<1u<<30&&
	   S(LSEEK,fd,-tail-(int)end->size,2)>=0&&(b=malloc(end->size))&&
	   (readn(fd,b,end->size)!=(int)end->size||checksum(b,end->size)!=end->sum)){free(b);b=0;}
	close(fd);
	return b;
}
static int wakewin(const char *path){
	struct footer end;struct window *q;
	char *args[]={(char*)path,0};
	uchar *b=lifestate(path,&end);
	if(!b||!(q=slot())){free(b);return -1;}
	int rc=unpack(q,b,end.size),pid=q->pid;
	free(b);
	if(rc<0||start(q,path,args)<0){discard(q);return -1;}
	if(S(WAITX,q->pid,0,1)==q->pid){close(q->tty);discard(q);return -1;}
	q->pid=pid;
	place(q,geometry(q-windows));
	return 0;
}
static void wakelife(int n){
	char path[PATHMAX],life[PATHMAX],now[PATHMAX],label[20];struct footer end;struct window old;
	for(int i=0;i<capacity;i++)if(windows[i].pid>0)ended(windows+i,program(windows+i,label,sizeof(label)));
	savewait();
	for(n=n?n:1;n<LIVES;n++){lifepath(life,"",n);if(exists(life))break;}
	lifepath(life,"",n);
	uchar *b=lifestate(life,&end);
	if(!b){notice="wm: no saved window";dirty=1;return;}
	copybytes(&old,b,sizeof(old));free(b);
	join(path,sizeof(path),lives,"waking");
	if(S(RENAME,life,path,0)<0)return;
	for(int i=0;i<capacity;i++)if(windows[i].pid==old.pid)retire(i,1);
	savewait();
	if(wakewin(path)<0){pushlife(path);notice="wm: this window cannot come back";dirty=1;return;}
	lifepath(now,"now.",old.pid);S(RENAME,path,now,0);
}
static void keep(int i){
	char label[20];
	if(i<0||windows[i].pid<=0)return;
	program(windows+i,label,sizeof(label));
	notice=save(windows+i,SAVE_LIFE,label)<0?"wm: this window cannot be saved":0;dirty=1;
}
static void openlives(void){
	menucount=0;
	savewait();
	for(int n=1;n<=LIVES;n++){
		char path[PATHMAX],text[32];struct footer end;int k=0;
		lifepath(path,"",n);
		uchar *b=lifestate(path,&end);
		if(!b)continue;
		free(b);
		end.label[sizeof(end.label)-1]=0;
		k=fmtint(text,n);text[k++]=' ';copystr(text+k,sizeof(text)-k,end.label);
		menuadd(text,-1-n);
	}
	if(menucount)menuopen(S_MENU);
	else{notice="wm: no saved window";dirty=1;}
}
static int wakeall(void){
	struct dirent60 d;int n=0,f;char path[PATHMAX];
	const char *home=getenv("HOME");
	if(join(lives,sizeof(lives),home?home:"/home",".lives")<0||(f=open(lives,RD))<0)return 0;
	while(readdir(f,&d)>0){
		if(!starts(d.name,"now.")||join(path,sizeof(path),lives,d.name)<0)continue;
		if(wakewin(path)<0)pushlife(path);else n++;
	}
	close(f);
	return n;
}
static void setgeometry(struct window*q,struct rect r){
	q->x=r.x;q->y=r.y;q->w=r.w;q->h=r.h;
	q->sizepending=1;
	dirty=1;
}
static void cancelop(void){
	if(state==S_MOVEDRAG||state==S_RESIZEDRAG)setgeometry(windows+opwin,opstart);
	rubberon=0;state=S_IDLE;dirty=1;
}
static void menuaction(int item){
	if(menu[item].window<-1)wakelife(-1-menu[item].window);
	else if(item<=OP_NEW){state=S_NEW;rubberstarted=rubberon=0;}
	else if(item==OP_LIVES)openlives();
	else if(item<=OP_SAVE){state=S_PICK;pickop=item;opwin=-1;}
	else restorewin(menu[item].window);
}
static void choose(void){
	int item=menuhover,text=state==S_TEXTMENU;
	closemenu();
	if(item<0)return;
	if(text)textaction(item,menu[item].window);
	else menuaction(item);
}
static void menupress(int button,int next,int i){
	if(next==S_TEXTMENU)opentextmenu(i);
	else openmenu();
	dragbutton=button;
}
static void startdrag(int i,int button,int next){
	opwin=i;opstart=geometry(i);opx=mx;opy=my;dragbutton=button;state=next;
}
static void scrollto(struct window*q,int next){
	next=clamp(next,0,maxscroll(q));
	if(next!=q->scroll){q->scroll=next;exposewin(q);}
}
static void scrolldrag(struct window*q){
	int h=q->h-TBAR-FRAME,at=clamp(my-q->y-TBAR,0,h);
	scrollto(q,q->total-rows(q)-at*q->total/h);
}
static void sweep(int pressed,int now,int moved){
	if(pressed&&(rubberstarted||!(pressed&3))){cancelop();return;}
	if(pressed){dragbutton=pressed&1?1:2;opx=mx;opy=my;rubberstarted=rubberon=1;moved=1;}
	if(!rubberstarted)return;
	if(moved){
		rubber=(struct rect){opx<mx?opx:mx,opy<my?opy:my,(opx<mx?mx-opx:opx-mx)+1,(opy<my?my-opy:opy-my)+1};
		dirty=1;
	}
	if(now&dragbutton)return;
	int next=state,valid=rubber.w>=minw()&&rubber.h>=minh();
	state=S_IDLE;rubberon=0;dirty=1;
	if(!valid)return;
	if(next==S_NEW)newterm(rubber,0);
	else{setgeometry(windows+opwin,rubber);selectwin(opwin);}
}
static void pick(int pressed,int released){
	if(pressed){
		opwin=pressed&3?hitwindow():-1;
		if(opwin<0)cancelop();
		else if(pickop==OP_MOVE){selectwin(opwin);startdrag(opwin,pressed&1?1:2,S_MOVEDRAG);}
		return;
	}
	if(!released||opwin<0)return;
	if(hitwindow()!=opwin){cancelop();return;}
	state=S_IDLE;dirty=1;
	if(pickop==OP_DELETE)retire(opwin,1);
	else if(pickop==OP_HIDE)hidewin(opwin);
	else if(pickop==OP_SAVE)keep(opwin);
	else{state=S_RESIZEBAND;rubberstarted=rubberon=0;}
}
static void presswindow(int i,int pressed){
	struct window*q=windows+i;
	int x=mx-q->x,y=my-q->y,edges=0,current=i==focus;
	if(x<EDGE)edges|=1;
	if(x>=q->w-EDGE)edges|=2;
	if(y<EDGE)edges|=4;
	if(y>=q->h-EDGE)edges|=8;
	if(edges&&(pressed&2)){selectwin(i);startdrag(i,2,S_MOVEDRAG);return;}
	if(edges){
		selectwin(i);opedges=edges;startdrag(i,pressed&1?1:4,S_RESIZEDRAG);return;
	}
	if(y<TBAR){
		if(pressed&1){selectwin(i);startdrag(i,1,S_MOVEDRAG);}
		else if(pressed&2)menupress(2,S_MENU,0);
		return;
	}
	if((q->mousemode&1)&&x>=TEXTX){
		selectwin(i);
		fwdwin=i;fwdbuttons|=pressed;
		if(pressed&1)sendmouse(q,0,0);
		if(pressed&4)sendmouse(q,1,0);
		if(pressed&2)sendmouse(q,2,0);
		return;
	}
	if(x<FRAME+SBAR){
		selectwin(i);
		int lines=clamp((y-TBAR)/CH,1,rows(q));
		if(pressed&4){opwin=i;dragbutton=4;state=S_SCROLL;scrolldrag(q);}
		else scrollto(q,q->scroll+(pressed&1?lines:-lines));
		return;
	}
	if(pressed&2){menupress(2,S_MENU,0);return;}
	if(pressed&4){selectwin(i);menupress(4,S_TEXTMENU,i);return;}
	selectwin(i);
	if(current){
		q->anchor=q->extent=locate(q);q->selected=0;
		opwin=i;dragbutton=1;state=S_SELECT;
	}
}
static void mouse(struct mouse_event e){
	int ox=mx,oy=my;
	mx=clamp(mx+e.dx,0,W-1);my=clamp(my+e.dy,0,H-1);
	int now=e.buttons&7,pressed=now&~buttons,released=buttons&~now,moved=mx!=ox||my!=oy;
	int steps=e.wheel>0?e.wheel:-e.wheel,wheel=e.wheel>0?64:65;
	if(steps>4)steps=4;
	buttons=now;
	if(moved)pointerdirty=1;
	if(fwdwin>=0){
		struct window*q=windows+fwdwin;
		for(int k=0;k<steps;k++)sendmouse(q,wheel,0);
		int r=released&fwdbuttons;
		if(r&1)sendmouse(q,0,1);
		if(r&4)sendmouse(q,1,1);
		if(r&2)sendmouse(q,2,1);
		fwdbuttons&=~released;
		if(fwdbuttons&&moved)sendmouse(q,32+(fwdbuttons&1?0:fwdbuttons&4?1:2),0);
		if(!fwdbuttons)fwdwin=-1;
		return;
	}
	struct window*q=windows+opwin;
	switch(state){
	case S_LOGIN:if(pressed)loginclick();break;
	case S_IDLE:{
		int i=hitwindow();
		if(steps&&i>=0){
			if((windows[i].mousemode&1)&&my>=windows[i].y+TBAR)for(int k=0;k<steps;k++)sendmouse(windows+i,wheel,0);
			else scrollto(windows+i,windows[i].scroll+e.wheel*3);
		}
		if(!pressed)break;
		if(i>=0)presswindow(i,pressed);
		else if(pressed&2)menupress(2,S_MENU,0);
		break;}
	case S_MENU:case S_TEXTMENU:
		if(pressed&&dragbutton){closemenu();break;}
		if(pressed)dragbutton=pressed;
		if((now|released)&dragbutton){
			int inside=mx>=menux&&mx<menux+menuw&&my>=menuy+U(1)&&my<menuy+menuh-U(1);
			int hover=inside?(my-menuy-U(1))/menurow:-1;
			if(hover!=menuhover){menuhover=hover;expose(menux,menuy,menuw,menuh);}
		}
		if(released&dragbutton)choose();
		break;
	case S_NEW:case S_RESIZEBAND:sweep(pressed,now,moved);break;
	case S_PICK:pick(pressed,released);break;
	case S_MOVEDRAG:case S_RESIZEDRAG:
		if(pressed&~dragbutton){cancelop();break;}
		if(state==S_MOVEDRAG){
			int x=clamp(opstart.x+mx-opx,0,W-q->w),y=clamp(opstart.y+my-opy,0,H-q->h);
			moverect(opwin,x-q->x,y-q->y);
		}else if(moved){resizewin(opwin,mx-opx,my-opy,opedges);opx=mx;opy=my;}
		if(!(now&dragbutton))state=S_IDLE;
		break;
	case S_SELECT:{
		struct pos at=locate(q);
		if(at.row!=q->extent.row||at.col!=q->extent.col){
			q->extent=at;q->selected=before(at,q->anchor)||before(q->anchor,at);exposewin(q);
		}
		if(pressed&4){snarfselection(q);menupress(4,S_TEXTMENU,opwin);break;}
		if(!(now&1))state=S_IDLE;
		break;}
	case S_SCROLL:
		scrolldrag(q);
		if(!(now&4))state=S_IDLE;
		break;
	}
}

static void keyboard(int kb){
	int want=state==S_IDLE&&focus>=0&&windows[focus].keymode?focus:-1;
	if(want==keywin)return;
	if(keywin>=0&&windows[keywin].keymode)enqueue(windows+keywin,0xff);
	if((want<0)!=(keywin<0))write(kb,want<0?"0":"2",1);
	keywin=want;chord=0;
}
static void keymenu(int k){
	if(state==S_LOGIN){loginkey(k);return;}
	if(state==S_MENU||state==S_TEXTMENU){
		if(k==KEY_UP||k==KEY_DOWN){
			menuhover=menuhover<0?(k==KEY_DOWN?0:menucount-1):(menuhover+(k==KEY_DOWN?1:menucount-1))%menucount;
			dirty=1;
		}else if(k=='\n')choose();
		else if(k==27)closemenu();
		return;
	}
	if(k==27)cancelop();
}
static void nudge(int dir,int resize){
	static const signed char dx[]={0,0,-1,1},dy[]={-1,1,0,0};
	if(focus<0)return;
	if(resize)resizewin(focus,U(12)*dx[dir],U(12)*dy[dir],2|8);
	else moverect(focus,U(12)*dx[dir],U(12)*dy[dir]);
}
static void bindingaction(struct binding *b){
	switch(b->action){
	case BA_TERM:case BA_LAUNCH:{struct rect r;cascaderect(&r);newterm(r,b->program);break;}
	case BA_CLOSE:retire(focus,1);break;
	case BA_HIDE:hidewin(focus);break;
	case BA_NEXT:cycle(1);break;
	case BA_PREV:cycle(-1);break;
	case BA_MENU:menupress(0,S_MENU,0);break;
	case BA_UP:case BA_DOWN:case BA_LEFT:case BA_RIGHT:nudge(b->action-BA_UP,0);break;
	case BA_RUP:case BA_RDOWN:case BA_RLEFT:case BA_RRIGHT:nudge(b->action-BA_RUP,1);break;
	case BA_RELOAD:reloadpending=1;break;
	case BA_QUIT:running=0;break;
	case BA_SAVE:keep(focus);break;
	case BA_WAKE:wakelife(0);break;
	}
}
static int shortcut(uchar k){
	if(conf.bind[k].action){bindingaction(conf.bind+k);return 1;}
	if(k>=KEY_WM_BIND_BASE&&k<KEY_WM_BIND_BASE+74)return 1;
	if(k>=KEY_WM_UP&&k<=KEY_WM_RIGHT){nudge(k-KEY_WM_UP,0);return 1;}
	if(k>=KEY_WM_RESIZE_UP&&k<=KEY_WM_RESIZE_RIGHT){nudge(k-KEY_WM_RESIZE_UP,1);return 1;}
	return 0;
}
static int keycode(const char *s,int shifted){
	if(eq(s,"enter"))return KEY_WM_BIND_BASE+36+(shifted?37:0);
	if(eq(s,"left"))return shifted?KEY_WM_RESIZE_LEFT:KEY_WM_LEFT;
	if(eq(s,"right"))return shifted?KEY_WM_RESIZE_RIGHT:KEY_WM_RIGHT;
	if(eq(s,"up"))return shifted?KEY_WM_RESIZE_UP:KEY_WM_UP;
	if(eq(s,"down"))return shifted?KEY_WM_RESIZE_DOWN:KEY_WM_DOWN;
	if(len(s)==1&&s[0]>='a'&&s[0]<='z')return KEY_WM_BIND_BASE+s[0]-'a'+(shifted?37:0);
	if(len(s)==1&&s[0]>='0'&&s[0]<='9')return KEY_WM_BIND_BASE+26+s[0]-'0'+(shifted?37:0);
	return -1;
}
static int actioncode(const char *s){
	if(eq(s,"reload"))return BA_RELOAD;if(eq(s,"quit"))return BA_QUIT;if(eq(s,"none"))return BA_NONE;
	if(eq(s,"terminal")||eq(s,"new"))return BA_TERM;if(eq(s,"close")||eq(s,"delete"))return BA_CLOSE;if(eq(s,"hide")||eq(s,"minimize"))return BA_HIDE;
	if(eq(s,"menu"))return BA_MENU;if(eq(s,"save"))return BA_SAVE;if(eq(s,"wake"))return BA_WAKE;
	if(eq(s,"focus-next"))return BA_NEXT;if(eq(s,"focus-prev"))return BA_PREV;
	if(eq(s,"move-up"))return BA_UP;if(eq(s,"move-down"))return BA_DOWN;if(eq(s,"move-left"))return BA_LEFT;if(eq(s,"move-right"))return BA_RIGHT;
	if(eq(s,"resize-up"))return BA_RUP;if(eq(s,"resize-down"))return BA_RDOWN;if(eq(s,"resize-left"))return BA_RLEFT;if(eq(s,"resize-right"))return BA_RRIGHT;
	return -1;
}
static int bindkey(char *key,const char *value){
	char *p=key+5,*name=0;int shift=0,super=0;
	while(*p){char *part=p;while(*p&&*p!='+')p++;int last=!*p;if(!last)*p++=0;
		if(eq(part,"super")){if(super)return -1;super=1;}
		else if(eq(part,"shift")){if(shift)return -1;shift=1;}
		else if(last){if(name)return -1;name=part;}
		else return -1;
	}
	if(!super||!name||!*name)return -1;int code=keycode(name,shift);if(code<0)return -1;
	int action=actioncode(value);const char *program=0;
	if(starts(value,"launch:/")){action=BA_LAUNCH;program=value+7;}
	if(action<0)return -1;
	conf.bind[code]=(struct binding){action,program};return 0;
}
static void usage(int fd){
	put(fd,"usage: wm [--defaults|--login] [-r auto|WIDTHxHEIGHT] [-s auto|N] [-w NAME|#RRGGBB|/path.ppm]\n");
}
static int parsemode(const char *s){
	int v[2]={0,0};
	if(eq(s,"auto")){conf.w=conf.h=0;return 0;}
	for(int i=0;i<2;i++){
		const char *p=s;
		while(*p>='0'&&*p<='9'&&v[i]<10000)v[i]=v[i]*10+*p++-'0';
		if(p==s||*p!=(i?0:'x'))return -1;
		s=p+1;
	}
	if(v[0]<320||v[1]<200||v[0]>9999||v[1]>9999)return -1;
	conf.w=v[0];conf.h=v[1];return 0;
}
static int autonumber(const char *s,int hi,int *out){
	int n=eq(s,"auto")?0:integer(s);
	if(n<0||n>hi||(!n&&*s!='a'))return -1;
	*out=n;return 0;
}
static int configkey(char *k,char *v){
	if(starts(k,"bind."))return bindkey(k,v);
	if(eq(k,"font")||eq(k,"font.terminal"))return (conf.termfont=fontnamed(v))<0?-1:0;
	if(eq(k,"font.ui"))return (conf.uifont=fontnamed(v))<0?-1:0;
	if(eq(k,"font.terminal.scale"))return autonumber(v,16,&conf.termscale);
	if(eq(k,"resolution"))return parsemode(v);
	if(eq(k,"scale"))return autonumber(v,16,&conf.scale);
	if(eq(k,"scrollback"))return *v=='a'?-1:autonumber(v,10000000,&conf.scrollback);
	if(eq(k,"autosave"))return eq(v,"off")?conf.autosave=0:*v=='a'?-1:autonumber(v,86400,&conf.autosave);
	if(eq(k,"autostart")||eq(k,"login"))return eq(v,"yes")||eq(v,"no")?0:-1;
	if(eq(k,"startup")){conf.startup=v;return v[0]=='/'?0:-1;}
	if(eq(k,"wallpaper"))return setwall(v);
	if(eq(k,"wallpaper.scale")){
		static const char *const modes[]={"stretch","fit","fill","center","tile"};
		for(int i=0;i<5;i++)if(eq(v,modes[i])){conf.wallmode=i;return 0;}
		return -1;
	}
	uchar (*color)[3]=conf.palette.rgb;
	if(eq(k,"color.background"))return rgb(v,color[WHITE]);
	if(eq(k,"color.text"))return rgb(v,color[BLACK]);
	if(eq(k,"color.active")){conf.ownactive=1;return rgb(v,color[ACTIVE]);}
	if(eq(k,"color.border"))return rgb(v,color[BORDER]);
	if(!eq(k,"color.frame")||rgb(v,color[FACE])<0)return -1;
	conf.ownframe=1;setframe(color);
	return 0;
}
static char message[PATHMAX+48];
static int invalid(const char *path,int row){
	int n=0;
	acc_put(message,&n,path);
	if(row){message[n++]=':';n+=fmtint(message+n,row);}
	acc_put(message,&n,row?": invalid setting":": not readable");message[n]=0;
	return -1;
}
static int config(const char *path,int optional,char **text){
	struct stat st;char *p,*k,*v;int n;
	if(stat(path,&st)<0)return optional?0:invalid(path,0);
	if(st.type!=REG||!(*text=p=readfile(path,&n)))return invalid(path,0);
	if(len(p)!=n)return invalid(path,1);
	for(int row=1;*p;row++){
		int got=confline(&p,&k,&v);
		if(got<0||(got&&configkey(k,v)<0))return invalid(path,row);
	}
	return 0;
}
static int optc;
static char **optv;
static int options(void){
	for(int i=1;i<optc;i+=2){
		char *o=optv[i],*v=optv[i+1];
		if(i+1==optc||(eq(o,"-r")?parsemode(v):eq(o,"-s")?autonumber(v,16,&conf.scale):eq(o,"-w")?setwall(v):-1)<0)return -1;
	}
	return 0;
}
static int load(void){
	static char path[PATHMAX];
	const char *home=borrowed?login.who.home:getenv("HOME");
	int rc=0;
	conf=defaults;
	if(plainlook)return 0;
	if(config("/etc/wm.conf",0,conf.text)<0)return -1;
	if(state==S_LOGIN&&!borrowed)return 0;
	if(borrowed)become(&login.who);
	if(join(path,sizeof(path),home?home:"/home",".wmrc")==0)rc=config(path,1,conf.text+1);
	if(borrowed)become(0);
	return rc;
}
static void drop(struct settings *old){free(old->text[0]);free(old->text[1]);}
static const char *apply(int fb){
	struct stat st;
	int font=conf.uifont!=AUTO?conf.uifont:!plainlook&&stat("/usr/share/fonts/fixedsys.mxf",&st)==0?FIXEDSYS:CONSOLE,oldw=W,oldh=H;
	if(loadface(&ui,font,0)<0||loadface(&term,conf.termfont==AUTO?CONSOLE:conf.termfont,1)<0)
		return "selected NT font missing or invalid; import original FON files on host";
	free(pixels);free(under);pixels=under=0;
	W=conf.w?conf.w:(int)screen.width;H=conf.w?conf.h:(int)screen.height;
	if(!conf.w){void *spare=malloc(3*W*H);if(!spare){W=640;H=480;}free(spare);}
	scale=conf.scale?conf.scale:W>=3840?3:W>=2560?2:1;
	termscale=conf.termscale?conf.termscale:scale;
	if(W/scale<320||H/scale<200||H<minh()||W<minw())return "scale too large for this resolution";
	COLS=W/CW;palette=conf.palette;matchwall();colorcube(0);
	if(loadwall()<0)return "invalid or unreadable wallpaper";
	pixels=malloc(W*H);under=malloc(UNDER_W*UNDER_H);
	if(!pixels||!under)return "insufficient memory for selected resolution";
	if(W!=oldw||H!=oldh){
		struct fbconfig mode={(uint)W,(uint)H,0};
		if(write(fb,&mode,sizeof(mode))!=sizeof(mode)){W=0;return "display rejected selected resolution";}
		mx=oldw?clamp(mx,0,W-1):W/2;my=oldh?clamp(my,0,H-1):H/2;
	}
	if(write(fb,&palette,sizeof(palette))!=sizeof(palette))return "palette rejected";
	for(int i=0;i<capacity;i++){
		struct window*q=windows+i;
		if(q->pid<=0)continue;
		if(storage(q)<0)return "insufficient memory for the windows";
		setgeometry(q,fitrect(geometry(i)));
	}
	savedcursor=0;dirty=1;
	return 0;
}
static void reload(int fb){
	struct settings old=conf;
	const char *why=load()<0||options()<0?message:apply(fb);
	reloadpending=0;notice=why;dirty=1;
	if(!why){
		for(int i=0;!conf.autosave&&i<capacity;i++)if(windows[i].pid>0)forget(windows[i].pid);
		drop(&old);return;
	}
	drop(&conf);conf=old;
	if(apply(fb)){running=0;failed=1;}
}
static int fail(int fb,const char *s){
	while(count)retire(order[count-1],1);
	savewait();
	if(fb>=0)close(fb);
	put(2,"wm: ");put(2,s);put(2,"\n");return 1;
}
static void await(int kb,int ms){
	int n=2;
	polled[0]=(struct mxpollfd){kb,MPOLLIN,0};polled[1]=(struct mxpollfd){ms,MPOLLIN,0};
	for(int i=0;i<capacity;i++){
		struct window*q=windows+i;
		if(q->pid>0)polled[n++]=(struct mxpollfd){q->tty,q->khead!=q->ktail||q->paste>=0?MPOLLIN|MPOLLOUT:MPOLLIN,0};
	}
	S(POLL,polled,n,1000);
}
static int lastlogin(void){
	char *text=readfile("/etc/wm.last",0),*p=text;
	int rc=text?acc_find(acc_line(&p),~0u,&login.who):-1;
	free(text);
	return rc;
}
int main(int ac,char**av){
	int greet=ac>1&&eq(av[1],"--login");
	const char *why=0;
	plainlook=ac>1&&eq(av[1],"--defaults");
	if(plainlook||greet){ac--;av++;}
	if(greet&&S(GETCRED,0,0,0)){put(2,"wm: only root can show the login screen\n");return 1;}
	if(ac==2&&eq(av[1],"-h")){usage(1);return 0;}
	optc=ac;optv=av;
	if(greet)state=S_LOGIN;
	borrowed=greet&&lastlogin()==0;
	while(load()<0){
		drop(&conf);
		if(!borrowed){put(2,"wm: ");put(2,message);put(2,"\n");return 2;}
		borrowed=0;
	}
	if(options()<0){usage(2);return 2;}
	int kb=open("/dev/kbd",RW),ms=open("/dev/mouse",RD),fb=open("/dev/fb",RW);
	if(kb<0||ms<0||fb<0)return fail(fb,"display or input unavailable");
	if(read(fb,&screen,sizeof(screen))!=sizeof(screen))return fail(fb,"display size unavailable");
	if(makeroom()<0)return fail(fb,"out of memory");
	why=apply(fb);
	if(why&&borrowed){borrowed=0;drop(&conf);why=load()<0||options()<0?message:apply(fb);}
	if(why)return fail(fb,why);
	if(!greet&&!wakeall()){
		struct rect r;cascaderect(&r);
		if(newterm(r,conf.startup)<0)return fail(fb,"terminal unavailable");
	}
	while(running){
		for(int batch=0;batch<4&&S(READY,ms,RD,0)>0;batch++){
			struct mouse_event events[32];int n=read(ms,events,sizeof(events));
			if(n<=0)break;
			for(int j=0;j<n/(int)sizeof(events[0]);j++)mouse(events[j]);
		}
		keyboard(kb);
		char keys[64];int nk=S(READY,kb,RD,0)>0?read(kb,keys,sizeof(keys)):0;
		for(int batch=0;batch<nk;batch++){uchar k=(uchar)keys[batch];
			if(keywin>=0&&!chord){
				if(k==0xff)chord=1;
				else if(focus==keywin&&state==S_IDLE){enqueue(windows+keywin,k);windows[keywin].traffic=1;}
				continue;
			}
			chord=0;
			if(state!=S_IDLE){keymenu(k);continue;}
			if(shortcut(k))continue;
			if(focus>=0){struct window*q=windows+focus;
				if(k==3&&!q->rawmode&&S(JOBCTL,JOB_INTERRUPT,q->pid,0)>0){S(PTYWIN,q->tty,0,4);q->khead=q->ktail;q->paste=-1;continue;}
				if((k==KEY_PGUP||k==KEY_PGDN)&&!q->rawmode){
					int page=rows(q)-1;if(page<1)page=1;
					scrollto(q,q->scroll+(k==KEY_PGUP?page:-page));
					continue;
				}
				scrollto(q,0);enqueue(q,k);q->traffic=1;
			}
		}
		for(int i=0;i<capacity;i++)if(windows[i].pid>0)flush(windows+i);
		for(int i=0;i<capacity;i++){struct window*q=windows+i;
			if(q->pid<=0)continue;
			if(q->keymode&&S(TTYGETPGRP,q->tty,0,0)!=q->owner)setkeymode(q,0);
			if(S(READY,q->tty,RD,0)<=0)continue;
			char buf[4096];int n=read(q->tty,buf,sizeof(buf));
			if(n<=0){retire(i,1);continue;}
			for(int j=0;j<n;){
				int part=clamp(q->frameleft,0,n-j);
				if(!part){output(q,buf[j++]);q->changed|=!q->frame;continue;}
				copybytes(q->frame+q->framew*q->frameh-q->frameleft,buf+j,part);
				q->frameleft-=part;j+=part;q->changed|=!q->frameleft;
			}
			q->traffic=1;
		}
		autosave();
		if(running&&reloadpending)reload(fb);
		for(int i=0;i<capacity;i++)if(windows[i].pid>0&&windows[i].sizepending){send_size(windows+i);windows[i].sizepending=0;}
		int changed=0;
		for(int i=0;i<capacity;i++)changed|=windows[i].changed;
		if(running&&(dirty||changed||pointerdirty||region))draw(fb);
		if(running)await(kb,ms);
	}
	if(failed)return fail(fb,"framebuffer failed");
	while(count)retire(order[count-1],1);
	savewait();
	close(fb);
	return login.entered?session():0;
}
