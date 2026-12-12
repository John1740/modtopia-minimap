/* SPDX-License-Identifier: MIT
   Relax only the layer comparison for a correlated Pokemon marker. The native
   spatial helper still executes its exploration checks and normal return path. */
#include "levels.h"
#include "game_layout.h"
#include "overlay.h"
#include "support.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#define U(x) ((unsigned long long)(x))
typedef struct {uint64_t stack,widget,id;uint16_t handle;bool valid;} Actor;
typedef struct {uint64_t stack,widget,map,id;uint16_t handle;bool valid;} Marker;
static const MtHost *host;static MtMod *self;static uint64_t base;
static _Thread_local Actor actor;
static _Thread_local Marker marker;
static atomic_uint_fast64_t candidates,matched,cross_layer,changed,failures,declined;
static atomic_bool warned;
static bool rd(uint64_t a,void *v,size_t n){return a&&n<=UINT64_MAX-a&&host->mem_read(a,v,n)==MT_OK;}
void levels_init(const MtHost *h,MtMod *m,uint64_t b){host=h;self=m;base=b;actor=(Actor){0};marker=(Marker){0};
 atomic_store(&candidates,0);atomic_store(&matched,0);atomic_store(&cross_layer,0);atomic_store(&changed,0);atomic_store(&failures,0);atomic_store(&declined,0);atomic_store(&warned,false);}
void levels_actor(MtHookCtx *ctx,uint64_t widget,uint16_t handle,bool allowed){
 actor=(Actor){.stack=host->reg_get(ctx,MT_REG_SP),.widget=widget,.id=host->reg_get(ctx,19),.handle=handle,.valid=allowed};
}
void levels_entry(MtHookCtx *ctx){
 marker=(Marker){0};Actor a=actor;actor.valid=false;
 if(!a.valid||host->reg_get(ctx,30)!=base+G->levels_return_a)return;
 uint64_t sp=host->reg_get(ctx,MT_REG_SP),arg=host->reg_get(ctx,0),map_ref=0,map=0,widget=0;uint16_t handle=0;
 if(sp<0x110||sp>UINT64_MAX-0xc||sp!=a.stack||host->reg_get(ctx,19)!=a.id||
    arg>UINT64_MAX-8||!rd(sp+0xc,&handle,2)||handle!=a.handle||
    !rd(arg,&map_ref,8)||!rd(map_ref,&map,8)||!rd(arg+8,&widget,8)||
    !map||widget!=a.widget||!overlay_pokemon_levels_allowed(widget))return;
 marker=(Marker){.stack=sp,.widget=widget,.map=map,.id=a.id,.handle=handle,.valid=true};atomic_fetch_add(&candidates,1);
}
int levels_hook(MtHookCtx *ctx,void *user){
 (void)user;Marker m=marker;marker.valid=false; /* one spatial comparison per helper invocation */
 if(!m.valid)return MT_CONTINUE;
 uint64_t sp=host->reg_get(ctx,MT_REG_SP),saved_return=0;uint8_t area=0,selected=0;
 if(sp>UINT64_MAX-0x110||sp+0x110!=m.stack||host->reg_get(ctx,19)!=m.map||
    host->reg_get(ctx,20)!=m.stack-0x68||host->reg_get(ctx,30)!=base+G->levels_return_b||
    !rd(sp+8,&saved_return,8)||saved_return!=base+G->levels_saved_return||
    m.map>UINT64_MAX-0xd||!rd(m.map+0xc,&area,1)||!rd(m.map+0xd,&selected,1)||
    host->reg_get(ctx,8)!=selected||!overlay_pokemon_levels_allowed(m.widget)){
  atomic_fetch_add(&declined,1);return MT_CONTINUE;
 }
 atomic_fetch_add(&matched,1);uint64_t actual=host->reg_get(ctx,0)&255;
 if(actual==selected)return MT_CONTINUE;
 if((area!=3&&area!=5)||(selected!=1&&selected!=2)||(actual!=1&&actual!=2)){
  atomic_fetch_add(&declined,1);return MT_CONTINUE;
 }
 atomic_fetch_add(&cross_layer,1);
 /* CMP w8,w0,uxtb is the hooked original instruction. Matching its scratch
    operand bypasses only this rejection. Keep w0 (the actor's layer) intact:
    native exploration lookup later packs that value into its cell query. */
 if(host->reg_set(ctx,8,actual)==MT_OK)atomic_fetch_add(&changed,1);
 else {atomic_fetch_add(&failures,1);if(!atomic_exchange(&warned,true))
  host->log(self,MT_LOG_WARN,"PokemonLevels: host refused the layer comparison override; original filtering retained.");}
 return MT_CONTINUE;
}
void levels_dump(void){char line[650];snprintf(line,sizeof line,
 "PokemonLevels candidates=%llu matched=%llu cross_layer=%llu overrides=%llu register_failures=%llu declined=%llu; scoped Pokemon helpers only; native exploration checks and actor layer preserved; no terrain/player-layer changes",
 U(atomic_load(&candidates)),U(atomic_load(&matched)),U(atomic_load(&cross_layer)),U(atomic_load(&changed)),U(atomic_load(&failures)),U(atomic_load(&declined)));host->log(self,MT_LOG_INFO,line);}

void levels_health(void){support_observe(SUPPORT_LEVEL_WRITE,atomic_load(&failures),0,0);}
