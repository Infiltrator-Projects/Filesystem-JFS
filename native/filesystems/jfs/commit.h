/* SPDX-License-Identifier: GPL-3.0-or-later
 * Offline metadata maintenance. Prepare a new native inode extent and
 * its optional dtree leaf in free space. The fileset IAG is the only
 * pointer that selects the active extent. Mark both superblocks dirty
 * before switching it. Publish clean headers only after both allocation
 * maps and their buddy summaries are durable.
 */
static int legal(const char *name,unsigned n)
{
    if(!n||n>NAME_LIMIT||(n==1&&name[0]=='.')||
       (n==2&&name[0]=='.'&&name[1]=='.'))return 0;
    for(unsigned i=0;i<n;i++)if(name[i]<32||name[i]>126||name[i]=='/')return 0;
    return 1;
}
static int add_run(File *f,unsigned b,unsigned n)
{
    if(!n)return 0;
    if(f->count){
        Run *last=f->run+f->count-1;
        if(last->at+last->n==b){last->n+=n;return 0;}
    }
    if(f->count>=RUNS)return IFS_FS_NO_SPACE;
    f->run[f->count++]=(Run){b,n};return 0;
}

static unsigned ptr_at(const File *f,unsigned k)
{
    for(unsigned j=0;j<f->count;j++){
        if(k<f->run[j].n)return f->run[j].at+k;
        k-=f->run[j].n;
    }
    return 0;
}

static int decode_table(Volume *v,State *s,Table *t,Maps *m)
{
    unsigned base=table_at(s);
    uint8_t page[B],root[512];int rc=disk_block(v,base,page);if(rc)return rc;
    copy_bytes(root,page+1024,512);
    if((root[240]&7u)==5&&pxd_address(root+256)!=base+4)return IFS_FS_CORRUPT;
    clear_bytes(s->file,sizeof(s->file));
    for(unsigned j=0;j<=FILES;j++){
        unsigned id,n;char name[256];
        rc=directory(v,root,NULL,0,j,&id,name,&n);
        if(rc==IFS_FS_END)break;
        if(rc)return rc;
        if(j==FILES||id<4||id>=FILES+4||!legal(name,n))return IFS_FS_UNSUPPORTED;
        File *f=s->file+id-4;
        if(f->len)return IFS_FS_CORRUPT;
        f->len=n;copy_bytes(f->name,name,n);
        rc=disk_block(v,base+id/8,page);if(rc)return rc;
        const uint8_t *p=page+(id%8)*512;
        if(le64(p+24)>(uint64_t)s->end*B||le16(p+242)>2+RUNS||le16(p+242)<2)
            return IFS_FS_UNSUPPORTED;
        f->size=le32(p+24);f->stamp=le32(p+72);
        for(unsigned k=2;k<le16(p+242);k++){
            const uint8_t *r=p+224+16*k;
            uint64_t b=pxd_address(r+8);unsigned len=pxd_length(r+8);
            if(!len||b<FIRST||b>=s->end||len>s->end-b)return IFS_FS_CORRUPT;
            rc=add_run(f,(unsigned)b,len);if(rc)return rc;
        }
    }
    if(!tree_fits(s))return IFS_FS_CORRUPT;
    tree(s,t);
    rc=table_io(v,s,t,1);if(rc)return rc;
    return describe(s,m,t->external);
}
static int either(const Volume *v,unsigned b,const uint8_t *a,const uint8_t *other)
{
    uint8_t page[B];int rc=disk_block(v,b,page);if(rc)return rc;
    return equal(page,a,B)||equal(page,other,B)?0:IFS_FS_CORRUPT;
}
/* Recovery accepts only an interrupted transition. Prove both extents,
 * their names and ownership independently, then require each allocation
 * page to match one complete version. No orphan inference or log replay. */
