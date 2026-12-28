/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64
#include <infiltratr/filesystem_module_v2.h>
#include <infiltratr/filesystem_format_choices_v2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <time.h>
typedef struct {int fd;uint32_t sector;uint64_t bytes;unsigned writes,fail_flush,allocations;} Media;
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
static void *allocate(void *ctx,size_t n)
{
    Media *m=ctx;void *p=malloc(n);
    if(p)++m->allocations;
    return p;
}
static void release(void *ctx,void *p)
{
    Media *m=ctx;
    if(p){
        if(!m->allocations)abort();
        --m->allocations;free(p);
    }
}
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
/* Inspect raw fields separately from the driver, using the requested
 * byte order and the documented 8192-byte boot area and 4096-byte
 * superblock areas. Never derive expected geometry from a driver read. */
static uint64_t number(const uint8_t *p,unsigned width,unsigned be)
{
    uint64_t n=0;
    for(unsigned i=0;i<width;i++)n=(n<<8)|p[be?i:width-1-i];
    return n;
}
static int valid_crc(const uint8_t *s,unsigned be)
{
    uint32_t crc=0;
    for(unsigned i=8;i<512;i++)for(unsigned bit=128;bit;bit>>=1){
        unsigned feedback=(crc>>31)^!!(s[i]&bit);
        crc<<=1;
        if(feedback)crc^=0x04c11db7u;
    }
    return number(s+4,4,be)==crc;
}
static int geometry_case(const IfsFsModuleApiV2 *api,IfsFsHostRuntimeV2 h,
                         unsigned selector,unsigned block,unsigned be)
{
    const IfsFsCoreOpsV2 *c=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_CORE);
    const IfsFsVolumeOpsV2 *vol=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_VOLUME);
    const IfsFsDefragOpsV2 *d=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_DEFRAG);
    const IfsFsAllocationOpsV2 *space=(const void*)ifs_fs_group_v2(api,IFS_FS_GROUP_ALLOCATION);
    Media *m=h.context;
    uint64_t original=m->bytes,rounded=4u<<20;
    uint64_t last=rounded-4096,blocks=(rounded-16384)/block;
    unsigned before=m->writes;
    int result=1;
    m->bytes=h.volume_bytes=rounded+(m->sector==512?1536:0);
    CHECK(c&&vol&&d&&space);
    if(block<m->sector){
        CHECK(vol->format(&h,selector,NULL,0)==IFS_FS_UNSUPPORTED&&before==m->writes);
        result=0;goto done;
    }
    uint8_t prefix[8192],suffix[1536],raw[8192],sb[2][512];
    memset(prefix,0xa5,sizeof(prefix));memset(suffix,0x3c,sizeof(suffix));
    CHECK(pwrite(m->fd,prefix,sizeof(prefix),0)==sizeof(prefix));
    CHECK(pwrite(m->fd,suffix,sizeof(suffix),rounded)==sizeof(suffix));
    const char *label=be?"1234567890abcdef":"QNX6";
    CHECK(vol->format(&h,selector,"1234567890abcdefg",0)==IFS_FS_INVALID&&before==m->writes);
    CHECK(!vol->format(&h,selector,label,0));
    for(unsigned j=0;j<2;j++){
        uint8_t *p=sb[j];
        CHECK(pread(m->fd,p,512,j?last:8192)==512);
        CHECK(number(p,4,be)==0x68191122&&valid_crc(p,be));
        CHECK(number(p+8,8,be)==2-j&&number(p+24,4,be)==0x104);
        CHECK(number(p+48,4,be)==block&&number(p+60,4,be)==blocks);
        CHECK(number(p+52,4,be)*128==number(p+72,8,be));
        CHECK(number(p+152,8,be)==(blocks+7)/8);
    }
    uint8_t id[16]={0};memcpy(id,label,strlen(label));
    CHECK(!memcmp(sb[0]+32,id,16)&&!memcmp(sb[1]+32,id,16));
    uint32_t variant=0;
    CHECK(!c->probe(&h,&variant)&&variant==1+be);
    IfsFsVolumeInfoV2 info={.structure_bytes=sizeof(info)};
    void *v=NULL;
    CHECK(!c->mount(&h,&v,&info)&&info.variant==variant);
    CHECK(info.block_bytes==block&&info.total_bytes==blocks*block);
    uint8_t data[18*4096],got[sizeof(data)];
    unsigned len=17*block+71;
    for(unsigned i=0;i<len;i++)data[i]=(uint8_t)(i*13u+(i>>7));
    char path[512];
    path[0]='/';memset(path+1,'n',510);path[511]=0;
    CHECK(!c->create(v,"/SPLIT",IFS_FS_ENTRY_FILE));
    CHECK(!c->create(v,"/KEEP",IFS_FS_ENTRY_FILE));
    CHECK(!c->write(v,"/SPLIT",0,data,block));
    CHECK(!c->write(v,"/KEEP",0,"keep",4));
    CHECK(!c->write(v,"/SPLIT",block,data+block,len-block));
    CHECK(!c->rename(v,"/SPLIT",path));
    IfsFsExtentV2 ext[4];uint32_t used=0;
    CHECK(!d->map(v,path,0,ext,4,&used)&&used==2);
    CHECK(ext[0].length==block&&ext[1].length==len-block);
    void *plan=NULL;
    uint64_t moved=0,errors=0;
    CHECK(!d->plan(v,path,10,&plan)&&plan);
    CHECK(!d->execute(v,plan,&moved)&&moved==len&&!d->verify(v,plan));
    d->release_plan(v,plan);
    CHECK(!d->map(v,path,0,ext,4,&used)&&used==1&&ext[0].length==len);
    CHECK(pread(m->fd,got,len,ext[0].physical_offset)==len&&!memcmp(data,got,len));
    CHECK(!vol->check(v,0,&errors)&&!errors);
    CHECK(!vol->query(v,&info));
    IfsFsAllocationRangeV2 ranges[32];
    CHECK(!space->map(v,0,ranges,32,&used)&&used>2);
    CHECK(ranges[0].state==IFS_FS_SPACE_RESERVED&&ranges[0].length==12288);
    CHECK(ranges[used-1].state==IFS_FS_SPACE_RESERVED&&ranges[used-1].physical_offset==last);
    uint64_t free_bytes=0,cursor=0;
    for(unsigned i=0;i<used;i++){
        CHECK(ranges[i].physical_offset==cursor);
        cursor+=ranges[i].length;
        if(ranges[i].state==IFS_FS_SPACE_FREE)free_bytes+=ranges[i].length;
    }
    CHECK(cursor==m->bytes&&free_bytes==info.free_bytes);
    for(unsigned fault=1;fault<=4;fault++){
        m->fail_flush=fault;
        CHECK(c->write(v,path,block-1,"XYZ",3)==IFS_FS_IO_ERROR&&!m->fail_flush);
        CHECK(!c->unmount(v)&&!c->mount(&h,&v,&info));
        CHECK(!d->recover(v,0,&errors)&&!vol->check(v,0,&errors)&&!errors);
        if(fault==4)memcpy(data+block-1,"XYZ",3);
        CHECK(!c->read(v,path,0,got,len)&&!memcmp(data,got,len));
        CHECK(!c->read(v,"/KEEP",0,got,4)&&!memcmp(got,"keep",4));
    }
    CHECK(!c->truncate(v,path,block-3)&&!c->truncate(v,path,block+7));
    CHECK(!c->read(v,path,0,got,block+7)&&!memcmp(got,data,block-3));
    for(unsigned i=block-3;i<block+7;i++)CHECK(!got[i]);
    CHECK(!c->remove(v,path)&&!vol->check(v,0,&errors)&&!errors);
    CHECK(!c->unmount(v));
    h.capabilities=IFS_FS_HOST_READ_ONLY|IFS_FS_HOST_CLOCK|IFS_FS_HOST_CANCEL;
    h.write_at=NULL;h.flush=NULL;
    CHECK(!c->mount(&h,&v,&info));
    CHECK(c->read(v,path,0,got,1)==IFS_FS_NOT_FOUND);
    CHECK(!c->read(v,"/KEEP",0,got,4)&&!memcmp(got,"keep",4));
    CHECK(!c->unmount(v));
    CHECK(pread(m->fd,raw,sizeof(prefix),0)==sizeof(prefix)&&!memcmp(raw,prefix,sizeof(prefix)));
    CHECK(pread(m->fd,raw,sizeof(suffix),rounded)==sizeof(suffix)&&!memcmp(raw,suffix,sizeof(suffix)));
    for(unsigned j=0;j<2;j++){
        uint8_t *p=sb[j];
        CHECK(pread(m->fd,p,512,j?last:8192)==512);
        CHECK(valid_crc(p,be)&&!memcmp(p+32,id,16));
    }
    CHECK(!m->allocations);
    printf("QNX6 %s block %u sector %u geometry, relocation, four interruptions and remount PASS\n",
           be?"BE":"LE",block,m->sector);
    result=0;
