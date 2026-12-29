/* SPDX-License-Identifier: GPL-3.0-or-later */
static int writable(const Volume *v)
{
    if((v->host->capabilities&IFS_FS_HOST_READ_ONLY)||!v->state)return IFS_FS_ACCESS;
    return (v->dirty||v->plan)?IFS_FS_BUSY:0;
}
static int find_file(const State *s,const char *path,unsigned *len)
{
    if(!path||*path!='/')return -2;
    unsigned n=0;while(n<=NAME_LIMIT&&path[n+1])n++;
    if(!legal(path+1,n))return -2;
    *len=n;
    for(unsigned j=0;j<FILES;j++)if(s->file[j].len==n&&
        equal((const uint8_t *)s->file[j].name,(const uint8_t *)path+1,n))return (int)j;
    return -1;
}
static State *clone_state(const Volume *v)
{
    State *s=reserve(v,sizeof(*s));if(s)copy_bytes(s,v->state,sizeof(*s));
    return s;
}
static int submit(Volume *v,State *s)
{
    if(!tree_fits(s)){release(v,s);return IFS_FS_NO_SPACE;}
    for(unsigned j=0;j<FILES;j++){
        File *f=s->file+j;
        clear_bytes(f->name+f->len,NAME_LIMIT+1-f->len);
        clear_bytes(f->run+f->count,(RUNS-f->count)*sizeof(Run));
    }
    int rc=commit_state(v,s);
    if(!rc)copy_bytes(v->state,s,sizeof(*s));
    release(v,s);return rc;
}
static int recover_impl(Volume *v,uint32_t flags,uint64_t *count)
{
    if(!count||flags)return IFS_FS_INVALID;
    *count=0;
    if(!v->state||(v->host->capabilities&IFS_FS_HOST_READ_ONLY))return IFS_FS_ACCESS;
    if(v->plan||v->dirty==2)return IFS_FS_BUSY;
    if(!v->dirty)return 0;
    Volume *fresh=new_volume(v->host);if(!fresh)return IFS_FS_NO_MEMORY;
    int rc=open_native(fresh);
    if(!rc&&(fresh->dirty!=1||!equal(fresh->state,v->state,sizeof(State))))rc=IFS_FS_CORRUPT;
    destroy(fresh);
    if(rc)return rc;
    State *s=v->state;Maps *m=reserve(v,sizeof(*m));Table *t=reserve(v,sizeof(*t));
    if(!t||!m){release(v,t);release(v,m);return IFS_FS_NO_MEMORY;}
    tree(s,t);rc=describe(s,m,t->external);
    if(!rc)rc=records(v,s,m,0);
    if(!rc)rc=barrier(v);
    if(!rc)rc=publish_header(v,s,0);
    if(!rc){refresh(v,s,m);v->dirty=0;}
    release(v,t);release(v,m);
    if(rc)return rc;
    uint64_t errors=0;rc=check_impl(v,0,&errors);
    if(!rc)*count=1;
    return rc;
}
static int change_entry(Volume *v,const char *src,const char *dest,uint32_t type)
{
    int rc=writable(v);if(rc)return rc;
    if(type!=IFS_FS_ENTRY_FILE)return IFS_FS_UNSUPPORTED;
    const State *s=v->state;unsigned n=0;
    int i=find_file(s,src,&n);if(i==-2)return IFS_FS_INVALID;
    if(dest){
        if(i<0)return IFS_FS_NOT_FOUND;
        int other=find_file(s,dest,&n);
        if(other==-2)return IFS_FS_INVALID;
        if(other>=0&&other!=i)return IFS_FS_EXISTS;
        if(other==i)return 0;
    }else{
        if(i>=0)return IFS_FS_EXISTS;
        for(i=0;i<FILES&&s->file[i].len;i++){}
        if(i==FILES)return IFS_FS_NO_SPACE;
    }
    State *next=clone_state(v);if(!next)return IFS_FS_NO_MEMORY;
    File *f=next->file+i;
    if(!dest){
        f->stamp=now(v);
        if(next->indexed){
            if(next->next_cookie>13){release(v,next);return IFS_FS_NO_SPACE;}
            f->cookie=next->next_cookie++;
        }
    }
    f->len=n;copy_bytes(f->name,(dest?dest:src)+1,n+1);
    return submit(v,next);
}
static int remove_impl(Volume *v,const char *path)
{
    int rc=writable(v);if(rc)return rc;
    unsigned n=0;int i=find_file(v->state,path,&n);
    if(i<0)return i==-2?IFS_FS_INVALID:IFS_FS_NOT_FOUND;
    State *s=clone_state(v);if(!s)return IFS_FS_NO_MEMORY;
    clear_bytes(s->file+i,sizeof(File));
    if(s->indexed){
        unsigned used=0;
        for(unsigned k=0;k<FILES;k++)used+=!!s->file[k].len;
        if(!used)s->next_cookie=2;
    }return submit(v,s);
}
/* A candidate span may intersect several files or previous plan
 * reservations. Advance past the entire conflict and check again. */
