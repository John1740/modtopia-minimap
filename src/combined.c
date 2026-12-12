/* SPDX-License-Identifier: MIT */
/* Bounded observational experiment: no guest writes/calls, waits or rejection.
   A stored pointer is not ownership. Unobserved transitions remain unknown. */
#include "combined.h"
#include "game_layout.h"
#include "platform.h"
#include "trace.h"
#include "native_cache.h"
#include "support.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <pthread.h>
#include <time.h>
#endif
#define U(x) ((unsigned long long)(x))
enum { NOWNER=64, NSLOT=4096, NVIEW=4096, NCANDIDATE=512, NCMD=32768, NPACKET=4096,
       NNODE=8192, NBUNDLE=128, NHISTORY=512, NBATCH=16, NSCAN=1024 };
typedef struct {
    uint64_t owner,birth,registration,reset,backing,capacity;
    uint64_t consume,request,thread,stack,group,loss_at_birth,wrapper;
    unsigned phase;
    bool alive,reset_known,admitted;
} Owner;
typedef struct {uint64_t address,epoch,publication,retire,teardown,returned;bool created,tracked,associated,publication_interval;uint64_t descriptor,backing,loss_at_create,last_owner,last_request,last_key;char name[65];} View;
typedef struct {uint64_t address,birth,write,owner,view,type,loss_at_write;} Slot;
typedef struct {
    uint64_t owner,birth,registration,reset,consume,group,request,key;
    uint64_t wrapper,slot_write,view,view_epoch,view_publication,descriptor,bind_descriptor,teardown_at_bind,coverage,loss_at_bind;
    unsigned origin;bool reset_known,view_known,view_creation_observed,view_publication_interval,bind_descriptor_observed;
} Identity;
typedef struct {
    uint64_t address,id,parent,root,backend,source_epoch,packet,packet_id;
    uint64_t header[2],bytes[12]; Identity expected;
    bool copied,confirmed,geometry;
} Command;
typedef struct {uint64_t address,id,data,count,route,batch,stage;bool complete;} Packet;
typedef struct {uint64_t address,id,bundle,generation,packet,packet_id;} Node;
typedef struct {uint64_t address,generation,writer,manager;} Bundle;
typedef struct {uint64_t id,bundle,manager,stages,count,q,qsize,a,asize,fp,sp,thread;bool active;} Batch;
typedef struct {uint64_t seq,frame,thread,a,b,c,d;unsigned kind;} Event;
typedef struct {uint64_t count[6],last_view[6];} LifecycleMisses;
typedef struct {
    LifecycleMisses lifecycle_misses;
    bool present,printed;unsigned area,stage;const char *reason;
    uint64_t event,frame,thread,command,copy,packet,packet_id,node,list_generation,lease;
    uint64_t actual_view,actual_descriptor,actual_slot,actual_epoch,actual_publication,dead,loss;
    Identity expected;char name[65];bool observation_chain_complete;unsigned consume_phase;
} Incident;
static const MtHost *host;static MtMod *self;static uint64_t base;
static atomic_flag guard=ATOMIC_FLAG_INIT;
static atomic_uint_fast64_t frame_now,loss;
/* Independent atomic telemetry: losing the recorder lock must not lose the
   fact that a lifecycle observation was dropped. No retry or guest mutation. */
static atomic_uint_fast64_t view_lock_misses[6],last_missed_view[6];
static atomic_bool enabled,notify_pending,flush_pending;
static Owner owners[NOWNER];static Slot slots[NSLOT];static View views[NVIEW];
/* Unrelated views cannot consume the protected map-view budget. */
static View candidates[NCANDIDATE];
static uint64_t candidate_evictions,map_promotions,map_associations,map_view_count,unknown_view_binds;
static uint64_t map_creation_binds,map_association_binds;
static Command commands[NCMD];static Packet packets[NPACKET];static Node nodes[NNODE];
static Bundle bundles[NBUNDLE];static Batch batches[NBATCH];static Event history[NHISTORY];
static Incident incidents[6][3];
static uint64_t sequence,identity_seq,session,coverage_epoch=1,events_wrapped;
static uint64_t binds,copies,copy_unknown,copy_evicted,source_unknown,reads,read_unknown,slot_evicted,view_overflow;
static uint64_t starts,joins,group_id,group_ptr,group_sp,group_thread,consume_count,consume_unpaired,reset_unpaired;
static uint64_t owner_overflow,packet_evicted,node_evicted,scan_truncated,unsupported,completed_reads;
static uint64_t view_creations,view_pubs,view_deaths,delete_returns,reset_overlaps;
static uint64_t packet_high,node_high,command_high,active_commands;
static uint64_t route_packets[3],stage_publications,node_links,reader_leases,node_dispatches;
static bool notification_sent;
static atomic_bool provenance_dumped;
static struct {uint64_t kind,caller,outer;} caller_sites[32];
static unsigned caller_count;
static struct {uint64_t frame,copy,owner,key,view,epoch,slot,stage;} last_reads[16];
static unsigned read_next;
static _Thread_local struct {uint64_t owner,birth,sp;bool direct,valid;} resetting;
static _Thread_local struct {uint64_t owner,birth,sp;} deleting;
static _Thread_local struct {uint64_t view,epoch,sp,target;} finalizing;
static _Thread_local struct {Identity id;uint64_t context;bool valid;} last_bind;
static _Thread_local struct {uint64_t packet,sp,id,route,batch,stage;} copying[8];
static _Thread_local unsigned copy_depth;
static _Thread_local struct {uint64_t manager,bundle,id,generation;} writer,reader;
static _Thread_local struct {uint64_t bundle,sp,generation;bool valid;} detaching;
static _Thread_local struct {uint64_t receiver,backend,sp,batch,old_head,old_tail;bool valid;} staging;
static _Thread_local struct {uint64_t packet,packet_id,bundle,batch,sp;bool valid;} transferring;
static _Thread_local uint64_t parent_batch;
static _Thread_local struct {uint64_t packet,node,bundle,generation,lease,sp;bool valid;} dispatch;
static _Thread_local struct {uint64_t packet,sp;bool valid;} cpu;
static _Thread_local struct {Command cmd;uint64_t sp,token,view;bool valid,view_loaded;} reading;
static _Thread_local struct {uint64_t holder,selector,sp,caller,id;} helper[8];
static _Thread_local unsigned helper_depth;
static struct {uint64_t context,epoch;} source_clears[64];
static unsigned clear_count;

static uint64_t thread_id(void){
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}
/* Finite recorder contention budget; never wait recursively.
   This changes game-thread scheduling and cannot establish absence of a race. */
