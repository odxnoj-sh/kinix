#!/usr/bin/env python3
"""Host test of ending a whole session on AMD64."""
from pathlib import Path
import subprocess,tempfile
root=Path(__file__).resolve().parent.parent
src=(root/'kernel/task.c').read_text()
code=''.join(src[src.index(name):src.index('\n}\n',src.index(name))+3] for name in ('static void terminate_task','static long end_job'))
shim=r'''#include <assert.h>
#include <stdio.h>
enum { UNUSED,RUNNABLE,WAITING,IO_WAIT,SLEEPING,DEAD };
#define TASKS 8
struct task {struct task *next;int pid,parent,state,forced_exit,session;};
static struct task tasks[TASKS];
#define each(p) (struct task *p=tasks;p;p=p->next)
static struct task *current;
static int task_live(struct task *p) { return p->state!=UNUSED && p->state!=DEAD; }
static void ready(struct task *p) { p->state=RUNNABLE; }
'''
main=r'''
int main(void){
 for(int i=0;i<TASKS;i++) tasks[i]=(struct task){.state=UNUSED};
 tasks[0]=(struct task){.pid=1,.parent=0,.state=RUNNABLE};
 tasks[1]=(struct task){.pid=2,.parent=1,.state=RUNNABLE,.session=2};
 tasks[2]=(struct task){.pid=3,.parent=2,.state=RUNNABLE,.session=2};
 tasks[3]=(struct task){.pid=4,.parent=1,.state=RUNNABLE,.session=2};
 tasks[4]=(struct task){.pid=5,.parent=1,.state=RUNNABLE,.session=5};
 for(int i=0;i+1<TASKS;i++) tasks[i].next=tasks+i+1;
 current=&tasks[0];
 assert(end_job(9)==-3 && end_job(3)==-3);
 assert(end_job(2)==0);
 assert(tasks[1].forced_exit==143);
 assert(tasks[2].forced_exit==143);
 assert(tasks[3].forced_exit==143);
 assert(task_live(&tasks[4]) && !tasks[4].forced_exit);
 puts("AMD64 session end: PASS");
}
'''
with tempfile.TemporaryDirectory() as td:
 p=Path(td)/'job.c';p.write_text(shim+code+main);exe=Path(td)/'job'
 subprocess.run(['cc','-O2','-Wall','-Wextra',str(p),'-o',str(exe)],check=True)
 subprocess.run([str(exe)],check=True)