typedef struct {unsigned file,start,count,gap,size,move;} Move;
typedef struct {uintptr_t id;unsigned done,n;Move move[FILES];} Plan;
static unsigned overlap(unsigned b,unsigned n,unsigned a,unsigned len)
{return n&&len&&b<a+len&&a<b+n?a+len:0;}
static unsigned conflict_end(const State *s,const Plan *q,unsigned b,unsigned n)
{
    unsigned end=0;
    for(unsigned i=0;i<FILES;i++){
        const File *f=s->file+i;
        for(unsigned j=0;j<f->count;j++){
            unsigned next=overlap(b,n,f->run[j].at,f->run[j].n);
            if(next>end)end=next;
        }
    }
    if(q)for(unsigned j=0;j<q->n;j++){
        const Move *x=q->move+j;
        unsigned next=overlap(b,n,x->start,x->count+x->gap);
        if(next>end)end=next;
    }
    return end;
}
static unsigned choose(const State *s,const Plan *q,unsigned n)
{
    unsigned b=FIRST;
    while(b<s->end&&n<=s->end-b){
        unsigned next=conflict_end(s,q,b,n);if(!next)return b;
        b=next;
    }
    return 0;
}
static int vacant(const State *s,const Plan *q,unsigned b,unsigned n)
{return b>=FIRST&&b<=s->end&&n<=s->end-b&&!conflict_end(s,q,b,n);}
/* Preserve the old generation. A write that cannot fit in one free
 * span can still use disjoint intervals. Allocate all new runs before
 * issuing the first data write. A relocation always requires its exact
 * prevalidated destination. */
