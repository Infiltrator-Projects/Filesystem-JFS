/* SPDX-License-Identifier: GPL-3.0-or-later
 * Offline JFS v1. IBM JFS structure references: jfsutils 1.1.15,
 * include/jfs_{dinode,dtree,dmap,imap,logmgr,superblock}.h.
 * One dmap per allocation group, one active fileset IAG.
 */
enum { B=PAGE, AG=8192, BMAP=16, MAX_AG=64, FILES=32-4, RUNS=16,
       NAME_LIMIT=255, FIRST=128, FLAGS=0x10000900 };
typedef struct {unsigned at,n;} Run;
typedef struct {
    char name[NAME_LIMIT+1];
    unsigned len,size,count,stamp;
    unsigned cookie; /* persistent directory index when JFS_DIR_INDEX is set */
    Run run[RUNS];
} File;
typedef struct {
    unsigned end,groups,phys,logn,log,workspace,aim,fmap,bank,created,free;
    uint8_t uuid[16],label[16];
    /* Imported Linux checkpoints use the active native inode extent.
     * The original formatter retains its two deterministic table positions. */
    unsigned live_table,indexed,next_cookie,serial,logdev;
    File file[FILES];
} State;
typedef struct {uint8_t ctl[B],l0[B],dmap[MAX_AG][B];} Maps;
typedef struct {uint8_t table[4][B],dir[B];unsigned external;} Table;
static void copy_bytes(void*d,const void*s,unsigned n){uint8_t*p=d;const uint8_t*q=s;while(n--)*p++=*q++;}
static void clear_bytes(void*d,unsigned n){uint8_t*p=d;while(n--)*p++=0;}
static int disk_block(const Volume*v,unsigned b,uint8_t*p)
{return read_bytes(v->host,(uint64_t)b*B,p,B);}
static void p16(uint8_t *p,unsigned x){p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8);}
static void p32(uint8_t *p,unsigned x){p16(p,x);p16(p+2,x>>16);}
static void p64(uint8_t *p,uint64_t x){p32(p,(unsigned)x);p32(p+4,(unsigned)(x>>32));}
static void *reserve(const Volume *v,size_t n){return v->host->allocate(v->host->context,n);}
static void release(const Volume *v,void *p){if(p)v->host->release(v->host->context,p);}
static unsigned now(const Volume *v)
{return v->host->realtime_ns?(unsigned)(v->host->realtime_ns(v->host->context)/1000000000u):0;}
static int barrier(const Volume *v){return v->host->flush(v->host->context)?IFS_FS_IO_ERROR:0;}
static int raw_write(const Volume *v,unsigned b,const uint8_t *page)
{
    if(v->host->cancelled&&v->host->cancelled(v->host->context))return IFS_FS_BUSY;
    return ifs_fs_host_write_bytes_v2(v->host,(uint64_t)b*B,page,B);
}
static int page_io(const Volume *v,unsigned block,const uint8_t *page,int verify)
{
    int rc=verify?0:raw_write(v,block,page);if(rc)return rc;
    uint8_t actual[B];rc=disk_block(v,block,actual);if(rc)return rc;
    if(!equal(actual,page,B))return verify?IFS_FS_CORRUPT:IFS_FS_IO_ERROR;
    return 0;
}
static unsigned blocks(unsigned size){return (size+B-1)/B;}

