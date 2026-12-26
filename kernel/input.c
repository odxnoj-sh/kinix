#include "k.h"

int kbd_available, hasmouse;
static int super, mousewheel;

static int kbdwait(void)
{
	for (int i = 0; i < 100000; i++) {
		int s = in(0x64);
		if (s == 0xff)
			return -1;
		if (!(s & 2))
			return 0;
	}
	return -1;
}

static int reply(int aux)
{
	for (int i = 0; i < 100000; i++) {
		int s = in(0x64);
		if (!(s & 1))
			continue;
		int b = in(0x60);
		if ((s & 32) == aux)
			return b;
	}
	return -1;
}
static int command(int aux, int c)
{
	for (int tries = 0, b = 0xfe; tries < 3 && b == 0xfe; tries++) {
		if (aux) {
			if (kbdwait() < 0)
				return 0;
			out(0x64, 0xd4);
		}
		if (kbdwait() < 0)
			return 0;
		out(0x60, c);
		for (int i = 0; i < 64 && (b = reply(aux)) >= 0 && b != 0xfe; i++)
			if (b == 0xfa)
				return 1;
	}
	return 0;
}
static int kbdcmd(int c)
{
	return command(0, c);
}

static int keyboard(void)
{
	if (in(0x64) == 0xff)
		return -1;
	if (kbdwait() < 0)
		return -1;
	out(0x64, 0xad);
	if (kbdwait() < 0)
		return -1;
	out(0x64, 0xa7);
	for (int i = 0; i < 32 && (in(0x64) & 1); i++)
		in(0x60);
	if (kbdwait() < 0)
		return -1;
	out(0x64, 0x20);
	int cfg = reply(0);
	if (cfg < 0 || cfg == 0xff)
		return -1;
	if (kbdwait() < 0)
		return -1;
	out(0x64, 0x60);
	if (kbdwait() < 0)
		return -1;
	out(0x60, (cfg | 0x43) & ~0x30);
	if (kbdwait() < 0)
		return -1;
	out(0x64, 0xae);
	kbdcmd(0xf5);
	if (!kbdcmd(0xf4))
		return -1;
	return 0;
}