static int allocate_data(const State *s,File *f,unsigned dest,unsigned n)
{
    if(!n)return 0;
    if(dest)return vacant(s,NULL,dest,n)?add_run(f,dest,n):IFS_FS_NO_SPACE;
    unsigned pos=choose(s,NULL,n);
    if(pos)return add_run(f,pos,n);
    pos=FIRST;
    while(n&&pos<s->end){
        unsigned skip=conflict_end(s,NULL,pos,1);
        if(skip){pos=skip;continue;}
        unsigned low=1,high=n<s->end-pos?n:s->end-pos;
        while(low<high){
            unsigned mid=low+(high-low+1)/2;
            if(conflict_end(s,NULL,pos,mid))high=mid-1;
            else low=mid;
        }
        int rc=add_run(f,pos,low);if(rc)return rc;
        pos+=low;n-=low;
    }
    return n?IFS_FS_NO_SPACE:0;
}
static int subrange(const File *f,File *next,unsigned start,unsigned end)
{
    unsigned at=0;
    for(unsigned j=0;j<f->count&&at<end;j++){
        unsigned stop=at+f->run[j].n,a=at>start?at:start,b=stop<end?stop:end;
        if(a<b){int rc=add_run(next,f->run[j].at+a-at,b-a);if(rc)return rc;}
        at=stop;
    }
    return at<end?IFS_FS_CORRUPT:0;
}
static int replace(Volume *v,unsigned i,uint64_t at,const uint8_t *src,
                   unsigned n,unsigned dest,unsigned size)
{
    const State *before=v->state;const File *old=before->file+i;
    unsigned total=blocks(size);
    unsigned first=dest?0:(unsigned)((at>old->size?old->size:at)/B);
    unsigned end=dest?total:blocks((unsigned)(at+n));
    if(size<old->size)first=end=total;
    if(end>total||first>end)return IFS_FS_INVALID;
    unsigned count=end-first;
    State *s=clone_state(v);if(!s)return IFS_FS_NO_MEMORY;
    File *f=s->file+i;f->size=size;f->count=0;
    if(!dest)f->stamp=now(v);
    int rc=subrange(old,f,0,first);
    if(!rc)rc=allocate_data(before,f,dest,count);
    if(!rc&&total>end)rc=subrange(old,f,end,total);
    uint8_t page[B];
    for(unsigned j=0;!rc&&j<count;j++){
        unsigned logical=first+j,lo=logical*B,hi=lo+B;
        if(lo<old->size&&(lo<at||hi>at+n)){
            unsigned b=ptr_at(old,logical);
            if(!b){rc=IFS_FS_CORRUPT;break;}
            rc=disk_block(v,b,page);if(rc)break;
            if(hi>old->size)clear_bytes(page+(old->size-lo),hi-old->size);
        }else clear_bytes(page,B);
        if(n&&lo<at+n&&hi>at){
            uint64_t a=lo>at?lo:at,z=hi<at+n?hi:at+n;
            copy_bytes(page+(a-lo),src+(a-at),(unsigned)(z-a));
        }
        unsigned target=ptr_at(f,logical);
        if(!target){rc=IFS_FS_CORRUPT;break;}
        rc=page_io(v,target,page,0);
    }
    if(rc){release(v,s);return rc;}
    return submit(v,s);
}
static int change_data(Volume *v,const char *path,uint64_t at,const void *src,unsigned n,int resize)
{
    int rc=writable(v);if(rc)return rc;
    if(!src&&n)return IFS_FS_INVALID;
    const uint64_t capacity=(uint64_t)((const State *)v->state)->end*B;
    if(at>capacity||n>capacity-at)return IFS_FS_NO_SPACE;
    State *s=v->state;unsigned len;
    int i=find_file(s,path,&len);
    if(i<0)return i==-2?IFS_FS_INVALID:IFS_FS_NOT_FOUND;
    File *f=s->file+i;
    if((!resize&&!n)||(resize&&at==f->size))return 0;
    unsigned size=resize||at+n>f->size?(unsigned)(at+n):f->size;
    return replace(v,(unsigned)i,at,src,n,0,size);
}
static int sync_impl(Volume *v)
{
    if(!v->state||(v->host->capabilities&IFS_FS_HOST_READ_ONLY))return IFS_FS_ACCESS;
    return v->dirty?IFS_FS_BUSY:barrier(v);
}
SESSION_CALL(create_file,(void*h,const char*p,uint32_t type),change_entry(v,p,NULL,type))
SESSION_CALL(rename_file,(void*h,const char*a,const char*b),b?change_entry(v,a,b,IFS_FS_ENTRY_FILE):IFS_FS_INVALID)
SESSION_CALL(remove_file,(void*h,const char*p),remove_impl(v,p))
SESSION_CALL(write_file,(void*h,const char*p,uint64_t a,const void*d,uint32_t n),change_data(v,p,a,d,n,0))
SESSION_CALL(truncate_file,(void*h,const char*p,uint64_t n),change_data(v,p,n,NULL,0,1))
SESSION_CALL(recover_volume,(void*h,uint32_t f,uint64_t*n),recover_impl(v,f,n))
SESSION_CALL(sync_volume,(void*h),sync_impl(v))
static const IfsFsVolumeOpsV2 volume_ops={
    .header={2,sizeof(volume_ops),IFS_FS_GROUP_VOLUME,0,IFS_FS_VOLUME_QUERY|IFS_FS_VOLUME_FORMAT|
        IFS_FS_VOLUME_CHECK|IFS_FS_VOLUME_REPAIR|IFS_FS_VOLUME_SYNC},
    .query=mounted_query,.format=format_volume,.check=check_volume,.repair=recover_volume,.sync=sync_volume};