static int geometry(const Volume *v,State *s)
{
    uint64_t bytes=v->host->volume_bytes;
    if(bytes<(64u<<20)||bytes>(UINT64_C(2)<<30)||bytes%B||B%v->host->logical_sector_bytes)
        return IFS_FS_UNSUPPORTED;
    clear_bytes(s,sizeof(*s));
    unsigned total=(unsigned)(bytes/B);
    /* JFS uses PBSIZE (512) units in s_size even when Common V2
     * transfers whole 4096-byte pages to a 4K-sector backing image. */
    s->phys=9;
    s->logn=((total+65535)/65536)*256;s->log=total-s->logn;
    s->workspace=51+(s->log+32767)/32768;s->end=s->log-s->workspace;
    s->groups=(s->end+AG-1)/AG;s->aim=BMAP+5+s->groups;s->fmap=s->aim+6;
    return s->groups<=MAX_AG&&s->fmap+12<=FIRST?0:IFS_FS_UNSUPPORTED;
}
static unsigned table_at(const State *s){return s->live_table?s->live_table:s->fmap+2+s->bank*5;}
static void pxd(uint8_t *p,unsigned at,unsigned count){p32(p,count);p32(p+4,at);}
static void superblock(const State *s,uint8_t *p,unsigned dirty)
{
    clear_bytes(p,B);copy_bytes(p,"JFS1",4);p32(p+4,1);p64(p+8,(uint64_t)s->end<<(12-s->phys));
    p32(p+16,B);p16(p+20,12);p16(p+22,12-s->phys);p32(p+24,1u<<s->phys);p16(p+28,s->phys);
    p32(p+32,AG);p32(p+36,FLAGS);p32(p+40,dirty?2:0);
    pxd(p+48,s->aim+2,4);pxd(p+56,s->aim,2);pxd(p+72,s->log,s->logn);
    pxd(p+80,s->end,s->workspace);p32(p+88,s->created);p32(p+96,50);
    copy_bytes(p+101,s->label,11);copy_bytes(p+136,s->uuid,16);copy_bytes(p+152,s->label,16);
}
static void logpage(const State *s,unsigned i,uint8_t *p)
{
    clear_bytes(p,B);if(!i)return;
    if(i==1){
        p32(p,0x87654321u);p32(p+4,1);p32(p+12,s->logn);p32(p+16,B);p32(p+20,12);
        p32(p+24,FLAGS);p32(p+28,1);p32(p+32,2*B+44);
    }else{
        unsigned seq=i==2?s->logn-3:i-3,eor=i==2?44:8;
        p32(p,seq);p16(p+6,eor);p16(p+16,0x4000);p32(p+B-8,seq);p16(p+B-2,eor);
    }
}
static void common_inode(uint8_t *p,unsigned stamp,unsigned fileset,unsigned id,
                         unsigned table,unsigned mode,unsigned n,unsigned size)
{
    p32(p,stamp);p32(p+4,fileset);p32(p+8,id);p32(p+12,1);pxd(p+16,table,4);
    p64(p+24,size);p64(p+32,n);p32(p+40,1);p32(p+52,mode);
    for(unsigned k=56;k<=80;k+=8)p32(p+k,stamp);
    p32(p+120,2);
}
static void extent_inode(uint8_t *p,unsigned stamp,unsigned fileset,unsigned id,
                         unsigned table,unsigned mode,unsigned n,unsigned size,
                         const Run *runs,unsigned count)
{
    common_inode(p,stamp,fileset,id,table,mode,n,size);
    p[240]=0x83;p16(p+242,count+2);p16(p+244,18);
    unsigned pos=0;
    for(unsigned k=0;k<count;k++){
        uint8_t *xad=p+256+16*k;
        p32(xad+4,pos);pxd(xad+8,runs[k].at,runs[k].n);pos+=runs[k].n;
    }
}
static void aggregate(const State *s,unsigned table,unsigned page,uint8_t *p)
{
    clear_bytes(p,B);if(page==0)p32(p+40,1);
    for(unsigned i=0;i<8;i++){
        unsigned id=page*8+i;
        if(!id||(id>4&&id!=16))continue;
        Run r=id==1?(Run){table-2,2}:id==2?(Run){BMAP,5+s->groups}:
              id==16?(Run){s->fmap,2}:(Run){0,0};
        uint8_t *d=p+512*i;
        extent_inode(d,s->created,1,id,table,id==4?0x38000:0x18000,r.n,r.n*B,&r,r.n!=0);
        if(id==1||id==16)p32(d+136,1);
    }
}
static void imap_page(const State *s,unsigned table,unsigned aggregate_map,unsigned part,uint8_t *p)
{
    unsigned mask=aggregate_map?0xf8008000u:0xf0000000u,free=aggregate_map?26:28;
    if(!aggregate_map)for(unsigned j=0;j<FILES;j++)if(s->file[j].len){
        mask|=UINT32_C(0x80000000)>>(j+4);free--;
    }
    clear_bytes(p,B);
    if(!part){
        p32(p,UINT32_MAX);if(!free)p32(p+2048,UINT32_MAX);p32(p+4,1);p32(p+8,32);p32(p+12,free);p32(p+16,4);p32(p+20,2);
        p32(p+2056,32);p32(p+2060,free);
        for(unsigned k=1;k<128;k++){p32(p+2048+16*k,UINT32_MAX);p32(p+2052+16*k,UINT32_MAX);}
    }else{
        for(unsigned off=12;off<=44;off+=4)p32(p+off,off==32?0x7fffffffu:UINT32_MAX);
        p32(p+48,0x80000000u);if(!free)p32(p+32,UINT32_MAX);p32(p+64,free);p32(p+68,127);
        p32(p+2048,mask);p32(p+2560,mask);pxd(p+3072,table,4);
    }
}
static void slots(uint8_t *p,unsigned first,unsigned limit)
{
    p[18]=(uint8_t)(limit-first);p[19]=(uint8_t)(first==limit?255:first);
    for(unsigned j=first;j<limit;j++){
        p[j*32]=(uint8_t)(j+1==limit?255:j+1);p[j*32+1]=1;
    }
}
static int before_name(const File *a,const File *b)
{
    unsigned i=0;
    while(i<a->len&&i<b->len&&a->name[i]==b->name[i])i++;
    return (uint8_t)a->name[i]<(uint8_t)b->name[i];
}
/* JFS legacy leaf heads store 13 UTF-16 code units. Continuations
 * carry another 15. The encoded ordering table points only to heads. */