#define WAIT_BUDGET_NS UINT64_C(100000)
static _Thread_local bool recorder_owned;
static atomic_uint_fast64_t wait_contended,wait_recovered,wait_timeouts,wait_reentrant;
static atomic_uint_fast64_t wait_clock_failures,wait_total_ns,wait_sampled_max_ns,wait_over_budget;
#ifdef _WIN32
static LARGE_INTEGER wait_clock_frequency;
#endif
static uint64_t recorder_clock_ns(void){
#ifdef COMBINED_WAIT_TEST
    return test_wait_clock();
#elif defined(_WIN32)
    LARGE_INTEGER ticks;if(!wait_clock_frequency.QuadPart||!QueryPerformanceCounter(&ticks))return 0;
    return (uint64_t)((double)ticks.QuadPart*(1000000000.0/(double)wait_clock_frequency.QuadPart));
#else
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return (uint64_t)t.tv_sec*UINT64_C(1000000000)+(uint64_t)t.tv_nsec;
#endif
}
static void recorder_relax(void){
#ifdef COMBINED_WAIT_TEST
    test_wait_relax();
#else
    platform_yield();
#endif
}
static void wait_elapsed(uint64_t start,uint64_t end){
    if(!start||end<start)return;uint64_t elapsed=end-start;
    atomic_fetch_add_explicit(&wait_total_ns,elapsed,memory_order_relaxed);
    uint64_t old=atomic_load_explicit(&wait_sampled_max_ns,memory_order_relaxed);
    if(elapsed>old)atomic_compare_exchange_strong_explicit(&wait_sampled_max_ns,&old,elapsed,memory_order_relaxed,memory_order_relaxed);
    if(elapsed>WAIT_BUDGET_NS)atomic_fetch_add_explicit(&wait_over_budget,1,memory_order_relaxed);
}
static bool lock(void){
    if(recorder_owned){atomic_fetch_add(&wait_reentrant,1);atomic_fetch_add(&loss,1);return false;}
    if(!atomic_flag_test_and_set_explicit(&guard,memory_order_acquire)){recorder_owned=true;return true;}
    atomic_fetch_add(&wait_contended,1);uint64_t start=recorder_clock_ns(),now=start;
    if(!start){atomic_fetch_add(&wait_clock_failures,1);atomic_fetch_add(&loss,1);return false;}
    for(unsigned n=0;n<4096;++n){
        now=recorder_clock_ns();
        if(!now||now<start){atomic_fetch_add(&wait_clock_failures,1);break;}
        if(now-start>=WAIT_BUDGET_NS)break;
        if(!atomic_flag_test_and_set_explicit(&guard,memory_order_acquire)){
            recorder_owned=true;atomic_fetch_add(&wait_recovered,1);wait_elapsed(start,recorder_clock_ns());return true;
        }
        if((n&31)==31)recorder_relax();
    }
    wait_elapsed(start,now);atomic_fetch_add(&wait_timeouts,1);atomic_fetch_add(&loss,1);return false;
}
static void unlock(void){recorder_owned=false;atomic_flag_clear_explicit(&guard,memory_order_release);}
static void print_wait_stats(const char *scope){char s[750];
    snprintf(s,sizeof s,"RecorderWait scope=%s budget_us=100 contended=%llu recovered=%llu timeouts=%llu same_thread_reentries=%llu clock_failures=%llu total_thread_wait_us=%.3f sampled_max_wait_us=%.3f over_budget_samples=%llu; elapsed-is-thread-time-summed-not-frame-time scheduler-may-overshoot no-unbounded-retry",scope,U(atomic_load(&wait_contended)),U(atomic_load(&wait_recovered)),U(atomic_load(&wait_timeouts)),U(atomic_load(&wait_reentrant)),U(atomic_load(&wait_clock_failures)),(double)atomic_load(&wait_total_ns)/1000.0,(double)atomic_load(&wait_sampled_max_ns)/1000.0,U(atomic_load(&wait_over_budget)));host->log(self,MT_LOG_INFO,s);
}
static bool view_lock(unsigned kind,uint64_t address){
    if(lock())return true;
    atomic_store_explicit(&last_missed_view[kind],address,memory_order_relaxed);
    atomic_fetch_add_explicit(&view_lock_misses[kind],1,memory_order_relaxed);
    return false;
}
static LifecycleMisses lifecycle_misses(void){LifecycleMisses out;
    for(unsigned k=0;k<6;++k){out.count[k]=atomic_load_explicit(&view_lock_misses[k],memory_order_relaxed);out.last_view[k]=atomic_load_explicit(&last_missed_view[k],memory_order_relaxed);}return out;
}
static void print_lifecycle_misses(const char *scope,const LifecycleMisses *m){char s[1100];
    snprintf(s,sizeof s,"CombinedAudit lifecycle-lock-misses scope=%s create=%llu publish=%llu retire=%llu teardown=%llu finalize_enter=%llu finalize_return=%llu last_create_view=%llx last_publish_view=%llx last_retire_view=%llx last_teardown_view=%llx last_finalize_enter_view=%llx last_finalize_return_view=%llx; counters-cover-all-probed-views; last-addresses-are-independent-best-effort-samples-not-ordered-event-pairs; zero-does-not-prove-all-native-routes-observed",scope,U(m->count[0]),U(m->count[1]),U(m->count[2]),U(m->count[3]),U(m->count[4]),U(m->count[5]),U(m->last_view[0]),U(m->last_view[1]),U(m->last_view[2]),U(m->last_view[3]),U(m->last_view[4]),U(m->last_view[5]));host->log(self,MT_LOG_INFO,s);
}
static bool rd(uint64_t a,void *v,size_t n){return a&&a<=UINT64_MAX-n&&host->mem_read(a,v,n)==MT_OK;}
static uint64_t ptr(uint64_t a){uint64_t v=0;rd(a,&v,8);return v;}
static bool region(uint64_t a,uint64_t n,uint64_t start,uint64_t size){return start&&size<=UINT64_MAX-start&&a>=start&&n<=size&&a-start<=size-n;}
static Event *event(unsigned kind,uint64_t a,uint64_t b,uint64_t c,uint64_t d){
    uint64_t seq=++sequence;if(seq>NHISTORY)++events_wrapped;
    Event *e=&history[(seq-1)%NHISTORY];*e=(Event){seq,atomic_load(&frame_now),thread_id(),a,b,c,d,kind};return e;
}
static Owner *owner_at(uint64_t a){if(!a)return NULL;Owner *latest=NULL;for(unsigned i=0;i<NOWNER;++i)if(owners[i].owner==a&&(!latest||owners[i].birth>latest->birth))latest=&owners[i];return latest;}
static Owner *owner_birth(uint64_t a,uint64_t birth){if(!a||!birth)return NULL;for(unsigned i=0;i<NOWNER;++i)if(owners[i].owner==a&&owners[i].birth==birth)return &owners[i];return NULL;}
static void caller_note(uint64_t kind,uint64_t caller,uint64_t outer,uint64_t object,uint64_t sp){
    bool fresh=false;if(!lock())return;unsigned i;for(i=0;i<caller_count;++i)if(caller_sites[i].kind==kind&&caller_sites[i].caller==caller&&caller_sites[i].outer==outer)break;
    if(i==caller_count){if(caller_count<32){caller_sites[caller_count++]=(__typeof__(caller_sites[0])){kind,caller,outer};fresh=true;}else ++unsupported;}unlock();
    if(fresh){char s[400];snprintf(s,sizeof s,"CombinedAudit caller kind=%llx caller=%llx caller_offset=%llx outer=%llx outer_offset=%llx object=%llx sp=%llx; observed-caller-only phase-not-proven",U(kind),U(caller),U(caller>=base?caller-base:0),U(outer),U(outer>=base?outer-base:0),U(object),U(sp));host->log(self,MT_LOG_INFO,s);}
}
static Slot *slot_at(uint64_t a,bool add){if(!a)return NULL;unsigned start=(unsigned)(((a>>5)^(a>>17))%NSLOT);Slot *spare=NULL;
    for(unsigned i=0;i<8;++i){Slot *s=&slots[(start+i)%NSLOT];if(s->address==a)return s;if(!s->address&&!spare)spare=s;}
    if(!add)return NULL;if(!spare){spare=&slots[start];++slot_evicted;}memset(spare,0,sizeof *spare);spare->address=a;return spare;
}
static View *candidate_at(uint64_t a,bool add){if(!a)return NULL;unsigned start=(unsigned)(((a>>4)^(a>>19))%(NCANDIDATE/4))*4;View *old=&candidates[start];
    View *spare=NULL;for(unsigned i=0;i<4;++i){View *v=&candidates[start+i];if(v->address==a)return v;if(!v->address&&!spare)spare=v;if(v->epoch<old->epoch)old=v;}
    if(!add)return NULL;if(spare){*spare=(View){.address=a};return spare;}++candidate_evictions;*old=(View){.address=a};return old;
}
static View *view_at(uint64_t a,bool add){if(!a)return NULL;unsigned start=(unsigned)(((a>>4)^(a>>19))%NVIEW);
    for(unsigned i=0;i<NVIEW;++i){View *v=&views[(start+i)%NVIEW];if(v->address==a)return v;if(!v->address){if(add){View *c=candidate_at(a,false);if(c){*v=*c;memset(c,0,sizeof *c);++map_promotions;}else v->address=a;++map_view_count;return v;}return NULL;}}
    if(add)++view_overflow;return NULL;
}
static unsigned bucket(uint64_t a){return (unsigned)(((a>>5)^(a>>17))%(NCMD/4))*4;}
static Command *command_at(uint64_t a){if(!a)return NULL;unsigned b=bucket(a);for(unsigned i=0;i<4;++i)if(commands[b+i].address==a)return &commands[b+i];return NULL;}
static void store_command(Command c){unsigned b=bucket(c.address),pick=b;for(unsigned i=0;i<4;++i){unsigned j=b+i;if(commands[j].address==c.address||!commands[j].address){pick=j;break;}if(commands[j].id<commands[pick].id)pick=j;}
    if(commands[pick].address&&commands[pick].address!=c.address)++copy_evicted;
    if(!commands[pick].address){++active_commands;if(active_commands>command_high)command_high=active_commands;}
    c.id=++identity_seq;if(!c.root)c.root=c.id;commands[pick]=c;
}
static Packet *packet_at(uint64_t a,bool add){if(!a)return NULL;unsigned start=(unsigned)(((a>>4)^(a>>17)^(a>>29))%(NPACKET/4))*4;Packet *old=&packets[start];
    for(unsigned i=0;i<4;++i){Packet *p=&packets[(start+i)%NPACKET];if(p->address==a)return p;if(!p->address){if(add){p->address=a;++packet_high;return p;}return NULL;}if(p->id<old->id)old=p;}
    if(!add)return NULL;++packet_evicted;*old=(Packet){.address=a};return old;
}
static Bundle *bundle_at(uint64_t a,bool add){if(!a)return NULL;for(unsigned i=0;i<NBUNDLE;++i){if(bundles[i].address==a)return &bundles[i];}
    if(add)for(unsigned i=0;i<NBUNDLE;++i)if(!bundles[i].address){bundles[i].address=a;return &bundles[i];}return NULL;
}
static Batch *batch_at(uint64_t id){for(unsigned i=0;i<NBATCH;++i)if(batches[i].active&&batches[i].id==id)return &batches[i];return NULL;}
static void incident(unsigned area,unsigned stage,const char *reason,const Command *cmd,uint64_t actual_view,uint64_t descriptor){
    if(area>=6||stage>=3||incidents[area][stage].present)return;
    Incident *i=&incidents[area][stage];*i=(Incident){.present=true,.area=area,.stage=stage,.reason=reason,
      .event=sequence,.frame=atomic_load(&frame_now),.thread=thread_id(),.loss=atomic_load(&loss)};
    if(cmd){i->expected=cmd->expected;i->command=cmd->address;i->copy=cmd->id;i->packet=cmd->packet;i->packet_id=cmd->packet_id;}
    i->lifecycle_misses=lifecycle_misses();
    i->node=dispatch.valid?dispatch.node:0;i->lease=reader.id;i->list_generation=dispatch.generation;
    i->actual_view=actual_view;i->actual_descriptor=descriptor;
    Slot *s=cmd?slot_at(cmd->expected.wrapper,false):NULL;i->actual_slot=s?s->write:0;
    View *v=cmd?view_at(actual_view?actual_view:cmd->expected.view,false):NULL;
    i->actual_epoch=v?v->epoch:0;i->actual_publication=v?v->publication:0;i->dead=v?v->teardown:0;
    Owner *o=cmd?owner_birth(cmd->expected.owner,cmd->expected.birth):NULL;
    i->consume_phase=o?o->phase:0;
    i->observation_chain_complete=cmd&&cmd->expected.coverage==coverage_epoch&&cmd->expected.loss_at_bind==i->loss&&
        o&&o->loss_at_birth==i->loss&&(!s||s->loss_at_write==i->loss)&&(!v||v->loss_at_create==i->loss);
    if(v)memcpy(i->name,v->name,sizeof i->name);
    atomic_store(&flush_pending,true);
    atomic_store(&notify_pending,true);
}
static void print_incident(const Incident *i){print_wait_stats("first-incident");char s[2300];const Identity *x=&i->expected;
    print_lifecycle_misses("first-incident-snapshot",&i->lifecycle_misses);
    snprintf(s,sizeof s,"CombinedAudit incident session=%llu area=%u stage=%u reason=%s frame=%llu thread=%llu event=%llu owner=%llx birth=%llu registration=%llu reset=%llu reset_known=%d consume=%llu group=%llu request=%llx key=%llx origin=%u wrapper=%llx expected_slot_write=%llu observed_slot_write=%llu expected_view=%llx expected_view_epoch=%llu view_epoch_known=%d observed_view=%llx observed_epoch=%llu observed_teardown_event=%llu expected_descriptor=%llx observed_descriptor=%llx command=%llx copy_id=%llu packet=%llx packet_id=%llu node=%llx list_generation=%llu reader_lease=%llu coverage_epoch=%llu recorder_loss=%llu action=observe-only; areas0=reset-overlap,1=slot-reuse,2=canvas-deletion,3=view-teardown,4=view-replacement,5=identity-mismatch; stage0=attempted,1=wrapper-read-completed,2=view-descriptor-read-completed; origin1=overlay,0=unknown",
      U(session),i->area,i->stage,i->reason,U(i->frame),U(i->thread),U(i->event),U(x->owner),U(x->birth),U(x->registration),U(x->reset),x->reset_known,U(x->consume),U(x->group),U(x->request),U(x->key),x->origin,U(x->wrapper),U(x->slot_write),U(i->actual_slot),U(x->view),U(x->view_epoch),x->view_known,U(i->actual_view),U(i->actual_epoch),U(i->dead),U(x->descriptor),U(i->actual_descriptor),U(i->command),U(i->copy),U(i->packet),U(i->packet_id),U(i->node),U(i->list_generation),U(i->lease),U(x->coverage),U(i->loss));host->log(self,MT_LOG_WARN,s);
    snprintf(s,sizeof s,"CombinedAudit publication-identity area=%u stage=%u expected_publication=%llu observed_publication=%llu expected_interval=%llu observed_interval=%llu; republication-is-not-proof-of-construction-or-resource-ownership",i->area,i->stage,U(x->view_publication),U(i->actual_publication),U(x->view_epoch),U(i->actual_epoch));host->log(self,MT_LOG_INFO,s);
    snprintf(s,sizeof s,"CombinedAudit bind-provenance area=%u stage=%u teardown_already_recorded_at_bind=%llu bind_descriptor_observed=%d bind_descriptor=%llx historical_descriptor=%llx read_descriptor=%llx; bind-is-an-observation-not-construction-or-ownership-proof; historical-label-may-belong-to-a-prior-incarnation",i->area,i->stage,U(x->teardown_at_bind),x->bind_descriptor_observed,U(x->bind_descriptor),U(x->descriptor),U(i->actual_descriptor));host->log(self,MT_LOG_INFO,s);
    if(i->name[0]){snprintf(s,sizeof s,"CombinedAudit incident-label area=%u stage=%u historical_name=%.64s",i->area,i->stage,i->name);host->log(self,MT_LOG_INFO,s);}
    snprintf(s,sizeof s,"CombinedAudit incident-coverage area=%u stage=%u observation_chain=%s bind_loss=%llu current_loss=%llu; complete-means-no-recorded-gap-not-proof-of-all-native-routes",i->area,i->stage,i->observation_chain_complete?"no-recorded-gap":"unknown",U(x->loss_at_bind),U(i->loss));host->log(self,MT_LOG_INFO,s);
    snprintf(s,sizeof s,"CombinedAudit view-epoch-origin=%s; association-is-an-observed-map-binding-interval-not-a-witnessed-constructor",x->view_creation_observed?"observed-creation":x->view_publication_interval?"post-teardown-publication":x->view_known?"map-association":"unknown");host->log(self,MT_LOG_INFO,s);
    if(i->area==0){snprintf(s,sizeof s,"CombinedAudit consume-phase=%u; phase0=entry-before-observed-slot-store-or-bind phase1=post-slot-store-before-observed-bind phase2=bind-observed; entry-overlap-alone-is-not-proof-of-wrong-selection",i->consume_phase);host->log(self,MT_LOG_INFO,s);}
}
static void flush_incidents(void){Incident out[18];Event recent[16];unsigned n=0,nr=0;
    if(!atomic_load(&flush_pending)||!lock())return;atomic_store(&flush_pending,false);for(unsigned a=0;a<6;++a)for(unsigned s=0;s<3;++s)if(incidents[a][s].present&&!incidents[a][s].printed){incidents[a][s].printed=true;out[n++]=incidents[a][s];}
    if(n){uint64_t first=sequence>16?sequence-16:0;for(uint64_t q=first;q<sequence;++q)recent[nr++]=history[q%NHISTORY];}unlock();
    for(unsigned i=0;i<n;++i)print_incident(&out[i]);
    for(unsigned i=0;i<nr;++i){char s[260];Event *e=&recent[i];snprintf(s,sizeof s,"CombinedAudit recent seq=%llu frame=%llu thread=%llu kind=%u a=%llx b=%llx c=%llx d=%llx",U(e->seq),U(e->frame),U(e->thread),e->kind,U(e->a),U(e->b),U(e->c),U(e->d));host->log(self,MT_LOG_INFO,s);}
    if(n&&!atomic_exchange(&provenance_dumped,true)){trace_dump("combined-first-incident");native_cache_dump("combined-first-incident");}
}

