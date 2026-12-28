/* SPDX-License-Identifier: GPL-3.0-or-later
 * Standard, endian-aware Power-Safe layout. Both roots have an inode
 * table and bitmap in separate halves of the system area. File data,
 * directories and indirect pages are ordinary copy-on-write blocks.
 * Keep the general reader independent of the narrower update profile.
 */
#include <infiltratr/filesystem_block_map_v2.h>
enum { DEFAULT_BLOCK=4096, FIRST=BOOT+AREA, OVERHEAD=FIRST+AREA,
       VOLUME_LABEL=0x04, LFN_CKSUM=0x100 };
#define MAX_BYTES (OVERHEAD+(uint64_t)UINT32_MAX*DEFAULT_BLOCK)
#define MIN_BYTES (OVERHEAD+5u*DEFAULT_BLOCK)
typedef struct {uint32_t page;uint8_t text[MAX_NAME+2];} LongName;
typedef struct {
    LongName *names;
    uint32_t blocks,maps,bank,free,files,items,tables;
    uint8_t sb[SUPER],*bits,*nodes,*dir;
} View;
typedef struct {
    View live;
    uint8_t *prior;
    int repair;
} Pair;
/* All integers, including nested pointers, follow the on-disk order.
 * Filenames, UUIDs, bitmap bytes and file contents remain byte strings. */
static void put16(const Volume *v,uint8_t *p,uint32_t x)
{p[v->be]=(uint8_t)x;p[1-v->be]=(uint8_t)(x>>8);}
static void put32(const Volume *v,uint8_t *p,uint32_t x)
{put16(v,p+2*v->be,x);put16(v,p+2*(1-v->be),x>>16);}
static void put64(const Volume *v,uint8_t *p,uint64_t x)
{put32(v,p+4*v->be,(uint32_t)x);put32(v,p+4*(1-v->be),(uint32_t)(x>>32));}
static uint32_t time_now(const Volume *v)
{return v->host.realtime_ns?(uint32_t)(v->host.realtime_ns(v->host.context)/1000000000u):0;}
static unsigned pages(const Volume *v,uint64_t size){return (unsigned)((size+v->block-1)/v->block);}
static uint64_t position(const Volume *v,unsigned b){return FIRST+(uint64_t)b*v->block;}
static uint64_t anchor(const Volume *v,unsigned bank)
{return bank?position(v,v->blocks):BOOT;}
/* The inode file and bitmap each have a root in the superblock.
 * In each system half, store the leaves first, then successive tiers
 * of indirect blocks. Legacy one-page tables use this same layout. */
