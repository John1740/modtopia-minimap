/* SPDX-License-Identifier: MIT. Actual recorder callbacks; no game code. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <modtopia/modtopia.h>
struct MtHookCtx {uint64_t x[34];};
#include "../src/combined.c"
#define H UINT64_C(0x100000)
#define BASE UINT64_C(0x7100000000)
#define O (H+0x1000)
#define W (H+0x6000)
#define BACKEND (H+0x18000)
#define CONTEXT (H+0x19000)
#define REQ (H+0x1c000)
#define V (H+0x20000)
#define DESC (H+0x20800)
#define SOURCE (H+0x21000)
#define PACKET (H+0x22000)
#define STACK (H+0x30000)
static unsigned char memory[0x40000];
static unsigned warnings,hook_count,guest_writes,guest_calls,dead_reads,notifications;
static bool detailed=true,view_unreadable;
static char last_warning[2400];
void support_observe(unsigned r,uint64_t t,uint64_t a,uint64_t b){(void)r;(void)t;(void)a;(void)b;}
void trace_dump(const char *reason){(void)reason;}
void native_cache_dump(const char *reason){(void)reason;}
static int mem_read(uint64_t a,void *out,size_t n){
    if(a>=0x900000&&a<0xc00000&&n==8){uint64_t value=(a%128==0)?BASE+0x3401ca8:(a%128==0x38)?DESC:0;memcpy(out,&value,8);return MT_OK;}
    if(view_unreadable&&a>=V&&a<V+0x80){++dead_reads;return MT_ERR_FAULT;}
    if(a<H||a-H>sizeof memory||n>sizeof memory-(a-H))return MT_ERR_FAULT;
    memcpy(out,memory+a-H,n);return MT_OK;
}
static void put(uint64_t a,uint64_t v,size_t n){assert(a>=H&&a+n<=H+sizeof memory);memcpy(memory+a-H,&v,n);}
static uint64_t reg(MtHookCtx *c,int r){return c->x[r];}
static void log_message(MtMod *m,int level,const char *s){(void)m;if(level==MT_LOG_WARN){++warnings;snprintf(last_warning,sizeof last_warning,"%s",s);}}
static int notify_player(MtMod *m,const char *text,double seconds){(void)m;assert(strstr(text,"Please send John")&&seconds>0);++notifications;return MT_OK;}
static int cfg(MtMod *m,const char *key){(void)m;(void)key;return detailed;}
static int hook(MtMod *m,const char *name,MtHookFn f,void *u){(void)m;(void)name;(void)f;(void)u;++hook_count;return MT_OK;}
static int mem_write(uint64_t a,const void *v,size_t n){(void)a;(void)v;(void)n;++guest_writes;return MT_ERR_STATE;}
static int guest(uint64_t a,MtCall *c){(void)a;(void)c;++guest_calls;return MT_ERR_STATE;}
static MtHost fake;
static void invoke(unsigned site,MtHookCtx *c){MtHookCtx before=*c;assert(observe(c,(void *)(uintptr_t)site)==MT_CONTINUE);assert(!memcmp(&before,c,sizeof before));}
static MtHookCtx read_context(void){MtHookCtx c={0};c.x[MT_REG_SP]=STACK;c.x[30]=BASE+0x1f65878;c.x[2]=W;c.x[20]=PACKET+0x30;c.x[21]=PACKET;return c;}
static void begin_consume(void){MtHookCtx c={0};c.x[0]=O;c.x[1]=REQ;c.x[MT_REG_SP]=STACK;combined_consume(&c);combined_admit(O,REQ,STACK,true);}
static void finish_consume(void){MtHookCtx c={0};c.x[22]=O;c.x[23]=REQ;c.x[MT_REG_SP]=STACK;invoke(CA_CONSUME_RETURN,&c);}
static void view_create(void){MtHookCtx c={0};c.x[22]=V;invoke(CA_VIEW_CREATE,&c);c.x[27]=V;c.x[9]=H+0x100;invoke(CA_VIEW_PUBLISH,&c);}
static void prepare(void){
    memset(memory,0,sizeof memory);memset(owners,0,sizeof owners);memset(slots,0,sizeof slots);memset(views,0,sizeof views);memset(candidates,0,sizeof candidates);map_view_count=map_promotions=map_associations=candidate_evictions=unknown_view_binds=0;memset(commands,0,sizeof commands);memset(packets,0,sizeof packets);memset(nodes,0,sizeof nodes);memset(bundles,0,sizeof bundles);memset(batches,0,sizeof batches);memset(history,0,sizeof history);memset(incidents,0,sizeof incidents);memset(source_clears,0,sizeof source_clears);
    resetting.valid=false;deleting.owner=0;last_bind.valid=false;copy_depth=0;clear_count=0;reader.id=writer.id=0;cpu.valid=reading.valid=dispatch.valid=staging.valid=transferring.valid=false;parent_batch=0;helper_depth=0;
    sequence=identity_seq=0;active_commands=0;coverage_epoch=1;atomic_flag_clear(&guard);atomic_store(&enabled,true);atomic_store(&flush_pending,false);atomic_store(&notify_pending,false);atomic_store(&loss,0);
    for(unsigned k=0;k<6;++k){atomic_store(&view_lock_misses[k],0);atomic_store(&last_missed_view[k],0);}
    warnings=hook_count=guest_writes=guest_calls=dead_reads=notifications=0;notification_sent=false;atomic_store(&provenance_dumped,false);view_unreadable=false;detailed=true;
    fake=(MtHost){.size=sizeof fake,.api_version=6,.mem_read=mem_read,.mem_write=mem_write,.reg_get=reg,.call_guest=guest,.log=log_message,.config_bool=cfg,.hook=hook,.notify=notify_player};
    assert(combined_init(&fake,NULL,BASE)==MT_OK&&hook_count==sizeof combined_hook_names/sizeof *combined_hook_names);
    put(O+0x2ca8,W,8);put(O+0x2cb8,1024,8);put(O+0xb8,BACKEND,8);put(BACKEND+8,CONTEXT,8);put(CONTEXT+0x418,W,8);put(REQ+8,0x12345678,8);
    put(W,2,4);put(W+8,V,8);put(W+16,H+0x110,8);put(V,BASE+0x3401ca8,8);put(V+0x38,DESC,8);put(V+0x10,H+0x20a00,8);memcpy(memory+0x20a00,"map/icon",9);
    MtHookCtx c={0};combined_canvas(&c,0,O,1,1);view_create();begin_consume();
    c.x[20]=O;c.x[8]=W;invoke(CA_SLOT_STORE,&c);c.x[1]=W;c.x[19]=REQ;combined_bind(&c,true);assert(last_bind.valid&&last_bind.id.view_known&&last_bind.id.slot_write);
    c=(MtHookCtx){0};c.x[8]=SOURCE;c.x[19]=CONTEXT;combined_command(&c,11);assert(command_at(SOURCE)&&command_at(SOURCE)->geometry);
    c=(MtHookCtx){0};c.x[1]=PACKET;c.x[MT_REG_SP]=STACK;invoke(CA_COPY_ENTER,&c);
    c.x[0]=SOURCE;c.x[25]=PACKET+0x30;combined_command(&c,9);memcpy(memory+0x22030,memory+0x21000,0x60);
    put(PACKET,BASE+0x33fcb98,8);put(PACKET+0x18,PACKET+0x30,8);put(PACKET+0x20,1,4);
    c=(MtHookCtx){0};c.x[19]=PACKET;c.x[MT_REG_SP]=STACK-0x50;invoke(CA_COPY_DONE,&c);assert(command_at(PACKET+0x30)->confirmed);
    finish_consume();assert(!owner_at(O)->consume);
    c=(MtHookCtx){0};c.x[1]=PACKET;c.x[MT_REG_SP]=STACK;invoke(CA_CPU_ENTER,&c);
}
static void read_all_view(uint64_t v){MtHookCtx c=read_context();invoke(CA_READ_PRE,&c);assert(reading.valid);c.x[8]=H+0x110;invoke(CA_READ_AFTER,&c);invoke(CA_VIEW_LOAD_PRE,&c);c.x[8]=v;invoke(CA_VIEW_LOAD_AFTER,&c);c.x[8]=DESC;invoke(CA_DESC_AFTER,&c);}
static void read_all(void){read_all_view(V);}
static void recopy_bound(void){
    MtHookCtx c={0};c.x[8]=SOURCE;c.x[19]=CONTEXT;combined_command(&c,11);
    c=(MtHookCtx){0};c.x[1]=PACKET;c.x[MT_REG_SP]=STACK;invoke(CA_COPY_ENTER,&c);
    c.x[0]=SOURCE;c.x[25]=PACKET+0x30;combined_command(&c,9);memcpy(memory+0x22030,memory+0x21000,0x60);
    c=(MtHookCtx){0};c.x[19]=PACKET;c.x[MT_REG_SP]=STACK-0x50;invoke(CA_COPY_DONE,&c);finish_consume();
    c=(MtHookCtx){0};c.x[1]=PACKET;c.x[MT_REG_SP]=STACK;invoke(CA_CPU_ENTER,&c);
}
static void unrelated_pressure(void){
    uint64_t original=view_at(V,false)->epoch;
    const uint64_t v2=V+0x100;put(v2,BASE+0x3401ca8,8);put(v2+0x38,DESC,8);
    MtHookCtx c={0};c.x[22]=v2;invoke(CA_VIEW_CREATE,&c);assert(candidate_at(v2,false)&&!view_at(v2,false));
    for(unsigned i=0;i<NVIEW+2000;++i){c=(MtHookCtx){0};c.x[22]=0x900000+(uint64_t)i*128;invoke(CA_VIEW_CREATE,&c);c.x[27]=c.x[22];invoke(CA_VIEW_PUBLISH,&c);}
    assert(!view_overflow&&map_view_count==1&&view_at(V,false)->epoch==original&&candidate_evictions>0&&!candidate_at(v2,false));
    put(W+8,v2,8);begin_consume();c=(MtHookCtx){0};c.x[20]=O;c.x[8]=W;invoke(CA_SLOT_STORE,&c);c.x[1]=W;c.x[19]=REQ;combined_bind(&c,true);
    assert(last_bind.valid&&last_bind.id.view_known&&!last_bind.id.view_creation_observed&&view_at(v2,false)->associated&&map_view_count==2);
    recopy_bound();read_all_view(v2);assert(!warnings);
    c=(MtHookCtx){0};c.x[0]=v2;invoke(CA_VIEW_DESTROY,&c);read_all_view(v2);
    assert(incidents[3][0].present&&!incidents[3][0].expected.view_creation_observed&&incidents[3][2].present);
}
static void stage_and_list(void){
    const uint64_t bundle=H+0x26000,stage=H+0x27000,arena=H+0x28000,scratch=H+0x2a000,node=H+0x2b000,fp=STACK+0x1000;
    MtHookCtx c={0};c.x[0]=bundle;c.x[19]=H+0x100;invoke(CA_WRITER,&c);
    put(fp-0x50,arena,8);put(fp-0x48,bundle,8);put(fp-0x40,scratch,8);put(fp-0x34,0x1000,4);put(arena,PACKET,8);put(arena+0xc,0x4000,4);
    c=(MtHookCtx){0};c.x[29]=fp;c.x[21]=stage;c.x[26]=1;c.x[MT_REG_SP]=STACK;invoke(CA_BATCH_BEGIN,&c);assert(parent_batch&&batch_at(parent_batch));
    put(stage,BASE+0x3434cb0,8);put(stage+8,bundle,8);put(stage+0x18,arena,8);put(stage+0x20,fp-0x40,8);
    c=(MtHookCtx){0};c.x[0]=stage;c.x[8]=BASE+0x22377e0;c.x[19]=BACKEND;c.x[MT_REG_SP]=STACK-0x100;invoke(CA_SUBMIT,&c);assert(staging.valid);
    c=(MtHookCtx){0};c.x[0]=BACKEND+0x420;c.x[1]=PACKET;c.x[30]=BASE+0x223792c;c.x[MT_REG_SP]=STACK-0x160;invoke(CA_COPY_ENTER,&c);assert(!packet_at(PACKET,false)->complete);
    c.x[0]=SOURCE;c.x[25]=PACKET+0x30;combined_command(&c,9);memcpy(memory+0x22030,memory+0x21000,0x60);
    c=(MtHookCtx){0};c.x[19]=PACKET;c.x[MT_REG_SP]=STACK-0x1b0;invoke(CA_COPY_DONE,&c);assert(packet_at(PACKET,false)->route==2);
    put(stage+0x38,scratch,8);put(stage+0x40,scratch,8);put(scratch,PACKET,8);
    c=(MtHookCtx){0};c.x[0]=1;c.x[19]=BACKEND;c.x[MT_REG_SP]=STACK-0x100;uint64_t pubs=stage_publications;invoke(CA_SUBMIT_DONE,&c);assert(stage_publications==pubs+1);
    c=(MtHookCtx){0};c.x[19]=stage;c.x[20]=scratch;c.x[8]=bundle;c.x[9]=100;c.x[10]=2;c.x[MT_REG_SP]=STACK-0x30;invoke(CA_TRANSFER,&c);assert(transferring.valid);
    put(node+0x10,PACKET,8);c=(MtHookCtx){0};c.x[19]=bundle+0x18;c.x[8]=node;c.x[MT_REG_SP]=STACK-0x60;invoke(CA_LINK,&c);
    c=(MtHookCtx){0};c.x[19]=H+0x100;c.x[20]=bundle;invoke(CA_READER,&c);c.x[26]=node;c.x[1]=PACKET;invoke(CA_NODE_DRAW,&c);assert(dispatch.valid);
    read_all();assert(!warnings);
    c=(MtHookCtx){0};c.x[0]=bundle;c.x[MT_REG_SP]=STACK-0x40;invoke(CA_DETACH_PRE,&c);c.x[19]=bundle;invoke(CA_DETACH_AFTER,&c);assert(bundle_at(bundle,false)->generation==1);
    invoke(CA_READER_END,&c);c.x[19]=H+0x100;c.x[20]=bundle;invoke(CA_READER,&c);c.x[26]=node;c.x[1]=PACKET;invoke(CA_NODE_DRAW,&c);assert(!dispatch.valid);
    c=(MtHookCtx){0};c.x[29]=fp;c.x[MT_REG_SP]=STACK;invoke(CA_BATCH_END,&c);assert(!parent_batch);
}

static void produce_to(uint64_t packet){
    begin_consume();MtHookCtx c={0};c.x[20]=O;c.x[1]=W;c.x[19]=REQ;combined_bind(&c,true);
    c=(MtHookCtx){0};c.x[8]=SOURCE;c.x[19]=CONTEXT;combined_command(&c,11);
    c=(MtHookCtx){0};c.x[1]=packet;c.x[MT_REG_SP]=STACK;invoke(CA_COPY_ENTER,&c);
    c.x[0]=SOURCE;c.x[25]=packet+0x30;combined_command(&c,9);memcpy(memory+packet+0x30-H,memory+SOURCE-H,0x60);
    put(packet,BASE+0x33fcb98,8);put(packet+0x18,packet+0x30,8);put(packet+0x20,1,4);
    c=(MtHookCtx){0};c.x[19]=packet;c.x[MT_REG_SP]=STACK-0x50;invoke(CA_COPY_DONE,&c);finish_consume();
}
static void read_packet(uint64_t packet,uint64_t descriptor){
    MtHookCtx c={0};c.x[1]=packet;c.x[MT_REG_SP]=STACK;invoke(CA_CPU_ENTER,&c);
    c=read_context();c.x[20]=packet+0x30;c.x[21]=packet;invoke(CA_READ_PRE,&c);assert(reading.valid);
    c.x[8]=H+0x110;invoke(CA_READ_AFTER,&c);invoke(CA_VIEW_LOAD_PRE,&c);c.x[8]=V;invoke(CA_VIEW_LOAD_AFTER,&c);c.x[8]=descriptor;invoke(CA_DESC_AFTER,&c);
}
static void publication_reproduction(void){
    prepare();const uint64_t fresh=PACKET+0x1000,new_descriptor=DESC+0x100;
    uint64_t old_epoch=view_at(V,false)->epoch,old_publication=view_at(V,false)->publication;
    Command old_copy=*command_at(PACKET+0x30);
    MtHookCtx c={0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);uint64_t death=view_at(V,false)->teardown;assert(death&&!warnings);
    put(V+0x38,new_descriptor,8);put(V+0x10,H+0x20c00,8);memcpy(memory+0x20c00,"map/new-icon",13);
    c=(MtHookCtx){0};c.x[27]=V;c.x[9]=H+0x500;invoke(CA_VIEW_PUBLISH,&c);
    assert(view_at(V,false)->publication>old_publication&&view_at(V,false)->descriptor==new_descriptor);
    put(REQ+8,0x87654321,8);produce_to(fresh);
    assert(command_at(PACKET+0x30)->id==old_copy.id); /* old copy remains independently reachable */
    read_packet(fresh,new_descriptor);

    assert(view_at(V,false)->epoch!=old_epoch&&!view_at(V,false)->teardown);
    assert(!view_at(V,false)->created&&command_at(fresh+0x30)->expected.view_publication==view_at(V,false)->publication);
    assert(!warnings&&!incidents[3][0].present);
    assert(!strcmp(view_at(V,false)->name,"map/new-icon"));
    read_packet(PACKET,new_descriptor);
    assert(incidents[4][0].present&&incidents[4][2].present&&!incidents[3][0].present);
    puts("CANDIDATE PASS: fresh publication interval has no stale-death warning; old copy still reports crossing the retired interval.");

}

