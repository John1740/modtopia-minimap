/* SPDX-License-Identifier: MIT */
/* Optional read-only tracing. No guest calls/writes and no rejection of draws.
   Address matches are evidence of shared values, not proof of ownership. */
#include "trace.h"
#include "game_layout.h"
#include "lifetime.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint64_t frame,owner,description,destination,caller,words[14]; unsigned readable;
} Queue;
typedef struct {
    uint64_t frame,resource,head,widget,caller,stack,species,icon,handle,asset,variant,fallback;
    unsigned readable,actor_valid;
} Resource;
typedef struct {
    uint64_t frame,stack,batch,index,record,token,resolved,result,words[12];unsigned readable;
} Lookup;
static const MtHost *host;static MtMod *self;static uint64_t base;
static atomic_uint_fast64_t frame_now,dropped;
static atomic_bool enabled,pending;
static atomic_flag guard=ATOMIC_FLAG_INIT;
static Queue queues[32];static Resource resources[32];
static unsigned qnext,rnext;static uint64_t incidents,last_warning;static bool notified;
static _Thread_local Resource current;
static _Thread_local Lookup lookup;
static bool read_at(uint64_t a,void *v,size_t n) {
    return a && n<=UINT64_MAX-a && host->mem_read(a,v,n)==MT_OK;
}
static bool lock(void) {
    if(!atomic_flag_test_and_set_explicit(&guard,memory_order_acquire))return true;
    atomic_fetch_add(&dropped,1);return false;
}
static void unlock(void){atomic_flag_clear_explicit(&guard,memory_order_release);}
static void log_resource(const Resource *r) {
    char s[650];snprintf(s,sizeof s,"MarkerTrace resource frame=%llu ptr=%llx readable=%u head=%llx actor_valid=%u handle=%llx internal_id=%llu icon=%llu widget_arg=%llx caller=%llx helper_stack=%llx asset=%llu variant=%llu fallback=%llu",
      (unsigned long long)r->frame,(unsigned long long)r->resource,r->readable,(unsigned long long)r->head,r->actor_valid,(unsigned long long)r->handle,(unsigned long long)r->species,(unsigned long long)r->icon,(unsigned long long)r->widget,(unsigned long long)r->caller,(unsigned long long)r->stack,(unsigned long long)r->asset,(unsigned long long)r->variant,(unsigned long long)r->fallback);
    host->log(self,MT_LOG_INFO,s);
}
void trace_init(const MtHost *h,MtMod *m,uint64_t b) {
    host=h;self=m;base=b;qnext=rnext=0;incidents=0;last_warning=UINT64_MAX;notified=false;
    memset(queues,0,sizeof queues);memset(resources,0,sizeof resources);
    memset(&current,0,sizeof current);memset(&lookup,0,sizeof lookup);
    atomic_store(&frame_now,0);atomic_store(&enabled,false);atomic_store(&pending,false);atomic_store(&dropped,0);atomic_flag_clear(&guard);
}
void trace_frame(uint64_t frame) {
    atomic_store(&frame_now,frame);atomic_store(&enabled,host->config_bool(self,"extended_log")!=0);
    if(atomic_exchange(&pending,false)&&!notified) {
        notified=true;
        if(MT_HOST_HAS(host,notify)&&host->notify)
            host->notify(self,"Minimap diagnostics detected an invalid UI texture. Please send John the current game log before restarting.",12.0);
    }
}
void trace_queue(uint64_t owner,uint64_t description,uint64_t data,uint64_t count,uint64_t caller) {
    if(caller<base+G->map_call_begin||caller>=base+G->map_call_end||count>=4096||!data||data>UINT64_MAX-count*0x70)return;
    lifetime_queue(owner,data+count*0x70,description);
    if(!atomic_load(&enabled))return;
    Queue q={.frame=atomic_load(&frame_now),.owner=owner,.description=description,.destination=data+count*0x70,.caller=caller};
    q.readable=read_at(description,q.words,sizeof q.words);
    if(!lock())return;
    /* Keep latest state per destination where possible, bounded even if queues change. */
    unsigned slot=32;
    for(unsigned i=0;i<32;++i)if(queues[i].destination==q.destination){slot=i;break;}
    if(slot==32)slot=qnext++%32;
    queues[slot]=q;unlock();
}
void trace_dump(const char *reason) {
    lifetime_dump(reason);
    Queue qs[32];Resource rs[32];uint64_t total;
    if(!lock())return;
    memcpy(qs,queues,sizeof qs);memcpy(rs,resources,sizeof rs);total=incidents;unlock();
    char s[900];snprintf(s,sizeof s,"MarkerTrace dump reason=%s frame=%llu incidents=%llu dropped=%llu; bounded recent samples, address matches do not prove ownership",
      reason,(unsigned long long)atomic_load(&frame_now),(unsigned long long)total,(unsigned long long)atomic_load(&dropped));host->log(self,MT_LOG_INFO,s);
    for(unsigned i=0;i<32;++i)if(rs[i].stack)log_resource(&rs[i]);
    for(unsigned i=0;i<32;++i)if(qs[i].description){Queue *q=&qs[i];
        int n=snprintf(s,sizeof s,"MarkerTrace queue frame=%llu owner=%llx desc=%llx dst=%llx caller=%llx readable=%u words=",
          (unsigned long long)q->frame,(unsigned long long)q->owner,(unsigned long long)q->description,(unsigned long long)q->destination,(unsigned long long)q->caller,q->readable);
        for(unsigned j=0;j<14;++j)n+=snprintf(s+n,sizeof s-(size_t)n,"%s%llx",j?",":"",(unsigned long long)q->words[j]);
        host->log(self,MT_LOG_INFO,s);
    }
}
int trace_hook(MtHookCtx *ctx,void *user) {
    if(!atomic_load(&enabled))return MT_CONTINUE;
    unsigned kind=(unsigned)(uintptr_t)user;uint64_t f=atomic_load(&frame_now),sp=host->reg_get(ctx,MT_REG_SP);
    if(kind==2){
        memset(&current,0,sizeof current);current.frame=f;current.stack=sp;current.widget=host->reg_get(ctx,0);current.caller=host->reg_get(ctx,30);current.icon=host->reg_get(ctx,4);
        /* These two verified callers pass through the actor-list routine.
           Other helper callers remain unclassified, not guessed Pokemon. */
        if(current.caller==base+G->levels_return_a||current.caller==base+G->trace_helper_b){
            uint16_t handle=0;current.actor_valid=read_at(sp+0xc,&handle,2);current.handle=handle;current.species=host->reg_get(ctx,19);
        }
    }else if(kind==0){
        Resource r={.frame=f,.stack=sp,.resource=host->reg_get(ctx,0),.asset=host->reg_get(ctx,20),.variant=host->reg_get(ctx,21)};
        if(current.stack>=0xe0&&current.stack-0xe0==sp&&current.frame==f){r=current;r.resource=host->reg_get(ctx,0);r.asset=host->reg_get(ctx,20);r.variant=host->reg_get(ctx,21);}
        uint8_t fallback=0;read_at(sp+0x10,&fallback,1);r.fallback=fallback;r.readable=read_at(r.resource,&r.head,8);
        if(!lock())return MT_CONTINUE;
        resources[rnext++%32]=r;unlock();
    }else if(kind==3){
        lifetime_lookup(ctx);
        memset(&lookup,0,sizeof lookup);lookup.frame=f;lookup.stack=sp;lookup.batch=host->reg_get(ctx,21);lookup.index=host->reg_get(ctx,27);lookup.result=host->reg_get(ctx,0);
        uint64_t data=host->reg_get(ctx,20),off=host->reg_get(ctx,26);
        if(data<=UINT64_MAX-off){lookup.record=data+off;lookup.readable=read_at(lookup.record,lookup.words,sizeof lookup.words);}
        read_at(sp+0x48,&lookup.token,8);read_at(sp+0x40,&lookup.resolved,8);
    }else if(kind==1){
        uint64_t ptr=host->reg_get(ctx,24),head=0;unsigned char descriptor[0x48];
        if(read_at(ptr,descriptor,sizeof descriptor))return MT_CONTINUE;
        read_at(ptr,&head,8);
        if(!lock())return MT_CONTINUE;
        ++incidents;bool emit=last_warning==UINT64_MAX||f-last_warning>=120;if(emit)last_warning=f;unlock();
        atomic_store(&pending,true);if(!emit)return MT_CONTINUE;
        uint64_t batch=host->reg_get(ctx,21),index=host->reg_get(ctx,27),record=host->reg_get(ctx,22);uint64_t words[12]={0};unsigned readable=read_at(record,words,sizeof words);
        bool matched=lookup.frame==f&&lookup.stack==sp&&lookup.batch==batch&&lookup.index==index;
        char s[900];int n=snprintf(s,sizeof s,"MarkerTrace invalid-ui frame=%llu ptr=%llx head=%llx batch=%llx index=%llu record=%llx readable=%u lookup_matched=%d token=%llx resolved=%llx result=%llx words=",
          (unsigned long long)f,(unsigned long long)ptr,(unsigned long long)head,(unsigned long long)batch,(unsigned long long)index,(unsigned long long)record,readable,matched,
          (unsigned long long)(matched?lookup.token:0),(unsigned long long)(matched?lookup.resolved:0),(unsigned long long)(matched?lookup.result:0));
        for(unsigned j=0;j<12;++j)n+=snprintf(s+n,sizeof s-(size_t)n,"%s%llx",j?",":"",(unsigned long long)words[j]);host->log(self,MT_LOG_WARN,s);
        if(matched) {
            uint64_t raw[8]={0};unsigned ok=read_at(lookup.token,raw,sizeof raw);
            n=snprintf(s,sizeof s,"MarkerTrace lookup-token ptr=%llx readable=%u words=",(unsigned long long)lookup.token,ok);
            for(unsigned j=0;j<8;++j)n+=snprintf(s+n,sizeof s-(size_t)n,"%s%llx",j?",":"",(unsigned long long)raw[j]);
            host->log(self,MT_LOG_WARN,s);
        }
        trace_dump("invalid-ui-before-native-resumes");
    }
    return MT_CONTINUE;
}