done:
    if(result)fprintf(stderr,"QNX6 selector %u, block %u, sector %u\n",selector,block,m->sector);
    m->bytes=original;
    return result;
}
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
    CHECK(vol->format(&h,0,NULL,0)==IFS_FS_UNSUPPORTED&&!m.writes);
    CHECK(vol->format(&h,10,NULL,0)==IFS_FS_UNSUPPORTED&&!m.writes);
    static const unsigned selectors[][3]={
        {1,4096,0},{2,4096,1},{4,512,0},{5,512,1},
        {6,1024,0},{7,1024,1},{8,2048,0},{9,2048,1}
    };
    const IfsFsFormatChoicesOpsV2 *choices=ifs_fs_format_choices_v2(api);
    IfsFsFormatChoiceV2 choice={0};
    CHECK(choices&&choices->get_choice(0,NULL)==IFS_FS_INVALID);
    CHECK(choices->get_choice(0,&choice)==IFS_FS_INVALID);
    choice.structure_bytes=sizeof choice;
    for(unsigned i=0;i<sizeof(selectors)/sizeof(selectors[0]);i++){
        CHECK(choices->get_choice(i,&choice)==IFS_FS_OK);
        CHECK(ifs_fs_format_choice_v2_valid(&choice));
        const IfsFsFormatProfileV2 *p=&choice.profile;
        CHECK(p->format_variant==selectors[i][0]&&p->exact_block_bytes==selectors[i][1]);
        CHECK(p->probe_variant==1+selectors[i][2]&&choice.alternate_probe_variant==p->probe_variant);
        CHECK(!(p->minimum_bytes%4096)&&!(p->maximum_bytes%4096));
        CHECK((p->maximum_bytes-16384u)/p->exact_block_bytes<=UINT32_MAX);
        CHECK(!geometry_case(api,h,p->format_variant,selectors[i][1],selectors[i][2]));
    }
    CHECK(choices->get_choice(8,&choice)==IFS_FS_END);
    CHECK(choices->get_choice(UINT32_MAX,&choice)==IFS_FS_END);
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
    CHECK((a[38]&0xf0)==0x40&&(a[40]&0xc0)==0x80&&!memcmp(a+32,b+32,16));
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
    CHECK(!m.allocations);
    printf("QNX6 sector %u indirect bitmap PASS\n",m.sector);
    result=0;
done:
    close(m.fd);
    dlclose(lib);
    return result;
}
