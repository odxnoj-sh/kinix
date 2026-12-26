#include "u.h"
#include "../font/unicode.h"

#define NWIN 64
#define PATHW 192
#define OUTROWS 50000
#define OUTWIDTH 4096
#define PIPE_MAX 4096

enum { W_FILE, W_OUT };
enum { U_INS, U_DEL };

struct uop { int kind,row,col,len,off,with; };
struct row { char *s; int n,room,cells; };
struct store { struct store *next; int used,size; };
struct win {
	int used,kind;
	struct row *rows;
	int nrows,rowcap;
	struct store *store;
	char *text;
	char name[PATHW],dir[PATHW],tag[64];
	int row,col,scroll;
	int hassel,sr,sc,er,ec;
	int tagsel,tags,tage;
	struct uop *ops;
	int undon,opn,opcap,undocap;
	char *undodata;
	int modified,warned,top;
	int mark,mr,mc;
	int outfd,pid;
};
struct cell { ushort cp; uchar attr; uchar skip; };

static struct win wins[NWIN];
static int nwins,active=-1;
static int rows=24,cols=80,sized;
static int pane_y[NWIN],pane_h[NWIN];
static char *snarf,*selbuf,*searchbuf,*picked;
static int snarf_len,snarfcap,selcap,searchcap,pickedcap;
static char cwd[PATHW];
static const char *notice;
static struct cell *screen,*shown;
static int selwin=-1,seltag,selanchor,selmoved,seldrag,selarow,selacol,selx;
static int quit,redraw=1,fullredraw=1;
static int renaming,big,leaving,alone=1;
static char renamebuf[PATHW],order[PATHW];
static int renamelen,renamepos;
static const char *const asks[]={"","rename: ","order: "};
static uchar inbuf[1024];
static int inlen;
static int hitpos(struct win*q,int px,int py,int*orow,int*ocol);
static void launch(const char*dir,const char*file,const char*cmd,const char*name,int in,int top);

static int path_join(char*out,int cap,const char*base,const char*name){
	if(!name||!*name||cap<2)return -1;
	int n=0;
	if(name[0]=='/'){
		while(name[n]){
			if(n>=cap-1)return -1;
			out[n]=name[n];n++;
		}
	}else{
		if(base&&base[0]){
			int b=0;
			while(base[b]){
				if(b>=cap-2)return -1;
				out[b]=base[b];b++;
			}
			if(b>0&&out[b-1]!='/'){
				if(b>=cap-1)return -1;
				out[b++]='/';
			}
			n=b;
		}else out[n++]='/';
		int k=0;
		while(name[k]){
			if(n>=cap-1)return -1;
			out[n++]=name[k++];
		}
	}
	out[n]=0;return 0;
}
static int dirname_of(const char*s,char*out,int cap){
	int n=len(s),at=-1;
	for(int i=0;i<n;i++)if(s[i]=='/')at=i;
	if(at<0){if(cap<2)return -1;out[0]='.';out[1]=0;return 0;}
	if(at==0){if(cap<2)return -1;out[0]='/';out[1]=0;return 0;}
	if(at>=cap)return -1;
	for(int i=0;i<at;i++)out[i]=s[i];
	out[at]=0;return 0;
}

static int utf8decode(const char*s,int n,int i,uint*cp){
	uchar c=(uchar)s[i];
	if(c<0x80){*cp=c;return 1;}
	int need;uint v;
	if((c&0xe0)==0xc0){need=2;v=c&0x1f;}
	else if((c&0xf0)==0xe0){need=3;v=c&0x0f;}
	else if((c&0xf8)==0xf0){need=4;v=c&0x07;}
	else{*cp=0xfffd;return 1;}
	for(int k=1;k<need;k++){
		if(i+k>=n||((uchar)s[i+k]&0xc0)!=0x80){*cp=0xfffd;return 1;}
		v=(v<<6)|((uchar)s[i+k]&0x3f);
	}
	*cp=v;return need;
}
static int cpwidth(uint cp){int w=mx_cpwidth((unsigned)cp);return w<1?1:w;}
static int utf8encode(uint cp,char*out){
	if(cp<0x80){out[0]=(char)cp;return 1;}
	if(cp<0x800){out[0]=(char)(0xc0|(cp>>6));out[1]=(char)(0x80|(cp&0x3f));return 2;}
	if(cp<0x10000){out[0]=(char)(0xe0|(cp>>12));out[1]=(char)(0x80|((cp>>6)&0x3f));out[2]=(char)(0x80|(cp&0x3f));return 3;}
	out[0]=(char)(0xf0|(cp>>18));out[1]=(char)(0x80|((cp>>12)&0x3f));out[2]=(char)(0x80|((cp>>6)&0x3f));out[3]=(char)(0x80|(cp&0x3f));return 4;
}
static int row_cells(const char*s,int n){
	int cells=0,i=0;
	while(i<n){
		if(s[i]=='\t'){cells+=8-cells%8;i++;continue;}
		uint cp;int used=utf8decode(s,n,i,&cp);
		cells+=cpwidth(cp);i+=used;
	}
	return cells;
}
static int row_cell_of_byte(const char*s,int n,int pos){
	if(pos<0)pos=0;
	if(pos>n)pos=n;
	int cells=0,i=0;
	while(i<pos){
		if(s[i]=='\t'){cells+=8-cells%8;i++;continue;}
		uint cp;int used=utf8decode(s,n,i,&cp);
		cells+=cpwidth(cp);i+=used;
	}
	return cells;
}
static int row_byte_at_cell(const char*s,int n,int cell){
	if(cell<0)cell=0;
	int cells=0,i=0;
	while(i<n){
		int w=1,used=1;
		if(s[i]=='\t'){w=8-cells%8;used=1;}
		else{uint cp;used=utf8decode(s,n,i,&cp);w=cpwidth(cp);if(used<1)used=1;}
		if(cell<cells+w)return i;
		cells+=w;i+=used;
	}
	return n;
}

static struct win *cur(void){return active>=0&&active<NWIN&&wins[active].used?wins+active:0;}
static void buildtag(struct win*q){
	const char*s=q->kind==W_FILE?"New Cut Paste Snarf Undo Redo Put Get Look Del":"New Snarf Look Del";
	int n=0;while(*s&&n<63)q->tag[n++]=*s++;q->tag[n]=0;
}
static const char *wname(struct win*q){return q->name[0]?q->name:"(new)";}
static int tagtext(struct win*q,char*buf,int cap){
	int n=0;
	for(int k=0;q->tag[k]&&n<cap-1;k++)buf[n++]=q->tag[k];
	const char*nm=wname(q);
	if(nm[0]&&n<cap-1){
		buf[n++]=' ';
		for(int k=0;nm[k]&&n<cap-1;k++)buf[n++]=nm[k];
	}
	buf[n]=0;return n;
}
static int tagcmds(struct win*q){return len(q->tag);}
static int fail(const char*s){notice=s;redraw=1;return -1;}
static char *keeptext(struct win*q,int n){
	struct store*c=q->store;
	if(!c||c->size-c->used<n){
		int size=n>16384?n:16384;
		if(!(c=malloc(sizeof(*c)+size)))return 0;
		*c=(struct store){q->store,0,size};q->store=c;
	}
	c->used+=n;return (char*)(c+1)+c->used-n;
}
static void freestore(struct store*c){
	while(c){struct store*next=c->next;free(c);c=next;}
}
static int rowroom(struct win*q,int r,int need){
	struct row*w=q->rows+r;
	char*own=0;int room=0;
	w->cells=-1;
	if(need<=w->n||need<=w->room)return 0;
	if(reserve(&own,&room,need,1)<0)return -1;
	copybytes(own,w->s,w->n);
	if(w->room)free(w->s);
	w->s=own;w->room=room;return 0;
}
static void droprows(struct win*q,int from,int to){
	for(int r=from;r<to;r++)if(q->rows[r].room)free(q->rows[r].s);
}
static int allocwin(int kind){
	int i=0;
	for(;i<NWIN;i++)if(!wins[i].used)break;
	if(i==NWIN||2*(nwins+1)>=rows)return fail("no room for another window");
	struct win*q=wins+i;
	*q=(struct win){.kind=kind,.nrows=1,.outfd=-1};
	if(reserve(&q->rows,&q->rowcap,1,sizeof(*q->rows))<0)return fail("out of memory");
	q->rows[0]=(struct row){"",0,0,-1};
	buildtag(q);
	q->used=1;nwins++;active=i;
	return i;
}
static void stopout(struct win*q){
	if(q->outfd>=0){close(q->outfd);q->outfd=-1;}
	if(q->pid>0){S(JOBCTL,JOB_CLOSE,q->pid,0);int rc=0;wait(q->pid,&rc);q->pid=0;}
}
static void closewin(int i){
	if(i<0||i>=NWIN||!wins[i].used)return;
	struct win*q=wins+i;
	stopout(q);
	droprows(q,0,q->nrows);
	freestore(q->store);
	free(q->rows);free(q->text);free(q->ops);free(q->undodata);
	q->used=0;nwins--;
	if(active==i){
		active=-1;
		for(int k=NWIN-1;k>=0;k--)if(wins[k].used){active=k;break;}
	}
	if(!nwins)quit=1;
	redraw=1;
}