static void publication_boundaries(void){
    prepare();uint64_t initial_epoch=view_at(V,false)->epoch;
    MtHookCtx c={0};c.x[27]=V;c.x[9]=H+0x500;
    invoke(CA_VIEW_PUBLISH,&c);invoke(CA_VIEW_PUBLISH,&c);
    assert(view_at(V,false)->epoch==initial_epoch&&view_at(V,false)->created);
    read_all();assert(!warnings); /* ordinary publications do not replace a live interval */
    prepare();const uint64_t fresh=PACKET+0x1000;
    for(unsigned n=0;n<3;++n){
        c=(MtHookCtx){0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);
        c=(MtHookCtx){0};c.x[27]=V;c.x[9]=H+0x500;invoke(CA_VIEW_PUBLISH,&c);
    }
    produce_to(fresh);read_packet(fresh,DESC);assert(!warnings);
    read_packet(PACKET,DESC);assert(incidents[4][2].present); /* oldest copy still distinguished */
    prepare();c=(MtHookCtx){0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);
    c=(MtHookCtx){0};c.x[27]=V;c.x[9]=H+0x500;invoke(CA_VIEW_PUBLISH,&c);
    produce_to(fresh);
    c=(MtHookCtx){0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);
    read_packet(fresh,DESC);assert(incidents[3][2].present); /* new interval can itself retire */
    puts("BOUNDARIES PASS: repeated live publication; oldest command across three intervals; teardown of newly published interval.");
}

