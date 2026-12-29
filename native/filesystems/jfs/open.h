/* SPDX-License-Identifier: GPL-3.0-or-later */
static atomic_flag opening=ATOMIC_FLAG_INIT;
static int conflict(int writer)
{
    int busy=0;
    ifs_fs_session_lock_v2(&sessions.guard);
    for(IfsFsSessionLinkV2 *l=sessions.head;l;l=l->next){
        Volume *v=l->volume;
        if(writer||!(v->host->capabilities&IFS_FS_HOST_READ_ONLY)){busy=1;break;}
    }
    ifs_fs_session_unlock_v2(&sessions.guard);
    return busy;
}

static Volume *new_volume(const IfsFsHostRuntimeV2 *h)
{
    Volume *v=h->allocate(h->context,sizeof(*v));if(!v)return NULL;
    clear_bytes(v,sizeof(*v));ifs_fs_session_copy_host_v2(&v->runtime,h);
    v->host=&v->runtime;return v;
}
static int mount_volume(const IfsFsHostRuntimeV2 *h,void **out,IfsFsVolumeInfoV2 *info)
{
    if(!out||!info||info->structure_bytes<sizeof(*info)||!ifs_fs_host_v2_valid(h))
        return IFS_FS_INVALID;
    *out=NULL;
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int writer=!(h->capabilities&IFS_FS_HOST_READ_ONLY);
    uint32_t variant;
    int rc=conflict(writer)?IFS_FS_BUSY:probe(h,&variant);
    if(!rc){
        uint8_t sb[512];rc=ifs_fs_host_read_bytes_v2(h,8u*B,sb,sizeof(sb));
        /* Native mounts update s_logdev and s_logserial without
         * changing the format version or aggregate flags. */
        int imported=!rc&&(variant!=1||le32(sb+36)!=FLAGS||le32(sb+16)!=B||
                            le32(sb+64)||le32(sb+68));
        if(imported&&!writer){
            rc=mount_foreign(h,out,info);
        }else if(!rc){
            Volume *v=new_volume(h);
            if(!v)rc=IFS_FS_NO_MEMORY;
            else{
                rc=imported?open_checkpoint(v):open_native(v);
                if(!rc&&v->dirty&&!writer)rc=IFS_FS_BUSY;
                if(!rc)rc=info_raw(v,info);
                if(!rc)rc=ifs_fs_session_publish_v2(&sessions,&v->session,v,out);
                if(rc)destroy(v);
            }
        }
    }
    atomic_flag_clear(&opening);return rc;
}
static int format_volume(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(atomic_flag_test_and_set(&opening))return IFS_FS_BUSY;
    int rc=conflict(1)?IFS_FS_BUSY:format_impl(h,variant,label,flags);
    atomic_flag_clear(&opening);return rc;
}

static int check_impl(Volume *v,uint32_t flags,uint64_t *errors)
{
    if(!errors||flags)return IFS_FS_INVALID;
    *errors=0;
    if(!v->state)return IFS_FS_UNSUPPORTED;
    if(v->dirty){*errors=1;return IFS_FS_CORRUPT;}
    Volume *fresh=new_volume(v->host);if(!fresh)return IFS_FS_NO_MEMORY;
    const State *state=v->state;
    int rc=state->live_table?open_checkpoint(fresh):open_native(fresh);
    if(!rc&&(fresh->dirty||
        !equal(fresh->state,v->state,sizeof(State))))rc=IFS_FS_CORRUPT;
    destroy(fresh);
    if(rc==IFS_FS_CORRUPT)*errors=1;
    return rc;
}
#define SESSION_CALL(name,args,call) static int name args{ \
    void *raw; int rc=ifs_fs_session_lookup_v2(&sessions,h,0,&raw); \
    if(rc)return rc; \
    Volume *v=raw;rc=(call);ifs_fs_session_return_v2(&sessions,&v->session);return rc;}
SESSION_CALL(check_volume,(void*h,uint32_t flags,uint64_t*n),check_impl(v,flags,n))

