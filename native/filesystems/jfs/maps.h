/* SPDX-License-Identifier: GPL-3.0-or-later
 * Native allocation map. A dmap covers 8192 blocks. The leaf values
 * record aligned free buddies before the four-way maximum reduction.
 */
static int word_buddy(uint32_t word)
{
    if(!word)return 5;
    if(word==UINT32_MAX)return -1;
    for(int k=4;k>=0;k--){
        unsigned n=1u<<k,mask=(1u<<n)-1;
        for(unsigned i=0;i<32;i+=n)if(!(word&(mask<<i)))return k;
    }
    return -1;
}
static int summary_tree(uint8_t *p,unsigned height,unsigned min)
{
    unsigned n=1u<<(2*height),leaf=(n-1)/3;
    p32(p,n);p32(p+4,height*2);p32(p+8,leaf);p32(p+12,height);p[16]=(uint8_t)min;
    int8_t *a=(int8_t *)(p+17);
    for(unsigned gap=1;gap<n;gap*=2,min++){
        for(unsigned j=leaf;j<leaf+n;j+=gap*2)
            if(a[j]==(int)min&&a[j+gap]==(int)min){a[j]++;a[j+gap]=-1;}
    }
    for(unsigned k=leaf;k;){
        unsigned j=--k;int best=-1;
        for(unsigned i=1;i<=4;i++)if(a[4*j+i]>best)best=a[4*j+i];
        a[j]=(int8_t)best;
    }
    return a[0];
}
static int claim(Maps *m,unsigned b)
{
    uint8_t *p=m->dmap[b/AG]+2048+4*((b%AG)/32);
    uint32_t mask=UINT32_C(0x80000000)>>(b%32),w=le32(p);
    if(w&mask)return IFS_FS_CORRUPT;
    p32(p,w|mask);return 0;
}
static int describe(State *s,Maps *m,unsigned external)
{
    clear_bytes(m,sizeof(*m));
    for(unsigned b=0;b<s->aim+6;b++)claim(m,b);
    for(unsigned b=0;b<2;b++)claim(m,s->fmap+b);
    for(unsigned b=0;b<4+external;b++)
        if(claim(m,table_at(s)+b))return IFS_FS_CORRUPT;
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;unsigned n=blocks(f->size),seen=0;
        for(unsigned j=0;j<f->count;j++){
            Run r=f->run[j];
            if(!r.n||r.n>n-seen||r.at<(s->live_table?s->aim+6:FIRST)||r.at>=s->end||r.n>s->end-r.at)
                return IFS_FS_CORRUPT;
            for(unsigned k=r.at;k<r.at+r.n;k++){int rc=claim(m,k);if(rc)return rc;}
            seen+=r.n;
        }
        if(seen!=n)return IFS_FS_CORRUPT;
    }
    for(unsigned b=s->end;b<s->groups*AG;b++)claim(m,b);
    uint8_t *c=m->ctl;
    p64(c,s->end);p32(c+20,s->groups);p32(c+44,1);p32(c+48,341);
    p32(c+52,13);p64(c+1080,AG);
    for(unsigned i=0;i<1024;i++)m->l0[17+341+i]=255;
    s->free=0;
    for(unsigned j=0;j<s->groups;j++){
        uint8_t *d=m->dmap[j];unsigned n=s->end-j*AG,free=0;
        if(n>AG)n=AG;
        p32(d,n);p64(d+8,j*AG);
        for(unsigned k=0;k<256;k++){
            uint32_t w=le32(d+2048+4*k);
            p32(d+3072+4*k,w);
            d[16+17+85+k]=(uint8_t)word_buddy(w);
            if(!w)free+=32;
            else if(w!=UINT32_MAX)for(unsigned bit=0;bit<32;bit++)free+=!((w>>bit)&1);
        }
        if(free<n)p32(c+28,j);
        p32(d+4,free);p64(c+56+j*8,free);s->free+=free;
        m->l0[17+341+j]=(uint8_t)summary_tree(d+16,4,5);
    }
    p64(c+8,s->free);c[1088]=(uint8_t)summary_tree(m->l0,5,13);
    return 0;
}
static int records(const Volume *v,const State *s,const Maps *m,unsigned verify)
{
    int rc=page_io(v,BMAP,m->ctl,verify);
    if(!rc)rc=page_io(v,BMAP+3,m->l0,verify);
    for(unsigned j=0;!rc&&j<s->groups;j++)rc=page_io(v,BMAP+4+j,m->dmap[j],verify);
    uint8_t p[B];
    if(!rc){imap_page(s,table_at(s),0,0,p);rc=page_io(v,s->fmap,p,verify);}
    return rc;
}
static int permanent(const Volume *v,const State *s,unsigned verify)
{
    uint8_t p[B];int rc=0;
    for(unsigned copy=0;!rc&&copy<2;copy++){
        unsigned start=copy?s->aim:9;
        for(unsigned j=0;!rc&&j<2;j++){
            imap_page(s,start+2,1,j,p);rc=page_io(v,start+j,p,verify);
        }
        for(unsigned j=0;!rc&&j<4;j++){
            aggregate(s,start+2,j,p);rc=page_io(v,start+2+j,p,verify);
        }
    }
    for(unsigned j=0;!rc&&j<s->logn;j++){
        logpage(s,j,p);rc=page_io(v,s->log+j,p,verify);
    }
    return rc;
}
static int table_io(const Volume *v,const State *s,const Table *t,unsigned verify)
{
    int rc=0;
    for(unsigned j=0;!rc&&j<4;j++)rc=page_io(v,table_at(s)+j,t->table[j],verify);
    if(!rc&&t->external)rc=page_io(v,table_at(s)+4,t->dir,verify);
    return rc;
}
static int point_table(const Volume *v,const State *s,unsigned verify)
{
    uint8_t p[B];imap_page(s,table_at(s),0,1,p);
    return page_io(v,s->fmap+1,p,verify);
}
static int publish_header(const Volume *v,const State *s,unsigned dirty)
{
    uint8_t p[B];superblock(s,p,dirty);
    int rc=page_io(v,15,p,0);
    if(!rc)rc=page_io(v,8,p,0);
    if(!rc)rc=barrier(v);
    return rc;
}
static int format_impl(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if(h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(variant!=1||flags)return IFS_FS_UNSUPPORTED;
    Volume v={.host=h};State *s=reserve(&v,sizeof(*s));if(!s)return IFS_FS_NO_MEMORY;
    Maps *m=reserve(&v,sizeof(*m));Table *t=reserve(&v,sizeof(*t));
    int rc=m&&t?geometry(&v,s):IFS_FS_NO_MEMORY;
    if(!rc&&label)for(unsigned i=0;label[i];i++){
        if(i>=16||label[i]<32||label[i]>126){rc=IFS_FS_INVALID;break;}
        s->label[i]=(uint8_t)label[i];
    }
    if(!rc)rc=ifs_fs_host_random_bytes_v2(h,s->uuid,16);
    if(!rc){
        s->uuid[6]=(s->uuid[6]&15u)|64u;s->uuid[8]=(s->uuid[8]&63u)|128u;
        s->created=now(&v);if(!s->created)s->created=1;
        tree(s,t);rc=describe(s,m,t->external);
    }
    uint8_t p[B];clear_bytes(p,B);
    if(!rc)rc=page_io(&v,8,p,0);
    if(!rc)rc=page_io(&v,15,p,0);
    if(!rc)rc=barrier(&v);
    for(unsigned b=0;!rc&&b<FIRST;b++)rc=raw_write(&v,b,p);
    for(unsigned b=s->end;!rc&&b<s->log;b++)rc=raw_write(&v,b,p);
    if(!rc)rc=permanent(&v,s,0);
    if(!rc)rc=table_io(&v,s,t,0);
    if(!rc)rc=point_table(&v,s,0);
    if(!rc)rc=records(&v,s,m,0);
    if(!rc)rc=barrier(&v);
    if(!rc)rc=publish_header(&v,s,0);
    if(!rc){uint32_t found=0;rc=probe(h,&found);}
    release(&v,t);release(&v,m);release(&v,s);return rc;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),
        .flags=IFS_FS_FORMAT_ACCEPTS_LABEL|IFS_FS_FORMAT_REQUIRE_CHECK,
        .format_variant=1,.probe_variant=1,.exact_block_bytes=B,
        .layout=IFS_FS_LAYOUT_MULTI_EXTENT,.minimum_bytes=64u<<20,
        .recommended_bytes=256u<<20,.maximum_bytes=UINT64_C(2)<<30};
    return 0;
}
static const IfsFsFormatProfileOpsV2 format_ops={
    .header={2,sizeof(format_ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=profile};
