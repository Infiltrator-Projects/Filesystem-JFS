/* SPDX-License-Identifier: GPL-3.0-or-later
 * Clean, offline Linux JFS checkpoints. Require an inline, shut down
 * journal and a complete ownership proof for the single fileset.
 * journal log pages, system inodes and superblock identity stay native.
 */
static int zeroes(const uint8_t *p,unsigned n)
{
    while(n--)if(*p++)return 0;
    return 1;
}

static int checkpoint_headers(Volume *v,State *s)
{
    uint8_t actual[B],expected[B];
    int rc=disk_block(v,8,actual);if(rc)return rc;
    unsigned flags=le32(actual+36);
    if(le32(actual+4)!=1u||(flags!=FLAGS&&flags!=(FLAGS|0x200000u))||
       le32(actual+16)!=B||le32(actual+40))return IFS_FS_UNSUPPORTED;
    /* jfsutils places the initial four inode blocks before its map. */
    s->indexed=flags!=FLAGS;
    if(s->indexed)s->fmap+=4;
    s->logdev=le32(actual+64);s->serial=le32(actual+68);
    s->created=le32(actual+88);copy_bytes(s->uuid,actual+136,16);copy_bytes(s->label,actual+152,16);
    if(!s->created||zeroes(s->uuid,16))return IFS_FS_CORRUPT;
    superblock(s,expected,0);p32(expected+36,flags);
    p32(expected+64,s->logdev);p32(expected+68,s->serial);
    if(!equal(actual,expected,B))return IFS_FS_UNSUPPORTED;
    rc=disk_block(v,15,actual);if(rc)return rc;
    clear_bytes(expected+64,8);
    if(!equal(actual,expected,B))return IFS_FS_CORRUPT;
    rc=disk_block(v,s->log+1,actual);if(rc)return rc;
    if(le32(actual)!=0x87654321u||le32(actual+4)!=1||le32(actual+8)!=s->serial||
       le32(actual+12)!=s->logn||le32(actual+16)!=B||le32(actual+20)!=12||
       le32(actual+28)!=1||le32(actual+32)<2*B||le32(actual+32)>=s->logn*B||
       !zeroes(actual+68,2048))return IFS_FS_UNSUPPORTED;
    v->flags=flags;v->version=1;v->blocks=s->end;v->iags=1;
    return 0;
}

static int checkpoint_file(const State *s,const uint8_t *p,File *f)
{
    unsigned next=le16(p+242),max=le16(p+244);
    if((le32(p+52)&MODE_MASK)!=MODE_FILE||le32(p+40)!=1||
       !zeroes(p+88,32)||le64(p+24)>(uint64_t)s->end*B||
       (p[240]&7)!=(BT_ROOT|BT_LEAF)||next<2||next>max||
       (max!=10&&max!=18)||!zeroes(p+224,16))return IFS_FS_UNSUPPORTED;
    f->size=le32(p+24);f->stamp=le32(p+72);
    if(le64(p+32)!=blocks(f->size))return IFS_FS_UNSUPPORTED;
    unsigned offset=0;
    for(unsigned i=2;i<next;i++){
        const uint8_t *r=p+224+16*i;
        uint64_t b=pxd_address(r+8);unsigned n=pxd_length(r+8);
        if(r[0]||xad_offset(r)!=offset)return IFS_FS_UNSUPPORTED;
        if(!n||b<s->aim+6||b>=s->end||n>s->end-b||n>blocks(f->size)-offset)
            return IFS_FS_CORRUPT;
        int rc=add_run(f,(unsigned)b,n);if(rc)return rc;
        offset+=n;
    }
    return offset==blocks(f->size)?0:IFS_FS_CORRUPT;
}