static unsigned name_slots(const State *s,const File *f)
{return (f->len+(s->indexed?18u:16u))/15u;}
static int tree_fits(const State *s)
{
    /* Five of 128 slots belong to the leaf header and ordering table.
     * Each head carries 13 units, with 15 units per continuation. */
    unsigned slots_used=0;
    for(unsigned i=0;i<FILES;i++)if(s->file[i].len)
        slots_used+=name_slots(s,s->file+i);
    if(s->live_table)return slots_used<=8;
    return slots_used<=128-5;
}
static void tree(const State *s,Table *t)
{
    unsigned order[FILES],n=0,need=0,table=table_at(s);
    clear_bytes(t,sizeof(*t));
    for(unsigned j=0;j<4;j++)if(j!=2)
        extent_inode(t->table[0]+j*512,s->created,16,j,table,0x18000,0,0,NULL,0);
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;if(!f->len)continue;
        unsigned j=n++;
        while(j&&before_name(f,s->file+order[j-1])){order[j]=order[j-1];j--;}
        order[j]=i;need+=name_slots(s,f);
        unsigned id=i+4;
        uint8_t *d=t->table[id/8]+(id%8)*512;
        extent_inode(d,s->created,16,id,table,0100644,blocks(f->size),f->size,f->run,f->count);
        p32(d+64,f->stamp);p32(d+72,f->stamp);
    }
    t->external=need>8;
    uint8_t *inode=t->table[0]+1024;
    common_inode(inode,s->created,16,2,table,0x141ed,t->external,t->external?B:256);
    p32(inode+40,2);uint8_t *p=inode+224;p32(p+20,2);
    uint8_t *index=p+24;unsigned k=1;
    if(t->external){
        p[16]=0x85;p[17]=1;index[0]=1;pxd(p+32,table+4,1);p[40]=255;slots(p,2,9);
        p=t->dir;p[16]=BT_LEAF|0x30;p[20]=128;p[21]=1;pxd(p+24,table+4,1);
        index=p+32;k=5;
    }else p[16]=0x83;
    p[17]=(uint8_t)n;
    if(s->indexed){
        p32(inode+120,s->next_cookie);
        p64(inode+24,n?(s->next_cookie-2u)*8u:1u);
    }
    for(unsigned j=0;j<n;j++){
        unsigned i=order[j];const File *f=s->file+i;
        index[j]=(uint8_t)k;uint8_t *d=p+k*32;unsigned at=0;
        p32(d,i+4);d[5]=(uint8_t)f->len;
        if(s->indexed){
            p32(d+28,f->cookie);
            uint8_t *entry=inode+128+8*(f->cookie-2);
            entry[1]=1;entry[2]=(uint8_t)j;
        }
        for(;at<f->len&&at<(s->indexed?11u:13u);at++)p16(d+6+at*2,(uint8_t)f->name[at]);
        d[4]=(uint8_t)(at==f->len?255:k+1);k++;
        while(at<f->len){
            unsigned len=f->len-at;if(len>15)len=15;
            d=p+32*k;d[0]=(uint8_t)(at+len==f->len?255:k+1);d[1]=(uint8_t)len;
            for(unsigned z=0;z<len;z++)p16(d+2+z*2,(uint8_t)f->name[at+z]);
            at+=len;k++;
        }
    }
    slots(p,k,t->external?128:9);
}