static unsigned branches(const Volume *v,unsigned n){return n/(v->block/4u)+(n%(v->block/4u)!=0);}
static unsigned tier_size(const Volume *v,unsigned n)
{
    unsigned total=n;
    while(n>PTRS){n=branches(v,n);total+=n;}
    return total;
}
static unsigned half(const Volume *v,const View *m){return tier_size(v,m->tables)+tier_size(v,m->maps);}
static unsigned reserved(const Volume *v,const View *m){return 2*half(v,m);}
static unsigned table(const Volume *v,const View *m){return m->bank*half(v,m);}
static unsigned bitmap(const Volume *v,const View *m){return table(v,m)+tier_size(v,m->tables);}
static size_t map_bytes(const Volume *v){return (size_t)pages(v,((uint64_t)v->blocks+7)/8)*v->block;}
static size_t dir_bytes(const Volume *v,uint32_t items){return (size_t)pages(v,((uint64_t)items+1)*DIRENT)*v->block;}
static size_t buffers(const Volume *v)
{return map_bytes(v)+(size_t)v->inodes*INODE+dir_bytes(v,v->inodes)+(size_t)v->inodes*sizeof(LongName);}
static void bind_view(const Volume *v,View *m,uint8_t *region)
{
    m->bits=region;
    m->nodes=region+map_bytes(v);
    m->dir=m->nodes+(size_t)v->inodes*INODE;
    m->names=(LongName *)(m->dir+dir_bytes(v,v->inodes));
}
static int bit(const uint8_t *map,unsigned b){return (map[b/8]>>(b%8))&1;}
static void mark(uint8_t *map,unsigned b,int used)
{
    uint8_t mask=(uint8_t)(1u<<(b%8));
    if(used)map[b/8]|=mask;else map[b/8]&=(uint8_t)~mask;
}
static void *alloc(const Volume *v,size_t n){return v->host.allocate(v->host.context,n);}
static void drop(const Volume *v,void *p){if(p)v->host.release(v->host.context,p);}
static int sync_disk(const Volume *v)
{return v->host.flush(v->host.context)?IFS_FS_IO_ERROR:IFS_FS_OK;}
static int write_page(const Volume *v,uint64_t off,const uint8_t *bytes,unsigned n)
{
    if(cancel(v))return IFS_FS_BUSY;
    if(n>v->block)return IFS_FS_INVALID;
    uint8_t check[MAX_BLOCK];
    int rc=ifs_fs_host_write_bytes_v2(&v->host,off,bytes,n);
    if(!rc)rc=rd(v,off,check,n);
    return rc?rc:same(check,bytes,n)?IFS_FS_OK:IFS_FS_IO_ERROR;
}
/* mkqnx6fs rounds down a partition to a 4 KiB boundary. Each
 * superblock area occupies 4096 bytes independently of the data unit. */
static int geometry(const IfsFsHostRuntimeV2 *h,unsigned block,uint32_t *blocks)
{
    uint64_t size=h->volume_bytes-(h->volume_bytes%AREA);
    if(block<512||block>MAX_BLOCK||(block&(block-1))||
       h->logical_sector_bytes>block||h->volume_bytes%h->logical_sector_bytes||
       size<OVERHEAD+5u*block||(size-OVERHEAD)/block>UINT32_MAX)
        return IFS_FS_UNSUPPORTED;
    *blocks=(uint32_t)((size-OVERHEAD)/block);
    return IFS_FS_OK;
}
static int layout(const Volume *v,View *m)
{
    uint32_t blocks;
    unsigned ipb=v->block/INODE;
    if(geometry(&v->host,v->block,&blocks)||v->blocks!=blocks||
       !v->inodes||v->inodes%ipb)return IFS_FS_UNSUPPORTED;
    m->blocks=v->blocks;m->maps=(unsigned)(map_bytes(v)/v->block);
    m->items=v->inodes;m->tables=v->inodes/ipb;
    if(reserved(v,m)>=m->blocks)return IFS_FS_UNSUPPORTED;
    return IFS_FS_OK;
}
static void root_record(const Volume *v,uint8_t *p,unsigned start,unsigned blocks,uint64_t bytes)
{
    zero(p,80);put64(v,p,bytes);
    while(blocks>PTRS){
        start+=blocks;blocks=branches(v,blocks);++p[72];
    }
    for(unsigned i=0;i<PTRS;i++)put32(v,p+8+4*i,i<blocks?start+i:NONE);
}
/* Recreate every system pointer independently during validation. No
 * untrusted system pointer is used to select a target for a write. */