static int checkpoint_namespace(Volume *v,State *s)
{
    uint8_t root[512],inode[512];int rc=load_inode(v,2,root);if(rc)return rc;
    if(le32(root+4)!=16||le32(root+40)!=2||le64(root+32)||le32(root+244)!=2||
       !zeroes(root+88,32)||!zeroes(root+224,16)||
       (root[240]&7)!=(BT_ROOT|BT_LEAF))return IFS_FS_UNSUPPORTED;
    if(s->indexed){
        s->next_cookie=le32(root+120);
        if(s->next_cookie<2||s->next_cookie>14)return IFS_FS_UNSUPPORTED;
        if(s->next_cookie==2){
            if(root[241]||(le64(root+24)!=1&&le64(root+24)!=256))return IFS_FS_CORRUPT;
        }else if(le64(root+24)!=8*(s->next_cookie-2))return IFS_FS_CORRUPT;
    }
    unsigned cookies=0;
    File *previous=NULL;
    for(unsigned j=0;j<=8;j++){
        unsigned id,n;char name[256];
        rc=directory(v,root,NULL,0,j,&id,name,&n);
        if(rc==IFS_FS_END)break;
        if(rc)return rc;
        if(j==8||id<4||id>=32||!legal(name,n))return IFS_FS_UNSUPPORTED;
        File *f=s->file+id-4;
        if(f->len)return IFS_FS_UNSUPPORTED;
        f->len=n;copy_bytes(f->name,name,n);
        if(previous&&!before_name(previous,f))return IFS_FS_CORRUPT;
        previous=f;
        if(s->indexed){
            unsigned slot=root[248+j];
            f->cookie=le32(root+224+32*slot+28);
            if(f->cookie<2||f->cookie>=s->next_cookie||(cookies&(1u<<f->cookie)))
                return IFS_FS_CORRUPT;
            const uint8_t *index=root+128+8*(f->cookie-2);
            if(index[1]!=1||index[2]!=j||!zeroes(index+3,5))return IFS_FS_CORRUPT;
            cookies|=1u<<f->cookie;
        }
        rc=load_inode(v,id,inode);if(rc)return rc;
        if(le32(inode+4)!=16)return IFS_FS_CORRUPT;
        rc=checkpoint_file(s,inode,f);if(rc)return rc;
    }
    for(unsigned i=2;i<s->next_cookie;i++)
        if(!(cookies&(1u<<i))&&root[129+8*(i-2)])return IFS_FS_CORRUPT;
    return tree_fits(s)?0:IFS_FS_UNSUPPORTED;
}

/* Authorise only the fixed bootstrap and the one fileset. A hidden
 * extent or another live inode would be lost by regenerating the maps. */
static int checkpoint_system(const Volume *v,const State *s)
{
    uint8_t page[B];
    for(unsigned copy=0;copy<2;copy++){
        unsigned start=copy?s->aim:9,table=start+2;
        for(unsigned j=0;j<2;j++){
            imap_page(s,table,1,j,page);
            int rc=page_io(v,start+j,page,1);if(rc)return rc;
        }
        for(unsigned j=0;j<4;j++){
            int rc=disk_block(v,table+j,page);if(rc)return rc;
            for(unsigned k=0;k<8;k++){
                unsigned id=j*8+k;
                const uint8_t *d=page+k*512;
                if(!id||(id>4&&id!=16)){
                    if(le64(d+32)||(!id?le32(d+40)>1:le32(d+40)!=0))
                        return IFS_FS_UNSUPPORTED;
                    continue;
                }
                unsigned count=id==2?5+s->groups:(id==16||id==1)?2:0;
                unsigned at=id==2?BMAP:id==1?start:s->fmap;
                if(le32(d+8)!=id||le32(d)!=v->stamp||!le32(d+40)||
                   pxd_length(d+16)!=4||pxd_address(d+16)!=table||
                   le64(d+32)!=count||le64(d+24)!=count*B||!zeroes(d+88,32))
                    return IFS_FS_UNSUPPORTED;
                if(count&&((d[240]&7)!=(BT_ROOT|BT_LEAF)||le16(d+242)!=3||
                   d[256]||xad_offset(d+256)||pxd_address(d+264)!=at||
                   pxd_length(d+264)!=count))return IFS_FS_CORRUPT;
            }
        }
    }
    return 0;
}