static int chunks(struct win*q,int row);
static int visualrows(struct win*q);
static int bodyrows(struct win*q){
	int i=(int)(q-wins);
	if(i<0||i>=NWIN)return rows>2?rows-2:1;
	int h=pane_h[i]-1;
	return h<1?1:h;
}
static int maxscroll(struct win*q){int n=visualrows(q)-bodyrows(q);return n>0?n:0;}
static int chunks(struct win*q,int row){
	if(row<0||row>=q->nrows)return 1;
	struct row*w=q->rows+row;
	if(w->cells<0)w->cells=row_cells(w->s,w->n);
	int total=w->cells;
	if(row==q->row){
		int cc=row_cell_of_byte(w->s,w->n,q->col);
		if(cc+1>total)total=cc+1;
	}
	return total?(total+cols-1)/cols:1;
}
static int visualrows(struct win*q){
	int n=0;for(int r=0;r<q->nrows;r++)n+=chunks(q,r);return n;
}
static int cursor_visual(struct win*q){
	int v=0;
	for(int r=0;r<q->row&&r<q->nrows;r++)v+=chunks(q,r);
	int cell=row_cell_of_byte(q->rows[q->row].s,q->rows[q->row].n,q->col);
	return v+cell/cols;
}
static void clampcursor(struct win*q){
	if(q->nrows<1)q->nrows=1;
	q->row=clamp(q->row,0,q->nrows-1);
	q->col=clamp(q->col,0,q->rows[q->row].n);
}
static void ensurecursor(struct win*q){
	clampcursor(q);
	int nr=bodyrows(q);
	int total=visualrows(q),max=total>nr?total-nr:0;
	q->scroll=clamp(q->scroll,0,max);
	int vis=cursor_visual(q);
	if(vis<q->scroll)q->scroll=vis;
	else if(vis>=q->scroll+nr)q->scroll=vis-nr+1;
	q->scroll=clamp(q->scroll,0,max);
}
static void setpos(struct win*q,int row,int col){
	clampcursor(q);
	q->row=clamp(row,0,q->nrows-1);
	q->col=clamp(col,0,q->rows[q->row].n);
	q->hassel=0;q->tagsel=0;
	ensurecursor(q);
}

static int apply_insert(struct win*q,int row,int col,const char*data,int nlen){
	if(row<0||row>=q->nrows||col<0||col>q->rows[row].n)return 0;
	int nl=0,first=nlen,last=0,old=q->rows[row].n,suffix=old-col;
	for(int i=0;i<nlen;i++)if(data[i]=='\n'){if(!nl++)first=i;last=i+1;}
	if(reserve(&q->rows,&q->rowcap,q->nrows+nl,sizeof(*q->rows))<0||rowroom(q,row,nl?col+first:old+nlen)<0)return 0;
	if(nl){
		int tail=nlen-first-1;
		char*text=keeptext(q,tail+suffix);
		if(!text)return 0;
		copybytes(text,data+first+1,tail);
		copybytes(text+tail,q->rows[row].s+col,suffix);
		for(int r=q->nrows-1;r>row;r--)q->rows[r+nl]=q->rows[r];
		for(int r=row+1,at=0;r<=row+nl;r++){
			int n=0;
			if(r==row+nl)n=nlen-last+suffix;
			else while(text[at+n]!='\n')n++;
			q->rows[r]=(struct row){text+at,n,0,-1};
			at+=n+1;
		}
		q->nrows+=nl;
	}else for(int i=old-1;i>=col;i--)q->rows[row].s[i+nlen]=q->rows[row].s[i];
	copybytes(q->rows[row].s+col,data,first);
	q->rows[row].n=nl?col+first:old+nlen;
	return 1;
}
static int apply_delete(struct win*q,int row,int col,int nlen){
	if(row<0||row>=q->nrows||col<0||col>q->rows[row].n)return 0;
	int r=row,c=col;
	for(;;){
		int take=q->rows[r].n-c;
		if(take>nlen)take=nlen;
		c+=take;nlen-=take;
		if(!nlen||r+1==q->nrows)break;
		r++;c=0;nlen--;
	}
	int tail=q->rows[r].n-c,gone=r-row;
	if(rowroom(q,row,col+tail)<0)return 0;
	for(int i=0;i<tail;i++)q->rows[row].s[col+i]=q->rows[r].s[c+i];
	q->rows[row].n=col+tail;
	droprows(q,row+1,r+1);
	for(r++;r<q->nrows;r++)q->rows[r-gone]=q->rows[r];
	q->nrows-=gone;
	return 1;
}
static void record_op(struct win*q,int kind,int row,int col,int nlen,const char*data){
	int off=q->undon?q->ops[q->undon-1].off+q->ops[q->undon-1].len:0;
	q->opn=q->undon;
	if(reserve(&q->ops,&q->opcap,q->opn+1,sizeof(*q->ops))<0||reserve(&q->undodata,&q->undocap,off+nlen,1)<0){
		q->undon=q->opn=0;notice="out of memory, undo history dropped";return;
	}
	copybytes(q->undodata+off,data,nlen);
	q->ops[q->opn++]=(struct uop){kind,row,col,nlen,off,0};
	q->undon=q->opn;
}
static int edit_insert(struct win*q,int row,int col,const char*data,int nlen){
	if(nlen<=0)return 0;
	if(!apply_insert(q,row,col,data,nlen))return 0;
	record_op(q,U_INS,row,col,nlen,data);
	q->modified=1;q->warned=0;
	return 1;
}
static int edit_delete(struct win*q,int row,int col,int nlen,const char*data){
	if(nlen<=0)return 0;
	if(!apply_delete(q,row,col,nlen))return 0;
	record_op(q,U_DEL,row,col,nlen,data);
	q->modified=1;q->warned=0;
	return 1;
}
static void replay(struct win*q,struct uop op,int insert){
	int done=insert?apply_insert(q,op.row,op.col,q->undodata+op.off,op.len):apply_delete(q,op.row,op.col,op.len);
	if(!done){notice="out of memory";return;}
	q->undon+=insert==(op.kind==U_INS)?1:-1;
	q->modified=1;
	setpos(q,op.row,op.col);
}
static void do_undo(struct win*q){
	for(int more=q->kind==W_FILE;more&&q->undon;){
		int was=q->undon;more=q->ops[was-1].with;
		replay(q,q->ops[was-1],q->ops[was-1].kind==U_DEL);
		if(q->undon==was)return;
	}
}
static void do_redo(struct win*q){
	for(int more=q->kind==W_FILE;more&&q->undon<q->opn;){
		int was=q->undon;
		replay(q,q->ops[was],q->ops[was].kind==U_INS);
		if(q->undon==was)return;
		more=q->undon<q->opn&&q->ops[q->undon].with;
	}
}
static void joinops(struct win*q){
	if(q->undon<2)return;
	struct uop*a=q->ops+q->undon-2,*b=a+1;
	const char*text=q->undodata+a->off;
	if(a->kind!=U_INS||b->kind!=U_INS||a->row!=b->row||a->col+a->len!=b->col||(text[a->len-1]==' '&&text[a->len]!=' '))return;
	for(int i=0;i<a->len;i++)if(text[i]=='\n')return;
	a->len+=b->len;q->opn=--q->undon;
}