static void missed_lifecycle_reproduction(void){
    prepare();const uint64_t fresh=PACKET+0x1000,new_descriptor=DESC+0x100;
    uint64_t old_epoch=view_at(V,false)->epoch;
    MtHookCtx c={0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);
    uint64_t death=view_at(V,false)->teardown;
    put(V+0x38,new_descriptor,8);put(V+0x10,H+0x20c00,8);memcpy(memory+0x20c00,"map/new-icon",13);
    atomic_flag_test_and_set(&guard);
    view_create(); /* constructor AND publication both lose the recorder lock */
    atomic_flag_clear(&guard);assert(atomic_load(&loss)==2);
    put(REQ+8,0x87654321,8);produce_to(fresh);
    assert(view_at(V,false)->epoch==old_epoch&&view_at(V,false)->teardown==death);
    assert(command_at(fresh+0x30)->expected.descriptor==DESC); /* stale expected metadata */
    read_packet(fresh,new_descriptor);
    assert(incidents[3][2].present&&!incidents[3][2].observation_chain_complete);
    assert(incidents[3][2].actual_descriptor==new_descriptor);
    assert(!strcmp(incidents[3][2].name,"map/icon"));
    assert(!strcmp(incidents[3][2].reason,"binding-after-teardown-with-unresolved-incarnation"));
    assert(incidents[3][2].expected.bind_descriptor==new_descriptor);
    assert(incidents[3][2].expected.teardown_at_bind==death);
    assert(incidents[3][2].expected.bind_descriptor_observed);
    assert(incidents[3][2].lifecycle_misses.count[0]==1&&incidents[3][2].lifecycle_misses.count[1]==1);
    assert(incidents[3][2].lifecycle_misses.last_view[0]==V&&incidents[3][2].lifecycle_misses.last_view[1]==V);
    assert(atomic_load(&notify_pending)); /* uncertainty still automatically requests a log */
    combined_frame(1);assert(notifications==1);
    combined_frame(2);assert(notifications==1); /* preserve notification coalescing */
    atomic_fetch_add(&view_lock_misses[0],1);
    assert(incidents[3][2].lifecycle_misses.count[0]==1); /* incident telemetry is immutable */

    puts("MISSED LIFECYCLE REPRODUCED: two dropped hooks preserve a stale epoch, descriptor and name for a fresh valid command.");
    /* A real rebind to the same retired object has no contradictory new descriptor.
       It must remain reported, never silently accepted based on readable memory. */
    prepare();c=(MtHookCtx){0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);
    produce_to(fresh);read_packet(fresh,DESC);assert(incidents[3][2].present);
    assert(incidents[3][2].expected.bind_descriptor==DESC);
    assert(!strcmp(incidents[3][2].reason,"binding-after-teardown-with-unresolved-incarnation"));

    /* An already copied command read after teardown retains the strict temporal case. */
    prepare();c=(MtHookCtx){0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);read_all();
    assert(!strcmp(incidents[3][2].reason,"copied-command-reaches-observed-retired-view"));
    puts("CONTROLS PASS: actual retired-object rebind is still reported; pre-teardown copy keeps the temporal teardown classification.");
}