#define MOUSEQ 128u
static struct mouse_event mouseq[MOUSEQ];static unsigned mr,mw;
static struct {
 int width,crc,clickpad,stick;
 int fingers,known,x[5],y[5];
 int dx,dy,wheel,buttons,stickbuttons;
 int most,travel;uint down;
} pad;
static int mousecmd(int c){return command(32,c);}
static int mousestatus(uchar *r){
 if(!mousecmd(0xe9))return 0;
 for(int i=0;i<3;i++){int b=reply(32);if(b<0)return 0;r[i]=b;}
 return 1;
}
static int padquery(int query,uchar *r){
 if(!mousecmd(0xe6))return 0;
 for(int i=6;i>=0;i-=2)if(!mousecmd(0xe8)||!mousecmd(query>>i&3))return 0;
 return mousestatus(r);
}
static int elantech(void){
 static const uchar knock[]={0xf5,0xe6,0xe6,0xe6},absolute[]={0xf8,0,0xf8,7,0xf8,0,0xf8,1,0xe6};
 uchar r[3];
 for(uint i=0;i<sizeof(knock);i++)if(!mousecmd(knock[i]))return 0;
 if(!mousestatus(r)||r[0]!=0x3c||r[1]!=3||(r[2]!=0xc8&&r[2]!=0))return 0;
 if(!padquery(1,r)||(r[0]&15)<6)return 0;
 pad.crc=r[1]&0x40;pad.clickpad=r[1]&0x10;
 if(!padquery(2,r))return 0;
 pad.stick=r[0]&0x80;
 if(!padquery(0,r))return 0;
 int width=(r[0]&15)<<8|r[1];
 if(width<500)return 0;
 for(uint i=0;i<sizeof(absolute);i++)if(!mousecmd(absolute[i]))return 0;
 pad.width=width;
 return 1;
}
static void mouseinit(void){
 if(kbdwait()<0)return;
 out(0x64,0xa8);
 if(!mousecmd(0xf6))return;
 int found=0;
 for(int i=0;i<3&&!found;i++)found=elantech();
 if(found){hasmouse=mousecmd(0xf4)?2:0;return;}
 if(!mousecmd(0xf6))return;
 if(mousecmd(0xf3)&&mousecmd(200)&&mousecmd(0xf3)&&mousecmd(100)&&mousecmd(0xf3)&&mousecmd(80)&&mousecmd(0xf2)){
  int id=reply(32);
  mousewheel=id==3||id==4;
 }
 if(mousecmd(0xf3))mousecmd(200);
 hasmouse=mousecmd(0xf4);
}
static int compatible(int a,int b){return !a||!b||((a<0)==(b<0));}
static int mergeable(struct mouse_event a,struct mouse_event b){
 return a.buttons==b.buttons&&a.wheel==b.wheel&&compatible(a.dx,b.dx)&&compatible(a.dy,b.dy)
  &&a.dx+b.dx>=-4096&&a.dx+b.dx<=4096&&a.dy+b.dy>=-4096&&a.dy+b.dy<=4096;
}
static void mousepush(struct mouse_event e){
 if(mr!=mw){struct mouse_event *last=&mouseq[(mw-1)%MOUSEQ];
  if(mergeable(*last,e)){last->dx+=e.dx;last->dy+=e.dy;last->wheel+=e.wheel;return;}}
 if(mw-mr==MOUSEQ){
  unsigned i=mr;
  while(i+1!=mw&&mouseq[i%MOUSEQ].buttons!=mouseq[(i+1)%MOUSEQ].buttons)i++;
  if(i+1!=mw){
   for(unsigned j=i;j+1!=mw;j++)mouseq[j%MOUSEQ]=mouseq[(j+1)%MOUSEQ];
   mw--;
  }else mr++;
 }
 mouseq[mw++%MOUSEQ]=e;
}
void mousemove(int dx,int dy,int buttons,int wheel){mousepush((struct mouse_event){dx,dy,buttons|(super?MOUSE_SUPER:0),wheel});}
static uchar packet[6];static int packetcount;static uint packettime;
static int padcount(int bits){int n=0;for(;bits;bits&=bits-1)n++;return n;}
static int padbutton(int fingers){return fingers>2?4:fingers==2?2:1;}
static int padstick(void){return pad.stick&&(packet[3]&15)==6;}
static int padvalid(void){
 if(!padstick())return pad.crc?!(packet[3]&8):(packet[3]&0x1c)==0x10;
 return !(packet[0]&0xc8)&&packet[1]==(packet[3]&16)<<3&&packet[2]==(packet[3]&32)<<2&&(packet[3]^(packet[0]&0x30))==0x36;
}
static void padfingers(int fingers){
 int was=pad.fingers;
 if(fingers==was)return;
 pad.fingers=fingers;pad.known&=fingers;
 pad.dx=pad.dy=pad.wheel=0;
 if(!was){pad.down=ticks;pad.most=pad.travel=0;}
 if(padcount(fingers)>pad.most)pad.most=padcount(fingers);
 if(!fingers&&!pad.buttons&&(uint)(ticks-pad.down)<20&&pad.travel<pad.width/20){
  mousemove(0,0,padbutton(pad.most)|pad.stickbuttons,0);
  mousemove(0,0,pad.stickbuttons,0);
 }
}
static void padmove(int dx,int dy){
 int x=0,y=0,wheel=0,step=pad.width/20;
 pad.travel+=(dx<0?-dx:dx)+(dy<0?-dy:dy);
 if(pad.buttons||padcount(pad.fingers)<2){
  pad.dx+=dx*1200;pad.dy+=dy*1200;
  x=pad.dx/pad.width;y=pad.dy/pad.width;
  pad.dx-=x*pad.width;pad.dy-=y*pad.width;
 }else if(padcount(pad.fingers)==2){
  pad.wheel+=dy;wheel=pad.wheel/step;pad.wheel-=wheel*step;
 }
 if(x||y||wheel)mousemove(x,-y,pad.buttons|pad.stickbuttons,wheel);
}
static void padpacket(void){
 if(padstick()){
  if(packet[4]==0x80||packet[5]==0x80||packet[1]>>7==packet[4]>>7||packet[2]>>7==packet[5]>>7)return;
  pad.stickbuttons=packet[0]&7;
  mousemove(packet[4]-256+(packet[1]<<1),256-(packet[2]<<1)-packet[5],pad.buttons|pad.stickbuttons,0);
  return;
 }
 int type=packet[3]&3,dx=0,dy=0;
 if(type==0)padfingers(packet[1]&31);
 int pressed=packet[0]&3;
 if(!pad.clickpad||!pressed||!pad.buttons){
  if(pad.clickpad&&pressed)pressed=padbutton(padcount(pad.fingers));
  if(pressed!=pad.buttons){pad.buttons=pressed;pad.travel=pad.width;mousemove(0,0,pressed|pad.stickbuttons,0);}
 }
 if(type==1){
  int id=(packet[3]>>5)-1,x=(packet[1]&15)<<8|packet[2],y=(packet[4]&15)<<8|packet[5];
  if(id<0||id>4)return;
  if(pad.known&1<<id){dx=x-pad.x[id];dy=y-pad.y[id];}
  pad.known|=1<<id;pad.x[id]=x;pad.y[id]=y;
 }else if(type==2){
  int weight=packet[0]&16?5:1;
  for(int n=0;n<6;n+=3){
   int id=(packet[n]>>5)-1,x=weight*(signed char)packet[n+1],y=weight*(signed char)packet[n+2];
   if(id<0||id>4)continue;
   pad.x[id]+=x;pad.y[id]+=y;dx+=x;dy+=y;
  }
 }
 if(dx||dy)padmove(dx,dy);
}
static void padbyte(int b){
 if(!packetcount&&(b&8))return;
 packettime=ticks;packet[packetcount++]=b;
 if(packetcount==4&&!padvalid())packetcount=0;
 if(packetcount<6)return;
 packetcount=0;
 padpacket();
}
static void mousebyte(int b){
 if(packetcount&&(uint)(ticks-packettime)>10)packetcount=0;
 if(pad.width){padbyte(b);return;}
 if(!packetcount&&!(b&8))return;
 packettime=ticks;packet[packetcount++]=b;
 if(packetcount!=(mousewheel?4:3))return;
 packetcount=0;
 int x=packet[1]-(packet[0]&16?256:0),y=packet[2]-(packet[0]&32?256:0);
 if(packet[0]&64)x=packet[0]&16?-255:255;
 if(packet[0]&128)y=packet[0]&32?-255:255;
 int wheel=0;
 if(mousewheel){wheel=(signed char)((packet[3]&15)<<4)>>4;wheel=-wheel;}
 mousemove(x,-y,packet[0]&7,wheel);
}
int mouseread(void*d,uint n){
 if(n<sizeof(struct mouse_event))return -1;
 if(mr==mw)return retry();
 uint done=0;while(mr!=mw&&n-done>=sizeof(struct mouse_event)){
  memcpy((char*)d+done,&mouseq[mr++%MOUSEQ],sizeof(struct mouse_event));done+=sizeof(struct mouse_event);
 }return done;
}
void inputinit(void)
{
	kbd_available = !keyboard();
	if (kbd_available)
		mouseinit();
}