void combined_canvas(MtHookCtx *ctx,unsigned kind,uint64_t address,uint64_t birth,uint64_t registration){
    if(!lock())return;Owner *o=owner_at(address);
    if(kind==0){o=owner_birth(address,birth);if(!o)for(unsigned i=0;i<NOWNER;++i)if(!owners[i].owner){o=&owners[i];break;}
        if(o)*o=(Owner){.owner=address,.birth=birth,.alive=true,.reset_known=true,.backing=ptr(address+0x2ca8),.capacity=ptr(address+0x2cb8),.loss_at_birth=atomic_load(&loss)};else ++owner_overflow;
    }else if(o&&o->birth==birth){o->registration=registration;if(kind==6)deleting=(__typeof__(deleting)){address,birth,host->reg_get(ctx,MT_REG_SP)};}
    event(10+kind,address,birth,registration,host->reg_get(ctx,30));unlock();
}
void combined_work(bool start,uint64_t group,uint64_t sp){if(!atomic_load(&enabled)||!lock())return;
    if(start){group_id=++identity_seq;group_ptr=group;group_sp=sp;group_thread=thread_id();++starts;event(20,group,group_id,sp,0);}
    else {if(!group_id||group_ptr!=group||group_sp!=sp||group_thread!=thread_id())++consume_unpaired;event(21,group,group_id,sp,0);group_id=0;++joins;}unlock();
}
void combined_consume(MtHookCtx *ctx){last_bind.valid=false;if(!atomic_load(&enabled)||!lock())return;
    Owner *o=owner_at(host->reg_get(ctx,0));if(o&&o->alive){if(o->consume)++consume_unpaired;o->consume=++identity_seq;o->request=host->reg_get(ctx,1);o->stack=host->reg_get(ctx,MT_REG_SP);o->thread=thread_id();o->group=group_id;o->admitted=false;o->phase=0;o->wrapper=0;++consume_count;}unlock();
}
void combined_admit(uint64_t owner,uint64_t req,uint64_t sp,bool admitted){if(!atomic_load(&enabled)||!lock())return;
    Owner *o=owner_at(owner);if(o&&o->consume&&o->request==req&&o->stack==sp&&o->thread==thread_id())o->admitted=admitted;else ++consume_unpaired;unlock();
}
void combined_reset(MtHookCtx *ctx,bool direct,bool after){if(!atomic_load(&enabled))return;
    uint64_t a=host->reg_get(ctx,direct?0:19),sp=host->reg_get(ctx,MT_REG_SP);
    if(!lock())return;Owner *o=owner_at(a);
    if(!after){resetting=(__typeof__(resetting)){a,o?o->birth:0,sp,direct,o&&o->alive};event(30,a,o?o->birth:0,host->reg_get(ctx,30),o?o->consume:0);}
    else {bool pair=resetting.valid&&o&&o->alive&&o->birth==resetting.birth&&resetting.owner==a&&resetting.sp==sp&&resetting.direct==direct;
        if(o){if(pair){o->reset=++identity_seq;o->reset_known=true;}else{o->reset_known=false;++reset_unpaired;}event(31,a,o->birth,o->reset,o->consume);
            if(pair&&o->consume&&o->admitted){Command c={0};Slot *s=slot_at(o->wrapper,false);c.expected=(Identity){.owner=a,.birth=o->birth,.registration=o->registration,.reset=o->reset,.consume=o->consume,.group=o->group,.request=o->request,.key=ptr(o->request+8),.wrapper=o->wrapper,.slot_write=s?s->write:0,.coverage=coverage_epoch,.loss_at_bind=atomic_load(&loss),.reset_known=o->reset_known};incident(0,0,"completed-reset-inside-admitted-consume",&c,0,0);++reset_overlaps;}}
        resetting.valid=false;
    }unlock();flush_incidents();
}
void combined_bind(MtHookCtx *ctx,bool overlay){last_bind.valid=false;if(!atomic_load(&enabled))return;
    uint64_t a=host->reg_get(ctx,20),wrapper=host->reg_get(ctx,1),req=host->reg_get(ctx,19);uint64_t raw[3]={0};
    if(!rd(wrapper,raw,sizeof raw))return;
    uint64_t bind_descriptor=0;
    bool bind_descriptor_observed=(uint32_t)raw[0]==2&&raw[1]&&raw[1]<=UINT64_MAX-0x40&&
        ptr(raw[1])==base+G->vt_combined_view&&rd(raw[1]+0x38,&bind_descriptor,8);
    if(!lock())return;Owner *o=owner_at(a);
    if(o&&o->alive&&o->consume&&o->admitted&&o->request==req&&o->thread==thread_id()){
        o->phase=2;o->wrapper=wrapper;
        Slot *s=slot_at(wrapper,false);View *v=(uint32_t)raw[0]==2?view_at(raw[1],true):NULL;if(v){
            /* A missed constructor stays unknown. A verified live binding can
               start a separately labelled observation interval from here on. */
            if(!v->created&&!v->associated&&ptr(v->address)==base+G->vt_combined_view){v->epoch=++identity_seq;v->associated=true;v->retire=v->teardown=v->returned=0;v->loss_at_create=atomic_load(&loss);++map_associations;}
            if(!v->created&&!v->associated)++unknown_view_binds;
            if(v->created)++map_creation_binds;else if(v->associated)++map_association_binds;
            if(!v->name[0]&&ptr(v->address)==base+G->vt_combined_view){uint64_t label=ptr(v->address+0x10);v->descriptor=ptr(v->address+0x38);v->backing=ptr(v->address+0x40);for(unsigned n=0;n<64&&label;++n){unsigned char ch;if(label>UINT64_MAX-n||!rd(label+n,&ch,1)||!ch)break;v->name[n]=ch>=32&&ch<127?(char)ch:'?';}}
            v->tracked=true;v->last_owner=a;v->last_request=req;v->last_key=ptr(req+8);}
        last_bind.id=(Identity){.owner=a,.birth=o->birth,.registration=o->registration,.reset=o->reset,.consume=o->consume,.group=o->group,.request=req,.key=ptr(req+8),.wrapper=wrapper,
            .slot_write=s&&s->birth==o->birth?s->write:0,.view=(uint32_t)raw[0]==2?raw[1]:0,.view_epoch=v?v->epoch:0,.view_publication=v?v->publication:0,.descriptor=v?v->descriptor:0,.bind_descriptor=bind_descriptor,.teardown_at_bind=v?v->teardown:0,.bind_descriptor_observed=bind_descriptor_observed,.coverage=coverage_epoch,.loss_at_bind=atomic_load(&loss),.origin=overlay?1:0,.reset_known=o->reset_known,.view_known=v&&(v->created||v->associated),.view_creation_observed=v&&v->created,.view_publication_interval=v&&v->publication_interval};
        last_bind.context=ptr(ptr(a+0xb8)+8);last_bind.valid=true;++binds;
    }unlock();
}
static uint64_t source_epoch(uint64_t context){for(unsigned i=0;i<clear_count;++i)if(source_clears[i].context==context)return source_clears[i].epoch;return 0;}
void combined_command(MtHookCtx *ctx,unsigned kind){if(!atomic_load(&enabled))return;
    uint64_t addr=0,token=0,context=0,raw[12]={0};
    if(kind==7||kind==11){addr=host->reg_get(ctx,8);context=host->reg_get(ctx,kind==7?21:19);token=kind==7?host->reg_get(ctx,19):ptr(context+0x418);
        if(!last_bind.valid||token!=last_bind.id.wrapper||context!=last_bind.context||!rd(addr,raw,sizeof raw)||(uint32_t)raw[0]!=(kind==7?5u:0u)||(kind==7&&raw[1]!=token))return;
        if(!lock())return;Owner *o=owner_at(last_bind.id.owner);
        if(o&&o->alive&&o->consume==last_bind.id.consume&&o->thread==thread_id()){
            Command c={.address=addr,.backend=context,.source_epoch=source_epoch(context),.expected=last_bind.id,.geometry=kind==11};memcpy(c.header,raw,sizeof c.header);memcpy(c.bytes,raw,sizeof c.bytes);store_command(c);
        }else ++source_unknown;unlock();
    }else if(kind==9||kind==10){uint64_t from=host->reg_get(ctx,kind==9?0:11),to=host->reg_get(ctx,kind==9?25:16),bytes[12];if(!to||from==to||!rd(from,bytes,sizeof bytes))return;
        if(!lock())return;Command *found=command_at(from);Command c=found?*found:(Command){0};Command *old=command_at(to);if(old){memset(old,0,sizeof *old);if(active_commands)--active_commands;}
        if(c.address==from&&!memcmp(c.bytes,bytes,sizeof c.bytes)&&
           (c.copied?c.confirmed:c.source_epoch==source_epoch(c.backend))){
            c.address=to;c.parent=c.id;c.id=0;c.copied=true;c.confirmed=false;c.packet=c.packet_id=0;memcpy(c.bytes,bytes,sizeof bytes);store_command(c);++copies;
        }else if((uint32_t)bytes[0]==0||(uint32_t)bytes[0]==5)++copy_unknown;unlock();
    }
}
void combined_widget(MtHookCtx *ctx,unsigned type){if(!atomic_load(&enabled)||!lock())return;
    event(40+type,host->reg_get(ctx,0),host->reg_get(ctx,30),host->reg_get(ctx,MT_REG_SP),helper_depth?helper[helper_depth-1].id:0);unlock();
    caller_note(type,host->reg_get(ctx,30),helper_depth?helper[helper_depth-1].caller:0,host->reg_get(ctx,0),host->reg_get(ctx,MT_REG_SP));
}