static int system_pages(const Volume *v,unsigned start,unsigned count,int writing)
{
    uint8_t expect[MAX_BLOCK],actual[MAX_BLOCK];
    while(count>PTRS){
        unsigned n=branches(v,count);
        for(unsigned i=0;i<n;i++){
            if(cancel(v))return IFS_FS_BUSY;
            for(unsigned j=0;j<(v->block/4u);j++){
                unsigned k=i*(v->block/4u)+j;
                put32(v,expect+4*j,k<count?start+k:NONE);
            }
            uint64_t at=position(v,start+count+i);
            int rc=writing?write_page(v,at,expect,v->block):rd(v,at,actual,v->block);
            if(rc)return rc;
            if(!writing&&!same(actual,expect,v->block))return IFS_FS_CORRUPT;
        }
        start+=count;count=n;
    }
    return 0;
}
static void header(const Volume *v,View *m,uint64_t serial)
{
    uint8_t *p=m->sb;
    put32(v,p,MAGIC);put64(v,p+8,serial);
    put32(v,p+48,v->block);put32(v,p+52,m->items);put32(v,p+56,m->items-m->files-1);
    put32(v,p+60,m->blocks);put32(v,p+64,m->free);
    root_record(v,p+72,table(v,m),m->tables,(uint64_t)m->items*INODE);
    root_record(v,p+152,bitmap(v,m),m->maps,((uint64_t)m->blocks+7)/8);
    if(!u64(p+232,v->be))root_record(v,p+232,0,0,0);
    root_record(v,p+312,0,0,0);
    put32(v,p+4,crc32(p+8,SUPER-8));
}
static int header_valid(const Volume *v,View *m,unsigned bank)
{
    int rc=layout(v,m);if(rc)return rc;
    uint8_t raw[SUPER];rc=rd(v,anchor(v,bank),raw,SUPER);if(rc)return rc;
    if(u32(raw,v->be)!=MAGIC||u32(raw+4,v->be)!=crc32(raw+8,SUPER-8))return IFS_FS_CORRUPT;
    if(u32(raw+56,v->be)>=m->items||u32(raw+64,v->be)>m->blocks)return IFS_FS_UNSUPPORTED;
    m->free=u32(raw+64,v->be);m->files=m->items-u32(raw+56,v->be)-1;m->bank=bank;
    zero(m->sb,SUPER);copy(m->sb+16,raw+16,8);copy(m->sb+32,raw+32,16);
    uint32_t flags=u32(raw+24,v->be);
    if(flags&~(VOLUME_LABEL|LFN_CKSUM))return IFS_FS_UNSUPPORTED;
    put32(v,m->sb+24,flags);
    if(u64(raw+232,v->be))copy(m->sb+232,raw+232,73);
    put16(v,m->sb+28,1);
    header(v,m,u64(raw+8,v->be));
    return same(m->sb,raw,SUPER)?IFS_FS_OK:IFS_FS_UNSUPPORTED;
}
static void inode_record(const Volume *v,uint8_t *p,int dir,uint32_t stamp)
{
    zero(p,INODE);
    for(unsigned i=16;i<=28;i+=4)put32(v,p+i,stamp);
    put16(v,p+32,dir?0040755:0100644);p[101]=dir?1:3;
    for(unsigned i=0;i<PTRS;i++)put32(v,p+36+4*i,NONE);
}
static void name_record(const Volume *v,uint8_t *p,unsigned id,const char *name,unsigned n)
{zero(p,DIRENT);put32(v,p,id);p[4]=(uint8_t)n;copy(p+5,name,n);}
static int plain_name(const char *s,unsigned n)
{
    if(!n||n>MAX_NAME||(n==1&&s[0]=='.')||(n==2&&same(s,"..",2)))return 0;
    for(unsigned i=0;i<n;i++)if(!s[i]||s[i]=='/')return 0;
    return 1;
}
static int64_t find_name(const Volume *v,const View *m,const char *s,unsigned n)
{
    for(unsigned i=1;i<m->items;i++){
        const uint8_t *e=m->dir+((size_t)i+1)*DIRENT;
        if(e[4]==255){
            const uint8_t *txt=m->names[i].text;
            if(u16(txt,v->be)==n&&same(txt+2,s,n))return i;
        }else if(n==e[4]&&same(e+5,s,n))return i;
    }
    return -1;
}
static int own(const View *m,uint8_t *seen,unsigned b,unsigned *total)
{
    if(b>=m->blocks||bit(seen,b))return IFS_FS_CORRUPT;
    mark(seen,b,1);(*total)++;
    return IFS_FS_OK;
}
static unsigned depth_for(const Volume *v,unsigned n)
{
    unsigned d=0;
    while(n>PTRS){++d;n=branches(v,n);}
    return d;
}
static int inspect_tree(const Volume *v,View *m,uint8_t *seen,unsigned *used,
                        const uint8_t *ptr,unsigned slots,unsigned level,unsigned *left)
{
    for(unsigned j=0;j<slots;j++){
        unsigned b=u32(ptr+4*j,v->be);
        if(!*left){if(b!=NONE)return IFS_FS_CORRUPT;continue;}
        if(own(m,seen,b,used))return IFS_FS_CORRUPT;
        if(!level){--*left;continue;}
        if(cancel(v))return IFS_FS_BUSY;
        uint8_t page[MAX_BLOCK];
        int rc=rd(v,position(v,b),page,v->block);if(rc)return rc;
        rc=inspect_tree(v,m,seen,used,page,(v->block/4u),level-1,left);if(rc)return rc;
    }
    return 0;
}
/* Reconstruct ownership independently of the allocation bits. Every
 * used pointer is visited once, including each indirect page itself. */