static int load_file_rows(struct win*q,const char*path){
	int size,n=0,rows=1;
	char*text=q->text=readfile(path,&size);
	if(!text)return -1;
	for(int i=0;i<size;i++)if(text[i]!='\r'){text[n]=text[i];rows+=text[n++]=='\n';}
	if(reserve(&q->rows,&q->rowcap,rows,sizeof(*q->rows))<0)return -1;
	q->nrows=0;
	for(int i=0,from=0;i<=n;i++)if(i==n||text[i]=='\n'){
		q->rows[q->nrows++]=(struct row){text+from,i-from,0,-1};from=i+1;
	}
	return 0;
}
static int newfile(const char*path,const char*base,int line){
	char full[PATHW];
	if(path_join(full,sizeof(full),base,path)<0)return fail("invalid path");
	int n=len(full);
	while(n>1&&(full[n-1]=='/'||(full[n-1]=='.'&&full[n-2]=='/')))n--;
	if(n>2&&full[n-1]=='.'&&full[n-2]=='.'&&full[n-3]=='/')for(int k=0;k<2;k++){while(n>1&&full[n-1]!='/')n--;if(n>1)n--;}
	full[n]=0;
	for(int i=0;i<NWIN;i++)if(wins[i].used&&wins[i].kind==W_FILE&&eq(wins[i].name,full)){
		active=i;
		if(line>0){struct win*q=wins+i;q->row=clamp(line-1,0,q->nrows-1);q->col=0;q->hassel=q->tagsel=0;ensurecursor(q);}
		notice=0;return i;
	}
	struct stat st;
	if(stat(full,&st)==0&&st.type==DIR){launch(full,"","ls -Ap",full,-1,1);return active;}
	if(stat(full,&st)<0||st.type!=REG)return fail("not a regular file");
	int i=allocwin(W_FILE);
	if(i<0)return -1;
	struct win*q=wins+i;
	copystr(q->name,sizeof(q->name),full);
	dirname_of(full,q->dir,sizeof(q->dir));
	if(load_file_rows(q,full)<0){int only=quit;closewin(i);quit=only;return fail("cannot read file");}
	if(line>0){q->row=clamp(line-1,0,q->nrows-1);q->col=0;ensurecursor(q);}
	notice=0;return i;
}
static int openarg(const char*base,const char*path){
	char full[PATHW];
	if(path_join(full,sizeof(full),base,path)<0)return fail("invalid path");
	struct stat st;
	if(stat(full,&st)==0)return newfile(full,0,0);
	for(int i=0;i<NWIN;i++)if(wins[i].used&&wins[i].kind==W_FILE&&eq(wins[i].name,full)){active=i;return i;}
	int i=allocwin(W_FILE);
	if(i<0)return -1;
	struct win*q=wins+i;
	copystr(q->name,sizeof(q->name),full);
	dirname_of(full,q->dir,sizeof(q->dir));
	notice=0;return i;
}
static int newempty(void){	const char*base=(active>=0&&wins[active].used&&wins[active].dir[0])?wins[active].dir:cwd;
	char full[PATHW];full[0]=0;
	for(int k=0;k<100;k++){
		char cand[16];int n=0;
		cand[n++]='n';cand[n++]='e';cand[n++]='w';
		if(k>0){int v=k;char rev[8];int rn=0;while(v){rev[rn++]=(char)('0'+v%10);v/=10;}while(rn)cand[n++]=rev[--rn];}
		cand[n]=0;
		if(path_join(full,sizeof(full),base,cand)<0){full[0]=0;continue;}
		struct stat st={0};
		if(stat(full,&st)==0&&st.type!=0){full[0]=0;continue;}
		int used=0;
		for(int j=0;j<NWIN;j++)if(wins[j].used&&wins[j].kind==W_FILE&&eq(wins[j].name,full))used=1;
		if(!used)break;
		full[0]=0;
	}
	if(!full[0])return fail("no free name");
	int i=allocwin(W_FILE);
	if(i<0)return -1;
	struct win*q=wins+i;
	copystr(q->name,sizeof(q->name),full);
	dirname_of(full,q->dir,sizeof(q->dir));
	notice=0;return i;
}
static int putfile(int i){
	struct win*q=wins+i;
	if(q->kind!=W_FILE)return 0;
	char path[PATHW];
	if(q->name[0]=='/')copystr(path,sizeof(path),q->name);
	else if(path_join(path,sizeof(path),q->dir,q->name)<0)return fail("invalid path");
	struct stat st;
	int exists=stat(path,&st)==0;
	if(exists&&(st.type!=REG||!(st.mode&0200)))return fail("cannot write file");
	char tmp[PATHW+16];int n=len(path),slash=-1,p=0;
	for(int k=0;k<n;k++)if(path[k]=='/')slash=k;
	if(slash>=0){if(slash+13>=(int)sizeof(tmp))return fail("path too long");for(int k=0;k<=slash;k++)tmp[p++]=path[k];}
	const char*pre=".apex-";
	for(int k=0;pre[k];k++)tmp[p++]=pre[k];
	uint pid=S(GETPID,0,0,0);
	for(int k=7;k>=0;k--)tmp[p++]="0123456789abcdef"[(pid>>(4*k))&15];
	tmp[p]=0;
	int f=open(tmp,WR|CREATE|EXCL);
	if(f<0)return fail("cannot create temp file");
	int rc=0;
	for(int r=0;r<q->nrows;r++){
		int l=q->rows[r].n;
		if(l>0&&send(f,q->rows[r].s,l)<0){rc=-1;break;}
		if(r+1<q->nrows&&send(f,"\n",1)<0){rc=-1;break;}
	}
	if(close(f)<0)rc=-1;
	if(!rc&&S(CHMOD,tmp,exists?st.mode&0777:0644,0)==0&&S(RENAME,tmp,path,0)==0){q->modified=0;notice=0;return 1;}
	S(UNLINK,tmp,0,0);return fail("write failed");
}
static int getfile(struct win*q){
	struct win now=*q;
	struct stat st;
	if(q->kind!=W_FILE)return 0;
	if(stat(q->name,&st)<0||st.type!=REG)return fail("no such file");
	if(q->modified&&!q->warned){q->warned=1;return fail("not saved");}
	now.rows=0;now.rowcap=now.undon=now.opn=now.modified=now.warned=now.hassel=now.mark=0;now.store=0;
	if(load_file_rows(&now,q->name)<0){free(now.rows);free(now.text);return fail("cannot read file");}
	droprows(q,0,q->nrows);
	freestore(q->store);
	free(q->rows);free(q->text);
	*q=now;ensurecursor(q);notice=0;
	return 1;
}
static int wordchar(uchar c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='.'||c=='/'||c=='-'||c==':'||c=='+'||c=='~';}
static int word_at(struct win*q,int row,int col,char**buf,int*cap){
	if(row<0||row>=q->nrows)return 0;
	char*lr=q->rows[row].s;int n=q->rows[row].n;
	if(col<0||col>=n||!wordchar((uchar)lr[col]))return 0;
	int s=col,e=col+1;
	while(s>0&&wordchar((uchar)lr[s-1]))s--;
	while(e<n&&wordchar((uchar)lr[e]))e++;
	if(reserve(buf,cap,e-s+1,1)<0)return 0;
	copybytes(*buf,lr+s,e-s);
	(*buf)[e-s]=0;return e-s;
}
static int prev_char_index(const char*s,int n,int pos){
	if(pos<=0)return 0;
	if(pos>n)pos=n;
	pos--;
	while(pos>0&&((uchar)s[pos]&0xc0)==0x80)pos--;
	return pos;
}
static int next_char_index(const char*s,int n,int pos){
	if(pos>=n)return n;
	if(pos<0)pos=0;
	pos++;
	while(pos<n&&((uchar)s[pos]&0xc0)==0x80)pos++;
	return pos;
}

