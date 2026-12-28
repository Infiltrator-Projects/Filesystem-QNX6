/* SPDX-License-Identifier: GPL-3.0-or-later
 * Do not allocate from either committed tree. Fresh blocks can replace
 * payload or indirect nodes, but the old blocks become reusable only
 * after the serial and both tree roots have crossed a durable boundary.
 */
typedef struct {
    View next;
    unsigned low,high;
    const uint8_t *avoid;
    uint32_t *leaf;
    Pair disks;
} Edit;
static int load_edit(Volume *v,Edit **out)
{
    *out=NULL;
    size_t bytes=offsetof(Edit,disks)+pair_bytes(v)+buffers(v);
    Edit *e=alloc(v,bytes+(size_t)v->blocks*sizeof(uint32_t));if(!e)return IFS_FS_NO_MEMORY;
    e->leaf=(uint32_t *)((uint8_t *)e+bytes);
    int rc=read_pair(v,&e->disks);
    if(!rc&&e->disks.repair)rc=IFS_FS_BUSY;
    if(!rc&&v->serial==UINT64_MAX)rc=IFS_FS_NO_SPACE;
    if(rc){drop(v,e);return rc;}
    View *m=&e->next;
    *m=e->disks.live;
    bind_view(v,m,e->disks.prior+map_bytes(v));
    copy(m->bits,e->disks.live.bits,buffers(v));
    m->bank^=1;
    e->avoid=NULL;e->low=reserved(v,m);e->high=m->blocks;
    *out=e;return IFS_FS_OK;
}
static int writable(Volume *v)
{
    if(!v)return IFS_FS_INVALID;
    if(v->host.capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(v->plan||v->dirty)return IFS_FS_BUSY;
    return IFS_FS_OK;
}
static int path_name(const char *path,unsigned *n)
{
    if(!path||path[0]!='/')return IFS_FS_INVALID;
    unsigned len=0;while(len<=MAX_NAME&&path[1+len])++len;
    if(!plain_name(path+1,len))return IFS_FS_INVALID;
    *n=len;return IFS_FS_OK;
}
static int free_to_use(const Edit *e,unsigned b)
{
    return b<e->next.blocks&&!bit(e->disks.live.bits,b)&&
           !bit(e->disks.prior,b)&&!bit(e->next.bits,b);
}
static int take(Edit *e,int high,unsigned *result)
{
    while(e->low<e->high){
        unsigned b=high?--e->high:e->low++;
        if(free_to_use(e,b)&&(!e->avoid||!bit(e->avoid,b))){
            mark(e->next.bits,b,1);--e->next.free;*result=b;return IFS_FS_OK;
        }
    }
    return IFS_FS_NO_SPACE;
}
static void retire(View *m,unsigned b){mark(m->bits,b,0);++m->free;}
static int commit(Volume *v,Edit *e)
{
    View *m=&e->next;
    put32(v,m->sb+20,time_now(v));
    int rc=publish(v,m,v->serial+1);
    if(rc){v->dirty=1;return rc;}
    ++v->serial;v->free_blocks=m->free;
    root_tree(v,m->sb+72,&v->inode_table);
    root_tree(v,m->sb+232,&v->longfile);
    return IFS_FS_OK;
}
static int leaves(const Volume *,const uint8_t *,uint32_t *);
static int save_tree(Volume *,Edit *,uint8_t *,uint64_t);
/* Long names have one data block each in a distinct, zero-indexed
 * superblock tree. Reuse unchanged blocks and retire the old path only
 * in the next generation. The directory stores the index and checksum. */
static int save_names(Volume *v,Edit *e)
{
    View *m=&e->next;
    const View *old=&e->disks.live;
    unsigned count=0;
    int changed=0;
    for(unsigned i=1;i<m->items;i++){
        size_t off=((size_t)i+1)*DIRENT;
        uint8_t *d=m->dir+off;
        LongName *name=m->names+i;
        if(old->dir[off+4]==255&&(d[4]!=255||!name->page)){
            retire(m,old->names[i].page);changed=1;
        }
        if(d[4]!=255)continue;
        if(count>=m->blocks)return IFS_FS_NO_SPACE;
        if(!name->page){
            unsigned b;
            int rc=take(e,1,&b);if(rc)return rc;
            uint8_t page[MAX_BLOCK];zero(page,v->block);copy(page,name->text,sizeof(name->text));
            rc=write_page(v,position(v,b),page,v->block);if(rc)return rc;
            name->page=b;changed=1;
        }
        put32(v,d+8,count);
        e->leaf[count++]=name->page;
    }
    if(!changed)return 0;
    uint8_t node[INODE],*root=m->sb+232;
    zero(node,INODE);copy(node,root,8);copy(node+36,root+8,64);
    node[100]=root[72];
    int rc=save_tree(v,e,node,(uint64_t)count*v->block);if(rc)return rc;
    copy(root,node,8);copy(root+8,node+36,64);root[72]=node[100];
    return 0;
}
static int update_dir(Volume *v,Edit *e)
{
    View *m=&e->next;
    int names_rc=save_names(v,e);if(names_rc)return names_rc;
    size_t end=(size_t)m->items+1;
    while(end>2&&!m->dir[(end-1)*DIRENT+4])--end;
    unsigned old=pages(v,u64(m->nodes,v->be)),count=pages(v,end*DIRENT);
    if(count>v->blocks)return IFS_FS_NO_SPACE;
    int rc=leaves(v,m->nodes,e->leaf);if(rc)return rc;
    for(unsigned i=count;i<old;i++)retire(m,e->leaf[i]);
    for(unsigned i=0;i<count;i++){
        size_t at=(size_t)i*v->block;
        if(i<old&&same(m->dir+at,e->disks.live.dir+at,v->block))continue;
        unsigned b;rc=take(e,1,&b);if(rc)return rc;
        if(i<old)retire(m,e->leaf[i]);
        e->leaf[i]=b;
        rc=write_page(v,position(v,b),m->dir+at,v->block);if(rc)return rc;
    }
    put32(v,m->nodes+20,time_now(v));put32(v,m->nodes+28,time_now(v));
    rc=save_tree(v,e,m->nodes,end*DIRENT);
    return rc?rc:commit(v,e);
}
static int directory_change(void *p,const char *from,const char *to,uint32_t type)
{
    Volume *v=mounted(p);int rc=writable(v);if(rc)return rc;
    if(type!=IFS_FS_ENTRY_FILE)return IFS_FS_UNSUPPORTED;
    unsigned n,a=0;
    rc=path_name(to,&n);if(!rc&&from)rc=path_name(from,&a);
    if(rc)return rc;
    Edit *e;rc=load_edit(v,&e);if(rc)return rc;
    View *m=&e->next;
    int64_t old=from?find_name(v,m,from+1,a):0;
    if(old<0)rc=IFS_FS_NOT_FOUND;
    else if(find_name(v,m,to+1,n)>0)rc=IFS_FS_EXISTS;
    else if(!from&&m->files==m->items-1)rc=IFS_FS_NO_SPACE;
    else{
        unsigned i=from?(unsigned)old:1;
        if(!from){
            while(i<m->items&&m->nodes[((size_t)i)*INODE+101])++i;
            if(i==m->items){drop(v,e);return IFS_FS_NO_SPACE;}
            ++m->files;
        }
        uint8_t *inode=m->nodes+((size_t)i)*INODE;
        if(!from)inode_record(v,inode,0,time_now(v));
        else put32(v,inode+28,time_now(v));
        uint8_t *d=m->dir+((size_t)i+1)*DIRENT;
        if(n<=SHORT_NAME)name_record(v,d,i+1,to+1,n);
        else{
            LongName *name=m->names+i;
            zero(name,sizeof(*name));put16(v,name->text,n);copy(name->text+2,to+1,n);
            zero(d,DIRENT);put32(v,d,i+1);d[4]=255;
            put32(v,d+12,long_checksum(to+1,n));
        }
        rc=update_dir(v,e);
    }
    drop(v,e);return rc;
}
/* Use the same walk for collecting data pointers and retiring only
 * the old metadata. The live and preceding banks remain protected by take. */
static int visit(const Volume *v,const uint8_t *ptr,unsigned slots,unsigned level,
                 unsigned *left,uint32_t **out,View *retiring)
{
    for(unsigned j=0;j<slots&&*left;j++){
        unsigned b=u32(ptr+4*j,v->be);
        if(b>=v->blocks)return IFS_FS_CORRUPT;
        if(level){
            if(cancel(v))return IFS_FS_BUSY;
            uint8_t page[MAX_BLOCK];
            int rc=rd(v,position(v,b),page,v->block);if(rc)return rc;
            rc=visit(v,page,(v->block/4u),level-1,left,out,retiring);if(rc)return rc;
            if(retiring)retire(retiring,b);
        }else{
            if(out)*(*out)++=b;
            --*left;
        }
    }
    return 0;
}
static int leaves(const Volume *v,const uint8_t *node,uint32_t *out)
{
    unsigned left=pages(v,u64(node,v->be));
    if(left>v->blocks||node[100]!=depth_for(v,left))return IFS_FS_CORRUPT;
    int rc=visit(v,node+36,PTRS,node[100],&left,&out,NULL);
    return rc?rc:left?IFS_FS_CORRUPT:0;
}
static int store_branch(Volume *v,Edit *e,uint8_t *ptr,unsigned slots,unsigned level,
                        unsigned count,unsigned *cursor)
{
    for(unsigned j=0;j<slots;j++){
        unsigned b=NONE;
        if(*cursor<count){
            if(!level)b=e->leaf[(*cursor)++];
            else{
                uint8_t page[MAX_BLOCK];
                int rc=store_branch(v,e,page,(v->block/4u),level-1,count,cursor);if(rc)return rc;
                rc=take(e,1,&b);if(rc)return rc;
                rc=write_page(v,position(v,b),page,v->block);if(rc)return rc;
            }
        }
        put32(v,ptr+4*j,b);
    }
    return 0;
}
static int save_tree(Volume *v,Edit *e,uint8_t *node,uint64_t size)
{
    unsigned count=pages(v,size),old=pages(v,u64(node,v->be)),cursor=0;
    if(count>v->blocks||node[100]!=depth_for(v,old))return IFS_FS_CORRUPT;
    if(old>PTRS){
        int rc=visit(v,node+36,PTRS,node[100],&old,NULL,&e->next);
        if(rc||old)return rc?rc:IFS_FS_CORRUPT;
    }
    put64(v,node,size);node[100]=(uint8_t)depth_for(v,count);
    int rc=store_branch(v,e,node+36,PTRS,node[100],count,&cursor);
    return rc?rc:cursor!=count?IFS_FS_NO_SPACE:0;
}
/* dest is zero for a user write. A relocation retains file timestamps
 * and copies the complete file, including any partially filled tail. */
static int replace_data(Volume *v,Edit *e,unsigned index,uint64_t at,
                        const uint8_t *src,unsigned bytes,unsigned dest)
{
    View *m=&e->next;
    uint8_t *node=m->nodes+((size_t)index)*INODE;
    uint64_t old=u64(node,v->be),end=at+bytes,size=old>end?old:end;
    if(size>(uint64_t)v->blocks*v->block)return IFS_FS_NO_SPACE;
    int rc=leaves(v,node,e->leaf);if(rc)return rc;
    unsigned count=pages(v,size);
    uint8_t block[MAX_BLOCK];
    for(unsigned i=0;i<count;i++){
        uint64_t a=(uint64_t)i*v->block,z=a+v->block;
        if(!dest&&z<=old&&(z<=at||a>=end))continue;
        if(!dest&&size==old&&(z<=at||a>=end))continue;
        if(a<old){
            unsigned prior=e->leaf[i];
            rc=rd(v,position(v,prior),block,v->block);if(rc)return rc;
            if(old<z)zero(block+(old-a),(size_t)(z-old));
            retire(m,prior);
        }else zero(block,v->block);
        if(bytes&&a<end&&z>at){
            uint64_t begin=a>at?a:at,stop=z<end?z:end;
            copy(block+(begin-a),src+(begin-at),(size_t)(stop-begin));
        }
        unsigned b;
        if(dest){
            b=dest+i;if(!free_to_use(e,b))return IFS_FS_BUSY;
            mark(m->bits,b,1);--m->free;
        }else{rc=take(e,0,&b);if(rc)return rc;}
        rc=write_page(v,position(v,b),block,v->block);if(rc)return rc;
        e->leaf[i]=b;
    }
    if(!dest){put32(v,node+20,time_now(v));put32(v,node+28,time_now(v));}
    rc=save_tree(v,e,node,size);
    return rc?rc:commit(v,e);
}
static int write_impl(void *p,const char *path,uint64_t at,const void *src,uint32_t n)
{
    Volume *v=mounted(p);int rc=writable(v);if(rc)return rc;
    if((n&&!src)||at>v->host.volume_bytes||n>v->host.volume_bytes-at)return IFS_FS_INVALID;
    unsigned len;rc=path_name(path,&len);if(rc)return rc;
    Edit *e;rc=load_edit(v,&e);if(rc)return rc;
    int64_t i=find_name(v,&e->next,path+1,len);
    if(i<0)rc=IFS_FS_NOT_FOUND;
    else if(n)rc=replace_data(v,e,(unsigned)i,at,src,n,0);
    drop(v,e);return rc;
}
static int resize_impl(void *p,const char *path,uint64_t length,int remove)
{
    Volume *v=mounted(p);int rc=writable(v);if(rc)return rc;
    if(length>(uint64_t)v->blocks*v->block)return IFS_FS_NO_SPACE;
    unsigned n;rc=path_name(path,&n);if(rc)return rc;
    Edit *e;rc=load_edit(v,&e);if(rc)return rc;
    View *m=&e->next;
    int64_t index=find_name(v,m,path+1,n);
    if(index<0){drop(v,e);return IFS_FS_NOT_FOUND;}
    uint8_t *node=m->nodes+(size_t)index*INODE;
    uint64_t size=u64(node,v->be);
    if(length>size)rc=replace_data(v,e,(unsigned)index,length,NULL,0,0);
    else if(remove||length<size){
        rc=leaves(v,node,e->leaf);
        if(!rc){
            for(unsigned j=pages(v,length);j<pages(v,size);j++)retire(m,e->leaf[j]);
            rc=save_tree(v,e,node,length);
        }
        if(!rc&&remove){
            zero(node,INODE);zero(m->dir+(index+1)*DIRENT,DIRENT);--m->files;
            rc=update_dir(v,e);
        }else if(!rc){
            put32(v,node+20,time_now(v));put32(v,node+28,time_now(v));rc=commit(v,e);
        }
    }
    drop(v,e);return rc;
}
static int offline_mount(const IfsFsHostRuntimeV2 *h,void **out,IfsFsVolumeInfoV2 *o)
{
    if(!out||!o||o->structure_bytes<sizeof(*o))return IFS_FS_INVALID;
    *out=NULL;
    if(!ifs_fs_host_v2_valid(h))return IFS_FS_INVALID;
    int writer=!(h->capabilities&IFS_FS_HOST_READ_ONLY);
    for(Volume *it=mounts;it;it=it->next)
        if(writer||!(it->host.capabilities&IFS_FS_HOST_READ_ONLY))
            return IFS_FS_BUSY;
    if(!writer)return mount_impl(h,out,o);
    if(generation==UINTPTR_MAX)return IFS_FS_BUSY;
    Volume *v=h->allocate(h->context,sizeof(*v));if(!v)return IFS_FS_NO_MEMORY;
    int rc=discover(h,v);if(rc){h->release(h->context,v);return rc;}
    Pair *pair=alloc(v,pair_bytes(v));
    if(!pair){h->release(h->context,v);return IFS_FS_NO_MEMORY;}
    rc=read_pair(v,pair);
    if(!rc)v->dirty=pair->repair;
    drop(v,pair);
    if(rc){h->release(h->context,v);return rc;}
    v->next=mounts;mounts=v;
    v->token=++generation;*out=(void*)v->token;info(v,o);
    return IFS_FS_OK;
}
/* An interrupted publication can leave the inactive system half with
 * new allocation bits but old inode pointers. Rebuild only that invalid
 * secondary generation, using the complete, validated live snapshot.
 * Never promote an older root over an inconsistent active one. */
static int recover_impl(void *p,uint32_t flags,uint64_t *count)
{
    if(!count||flags)return IFS_FS_INVALID;
    *count=0;
    Volume *v=mounted(p);if(!v)return IFS_FS_INVALID;
    if(v->host.capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(v->plan)return IFS_FS_BUSY;
    Volume current;
    int rc=discover(&v->host,&current);if(rc)return rc;
    Pair *pair=alloc(v,pair_bytes(&current));if(!pair)return IFS_FS_NO_MEMORY;
    rc=read_pair(&current,pair);
    if(!rc&&pair->repair){
        pair->live.bank^=1;
        rc=publish(&current,&pair->live,current.serial-1);
        if(!rc)rc=read_pair(&current,pair);
        if(!rc&&pair->repair)rc=IFS_FS_CORRUPT;
        if(!rc)*count=1;
    }
    drop(v,pair);
    if(!rc){current.token=v->token;current.next=v->next;*v=current;}
    return rc;
}
static int sync_impl(void *p)
{
    Volume *v=mounted(p);if(!v)return IFS_FS_INVALID;
    if(v->host.capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    return v->dirty?IFS_FS_BUSY:sync_disk(v);
}
