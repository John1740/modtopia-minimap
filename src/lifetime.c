/* SPDX-License-Identifier: MIT */
/* Bounded texture ownership tracking. No guest writes, dispatch or crash injection.
   Bounded history; stale/ambiguous attribution is explicitly labelled. */
#include "lifetime.h"
#include "game_layout.h"
#include "overlay.h"
#include "native_cache.h"
#include "combined.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define U(v) ((unsigned long long)(v))
typedef struct {uint64_t token,payload,manager,descriptor;uint32_t type;unsigned wrapper_ok,source_ok,descriptor_ok;} Texture;
typedef struct {uint64_t address,generation,resets;} Owner;
typedef struct {uint64_t owner,address,frame,first[2];} Request;
typedef struct {uint64_t sequence,frame,owner,request,generation,count,capacity,index,asset_key;unsigned map;bool texture_snapshot;Texture texture;} Bind;
typedef struct {uint64_t address,token,frame,context,root,copy_from,serial,header[2];unsigned depth,geometry;Bind bind;} Command;
typedef struct {uint64_t frame,owner,generation,kind,count;} Reset;
typedef struct {uint64_t frame,batch,index,record,token,result,output,binding_record,generation_now,expected_manager,root,copy_from;unsigned depth,output_ok,command_match,bind_known,payload_changed,descriptor_changed;Bind bind;Texture texture;} Sample;
static const MtHost *host;static MtMod *self;static uint64_t base;
static atomic_bool enabled,detailed;static atomic_uint_fast64_t frame_now,missed;
static atomic_flag guard=ATOMIC_FLAG_INIT;
static Owner owners[32];static Request requests[128];static Bind binds[128];static Command commands[1024];
static Reset resets[16];static Sample samples[2][16];
static uint64_t warning_frame;
static uint64_t sequence,bind_count,lookup_count,match_count,reset_count,owner_overflow;
static atomic_uint notice_pending;
static bool real_notified;static uint64_t guard_real,guard_failed,guard_last_warning;
static int guard_draw(MtHookCtx *);
static uint64_t command_serial,copy_hits[2],copy_misses[2],copy_evictions,exact_matches;
static unsigned reset_next,sample_next[2];
static _Thread_local struct {uint64_t owner,request,stack,frame;bool map;} consuming;
static _Thread_local struct {uint64_t stack,batch,frame,record,token,root,copy_from;unsigned depth,match;Bind bind;} rendering;
static bool rd(uint64_t a,void *v,size_t n){return a&&n<=UINT64_MAX-a&&host->mem_read(a,v,n)==MT_OK;}
static uint64_t ptr(uint64_t a){uint64_t v=0;rd(a,&v,8);return v;}
static bool lock(void){if(!atomic_flag_test_and_set_explicit(&guard,memory_order_acquire))return true;atomic_fetch_add(&missed,1);return false;}
static void unlock(void){atomic_flag_clear_explicit(&guard,memory_order_release);}
/* Four-way bounded history; callers hold guard. Never turn a collision into
   attribution. A miss remains explicitly unknown. */
