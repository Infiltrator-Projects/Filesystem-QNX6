/* SPDX-License-Identifier: GPL-3.0-or-later
 * Standard, little-endian Power-Safe layout. Both roots have an inode
 * table and bitmap in separate halves of the system area. File data,
 * directories and indirect pages are ordinary copy-on-write blocks.
 * Keep the general reader independent of the narrower update profile.
 */
#include <infiltratr/filesystem_block_map_v2.h>
enum { B=4096, FIRST=BOOT+AREA, ITEMS=B/INODE, FAN=B/4,
       MAP_BYTES=16*B, MIN_BYTES=16u<<20 };
typedef struct {
    uint32_t blocks,maps,bank,free,files;
    uint8_t sb[SUPER],bits[MAP_BYTES],nodes[B],dir[B];
} View;
typedef struct {
    View live;
    uint8_t prior[MAP_BYTES];
    int repair;
} Pair;
static void put16(uint8_t*p,uint32_t x){p[0]=(uint8_t)x;p[1]=(uint8_t)(x>>8);}
static void put32(uint8_t*p,uint32_t x){put16(p,x);put16(p+2,x>>16);}
static void put64(uint8_t*p,uint64_t x){put32(p,(uint32_t)x);put32(p+4,(uint32_t)(x>>32));}
static uint32_t time_now(const Volume *v)
{return v->host.realtime_ns?(uint32_t)(v->host.realtime_ns(v->host.context)/1000000000u):0;}
static unsigned pages(uint64_t size){return (unsigned)((size+B-1)/B);}
static uint64_t position(unsigned b){return FIRST+(uint64_t)b*B;}
static uint64_t anchor(const Volume *v,unsigned bank)
{return bank?v->host.volume_bytes-AREA:BOOT;}
static unsigned reserved(const View *m){return 2*(1+m->maps);}
static unsigned table(const View *m){return m->bank*(1+m->maps);}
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
    uint8_t check[B];
    int rc=ifs_fs_host_write_bytes_v2(&v->host,off,bytes,n);
    if(!rc)rc=rd(v,off,check,n);
    return rc?rc:same(check,bytes,n)?IFS_FS_OK:IFS_FS_IO_ERROR;
}
static int layout(const Volume *v,View *m)
{
    uint64_t size=v->host.volume_bytes;
    if(size<MIN_BYTES||size>(UINT64_C(2)<<30)||size%B||
       v->host.logical_sector_bytes>B)return IFS_FS_UNSUPPORTED;
    m->blocks=(unsigned)(size/B)-4;
    m->maps=(m->blocks+8*B-1)/(8*B);
    return IFS_FS_OK;
}
static void root_record(uint8_t *p,unsigned start,unsigned blocks,uint64_t bytes)
{
    zero(p,80);put64(p,bytes);
    for(unsigned i=0;i<PTRS;i++)put32(p+8+4*i,i<blocks?start+i:NONE);
}
static void header(View *m,uint64_t serial)
{
    uint8_t *p=m->sb;
    put32(p,MAGIC);put64(p+8,serial);
    put32(p+48,B);put32(p+52,ITEMS);put32(p+56,ITEMS-m->files-1);
    put32(p+60,m->blocks);put32(p+64,m->free);
    root_record(p+72,table(m),1,B);
    root_record(p+152,table(m)+1,m->maps,(m->blocks+7u)/8);
    root_record(p+232,0,0,0);root_record(p+312,0,0,0);
    put32(p+4,crc32(p+8,SUPER-8));
}
static int header_valid(const Volume *v,View *m,unsigned bank)
{
    int rc=layout(v,m);if(rc)return rc;
    uint8_t raw[SUPER];rc=rd(v,anchor(v,bank),raw,SUPER);if(rc)return rc;
    if(u32(raw,0)!=MAGIC||u32(raw+4,0)!=crc32(raw+8,SUPER-8))return IFS_FS_CORRUPT;
    if(u32(raw+56,0)>=ITEMS||u32(raw+64,0)>m->blocks)return IFS_FS_UNSUPPORTED;
    m->free=u32(raw+64,0);m->files=ITEMS-u32(raw+56,0)-1;m->bank=bank;
    zero(m->sb,SUPER);copy(m->sb+16,raw+16,8);copy(m->sb+32,raw+32,16);
    put16(m->sb+28,1);
    header(m,u64(raw+8,0));
    return same(m->sb,raw,SUPER)?IFS_FS_OK:IFS_FS_UNSUPPORTED;
}
static void inode_record(uint8_t *p,int dir,uint32_t stamp)
{
    zero(p,INODE);
    for(unsigned i=16;i<=28;i+=4)put32(p+i,stamp);
    put16(p+32,dir?0040755:0100644);p[101]=dir?1:3;
    for(unsigned i=0;i<PTRS;i++)put32(p+36+4*i,NONE);
}
static void name_record(uint8_t *p,unsigned id,const char *name,unsigned n)
{zero(p,DIRENT);put32(p,id);p[4]=(uint8_t)n;copy(p+5,name,n);}
static int plain_name(const char *s,unsigned n)
{
    if(!n||n>SHORT_NAME||(n==1&&s[0]=='.')||(n==2&&same(s,"..",2)))return 0;
    for(unsigned i=0;i<n;i++)if((uint8_t)s[i]<32||s[i]=='/'||s[i]=='\\')return 0;
    return 1;
}
static int find_name(const View *m,const char *s,unsigned n)
{
    for(unsigned i=1;i<ITEMS;i++){
        const uint8_t *e=m->dir+(i+1)*DIRENT;
        if(n==e[4]&&same(e+5,s,n))return (int)i;
    }
    return -1;
}
static int own(const View *m,uint8_t *seen,unsigned b,unsigned *total)
{
    if(b>=m->blocks||bit(seen,b))return IFS_FS_CORRUPT;
    mark(seen,b,1);(*total)++;
    return IFS_FS_OK;
}
/* A 4 KiB pointer page addresses 1,024 children. Two indirections
 * reach every block in a volume covered by the Power-Safe bitmap. */