static int body_selection_len(struct win*q);
static int extract_range(struct win*q,int row,int col,int nlen,char**buf,int*cap){
	int n=0;
	if(reserve(buf,cap,nlen+1,1)<0){notice="out of memory";return 0;}
	for(int r=row,c=clamp(col,0,q->rows[row].n);n<nlen&&r<q->nrows;r++,c=0){
		int take=q->rows[r].n-c;
		if(take>nlen-n)take=nlen-n;
		copybytes(*buf+n,q->rows[r].s+c,take);n+=take;
		if(n<nlen&&r+1<q->nrows)(*buf)[n++]='\n';
	}
	(*buf)[n]=0;return n;
}
static int remove_range(struct win*q,int row,int col,int n){
	return extract_range(q,row,col,n,&selbuf,&selcap)==n&&edit_delete(q,row,col,n,selbuf);
}
static int body_extract(struct win*q,char**buf,int*cap){
	return q->hassel?extract_range(q,q->sr,q->sc,body_selection_len(q),buf,cap):0;
}
static int body_selection_len(struct win*q){
	if(!q->hassel)return 0;
	int n=0;
	for(int r=q->sr;r<=q->er;r++){
		if(r<0||r>=q->nrows)continue;
		int l=q->rows[r].n;
		int sc=r==q->sr?q->sc:0,ec=r==q->er?q->ec:l;
		if(sc<0)sc=0;
		if(sc>l)sc=l;
		if(ec<sc)ec=sc;
		if(ec>l)ec=l;
		if(r>q->sr)n++;
		n+=ec-sc;
	}
	return n;
}
static int tag_extract(struct win*q,char**buf,int*cap){
	if(!q->tagsel)return 0;
	char full[PATHW+80];int flen=tagtext(q,full,sizeof(full));
	int s=clamp(q->tags,0,flen),e=clamp(q->tage,0,flen);
	if(reserve(buf,cap,e-s+1,1)<0)return 0;
	copybytes(*buf,full+s,e-s);
	(*buf)[e-s]=0;return e-s;
}
static int sel_extract(struct win*q,char**buf,int*cap){
	if(q->hassel)return body_extract(q,buf,cap);
	return tag_extract(q,buf,cap);
}
static int snarf_selection(struct win*q){
	int n=sel_extract(q,&snarf,&snarfcap);
	if(n>0)snarf_len=n;
	return n;
}
static int delete_selection_edit(struct win*q){
	if(!q->hassel||q->kind!=W_FILE)return 0;
	int row=q->sr,col=q->sc,n=body_selection_len(q);
	if(n<=0||!remove_range(q,row,col,n))return 0;
	setpos(q,row,col);
	return 1;
}
static void cut_selection(struct win*q){
	int body=q->hassel;
	if(snarf_selection(q)<=0)return;
	if(body&&q->kind==W_FILE)delete_selection_edit(q);
	else q->hassel=q->tagsel=0;
	notice=0;
}
static int put_text(struct win*q,const char*s,int n){
	int over=q->hassel;
	if(over&&!delete_selection_edit(q))return 0;
	if(n<=0)return 1;
	int r=q->row,c=q->col;
	if(!edit_insert(q,r,c,s,n)){notice="out of memory";return 0;}
	if(over&&q->undon>1)q->ops[q->undon-1].with=1;
	for(int k=0;k<n;k++){if(s[k]=='\n'){r++;c=0;}else c++;}
	setpos(q,r,c);
	return 1;
}
static void paste_clipboard(struct win*q){
	if(snarf_len>0&&q->kind==W_FILE&&put_text(q,snarf,snarf_len))notice=0;
}
static int cmdeq(const char*s,int nlen,const char*cmd){
	int n=0;while(cmd[n])n++;
	if(nlen!=n)return 0;
	for(int k=0;k<nlen;k++)if(s[k]!=cmd[k])return 0;
	return 1;
}
static int do_look(struct win*q,const char*term,int tlen){
	if(tlen<=0||reserve(&searchbuf,&searchcap,tlen+1,1)<0)return 0;
	for(int k=0;k<tlen;k++)searchbuf[k]=term[k];
	searchbuf[tlen]=0;
	int maxr=q->nrows-1;
	if(maxr<0)return 0;
	int startr=q->row,startc=q->col,wraprow,wrapcol;
	if(startr<0)startr=0;
	if(startr>maxr)startr=maxr;
	int slen=q->rows[startr].n;if(startc<0)startc=0;if(startc>slen)startc=slen;
	wraprow=startr;wrapcol=startc;
	if(q->hassel){
		startr=q->er;startc=q->ec;wraprow=q->sr;wrapcol=q->sc;
		if(startr<0)startr=0;
	if(startr>maxr)startr=maxr;
		slen=q->rows[startr].n;if(startc<0)startc=0;if(startc>slen)startc=slen;
		if(wraprow<0)wraprow=0;
		if(wraprow>maxr)wraprow=maxr;
		int wl=q->rows[wraprow].n;if(wrapcol<0)wrapcol=0;if(wrapcol>wl)wrapcol=wl;
	}
	int found=0,fr=0,fc=0;
	for(int pass=0;pass<2&&!found;pass++){
		int r0=pass==0?startr:0;
		int r1=pass==0?maxr:wraprow;
		int c0=pass==0?startc:0;
		int c1=pass==0?q->rows[maxr].n:wrapcol;
		if(r1<r0&&pass==0)continue;
		for(int r=r0;r<=r1&&!found;r++){
			int l=q->rows[r].n;char*lr=q->rows[r].s;
			int from=r==r0?c0:0;
			int to=r==r1?c1:l;
			if(from<0)from=0;
			if(from>l)from=l;
			if(to>l)to=l;
			for(int p=from;p+tlen<=to;p++){
				int ok=1;
				for(int k=0;k<tlen;k++)if(lr[p+k]!=term[k]){ok=0;break;}
				if(ok){found=1;fr=r;fc=p;break;}
			}
		}
	}
	if(!found){notice="not found";return 0;}
	q->hassel=1;q->sr=fr;q->sc=fc;q->er=fr;q->ec=fc+tlen;q->tagsel=0;
	q->row=fr;q->col=fc;ensurecursor(q);
	notice=0;return 1;
}
static void look_context(struct win*q){
	int n=0;
	if(q->hassel)n=body_extract(q,&picked,&pickedcap);
	if(n<=0&&q->tagsel){n=tag_extract(q,&picked,&pickedcap);if(cmdeq(picked,n,"Look"))n=0;}
	if(n<=0&&q->kind==W_FILE){int wc=q->col;if(wc>=q->rows[q->row].n&&wc>0)wc--;n=word_at(q,q->row,wc,&picked,&pickedcap);}
	const char*text=n>0?picked:searchbuf&&searchbuf[0]?searchbuf:snarf;
	if(n<=0)n=text==searchbuf&&text?len(text):snarf_len;
	if(n<=0){notice="no search text";return;}
	for(int k=0;k<n;k++)if(text[k]=='\n'){n=k;break;}
	if(n>0)do_look(q,text,n);
}
static int runbuiltin(struct win*q,const char*s,int nlen){
	int i=(int)(q-wins),w=0,a;
	while(w<nlen&&s[w]!=' ')w++;
	for(a=w;a<nlen&&s[a]==' ';)a++;
	if(a<nlen&&cmdeq(s,w,"New")){
		char path[PATHW];
		if(nlen-a>=PATHW)return 1;
		copybytes(path,s+a,nlen-a);path[nlen-a]=0;
		openarg(q->dir[0]?q->dir:cwd,path);return 1;
	}
	if(a<nlen&&cmdeq(s,w,"Look")){do_look(q,s+a,nlen-a);return 1;}
	if(cmdeq(s,nlen,"New")){newempty();return 1;}
	if(cmdeq(s,nlen,"Cut")){cut_selection(q);return 1;}
	if(cmdeq(s,nlen,"Paste")){paste_clipboard(q);return 1;}
	if(cmdeq(s,nlen,"Snarf")){snarf_selection(q);notice=0;return 1;}
	if(cmdeq(s,nlen,"Undo")){do_undo(q);return 1;}
	if(cmdeq(s,nlen,"Redo")){do_redo(q);return 1;}
	if(cmdeq(s,nlen,"Put")){putfile(i);return 1;}
	if(cmdeq(s,nlen,"Get")){getfile(q);return 1;}
	if(cmdeq(s,nlen,"Look")){look_context(q);return 1;}
	if(cmdeq(s,nlen,"Big")){big=!big;return 1;}
	if(cmdeq(s,nlen,"Del")){
		if(q->modified&&!q->warned){q->warned=1;fail("not saved");}
		else closewin(i);
		return 1;
	}
	return 0;
}
static void trimout(struct win*q){
	struct store*old=q->store;
	int half=q->nrows/2,n=0;
	q->store=0;
	droprows(q,0,half);
	for(int r=half;r<q->nrows;r++){
		struct row w=q->rows[r];
		if(!w.room){
			char*s=keeptext(q,w.n);
			if(!s)continue;
			copybytes(s,w.s,w.n);w.s=s;
		}
		q->rows[n++]=w;
	}
	if(!n)q->rows[n++]=(struct row){"",0,0,-1};
	q->nrows=n;q->row=clamp(q->row-half,0,n-1);q->hassel=q->mark=0;
	freestore(old);
}
static int newoutrow(struct win*q){
	struct row*w=q->rows+q->nrows-1;
	char*s=keeptext(q,w->n);
	if(!s||reserve(&q->rows,&q->rowcap,q->nrows+1,sizeof(*q->rows))<0)return -1;
	w=q->rows+q->nrows-1;
	copybytes(s,w->s,w->n);
	if(w->room)free(w->s);
	*w=(struct row){s,w->n,0,-1};
	q->rows[q->nrows++]=(struct row){"",0,0,-1};
	if(q->nrows>=OUTROWS)trimout(q);
	return 0;
}
static void out_append(struct win*q,const char*s,int n){
	int row=q->nrows-1,col=q->rows[row].n,follow=q->row==row;
	for(int i=0;i<n;i++){
		uchar c=(uchar)s[i];
		int cells=c=='\t'?8-col%8:1;
		if(c=='\r'){col=0;continue;}
		if(c==8){if(col>0)col--;continue;}
		if(c=='\n'||col>=OUTWIDTH){
			if(newoutrow(q)<0){notice="out of memory";break;}
			row=q->nrows-1;col=0;
			if(c=='\n')continue;
		}
		if(c<32&&c!='\t')continue;
		if(rowroom(q,row,col+cells)<0){notice="out of memory";break;}
		while(cells--)q->rows[row].s[col++]=c=='\t'?' ':(char)c;
		if(col>q->rows[row].n)q->rows[row].n=col;
	}
	if(!follow)return;
	q->row=row;q->col=col;
	q->scroll=visualrows(q);
	q->hassel=q->tagsel=0;
}
static int spawn(const char*dir,const char*file,const char*cmd,int in,int*out){
	int p[2];
	if(S(PIPE,p,0,0)<0)return fail("pipe failed");
	int pid=vfork();
	if(pid==0){
		if(*dir)S(CHDIR,dir,0,0);
		if(in<0)in=open("/dev/null",RD);
		dup(in,0);dup(p[1],1);dup(p[1],2);
		closerest();
		char*args[]={"sh","-c",(char*)cmd,"sh",(char*)file,0};
		exec("/bin/sh",args,env);
		put(2,"apex: exec failed\n");exit(127);
	}
	close(p[1]);
	if(pid<0){close(p[0]);return fail("fork failed");}
	*out=p[0];return pid;
}
static struct win *outwin(const char*dir,const char*name){
	int i=0;
	while(i<NWIN&&!(wins[i].used&&wins[i].kind==W_OUT&&eq(wins[i].name,name)&&eq(wins[i].dir,dir)))i++;
	if(i==NWIN){
		if((i=allocwin(W_OUT))<0)return 0;
		copystr(wins[i].name,PATHW,name);
		copystr(wins[i].dir,PATHW,dir);
		return wins+i;
	}
	struct win*q=wins+i;
	stopout(q);
	droprows(q,0,q->nrows);freestore(q->store);
	q->store=0;q->nrows=1;q->rows[0]=(struct row){"",0,0,-1};
	q->row=q->col=q->scroll=q->hassel=q->tagsel=q->mark=0;
	active=i;return q;
}
static void launch(const char*dir,const char*file,const char*cmd,const char*name,int in,int top){
	int out,pid=spawn(dir,file,cmd,in,&out);
	if(in>=0)close(in);
	if(pid<0)return;
	struct win*o=outwin(dir,name);
	if(!o){close(out);S(JOBCTL,JOB_CLOSE,pid,0);int rc=0;wait(pid,&rc);return;}
	o->outfd=out;o->pid=pid;o->top=top;
	notice=0;
}
static int infile(const char*s,int n){
	char path[32]="/tmp/.apex-";
	fmtint(path+len(path),S(GETPID,0,0,0));
	int f=open(path,WR|CREATE|EXCL);
	if(f<0)return fail("cannot create temp file");
	int bad=S(CHMOD,path,0600,0)<0||(n>0&&send(f,s,n)<0);
	close(f);
	f=bad?-1:open(path,RD);
	S(UNLINK,path,0,0);
	return f<0?fail("cannot write temp file"):f;
}
static void filter(struct win*q,int kind,const char*cmd){
	static char*got;static int gotcap;
	int in=-1,out,n=0,rc=0,row=q->row,col=q->col,sent=0,ended=0;
	if(kind!='>'&&q->kind!=W_FILE)return;
	if(kind!='<'){
		if(!q->hassel){q->hassel=1;q->sr=q->sc=0;q->er=q->nrows-1;q->ec=q->rows[q->er].n;}
		sent=body_extract(q,&picked,&pickedcap);
		ended=sent&&picked[sent-1]=='\n';
		if((in=infile(picked,sent))<0)return;
	}
	if(kind=='>'){launch(q->dir,q->name,cmd,cmd,in,0);return;}
	int pid=spawn(q->dir,q->name,cmd,in,&out);
	if(in>=0)close(in);
	if(pid<0)return;
	for(int more=1;more;){
		char key[16];
		if(S(READY,out,RD,0)>0){
			if(reserve(&got,&gotcap,n+4096,1)<0){S(JOBCTL,JOB_CLOSE,pid,0);rc=1;break;}
			if((more=read(out,got+n,4096))>0)n+=more;
		}else if(S(READY,0,RD,0)>0){
			int k=read(0,key,sizeof(key));
			while(k>0)if(key[--k]==3)S(JOBCTL,JOB_CLOSE,pid,0);
		}else S(SLEEP,1,0,0);
	}
	close(out);
	int status=0;wait(pid,&status);
	if(rc||status){
		struct win*o=outwin(q->dir,cmd);
		if(o)out_append(o,got,n);
		notice="failed";return;
	}
	if(kind=='|'&&sent&&!ended&&n&&got[n-1]=='\n')n--;
	if(put_text(q,got,n)){notice=0;if(kind=='|')setpos(q,row,col);}
}
static void runcommand(struct win*q,const char*s,int nlen){
	char*cmd=nlen>0?malloc(nlen+1):0,name[PATHW];
	if(!cmd)return;
	copybytes(cmd,s,nlen);cmd[nlen]=0;
	int n=0;while(cmd[n]&&n<PATHW-1&&cmd[n]!='\n'){name[n]=cmd[n];n++;}
	name[n]=0;
	launch(q->dir,q->kind==W_FILE?q->name:"",cmd,name,-1,0);
	free(cmd);
}
static void execute_text(struct win*q,const char*s,int nlen){
	int a=0,b=nlen;
	while(a<b&&(s[a]==' '||s[a]=='\t'||s[a]=='\n'||s[a]=='\r'))a++;
	while(b>a&&(s[b-1]==' '||s[b-1]=='\t'||s[b-1]=='\n'||s[b-1]=='\r'))b--;
	if(b<=a)return;
	if(runbuiltin(q,s+a,b-a))return;
	runcommand(q,s+a,b-a);
}

