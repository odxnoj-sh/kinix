#!/usr/bin/env python3
"""Read an independently made MINIX V3 image with the kernel's file-system code, and write to it."""
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent


def fixture():
    b = bytearray(1024 * 128)
    struct.pack_into('<I6H2I3HB', b, 1024, 32, 0, 1, 1, 6, 0, 0,
                     0x7fffffff, 128, 0x4d5a, 0, 1024, 0)


    b[2048] = 0xff
    b[3072:3074] = b'\xff\x07'
    for bit in range(33,8192):
        b[2048+bit//8] |= 1<<(bit%8)
    for bit in range(123,8192):
        b[3072+bit//8] |= 1<<(bit%8)

    def inode(i, mode, links, size, zones):
        struct.pack_into('<4H14I', b, 4096+(i-1)*64, mode, links, 123, 45,
                         size, 1700000000, 1700000001, 1700000002,
                         *(zones+[0]*(10-len(zones))))

    def directory(z, entries):
        for i, (ino, name) in enumerate(entries):
            struct.pack_into('<I60s', b, z*1024+i*64, ino, name.encode())

    entries = [(1,'.'), (1,'..'), (2,'hello'), (2,'alias'), (3,'sub'),
               (4,'symlink'), (5,'sparse'), (6,'indirect'), (7,'double')]
    inode(1, 0o40755, 3, len(entries)*64, [6]);directory(6, entries)
    inode(2, 0o100644, 2, 12, [7]); b[7*1024:7*1024+12] = b'hello minix\n'
    inode(3, 0o40755, 2, 2*64, [8]);directory(8, [(3,'.'),(1,'..')])
    inode(4, 0o120777, 1, 5, [9]);b[9*1024:9*1024+5] = b'hello'
    inode(5, 0o100644, 1, 2048, [0,10]);b[10*1024:11*1024] = b'S'*1024
    inode(6, 0o100644, 1, 8192, [0]*7+[11]);struct.pack_into('<I', b, 11*1024, 12);b[12*1024:13*1024] = b'I'*1024
    inode(7, 0o100644, 1, 264*1024, [0]*8+[13]);struct.pack_into('<I', b, 13*1024, 14);struct.pack_into('<I', b, 14*1024, 15);b[15*1024:16*1024] = b'D'*1024
    return b


TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "kernel/k.h"
#include "kernel/minixfs.h"
static uchar image[128*1024],buf[4096];
static int readsector(uint lba,void *dst){assert(lba<sizeof(image)/512);memcpy(dst,image+lba*512,512);return 0;}
static int writesector(uint lba,const void *src){assert(lba<sizeof(image)/512);memcpy(image+lba*512,src,512);return 0;}
int main(int argc,char **argv){
 assert(argc==2);FILE *in=fopen(argv[1],"rb");assert(in);assert(fread(image,1,sizeof(image),in)==sizeof(image));fclose(in);
 struct minixfs fs;struct minixino ino;
 assert(!minixopen(&fs,sizeof(image)/512,readsector));assert(!minixinode(&fs,2,&ino));
 assert(ino.uid==123&&ino.gid==45&&ino.links==2&&ino.mtime==1700000001);
 assert(minixread(&fs,&ino,6,buf,12)==6&&!memcmp(buf,"minix\n",6));
 assert(minixread(&fs,&ino,12,buf,1)==0);
 assert(!minixinode(&fs,5,&ino));memset(buf,1,64);assert(minixread(&fs,&ino,1000,buf,64)==64);
 for(int i=0;i<24;i++)assert(!buf[i]);for(int i=24;i<64;i++)assert(buf[i]=='S');
 assert(!minixinode(&fs,6,&ino)&&minixread(&fs,&ino,7*1024,buf,8)==8&&buf[0]=='I');
 assert(!minixinode(&fs,7,&ino)&&minixread(&fs,&ino,263*1024,buf,8)==8&&buf[0]=='D');
 memset(&ino,0,sizeof(ino));ino.size=(7+256+65536+1)*1024u;ino.zone[9]=16;
 image[3073]|=0x38;image[16*1024]=17;image[17*1024]=18;image[18*1024]=15;
 assert(minixread(&fs,&ino,ino.size-1024,buf,1)==1&&buf[0]=='D');
 ino.zone[9]=128;assert(minixread(&fs,&ino,ino.size-1024,buf,1)==-5);
 ino.zone[9]=5;assert(minixread(&fs,&ino,ino.size-1024,buf,1)==-5);
 image[3073]&=~0x38;
 image[1024+28]=1;assert(minixopen(&fs,sizeof(image)/512,readsector)==-38);image[1024+28]=0;
 image[1024+24]=0;assert(minixopen(&fs,sizeof(image)/512,readsector)==-22);image[1024+24]=0x5a;
 assert(minixopen(&fs,100,readsector)==-22);
 assert(!minixopen(&fs,sizeof(image)/512,readsector));fs.write=writesector;
 struct minixino root,file={.mode=0100644,.links=1};uint id,again,at,slot,inodes,zones,left;
 assert(!minixusage(&fs,&inodes,&zones));
 assert(!minixinode(&fs,1,&root)&&!minixallocino(&fs,&file,&id)&&!minixdiradd(&fs,&root,"new",id)&&!minixsave(&fs,1,&root));
 memset(buf,'x',sizeof(buf));assert(minixwrite(&fs,&file,263*1024+19,buf,100)==0&&!minixsave(&fs,id,&file));
 assert(!minixopen(&fs,sizeof(image)/512,readsector));fs.write=writesector;
 assert(!minixinode(&fs,1,&root)&&minixfind(&fs,&root,"new",3,&again,&at,&slot)>=0&&again==id);
 assert(!minixinode(&fs,id,&file)&&file.size==263*1024+119);
 assert(minixread(&fs,&file,263*1024+16,buf,6)==6&&!memcmp(buf,"\0\0\0xxx",6));
 assert(!minixresize(&fs,&file,0)&&!minixdirdel(&fs,&root,"new",id)&&!minixsave(&fs,1,&root)&&!minixdropino(&fs,id,&file));
 assert(!minixusage(&fs,&again,&left)&&again==inodes&&left==zones);
 memset(image+3072,255,1024);file=(struct minixino){.mode=0100644,.links=1};
 assert(minixwrite(&fs,&file,0,buf,1)==-28);
 puts("MINIX V3: geometry, bitmaps, direct, indirect and sparse reads, writes, names and a full disk PASS");
 return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as t:
        source, image, program = (Path(t) / name for name in ('test.c', 'minix.img', 'test'))
        source.write_text(TEST)
        image.write_bytes(fixture())
        subprocess.run(['cc', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-builtin', '-ffunction-sections',
                        '-I', ROOT, source, ROOT / 'kernel/minixfs.c', '-Wl,--gc-sections', '-o', program], check=True)
        subprocess.run([program, image], check=True)


if __name__ == '__main__':
    main()
