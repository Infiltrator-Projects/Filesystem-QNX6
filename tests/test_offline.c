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
static uint32_t word(const unsigned char *p)
{return p[0]+((uint32_t)p[1]<<8)+((uint32_t)p[2]<<16)+((uint32_t)p[3]<<24);}
static uint64_t clock_ns(clockid_t id)
{
    struct timespec ts;
    if(clock_gettime(id,&ts)!=0)return 0u;
    return (uint64_t)ts.tv_sec*1000000000ull+(uint64_t)ts.tv_nsec;
}
static uint64_t real_ns(void *ctx){(void)ctx;return clock_ns(CLOCK_REALTIME);}
static uint64_t mono_ns(void *ctx){(void)ctx;return clock_ns(CLOCK_MONOTONIC);}
static int cancelled(void *ctx){(void)ctx;return 0;}
#define CHECK(x) do {if(!(x)){fprintf(stderr,"QNX6 format line %d: %s\n",__LINE__,#x);goto done;}}while(0)
int main(int argc,char **argv)
{
    if(argc!=4)return 2;
    void *lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if(!lib){fprintf(stderr,"%s\n",dlerror());return 2;}
    IfsFsModuleApiEntryV2 get=NULL;
    void *symbol=dlsym(lib,IFS_FS_COMMON_EXPORT_V2);
    if(!symbol || sizeof(get)!=sizeof(symbol))return 2;
    memcpy(&get,&symbol,sizeof(get));
    const IfsFsModuleApiV2 *api=get();
    if(!ifs_fs_api_v2_valid(api,"qnx6"))return 2;
    const IfsFsCoreOpsV2 *core=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    const IfsFsVolumeOpsV2 *vol=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    if(!core || !vol || !vol->format)return 2;
    Media m={.sector=(uint32_t)strtoul(argv[3],NULL,10),.bytes=256ull*1024u*1024u};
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
    const IfsFsDefragOpsV2 *d=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_DEFRAG);
    CHECK(d && d->recover);
    CHECK(vol->format(&ro,variant,NULL,0)==IFS_FS_ACCESS);
    CHECK(vol->format(&h,3,NULL,0)==IFS_FS_UNSUPPORTED&&!m.writes);
    IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
    static unsigned char expected[8388609],got[8388609];
    for(unsigned j=0;j<sizeof(expected);j++)expected[j]=(unsigned char)(j*7+(j>>12)+5);
    void *mount=NULL,*other=NULL;
    for(unsigned policy=0;policy<=10;policy+=10){
        unsigned repairs=0;
        for(unsigned fault=1;fault<=5;fault++){
            CHECK(!vol->format(&h,1,NULL,0));
            CHECK(!core->mount(&h,&mount,&info));
            CHECK(core->mount(&ro,&other,&info)==IFS_FS_BUSY&&!other);
            CHECK(vol->format(&h,1,NULL,0)==IFS_FS_BUSY);
            CHECK(!core->create(mount,"/FIRST",IFS_FS_ENTRY_FILE));
            CHECK(!core->rename(mount,"/FIRST","/PROOF"));
            CHECK(core->create(mount,"/PROOF",IFS_FS_ENTRY_FILE)==IFS_FS_EXISTS);
            CHECK(!core->create(mount,"/BLOCKER",IFS_FS_ENTRY_FILE));
            CHECK(!core->write(mount,"/PROOF",0,expected,4096));
            CHECK(!core->write(mount,"/BLOCKER",0,"KEEP",4));
            CHECK(!core->write(mount,"/PROOF",4096,expected+4096,sizeof(expected)-4096));
            IfsFsExtentV2 ext[2];uint32_t used=0;
            CHECK(!d->map(mount,"/PROOF",0,ext,2,&used)&&used==2);
            uint64_t count=0,moved=0;void *plan=NULL;
            CHECK(!d->plan(mount,"/",policy,&plan)&&plan);
            CHECK(core->write(mount,"/PROOF",0,"X",1)==IFS_FS_BUSY);
            CHECK(d->verify(mount,plan)==IFS_FS_BUSY);
            if(fault<=4){
                m.fail_flush=fault;
                CHECK(d->execute(mount,plan,&moved)==IFS_FS_IO_ERROR&&!m.fail_flush);
            }else{
                CHECK(!d->execute(mount,plan,&moved)&&moved>=sizeof(expected));
                CHECK(!d->verify(mount,plan));
                CHECK(!d->map(mount,"/PROOF",0,ext,2,&used)&&used==1);
            }
            d->release_plan(mount,plan);
            CHECK(d->verify(mount,plan)==IFS_FS_INVALID);
            CHECK(!core->unmount(mount));
            CHECK(!core->mount(&h,&mount,&info));
            CHECK(!d->recover(mount,0,&count));
            if(fault==2)CHECK(count==1);
            if(fault==1||fault>=4)CHECK(count==0);
            repairs+=(unsigned)count;
            CHECK(!d->recover(mount,0,&count)&&!count);
            CHECK(!vol->check(mount,0,&count)&&!count);
            CHECK(!core->unmount(mount));
            CHECK(!core->mount(&ro,&mount,&info));
            CHECK(core->mount(&h,&other,&info)==IFS_FS_BUSY&&!other);
            CHECK(core->write(mount,"/PROOF",0,"X",1)==IFS_FS_ACCESS);
            CHECK(!core->read(mount,"/PROOF",0,got,sizeof(got))&&!memcmp(got,expected,sizeof(got)));
            CHECK(!core->read(mount,"/BLOCKER",0,got,4)&&!memcmp(got,"KEEP",4));
            CHECK(!core->unmount(mount));
        }
        CHECK(repairs>0);
        printf("QNX6 policy %u sector %u four interruptions and %u secondary repairs PASS\n",policy,m.sector,repairs);
    }
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->truncate(mount,"/PROOF",511));
    CHECK(!core->truncate(mount,"/PROOF",65537));
    CHECK(!core->read(mount,"/PROOF",0,got,65537)&&!memcmp(got,expected,511));
    for(unsigned i=511;i<65537;i++)CHECK(got[i]==0);
    CHECK(!core->remove(mount,"/PROOF"));
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(core->read(mount,"/PROOF",0,got,1)==IFS_FS_NOT_FOUND);
    CHECK(!core->read(mount,"/BLOCKER",0,got,4)&&!memcmp(got,"KEEP",4));
    CHECK(!core->create(mount,"/REUSED",IFS_FS_ENTRY_FILE));
    CHECK(!core->unmount(mount));
    /* Independent readers can outlive removal of an earlier handle. */
    void *readers[65]={0};
    for(unsigned j=0;j<65;j++)CHECK(!core->mount(&ro,&readers[j],&info));
    CHECK(core->mount(&h,&mount,&info)==IFS_FS_BUSY&&!mount);
    for(unsigned j=0;j<65;j+=2)CHECK(!core->unmount(readers[j]));
    for(unsigned j=1;j<65;j+=2){
        CHECK(!core->read(readers[j],"/BLOCKER",0,got,4)&&!memcmp(got,"KEEP",4));
        CHECK(!core->unmount(readers[j]));
    }
    CHECK(core->unmount(readers[6])==IFS_FS_INVALID);
    /* Cross the single-indirect limit in both directions and relocate
     * the double-indirect tree after displacing a data block. */
    CHECK(!core->mount(&h,&mount,&info));
    const uint64_t edge=64ull<<20;
    CHECK(!core->write(mount,"/REUSED",edge-2,"abcd",4));
    CHECK(!core->write(mount,"/REUSED",8192,"move",4));
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->read(mount,"/REUSED",edge-4,got,6)&&!memcmp(got,"\0\0abcd",6));
    void *wide=NULL;
    uint64_t moved_wide=0,errors_wide=0;
    CHECK(!d->plan(mount,"/REUSED",10,&wide)&&wide);
    CHECK(!d->execute(mount,wide,&moved_wide)&&moved_wide>=edge+2);
    CHECK(!d->verify(mount,wide));
    d->release_plan(mount,wide);
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->read(mount,"/REUSED",8192,got,4)&&!memcmp(got,"move",4));
    CHECK(!core->read(mount,"/REUSED",edge-2,got,4)&&!memcmp(got,"abcd",4));
    CHECK(!core->truncate(mount,"/REUSED",edge));
    CHECK(!core->truncate(mount,"/REUSED",edge+2));
    CHECK(!core->read(mount,"/REUSED",edge-2,got,4)&&!memcmp(got,"ab\0\0",4));
    CHECK(!core->truncate(mount,"/REUSED",8196));
    CHECK(!vol->check(mount,0,&errors_wide)&&!errors_wide);
    CHECK(!core->unmount(mount));
    printf("QNX6 sector %u direct, single and double indirect resize, relocation and remount PASS\n",m.sector);
    /* Cross inode pages, an indirect inode-table root, and directory pages.
     * Check old data, a hole in the middle, and shrinkage of the last page. */
    CHECK(!core->mount(&h,&mount,&info));
    for(unsigned j=0;j<270;j++){
        char path[20];snprintf(path,sizeof(path),"/FILE%04u",j);
        CHECK(!core->create(mount,path,IFS_FS_ENTRY_FILE));
    }
    CHECK(!core->write(mount,"/FILE0269",0,"late",4));
    CHECK(!core->remove(mount,"/FILE0126"));
    CHECK(!core->rename(mount,"/FILE0127","/MIDDLE"));
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->read(mount,"/FILE0269",0,got,4)&&!memcmp(got,"late",4));
    CHECK(!d->plan(mount,"/",10,&wide)&&wide);
    CHECK(!d->execute(mount,wide,&moved_wide));
    CHECK(!d->verify(mount,wide));
    d->release_plan(mount,wide);
    CHECK(!core->write(mount,"/MIDDLE",0,"page",4));
    for(int j=269;j>=250;j--){
        char path[20];snprintf(path,sizeof(path),"/FILE%04d",j);
        CHECK(!core->remove(mount,path));
    }
    CHECK(!vol->check(mount,0,&errors_wide)&&!errors_wide);
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(!core->read(mount,"/MIDDLE",0,got,4)&&!memcmp(got,"page",4));
    CHECK(core->read(mount,"/FILE0269",0,got,1)==IFS_FS_NOT_FOUND);
    CHECK(!core->read(mount,"/BLOCKER",0,got,4)&&!memcmp(got,"KEEP",4));
    CHECK(!core->unmount(mount));
    printf("QNX6 sector %u multi-page inode table and directory PASS\n",m.sector);
    /* Cross the direct/indirect long-name boundary, including a hole
     * in the directory and conversion back to an inline name. */
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(info.max_name_bytes==510);
    char longpath[513];longpath[0]='/';
    memset(longpath+1,'t',511);longpath[512]=0;
    CHECK(core->create(mount,longpath,IFS_FS_ENTRY_FILE)==IFS_FS_INVALID);
    longpath[511]=0;
    for(int j=0;j<19;j++){
        longpath[1]=(char)('A'+j);
        CHECK(!core->create(mount,longpath,IFS_FS_ENTRY_FILE));
        CHECK(!core->write(mount,longpath,0,&j,sizeof(j)));
    }
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    for(int j=0;j<19;j++){
        longpath[1]=(char)('A'+j);
        int value=-1;
        CHECK(!core->read(mount,longpath,0,&value,sizeof(value))&&value==j);
    }
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&h,&mount,&info));
    longpath[1]='D';CHECK(!core->rename(mount,longpath,"/SHORT"));
    longpath[1]='Z';CHECK(!core->rename(mount,"/SHORT",longpath));
    CHECK(core->create(mount,longpath,IFS_FS_ENTRY_FILE)==IFS_FS_EXISTS);
    for(int j=0;j<3;j++){
        longpath[1]=(char)('A'+j);
        CHECK(!core->remove(mount,longpath));
    }
    longpath[1]='Z';CHECK(!d->plan(mount,longpath,10,&wide));
    CHECK(!d->execute(mount,wide,&moved_wide)&&!d->verify(mount,wide));
    d->release_plan(mount,wide);
    CHECK(!vol->check(mount,0,&errors_wide)&&!errors_wide);
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    int value=-1;
    CHECK(!core->read(mount,longpath,0,&value,sizeof(value))&&value==3);
    CHECK(!core->unmount(mount));
    printf("QNX6 sector %u 510-byte long names and indirect longfile migration PASS\n",m.sector);
    /* Damage only the active allocation bitmap. A lower serial is not
     * a licence to roll back or to silently discard a published root. */
    unsigned char a[512],b[512],byte;
    CHECK(pread(m.fd,a,sizeof(a),8192)==sizeof(a));
    CHECK(pread(m.fd,b,sizeof(b),m.bytes-4096)==sizeof(b));
    const unsigned char *s=word(a+8)>word(b+8)?a:b;
    off_t map=12288+(off_t)word(s+160)*4096;
    CHECK(pread(m.fd,&byte,1,map)==1);
    unsigned before=m.writes;
    byte^=1;CHECK(pwrite(m.fd,&byte,1,map)==1);
    CHECK(core->mount(&h,&mount,&info)==IFS_FS_CORRUPT&&!mount&&m.writes==before);
    byte^=1;CHECK(pwrite(m.fd,&byte,1,map)==1&&!fsync(m.fd));
    /* A sparse image beyond the former bitmap ceiling. */
    m.bytes=h.volume_bytes=ro.volume_bytes=UINT64_C(3)<<30;
    CHECK(!ftruncate(m.fd,(off_t)m.bytes));
    CHECK(!vol->format(&h,1,NULL,0));
    CHECK(!core->mount(&h,&mount,&info));
    CHECK(!core->create(mount,"/LARGE",IFS_FS_ENTRY_FILE));
    CHECK(!core->write(mount,"/LARGE",0,"bitmap",6));
    CHECK(!core->unmount(mount));
    CHECK(!core->mount(&ro,&mount,&info));
    CHECK(!core->read(mount,"/LARGE",0,got,6)&&!memcmp(got,"bitmap",6));
    CHECK(!core->unmount(mount));
    printf("QNX6 sector %u indirect bitmap PASS\n",m.sector);
    result=0;
done:
    close(m.fd);
    dlclose(lib);
    return result;
}
