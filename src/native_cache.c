/* SPDX-License-Identifier: MIT */
/* Beta native storage/ownership retained; no eviction or frees.
   Entry cutoff is conservative, not a proof of reset exclusion or residency. */
#include "native_cache.h"
#include "game_layout.h"
#include "lifetime.h"
#include "trace.h"
#include "combined.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>

enum { CAPACITY=1024, MARGIN=16, OWNERS=64, HISTORY=32 };
#define ORIGINAL_SIZE UINT64_C(0x3b48)
#define TAIL UINT64_C(0x3b50)
#define EXPANDED_SIZE UINT64_C(0xbb50)
typedef struct {
    uint64_t owner, serial, backing, capacity, peak, resets;
    uint64_t seen[16];
} Canvas;
typedef struct {
    uint64_t frame, owner, serial, generation, request, key, wrapper, view, descriptor, index, count;
    char name[65];
} Binding;
static const MtHost *host;
static MtMod *self;
static uint64_t base;
static atomic_flag guard=ATOMIC_FLAG_INIT;
static atomic_uint_fast64_t frame_now, losses, skips, attempts, enlarged, fallbacks, quarantined;
static atomic_bool disable_expansion, notice, incident_pending, detailed;
static Canvas canvases[OWNERS];
static Binding history[HISTORY];
static struct {uint64_t view;char name[65];} names[128];
static unsigned next_history;
static uint64_t serial;
static _Thread_local bool allocating;
static _Thread_local uint64_t pending_owner;
static _Thread_local bool pending_header;
static bool notified;

static bool lock(void) {
    if (!atomic_flag_test_and_set_explicit(&guard,memory_order_acquire)) return true;
    atomic_fetch_add(&losses,1); return false;
}
static void unlock(void) { atomic_flag_clear_explicit(&guard,memory_order_release); }
static bool rd(uint64_t a, void *p, size_t n) {
    return a && a<=UINT64_MAX-n && host->mem_read(a,p,n)==MT_OK;
}
static uint64_t ptr(uint64_t a) { uint64_t v=0; rd(a,&v,8); return v; }
static Canvas *find(uint64_t owner) {
    for(unsigned i=0;i<OWNERS;++i) if(canvases[i].owner==owner) return &canvases[i];
    return NULL;
}
static void issue(const char *reason,uint64_t owner,uint64_t a,uint64_t b) {
    char line[320];
    snprintf(line,sizeof line,"NativeCache incident frame=%"PRIuFAST64" reason=%s owner=%"PRIx64" a=%"PRIx64" b=%"PRIx64" beta=1 reset_exclusion_unverified=1",
             atomic_load(&frame_now),reason,owner,a,b);
    host->log(self,MT_LOG_WARN,line);
    atomic_store(&notice,true); atomic_store(&incident_pending,true);
}
/* Only exact factory requests are replaced. Reentrant guest call uses separate
   registers and the real native allocator, bypassing this hook through TLS. */