static unsigned command_bucket(uint64_t a){return (unsigned)(((a>>5)^(a>>17))&255)*4;}
static Command *command_find(uint64_t a){unsigned first=command_bucket(a);for(unsigned i=0;i<4;++i)if(commands[first+i].address==a)return &commands[first+i];return NULL;}
static void command_store(Command c){
    unsigned first=command_bucket(c.address),slot=first;
    for(unsigned i=0;i<4;++i){unsigned j=first+i;if(commands[j].address==c.address||!commands[j].address){slot=j;break;}if(commands[j].serial<commands[slot].serial)slot=j;}
    if(commands[slot].address&&commands[slot].address!=c.address)++copy_evictions;
    c.serial=++command_serial;commands[slot]=c;
}
/* Caller holds guard; never recycle owner identities silently. */
static Owner *owner_at(uint64_t a,bool create){
    if(!a)return NULL;
    for(unsigned i=0;i<32;++i)if(owners[i].address==a)return &owners[i];
    if(create){for(unsigned i=0;i<32;++i)if(!owners[i].address){owners[i].address=a;return &owners[i];}++owner_overflow;}
    return NULL;
}
static Texture texture_at(uint64_t token){
    Texture t={.token=token};uint64_t raw[3]={0};
    t.wrapper_ok=rd(token,raw,sizeof raw);if(!t.wrapper_ok)return t;
    t.type=(uint32_t)raw[0];t.payload=raw[1];t.manager=raw[2];
    if(t.type==0){t.descriptor=t.payload;t.source_ok=1;}
    else if(t.type==1&&t.payload<=UINT64_MAX-0x10){t.descriptor=t.payload+0x10;t.source_ok=1;}
    else if(t.type==2&&t.payload&&t.payload<=UINT64_MAX-0x38)t.source_ok=rd(t.payload+0x38,&t.descriptor,8);
    unsigned char raw_descriptor[0x48];
    t.descriptor_ok=rd(t.descriptor,raw_descriptor,sizeof raw_descriptor);return t;
}
void lifetime_init(const MtHost *h,MtMod *m,uint64_t b){
    host=h;self=m;base=b;warning_frame=UINT64_MAX;sequence=bind_count=lookup_count=match_count=reset_count=owner_overflow=0;reset_next=0;
    atomic_store(&notice_pending,0);real_notified=false;guard_real=guard_failed=0;atomic_store(&detailed,false);guard_last_warning=UINT64_MAX;
    command_serial=copy_evictions=exact_matches=0;memset(copy_hits,0,sizeof copy_hits);memset(copy_misses,0,sizeof copy_misses);
    memset(owners,0,sizeof owners);memset(requests,0,sizeof requests);memset(binds,0,sizeof binds);memset(commands,0,sizeof commands);
    memset(resets,0,sizeof resets);memset(samples,0,sizeof samples);memset(sample_next,0,sizeof sample_next);
    memset(&consuming,0,sizeof consuming);memset(&rendering,0,sizeof rendering);
    atomic_store(&enabled,false);atomic_store(&frame_now,0);atomic_store(&missed,0);atomic_flag_clear(&guard);
}
void lifetime_frame(uint64_t f){
    atomic_store(&frame_now,f);atomic_store(&enabled,true);
    bool active=host->config_bool(self,"extended_log")!=0;
    bool was=atomic_exchange(&detailed,active);
    if(was&&!active&&lock()){memset(samples,0,sizeof samples);memset(sample_next,0,sizeof sample_next);unlock();}
    if(atomic_exchange(&notice_pending,0)&&!real_notified){
        real_notified=true;
        if(MT_HOST_HAS(host,notify)&&host->notify)
            host->notify(self,"Minimap skipped an invalid draw. Please send John the current game log before restarting.",12.0);
    }
}
void lifetime_queue(uint64_t owner,uint64_t address,uint64_t description){
    if(!atomic_load(&enabled))return;
    Request r={.owner=owner,.address=address,.frame=atomic_load(&frame_now)};
    if(!rd(description,r.first,sizeof r.first)||!lock())return;
    owner_at(owner,true);requests[(address>>4)&127]=r;unlock();
}
void lifetime_consume(MtHookCtx *ctx){
    consuming.map=false;if(!atomic_load(&enabled))return;
    uint64_t owner=host->reg_get(ctx,0),address=host->reg_get(ctx,1),first[2]={0},f=atomic_load(&frame_now);
    if(!rd(address,first,sizeof first)||!lock())return;
    Request r=requests[(address>>4)&127];unlock();
    if(r.owner==owner&&r.address==address&&f-r.frame<=3&&!memcmp(r.first,first,sizeof first)){
        consuming.owner=owner;consuming.request=address;consuming.frame=f;consuming.stack=host->reg_get(ctx,MT_REG_SP);consuming.map=true;
    }
}
int lifetime_hook(MtHookCtx *ctx,void *user){
    if(!atomic_load(&enabled))return MT_CONTINUE;
    unsigned kind=(unsigned)(uintptr_t)user;
    if(kind==7||kind==9||kind==10||kind==11)combined_command(ctx,kind);
    uint64_t f=atomic_load(&frame_now),sp=host->reg_get(ctx,MT_REG_SP);
    if(kind==12)return guard_draw(ctx);
    if(kind==4){
        native_cache_bind(ctx);
        uint64_t owner=host->reg_get(ctx,20),request=host->reg_get(ctx,19),token=host->reg_get(ctx,1);
        if(!lock())return MT_CONTINUE;Owner *o=owner_at(owner,false);uint64_t generation=o?o->generation:0;unlock();if(!o)return MT_CONTINUE;
        Bind b={.frame=f,.owner=owner,.request=request,.generation=generation,.index=UINT64_MAX};
        /* Guard provenance is always recorded. Full texture/count snapshots
           explain incidents but are not used to admit or reject a draw. */
        b.texture.token=token;b.asset_key=ptr(request+8);
        if(atomic_load_explicit(&detailed,memory_order_relaxed)){
            b.texture=texture_at(token);b.texture_snapshot=true;b.count=ptr(owner+0x2cb0);b.capacity=ptr(owner+0x2cb8);uint64_t cache=ptr(owner+0x2ca8);
            b.index=cache&&token>=cache&&(token-cache)%32==0?(token-cache)/32:UINT64_MAX;
        }
        b.map=consuming.map&&consuming.owner==owner&&consuming.request==request&&consuming.frame==f&&sp<=UINT64_MAX-0xb0&&sp+0xb0==consuming.stack;
        combined_bind(ctx,b.map!=0);
        if(!lock())return MT_CONTINUE;b.sequence=++sequence;++bind_count;binds[(token>>5)&127]=b;unlock();
    }else if(kind==5||kind==6){
        uint64_t a=host->reg_get(ctx,kind==5?19:0),count=0;bool detail=atomic_load_explicit(&detailed,memory_order_relaxed);if(detail)count=ptr(a+0x2cb0);
        if(!lock())return MT_CONTINUE;Owner *o=owner_at(a,false);
        if(o){++o->generation;++o->resets;++reset_count;if(detail)resets[reset_next++%16]=(Reset){.frame=f,.owner=a,.generation=o->generation,.kind=kind,.count=count};}unlock();
    }else if(kind==7){
        uint64_t address=host->reg_get(ctx,8),token=host->reg_get(ctx,19);
        uint64_t header[2]={0};if(!rd(address,header,sizeof header)||(uint32_t)header[0]!=5||header[1]!=token)return MT_CONTINUE;
        if(!lock())return MT_CONTINUE;Bind b=binds[(token>>5)&127];
        Command *old=command_find(address);if(old)memset(old,0,sizeof *old);
        if(b.texture.token==token&&f-b.frame<=3){Command c={.address=address,.token=token,.frame=f,.root=address,.context=host->reg_get(ctx,21),.bind=b};memcpy(c.header,header,sizeof header);command_store(c);}
        unlock();
    }else if(kind==11){
        uint64_t address=host->reg_get(ctx,8),context=host->reg_get(ctx,19),header[2]={0};
        if(!consuming.map||consuming.frame!=f||sp>UINT64_MAX-0x140||sp+0x140!=consuming.stack||
           ptr(sp+0x70)!=base+G->lifetime_consume_caller||ptr(ptr(consuming.owner+0xb8)+8)!=context||
           !rd(address,header,sizeof header)||(uint32_t)header[0]!=0)return MT_CONTINUE;
        uint64_t token=ptr(context+0x418);
        if(!lock())return MT_CONTINUE;Bind b=binds[(token>>5)&127];
        Command *old=command_find(address);if(old)memset(old,0,sizeof *old);
        if(b.map&&b.owner==consuming.owner&&b.request==consuming.request&&b.frame==f&&b.texture.token==token){
            Command c={.address=address,.token=token,.frame=f,.root=address,.context=context,.bind=b,.geometry=1};
            memcpy(c.header,header,sizeof header);command_store(c);
        }unlock();
    }else if(kind==9||kind==10){
        /* Both hooks run immediately before a verified, unconditional0x60-byte
           copy. No reads of the not-yet-written destination are needed. */
        uint64_t source=host->reg_get(ctx,kind==9?0:11),dest=host->reg_get(ctx,kind==9?25:16),header[2]={0};
        if(!dest||source==dest||!rd(source,header,sizeof header))return MT_CONTINUE;
        if(!lock())return MT_CONTINUE;Command *found=command_find(source);Command c=found?*found:(Command){0};
        Command *old=command_find(dest);if(old)memset(old,0,sizeof *old);
        if((uint32_t)header[0]==5||(uint32_t)header[0]==0){
            unsigned branch=kind-9;
            if(c.address==source&&f-c.frame<=3&&c.depth<16&&!memcmp(c.header,header,sizeof header)){
                c.address=dest;c.copy_from=source;c.frame=f;++c.depth;command_store(c);++copy_hits[branch];
            }else ++copy_misses[branch];
        }
        unlock();
    }else if(kind==8){
        memset(&rendering,0,sizeof rendering);rendering.frame=f;rendering.stack=sp;rendering.batch=host->reg_get(ctx,21);rendering.token=host->reg_get(ctx,8);
        uint64_t data=host->reg_get(ctx,20),off=host->reg_get(ctx,26);if(data>UINT64_MAX-off)return MT_CONTINUE;rendering.record=data+off;
        uint64_t header[2]={0};if(!rd(rendering.record,header,sizeof header))return MT_CONTINUE;
        if(!lock())return MT_CONTINUE;Command *found=command_find(rendering.record);Command c=found?*found:(Command){0};
        if(!c.geometry&&c.address==rendering.record&&c.token==rendering.token&&f-c.frame<=3&&!memcmp(c.header,header,sizeof header)){rendering.match=1;rendering.bind=c.bind;rendering.root=c.root;rendering.copy_from=c.copy_from;rendering.depth=c.depth;}
        else {Bind b=binds[(rendering.token>>5)&127];if(b.texture.token==rendering.token&&f-b.frame<=3){rendering.match=2;rendering.bind=b;}}
        unlock();
    }
    return MT_CONTINUE;
}
static void log_sample(const Sample *s){
    char line[1500];const Texture *t=&s->texture;const Bind *b=&s->bind;
    snprintf(line,sizeof line,"LifetimeTrace lookup frame=%llu batch=%llx index=%llu record=%llx token=%llx type=%u wrapper_ok=%u payload=%llx manager=%llx source_ok=%u descriptor=%llx descriptor_ok=%u expected_manager=%llx native_output=%llx output_ok=%u native_result=%llx binding_record=%llx match=%u known=%u map=%u owner=%llx request=%llx bind_seq=%llu bind_frame=%llu generation=%llu generation_now=%llu cache_count=%llu capacity=%llu cache_index=%llu created_payload=%llx created_descriptor=%llx bind_texture_snapshot=%u payload_changed=%u descriptor_changed=%u root=%llx copy_from=%llx copy_depth=%u asset_key=%llx",
      U(s->frame),U(s->batch),U(s->index),U(s->record),U(s->token),t->type,t->wrapper_ok,U(t->payload),U(t->manager),t->source_ok,U(t->descriptor),t->descriptor_ok,U(s->expected_manager),U(s->output),s->output_ok,U(s->result),U(s->binding_record),s->command_match,s->bind_known,b->map,U(b->owner),U(b->request),U(b->sequence),U(b->frame),U(b->generation),U(s->generation_now),U(b->count),U(b->capacity),U(b->index),U(b->texture.payload),U(b->texture.descriptor),b->texture_snapshot,s->payload_changed,s->descriptor_changed,U(s->root),U(s->copy_from),s->depth,U(b->asset_key));
    host->log(self,MT_LOG_INFO,line);
}
void lifetime_lookup(MtHookCtx *ctx){
    if(!atomic_load(&detailed))return;
    uint64_t sp=host->reg_get(ctx,MT_REG_SP),f=atomic_load(&frame_now);
    Sample s={.frame=f,.batch=host->reg_get(ctx,21),.index=host->reg_get(ctx,27),.result=host->reg_get(ctx,0)};
    uint64_t data=host->reg_get(ctx,20),off=host->reg_get(ctx,26);if(data<=UINT64_MAX-off)s.record=data+off;
    rd(sp+0x48,&s.token,8);rd(sp+0x40,&s.output,8);s.texture=texture_at(s.token);
    unsigned char native_descriptor[0x48];s.output_ok=rd(s.output,native_descriptor,sizeof native_descriptor);
    uint64_t parent=ptr(s.batch+8);s.expected_manager=parent?ptr(parent+0xd8):0;
    if(rendering.stack==sp&&rendering.batch==s.batch&&rendering.frame==f&&rendering.token==s.token){s.binding_record=rendering.record;s.command_match=rendering.match;s.bind=rendering.bind;s.root=rendering.root;s.copy_from=rendering.copy_from;s.depth=rendering.depth;}
    s.bind_known=s.command_match!=0&&s.bind.sequence!=0;
    if(s.bind_known&&s.bind.texture_snapshot){s.payload_changed=s.texture.payload!=s.bind.texture.payload;s.descriptor_changed=s.texture.descriptor!=s.bind.texture.descriptor;}
    if(!lock())return;Owner *o=owner_at(s.bind.owner,false);s.generation_now=o?o->generation:UINT64_MAX;
    ++lookup_count;if(s.bind_known&&s.bind.map){++match_count;if(s.command_match==1)++exact_matches;}
    unsigned bucket=s.bind_known&&s.bind.map?1:0;samples[bucket][sample_next[bucket]++%16]=s;unlock();
    /* Only a nonnull output which native code claims succeeded is suspicious.
       Failed lookups and native NULL fallback remain normal observations. */
    if((s.result&255)&&s.output&&!s.output_ok){
        if(!lock())return;bool emit=warning_frame==UINT64_MAX||f-warning_frame>=120;if(emit)warning_frame=f;unlock();if(!emit)return;
        host->log(self,MT_LOG_WARN,"LifetimeTrace unreadable-descriptor-before-render; observed only, no marker was rejected");log_sample(&s);lifetime_dump("unreadable-native-output-before-render");
    }
}
void lifetime_dump(const char *reason){
    Sample ss[2][16];Reset rr[16];uint64_t bc,lc,mc,rc,of,ch[2],cm[2],ev,ex,gr,gf;
    if(!lock())return;memcpy(ss,samples,sizeof ss);memcpy(rr,resets,sizeof rr);bc=bind_count;lc=lookup_count;mc=match_count;rc=reset_count;of=owner_overflow;memcpy(ch,copy_hits,sizeof ch);memcpy(cm,copy_misses,sizeof cm);ev=copy_evictions;ex=exact_matches;gr=guard_real;gf=guard_failed;unlock();
    char line[400];snprintf(line,sizeof line,"LifetimeTrace summary reason=%s base=%llx binds=%llu lookups=%llu map_matches=%llu resets=%llu missed=%llu owner_overflow=%llu; match1=exact-command match2=recent-token-only; changes are observations, not proof of corruption",reason,U(base),U(bc),U(lc),U(mc),U(rc),U(atomic_load(&missed)),U(of));host->log(self,MT_LOG_INFO,line);
    snprintf(line,sizeof line,"LifetimeTrace copies virtual_hits=%llu raw_hits=%llu virtual_misses=%llu raw_misses=%llu evictions=%llu exact_map_matches=%llu; roots and depth track copy lineage",U(ch[0]),U(ch[1]),U(cm[0]),U(cm[1]),U(ev),U(ex));host->log(self,MT_LOG_INFO,line);
    snprintf(line,sizeof line,"MinimapGuard summary rejected=%llu register_failures=%llu coverage=verified-gameplay-rectangles tracing_required=0",U(gr),U(gf));host->log(self,MT_LOG_INFO,line);
    if(!atomic_load(&detailed))return;
    for(unsigned i=0;i<16;++i)if(rr[i].owner){snprintf(line,sizeof line,"LifetimeTrace reset frame=%llu owner=%llx generation=%llu kind=%llu previous_count=%llu",U(rr[i].frame),U(rr[i].owner),U(rr[i].generation),U(rr[i].kind),U(rr[i].count));host->log(self,MT_LOG_INFO,line);}
    for(unsigned k=0;k<2;++k)for(unsigned i=0;i<16;++i)if(ss[k][i].token)log_sample(&ss[k][i]);
}