static int open_checkpoint(Volume *v)
{
    State *s=reserve(v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    v->state=s;
    int rc=geometry(v,s);if(rc)return rc;
    rc=checkpoint_headers(v,s);if(rc)return rc;
    rc=aggregate_inode(v,2,v->bmap);if(rc)return rc;
    rc=aggregate_inode(v,16,v->imap);if(rc)return rc;
    v->stamp=le32(v->imap);if(!v->stamp)return IFS_FS_CORRUPT;
    rc=checkpoint_system(v,s);if(rc)return rc;
    uint8_t page[B];rc=disk_block(v,s->fmap+1,page);if(rc)return rc;
    uint64_t at=pxd_address(page+3072);
    if(pxd_length(page+3072)!=4||at<s->aim+6||at>FIRST-4||
       (at<s->fmap+2&&at+4>s->fmap))
        return IFS_FS_UNSUPPORTED;
    s->live_table=(unsigned)at;
    rc=disk_block(v,s->live_table,page);if(rc)return rc;
    for(unsigned j=0;j<4;j++){
        if(j==2)continue;
        const uint8_t *d=page+512*j;
        if(le64(d+32)||!zeroes(d+88,32)||(pxd_length(d+16)&&
            (pxd_length(d+16)!=4||pxd_address(d+16)!=at)))return IFS_FS_UNSUPPORTED;
    }
    rc=checkpoint_namespace(v,s);if(rc)return rc;
    rc=point_table(v,s,1);if(rc)return rc;
    Maps *m=reserve(v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    rc=describe(s,m,0);
    if(!rc)rc=records(v,s,m,1);
    if(!rc){
        v->allocated=reserve(v,s->groups*1024);
        if(!v->allocated)rc=IFS_FS_NO_MEMORY;
        else refresh(v,s,m);
    }
    release(v,m);return rc;
}

/* Every allocation in the old map is still live while we prepare the new
 * inode extent. Data allocations start at FIRST, so a free span before
 * FIRST cannot collide with staged file data or relocation reservations. */
static unsigned shadow_table(const Volume *v,const State *s)
{
    unsigned run=0;
    for(unsigned b=s->aim+6;b<FIRST;b++){
        if(v->allocated[b/8]&(1u<<(b%8)))run=0;
        else if(++run==4)return b-3;
    }
    return 0;
}
static void retain_cookies(const State *old,const State *s,uint8_t *root,const uint8_t *src)
{
    /* A removed index points to its successor in the old sort order.
     * Preserve earlier tombstones until the directory becomes empty. */
    for(unsigned i=2;i<old->next_cookie&&i<s->next_cookie;i++){
        uint8_t *to=root+128+8*(i-2);
        const uint8_t *from=src+128+8*(i-2);
        if(to[1])continue;
        if(!from[1]){copy_bytes(to,from,8);continue;}
        unsigned successor=UINT32_MAX;
        if(from[2]+1<src[241]){
            unsigned slot=src[248+from[2]+1];
            successor=le32(src+224+slot*32+28);
        }
        p32(to+4,successor);
    }
}
static int stage_table(Volume *v,State *s,Table *t)
{
    const State *old=v->state;
    unsigned at=shadow_table(v,old);if(!at)return IFS_FS_NO_SPACE;
    s->live_table=at;
    tree(s,t);
    uint8_t page[B];
    for(unsigned part=0;part<4;part++){
        int rc=disk_block(v,old->live_table+part,page);if(rc)return rc;
        for(unsigned k=0;k<8;k++){
            unsigned id=part*8+k;
            uint8_t *to=t->table[part]+k*512;
            const uint8_t *src=page+k*512;
            if(id==2){
                copy_bytes(to,src,128);
                if(s->indexed){
                    p32(to+120,s->next_cookie);
                    p64(to+24,s->next_cookie==2?1u:8*(s->next_cookie-2));
                    retain_cookies(old,s,to,src);
                }
                if(!equal(src+224,to+224,288)){
                    unsigned stamp=now(v);
                    p64(to+64,stamp);p64(to+72,stamp);
                }
            }else if(id<4){
                copy_bytes(to,src,512);
                if(!pxd_length(to+16))continue;
            }else{
                const File *f=s->file+id-4,*before=old->file+id-4;
                if(!f->len){
                    if(!before->len)copy_bytes(to,src,512);
                    else p32(to+12,le32(src+12)); /* retain generation on reuse */
                    continue;
                }
                if(!before->len){
                    unsigned gen=le32(src+12)+1;
                    p32(to+12,gen?gen:1);
                    p32(to,v->stamp);
                }else if(equal((const uint8_t *)before,(const uint8_t *)f,sizeof(*f))){
                    copy_bytes(to,src,512);
                }else{
                    /* Keep identity, generation, owner, mode and access/birth
                     * times. Rebuild only the validated inline extent tree. */
                    copy_bytes(to,src,224);
                    p64(to+24,f->size);p64(to+32,blocks(f->size));
                    p64(to+64,f->stamp);p64(to+72,f->stamp);
                    if(f->count<=8)p16(to+244,le16(src+244));
                    else p32(to+52,le32(to+52)&~0x40000u);
                }
            }
            pxd(to+16,at,4);
        }
    }
    return 0;
}
static int mark_checkpoint(const Volume *v,unsigned dirty)
{
    uint8_t page[B];
    for(unsigned i=0;i<2;i++){
        unsigned b=i?8:15;
        int rc=disk_block(v,b,page);if(rc)return rc;
        if(le32(page+40)!=(dirty?0u:2u))return IFS_FS_CORRUPT;
        p32(page+40,dirty?2:0);
        rc=page_io(v,b,page,0);if(rc)return rc;
    }
    return barrier(v);
}
static int commit_checkpoint(Volume *v,State *s)
{
    Table *t=reserve(v,sizeof(*t));Maps *m=reserve(v,sizeof(*m));
    if(!t||!m){release(v,t);release(v,m);return IFS_FS_NO_MEMORY;}
    int rc=stage_table(v,s,t);
    if(!rc)rc=describe(s,m,0);
    if(!rc){v->dirty=2;rc=table_io(v,s,t,0);}
    if(!rc)rc=barrier(v);
    if(!rc)rc=mark_checkpoint(v,1);
    if(!rc)rc=point_table(v,s,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=records(v,s,m,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=mark_checkpoint(v,0);
    if(!rc){v->dirty=0;refresh(v,s,m);}
    release(v,t);release(v,m);return rc;
}