static int transition(Volume *v,const State *s,const Maps *current,Table *t)
{
    State *alt=reserve(v,sizeof(*alt));Maps *other=reserve(v,sizeof(*other));
    if(!alt||!other){release(v,alt);release(v,other);return IFS_FS_NO_MEMORY;}
    copy_bytes(alt,s,sizeof(*s));alt->bank^=1;
    int rc=decode_table(v,alt,t,other);
    unsigned changed=0;
    for(unsigned i=0;!rc&&i<FILES;i++)
        if(!equal((const uint8_t *)(s->file+i),(const uint8_t *)(alt->file+i),sizeof(File)))changed++;
    if(!rc&&changed>1)rc=IFS_FS_CORRUPT;
    if(!rc)rc=either(v,BMAP,current->ctl,other->ctl);
    if(!rc)rc=either(v,BMAP+3,current->l0,other->l0);
    for(unsigned j=0;!rc&&j<s->groups;j++)
        rc=either(v,BMAP+4+j,current->dmap[j],other->dmap[j]);
    if(!rc){
        uint8_t a[B],b[B];imap_page(s,table_at(s),0,0,a);imap_page(alt,table_at(alt),0,0,b);
        rc=either(v,s->fmap,a,b);
    }
    release(v,alt);release(v,other);return rc;
}
static void refresh(Volume *v,const State *s,const Maps *m)
{
    v->free=s->free;
    for(unsigned j=0;j<s->groups;j++){
        for(unsigned i=0;i<256;i++){
            uint32_t w=le32(m->dmap[j]+2048+i*4);
            uint8_t *bits=v->allocated+j*1024+i*4;
            if(!w||w==UINT32_MAX){p32(bits,w);continue;}
            for(unsigned k=0;k<4;k++){
                unsigned byte=0;
                for(unsigned n=0;n<8;n++)byte|=((w>>(31-k*8-n))&1u)<<n;
                bits[k]=(uint8_t)byte;
            }
        }
    }
    v->verified=1;
}
static int open_native(Volume *v)
{
    State *s=reserve(v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    v->state=s;int rc=geometry(v,s);if(rc)return rc;
    uint8_t p[B];rc=disk_block(v,8,p);if(rc)return rc;
    s->created=le32(p+88);copy_bytes(s->uuid,p+136,16);copy_bytes(s->label,p+152,16);
    if(!s->created||!s->uuid[6])return IFS_FS_UNSUPPORTED;
    for(unsigned i=0;i<2;i++){
        unsigned b=i?15:8;
        rc=disk_block(v,b,p);if(rc)return rc;
        unsigned dirty=le32(p+40);
        if(dirty!=2&&dirty!=0)return IFS_FS_UNSUPPORTED;
        if(dirty)v->dirty=1;
        superblock(s,p,dirty);rc=page_io(v,b,p,1);if(rc)return rc;
    }
    rc=permanent(v,s,1);if(rc)return rc;
    rc=disk_block(v,s->fmap+1,p);if(rc)return rc;
    uint64_t at=pxd_address(p+3072);
    if(at!=s->fmap+2&&at!=s->fmap+7)return IFS_FS_UNSUPPORTED;
    s->bank=at==s->fmap+7;
    v->blocks=s->end;v->stamp=s->created;v->iags=1;v->version=1;v->flags=FLAGS;
    v->allocated=reserve(v,s->groups*1024);if(!v->allocated)return IFS_FS_NO_MEMORY;
    rc=aggregate_inode(v,2,v->bmap);if(rc)return rc;
    rc=aggregate_inode(v,16,v->imap);if(rc)return rc;
    Table *t=reserve(v,sizeof(*t));Maps *m=reserve(v,sizeof(*m));
    if(!t||!m)rc=IFS_FS_NO_MEMORY;
    if(!rc)rc=decode_table(v,s,t,m);
    if(!rc)rc=point_table(v,s,1);
    if(!rc)rc=v->dirty?transition(v,s,m,t):records(v,s,m,1);
    if(!rc)refresh(v,s,m);
    release(v,t);release(v,m);return rc;
}
#include "checkpoint.h"
static int commit_state(Volume *v,State *s)
{
    if(s->live_table)return commit_checkpoint(v,s);
    Table *t=reserve(v,sizeof(*t));Maps *m=reserve(v,sizeof(*m));
    if(!t||!m){release(v,t);release(v,m);return IFS_FS_NO_MEMORY;}
    s->bank^=1;
    tree(s,t);int rc=describe(s,m,t->external);
    if(!rc){v->dirty=2;rc=table_io(v,s,t,0);}
    if(!rc)rc=barrier(v);
    if(!rc)rc=publish_header(v,s,1);
    if(!rc)rc=point_table(v,s,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=records(v,s,m,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=publish_header(v,s,0);
    if(!rc){v->dirty=0;refresh(v,s,m);}
    release(v,t);release(v,m);return rc;
}
