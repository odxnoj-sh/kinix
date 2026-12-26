#include "platform.h"
#include "../abi.h"
#include "../font/vt.h"
#define PAGE 4096ULL
#define FB_VA (5ULL<<30)
#define TABLES 34
#define CELLS 65536
#define LINE 7680
#define CELL_W 12
#define CELL_H 22
static uint64_t directory[512] __attribute__((aligned(4096)));
static uint64_t pt[TABLES][512] __attribute__((aligned(4096)));
extern uint64_t pdpt[];
extern unsigned char _binary_build_gallant_start[];
extern unsigned char _binary_build_unicodefont_start[];
static volatile uint8_t *pixels;
int graphics;
static uint32_t width,height,pitch,depth,red,green,blue;
static uint32_t cols,rows,zoom,colors[256];
static struct vtcell *shown;
static struct vt vt;
static struct vtparser parser;
static int stale;

struct fbtag {
	uint32_t type,size;
	uint64_t addr;
	uint32_t pitch,width,height;
	uint8_t bpp,kind;
	uint16_t reserved;
	uint8_t red,red_bits,green,green_bits,blue,blue_bits;
} __attribute__((packed));

static uint32_t color(unsigned r,unsigned g,unsigned b)
{
	return r<<red | g<<green | b<<blue;
}
static void span(uint32_t col,uint32_t row,const uint32_t *line,uint32_t n)
{
	volatile uint8_t *out=pixels+(uint64_t)row*pitch+col*depth;
	if (depth==4) {
		for (uint32_t i=0;i<n;i++) ((volatile uint32_t *)out)[i]=line[i];
		return;
	}
	for (uint32_t i=0;i<n;i++,out+=3) {
		out[0]=line[i]; out[1]=line[i]>>8; out[2]=line[i]>>16;
	}
}
static void wash(void)
{
	static const uint32_t black[LINE];
	for (uint32_t row=0;row<height;row++) span(0,row,black,width);
}
static void write_combining(void)
{
	unsigned a,b,c,d;
	asm volatile("cpuid":"=a"(a),"=b"(b),"=c"(c),"=d"(d):"a"(1));
	if (!(d&(1u<<16))) return;
	asm volatile("rdmsr":"=a"(a),"=d"(d):"c"(0x277));
	a=(a&~0xff00u)|0x100;
	asm volatile("wrmsr"::"a"(a),"d"(d),"c"(0x277));
}
void framebuffer_cpu(void) { if (pixels) write_combining(); }
uint64_t framebuffer_init(const void *tag,size_t size,uint64_t limit,uint64_t *bytes)
{
	const struct fbtag *f=tag;
	if (pixels || size<sizeof(*f) || f->kind!=1 || (f->bpp!=32 && f->bpp!=24) ||
	    f->width<320 || f->height<200 || f->width>LINE || f->width>f->pitch/(f->bpp/8) ||
	    (f->bpp==32 && ((f->pitch|f->addr)&3)) || !f->addr) return 0;
	if (f->red_bits!=8 || f->green_bits!=8 || f->blue_bits!=8 ||
	    f->red>f->bpp-8 || f->green>f->bpp-8 || f->blue>f->bpp-8) return 0;
	red=f->red; green=f->green; blue=f->blue;
	if ((color(170,0,0)&color(0,170,0)) || (color(0,170,0)&color(0,0,170)) ||
	    (color(170,0,0)&color(0,0,170))) return 0;
	uint64_t len=(uint64_t)f->pitch*f->height,offset=f->addr&(PAGE-1);
	if (f->addr>=limit || len>limit-f->addr || len>TABLES*512*PAGE-offset) return 0;
	uint64_t base=f->addr-offset;
	write_combining();
	for (size_t i=0;i*PAGE<len+offset;i++) {
		pt[i/512][i%512]=(base+i*PAGE)|0x0b;
		directory[i/512]=(uintptr_t)pt[i/512]|3;
	}
	pdpt[5]=(uintptr_t)directory|3;
	asm volatile("" ::: "memory");
	pixels=(void *)(FB_VA+offset);
	width=f->width; height=f->height; pitch=f->pitch; depth=f->bpp/8;
	zoom=width>=2560 ? 2 : 1;
	cols=width/(CELL_W*zoom); rows=height/(CELL_H*zoom);
	if (rows>CELLS/cols) rows=CELLS/cols;
	for (unsigned i=0;i<256;i++) {
		uint8_t rgb[3];
		vt_rgb(i,rgb);
		colors[i]=color(rgb[0],rgb[1],rgb[2]);
	}
	vt.cols=cols; vt.rows=rows;
	wash();
	*bytes=len;
	return f->addr;
}
void framebuffer_text(void)
{
	uint32_t n=cols*rows;
	struct vtcell *cells=n ? alloc_block(3ULL*n*sizeof(*cells)) : 0;
	if (!cells) return;
	vt.screen[0]=cells; vt.screen[1]=cells+n; shown=cells+2*n;
	vt_reset(&vt);
}
static void paint(uint32_t col,uint32_t row,struct vtcell cell)
{
	const struct mxuglyph *g=cell.cp<128 ? 0 : mx_unicode_find(_binary_build_unicodefont_start,cell.cp);
	uint32_t line[2*CELL_W],half=!!(cell.attr&VT_RIGHT),paper=cell.attr&VT_BG ? colors[cell.bg] : 0;
	uint32_t ink=cell.attr&VT_FG ? colors[cell.fg<8 && (cell.attr&VT_BOLD) ? cell.fg+8 : cell.fg] :
		cell.attr&VT_BOLD ? color(255,255,255) : color(170,170,170);
	if (cell.attr&VT_INVERSE) { uint32_t swap=ink; ink=paper; paper=swap; }
	uint32_t slot=g ? 95+(g-mxu_entry(_binary_build_unicodefont_start,0))*2+half : cell.cp-32;
	const uint8_t *shape=g || (cell.cp>32 && cell.cp<127) ? _binary_build_gallant_start+slot*CELL_H*2 : 0;
	for (uint32_t j=0;j<CELL_H;j++) {
		uint32_t bits=0;
		if (j==19 && (cell.attr&VT_UNDER)) bits=0xfff0;
		else if (shape) bits=shape[j*2]<<8 | shape[j*2+1];
		else if (cell.cp>=128) bits=!j || j==CELL_H-1 ? 0xfff0 : (half ? 0 : 0x8000)|((cell.attr&VT_WIDE) && !half ? 0 : 0x10);
		for (uint32_t i=0;i<CELL_W*zoom;i++) line[i]=bits&(0x8000>>(i/zoom)) ? ink : paper;
		for (uint32_t z=0;z<zoom;z++) span(col*CELL_W*zoom,(row*CELL_H+j)*zoom+z,line,CELL_W*zoom);
	}
}
void framebuffer_flush(void)
{
	if (!stale || graphics) return;
	stale=0;
	uint32_t cursor=vt.hidden ? CELLS : vt.pen.y*cols+vt_clamp(vt.pen.x,cols);
	for (uint32_t i=0;i<rows*cols;i++) {
		struct vtcell cell=vt.cell[i];
		if (i==cursor) cell.attr^=VT_INVERSE;
		if (!__builtin_memcmp(&cell,shown+i,sizeof(cell))) continue;
		shown[i]=cell;
		paint(i%cols,i/cols,cell);
	}
}
void framebuffer_put(char c)
{
	if (!shown) return;
	vt_event(&vt,&parser,vt_parse(&parser,c));
	stale=1;
}
void framebuffer_size(uint16_t *height,uint16_t *width)
{
	if (pixels) { *height=rows; *width=cols; }
}
static uint32_t fb_w,fb_h,factor,offx,offy,palette[256];
static void fb_palette(const uchar (*rgb)[3])
{
	for (int c=0;c<256;c++) palette[c]=color(rgb[c][0],rgb[c][1],rgb[c][2]);
}
void fb_device_open(void)
{
	static const uchar grey[256][3]={{0,0,0},{208,208,208},{136,136,136},{80,80,80},
		{168,168,168},{48,48,48},{0,0,0},{255,255,255}};
	graphics=1;
	fb_w=fb_h=0;
	fb_palette(grey);
}
void fb_device_close(void)
{
	graphics=0;
	if (!pixels) return;
	wash();
	if (!shown) return;
	__builtin_memset(shown,0,(size_t)cols*rows*sizeof(*shown));
	stale=1;
}
static int fb_mode(uint32_t w,uint32_t h)
{
	if (!pixels || w<320 || h<200 || w>width || h>height) return -22;
	fb_w=w; fb_h=h;
	factor=width/w<height/h ? width/w : height/h;
	offx=(width-w*factor)/2; offy=(height-h*factor)/2;
	wash();
	return 0;
}
void fb_device_save(struct fbstate *s)
{
	s->w=fb_w; s->h=fb_h;
	__builtin_memcpy(s->palette,palette,sizeof(palette));
}
void fb_device_restore(const struct fbstate *s)
{
	fb_mode(s->w,s->h);
	__builtin_memcpy(palette,s->palette,sizeof(palette));
}
static int fb_rect(uint64_t src,struct fbrect r)
{
	static uchar in[LINE];
	static uint32_t line[LINE];
	for (uint32_t j=0;j<r.h;j++) {
		if (task_copy_in(src+(uint64_t)(r.y+j)*fb_w+r.x,in,r.w)) return -14;
		for (uint32_t i=0,k=0;i<r.w;i++)
			for (uint32_t z=0;z<factor;z++) line[k++]=palette[in[i]];
		for (uint32_t z=0;z<factor;z++) span(offx+r.x*factor,offy+(r.y+j)*factor+z,line,r.w*factor);
	}
	return 0;
}
long fb_device_read(void *buf,size_t len)
{
	struct fbinfo info={width,height,width,height};
	if (!pixels || len<sizeof(info)) return -22;
	__builtin_memcpy(buf,&info,sizeof(info));
	return sizeof(info);
}
long fb_device_write(const void *buf,size_t len)
{
	int rc=0;
	if (len==sizeof(struct fbmode) || len==sizeof(struct fbconfig)) {
		const struct fbmode *m=buf;
		if (len==sizeof(struct fbconfig) && (((const struct fbconfig *)buf)->flags&~FB_BANKED)) return -22;
		rc=fb_mode(m->width,m->height);
	} else if (len==sizeof(struct fbpalette)) {
		const struct fbpalette *p=buf;
		if (p->magic!=FB_PALETTE_MAGIC) return -22;
		fb_palette(p->rgb);
	} else if (len==sizeof(struct fbupdate)) {
		struct fbupdate u;
		__builtin_memcpy(&u,buf,sizeof(u));
		if (!fb_w || !u.count || u.count>FB_DAMAGE_MAX) return -22;
		if (!task_accessible(u.pixels,(uint64_t)fb_w*fb_h,0)) return -14;
		for (uint i=0;i<u.count;i++) {
			struct fbrect r=u.rect[i];
			if (!r.w || !r.h || r.x>=fb_w || r.y>=fb_h || r.w>fb_w-r.x || r.h>fb_h-r.y) return -22;
		}
		for (uint i=0;i<u.count && !rc;i++) rc=fb_rect(u.pixels,u.rect[i]);
	} else if (fb_w && len==(uint64_t)fb_w*fb_h) {
		rc=fb_rect((uintptr_t)buf,(struct fbrect){0,0,fb_w,fb_h});
	} else return -22;
	return rc ? rc : (long)len;
}
