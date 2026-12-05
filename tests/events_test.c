/* SPDX-License-Identifier: MIT */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../src/events.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
struct MtHookCtx{uint64_t x[34];};
static MtHookFn callbacks[7];static void *users[7];static unsigned registered,calls,kind_value;
static bool flag;static uint64_t group_value,stack_value;
static const char *refused;
void combined_work(bool start,uint64_t group,uint64_t sp){++calls;flag=start;group_value=group;stack_value=sp;}
void combined_reset(MtHookCtx *c,bool direct,bool after){(void)c;assert(after);++calls;flag=direct;}
void combined_widget(MtHookCtx *c,unsigned type){(void)c;++calls;kind_value=type;}
static uint64_t get(MtHookCtx *c,int r){return c->x[r];}
static int hook(MtMod *m,const char *name,MtHookFn cb,void *user){(void)m;if(refused&&!strcmp(refused,name))return MT_ERR_UNKNOWN;assert(registered<7);callbacks[registered]=cb;users[registered++]=user;return MT_OK;}
int main(void){
    MtHost h={.reg_get=get,.hook=hook};assert(events_init(&h,NULL)==MT_OK&&registered==7);
    MtHookCtx c={0};c.x[0]=0x1234;c.x[19]=0x5678;c.x[MT_REG_SP]=0x9000;MtHookCtx before=c;
    callbacks[0](&c,users[0]);assert(flag&&group_value==0x1234&&stack_value==0x9000);
    callbacks[1](&c,users[1]);assert(!flag&&group_value==0x5678);
    callbacks[2](&c,users[2]);assert(flag);callbacks[3](&c,users[3]);assert(!flag);
    static const unsigned types[]={0x9f,0x9d,0xc6};for(unsigned i=4;i<7;++i){callbacks[i](&c,users[i]);assert(kind_value==types[i-4]);}
    assert(calls==7&&!memcmp(&c,&before,sizeof c));registered=0;refused="ord_worker_start";assert(events_init(&h,NULL)==MT_ERR_UNKNOWN&&!registered);
    puts("Event bridge: exact work/reset/widget routing, read-only registers and hook refusal: PASS");return 0;
}