static int tagword_at(struct win*q,int px,char*buf,int cap,int*ws,int*we){
	char full[PATHW+80];int flen=tagtext(q,full,sizeof(full));
	*ws=*we=0;
	int ci=px;
	if(ci<0||ci>=flen||full[ci]==' '||full[ci]=='\t')return 0;
	int s=ci,e=ci+1;
	while(s>0&&full[s-1]!=' '&&full[s-1]!='\t')s--;
	while(e<flen&&full[e]!=' '&&full[e]!='\t')e++;
	*ws=s;*we=e;
	int n=e-s;if(n>cap-1)n=cap-1;
	for(int k=0;k<n;k++)buf[k]=full[s+k];
	buf[n]=0;return n;
}
static int tag_command_at(struct win*q,int px,char*buf,int cap){
	int ws,we;int n=tagword_at(q,px,buf,cap,&ws,&we);
	if(n<=0)return 0;
	if(ws>=tagcmds(q)){buf[0]=0;return 0;}
	return n;
}
static int pick(struct win*q,int x,int tag){
	int ci=clamp(x,0,PATHW+79),n=0,ws,we;
	char w[PATHW];
	if(!tag)return body_extract(q,&picked,&pickedcap);
	if(q->tagsel&&ci>=q->tags&&ci<q->tage)n=tag_extract(q,&picked,&pickedcap);
	if(n<=0&&(n=tagword_at(q,x,w,sizeof(w),&ws,&we))>0){
		if(tag==1&&ws>=tagcmds(q))return 0;
		if(reserve(&picked,&pickedcap,n+1,1)<0)return 0;
		copybytes(picked,w,n+1);
	}
	return n;
}
static void execute_at(int i,int x,int y){
	struct win*q=wins+i;
	int row,col,n=pick(q,x,y==pane_y[i]);
	if(y>pane_y[i]&&!q->hassel){
		if(!hitpos(q,x,y,&row,&col))return;
		n=word_at(q,row,col,&picked,&pickedcap);
	}
	if(n>0)execute_text(q,picked,n);
}
static int openword(struct win*q,int row,int col){
	char*word;
	if(word_at(q,row,col,&picked,&pickedcap)<=0)return 0;
	word=picked;
	int line=0,column=0,k=0;
	while(word[k]&&!(word[k]==':'&&(!word[k+1]||(word[k+1]>='0'&&word[k+1]<='9'))))k++;
	if(word[k]){
		word[k++]=0;
		while(word[k]>='0'&&word[k]<='9'&&line<100000000)line=line*10+word[k++]-'0';
		if(word[k]==':')for(k++;word[k]>='0'&&word[k]<='9'&&column<100000000;)column=column*10+word[k++]-'0';
	}
	char path[PATHW];
	if(path_join(path,sizeof(path),q->dir,word)<0)return 0;
	struct stat st;
	if(!*word||stat(path,&st)<0||(st.type!=REG&&st.type!=DIR))return 0;
	int i=newfile(path,0,line);
	if(i>=0&&column)setpos(wins+i,wins[i].row,column-1);
	return i>=0;
}
static int right_look(int i,int x,int y){
	struct win*q=wins+i;
	int row,col,chosen=q->tagsel&&x>=q->tags&&x<q->tage,n=pick(q,x,y==pane_y[i]?2:0);
	if(n>0&&y==pane_y[i]&&!chosen){
		struct stat st;char path[PATHW];
		if(path_join(path,sizeof(path),q->dir,picked)==0&&stat(path,&st)==0&&(st.type==REG||st.type==DIR))return newfile(path,0,0)>=0;
	}
	if(y>pane_y[i]&&!q->hassel){
		if(!hitpos(q,x,y,&row,&col))return 0;
		if(openword(q,row,col))return 1;
		n=word_at(q,row,col,&picked,&pickedcap);
	}
	for(int k=0;k<n;k++)if(picked[k]=='\n'){n=k;break;}
	if(n<=0)return 0;
	do_look(q,picked,n);return 1;
}

static int hitpos(struct win*q,int px,int py,int*orow,int*ocol){
	int i=(int)(q-wins);
	int nr=bodyrows(q);
	if(nr<=0){*orow=0;*ocol=0;return 0;}
	int total=visualrows(q),c=cols;
	int first=clamp(q->scroll,0,total>nr?total-nr:0);
	int yoff=py-(pane_y[i]+1);
	int vis=yoff>=0?yoff:0;
	int target=first+vis;
	if(target<0)target=0;
	if(target>=total){
		int row=q->nrows-1;
		*orow=row;*ocol=q->rows[row].n;return 0;
	}
	int k=0;
	for(int row=0;row<q->nrows;row++){
		int ch=chunks(q,row);
		if(target<k+ch){
			int part=target-k;
			int cell=px<0?0:px;
			int cellpos=part*c+cell;
			int l=q->rows[row].n;
			int totalcells=row_cells(q->rows[row].s,l);
			if(cellpos>totalcells)cellpos=totalcells;
			*orow=row;
			*ocol=row_byte_at_cell(q->rows[row].s,l,cellpos);
			return 1;
		}
		k+=ch;
	}
	*orow=q->nrows-1;*ocol=q->rows[q->nrows-1].n;return 0;
}

static void start_tagsel(int i,int x){
	struct win*q=wins+i;
	char full[PATHW+80];int flen=tagtext(q,full,sizeof(full));
	int ci=clamp(x,0,flen);
	int ws=ci,we=ci;
	if(ci<flen&&full[ci]!=' '&&full[ci]!='\t'){
		ws=ci;we=ci+1;
		while(ws>0&&full[ws-1]!=' '&&full[ws-1]!='\t')ws--;
		while(we<flen&&full[we]!=' '&&full[we]!='\t')we++;
	}
	q->tagsel=1;q->tags=ws;q->tage=we;
	seltag=1;selwin=i;selanchor=ci;selmoved=0;seldrag=1;selx=x;
}
static void start_bodysel(int i,int x,int y){
	struct win*q=wins+i;
	q->tagsel=0;q->hassel=0;
	int row,col;hitpos(q,x,y,&row,&col);
	selwin=i;seltag=0;selarow=row;selacol=col;selanchor=0;selmoved=0;seldrag=1;selx=x;
	q->mark=0;q->row=row;q->col=col;ensurecursor(q);
}
static void update_sel(int x,int y){
	if(selwin<0||selwin>=NWIN||!wins[selwin].used){seldrag=0;selwin=-1;return;}
	struct win*q=wins+selwin;
	selx=x;
	if(seltag){
		char full[PATHW+80];int flen=tagtext(q,full,sizeof(full));
		int ci=clamp(x,0,flen);
		if(ci!=selanchor)selmoved=1;
		if(selmoved){
			q->hassel=0;
			int a=selanchor,b=ci;
			if(b<a){q->tags=b;q->tage=a+1;}
			else{q->tags=a;q->tage=b;}
			if(q->tags>flen)q->tags=flen;
			if(q->tage>flen)q->tage=flen;
			if(q->tage<q->tags)q->tage=q->tags;
			if(q->tags==q->tage&&q->tags<flen)q->tage=q->tags+1;
		}
	}else{
		int row,col;hitpos(q,x,y,&row,&col);
		if(row!=selarow||col!=selacol)selmoved=1;
		if(!selmoved)q->hassel=0;
		else{
			if(row<selarow||(row==selarow&&col<selacol)){q->sr=row;q->sc=col;q->er=selarow;q->ec=selacol;}
			else{q->sr=selarow;q->sc=selacol;q->er=row;q->ec=col;}
			q->hassel=!(q->sr==q->er&&q->sc==q->ec);
		}
	}
}
static void finish_sel(int cancel){
	int wastag=seltag,moved=selmoved,wi=selwin,px=selx;
	char cmd[PATHW];int n=0;
	if(wastag&&!moved&&!cancel&&wi>=0&&wi<NWIN&&wins[wi].used)n=tag_command_at(wins+wi,px,cmd,sizeof(cmd));
	if(wi>=0&&wi<NWIN&&wins[wi].used){
		struct win*q=wins+wi;
		if(cancel){q->hassel=0;q->tagsel=0;}
		else if(!wastag&&!moved)q->hassel=0;
		else if(wastag&&q->tags==q->tage)q->tagsel=0;
	}
	if(wastag&&wi>=0&&wi<NWIN&&wins[wi].used){
		if(n>0){wins[wi].tagsel=0;execute_text(wins+wi,cmd,n);}
	}
	seldrag=0;selwin=-1;seltag=0;
}