static int inspect(const Volume *v,View *m,uint8_t *seen)
{
    int rc=system_pages(v,table(v,m),m->tables,0);if(rc)return rc;
    rc=system_pages(v,bitmap(v,m),m->maps,0);if(rc)return rc;
    for(unsigned i=0;i<m->tables;i++){
        if(cancel(v))return IFS_FS_BUSY;
        rc=rd(v,position(v,table(v,m)+i),m->nodes+(size_t)i*v->block,v->block);if(rc)return rc;
    }
    for(unsigned i=0;i<m->maps;i++){
        rc=rd(v,position(v,bitmap(v,m)+i),m->bits+(size_t)i*v->block,v->block);if(rc)return rc;
    }
    zero(seen,map_bytes(v));
    unsigned used=reserved(v,m);
    for(unsigned b=0;b<used;b++)mark(seen,b,1);
    for(uint64_t b=m->blocks;b<(uint64_t)m->maps*8*v->block;b++)mark(seen,b,1);
    uint8_t blank[MAX_BLOCK];zero(blank,v->block);
    unsigned objects=0;
    for(unsigned i=0;i<m->items;i++){
        const uint8_t *p=m->nodes+(size_t)i*INODE;
        if(i&&same(p,blank,INODE))continue;
        ++objects;
        uint64_t size=u64(p,v->be);
        if(size>(uint64_t)m->blocks*v->block||(!i&&(size<2*DIRENT||size>((uint64_t)m->items+1)*DIRENT||size%DIRENT))||
           u16(p+32,v->be)!=(i?0100644u:0040755u)||p[101]!=(i?3:1)||
           u16(p+34,v->be)||!same(p+102,blank,26))return IFS_FS_CORRUPT;
        unsigned left=pages(v,size),level=depth_for(v,left);
        if(p[100]!=level)return IFS_FS_CORRUPT;
        rc=inspect_tree(v,m,seen,&used,p+36,PTRS,level,&left);
        if(rc||left)return rc?rc:IFS_FS_CORRUPT;
    }
    Tree names;
    root_tree(v,m->sb+232,&names);
    if(names.bytes%v->block||names.bytes/v->block>m->files||names.levels!=depth_for(v,pages(v,names.bytes)))
        return IFS_FS_CORRUPT;
    unsigned remaining=pages(v,names.bytes);
    rc=inspect_tree(v,m,seen,&used,m->sb+240,PTRS,names.levels,&remaining);
    if(rc||remaining)return rc?rc:IFS_FS_CORRUPT;
    if(objects!=m->files+1||m->free!=m->blocks-used||
       !same(seen,m->bits,m->maps*v->block))return IFS_FS_CORRUPT;
    Tree t={.bytes=u64(m->nodes,v->be),.levels=m->nodes[100]};
    for(unsigned j=0;j<PTRS;j++)t.ptr[j]=u32(m->nodes+36+j*4,v->be);
    size_t bytes=dir_bytes(v,m->items);
    zero(m->dir,bytes);
    for(unsigned j=0;j<pages(v,t.bytes);j++){
        uint32_t b;
        rc=physical(v,&t,j,&b);if(rc)return rc;
        rc=rd(v,position(v,b),m->dir+(size_t)j*v->block,v->block);if(rc)return rc;
    }
    name_record(v,blank,1,".",1);name_record(v,blank+DIRENT,1,"..",2);
    if(!same(m->dir,blank,2*DIRENT))return IFS_FS_CORRUPT;
    uint64_t used_dir=2*DIRENT;
    unsigned nlong=0;
    zero(m->names,(size_t)m->items*sizeof(LongName));
    for(unsigned i=1;i<m->items;i++){
        size_t offset=((size_t)i+1)*DIRENT;
        const uint8_t *e=m->dir+offset;
        zero(blank,DIRENT);
        if(m->nodes[(size_t)i*INODE+101]){
            const char *name=(const char *)e+5;
            unsigned n=e[4];
            if(n==255){
                LongName *ln=m->names+i;
                if(u32(e+8,v->be)!=nlong)return IFS_FS_CORRUPT;
                rc=physical(v,&names,nlong,&ln->page);if(rc)return rc;
                rc=rd(v,position(v,ln->page),ln->text,sizeof(ln->text));if(rc)return rc;
                n=u16(ln->text,v->be);name=(const char *)ln->text+2;
                if(n<=SHORT_NAME||n>MAX_NAME)return IFS_FS_CORRUPT;
                put32(v,blank,i+1);blank[4]=255;
                put32(v,blank+8,nlong++);put32(v,blank+12,long_checksum(name,n));
            }else{
                if(n>SHORT_NAME)return IFS_FS_CORRUPT;
                name_record(v,blank,i+1,name,n);
            }
            if(!plain_name(name,n)||find_name(v,m,name,n)!=(int64_t)i)return IFS_FS_CORRUPT;
            used_dir=offset+DIRENT;
        }
        if(!same(e,blank,DIRENT))return IFS_FS_CORRUPT;
    }
    zero(blank,v->block);
    size_t end=((size_t)m->items+1)*DIRENT;
    return nlong==names.bytes/v->block&&used_dir==t.bytes&&same(m->dir+end,blank,bytes-end)?IFS_FS_OK:IFS_FS_CORRUPT;
}
static size_t pair_bytes(const Volume *v){return sizeof(Pair)+buffers(v)+map_bytes(v);}
static int read_pair(const Volume *v,Pair *p)
{
    View temp={0};
    if((v->variant!=1&&v->variant!=2)||v->base!=FIRST||layout(v,&temp))
        return IFS_FS_UNSUPPORTED;
    View *a=&p->live,*b=&temp;
    int rc=header_valid(v,a,0);if(!rc)rc=header_valid(v,b,1);
    if(!rc){
        uint64_t x=u64(a->sb+8,v->be),y=u64(b->sb+8,v->be);
        if(!same(a->sb+24,b->sb+24,4)||!same(a->sb+32,b->sb+32,16)||!same(a->sb+16,b->sb+16,4)||
           (x>y?x-y:y-x)!=1||v->serial!=(x>y?x:y))rc=IFS_FS_CORRUPT;
        else if(y>x){
            *a=*b;rc=header_valid(v,b,0);
        }
    }
    if(rc)return rc;
    bind_view(v,a,(uint8_t *)(p+1));
    p->prior=a->bits+buffers(v);
    rc=inspect(v,a,p->prior);if(rc)return rc;
    uint8_t *scratch=alloc(v,buffers(v));if(!scratch)return IFS_FS_NO_MEMORY;
    bind_view(v,b,scratch);
    rc=inspect(v,b,p->prior);
    p->repair=rc==IFS_FS_CORRUPT;
    drop(v,scratch);
    return p->repair?IFS_FS_OK:rc;
}
/* The inactive half is often unchanged outside a few pages. Compare
 * its actual bytes before skipping a write. Preserve the publication
 * barriers, readback of modified pages and the superblock commit. */
