/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <infiltratr/filesystem_module_v2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <time.h>
typedef struct {int fd;uint32_t sector;uint64_t bytes;unsigned writes,fail_flush;} Media;
static int rd(void *ctx,uint64_t at,void *p,uint32_t n)
{
    Media *m=ctx;
    if(at%m->sector || n%m->sector || n>m->sector || at>m->bytes || n>m->bytes-at)return -1;
    return pread(m->fd,p,n,(off_t)at)==(ssize_t)n?0:-1;
}
static int wr(void *ctx,uint64_t at,const void *p,uint32_t n)
{
    Media *m=ctx;
    if(at%m->sector || n%m->sector || n>m->sector || at>m->bytes || n>m->bytes-at)return -1;
    ++m->writes;
    return pwrite(m->fd,p,n,(off_t)at)==(ssize_t)n?0:-1;
}
static int flush(void *ctx){
    Media *m=ctx;
    if(fsync(m->fd))return -1;
    return m->fail_flush&&!--m->fail_flush?-1:0;
}
static void *allocate(void *ctx,size_t n){(void)ctx;return malloc(n);}
static void release(void *ctx,void *p){(void)ctx;free(p);}
static int entropy(void *ctx,void *p,uint32_t n)
{(void)ctx;return getrandom(p,n,0)==(ssize_t)n?0:-1;}
static uint64_t clock_ns(clockid_t id)
{
    struct timespec ts;
    if(clock_gettime(id,&ts)!=0)return 0u;
    return (uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
}
static uint64_t real_ns(void *ctx){(void)ctx;return clock_ns(CLOCK_REALTIME);}
static uint64_t mono_ns(void *ctx){(void)ctx;return clock_ns(CLOCK_MONOTONIC);}
static int cancelled(void *ctx){(void)ctx;return 0;}
#define CHECK(x) do {if(!(x)){fprintf(stderr,"JFS format line %d: %s\n",__LINE__,#x);goto done;}}while(0)
int main(int argc,char **argv)
{
    if(argc!=4&&argc!=5)return 2;
    void *lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if(!lib){fprintf(stderr,"%s\n",dlerror());return 2;}
    IfsFsModuleApiEntryV2 get=NULL;
    void *symbol=dlsym(lib,IFS_FS_COMMON_EXPORT_V2);
    if(!symbol || sizeof(get)!=sizeof(symbol))return 2;
    memcpy(&get,&symbol,sizeof(get));
    const IfsFsModuleApiV2 *api=get();
    if(!ifs_fs_api_v2_valid(api,"jfs"))return 2;
    const IfsFsCoreOpsV2 *core=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    const IfsFsVolumeOpsV2 *vol=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    if(!core || !vol || !vol->format)return 2;
    Media m={.sector=(uint32_t)strtoul(argv[3],NULL,10),.bytes=128ull*1024u*1024u};
    uint32_t variant=1;
    m.fd=open(argv[2],O_CREAT|O_EXCL|O_NOFOLLOW|O_RDWR,0600);
    if(m.fd<0)return 2;
    int result=1;
    CHECK(ftruncate(m.fd,(off_t)m.bytes)==0);
    IfsFsHostRuntimeV2 h={
        .abi_version=IFS_FS_HOST_ABI_V2,.structure_bytes=sizeof(h),
        .capabilities=IFS_FS_HOST_EXCLUSIVE|IFS_FS_HOST_DURABLE|
                      IFS_FS_HOST_CLOCK|IFS_FS_HOST_CANCEL,
        .volume_bytes=m.bytes,.logical_sector_bytes=m.sector,
        .physical_sector_bytes=m.sector,.maximum_transfer_bytes=m.sector,
        .context=&m,.read_at=rd,.write_at=wr,.flush=flush,
        .allocate=allocate,.release=release,.random_bytes=entropy,
        .monotonic_ns=mono_ns,.realtime_ns=real_ns,.cancelled=cancelled
    },ro=h;
    ro.capabilities=IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_CLOCK|IFS_FS_HOST_CANCEL;
    ro.write_at=NULL;ro.flush=NULL;
    CHECK(ifs_fs_host_v2_valid(&h) && ifs_fs_host_v2_valid(&ro));
    CHECK(vol->format(&ro,variant,NULL,0)==IFS_FS_ACCESS);
    CHECK(vol->format(&h,3,NULL,0)==IFS_FS_UNSUPPORTED&&!m.writes);
    IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
    void *mount=NULL,*other=NULL;
    if(argc==5){
        /* Seed only a newly created regular file. The formatter's original
         * remains read-only and is hashed again by the caller. */
        int source=open(argv[4],O_RDONLY|O_NOFOLLOW);CHECK(source>=0);
        CHECK(lseek(source,0,SEEK_END)==(off_t)m.bytes);
        uint8_t buf[65536];
        for(off_t off=0;off<(off_t)m.bytes;off+=sizeof(buf)){
            CHECK(pread(source,buf,sizeof(buf),off)==(ssize_t)sizeof(buf));
            CHECK(pwrite(m.fd,buf,sizeof(buf),off)==(ssize_t)sizeof(buf));
        }
        CHECK(!close(source)&&!fsync(m.fd));
        int opened=core->mount(&h,&mount,&info);
        if(opened)fprintf(stderr,"mkfs.jfs writable mount rc=%d\n",opened);
        CHECK(!opened&&mount&&!m.writes);
        CHECK(!core->create(mount,"/one",IFS_FS_ENTRY_FILE));
        CHECK(!core->write(mount,"/one",0,"KEEP",4));
        CHECK(!core->create(mount,"/two",IFS_FS_ENTRY_FILE));
        CHECK(!core->write(mount,"/two",0,"two",3));
        CHECK(!core->rename(mount,"/one","/z-continued-name.bin"));
        CHECK(!core->remove(mount,"/two"));
        CHECK(!core->unmount(mount));
        mount=NULL;CHECK(!core->mount(&h,&mount,&info));
        uint64_t errors=0;
        CHECK(!vol->check(mount,0,&errors)&&!errors);
        CHECK(!core->create(mount,"/alpha",IFS_FS_ENTRY_FILE));
        CHECK(!core->write(mount,"/alpha",0,"alpha",5));
        CHECK(!core->unmount(mount));
        mount=NULL;CHECK(!core->mount(&ro,&mount,&info));
        CHECK(!core->read(mount,"/z-continued-name.bin",0,buf,4)&&!memcmp(buf,"KEEP",4));
        CHECK(!core->read(mount,"/alpha",0,buf,5)&&!memcmp(buf,"alpha",5));
        CHECK(!core->unmount(mount));
        puts("JFS independent indexed create, rename, delete, reuse and remount PASS");
        result=0;goto done;
    }
    CHECK(!vol->format(&h,variant,"TEST",0));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(core->mount(&ro,&other,&info)==IFS_FS_BUSY&&!other);
    CHECK(vol->format(&h,variant,NULL,0)==IFS_FS_BUSY);
    static uint8_t src[16515075],got[16515075];
    for(unsigned j=0;j<sizeof(src);j++)src[j]=(uint8_t)((j>>12)^j^0xa5);
    CHECK(!core->create(mount,"/large",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/large",0,src,4096));
    CHECK(!core->create(mount,"/blocker",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/blocker",0,"KEEP",4));
    CHECK(!core->write(mount,"/large",4096,src+4096,sizeof(src)-4096));
    CHECK(!core->rename(mount,"/large","/long-filename-across-slots.bin"));
    CHECK(!core->write(mount,"/long-filename-across-slots.bin",4093,"ABCDEF",6));
    memcpy(src+4093,"ABCDEF",6);
    uint64_t count=0;
    CHECK(!vol->check(mount,0,&count)&&!count);
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(!core->read(mount,"/long-filename-across-slots.bin",0,got,sizeof(got)));
    CHECK(!memcmp(got,src,sizeof(got)));
    CHECK(!vol->check(mount,0,&count)&&!count);
    CHECK(!core->unmount(mount));
    const IfsFsDefragOpsV2 *d=(const void *)ifs_fs_group_v2(api,IFS_FS_GROUP_DEFRAG);
    CHECK(d&&d->recover&&d->plan&&d->verify&&d->execute);
    const char *path="/long-filename-across-slots.bin";
    for(unsigned policy=0;policy<=10;policy+=10){
        for(unsigned fault=1;fault<=6;fault++){
            CHECK(!core->mount(&h,&mount,&info));
            /* Replacing the same two blocks twice may naturally join
             * the original neighbours. Split only a contiguous file,
             * then require two actual physical runs before injection. */
            IfsFsExtentV2 initial[2];unsigned used=0;
            CHECK(!d->map(mount,path,0,initial,2,&used));
            if(used==1){
                CHECK(!core->write(mount,path,8388608,src+8388608,4096));
                CHECK(!d->map(mount,path,0,initial,2,&used));
            }
            CHECK(used==2);
            void *plan=NULL;uint64_t moved=0;
            CHECK(!d->plan(mount,"/",policy,&plan)&&plan);
            CHECK(core->write(mount,path,0,"X",1)==IFS_FS_BUSY);
            CHECK(d->verify(mount,plan)==IFS_FS_BUSY);
            if(fault<=5){
                m.fail_flush=fault;
                int rc=d->execute(mount,plan,&moved);
                if(rc!=IFS_FS_IO_ERROR||m.fail_flush)fprintf(stderr,"policy=%u fault=%u remaining=%u rc=%d\n",policy,fault,m.fail_flush,rc);
                CHECK(rc==IFS_FS_IO_ERROR&&!m.fail_flush);
            }else{
                CHECK(!d->execute(mount,plan,&moved)&&moved>=sizeof(src));
                CHECK(!d->verify(mount,plan));
                IfsFsExtentV2 range[2];unsigned n=0;
                CHECK(!d->map(mount,path,0,range,2,&n)&&n==1&&range->length==sizeof(src));
            }
            d->release_plan(mount,plan);
            CHECK(d->verify(mount,plan)==IFS_FS_INVALID);
            CHECK(!core->unmount(mount));
            CHECK(!core->mount(&h,&mount,&info));
            CHECK(!d->recover(mount,0,&count)&&count==(fault>=2&&fault<=4));
            CHECK(!d->recover(mount,0,&count)&&!count);
            CHECK(!vol->check(mount,0,&count)&&!count);
            CHECK(!core->read(mount,path,0,got,sizeof(got))&&!memcmp(got,src,sizeof(got)));
            CHECK(!core->read(mount,"/blocker",0,got,4)&&!memcmp(got,"KEEP",4));
            CHECK(!core->unmount(mount));
        }
        printf("JFS sector %u policy %u five interruption points, three repairs PASS\n",m.sector,policy);
    }
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->create(mount,"/tail",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/tail",0,src,8192));
    CHECK(!core->truncate(mount,"/tail",511));
    CHECK(!core->write(mount,"/tail",65536,"Z",1));
    CHECK(!core->read(mount,"/tail",0,got,65537)&&!memcmp(got,src,511)&&got[65536]=='Z');
    for(unsigned i=511;i<65536;i++)CHECK(!got[i]);
    CHECK(!core->remove(mount,"/tail"));
    CHECK(info.max_name_bytes>=255);
    char wide[257];memset(wide,'z',sizeof wide);wide[0]='/';wide[sizeof wide-1]=0;
    CHECK(!core->create(mount,wide,IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,wide,(66u<<20)-1,"Z",1));
    CHECK(core->write(mount,wide,UINT64_MAX-1,"BAD",3)!=0);
    for(unsigned extra=0;extra<22;extra++){
        char tmp[32];snprintf(tmp,sizeof tmp,"/file%02u",extra);
        CHECK(!core->create(mount,tmp,IFS_FS_ENTRY_FILE));
    }
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(core->read(mount,"/tail",0,got,1)==IFS_FS_NOT_FOUND);
    CHECK(!core->read(mount,wide,(66u<<20)-2,got,2)&&!got[0]&&got[1]=='Z');
    CHECK(!core->read(mount,wide,0,got,4096));
    for(unsigned z=0;z<4096;z++)CHECK(!got[z]);
    CHECK(!vol->check(mount,0,&count)&&!count);
    printf("JFS sector %u 255-byte name, 66 MiB write, 22 extra files and remount PASS\n",m.sector);
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    for(unsigned extra=0;extra<22;extra++){
        char tmp[32];snprintf(tmp,sizeof tmp,"/file%02u",extra);
        CHECK(!core->remove(mount,tmp));
    }
    for(unsigned k=0;k<16;k++){
        char name[40];snprintf(name,sizeof(name),"/another-long-name-%02u.txt",k);
        CHECK(!core->create(mount,name,IFS_FS_ENTRY_FILE));
        CHECK(!core->write(mount,name,0,src,k+1));
    }
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(!core->read(mount,"/another-long-name-11.txt",0,got,12)&&!memcmp(got,src,12));
    CHECK(!vol->check(mount,0,&count)&&!count);
    CHECK(!core->unmount(mount));
    printf("JFS fileset switch and ownership validation sector %u PASS\n",m.sector);
    result=0;
done:
    close(m.fd);dlclose(lib);return result;
}