/* No per-draw work or GPU state has begun at this verified dispatch site.
   Set scratch opcode to8 and let native cmp/b.hi advance normally. */
static int guard_draw(MtHookCtx *ctx){
    if((uint32_t)host->reg_get(ctx,8)!=0)return MT_CONTINUE;
    uint64_t f=atomic_load(&frame_now),sp=host->reg_get(ctx,MT_REG_SP),batch=host->reg_get(ctx,21);
    uint64_t data=host->reg_get(ctx,20),offset=host->reg_get(ctx,26),record,header[2]={0},token=0;
    if(data>UINT64_MAX-offset)return MT_CONTINUE;record=data+offset;
    if(!rd(record,header,sizeof header)||(uint32_t)header[0]!=0||!rd(sp+0x48,&token,8))return MT_CONTINUE;
    if(!lock())return MT_CONTINUE;Command *found=command_find(record);Command c=found?*found:(Command){0};
    Owner *o=owner_at(c.bind.owner,false);bool generation_ok=o&&o->generation==c.bind.generation;unlock();
    if(!c.geometry||!c.bind.map||c.address!=record||c.token!=token||f-c.frame>3||
       memcmp(header,c.header,sizeof header)||!generation_ok||!overlay_guard_allowed(c.bind.owner)||
       rendering.match!=1||rendering.bind.owner!=c.bind.owner||rendering.bind.generation!=c.bind.generation||
       rendering.stack!=sp||rendering.batch!=batch||rendering.frame!=f||rendering.token!=token)return MT_CONTINUE;
    uint64_t parent=ptr(batch+8),manager=parent?ptr(parent+0xd8):0;uint32_t active=0;
    if(!manager||!rd(manager+8,&active,4)||!active)return MT_CONTINUE;
    Texture t=texture_at(token);const char *reason=NULL;
    if(!t.wrapper_ok)reason="unreadable-wrapper";
    else {
        /* Native rejects mismatched manager/unknown type without using payload. */
        if(t.manager!=manager||t.type>2)return MT_CONTINUE;
        if(t.type==2){unsigned char uv[0x18];
            if(!t.payload||t.payload>UINT64_MAX-0x38||!rd(t.payload+0x18,uv,sizeof uv)||!t.source_ok)reason="unreadable-view";
        }
        if(!reason&&t.descriptor&&!t.descriptor_ok)reason="unreadable-descriptor";
        if(!reason&&!t.descriptor)return MT_CONTINUE; /* Native NULL fallback. */
    }
    if(!reason)return MT_CONTINUE;
    int result=host->reg_set(ctx,8,8);
    bool emit=true;if(lock()){
        if(result!=MT_OK)++guard_failed;else ++guard_real;
        emit=result!=MT_OK||guard_last_warning==UINT64_MAX||f-guard_last_warning>=120;
        if(emit)guard_last_warning=f;unlock();
    }
    if(result==MT_OK)atomic_store(&notice_pending,1);
    if(emit){
        char line[900];snprintf(line,sizeof line,"MinimapGuard incident frame=%llu reason=%s skip_succeeded=%d reg_result=%d record=%llx binding=%llx token=%llx owner=%llx request=%llx asset_key=%llx root=%llx copy_from=%llx depth=%u bind_seq=%llu generation=%llu current_payload=%llx current_descriptor=%llx current_manager=%llx expected_manager=%llx",
            U(f),reason,result==MT_OK,result,U(record),U(rendering.record),U(token),U(c.bind.owner),U(c.bind.request),U(c.bind.asset_key),U(c.root),U(c.copy_from),c.depth,U(c.bind.sequence),U(c.bind.generation),U(t.payload),U(t.descriptor),U(t.manager),U(manager));host->log(self,MT_LOG_WARN,line);
        if(atomic_load(&detailed)){
        Sample s={.frame=f,.batch=batch,.index=host->reg_get(ctx,27),.record=record,.token=token,.binding_record=rendering.record,.command_match=1,.bind_known=1,.bind=c.bind,.texture=t,.root=c.root,.copy_from=c.copy_from,.depth=c.depth,.expected_manager=manager,.generation_now=c.bind.generation};
        s.payload_changed=c.bind.texture_snapshot&&t.payload!=c.bind.texture.payload;s.descriptor_changed=c.bind.texture_snapshot&&t.descriptor!=c.bind.texture.descriptor;log_sample(&s);
        uint64_t raw[8]={0};unsigned readable=rd(t.payload,raw,sizeof raw);
        snprintf(line,sizeof line,"MinimapGuard view ptr=%llx readable=%u words=%llx,%llx,%llx,%llx,%llx,%llx,%llx,%llx",U(t.payload),readable,U(raw[0]),U(raw[1]),U(raw[2]),U(raw[3]),U(raw[4]),U(raw[5]),U(raw[6]),U(raw[7]));host->log(self,MT_LOG_INFO,line);
        }
        lifetime_dump("guard-incident");
        native_cache_dump("texture-guard-incident");
        combined_dump("texture-guard-incident");
    }
    return MT_CONTINUE;
}