static uchar keys[128];
static uint kr, kw;
int rawkeys;
static int shift,ctrl,caps,extended;
static uchar wmheld[128],extheld[128];
static int wmkey(int c,int shifted){
	int n=-1;
	if(c>='a'&&c<='z')n=c-'a';else if(c>='0'&&c<='9')n=26+c-'0';else if(c=='\n')n=36;
	return n<0?0:KEY_WM_BIND_BASE+n+(shifted?37:0);
}
static void rawpush(int c)
{
	if (kw - kr < 128)
		keys[kw++ % 128] = (uchar)c;
}
static void keypush(int c)
{
	if (rawkeys == 2)
		rawpush(0xff);
	rawpush(c);
}
static int passkey(int k)
{
	int c = k & 127, modifier = c == 0x1d || (!extended && (c == 42 || c == 54));
	if (k == 0xe0 || (extended && (c == 0x5b || c == 0x5c)) || (super && !(k & 128))
	    || (extended ? extheld : wmheld)[c])
		return 0;
	if (extended)
		rawpush(0xe0);
	rawpush(k);
	if (!modifier)
		extended = 0;
	return !modifier;
}
void kbdraw(int on)
{
	if(!on&&!rawkeys)return;
	if((on|rawkeys)==2){rawkeys=on;kr=kw;return;}
	rawkeys=on;kr=kw;shift=ctrl=extended=super=0;
	memset(wmheld,0,sizeof(wmheld));memset(extheld,0,sizeof(extheld));
}
void keybyte(int k)
{
	static const char normal[] =
	    "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'\140\0\\zxcvbnm,./\0*\0 ";
	static const char shifted[] =
	    "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";

	if(rawkeys==1){rawpush(k);return;}
	if(rawkeys==2&&passkey(k))return;
	if(k==0xe0){extended=1;return;}
	if(extended){
		extended=0;
		if((k&127)==0x5b||(k&127)==0x5c){int bit=(k&127)==0x5b?1:2;if(k&128)super&=~bit;else super|=bit;return;}
		if((k&127)==0x1d){if(k&128)ctrl&=~2;else ctrl|=2;return;}
		if(k&128){extheld[k&127]=0;return;}
        if(extheld[k]&&!(super&&shift&&graphics&&(k==0x48||k==0x50||k==0x4b||k==0x4d)))return;
		int c=-1;
		switch(k){
		case 0x48:c=KEY_UP;break;case 0x50:c=KEY_DOWN;break;
		case 0x4b:c=KEY_LEFT;break;case 0x4d:c=KEY_RIGHT;break;
		case 0x47:c=KEY_HOME;break;case 0x4f:c=KEY_END;break;
		case 0x49:c=KEY_PGUP;break;case 0x51:c=KEY_PGDN;break;
		case 0x53:c=KEY_DEL;break;case 0x52:c=KEY_INS;break;
		case 0x1c:c='\n';break;
		}
        if(super&&graphics){
            int code=0;
            switch(c){case KEY_UP:code=KEY_WM_UP;break;case KEY_DOWN:code=KEY_WM_DOWN;break;
            case KEY_LEFT:code=KEY_WM_LEFT;break;case KEY_RIGHT:code=KEY_WM_RIGHT;break;
            case '\n':code=KEY_WM_NEW;break;}
            if(code){
                if(shift&&code>=KEY_WM_UP&&code<=KEY_WM_RIGHT)code=KEY_WM_RESIZE_UP+(code-KEY_WM_UP);
                extheld[k]=1;keypush(code);
            }return;
        }
		if(c>=0)keypush(c);
		return;
	}
	if(k==0x1d){ctrl|=1;return;}
	if(k==0x9d){ctrl&=~1;return;}
	if ((k & 127) == 42 || (k & 127) == 54) {
		int bit=(k&127)==42?1:2;
		if(k&128)shift&=~bit;else shift|=bit;
		return;
	}
	if(k&128){wmheld[k&127]=0;return;}
	if(k>=(int)sizeof(normal)||wmheld[k])return;
	if(super&&graphics){
		int code=wmkey(normal[k],shift!=0);
		if(code){wmheld[k]=1;keypush(code);return;}
		code=0;
		switch(normal[k]){
		case '\n':code=KEY_WM_NEW;break;case 'q':code=KEY_WM_CLOSE;break;
		case 'm':code=KEY_WM_MIN;break;case 'f':code=KEY_WM_MAX;break;
		case 'j':code=KEY_WM_NEXT;break;case 'k':code=KEY_WM_PREV;break;case 't':code=KEY_WM_FLOAT;break;
		}
		if(code&&!wmheld[k]){wmheld[k]=1;keypush(code);}
		return;
	}
	if(k==0x3a){caps^=1;wmheld[k]=1;return;}
	if(ctrl&&normal[k]==' '){keypush(0);return;}
	int letter=normal[k]>='a'&&normal[k]<='z';
	if(ctrl&&letter){keypush(normal[k]-'a'+1);return;}
	if (normal[k] && kw - kr < 128)
		keypush((!shift != !(caps && letter) ? shifted : normal)[k]);
}

void keyirq(void){
 if(!kbd_available)return;
 for(int i=0;i<32;i++){
  int status=in(0x64);if(!(status&1))break;
  int b=in(0x60);
  if(status&0xc0){if(status&32)packetcount=0;continue;}
  if(status&32)mousebyte(b);else keybyte(b);
 }
}
int keyready(void){return kr!=kw;}
int mouseready(void){return mr!=mw;}
int keyget(void){return kr==kw?-1:keys[kr++%128];}
int keybreak(void){return kr!=kw&&!rawkeys&&keys[kr%128]==3;}
int dropbreak(void)
{
	for(uint i=kr;i!=kw&&!rawkeys;i++)if(keys[i%128]==3){kr=i+1;return 1;}
	return 0;
}
