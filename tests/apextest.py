#!/usr/bin/env python3
"""Host-only apex editor buffer, selection, undo, tag and look tests."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parent.parent
APEX = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define main apex_main
#include "user/apex.c"
#undef main
#include <stdlib.h>
static char *disk;static int disksize,diskat;
long sys(int n,syscall_arg a,syscall_arg b,syscall_arg c){
 if(n==WRITE)return c;
 if(n==OPEN)return 5;
 if(n==STAT){if(disk)((struct stat*)b)->type=REG;return 0;}
 if(n==READ&&a==5){int k=disksize-diskat;if(k>(int)c)k=c;memcpy((char*)b,disk+diskat,k);diskat+=k;return k;}
 return 0;
}
static void reset(void){
 for(int i=0;i<NWIN;i++)closewin(i);
 insize(24,80);sized=0;active=-1;nwins=0;quit=0;redraw=0;
 snarf_len=0;if(searchbuf)searchbuf[0]=0;notice=0;
 seldrag=0;selwin=-1;seltag=0;selmoved=0;
 for(int i=0;i<NWIN;i++){pane_y[i]=pane_h[i]=0;}
}
static char *row(struct win*q,int r){return q->rows[r].s;}
static void start_file(const char*name){
 int i=allocwin(W_FILE);struct win*q=wins+i;
 copystr(q->name,sizeof(q->name),name);
 dirname_of(name,q->dir,sizeof(q->dir));
 buildtag(q);
}
static void tabs_test(void){
 reset();
 assert(row_cells("a\tb",3)==9);
 assert(row_cell_of_byte("a\tb",3,2)==8);
 assert(row_byte_at_cell("a\tb",3,4)==1);
 const char*u="A／Z";int n=len(u);
 assert(row_cells(u,n)==4);
 assert(row_cell_of_byte(u,n,1)==1);
 assert(row_cell_of_byte(u,n,4)==3);
 assert(row_byte_at_cell(u,n,1)==1);
 assert(row_byte_at_cell(u,n,2)==1);
 assert(row_byte_at_cell(u,n,3)==4);
 puts("tab stops and wide character cell mapping: PASS");
}
static void edit_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 assert(edit_insert(q,0,0,"abc\ndef",7));
 assert(q->nrows==2&&q->rows[0].n==3&&q->rows[1].n==3);
 assert(!memcmp(row(q,0),"abc",3)&&!memcmp(row(q,1),"def",3));
 q->undon=q->opn=0;q->modified=0;setpos(q,0,0);
 q->hassel=1;q->sr=0;q->sc=1;q->er=1;q->ec=2;
 cut_selection(q);
 assert(snarf_len==5&&!memcmp(snarf,"bc\nde",5));
 assert(q->nrows==1&&q->rows[0].n==2&&!memcmp(row(q,0),"af",2));
 paste_clipboard(q);
 assert(q->nrows==2&&!memcmp(row(q,0),"abc",3)&&!memcmp(row(q,1),"def",3));
 q->undon=q->opn=0;q->modified=0;setpos(q,0,0);
 assert(edit_insert(q,0,0,"X",1));
 do_undo(q);
 assert(q->nrows==2&&q->rows[0].n==3&&q->rows[1].n==3&&!memcmp(row(q,0),"abc",3));
 do_redo(q);
 assert(q->nrows==2&&q->rows[0].n==4&&!memcmp(row(q,0),"Xabc",4));
 do_undo(q);
 assert(q->nrows==2&&q->rows[0].n==3&&!memcmp(row(q,0),"abc",3));
 puts("buffer insert, cut, paste, undo and redo: PASS");
}
static void snarf_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 assert(edit_insert(q,0,0,"abc",3));
 char full[PATHW+80];int flen=tagtext(q,full,sizeof(full));
 int cutpos=-1;
 for(int k=0;k+3<=flen;k++)if(!memcmp(full+k,"Cut",3)){cutpos=k;break;}
 assert(cutpos>=0);
 q->tagsel=1;q->tags=cutpos;q->tage=cutpos+3;
 runbuiltin(q,"Snarf",5);
 assert(snarf_len==3&&!memcmp(snarf,"Cut",3));
 q->tagsel=0;q->hassel=1;q->sr=0;q->sc=0;q->er=0;q->ec=3;
 runbuiltin(q,"Snarf",5);
 assert(snarf_len==3&&!memcmp(snarf,"abc",3));
 puts("tag and body Snarf builtin: PASS");
}
static void look_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 assert(edit_insert(q,0,0,"abc\ndef",7));
 setpos(q,0,0);
 assert(do_look(q,"def",3));
 assert(q->hassel&&q->sr==1&&q->sc==0&&q->er==1&&q->ec==3);
 assert(!do_look(q,"def",3));
 puts("look search, selection and wrap failure: PASS");
}
static void tagclick_test(void){
 reset();start_file("/");
 struct win*q=wins;
 layout();
 char full[PATHW+80];int flen=tagtext(q,full,sizeof(full));
 int newpos=-1;
 for(int k=0;k+3<=flen;k++)if(!memcmp(full+k,"New",3)){newpos=k;break;}
 assert(newpos>=0);
 q->tagsel=0;q->hassel=0;
 inmouse(0,newpos,0,0);
 assert(q->tagsel&&q->tags==newpos&&q->tage==newpos+3);
 inmouse(0,newpos,0,1);
 assert(nwins==2&&wins[1].kind==W_FILE&&wins[1].nrows==1);
 assert(wins[1].name[0]=='/');
 puts("tag press selection and New click: PASS");
}
static void bodymouse_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 assert(edit_insert(q,0,0,"abcdef",6));
 q->hassel=0;q->tagsel=0;setpos(q,0,0);
 layout();
 int by=pane_y[0]+1;
 inmouse(0,0,by,0);
 inmouse(32,2,by,0);
 inmouse(0,2,by,1);
 assert(q->hassel&&q->sr==0&&q->sc==0&&q->er==0&&q->ec==2);
 q->hassel=0;q->tagsel=0;setpos(q,0,0);
 int nameat=len(q->tag)+1;
 inmouse(0,nameat+1,0,0);
 inmouse(0,nameat+1,0,1);
 assert(q->tagsel&&q->tags==nameat&&q->tage==nameat+6);
 puts("body drag selection and tag click without command: PASS");
}
static void rename_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 inkey(18);
 assert(renaming&&renamepos==renamelen);
 while(renamelen>0)rename_key(8);
 const char*name="renamed.txt";
 for(const char*p=name;*p;p++)rename_key(*p);
 rename_key('\n');
 assert(!renaming);
 assert(eq(q->name,"/tmp/renamed.txt"));
 inkey(18);
 rename_key(27);
 assert(!renaming&&eq(q->name,"/tmp/renamed.txt"));
 puts("rename mode edit, apply and cancel: PASS");
}
static void help_test(void){
 reset();start_file("/tmp/t");
 int before=nwins;
 inkey(7);
 assert(nwins==before+1);
 struct win*q=wins+1;
 assert(q->used&&q->kind==W_OUT);
 assert(q->rows[0].n>0&&!memcmp(q->rows[0].s,"left click",10));
 puts("help pane opens with the key reference: PASS");
}
static void render_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 assert(edit_insert(q,0,0,"a\tb",3));
 setpos(q,0,0);
 layout();render();
 assert(screen[1*cols+0].cp=='a'&&!screen[1*cols+0].skip);
 for(int x=1;x<8;x++)assert(screen[1*cols+x].cp==' '&&!screen[1*cols+x].skip);
 assert(screen[1*cols+8].cp=='b'&&!screen[1*cols+8].skip);
 puts("render places tab stops as separate cells: PASS");
}
static void output_test(void){
 reset();
 int i=allocwin(W_OUT);struct win*q=wins+i;
 out_append(q,"hello\nworld",11);
 assert(q->nrows==2);
 assert(q->rows[0].n==5&&!memcmp(row(q,0),"hello",5));
 assert(q->rows[1].n==5&&!memcmp(row(q,1),"world",5));
 puts("output window text append: PASS");
}
static int flat(struct win*q,char*d){
 int n=0;
 for(int r=0;r<q->nrows;r++){if(r)d[n++]='\n';memcpy(d+n,q->rows[r].s,q->rows[r].n);n+=q->rows[r].n;}
 return n;
}
static void place_(const char*d,int at,int*row,int*col){*row=*col=0;for(int i=0;i<at;i++)if(d[i]=='\n'){++*row;*col=0;}else ++*col;}
static void model_test(void){
 enum{CAP=1<<20,STEPS=6000};
 static char now[CAP],got[CAP];static struct{char*s;int n;}past[STEPS+1];
 int n=0,at=0,top=0;
 reset();start_file("/tmp/t");
 struct win*q=wins;srand(12);
 past[0].s=strdup("");past[0].n=0;
 for(int i=0;i<STEPS;i++){
  int what=rand()%10,row,col;
  if(what<2&&at){do_undo(q);at--;}
  else if(what<4&&at<top){do_redo(q);at++;}
  else{
   if(what<7||!n){
    char add_[200];int m=1+rand()%(rand()%20?6:199),w=rand()%(n+1);
    for(int k=0;k<m;k++)add_[k]=rand()%5?'a'+rand()%26:'\n';
    place_(now,w,&row,&col);assert(edit_insert(q,row,col,add_,m));
    memmove(now+w+m,now+w,n-w);memcpy(now+w,add_,m);n+=m;
   }else{
    int w=rand()%n,m=1+rand()%(rand()%20?8:300);if(m>n-w)m=n-w;
    place_(now,w,&row,&col);assert(remove_range(q,row,col,m));
    assert(!memcmp(selbuf,now+w,m));
    memmove(now+w,now+w+m,n-w-m);n-=m;
   }
   while(top>at)free(past[top--].s);
   top=++at;past[at].s=malloc(n+1);memcpy(past[at].s,now,n);past[at].n=n;
  }
  n=past[at].n;memcpy(now,past[at].s,n);
  if(i%7==0||what<4){assert(flat(q,got)==n&&!memcmp(got,now,n));}
  for(int r=0;i%50==0&&r<q->nrows;r++)if(q->rows[r].cells>=0)assert(q->rows[r].cells==row_cells(q->rows[r].s,q->rows[r].n));
  if(i%50==0)visualrows(q);
 }
 while(at){do_undo(q);at--;}
 assert(q->nrows==1&&!q->rows[0].n);
 while(top)free(past[top--].s);
 free(past[0].s);
 puts("6000 random edits, undo and redo against a plain string: PASS");
}
static void big_test(void){
 reset();
 enum{LINES_=100000};
 disk=malloc(LINES_*60+300000);disksize=diskat=0;
 for(int i=0;i<LINES_;i++)disksize+=sprintf(disk+disksize,"line %d of a file with many lines\n",i);
 memset(disk+disksize,'w',250000);disksize+=250000;
 assert(openarg("/","/tmp/big")==0);
 struct win*q=wins;
 assert(q->nrows==LINES_+1&&q->rows[LINES_].n==250000&&!memcmp(q->rows[70000].s,"line 70000 of",13));
 static char back[1<<23];assert(flat(q,back)==disksize&&!memcmp(back,disk,disksize));
 setpos(q,99999,0);assert(edit_insert(q,99999,0,"new\n",4));do_look(q,"line 99999 ",11);assert(q->sr==100000);
 q->hassel=1;q->sr=10;q->sc=0;q->er=90010;q->ec=0;cut_selection(q);
 assert(q->nrows==10002&&snarf_len>3000000);paste_clipboard(q);assert(q->nrows==100002);
 do_undo(q);do_undo(q);do_undo(q);assert(flat(q,back)==disksize&&!memcmp(back,disk,disksize));
 for(int i=0;i<200;i++)inkey(KEY_DOWN);
 render();free(disk);disk=0;
 puts("100000 lines, a 250000 byte line and a 3 MB clipboard: PASS");
}
static void runaway_test(void){
 reset();
 int i=allocwin(W_OUT);struct win*q=wins+i;char b[64];
 for(int k=0;k<120000;k++)out_append(q,b,sprintf(b,"number %d\n",k));
 assert(q->nrows<=OUTROWS&&q->nrows>=OUTROWS/2);
 assert(!memcmp(q->rows[q->nrows-2].s,"number 119999",13)&&!memcmp(q->rows[q->nrows-20000].s,"number 100001",13));
 int kept=q->nrows;for(int k=0;k<OUTWIDTH*2+5;k++)out_append(q,"z",1);
 assert(q->nrows==kept+2&&q->rows[q->nrows-1].n==5);
 reset();rows=25;
 int n=0;while(allocwin(W_FILE)>=0)n++;
 assert(n==12&&!strcmp(notice,"no room for another window"));
 puts("endless output is trimmed, windows are limited by the screen: PASS");
}
static void layout_test(void){
 for(int height=3;height<60;height++){
  reset();insize(height,80);
  while(allocwin(W_FILE)>=0);
  layout();
  int y=0,low=height,high=0;
  for(int i=0;i<nwins;i++){assert(pane_y[i]==y);y+=pane_h[i];if(pane_h[i]<low)low=pane_h[i];if(pane_h[i]>high)high=pane_h[i];}
  assert(y==height-1&&low>=2&&high<=low+1);
 }
 puts("panes share every screen height evenly: PASS");
}
static void keys_(const char*p){while(*p)inkey((uchar)*p++);}
static int holds(struct win*q,const char*want){static char d[4096];int n=flat(q,d);return n==(int)strlen(want)&&!memcmp(d,want,n);}
static void typing_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 keys_("\tif (a)\n\tgo();\nend");
 assert(holds(q,"\tif (a)\n\t\tgo();\n\t\tend"));
 inkey(26);assert(holds(q,"\tif (a)\n\t\tgo();\n\t\t"));
 inkey(25);assert(holds(q,"\tif (a)\n\t\tgo();\n\t\tend"));
 inkey(5);const char*paste="\n  x\n  y";feed((uchar*)paste,8);
 assert(holds(q,"\tif (a)\n\t\tgo();\n\t\tend\n  x\n  y"));
 reset();start_file("/tmp/t");
 keys_("one two");inkey(26);assert(holds(q,"one "));inkey(26);assert(holds(q,"")&&!q->undon);
 keys_("one two");inkey(1);inkey(0);for(int i=0;i<3;i++)inkey(KEY_RIGHT);
 assert(q->hassel&&q->sc==0&&q->ec==3);
 keys_("1");assert(holds(q,"1 two")&&!q->mark);
 inkey(26);assert(holds(q,"one two"));inkey(25);assert(holds(q,"1 two"));
 puts("indent, paste, word undo, keyboard selection and replacing: PASS");
}
static void order_(const char*s){inkey(15);assert(renaming==2);keys_(s);inkey('\n');assert(!renaming);}
static void order_test(void){
 reset();start_file("/tmp/t");
 struct win*q=wins;
 keys_("alpha\nbeta\nalpha");
 order_("2");assert(q->row==1&&q->col==0);
 order_("99");assert(q->row==2);
 order_("/alpha");assert(q->row==2&&q->hassel);
 order_("/");assert(q->row==0);
 order_("Look beta");assert(q->row==1);
 inkey(15);inkey(KEY_UP);assert(!strcmp(renamebuf,"Look beta"));
 uchar esc=27;feed(&esc,1);assert(!renaming);
 order_("Del");assert(q->used&&!strcmp(notice,"not saved"));
 keys_("x");order_("Del");assert(q->used);order_("Del");assert(!q->used&&quit);
 reset();start_file("/tmp/t");keys_("x");
 inkey(17);assert(!quit);inkey(KEY_UP);inkey(17);assert(!quit);inkey(17);assert(quit);
 puts("orders for lines, searching and commands, unsaved text is kept once: PASS");
}
static void jump_test(void){
 char text[]="1\n22\n333\n4444\n";
 reset();int i=allocwin(W_OUT);struct win*q=wins+i;copystr(q->dir,PATHW,"/tmp");
 out_append(q,"a.c:4:3: error\na.c:2: bad\n",27);
 disk=text;disksize=sizeof(text)-1;diskat=0;
 inkey(KEY_UP);inkey(KEY_UP);assert(q->row==0);
 out_append(q,"more\n",5);assert(q->row==0);
 inkey('\n');
 assert(nwins==2&&eq(cur()->name,"/tmp/a.c")&&cur()->row==3&&cur()->col==2);
 inkey(20);assert(cur()==q);inkey(KEY_DOWN);inkey(12);
 assert(cur()->row==1&&nwins==2);
 inkey(4);layout();assert(pane_h[0]==1&&pane_h[1]==22);inkey(4);
 keys_("Z");assert(getfile(cur())<0&&holds(cur(),"1\nZ22\n333\n4444\n"));
 diskat=0;assert(getfile(cur())==1&&holds(cur(),text)&&!cur()->modified);
 disk=0;big=0;
 puts("jumping from an error to its line, panes and Get: PASS");
}
int main(void){
 typing_test();order_test();jump_test();
 tabs_test();layout_test();model_test();big_test();runaway_test();edit_test();snarf_test();look_test();tagclick_test();bodymouse_test();rename_test();help_test();render_test();output_test();
 return 0;
}
'''
if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as t:
        tmp = Path(t)
        src = tmp / 'apex.c'
        src.write_text(APEX)
        exe = tmp / 'apextest'
        subprocess.run(['gcc', '-g', '-O2', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I' + str(ROOT / 'tests/host'), '-fno-builtin', '-ffunction-sections', '-fdata-sections',
                        '-Wno-pointer-to-int-cast', '-Wno-int-to-pointer-cast', '-I' + str(ROOT), str(src), str(ROOT / 'user/rt.c'),
                        '-Wl,--gc-sections', '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, env={'ASAN_OPTIONS': 'detect_leaks=0'})