static void editkey(int i,uchar k){
	struct win*q=wins+i;
	if(k==KEY_PGUP||k==KEY_PGDN){
		int page=bodyrows(q)-1;if(page<1)page=1;
		setpos(q,q->row+(k==KEY_PGUP?-page:page),q->col);
		return;
	}
	if(k==KEY_LEFT||k==2){
		q->hassel=0;q->tagsel=0;
		if(q->col>0)q->col=prev_char_index(q->rows[q->row].s,q->rows[q->row].n,q->col);
		else if(q->row>0){q->row--;q->col=q->rows[q->row].n;}
		ensurecursor(q);return;
	}
	if(k==KEY_RIGHT||k==6){
		q->hassel=0;q->tagsel=0;
		int l=q->rows[q->row].n;
		if(q->col<l)q->col=next_char_index(q->rows[q->row].s,l,q->col);
		else if(q->row+1<q->nrows){q->row++;q->col=0;}
		ensurecursor(q);return;
	}
	if(k==KEY_UP||k==16){
		q->hassel=0;q->tagsel=0;
		if(q->row>0){
			int cell=row_cell_of_byte(q->rows[q->row].s,q->rows[q->row].n,q->col);
			q->row--;
			q->col=row_byte_at_cell(q->rows[q->row].s,q->rows[q->row].n,cell);
		}
		ensurecursor(q);return;
	}
	if(k==KEY_DOWN||k==14){
		q->hassel=0;q->tagsel=0;
		if(q->row+1<q->nrows){
			int cell=row_cell_of_byte(q->rows[q->row].s,q->rows[q->row].n,q->col);
			q->row++;
			q->col=row_byte_at_cell(q->rows[q->row].s,q->rows[q->row].n,cell);
		}
		ensurecursor(q);return;
	}
	if(k==KEY_HOME||k==1){q->hassel=0;q->tagsel=0;q->col=0;ensurecursor(q);return;}
	if(k==KEY_END||k==5){q->hassel=0;q->tagsel=0;q->col=q->rows[q->row].n;ensurecursor(q);return;}
	if(k==3){snarf_selection(q);return;}
	if(k==24){cut_selection(q);return;}
	if(k==22){paste_clipboard(q);return;}
	if(k==19){putfile(i);return;}
	if(k==26){do_undo(q);return;}
	if(k==25){do_redo(q);return;}
	if(k==8||k==127||k==KEY_DEL){
		q->tagsel=0;
		if(q->hassel){delete_selection_edit(q);return;}
		if(k==KEY_DEL){
			int l=q->rows[q->row].n;
			if(q->col<l){
				int p=next_char_index(q->rows[q->row].s,l,q->col);
				int n=p-q->col;
				if(remove_range(q,q->row,q->col,n)){q->col=clamp(q->col,0,q->rows[q->row].n);ensurecursor(q);}
				else notice="out of memory";
			}else if(q->row+1<q->nrows){
				if(remove_range(q,q->row,q->col,1))ensurecursor(q);
				else notice="out of memory";
			}
		}else{
			if(q->col>0){
				int l=q->rows[q->row].n;
				int p=prev_char_index(q->rows[q->row].s,l,q->col);
				int n=q->col-p;
				if(remove_range(q,q->row,p,n)){q->col=p;ensurecursor(q);}
				else notice="out of memory";
			}else if(q->row>0){
				int prow=q->row-1;int pl=q->rows[prow].n;
				if(remove_range(q,prow,pl,1)){q->row=prow;q->col=pl;ensurecursor(q);}
				else notice="out of memory";
			}
		}
		return;
	}
	if(k==11){
		q->tagsel=0;
		if(q->hassel){delete_selection_edit(q);return;}
		int l=q->rows[q->row].n;
		if(q->col<l){
			int n=l-q->col;
			if(remove_range(q,q->row,q->col,n))ensurecursor(q);else notice="out of memory";
		}else if(q->row+1<q->nrows){
			if(remove_range(q,q->row,q->col,1))ensurecursor(q);else notice="out of memory";
		}
		return;
	}
	if(k==21){
		q->tagsel=0;
		if(q->hassel){delete_selection_edit(q);return;}
		if(q->col>0){
			int n=q->col;
			if(remove_range(q,q->row,0,n)){q->col=0;ensurecursor(q);}else notice="out of memory";
		}
		return;
	}
	if(k==23){
		q->tagsel=0;
		if(q->hassel){delete_selection_edit(q);return;}
		int start=q->col;char*lr=q->rows[q->row].s;
		while(start>0&&(lr[start-1]==' '||lr[start-1]=='\t'))start--;
		while(start>0&&lr[start-1]!=' '&&lr[start-1]!='\t')start--;
		if(start<q->col){
			int n=q->col-start;
			if(remove_range(q,q->row,start,n)){q->col=start;ensurecursor(q);}else notice="out of memory";
		}
		return;
	}
	if(k=='\n'||k=='\r'){
		char line[256]="\n";int n=0;
		struct row*w=q->rows+q->row;
		while(alone&&!q->hassel&&n<q->col&&n<254&&(w->s[n]==' '||w->s[n]=='\t')){line[n+1]=w->s[n];n++;}
		put_text(q,line,n+1);
		return;
	}
	if(k=='\t'||(k>=32&&k<127)){
		char ch=(char)k;int over=q->hassel;
		if(put_text(q,&ch,1)&&!over)joinops(q);
	}
}
static int moves(uchar k){return (k>=KEY_UP&&k<=KEY_PGDN)||k==1||k==2||k==5||k==6||k==14||k==16;}
static void filekey(int i,uchar k){
	struct win*q=wins+i;
	int move=moves(k);
	if(k==0){q->mark=1;q->mr=q->row;q->mc=q->col;q->hassel=0;return;}
	if(q->kind!=W_FILE){
		if(k=='\n'){openword(q,q->row,clamp(q->col,0,q->rows[q->row].n-1));return;}
		if(!move&&k!=3)return;
	}
	editkey(i,k);
	if(!move){q->mark=0;return;}
	if(!q->mark)return;
	int back=q->row<q->mr||(q->row==q->mr&&q->col<q->mc);
	q->sr=back?q->row:q->mr;q->sc=back?q->col:q->mc;
	q->er=back?q->mr:q->row;q->ec=back?q->mc:q->col;
	q->hassel=q->sr!=q->er||q->sc!=q->ec;
}
static void intext(const char*s,int n){
	if(renaming){
		if(renamelen+n>=PATHW)return;
		for(int i=renamelen;i>renamepos;i--)renamebuf[i+n-1]=renamebuf[i-1];
		for(int i=0;i<n;i++)renamebuf[renamepos+i]=s[i];
		renamelen+=n;renamepos+=n;renamebuf[renamelen]=0;
		return;
	}
	struct win*q=cur();
	if(!q||q->kind!=W_FILE)return;
	int over=q->hassel;
	if(put_text(q,s,n)&&!over)joinops(q);
}
static void rename_start(void){
	struct win*q=cur();
	if(!q||q->kind!=W_FILE)return;
	copystr(renamebuf,sizeof(renamebuf),q->name);
	renamelen=len(renamebuf);renamepos=renamelen;renaming=1;
}
static void rename_apply(void){
	struct win*q=cur();
	if(q&&q->kind==W_FILE&&renamelen>0){
		char full[PATHW];
		if(path_join(full,sizeof(full),q->dir,renamebuf)<0)notice="invalid path";
		else{
			int clash=0;
			for(int i=0;i<NWIN;i++)
				if(i!=active&&wins[i].used&&wins[i].kind==W_FILE&&eq(wins[i].name,full))clash=1;
			struct stat st;
			if(clash)notice="name already open";
			else if(stat(full,&st)==0&&st.type==DIR)notice="is a directory";
			else{
				copystr(q->name,sizeof(q->name),full);
				dirname_of(full,q->dir,sizeof(q->dir));
				notice=0;
			}
		}
	}
	renaming=0;
}
static void order_apply(void){
	struct win*q=cur();
	char*s=renamebuf;int n=0;
	renaming=0;
	while(*s==' ')s++;
	if(!q||!*s)return;
	copystr(order,sizeof(order),s);
	while(s[n]>='0'&&s[n]<='9')n++;
	if(!s[n]&&n<9){
		int line=0;
		while(*s)line=line*10+*s++-'0';
		setpos(q,line-1,0);notice=0;
	}else if(*s=='/'){
		if(s[1])do_look(q,s+1,len(s+1));
		else if(searchbuf&&*searchbuf)do_look(q,searchbuf,len(searchbuf));
	}else if(*s=='|'||*s=='<'||*s=='>')filter(q,*s,s+1);
	else execute_text(q,s,len(s));
}
static void rename_key(int k){
	if(k==27||k==3){renaming=0;return;}
	if(k=='\n'||k=='\r'){if(renaming==1)rename_apply();else order_apply();return;}
	if(k==KEY_UP&&renaming==2){copystr(renamebuf,sizeof(renamebuf),order);renamelen=renamepos=len(renamebuf);return;}
	if(k==21){renamelen=renamepos=renamebuf[0]=0;return;}
	if(k==8||k==127){
		if(renamepos>0){
			for(int i=renamepos-1;i<renamelen-1;i++)renamebuf[i]=renamebuf[i+1];
			renamelen--;renamepos--;renamebuf[renamelen]=0;
		}
		return;
	}
	if(k==KEY_LEFT){if(renamepos>0)renamepos--;return;}
	if(k==KEY_RIGHT){if(renamepos<renamelen)renamepos++;return;}
	if(k==KEY_HOME){renamepos=0;return;}
	if(k==KEY_END){renamepos=renamelen;return;}
	if(k>=32&&k<127&&renamelen<PATHW-1){
		for(int i=renamelen;i>renamepos;i--)renamebuf[i]=renamebuf[i-1];
		renamebuf[renamepos++]=(char)k;renamelen++;renamebuf[renamelen]=0;
	}
}
static const char *helptext=
	"left click   place the cursor, drag to select\n"
	"middle click run the selection, the command or the word\n"
	"right click  open the file or find the word\n"
	"\n"
	"ctrl-o order   ctrl-l open or find   ctrl-space select\n"
	"ctrl-t next pane   ctrl-d big pane\n"
	"ctrl-c snarf   ctrl-x cut    ctrl-v paste\n"
	"ctrl-s put     ctrl-z undo   ctrl-y redo\n"
	"ctrl-k ctrl-u ctrl-w  kill to the end, to the start, a word\n"
	"ctrl-r rename  ctrl-g help   ctrl-q quit\n"
	"\n"
	"orders\n"
	"120          line 120\n"
	"/text        find, / again\n"
	"|sort        the selection or the file through a command\n"
	"<date        put its output here\n"
	">wc          only send it\n"
	"make         run it, $1 is the file\n"
	"New x  Look x  Get  Big  Put  Del\n";
