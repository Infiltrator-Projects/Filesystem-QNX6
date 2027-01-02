/* SPDX-License-Identifier: GPL-3.0-or-later
 * A plan is owned by exactly one session. Pin all target and growth
 * ranges so a later indirect page cannot occupy an earlier file's gap.
 */
typedef struct {
    unsigned file,start,count,gap,move;
    uint64_t size;
} Move;
typedef struct {
    uintptr_t token;
    unsigned count,done;
    uint8_t *avoid;
    Move items[];
} Plan;
static uintptr_t next_token;
static int plan_one(Volume *v,Edit *e,Plan *p,unsigned i,unsigned policy)
{
    View *m=&e->next;
    const uint8_t *node=m->nodes+(size_t)i*INODE;
    uint64_t size=u64(node,v->be);
    if(!size)return IFS_FS_OK;
    int rc=leaves(v,node,e->leaf);if(rc)return rc;
    unsigned n=pages(v,size),gap=policy?n/10+(n%10!=0):0;
    if(gap>m->blocks-n)return IFS_FS_NO_SPACE;
    unsigned start=e->leaf[0];
    int move=n+gap>m->blocks-start;
    for(unsigned j=0;!move&&j<n;j++)if(e->leaf[j]!=start+j)move=1;
    for(unsigned j=0;!move&&j<gap;j++)if(!free_to_use(e,start+n+j))move=1;
    if(move){
        start=0;
        for(unsigned b=reserved(v,m),run=0;b<m->blocks;b++){
            if(!(b%1024)&&cancel(v))return IFS_FS_BUSY;
            if(!free_to_use(e,b))run=0;
            else if(++run==n+gap){start=b+1-run;break;}
        }
        if(!start)return IFS_FS_NO_SPACE;
    }
    for(unsigned j=0;j<n+gap;j++){
        mark(m->bits,start+j,1);
        mark(p->avoid,start+j,1);
    }
    p->items[p->count++]=(Move){i,start,n,gap,(unsigned)move,size};
    return IFS_FS_OK;
}
static int plan_impl(void *handle,const char *path,uint32_t policy,void **out)
{
    if(!out)return IFS_FS_INVALID;
    *out=NULL;
    if(!path||path[0]!='/'||(policy&&policy!=10))return IFS_FS_INVALID;
    /* Analysis computes a plan without writing. Execution requires
     * a new plan on an exclusive writer mount. */
    Volume *v=mounted(handle);if(!v)return IFS_FS_INVALID;
    if(v->plan||v->dirty)return IFS_FS_BUSY;
    int rc=0;
    if(next_token==UINTPTR_MAX)return IFS_FS_BUSY;
    Edit *e;rc=load_edit(v,&e);if(rc)return rc;
    size_t bytes=sizeof(Plan)+(size_t)e->next.files*sizeof(Move)+map_bytes(v);
    Plan *p=alloc(v,bytes);
    if(!p){drop(v,e);return IFS_FS_NO_MEMORY;}
    zero(p,bytes);
    p->avoid=(uint8_t *)(p->items+e->next.files);
    if(path[1]){
        unsigned n;rc=path_name(path,&n);
        if(!rc){
            int64_t i=find_name(v,&e->next,path+1,n);
            rc=i<0?IFS_FS_NOT_FOUND:plan_one(v,e,p,(unsigned)i,policy);
        }
    }else for(unsigned i=1;!rc&&i<v->inodes;i++)rc=plan_one(v,e,p,i,policy);
    if(rc)drop(v,p);
    else{p->token=++next_token;*out=(void *)p->token;v->plan=p;}
    drop(v,e);return rc;
}
static int run_plan(void *handle,void *token,uint64_t *moved)
{
    Volume *v=mounted(handle);if(!v||!v->plan)return IFS_FS_INVALID;
    Plan *p=v->plan;
    if(p->token!=(uintptr_t)token)return IFS_FS_INVALID;
    if(v->host.capabilities&IFS_FS_HOST_READ_ONLY)return IFS_FS_ACCESS;
    if(v->dirty||(!moved&&p->done!=p->count))return IFS_FS_BUSY;
    for(unsigned j=0;j<p->count;j++){
        Move x=p->items[j];Edit *e=NULL;
        int rc=load_edit(v,&e);if(rc)return rc;
        uint8_t *node=e->next.nodes+(size_t)x.file*INODE;
        if(x.file>=v->inodes||u64(node,v->be)!=x.size)rc=IFS_FS_BUSY;
        if(!rc&&moved&&j==p->done&&x.move){
            e->avoid=p->avoid;
            rc=replace_data(v,e,x.file,0,NULL,0,x.start);
            if(!rc)*moved+=x.size;
        }
        if(!rc)rc=leaves(v,node,e->leaf);
        for(unsigned k=0;!rc&&k<x.count;k++)
            if(e->leaf[k]!=x.start+k)rc=IFS_FS_CORRUPT;
        for(unsigned k=0;!rc&&k<x.gap;k++)
            if(bit(e->next.bits,x.start+x.count+k))rc=IFS_FS_CORRUPT;
        drop(v,e);
        if(rc)return rc;
        if(moved&&j==p->done)p->done++;
    }
    return IFS_FS_OK;
}
static int execute_impl(void *handle,void *token,uint64_t *moved)
{
    if(!moved)return IFS_FS_INVALID;
    *moved=0;return run_plan(handle,token,moved);
}
static void file_release(void *handle,void *token)
{
    if(!enter())return;
    Volume *v=mounted(handle);
    Plan *p=v?v->plan:NULL;
    if(p&&p->token==(uintptr_t)token){v->plan=NULL;drop(v,p);}
    (void)leave(0);
}