static int refresh_page(const Volume *v,uint64_t off,const uint8_t *data)
{
    uint8_t previous[MAX_BLOCK];
    if(cancel(v))return IFS_FS_BUSY;
    int rc=rd(v,off,previous,v->block);if(rc)return rc;
    return same(previous,data,v->block)?IFS_FS_OK:write_page(v,off,data,v->block);
}
static int publish(const Volume *v,View *m,uint64_t serial)
{
    header(v,m,serial);
    int rc=sync_disk(v);
    for(unsigned i=0;!rc&&i<m->maps;i++)
        rc=refresh_page(v,position(v,bitmap(v,m)+i),m->bits+(size_t)i*v->block);
    if(!rc)rc=sync_disk(v);
    if(!rc)rc=system_pages(v,bitmap(v,m),m->maps,1);
    for(unsigned i=0;!rc&&i<m->tables;i++)
        rc=refresh_page(v,position(v,table(v,m)+i),m->nodes+(size_t)i*v->block);
    if(!rc)rc=system_pages(v,table(v,m),m->tables,1);
    if(!rc)rc=sync_disk(v);
    if(!rc)rc=write_page(v,anchor(v,m->bank),m->sb,SUPER);
    if(!rc)rc=sync_disk(v);
    return rc;
}
/* Common V2 format selectors only. No selector is stored in a volume.
 * The existing default stays 4 KiB LE and 3 remains the MMI reader. */