/* No pointer in a deletion/teardown tombstone is dereferenced here. All actual
   read values below come from native registers after the observed instruction. */
static void check_read(unsigned stage,uint64_t actual_view,uint64_t descriptor){
    Command *c=&reading.cmd;Identity *x=&c->expected;Owner *o=owner_birth(x->owner,x->birth);Slot *s=slot_at(x->wrapper,false);
    if(o&&o->birth==x->birth&&!o->alive)incident(2,stage,"copied-command-reaches-deleted-canvas-wrapper",c,actual_view,descriptor);
    if(s&&x->slot_write&&s->owner==x->owner&&s->birth==x->birth&&s->write!=x->slot_write)incident(1,stage,"copied-command-reaches-rewritten-slot",c,actual_view,descriptor);
    if(stage>=1&&reading.view_loaded&&actual_view!=x->view)incident(5,stage,"completed-view-load-differs-from-copy",c,actual_view,descriptor);
    View *v=view_at(actual_view?actual_view:x->view,false);
    if(v&&x->view_known&&(v->created||v->associated)&&v->epoch==x->view_epoch&&v->teardown)incident(3,stage,x->teardown_at_bind==v->teardown?"binding-after-teardown-with-unresolved-incarnation":"copied-command-reaches-observed-retired-view",c,actual_view,descriptor);
    if(v&&x->view_known&&(v->created||v->publication_interval)&&v->epoch!=x->view_epoch&&(actual_view?actual_view:x->view)==x->view)incident(4,stage,v->created?"copied-command-reaches-recreated-view-address":"copied-command-crosses-observed-republication-interval",c,actual_view,descriptor);
}
static void read_event(MtHookCtx *ctx,unsigned which){
    uint64_t sp=host->reg_get(ctx,MT_REG_SP),token=host->reg_get(ctx,2);
    if(host->reg_get(ctx,30)!=base+G->combined_view_load)return;
    if(which==0){reading.valid=false;reading.view_loaded=false;uint64_t data=host->reg_get(ctx,20),offset=host->reg_get(ctx,26),packet=host->reg_get(ctx,21),bytes[12];
        if(data>UINT64_MAX-offset||!cpu.valid||cpu.packet!=packet||!lock())return;
        Command *candidate=command_at(data+offset);bool tracked=candidate&&candidate->geometry&&candidate->expected.wrapper==token;unlock();
        if(!tracked||!rd(data+offset,bytes,sizeof bytes)||!lock())return;
        Command *c=command_at(data+offset);Packet *p=packet_at(packet,false);
        if(c&&c->geometry&&c->copied&&c->confirmed&&c->expected.wrapper==token&&c->packet==packet&&p&&p->id==c->packet_id&&p->complete&&!memcmp(c->bytes,bytes,sizeof bytes)){
            reading.cmd=*c;reading.sp=sp;reading.token=token;reading.view=0;reading.valid=true;++reads;check_read(0,0,0);
        }else ++read_unknown;unlock();flush_incidents();return;
    }
    if(!reading.valid||reading.sp!=sp||reading.token!=token)return;
    if(!lock())return;
    if(which==1){++completed_reads;check_read(1,0,0);}
    else if(which==2){/* Native has not yet loaded the view. */check_read(0,0,0);}
    else if(which==3){reading.view=host->reg_get(ctx,8);reading.view_loaded=true;check_read(1,reading.view,0);}
    else if(which==4&&reading.view){check_read(2,reading.view,host->reg_get(ctx,8));Identity *x=&reading.cmd.expected;last_reads[read_next++%16]=(__typeof__(last_reads[0])){atomic_load(&frame_now),reading.cmd.id,x->owner,x->key,reading.view,x->view_epoch,x->slot_write,2};}
    unlock();flush_incidents();
}
static void view_event(MtHookCtx *ctx,unsigned kind){
    uint64_t a=host->reg_get(ctx,kind==0?22:kind==1?27:kind==2?3:0),sp=host->reg_get(ctx,MT_REG_SP);
    uint64_t descriptor=0,backing=0;char name[65]={0};
    if(kind==5){a=host->reg_get(ctx,19);if(!view_lock(kind,a))return;View *v=view_at(a,false);
        if(finalizing.view==a&&finalizing.sp>=0x20&&sp==finalizing.sp-0x20&&v&&v->epoch==finalizing.epoch){v->returned=event(65,a,v->epoch,v->teardown,0)->seq;}else ++unsupported;
        finalizing.view=0;unlock();return;
    }
    if(kind==0||kind==1){if(ptr(a)!=base+G->vt_combined_view)return;descriptor=ptr(a+0x38);backing=ptr(a+0x40);}
    if(!a||!view_lock(kind,a))return;View *v=view_at(a,false);if(!v)v=candidate_at(a,kind<=1);View previous=v?*v:(View){0};View recorded={0};bool emit=false;
    if(v){
        if(kind==0){*v=(View){.address=a,.epoch=++identity_seq,.created=true,.tracked=previous.tracked,.descriptor=descriptor,.backing=backing,.loss_at_create=atomic_load(&loss)};memcpy(v->name,name,sizeof name);++view_creations;}
        else if(kind==1){
            /* Publication is an observation boundary, not a constructor or
               ownership proof. Keep copied-command epoch snapshots immutable:
               older copies still compare unequal after this boundary. */
            if(v->teardown){v->epoch=++identity_seq;v->created=false;v->associated=true;v->publication_interval=true;v->retire=v->teardown=v->returned=0;v->loss_at_create=atomic_load(&loss);v->name[0]=0;}
            uint64_t label=v->tracked?ptr(a+0x10):0;for(unsigned n=0;n<64&&label;++n){unsigned char ch;if(label>UINT64_MAX-n||!rd(label+n,&ch,1)||!ch)break;name[n]=ch>=32&&ch<127?(char)ch:'?';}
            if(name[0])memcpy(v->name,name,sizeof name);
            v->publication=event(61,a,v->epoch,descriptor,host->reg_get(ctx,9))->seq;v->descriptor=descriptor;v->backing=backing;if(!v->name[0])memcpy(v->name,name,sizeof name);++view_pubs;}
        else if(kind==2){v->retire=event(62,a,v->epoch,host->reg_get(ctx,30),0)->seq;}
        else if(kind==3){v->teardown=event(63,a,v->epoch,host->reg_get(ctx,30),v->tracked)->seq;++view_deaths;}
        else if(kind==4){finalizing=(__typeof__(finalizing)){a,v->epoch,sp,0};}
        if((kind==0&&previous.tracked)||(kind==1&&previous.teardown&&v->tracked)||(kind>=2&&v->tracked)){recorded=*v;emit=true;}
    }unlock();
    if(emit){char s[700];snprintf(s,sizeof s,"CombinedAudit view-transition kind=%u frame=%llu view=%llx epoch=%llu previous_epoch=%llu previous_publication=%llu previous_teardown=%llu creation_observed=%d publication=%llu retire=%llu teardown=%llu last_owner=%llx last_request=%llx last_key=%llx descriptor=%llx subordinate_backing=%llx historical_name=%.64s; lifecycle-observation-only no-draw-violation-inferred",kind,U(atomic_load(&frame_now)),U(a),U(recorded.epoch),U(previous.epoch),U(previous.publication),U(previous.teardown),recorded.created,U(recorded.publication),U(recorded.retire),U(recorded.teardown),U(previous.last_owner),U(previous.last_request),U(previous.last_key),U(recorded.descriptor),U(recorded.backing),recorded.name);host->log(self,MT_LOG_INFO,s);}
}
static void copy_enter(MtHookCtx *ctx){
    if(copy_depth==8){++copy_depth;if(lock()){++unsupported;unlock();}return;}
    if(copy_depth>8){++copy_depth;return;}
    uint64_t id=0,route=0,batch=0,stage=0;
    if(lock()){id=++identity_seq;Packet *prior=packet_at(host->reg_get(ctx,1),false);if(prior){prior->id=id;prior->complete=false;}
        if(staging.valid&&host->reg_get(ctx,30)==base+G->combined_staging&&staging.sp>=0x60&&host->reg_get(ctx,MT_REG_SP)==staging.sp-0x60&&host->reg_get(ctx,0)==staging.backend+0x420){route=2;batch=staging.batch;stage=staging.receiver;}
        else if(writer.bundle&&host->reg_get(ctx,30)==base+G->combined_writer)route=1;
        unlock();
    }
    copying[copy_depth++]=(__typeof__(copying[0])){host->reg_get(ctx,1),host->reg_get(ctx,MT_REG_SP),id,route,batch,stage};
}
static void copy_done(MtHookCtx *ctx){
    if(!copy_depth){if(lock()){++unsupported;unlock();}return;}--copy_depth;if(copy_depth>=8)return;
    __typeof__(copying[0]) call=copying[copy_depth];uint64_t p=host->reg_get(ctx,19),sp=host->reg_get(ctx,MT_REG_SP),data=ptr(p+0x18);uint32_t count=0;
    if(!call.id||call.packet!=p||call.sp<0x50||sp!=call.sp-0x50||ptr(p)!=base+G->vt_combined_packet||data!=p+0x30||!rd(p+0x20,&count,4)){if(lock()){++unsupported;unlock();}return;}
    if(count>NSCAN||data>UINT64_MAX-(uint64_t)count*0x60){if(lock()){++scan_truncated;unlock();}return;}
    bool route_valid=call.route==1;
    if(lock()){Batch *b=batch_at(call.batch);if(call.route==2&&b)route_valid=region(p,0x30+(uint64_t)count*0x60,b->a,b->asize);unlock();}
    bool map_packet=false;
    /* Each record is inspected only while its creator still owns this packet. */
    for(unsigned i=0;i<count;++i){uint64_t addr=data+(uint64_t)i*0x60,bytes[12],candidate=0;
        if(!lock())continue;Command *c=command_at(addr);if(c&&c->copied&&!c->confirmed)candidate=c->id;else if(c){memset(c,0,sizeof *c);if(active_commands)--active_commands;++copy_unknown;}unlock();
        if(!candidate)continue;
        if(!rd(addr,bytes,sizeof bytes)){if(lock()){++unsupported;unlock();}break;}
        if(!lock())continue;c=command_at(addr);
        if(c&&c->id==candidate&&!memcmp(c->bytes,bytes,sizeof bytes)){c->confirmed=true;c->packet=p;c->packet_id=call.id;map_packet=true;}
        else if(c&&c->id==candidate){memset(c,0,sizeof *c);if(active_commands)--active_commands;++copy_unknown;}unlock();
    }
    if(!lock())return;Packet *packet=packet_at(p,map_packet);
    if(map_packet&&packet){*packet=(Packet){p,call.id,data,count,route_valid?call.route:0,call.batch,call.stage,true};++route_packets[packet->route];}
    else if(packet)*packet=(Packet){.address=p,.id=call.id};unlock();
}
static void batch_begin(MtHookCtx *ctx){uint64_t fp=host->reg_get(ctx,29),storage[2]={0};
    if(fp<0x50||!rd(fp-0x50,storage,sizeof storage))return;
    Batch b={.bundle=storage[1],.manager=writer.manager,.stages=host->reg_get(ctx,21),.count=(uint32_t)host->reg_get(ctx,26),.q=ptr(fp-0x40),.a=ptr(storage[0]),.fp=fp,.sp=host->reg_get(ctx,MT_REG_SP),.thread=thread_id(),.active=true};
    uint32_t qs=0,as=0;rd(fp-0x34,&qs,4);rd(storage[0]+0xc,&as,4);b.qsize=qs;b.asize=as;
    if(!writer.id||writer.bundle!=b.bundle||!b.count||b.count>256||!b.qsize||!b.asize){if(lock()){++unsupported;unlock();}return;}
    if(!lock())return;Batch *slot=NULL;for(unsigned i=0;i<NBATCH;++i)if(!batches[i].active){slot=&batches[i];break;}
    if(slot){b.id=++identity_seq;*slot=b;parent_batch=b.id;}else ++unsupported;unlock();
}
static void stage_begin(MtHookCtx *ctx){staging.valid=false;uint64_t receiver=host->reg_get(ctx,0),method=host->reg_get(ctx,8);
    if(method!=base+G->combined_submit||ptr(receiver)!=base+G->vt_combined_receiver)return;
    uint64_t bundle=ptr(receiver+8),a=ptr(receiver+0x18),q=ptr(receiver+0x20),qbase=ptr(q),head[2]={0};uint32_t qs=0;rd(q+0xc,&qs,4);
    if(!rd(receiver+0x38,head,sizeof head)||!lock())return;
    for(unsigned i=0;i<NBATCH;++i){Batch *b=&batches[i];if(b->active&&b->bundle==bundle&&b->a==ptr(a)&&b->q==qbase&&b->qsize==qs&&receiver>=b->stages&&(receiver-b->stages)%0x58==0&&(receiver-b->stages)/0x58<b->count){
        staging=(__typeof__(staging)){receiver,host->reg_get(ctx,19),host->reg_get(ctx,MT_REG_SP),b->id,head[0],head[1],true};break;}}
    if(!staging.valid)++unsupported;unlock();
}
static void stage_done(MtHookCtx *ctx){if(!staging.valid)return;__typeof__(staging) s=staging;staging.valid=false;
    if(host->reg_get(ctx,MT_REG_SP)!=s.sp||host->reg_get(ctx,19)!=s.backend||!(host->reg_get(ctx,0)&255))return;
    Batch saved={0};if(!lock())return;Batch *b=batch_at(s.batch);if(b)saved=*b;unlock();
    uint64_t tail=ptr(s.receiver+0x40);
    if(!saved.active||!region(tail,0x30,saved.q,saved.qsize)||tail==s.old_tail)return;
    uint64_t p=ptr(tail),next=ptr(tail+0x20);
    if(!lock())return;Packet *packet=packet_at(p,false);
    if(packet&&packet->complete&&packet->batch==s.batch&&packet->stage==s.receiver&&!next){event(71,p,packet->id,tail,s.batch);++stage_publications;}else if(packet)++unsupported;unlock();
}
static void transfer(MtHookCtx *ctx){transferring.valid=false;uint64_t stage=host->reg_get(ctx,19),entry=host->reg_get(ctx,20),bundle=host->reg_get(ctx,8),sp=host->reg_get(ctx,MT_REG_SP);
    if((uint32_t)host->reg_get(ctx,9)<=(uint32_t)host->reg_get(ctx,10))return;
    if(!lock())return;Batch *b=batch_at(parent_batch);Batch saved=b?*b:(Batch){0};unlock();
    if(!saved.active||writer.bundle!=bundle||saved.bundle!=bundle||saved.sp<0x30||sp!=saved.sp-0x30||stage<saved.stages||(stage-saved.stages)%0x58||(stage-saved.stages)/0x58>=saved.count||!region(entry,0x30,saved.q,saved.qsize))return;
    uint64_t p=ptr(entry);
    if(!lock())return;Packet *packet=packet_at(p,false);
    if(packet&&packet->complete&&packet->batch==saved.id&&packet->stage==stage)transferring=(__typeof__(transferring)){p,packet->id,bundle,saved.id,sp,true};else ++unsupported;unlock();
}
static void linked(MtHookCtx *ctx){uint64_t list=host->reg_get(ctx,19),node=host->reg_get(ctx,8),raw[3]={0};
    if(!writer.id||list!=writer.bundle+0x18||!rd(node,raw,sizeof raw)||!lock())return;
    Packet *p=packet_at(raw[2],false);Bundle *b=bundle_at(writer.bundle,false);
    if(p&&b&&p->complete){
        unsigned start=(unsigned)((node>>3)%NNODE);Node *n=NULL;
        for(unsigned i=0;i<4;++i){Node *v=&nodes[(start+i)%NNODE];if(v->address==node||!v->address){n=v;break;}}
        if(!n){n=&nodes[start];++node_evicted;}if(!n->address)++node_high;
        *n=(Node){node,++identity_seq,writer.bundle,b->generation,p->address,p->id};
        bool staged=transferring.valid&&transferring.packet==p->address&&transferring.packet_id==p->id&&transferring.bundle==writer.bundle&&transferring.sp>=0x30&&host->reg_get(ctx,MT_REG_SP)==transferring.sp-0x30;
        event(72,p->address,p->id,node,staged?2:p->route==1?1:0);++node_links;
    }unlock();
}
/* Hook names and instruction words are generated from the audited image. */
#include "combined_sites.h"
static int observe(MtHookCtx *ctx,void *user){
    unsigned k=(unsigned)(uintptr_t)user;if(!atomic_load(&enabled))return MT_CONTINUE;
    uint64_t sp=host->reg_get(ctx,MT_REG_SP);
    switch(k){
    case CA_CONSUME_RETURN: if(lock()){Owner *o=owner_at(host->reg_get(ctx,22));if(o&&o->consume&&o->thread==thread_id()&&o->request==host->reg_get(ctx,23)&&o->stack==sp){o->consume=0;o->admitted=false;}else ++consume_unpaired;unlock();}last_bind.valid=false;break;
    case CA_SLOT_STORE:{uint64_t owner=host->reg_get(ctx,20),addr=host->reg_get(ctx,8),raw[3];if(!rd(addr,raw,sizeof raw)||!lock())break;Owner *o=owner_at(owner);
        if(o&&o->alive&&o->capacity<=1024&&region(addr,32,o->backing,o->capacity*32)&&(addr-o->backing)%32==0){Slot *s=slot_at(addr,true);*s=(Slot){addr,o->birth,++identity_seq,owner,raw[1],(uint32_t)raw[0],atomic_load(&loss)};o->phase=1;o->wrapper=addr;event(32,owner,o->birth,addr,s->write);}else ++unsupported;unlock();break;}
    case CA_HELPER:{unsigned sel=(unsigned)host->reg_get(ctx,1)&0xffff;if(sel!=0x9f&&sel!=0x9d&&sel!=0xc6)break;if(helper_depth==8){if(lock()){++unsupported;unlock();}break;}if(lock()){uint64_t id=++identity_seq;helper[helper_depth++]=(__typeof__(helper[0])){host->reg_get(ctx,0),sel,sp,host->reg_get(ctx,30),id};event(80,sel,host->reg_get(ctx,30),sp,id);unlock();}caller_note(sel,host->reg_get(ctx,30),helper_depth>1?helper[helper_depth-2].caller:0,host->reg_get(ctx,0),sp);break;}
    case CA_HELPER_RETURN:if(helper_depth&&helper[helper_depth-1].sp>=0x30&&sp==helper[helper_depth-1].sp-0x30)--helper_depth;break;
    case CA_DELETE_RETURN:if(lock()){Owner *o=owner_at(deleting.owner);uint64_t a=0,birth=0;if(o&&o->birth==deleting.birth&&deleting.sp==sp){o->alive=false;++delete_returns;event(18,o->owner,o->birth,sp,o->consume);a=o->owner;birth=o->birth;}else ++unsupported;deleting.owner=0;unlock();if(a){char line[250];snprintf(line,sizeof line,"CombinedAudit canvas-delete-return owner=%llx birth=%llu frame=%llu; matched-native-removal-return no-old-reader-exclusion-inferred",U(a),U(birth),U(atomic_load(&frame_now)));host->log(self,MT_LOG_INFO,line);}}break;
    case CA_VIEW_CREATE:view_event(ctx,0);break;case CA_VIEW_PUBLISH:view_event(ctx,1);break;
    case CA_VIEW_RETIRE:view_event(ctx,2);break;case CA_VIEW_DESTROY:view_event(ctx,3);break;
    case CA_VIEW_FINALIZE_ENTER:view_event(ctx,4);break;case CA_VIEW_FINALIZE_RETURN:view_event(ctx,5);break;
    case CA_COPY_ENTER:copy_enter(ctx);break;case CA_COPY_DONE:copy_done(ctx);break;
    case CA_SOURCE_CLEAR:{uint64_t context=host->reg_get(ctx,19);if(!lock())break;unsigned i;for(i=0;i<clear_count;++i)if(source_clears[i].context==context)break;if(i<64){if(i==clear_count){source_clears[i].context=context;++clear_count;}++source_clears[i].epoch;}else ++unsupported;unlock();break;}
    case CA_READ_PRE:read_event(ctx,0);break;case CA_READ_AFTER:read_event(ctx,1);break;case CA_VIEW_LOAD_PRE:read_event(ctx,2);break;case CA_VIEW_LOAD_AFTER:read_event(ctx,3);break;case CA_DESC_AFTER:read_event(ctx,4);break;
    case CA_CPU_ENTER:cpu=(__typeof__(cpu)){host->reg_get(ctx,1),sp,true};reading.valid=false;break;
    case CA_CPU_DONE:cpu.valid=false;reading.valid=false;break;
    case CA_LINK:linked(ctx);break;
    case CA_GEOMETRY_ALT:combined_command(ctx,11);break;
    case CA_WRITER:writer.id=0;if(lock()){uint64_t a=host->reg_get(ctx,0);Bundle *b=bundle_at(a,true);if(b){writer=(__typeof__(writer)){host->reg_get(ctx,19),a,++identity_seq,b->generation};b->writer=writer.id;b->manager=writer.manager;}else ++unsupported;unlock();}break;
    case CA_WRITER_END:writer.id=0;transferring.valid=false;break;
    case CA_DETACH_PRE:detaching=(__typeof__(detaching)){host->reg_get(ctx,0),sp,writer.generation,writer.id&&writer.bundle==host->reg_get(ctx,0)};break;
    case CA_DETACH_AFTER:if(lock()){Bundle *b=bundle_at(host->reg_get(ctx,19),false);if(b&&detaching.valid&&b->address==detaching.bundle&&sp==detaching.sp){++b->generation;writer.generation=b->generation;event(73,b->address,b->generation,writer.id,0);}else ++unsupported;detaching.valid=false;unlock();}break;
    case CA_READER:reader.id=0;if(lock()){uint64_t a=host->reg_get(ctx,20);Bundle *b=bundle_at(a,false);if(a){reader=(__typeof__(reader)){host->reg_get(ctx,19),a,++identity_seq,b?b->generation:0};++reader_leases;}unlock();}break;
    case CA_READER_END:reader.id=0;dispatch.valid=false;break;
    case CA_NODE_DRAW:{uint64_t node=host->reg_get(ctx,26),packet=host->reg_get(ctx,1);dispatch.valid=false;if(!reader.id||!lock())break;
        unsigned start=(unsigned)((node>>3)%NNODE);for(unsigned i=0;i<4;++i){Node *n=&nodes[(start+i)%NNODE];if(n->address==node&&n->packet==packet&&n->bundle==reader.bundle&&n->generation==reader.generation){dispatch=(__typeof__(dispatch)){packet,node,reader.bundle,reader.generation,reader.id,sp,true};++node_dispatches;break;}}unlock();break;}
    case CA_NODE_DONE:dispatch.valid=false;break;
    case CA_BATCH_BEGIN:batch_begin(ctx);break;case CA_SUBMIT:stage_begin(ctx);break;case CA_SUBMIT_DONE:stage_done(ctx);break;case CA_TRANSFER:transfer(ctx);break;
    case CA_BATCH_END:if(lock()){Batch *b=batch_at(parent_batch);if(b&&b->fp==host->reg_get(ctx,29)&&b->sp==sp){b->active=false;parent_batch=0;}else ++unsupported;unlock();}break;
    }
    return MT_CONTINUE;
}