static void lifecycle_miss_telemetry(void){
    prepare();MtHookCtx c={0};c.x[0]=V;c.x[3]=V;c.x[19]=V;c.x[22]=V;c.x[27]=V;
    const unsigned sites[]={CA_VIEW_CREATE,CA_VIEW_PUBLISH,CA_VIEW_RETIRE,CA_VIEW_DESTROY,CA_VIEW_FINALIZE_ENTER,CA_VIEW_FINALIZE_RETURN};
    uint64_t epoch=view_at(V,false)->epoch;
    atomic_flag_test_and_set(&guard);
    for(unsigned k=0;k<6;++k)invoke(sites[k],&c);
    atomic_flag_clear(&guard);
    assert(atomic_load(&loss)==6&&view_at(V,false)->epoch==epoch&&!view_at(V,false)->teardown);
    LifecycleMisses m=lifecycle_misses();for(unsigned k=0;k<6;++k)assert(m.count[k]==1&&m.last_view[k]==V);
    /* A generic recorder loss must not be attributed to a lifecycle hook. */
    atomic_flag_test_and_set(&guard);MtHookCtx read=read_context();read_event(&read,0);atomic_flag_clear(&guard);
    assert(atomic_load(&loss)==7);for(unsigned k=0;k<6;++k)assert(atomic_load(&view_lock_misses[k])==1);
    /* A failed bind snapshot remains unavailable, rather than a synthetic zero descriptor. */
    prepare();view_unreadable=true;begin_consume();c=(MtHookCtx){0};c.x[20]=O;c.x[1]=W;c.x[19]=REQ;combined_bind(&c,true);
    assert(last_bind.valid&&!last_bind.id.bind_descriptor_observed);view_unreadable=false;
    puts("Lifecycle loss telemetry: all six hooks, separate generic losses, immutable incident snapshots and unavailable bind metadata: PASS");
}