static void helpwindow(void){
	char base[PATHW];base[0]=0;
	if(active>=0&&wins[active].used&&wins[active].dir[0])copystr(base,sizeof(base),wins[active].dir);
	else copystr(base,sizeof(base),cwd);
	int i=allocwin(W_OUT);
	if(i<0)return;
	struct win*q=wins+i;
	copystr(q->name,sizeof(q->name),"apex help");
	copystr(q->dir,sizeof(q->dir),base);
	out_append(q,helptext,len(helptext));
	setpos(q,0,0);
}

static void gclear(void){
	for(int y=0;y<rows;y++)for(int x=0;x<cols;x++)screen[y*cols+x]=(struct cell){' ',0,0};
}
static void gput(int y,int x,uint cp,int attr,int w){
	if(y<0||y>=rows||x<0||x>=cols)return;
	if(cp>0xffff)cp=0xfffd;
	screen[y*cols+x]=(struct cell){(ushort)cp,(uchar)attr,0};
	for(int k=1;k<w&&x+k<cols;k++)screen[y*cols+x+k]=(struct cell){0,(uchar)attr,1};
}
static void gs(int y,int x,const char*s,int attr,int maxx){
	int i=0,n=len(s);
	while(i<n&&x<maxx){
		uint cp;int used=utf8decode(s,n,i,&cp);int w=cpwidth(cp);
		gput(y,x,cp,attr,w);
		x+=w;i+=used;
	}
}
static void drawtag(struct win*q,int y,int isactive,int maxx){
	char full[PATHW+80];int n=tagtext(q,full,sizeof(full));
	for(int k=0;k<n&&k<maxx;k++){
		int sel=q->tagsel&&k>=q->tags&&k<q->tage;
		int attr=isactive?!sel:sel;
		gput(y,k,(uchar)full[k],attr,1);
	}
}
static void drawchunk(struct win*q,int row,int part,int y,int maxx){
	int l=q->rows[row].n;char*lr=q->rows[row].s;
	int start=part*maxx,end=start+maxx;
	int sels=-1,sele=-1;
	if(q->hassel&&row>=q->sr&&row<=q->er){
		int a=row==q->sr?q->sc:0,b=row==q->er?q->ec:l;
		if(a<0)a=0;
		if(a>l)a=l;
		if(b<a)b=a;
		if(b>l)b=l;
		int ca=row_cell_of_byte(lr,l,a),cb=row_cell_of_byte(lr,l,b);
		if(cb>ca){sels=ca;sele=cb;}
	}
	int cell=0,i=0;
	while(i<l){
		uint cp=0;int w=1,used=1;
		if(lr[i]=='\t'){w=8-cell%8;used=1;cp=' ';}
		else{used=utf8decode(lr,l,i,&cp);w=cpwidth(cp);if(used<1)used=1;}
		int inv=sels>=0&&cell>=sels&&cell<sele;
		if(cell+w>start&&cell<end){
			int dc=cell<start?start:cell;
			int dw=w-(dc-cell);
			if(dc+dw>end)dw=end-dc;
			if(dw>0){
				if(lr[i]=='\t')for(int k=0;k<dw;k++)gput(y,dc+k,' ',inv,1);
				else if(dw==w)gput(y,dc,cp,inv,w);
				else for(int k=0;k<dw;k++)gput(y,dc+k,' ',inv,1);
			}
		}
		cell+=w;i+=used;
	}
}
static void drawbody(struct win*q,int y0,int nrows){
	int total=visualrows(q);
	if(nrows<1)return;
	int first=clamp(q->scroll,0,total>nrows?total-nrows:0);
	int k=0;
	for(int row=0;row<q->nrows;row++){
		int ch=chunks(q,row);
		if(k+ch<=first){k+=ch;continue;}
		for(int part=0;part<ch;part++,k++){
			if(k<first)continue;
			if(k>=first+nrows)return;
			drawchunk(q,row,part,y0+(k-first),cols);
		}
	}
}
static void drawstatus(int y){
	for(int x=0;x<cols;x++)gput(y,x,' ',1,1);
	const char*msg=notice;
	char buf[PATHW+80];
	if(renaming){
		int n=0;const char*p=asks[renaming];
		while(*p&&n<(int)sizeof(buf)-1)buf[n++]=*p++;
		for(int k=0;k<renamelen&&n<(int)sizeof(buf)-1;k++)buf[n++]=renamebuf[k];
		buf[n]=0;msg=buf;
	}
	if(!msg){
		struct win*q=cur();
		if(q){
			int n=0;const char*p=q->name;while(*p&&n<PATHW-1)buf[n++]=*p++;
			if(n<(int)sizeof(buf)-1)buf[n++]=' ';
			n+=fmtint(buf+n,q->row+1);
			buf[n++]=':';
			n+=fmtint(buf+n,q->col+1);
			if(q->modified){const char*m=" *";while(*m&&n<(int)sizeof(buf)-1)buf[n++]=*m++;}
			buf[n]=0;msg=buf;
		}else msg="apex";
	}
	gs(y,0,msg,1,cols);
}
static void layout(void){
	int avail=rows-1;if(avail<1)avail=1;
	int n=0;for(int i=0;i<NWIN;i++)if(wins[i].used)n++;
	int y=0,left=n;
	for(int i=0;i<NWIN;i++){
		pane_y[i]=pane_h[i]=0;
		if(!wins[i].used)continue;
		int h=big&&n>1?i==active?avail-n+1:1:(avail-y)/left;
		if(h<2&&!big)h=2;
		if(y+h>avail)h=avail-y;
		if(h<0)h=0;
		pane_y[i]=y;pane_h[i]=h;y+=h;left--;
	}
}
static void render(void){
	gclear();
	layout();
	for(int i=0;i<NWIN;i++){
		if(!wins[i].used)continue;
		struct win*q=wins+i;
		int y=pane_y[i],h=pane_h[i];
		if(h<1)continue;
		drawtag(q,y,i==active,cols);
		if(h>1)drawbody(q,y+1,h-1);
	}
	drawstatus(rows-1);
}
static char obuf[8192];
static int olen;
static void oflush(void){
	int off=0;
	while(off<olen){
		int n=olen-off;if(n>PIPE_MAX)n=PIPE_MAX;
		int w=write(1,obuf+off,n);
		if(w<=0)break;
		off+=w;
	}
	olen=0;
}
static void oputc(int c){
	if(olen==(int)sizeof(obuf))oflush();
	obuf[olen++]=(char)c;
}
static void oput(const char*s){while(*s)oputc(*s++);}
static void onum(int v){char t[12];int n=fmtint(t,v);for(int i=0;i<n;i++)oputc(t[i]);}
static int cursorpos(int*cy,int*cx){
	if(renaming){
		*cy=rows-1;
		*cx=clamp(len(asks[renaming])+renamepos,0,cols-1);
		return 1;
	}
	struct win*q=cur();
	if(!q)return 0;
	int i=(int)(q-wins);
	int nr=bodyrows(q);
	int total=visualrows(q);
	int first=clamp(q->scroll,0,total>nr?total-nr:0);
	int vis=cursor_visual(q);
	int y=pane_y[i]+1+vis-first;
	if(y<pane_y[i]+1)y=pane_y[i]+1;
	if(y>=pane_y[i]+pane_h[i])y=pane_y[i]+pane_h[i]-1;
	q->row=clamp(q->row,0,q->nrows-1);
	q->col=clamp(q->col,0,q->rows[q->row].n);
	int cell=row_cell_of_byte(q->rows[q->row].s,q->rows[q->row].n,q->col);
	*cy=y;*cx=cell%cols;
	return 1;
}
static void present(void){
	for(int y=0;y<rows;y++){
		int diff=fullredraw,last=-1;
		for(int x=0;x<cols;x++){
			struct cell*c=&screen[y*cols+x];
			if(c->cp!=shown[y*cols+x].cp||c->attr!=shown[y*cols+x].attr||c->skip!=shown[y*cols+x].skip)diff=1;
			if(c->cp!=' '&&c->cp!=0)last=x;
		}
		if(!diff)continue;
		oput("\033[");onum(y+1);oputc(';');onum(1);oputc('H');
		int attr=-1;
		for(int x=0;x<=last;x++){
			struct cell*c=&screen[y*cols+x];
			if(c->skip)continue;
			if(c->attr!=attr){oput(c->attr?"\033[7m":"\033[27m");attr=c->attr;}
			char u[4];int n=utf8encode(c->cp,u);
			for(int k=0;k<n;k++)oputc(u[k]);
		}
		oput("\033[K");
		for(int x=0;x<cols;x++)shown[y*cols+x]=screen[y*cols+x];
	}
	int cy,cx;
	if(cursorpos(&cy,&cx)){oput("\033[");onum(cy+1);oputc(';');onum(cx+1);oputc('H');}
	oflush();
	fullredraw=0;
}

