#!/usr/bin/env python3
"""Exercise actual init control flow against deterministic syscall stubs."""
import tempfile,subprocess
from pathlib import Path
ROOT=Path(__file__).resolve().parent.parent
HARNESS=r'''
#include <stdint.h>
#include <assert.h>
#include <setjmp.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "user/u.h"
static jmp_buf stop,child;
static const struct {const char *conf;int status;const char *path,*arg;} steps[]={
 {"autostart = yes\nlogin = yes\n",0,"/bin/wm","--login"},
 {"autostart = yes\nlogin = yes\n",1,"/bin/wm","--login"},
 {"autostart = yes\nlogin = yes\n",0,"/bin/login",0},
 {"scale = 1\n autostart=yes\nlogin = no\n",0,"/bin/wm",0},
 {"autostart = yes\n",0,"/bin/sh",0},
 {"autostart = yes\n",0,"/bin/wm",0},
 {"login = yes\n",0,"/bin/login",0},
 {"autostart = no\n",0,"/bin/sh",0}};
static unsigned step;static int offset;
static int phase, launches, waits, resets, groups, exits, envok, banners;
static uint ticks;
static struct mxtermios original;
static int mockopen(const char *s){
 if(!strcmp(s,"/proc")||!strcmp(s,"/etc/passwd")||!strcmp(s,"/home/.lives"))return -1;
 if(!strcmp(s,"/etc/wm.conf")){offset=0;if(phase==2&&step==sizeof(steps)/sizeof(*steps))longjmp(stop,3);return phase==2?8:-1;}
 assert(!strcmp(s,"/etc/hostname"));return 9;}
static int mockread(int fd,char *b,int n){
 if(fd==9){assert(n==64);memcpy(b,"box\n",4);return 4;}
 const char *t=steps[step].conf+offset;int k=strlen(t);if(k>7)k=7;assert(fd==8&&k<=n);memcpy(b,t,k);offset+=k;return k;}
long sys(int op,syscall_arg a,syscall_arg b,syscall_arg c){
 switch(op){
 case OPEN:return mockopen((char*)a);
 case READ:return mockread(a,(char*)b,c);
 case CLOSE:assert(a==8||a==9);return 0;
 case STAT:assert(!strcmp((char*)a,"/etc/rc")||!strcmp((char*)a,"/upgrade"));return -2;
 case WRITE:assert(a==1&&strstr((char*)b,VERSION));banners++;return c;
 case TTYGET: assert(!a);memcpy((void*)b,&original,sizeof original);return 0;
 case GETPID:return 1;
 case HOSTNAME:assert(!memcmp((char*)a,"box",3)&&b==3&&c==1);return 0;
 case TTYSETPGRP:assert(!a&&b==1);groups++;return 0;
 case TTYSET:assert(!a&&!memcmp((void*)b,&original,sizeof original));assert(phase==2||c==(resets?2:0));resets++;return 0;
 case MONOTICKS:return ticks;
 case FORK:if(phase)return 0;if(++launches==2)longjmp(stop,1);return 2;
 case WAITX:assert((intptr_t)a==-1);if(phase==2){if(c)return -10;*(int*)b=steps[step++].status<<8;return 2;}
  if(c){assert(c==1);return waits++==2?4:-10;}
  if(waits++==0)return 3;*(int*)b=127<<8;return 2;
 case SLEEP:assert(a>0&&a<=10);ticks+=a;return 0;
 case EXEC:{char **av=(char**)b,**envp=(char**)c;
  if(phase==2){assert(!strcmp((char*)a,steps[step].path)&&!strcmp(av[0],steps[step].path));
   assert(steps[step].arg?!strcmp(av[1],steps[step].arg)&&!av[2]:!av[1]);longjmp(child,1);}
  assert(!strcmp((char*)a,"/bin/sh")&&!strcmp(av[0],"/bin/sh")&&!av[1]);
  for(;*envp;envp++)if(!strcmp(*envp,"LANG=C")||!strcmp(*envp,"TERM=xii")||!strcmp(*envp,"TMPDIR=/tmp"))envok++;
  return -8;}
 default:assert(0);return -1;
 }
}
static void mockexit(int status){assert(status==127);exits++;longjmp(stop,2);}
#undef fork
#define fork() (phase==2?(setjmp(child)?2:0):S(FORK,0,0,0))
#define exit(s) mockexit(s)
#define main init_main
@INIT@
#undef main
int main(int ac,char **av){(void)ac;(void)av;original.lflag=7;original.cc[0]=3;
 if(!setjmp(stop))init_main(0,0);
 assert(launches==2&&groups==2&&resets==2&&ticks==25&&waits>=4&&banners==1);
 phase=1;groups=resets=0;
 if(!setjmp(stop))init_main(0,0);
 assert(exits==1&&envok==3&&groups==1&&resets==1&&banners==2);
 phase=2;
 if(!setjmp(stop))init_main(0,0);
 assert(step==sizeof(steps)/sizeof(*steps));
 puts("PID 1 actual control flow PASS: terminal reset, orphan reap, backoff, exec environment, failure exit, sessions");return 0;}
'''
with tempfile.TemporaryDirectory() as t:
 p=Path(t)/'init.c';p.write_text(HARNESS.replace('@INIT@',(ROOT/'user/init.c').read_text().replace('#include "u.h"','')))
 e=p.with_suffix('');subprocess.run(['cc','-DVERSION="XII"','-I'+str(ROOT/'tests/host'),'-fno-builtin','-Wno-int-to-pointer-cast','-I',str(ROOT),'-I',str(ROOT/'user'),str(p),str(ROOT/'user/rt.c'),'-o',str(e)],check=True);subprocess.run([str(e)],check=True)