int main(void){
    lifecycle_miss_telemetry();
    missed_lifecycle_reproduction();
    publication_reproduction();
    publication_boundaries();
    prepare();read_all();assert(!warnings&&!incidents[0][0].present&&!incidents[3][0].present);
    prepare();stage_and_list();
    prepare();unrelated_pressure();
    prepare();uint64_t retained=packet_at(PACKET,false)->id;
    for(unsigned n=0;n<1024;++n){Packet *p=packet_at(0x800000+(uint64_t)n*0x10000,true);assert(p);p->id=++identity_seq;}
    assert(packet_at(PACKET,false)&&packet_at(PACKET,false)->id==retained);read_all();assert(!warnings);
    prepare();MtHookCtx c={0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);assert(!warnings);view_unreadable=true;read_all();assert(incidents[3][0].present&&incidents[3][1].present&&incidents[3][2].present&&dead_reads==0);assert(strstr(last_warning,"action=observe-only"));
    c=(MtHookCtx){0};c.x[0]=V;c.x[MT_REG_SP]=STACK;invoke(CA_VIEW_FINALIZE_ENTER,&c);c.x[19]=V;c.x[MT_REG_SP]=STACK-0x20;invoke(CA_VIEW_FINALIZE_RETURN,&c);assert(view_at(V,false)->returned);
    prepare();uint64_t old_epoch=command_at(PACKET+0x30)->expected.view_epoch;view_create();assert(view_at(V,false)->epoch!=old_epoch);read_all();assert(incidents[4][0].present&&incidents[4][2].present);
    prepare();c=(MtHookCtx){0};c.x[20]=O;c.x[8]=W;invoke(CA_SLOT_STORE,&c);read_all();assert(incidents[1][0].present&&incidents[1][1].present);
    prepare();c=(MtHookCtx){0};c.x[MT_REG_SP]=STACK;combined_canvas(&c,6,O,1,1);invoke(CA_DELETE_RETURN,&c);assert(!owner_birth(O,1)->alive);read_all();assert(incidents[2][0].present);
    combined_canvas(&c,0,O,2,2);assert(owner_at(O)->birth==2&&!owner_birth(O,1)->alive);read_all();assert(incidents[2][2].present);
    prepare();begin_consume();c=(MtHookCtx){0};c.x[0]=O;c.x[MT_REG_SP]=STACK-0x100;combined_reset(&c,true,false);combined_reset(&c,true,true);assert(incidents[0][0].present&&owner_at(O)->reset_known);
    prepare();begin_consume();combined_admit(O,REQ,STACK,false);c=(MtHookCtx){0};c.x[0]=O;c.x[MT_REG_SP]=STACK-0x100;combined_reset(&c,true,false);combined_reset(&c,true,true);assert(!incidents[0][0].present);
    prepare();c=(MtHookCtx){0};c.x[0]=O;c.x[MT_REG_SP]=STACK;combined_reset(&c,true,false);c.x[MT_REG_SP]++;combined_reset(&c,true,true);assert(!owner_at(O)->reset_known&&!incidents[0][0].present);
    prepare();packet_at(PACKET,false)->id++;c=read_context();invoke(CA_READ_PRE,&c);assert(!reading.valid&&!warnings);
    prepare();put(PACKET+0x40,99,8);c=read_context();invoke(CA_READ_PRE,&c);assert(!reading.valid&&!warnings);
    prepare();put(SOURCE+0x20,77,8);c=(MtHookCtx){0};c.x[0]=SOURCE;c.x[25]=PACKET+0x30;combined_command(&c,9);assert(!command_at(PACKET+0x30));
    prepare();c=(MtHookCtx){0};c.x[19]=CONTEXT;invoke(CA_SOURCE_CLEAR,&c);c.x[0]=SOURCE;c.x[25]=PACKET+0x30;combined_command(&c,9);assert(!command_at(PACKET+0x30));
    prepare();view_at(V,false)->created=false;c=(MtHookCtx){0};c.x[0]=V;invoke(CA_VIEW_DESTROY,&c);read_all();assert(!incidents[3][0].present);
    prepare();detailed=false;combined_frame(100);assert(!atomic_load(&enabled));detailed=true;combined_frame(101);assert(!view_at(V,false)->created);read_all();assert(!incidents[3][0].present);
    prepare();MtHookCtx original=read_context();atomic_flag_test_and_set(&guard);read_event(&original,0);atomic_flag_clear(&guard);assert(atomic_load(&loss)>0&&!memcmp(&original,&(MtHookCtx){.x={[MT_REG_SP]=STACK,[30]=BASE+0x1f65878,[2]=W,[20]=PACKET+0x30,[21]=PACKET}},sizeof original));
    combined_dump("synthetic");assert(!guest_writes&&!guest_calls);
    printf("Combined recorder storage (main tables, excluding TLS/stack): %llu bytes\n",U(sizeof owners+sizeof slots+sizeof views+sizeof candidates+sizeof commands+sizeof packets+sizeof nodes+sizeof bundles+sizeof batches+sizeof history+sizeof incidents));
    puts("Combined audit: unrelated creation pressure cannot consume protected map records; evicted creation gets a labelled association interval; staged transfer/link/reader/detach; reset/admission, slot rewrite, delete/rebirth, view teardown/recreation and attempted/completed reads; unknown evidence stays unknown; no dead-view reads or guest mutation: PASS");
    return 0;
}