static void filekey(int i,uchar k);
static void insize(int r,int c){
	if(r<2)r=2;
	if(c<8)c=8;
	struct cell*a=calloc(r*c,sizeof(*a)),*b=calloc(r*c,sizeof(*b));
	if(!a||!b){free(a);free(b);notice="out of memory";return;}
	free(screen);free(shown);
	screen=a;shown=b;rows=r;cols=c;sized=1;redraw=1;fullredraw=1;
}
static void inmouse(int b,int x,int y,int release){
	int i=-1;
	for(int k=0;k<NWIN;k++)if(wins[k].used&&y>=pane_y[k]&&y<pane_y[k]+pane_h[k]){i=k;break;}
	if(i<0)return;
	active=i;
	if(b&64){
		int n=bodyrows(wins+i);
		int max=visualrows(wins+i)-n;if(max<0)max=0;
		wins[i].scroll=clamp(wins[i].scroll+((b&1)?3:-3),0,max);
		return;
	}
	int btn=b&3;
	if(b&32){
		if(seldrag&&!release)update_sel(x,y);
		return;
	}
	if(!release){
		if(btn==0){
			if(y==pane_y[i])start_tagsel(i,x);
			else if(y>pane_y[i])start_bodysel(i,x,y);
		}else if(btn==1)execute_at(i,x,y);
		else if(btn==2)right_look(i,x,y);
	}else{
		if(btn==0&&seldrag)finish_sel(0);
	}
}
static void inkey(int k){
	struct win*q=cur();
	if(renaming){rename_key(k);return;}
	if(!q)return;
	if(k!=17)leaving=0;
	if(k==17){
		int mod=0;
		for(int i=0;i<NWIN;i++)if(wins[i].used&&wins[i].kind==W_FILE&&wins[i].modified)mod=1;
		if(mod&&!leaving){leaving=1;notice="not saved";}
		else quit=1;
		return;
	}
	if(k==15){renaming=2;renamelen=renamepos=renamebuf[0]=0;return;}
	if(k==20){do active=(active+1)%NWIN;while(!wins[active].used);return;}
	if(k==4){big=!big;return;}
	if(k==12){if(q->hassel||q->tagsel||!openword(q,q->row,clamp(q->col,0,q->rows[q->row].n-1)))look_context(q);return;}
	if(k==18){rename_start();return;}
	if(k==7){helpwindow();return;}
	filekey(active,(uchar)k);
}
static int parsenum(const uchar*p,int n,int*at){
	int v=0;
	while(*at<n&&p[*at]>='0'&&p[*at]<='9'){v=v*10+p[*at]-'0';(*at)++;}
	return v;
}
static void csi(const uchar*p,int n,uchar final){
	if(n>0&&p[0]=='<'){
		int at=1;
		int b=parsenum(p,n,&at);
		if(at<n&&p[at]==';')at++;
		int x=parsenum(p,n,&at);
		if(at<n&&p[at]==';')at++;
		int y=parsenum(p,n,&at);
		if(final=='M'||final=='m')inmouse(b,x-1,y-1,final=='m');
		return;
	}
	int nums[4],nn=0,at=0;
	while(at<n&&nn<4){
		nums[nn++]=parsenum(p,n,&at);
		if(at<n&&p[at]==';')at++;
		else break;
	}
	if(final=='t'&&nn>=3&&nums[0]==8){insize(nums[1],nums[2]);return;}
	if(final=='A')inkey(KEY_UP);
	else if(final=='B')inkey(KEY_DOWN);
	else if(final=='C')inkey(KEY_RIGHT);
	else if(final=='D')inkey(KEY_LEFT);
	else if(final=='H')inkey(KEY_HOME);
	else if(final=='F')inkey(KEY_END);
}
static void feed(const uchar*data,int n){
	if(n>(int)sizeof(inbuf)-inlen)n=sizeof(inbuf)-inlen;
	for(int k=0;k<n;k++)inbuf[inlen++]=data[k];
	int i=0;
	while(i<inlen){
		uchar c=inbuf[i];
		if(c==27){
			if(i+1>=inlen){if(!renaming)break;i++;inkey(27);continue;}
			if(inbuf[i+1]!='['){i++;continue;}
			int j=i+2;
			while(j<inlen&&!(inbuf[j]>=0x40&&inbuf[j]<=0x7e))j++;
			if(j>=inlen)break;
			csi(inbuf+i+2,j-(i+2),inbuf[j]);
			i=j+1;
			continue;
		}
		if(c>=0xc0){
			int need=(c&0xe0)==0xc0?2:(c&0xf0)==0xe0?3:(c&0xf8)==0xf0?4:1;
			if(need==1){i++;continue;}
			if(i+need>inlen)break;
			int ok=1;
			for(int k=1;k<need;k++)if((inbuf[i+k]&0xc0)!=0x80)ok=0;
			if(ok){intext((char*)inbuf+i,need);i+=need;}
			else i++;
			continue;
		}
		i++;
		alone=i==inlen;
		inkey(c);
	}
	int left=inlen-i;
	for(int k=0;k<left;k++)inbuf[k]=inbuf[i+k];
	inlen=left;
	redraw=1;
}

int main(int ac,char**av){
	if(S(GETCWD,cwd,sizeof(cwd),0)<0){cwd[0]='/';cwd[1]=0;}
	int givensize=0;
	insize(rows,cols);sized=0;
	for(int i=1;i<ac;i++){
		if(eq(av[i],"-g")&&i+1<ac){
			char*s=av[++i];int r=0,c=0;
			while(*s>='0'&&*s<='9')r=r*10+*s++-'0';
			if(*s=='x'||*s=='X')s++;
			while(*s>='0'&&*s<='9')c=c*10+*s++-'0';
			if(r>0&&c>0){insize(r,c);givensize=1;}
		}
	}
	struct mxtermios saved,raw;int tty=!S(TTYGET,0,&saved,0);
	if(tty){raw=saved;raw.lflag=0;S(TTYSET,0,&raw,0);}
	oput("\033[?9001h\033[?1000h\033[?1006h");
	if(!givensize)oput("\033[18t");
	oflush();
	if(!givensize){
		for(int t=0;t<100&&!sized;t++){
			if(S(READY,0,RD,0)>0){
				char b[128];int n=read(0,b,sizeof(b));
				if(n>0)feed((uchar*)b,n);
			}else S(SLEEP,1,0,0);
		}
	}
	for(int i=1;i<ac;i++)if(eq(av[i],"-g"))i++;else openarg(cwd,av[i]);
	if(!nwins)newempty();
	redraw=1;
	while(!quit){
		int did=0;
		if(S(READY,0,RD,0)>0){
			char b[256];int n=read(0,b,sizeof(b));
			if(n<=0)break;
			feed((uchar*)b,n);did=1;
		}
		for(int i=0;i<NWIN;i++){
			struct win*q=wins+i;
			if(!q->used||q->outfd<0)continue;
			if(S(READY,q->outfd,RD,0)>0){
				char b[512];int n=read(q->outfd,b,sizeof(b));
				if(n<=0){
					close(q->outfd);q->outfd=-1;
					if(q->pid>0){int rc=0;wait(q->pid,&rc);q->pid=0;}
					if(q->top)setpos(q,0,0);
				}else out_append(q,b,n);
				did=1;redraw=1;
			}
		}
		if(redraw){render();present();redraw=0;}
		if(!did&&!quit)S(SLEEP,1,0,0);
	}
	oput("\033[27m\033[?1006l\033[?1000l\033[?9001l\033[");onum(rows);oput(";1H\n");
	oflush();
	if(tty)S(TTYSET,0,&saved,0);
	for(int i=0;i<NWIN;i++)if(wins[i].used)closewin(i);
	return 0;
}