static unsigned depth_for(unsigned n){return n>PTRS*FAN?2u:n>PTRS?1u:0u;}
static int inspect_tree(const Volume *v,View *m,uint8_t *seen,unsigned *used,
                        const uint8_t *ptr,unsigned slots,unsigned level,unsigned *left)
{
    for(unsigned j=0;j<slots;j++){
        unsigned b=u32(ptr+4*j,0);
        if(!*left){if(b!=NONE)return IFS_FS_CORRUPT;continue;}
        if(own(m,seen,b,used))return IFS_FS_CORRUPT;
        if(!level){--*left;continue;}
        if(cancel(v))return IFS_FS_BUSY;
        uint8_t page[B];
        int rc=rd(v,position(b),page,B);if(rc)return rc;
        rc=inspect_tree(v,m,seen,used,page,FAN,level-1,left);if(rc)return rc;
    }
    return 0;
}
/* Reconstruct ownership independently of the allocation bits. Every
 * used pointer is visited once, including each indirect page itself. */
static int inspect(const Volume *v,View *m,uint8_t *seen)
{
    int rc=rd(v,position(table(m)),m->nodes,B);if(rc)return rc;
    rc=rd(v,position(table(m)+1),m->bits,m->maps*B);if(rc)return rc;
    zero(seen,m->maps*B);
    unsigned used=reserved(m);
    for(unsigned b=0;b<used;b++)mark(seen,b,1);
    for(unsigned b=m->blocks;b<m->maps*8*B;b++)mark(seen,b,1);
    uint8_t blank[B];zero(blank,B);
    unsigned objects=0;
    for(unsigned i=0;i<ITEMS;i++){
        const uint8_t *p=m->nodes+i*INODE;
        if(i&&same(p,blank,INODE))continue;
        ++objects;
        uint64_t size=u64(p,0);
        if(size>(uint64_t)m->blocks*B||(!i&&(size<2*DIRENT||size>(ITEMS+1)*DIRENT||size%DIRENT))||
           u16(p+32,0)!=(i?0100644u:0040755u)||p[101]!=(i?3:1)||
           u16(p+34,0)||!same(p+102,blank,26))return IFS_FS_CORRUPT;
        unsigned left=pages(size),level=depth_for(left);
        if(p[100]!=level)return IFS_FS_CORRUPT;
        rc=inspect_tree(v,m,seen,&used,p+36,PTRS,level,&left);
        if(rc||left)return rc?rc:IFS_FS_CORRUPT;
    }
    if(objects!=m->files+1||m->free!=m->blocks-used||
       !same(seen,m->bits,m->maps*B))return IFS_FS_CORRUPT;
    rc=rd(v,position(u32(m->nodes+36,0)),m->dir,B);if(rc)return rc;
    name_record(blank,1,".",1);name_record(blank+DIRENT,1,"..",2);
    unsigned used_dir=2*DIRENT;
    for(unsigned i=1;i<ITEMS;i++){
        if(!m->nodes[i*INODE+101])continue;
        unsigned offset=(i+1)*DIRENT;
        const uint8_t *e=m->dir+offset;const char *name=(const char *)e+5;
        if(!plain_name(name,e[4])||find_name(m,name,e[4])!=(int)i)return IFS_FS_CORRUPT;
        used_dir=offset+DIRENT;
        name_record(blank+offset,i+1,name,e[4]);
    }
    return used_dir==u64(m->nodes,0)&&same(m->dir,blank,B)?IFS_FS_OK:IFS_FS_CORRUPT;
}
static int read_pair(const Volume *v,Pair *p)
{
    if(v->variant!=1||v->base!=FIRST||v->block!=B||v->inodes!=ITEMS)
        return IFS_FS_UNSUPPORTED;
    View *a=&p->live,*b=alloc(v,sizeof(*b));if(!b)return IFS_FS_NO_MEMORY;
    int rc=header_valid(v,a,0);if(!rc)rc=header_valid(v,b,1);
    if(!rc){
        uint64_t x=u64(a->sb+8,0),y=u64(b->sb+8,0);
        if(!same(a->sb+32,b->sb+32,16)||!same(a->sb+16,b->sb+16,4)||
           (x>y?x-y:y-x)!=1||v->serial!=(x>y?x:y))rc=IFS_FS_CORRUPT;
        else if(y>x){
            copy(a,b,sizeof(*a));rc=header_valid(v,b,0);
        }
    }
    if(!rc)rc=inspect(v,a,p->prior);
    if(!rc){
        rc=inspect(v,b,p->prior);
        p->repair=rc==IFS_FS_CORRUPT;
        if(p->repair)rc=IFS_FS_OK;
    }
    drop(v,b);return rc;
}
static int publish(const Volume *v,View *m,uint64_t serial)
{
    header(m,serial);
    int rc=sync_disk(v);
    for(unsigned i=0;!rc&&i<m->maps;i++)
        rc=write_page(v,position(table(m)+1+i),m->bits+B*i,B);
    if(!rc)rc=sync_disk(v);
    if(!rc)rc=write_page(v,position(table(m)),m->nodes,B);
    if(!rc)rc=sync_disk(v);
    if(!rc)rc=write_page(v,anchor(v,m->bank),m->sb,SUPER);
    if(!rc)rc=sync_disk(v);
    return rc;
}
static int format_impl(const IfsFsHostRuntimeV2 *h,uint32_t variant,const char *label,uint32_t flags)
{
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    if(h->capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(flags||variant!=1||(label&&*label))return IFS_FS_UNSUPPORTED;
    for(unsigned i=0;i<SLOTS;i++)if(slots[i].token)return IFS_FS_BUSY;
    Volume v={0};
    copy(&v.host,h,h->structure_bytes<sizeof(*h)?h->structure_bytes:sizeof(*h));
    View *m=alloc(&v,sizeof(*m));if(!m)return IFS_FS_NO_MEMORY;
    zero(m,sizeof(*m));int rc=layout(&v,m);if(rc)goto done;
    rc=ifs_fs_host_random_bytes_v2(h,m->sb+32,16);if(rc)goto done;
    uint32_t stamp=time_now(&v);
    put32(m->sb+16,stamp);put32(m->sb+20,stamp);put16(m->sb+28,1);
    unsigned root=reserved(m);m->free=m->blocks-root-1;
    for(unsigned i=0;i<=root;i++)mark(m->bits,i,1);
    for(unsigned i=m->blocks;i<m->maps*8*B;i++)mark(m->bits,i,1);
    inode_record(m->nodes,1,stamp);
    put64(m->nodes,2*DIRENT);put32(m->nodes+36,root);
    name_record(m->dir,1,".",1);name_record(m->dir+DIRENT,1,"..",2);
    uint8_t invalid[SUPER];zero(invalid,SUPER);
    rc=write_page(&v,BOOT,invalid,SUPER);
    if(!rc)rc=write_page(&v,anchor(&v,1),invalid,SUPER);
    if(!rc)rc=sync_disk(&v);
    if(!rc)rc=write_page(&v,position(root),m->dir,B);
    for(unsigned i=0;!rc&&i<2;i++){
        m->bank=1-i;rc=publish(&v,m,i+1);
    }
    if(!rc)rc=discover(h,&v);
    if(!rc){
        Pair *p=alloc(&v,sizeof(*p));
        if(!p)rc=IFS_FS_NO_MEMORY;
        else{rc=read_pair(&v,p);if(!rc&&p->repair)rc=IFS_FS_CORRUPT;drop(&v,p);}
    }
done:
    drop(&v,m);return rc;
}
static int profile(IfsFsFormatProfileV2 *p)
{
    if(!p||p->structure_bytes<sizeof(*p))return IFS_FS_INVALID;
    *p=(IfsFsFormatProfileV2){.structure_bytes=sizeof(*p),.flags=IFS_FS_FORMAT_REQUIRE_CHECK,
        .format_variant=1,.probe_variant=1,.exact_block_bytes=B,.layout=IFS_FS_LAYOUT_MULTI_EXTENT,
        .minimum_bytes=MIN_BYTES,.recommended_bytes=128u<<20,.maximum_bytes=UINT64_C(2)<<30};
    return IFS_FS_OK;
}
static const IfsFsFormatProfileOpsV2 format_ops={
    .header={2,sizeof(format_ops),IFS_FS_GROUP_FORMAT_PROFILE,0,IFS_FS_FORMAT_PROFILE_DEFAULT},
    .get_default=profile};