void combined_dump(const char *reason){print_wait_stats(reason);LifecycleMisses misses=lifecycle_misses();print_lifecycle_misses(reason,&misses);uint64_t stats[28],routing[8],view_stats[7];Event ev[24];unsigned n=0;
    __typeof__(last_reads[0]) rr[16];
    if(!lock())return;uint64_t values[]={binds,copies,copy_unknown,copy_evicted,reads,completed_reads,read_unknown,consume_count,consume_unpaired,reset_unpaired,reset_overlaps,view_creations,view_pubs,view_deaths,delete_returns,slot_evicted,view_overflow,owner_overflow,packet_evicted,node_evicted,scan_truncated,unsupported,command_high,packet_high,node_high,events_wrapped,sequence,coverage_epoch};memcpy(stats,values,sizeof stats);memcpy(rr,last_reads,sizeof rr);
    uint64_t routes[]={route_packets[0],route_packets[1],route_packets[2],stage_publications,node_links,reader_leases,node_dispatches,source_unknown};memcpy(routing,routes,sizeof routes);
    uint64_t vs[]={map_view_count,map_promotions,map_associations,candidate_evictions,unknown_view_binds,map_creation_binds,map_association_binds};memcpy(view_stats,vs,sizeof vs);
    if(strcmp(reason,"periodic")){uint64_t start=sequence>24?sequence-24:0;for(uint64_t q=start;q<sequence;++q)ev[n++]=history[q%NHISTORY];}unlock();
    char s[2200];snprintf(s,sizeof s,"CombinedAudit summary reason=%s session=%llu binds=%llu copies=%llu unknown_copy=%llu copy_evictions=%llu exact_copied_reads=%llu wrapper_reads_completed=%llu unknown_reads=%llu consumes=%llu consume_unpaired=%llu reset_unpaired=%llu reset_overlap=%llu view_creations=%llu atlas_publications=%llu teardown_entries=%llu delete_returns=%llu slot_evictions=%llu view_overflow=%llu owner_overflow=%llu packet_evictions=%llu node_evictions=%llu scan_truncated=%llu unscoped_probe_unmatched=%llu command_high_water=%llu packet_slots=%llu node_slots=%llu history_wrapped=%llu sequence=%llu coverage_epoch=%llu lock_losses=%llu enabled=%d; observe-only backing_gpu_lifetime=unknown menu_origin=unknown-unless-proven",
      reason,U(session),U(stats[0]),U(stats[1]),U(stats[2]),U(stats[3]),U(stats[4]),U(stats[5]),U(stats[6]),U(stats[7]),U(stats[8]),U(stats[9]),U(stats[10]),U(stats[11]),U(stats[12]),U(stats[13]),U(stats[14]),U(stats[15]),U(stats[16]),U(stats[17]),U(stats[18]),U(stats[19]),U(stats[20]),U(stats[21]),U(stats[22]),U(stats[23]),U(stats[24]),U(stats[25]),U(stats[26]),U(stats[27]),U(atomic_load(&loss)),atomic_load(&enabled));host->log(self,MT_LOG_INFO,s);
    snprintf(s,sizeof s,"CombinedAudit routes unknown=%llu direct=%llu native_staged=%llu stage_publications=%llu map_node_links=%llu reader_leases=%llu matched_map_node_dispatches=%llu unknown_source=%llu; unknown-route-does-not-invalidate-observed-copy-but-publication-remains-unknown",U(routing[0]),U(routing[1]),U(routing[2]),U(routing[3]),U(routing[4]),U(routing[5]),U(routing[6]),U(routing[7]));host->log(self,MT_LOG_INFO,s);
    snprintf(s,sizeof s,"CombinedAudit view-coverage protected_map_views=%llu protected_limit=%u promoted_candidate_metadata=%llu association_intervals=%llu unrelated_candidate_evictions=%llu unknown_view_binds=%llu creation_known_binds=%llu association_known_binds=%llu; candidate-eviction-is-not-map-overflow association-is-not-constructor-proof",U(view_stats[0]),NVIEW,U(view_stats[1]),U(view_stats[2]),U(view_stats[3]),U(view_stats[4]),U(view_stats[5]),U(view_stats[6]));host->log(self,MT_LOG_INFO,s);
    for(unsigned i=0;i<n;++i){Event *e=&ev[i];snprintf(s,sizeof s,"CombinedAudit event seq=%llu frame=%llu thread=%llu kind=%u a=%llx b=%llx c=%llx d=%llx",U(e->seq),U(e->frame),U(e->thread),e->kind,U(e->a),U(e->b),U(e->c),U(e->d));host->log(self,MT_LOG_INFO,s);}
    unsigned limit=strcmp(reason,"periodic")?16:4;
    for(unsigned i=0;i<limit;++i)if(rr[i].copy){snprintf(s,sizeof s,"CombinedAudit recent-read frame=%llu copy=%llu owner=%llx key=%llx view=%llx expected_epoch=%llu expected_slot_write=%llu stage=%llu; bounded-sample-not-last-crash-instruction",U(rr[i].frame),U(rr[i].copy),U(rr[i].owner),U(rr[i].key),U(rr[i].view),U(rr[i].epoch),U(rr[i].slot),U(rr[i].stage));host->log(self,MT_LOG_INFO,s);}flush_incidents();
}
void combined_frame(uint64_t frame){atomic_store(&frame_now,frame);bool on=host->config_bool(self,"extended_log")!=0;
    bool was=atomic_exchange(&enabled,on);if(on!=was&&lock()){++coverage_epoch;for(unsigned i=0;i<NOWNER;++i)if(owners[i].owner){owners[i].consume=0;owners[i].reset_known=false;}for(unsigned i=0;i<NVIEW;++i){views[i].created=false;views[i].associated=false;views[i].publication_interval=false;}memset(candidates,0,sizeof candidates);event(90,on,coverage_epoch,0,0);unlock();}
    if(on&&lock()){uint64_t over=view_overflow,unknown=unknown_view_binds,routes=route_packets[0],sources=source_unknown;unlock();support_observe(SUPPORT_VIEW_LIMIT,over,NVIEW,0);support_observe(SUPPORT_VIEW_UNKNOWN,unknown,0,0);support_observe(SUPPORT_ROUTE_UNKNOWN,routes,0,0);support_observe(SUPPORT_SOURCE_UNKNOWN,sources,0,0);}
    flush_incidents();if(atomic_exchange(&notify_pending,false)&&!notification_sent){notification_sent=true;if(MT_HOST_HAS(host,notify)&&host->notify)host->notify(self,"Minimap diagnostics recorded an incident. Please send John the current game log before restarting.",12.0);}
    if(on&&frame%600==0)combined_dump("periodic");
}
int combined_init(const MtHost *h,MtMod *m,uint64_t b){
#ifdef _WIN32
    if(!QueryPerformanceFrequency(&wait_clock_frequency))wait_clock_frequency.QuadPart=0;
#endif
    host=h;self=m;base=b;session=thread_id()^(uint64_t)(uintptr_t)&owners;
    atomic_store(&enabled,host->config_bool(self,"extended_log")!=0);
    for(unsigned i=0;i<sizeof combined_hook_names/sizeof *combined_hook_names;++i){int r=host->hook(self,combined_hook_names[i],observe,(void *)(uintptr_t)i);if(r!=MT_OK)return r;}
    if (atomic_load(&enabled))
        host->log(self,MT_LOG_INFO,"CombinedAudit ready: 100us contention budget, same-thread fallback, scheduling perturbation; bounded reset/canvas/view/copy evidence; extended troubleshooting enables recording; incomplete identities remain unknown; no new rejection rules.");
    return MT_OK;
}
