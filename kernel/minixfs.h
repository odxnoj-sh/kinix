#ifndef MINIXFS_H
#define MINIXFS_H

static inline uint le16(const uchar *p){return (uint)p[0]|(uint)p[1]<<8;}
static inline uint le32(const uchar *p){return le16(p)|le16(p+2)<<16;}
static inline void put16(uchar *p,uint v){p[0]=v;p[1]=v>>8;}
static inline void put32(uchar *p,uint v){put16(p,v);put16(p+2,v>>16);}

struct minixfs {
    uint sectors, inodes, zones, first, imap, zmap, itable, maxsize, hint[2];
    int (*sector)(uint, void *);
    int (*write)(uint, const void *);
    const uchar *(*peek)(uint);
};
struct minixino {
    uint mode, links, uid, gid, size, atime, mtime, ctime, zone[10];
};
int minixopen(struct minixfs *, uint, int (*)(uint, void *));
int minixinode(struct minixfs *, uint, struct minixino *);
int minixread(struct minixfs *, const struct minixino *, uint, void *, uint);
int minixsave(struct minixfs *, uint, const struct minixino *);
int minixwrite(struct minixfs *, struct minixino *, uint, const void *, uint);
int minixresize(struct minixfs *, struct minixino *, uint);
int minixallocino(struct minixfs *, const struct minixino *, uint *);
int minixdropino(struct minixfs *, uint, struct minixino *);
int minixfind(struct minixfs *, const struct minixino *, const char *, uint, uint *, uint *, uint *);
int minixdiradd(struct minixfs *, struct minixino *, const char *, uint);
int minixdirdel(struct minixfs *, struct minixino *, const char *, uint);
uint minixorphan(struct minixfs *, uint, struct minixino *);
int minixneed(struct minixfs *,const struct minixino *,uint,uint,uint *);
int minixspace(struct minixfs *,uint,uint);
int minixusage(struct minixfs *,uint *,uint *);
int minixdirneed(struct minixfs *,const struct minixino *,uint *,uint);
#endif