static int format_impl(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if(h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(flags||!variant||variant==3||variant>9)return IFS_FS_UNSUPPORTED;
    unsigned length=0;
    if(label)while(length<=16&&label[length])++length;
    if(length>16)return IFS_FS_INVALID;
    if(mounts)return IFS_FS_BUSY;
    Volume volume={0},*v=&volume;
    copy(&v->host,h,h->structure_bytes<sizeof(*h)?h->structure_bytes:sizeof(*h));
    v->block=variant<=2?DEFAULT_BLOCK:512u<<((variant-4)/2);
    v->be=variant<=2?variant-1:variant%2;
    v->base=FIRST;
    v->variant=1+v->be;
    int rc=geometry(h,v->block,&v->blocks);if(rc)return rc;
    /* One inode per 32 blocks, rounded up to full table pages. */
    unsigned ipb=v->block/INODE;
    v->inodes=(uint32_t)(((uint64_t)v->blocks+32*ipb-1)/(32*ipb))*ipb;
    View *m=alloc(v,sizeof(*m)+buffers(v));if(!m)return IFS_FS_NO_MEMORY;
    zero(m,sizeof(*m)+buffers(v));bind_view(v,m,(uint8_t *)(m+1));
    rc=layout(v,m);if(rc)goto done;
    /* mkqnx6fs uses the same 16 bytes for a volume name or a UUID. */
    uint8_t *id=m->sb+32;
    put32(v,m->sb+24,LFN_CKSUM|(length?VOLUME_LABEL:0));
    if(length)copy(id,label,length);
    else{
        rc=ifs_fs_host_random_bytes_v2(h,id,16);if(rc)goto done;
        id[6]=(uint8_t)((id[6]&15u)|0x40u);
        id[8]=(uint8_t)((id[8]&63u)|0x80u);
    }
    uint32_t stamp=time_now(v);
    put32(v,m->sb+16,stamp);put32(v,m->sb+20,stamp);put16(v,m->sb+28,1);
    unsigned root=reserved(v,m);m->free=m->blocks-root-1;
    for(unsigned i=0;i<=root;i++)mark(m->bits,i,1);
    for(uint64_t i=m->blocks;i<(uint64_t)m->maps*8*v->block;i++)mark(m->bits,i,1);
    inode_record(v,m->nodes,1,stamp);
    put64(v,m->nodes,2*DIRENT);put32(v,m->nodes+36,root);
    name_record(v,m->dir,1,".",1);name_record(v,m->dir+DIRENT,1,"..",2);
    uint8_t invalid[SUPER];zero(invalid,SUPER);
    rc=write_page(v,BOOT,invalid,SUPER);
    if(!rc)rc=write_page(v,anchor(v,1),invalid,SUPER);
    if(!rc)rc=sync_disk(v);
    if(!rc)rc=write_page(v,position(v,root),m->dir,v->block);
    for(unsigned i=0;!rc&&i<2;i++){
        m->bank=1-i;rc=publish(v,m,i+1);
    }
    if(!rc)rc=discover(h,v);
    if(!rc){
        Pair *p=alloc(v,pair_bytes(v));
        if(!p)rc=IFS_FS_NO_MEMORY;
        else{rc=read_pair(v,p);if(!rc&&p->repair)rc=IFS_FS_CORRUPT;drop(v,p);}
    }
done:
    drop(v,m);return rc;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),.flags=IFS_FS_FORMAT_REQUIRE_CHECK|IFS_FS_FORMAT_ACCEPTS_LABEL,
        .format_variant=1,.probe_variant=1,.exact_block_bytes=DEFAULT_BLOCK,.layout=IFS_FS_LAYOUT_MULTI_EXTENT,
        .minimum_bytes=MIN_BYTES,.recommended_bytes=128u<<20,.maximum_bytes=MAX_BYTES};
    return IFS_FS_OK;
}
static int format_choice(uint32_t index,IfsFsFormatChoiceV2 *out)
{
    static const char names[][80]={
        "Power-Safe little-endian, 4096-byte blocks",
        "Power-Safe big-endian, 4096-byte blocks",
        "Power-Safe little-endian, 512-byte blocks",
        "Power-Safe big-endian, 512-byte blocks",
        "Power-Safe little-endian, 1024-byte blocks",
        "Power-Safe big-endian, 1024-byte blocks",
        "Power-Safe little-endian, 2048-byte blocks",
        "Power-Safe big-endian, 2048-byte blocks"
    };
    if(!out||out->structure_bytes<sizeof(*out))return IFS_FS_INVALID;
    if(index>=sizeof(names)/sizeof(names[0]))return IFS_FS_END;
    *out=(IfsFsFormatChoiceV2){.structure_bytes=sizeof(*out),
                               .profile={.structure_bytes=sizeof(out->profile)}};
    IfsFsFormatProfileV2 *p=&out->profile;
    int rc=profile(p);
    if(rc)return rc;
    /* 3 is reserved. The probe reports byte order, not block size. */
    static const uint32_t variants[]={1,2,4,5,6,7,8,9};
    static const uint32_t blocks[]={4096,512,1024,2048};
    uint32_t block=blocks[index/2];
    p->format_variant=variants[index];
    p->probe_variant=1u+(index&1u);
    p->exact_block_bytes=block;
    /* geometry() uses complete superblock areas. Keep the advertised
     * minimum and maximum representable on a whole-area volume. */
    p->minimum_bytes=OVERHEAD+((5u*block+AREA-1u)/AREA)*AREA;
    p->maximum_bytes=OVERHEAD+((uint64_t)UINT32_MAX*block/AREA)*AREA;
    out->alternate_probe_variant=p->probe_variant;
    copy(out->name,names[index],sizeof(out->name));
    return IFS_FS_OK;
}
static const IfsFsFormatChoicesOpsV2 format_ops={
    .base={
        .header={IFS_FS_GROUP_ABI_V2,sizeof(IfsFsFormatChoicesOpsV2),
                 IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
        .get_default=profile
    },
    .get_choice=format_choice
};