static int allocation(MtHookCtx *ctx,void *user) {
    (void)user;
    if(allocating || atomic_load(&disable_expansion) ||
       host->reg_get(ctx,30)!=base+G->nc_constructed_return || host->reg_get(ctx,1)!=3 ||
       host->reg_get(ctx,2)!=ORIGINAL_SIZE || host->reg_get(ctx,3)!=16) return MT_CONTINUE;
    uint32_t tag=0;
    if(!rd(host->reg_get(ctx,4),&tag,4)||tag!=0x35) return MT_CONTINUE;
    uint64_t callback=0;
    if(!rd(base+G->nc_callback,&callback,8)||callback) {
        atomic_fetch_add(&fallbacks,1); issue("unsupported-allocation-callback",0,callback,0);
        return MT_CONTINUE;
    }
    /* No second speculative allocation when the bounded owner ledger is full. */
    if(!lock()) return MT_CONTINUE;
    Canvas *slot=NULL;
    for(unsigned i=0;i<OWNERS;++i) if(!canvases[i].owner) {slot=&canvases[i];break;}
    unlock();
    if(!slot) {atomic_store(&disable_expansion,true);issue("owner-ledger-full",0,OWNERS,0);return MT_CONTINUE;}
    MtCall call={0};
    for(unsigned i=0;i<8;++i) call.x[i]=host->reg_get(ctx,(int)i);
    call.x[2]=EXPANDED_SIZE;
    atomic_fetch_add(&attempts,1);
    allocating=true;
    int result=host->call_guest(base+G->guest_alloc_call,&call);
    allocating=false;
    if(result!=MT_OK) {
        /* Outcome not assumed pre-dispatch: never publish/free this result.
           Disable further attempts, retain any unknown allocation, and run the
           original request. A possible bounded leak is preferable to a double
           free or handing unknown storage to the constructor. */
        atomic_fetch_add(&quarantined,1); atomic_fetch_add(&fallbacks,1);
        atomic_store(&disable_expansion,true);
        issue("allocation-call-error-outcome-unknown",0,(uint64_t)(int64_t)result,call.x[0]);
        return MT_CONTINUE;
    }
    if(!call.x[0]) {atomic_fetch_add(&fallbacks,1);issue("expanded-null-original-fallback",0,0,0);return MT_CONTINUE;}
    if(call.x[0]>UINT64_MAX-EXPANDED_SIZE || (call.x[0]&15)) {
        atomic_store(&disable_expansion,true);atomic_fetch_add(&quarantined,1);
        issue("unexpected-allocation-result-quarantined",call.x[0],0,0);return MT_CONTINUE;
    }
    if(pending_owner) {atomic_store(&disable_expansion,true);atomic_fetch_add(&quarantined,1);issue("nested-factory-allocation",call.x[0],pending_owner,0);return MT_CONTINUE;}
    /* Reserve a fail-closed ledger entry before exposing expanded storage. */
    bool reserved=false;
    if(lock()) {
        Canvas *c=find(call.x[0]);
        if(!c)for(unsigned i=0;i<OWNERS;++i)if(!canvases[i].owner){c=&canvases[i];break;}
        if(c){*c=(Canvas){.owner=call.x[0],.serial=++serial};reserved=true;}
        unlock();
    }
    if(!reserved){atomic_store(&disable_expansion,true);atomic_fetch_add(&quarantined,1);issue("allocation-ledger-refused-quarantined",call.x[0],0,0);return MT_CONTINUE;}
    if(host->reg_set(ctx,0,call.x[0])!=MT_OK) {
        native_cache_forget(call.x[0]);
        atomic_store(&disable_expansion,true);atomic_fetch_add(&quarantined,1);
        issue("allocation-return-write-refused-quarantined",call.x[0],0,0);return MT_CONTINUE;
    }
    pending_owner=call.x[0];pending_header=false;
    return MT_HANDLED; /* True function entry: native prologue never executed. */
}
static int header(MtHookCtx *ctx,void *user) {
    (void)user;
    uint64_t owner=pending_owner, member=host->reg_get(ctx,19);
    if(!owner || member!=owner+0x2ca8 || host->reg_get(ctx,0)!=owner+0x2cc0 || host->reg_get(ctx,8)!=100) return MT_CONTINUE;
    /* Byte-for-byte native wrapper sentinel initialization; all 1,024 slots
       prepared before publication. Native first-slot constructor is preserved. */
    unsigned char block[1024]={0};
    for(unsigned i=0;i<32;++i) {memset(block+i*32,0xff,4);memset(block+i*32+24,0xff,2);}
    for(unsigned i=0;i<32;++i) if(host->mem_write(owner+TAIL+i*sizeof block,block,sizeof block)!=MT_OK) {
        issue("tail-initialization-refused-embedded-retained",owner,i,0);return MT_CONTINUE;
    }
    /* Pointer first: if the capacity write is refused the tail has 100 valid
       slots. Never produce embedded storage with capacity 1,024. */
    if(host->reg_set(ctx,0,owner+TAIL)!=MT_OK) {issue("tail-pointer-write-refused-embedded-retained",owner,0,0);return MT_CONTINUE;}
    pending_header=true;
    if(host->reg_set(ctx,8,CAPACITY)!=MT_OK) issue("tail-capacity-write-refused-tail-100",owner,100,0);
    return MT_CONTINUE;
}
static int constructed(MtHookCtx *ctx,void *user) {
    (void)user;
    uint64_t owner=host->reg_get(ctx,19);
    bool expanded_allocation=pending_owner && owner==pending_owner;
    if(!owner) return MT_CONTINUE;
    uint64_t fields[3]={0};bool readable=rd(owner+0x2ca8,fields,sizeof fields);
    bool valid=readable && fields[1]==0 &&
       ((expanded_allocation && fields[0]==owner+TAIL && (fields[2]==CAPACITY||fields[2]==100)) ||
        (fields[0]==owner+0x2cc0 && fields[2]==100));
    if(lock()) {
        Canvas *c=find(owner);
        if(!c) for(unsigned i=0;i<OWNERS;++i) if(!canvases[i].owner) {c=&canvases[i];break;}
        if(c) {uint64_t identity=c->owner?c->serial:++serial;*c=(Canvas){.owner=owner,.serial=identity,.backing=fields[0],.capacity=valid?fields[2]:0};}
        else atomic_store(&disable_expansion,true);
        unlock();
    }
    char line[300];snprintf(line,sizeof line,"NativeCache constructed owner=%"PRIx64" backing=%"PRIx64" capacity=%"PRIu64" count=%"PRIu64" valid=%d tail_prepared=%d allocation_bytes=%"PRIu64,
        owner,fields[0],fields[2],fields[1],valid,pending_header,expanded_allocation?EXPANDED_SIZE:ORIGINAL_SIZE);
    host->log(self,valid?MT_LOG_INFO:MT_LOG_ERROR,line);
    if(valid&&fields[2]==CAPACITY)atomic_fetch_add(&enlarged,1);
    else {atomic_fetch_add(&fallbacks,1);if(!valid)issue("invalid-constructed-header",owner,fields[0],fields[2]);}
    if(expanded_allocation){pending_owner=0;pending_header=false;}
    return MT_CONTINUE;
}
static int consume(MtHookCtx *ctx,void *user) {
    (void)user;
    uint64_t owner=host->reg_get(ctx,0), request=host->reg_get(ctx,1);
    if(host->reg_get(ctx,30)!=base+G->nc_consume_return) return MT_CONTINUE;
    if(!lock()) {if(!atomic_fetch_add(&skips,1)){atomic_store(&notice,true);atomic_store(&incident_pending,true);}return MT_HANDLED;}
    Canvas *c=find(owner);
    if(!c) {unlock();combined_admit(owner,request,host->reg_get(ctx,MT_REG_SP),true);return MT_CONTINUE;}
    uint64_t fields[3]={0};bool readable=rd(owner+0x2ca8,fields,sizeof fields);
    /* A lost constructor observation must not become a permanent icon stop.
       Only a previously reserved allocation may complete this admission. */
    if(readable&&!c->capacity && fields[1]<=fields[2] &&
       ((fields[0]==owner+TAIL&&(fields[2]==CAPACITY||fields[2]==100)) ||
        (fields[0]==owner+0x2cc0&&fields[2]==100))) {
        c->backing=fields[0];c->capacity=fields[2];
    }
    bool valid=readable && c->capacity &&
        fields[0]==c->backing && fields[2]==c->capacity && fields[1]<=fields[2];
    if(valid&&fields[1]>c->peak)c->peak=fields[1];
    bool skip=!valid || fields[1]>=fields[2]-MARGIN;
    unlock();
    if(skip) {
        uint64_t n=atomic_fetch_add(&skips,1);
        if(n==0 || !(n&(n-1))) {
            issue(valid?"capacity-reserve-cutoff":"header-mismatch-cutoff",owner,fields[1],fields[2]);
            char line[240];snprintf(line,sizeof line,"NativeCache cutoff request=%"PRIx64" asset_key=%"PRIx64" binding_native_body_skipped=1 valid_hits_also_skipped=1",request,ptr(request+8));
            host->log(self,MT_LOG_WARN,line);
        }
        return MT_HANDLED; /* At entry, caller ignores x0. No guest frame exists. */
    }
    combined_admit(owner,request,host->reg_get(ctx,MT_REG_SP),true);
    return MT_CONTINUE;
}
void native_cache_reset(uint64_t owner,bool direct) {
    if(!lock())return;
    Canvas *c=find(owner);if(c){++c->resets;memset(c->seen,0,sizeof c->seen);memset(names,0,sizeof names);}
    unlock();(void)direct;
}
void native_cache_forget(uint64_t owner) {
    if(!lock())return;
    Canvas *c=find(owner);if(c)memset(c,0,sizeof *c);
    unlock();
}
void native_cache_bind(MtHookCtx *ctx) {
    uint64_t owner=host->reg_get(ctx,20),wrapper=host->reg_get(ctx,1);
    bool detail=atomic_load_explicit(&detailed,memory_order_relaxed);
    if(!lock())return;
    Canvas *c=find(owner);if(!c){unlock();return;}
    uint64_t count=ptr(owner+0x2cb0);
    uint64_t index=wrapper>=c->backing&&(wrapper-c->backing)%32==0?(wrapper-c->backing)/32:UINT64_MAX;
    bool invalid=index>=c->capacity||count>c->capacity;
    if(count>c->peak)c->peak=count;
    /* The default path retains backing validation and peak counters, without
       reading texture metadata/names or building a diagnostic history. */
    if(!detail){unlock();if(invalid)issue("bind-outside-recorded-backing",owner,wrapper,count);return;}
    uint64_t req=host->reg_get(ctx,19);
    Binding b={.frame=atomic_load(&frame_now),.owner=owner,.serial=c->serial,.generation=c->resets,
        .request=req,.wrapper=wrapper,.key=ptr(req+8),.view=ptr(wrapper+8),.count=count,.index=index};
    bool first=false;
    if(!invalid){uint64_t mask=UINT64_C(1)<<(index%64);first=!(c->seen[index/64]&mask);c->seen[index/64]|=mask;}
    b.descriptor=ptr(b.view+0x38);
    unsigned ni=(unsigned)((b.view>>4)%128);
    if(names[ni].view==b.view)memcpy(b.name,names[ni].name,sizeof b.name);
    else {
        uint64_t name=ptr(b.view+0x10);
        for(unsigned i=0;i<64&&name;++i){unsigned char ch=0;if(!rd(name+i,&ch,1)||!ch)break;b.name[i]=(ch>=32&&ch<127)?(char)ch:'?';}
        names[ni].view=b.view;memcpy(names[ni].name,b.name,sizeof b.name);
    }
    history[next_history++%HISTORY]=b;unlock();
    if(invalid)issue("bind-outside-recorded-backing",owner,wrapper,count);
    if(first||invalid){char line[460];snprintf(line,sizeof line,"NativeCache first-bind frame=%"PRIu64" owner=%"PRIx64" serial=%"PRIu64" reset=%"PRIu64" index=%"PRIu64" count=%"PRIu64" key=%"PRIx64" wrapper=%"PRIx64" view=%"PRIx64" descriptor=%"PRIx64" historical_name=%.64s",b.frame,b.owner,b.serial,b.generation,b.index,b.count,b.key,b.wrapper,b.view,b.descriptor,b.name);host->log(self,MT_LOG_INFO,line);}
}
void native_cache_dump(const char *reason) {
    Canvas cc[OWNERS];Binding hh[HISTORY];
    if(!lock())return;memcpy(cc,canvases,sizeof cc);memcpy(hh,history,sizeof hh);unlock();
    char line[540];snprintf(line,sizeof line,"NativeCache summary reason=%s attempts=%"PRIuFAST64" enlarged=%"PRIuFAST64" fallbacks=%"PRIuFAST64" quarantined=%"PRIuFAST64" skipped=%"PRIuFAST64" lost=%"PRIuFAST64" expansion_disabled=%d reserve=%d reset_exclusion_unverified=1 texture_residency_unverified=1",reason,atomic_load(&attempts),atomic_load(&enlarged),atomic_load(&fallbacks),atomic_load(&quarantined),atomic_load(&skips),atomic_load(&losses),atomic_load(&disable_expansion),MARGIN);
    host->log(self,MT_LOG_INFO,line);
    for(unsigned i=0;i<OWNERS;++i)if(cc[i].owner){Canvas *c=&cc[i];snprintf(line,sizeof line,"NativeCache owner=%"PRIx64" serial=%"PRIu64" backing=%"PRIx64" capacity=%"PRIu64" peak=%"PRIu64" resets=%"PRIu64" historical_record=1",c->owner,c->serial,c->backing,c->capacity,c->peak,c->resets);host->log(self,MT_LOG_INFO,line);}
    if(!strcmp(reason,"periodic"))return;
    for(unsigned i=0;i<HISTORY;++i)if(hh[i].owner){Binding *b=&hh[i];snprintf(line,sizeof line,"NativeCache history frame=%"PRIu64" owner=%"PRIx64" serial=%"PRIu64" reset=%"PRIu64" request=%"PRIx64" key=%"PRIx64" index=%"PRIu64" count=%"PRIu64" wrapper=%"PRIx64" view=%"PRIx64" descriptor=%"PRIx64" historical_name=%.64s",b->frame,b->owner,b->serial,b->generation,b->request,b->key,b->index,b->count,b->wrapper,b->view,b->descriptor,b->name);host->log(self,MT_LOG_INFO,line);}
}
void native_cache_frame(uint64_t frame) {
    atomic_store(&frame_now,frame);
    bool detail=host->config_bool(self,"extended_log")!=0;
    bool was=atomic_exchange_explicit(&detailed,detail,memory_order_relaxed);
    if(was!=detail&&lock()){memset(history,0,sizeof history);memset(names,0,sizeof names);next_history=0;for(unsigned i=0;i<OWNERS;++i)memset(canvases[i].seen,0,sizeof canvases[i].seen);unlock();}
    if(atomic_exchange(&notice,false)&&!notified){notified=true;if(MT_HOST_HAS(host,notify)&&host->notify)host->notify(self,"Minimap cache warning. Please send John the current game log before restarting.",12.0);}
    if(atomic_exchange(&incident_pending,false)){native_cache_dump("incident");lifetime_dump("native-cache-incident");trace_dump("native-cache-incident");}
    else if(frame%600==0&&detail)native_cache_dump("periodic");
}
int native_cache_init(const MtHost *h,MtMod *m,uint64_t b) {
    host=h;self=m;base=b;atomic_store(&detailed,host->config_bool(self,"extended_log")!=0);
    static const struct {const char *name;MtHookFn fn;} hooks[]={
        {"nc_allocate",allocation},{"nc_header",header},{"nc_constructed",constructed},{"nc_consume_entry",consume}};
    for(unsigned i=0;i<sizeof hooks/sizeof *hooks;++i){int r=host->hook(self,hooks[i].name,hooks[i].fn,NULL);if(r!=MT_OK)return r;}
    host->log(self,MT_LOG_INFO,"Minimap beta native cache: target=1024 reserve=16; native ownership retained; no mod closes; reset ordering and texture residency not proven. Unknown allocation-call results are quarantined, not freed.");
    return MT_OK;
}
