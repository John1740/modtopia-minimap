/* SPDX-License-Identifier: MIT */
/* Exercises the real prototype callbacks with an isolated fake host. No game. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <modtopia/modtopia.h>
struct MtHookCtx {uint64_t x[34];};
#include "../src/native_cache.c"
static unsigned char memory[0x10000];
static const uint64_t owner_addr=0x100000, image_base=0x7100000000ULL;
static int outcome,failreg=-1,failwrite;
static unsigned calls,logs,view_reads;
static bool extended;
static uint64_t callback_value;
void combined_admit(uint64_t o,uint64_t r,uint64_t s,bool a){(void)o;(void)r;(void)s;(void)a;}
void lifetime_dump(const char *s){(void)s;}
void trace_dump(const char *s){(void)s;}
static int read_mem(uint64_t a,void *out,size_t n){
    if(a>=owner_addr+0x1800&&a<owner_addr+0x1c00)++view_reads;
    if(a>=owner_addr&&a-owner_addr<=sizeof memory&&n<=sizeof memory-(a-owner_addr)){memcpy(out,memory+a-owner_addr,n);return MT_OK;}
    if(a==image_base+0x36d6ef0&&n==8){memcpy(out,&callback_value,8);return MT_OK;}
    if(a==0x200000&&n==4){uint32_t t=0x35;memcpy(out,&t,4);return MT_OK;}
    return MT_ERR_FAULT;
}
static int write_mem(uint64_t a,const void *in,size_t n){
    if(failwrite)return MT_ERR_FAULT;
    if(a>=owner_addr&&a-owner_addr<=sizeof memory&&n<=sizeof memory-(a-owner_addr)){memcpy(memory+a-owner_addr,in,n);return MT_OK;}return MT_ERR_FAULT;
}
static uint64_t get(MtHookCtx *c,int r){return c->x[r];}
static int set(MtHookCtx *c,int r,uint64_t v){if(r==failreg)return MT_ERR_STATE;c->x[r]=v;return MT_OK;}
static void log_message(MtMod *m,int level,const char *s){(void)m;(void)level;(void)s;++logs;}
static int config(MtMod *m,const char *key){(void)m;(void)key;return extended;}
static int guest(uint64_t a,MtCall *c){
    ++calls;assert(a==image_base+0x1121ee8&&c->x[2]==EXPANDED_SIZE&&allocating);
    MtHookCtx nested={0};nested.x[30]=image_base+0x1031d10;
    assert(allocation(&nested,NULL)==MT_CONTINUE);
    if(outcome==1){c->x[0]=0;return MT_OK;}
    if(outcome==2)return MT_ERR_STATE;
    c->x[0]=owner_addr;return MT_OK;
}
static MtHost fake;
static void reset_test(void){
    memset(names,0,sizeof names);memset(memory,0,sizeof memory);memset(canvases,0,sizeof canvases);memset(history,0,sizeof history);
    fake=(MtHost){.size=sizeof fake,.api_version=6,.mem_read=read_mem,.mem_write=write_mem,.reg_get=get,.reg_set=set,.call_guest=guest,.log=log_message,.config_bool=config};
    host=&fake;self=NULL;base=image_base;outcome=0;failreg=-1;failwrite=0;calls=logs=view_reads=0;extended=false;atomic_store(&detailed,false);callback_value=0;
    pending_owner=0;pending_header=false;allocating=false;serial=0;next_history=0;
    atomic_store(&disable_expansion,false);atomic_store(&attempts,0);atomic_store(&enlarged,0);atomic_store(&fallbacks,0);atomic_store(&quarantined,0);atomic_store(&skips,0);atomic_store(&losses,0);atomic_store(&notice,false);atomic_store(&incident_pending,false);atomic_flag_clear(&guard);
}
static MtHookCtx factory(void){MtHookCtx c={0};c.x[0]=0x900000;c.x[1]=3;c.x[2]=ORIGINAL_SIZE;c.x[3]=16;c.x[4]=0x200000;c.x[30]=image_base+0x1031d10;return c;}
static void commit_header(MtHookCtx *h){uint64_t data[3]={h->x[0],0,h->x[8]};memcpy(memory+0x2ca8,data,sizeof data);MtHookCtx done={0};done.x[19]=owner_addr;constructed(&done,NULL);}
static MtHookCtx header_context(void){MtHookCtx c={0};c.x[19]=owner_addr+0x2ca8;c.x[0]=owner_addr+0x2cc0;c.x[8]=100;return c;}
int main(void){
    reset_test();MtHookCtx a=factory();uint64_t original[34];memcpy(original,a.x,sizeof original);
    assert(allocation(&a,NULL)==MT_HANDLED&&calls==1&&a.x[0]==owner_addr);
    for(unsigned i=1;i<34;++i)assert(a.x[i]==original[i]);
    MtHookCtx h=header_context();assert(header(&h,NULL)==MT_CONTINUE&&h.x[0]==owner_addr+TAIL&&h.x[8]==CAPACITY);
    for(unsigned i=0;i<CAPACITY;++i){uint32_t type;uint16_t flags;memcpy(&type,memory+TAIL+i*32,4);memcpy(&flags,memory+TAIL+i*32+24,2);assert(type==UINT32_MAX&&flags==UINT16_MAX);for(unsigned j=8;j<24;++j)assert(memory[TAIL+i*32+j]==0);}
    commit_header(&h);assert(find(owner_addr)->capacity==CAPACITY&&!pending_owner);
    MtHookCtx c={0};c.x[0]=owner_addr;c.x[1]=owner_addr+0x100;c.x[30]=image_base+0x103c3ec;
    uint64_t count=1007;memcpy(memory+0x2cb0,&count,8);assert(consume(&c,NULL)==MT_CONTINUE);
    find(owner_addr)->capacity=0;assert(consume(&c,NULL)==MT_CONTINUE&&find(owner_addr)->capacity==CAPACITY);
    count=1008;memcpy(memory+0x2cb0,&count,8);assert(consume(&c,NULL)==MT_HANDLED);
    count=1024;memcpy(memory+0x2cb0,&count,8);assert(consume(&c,NULL)==MT_HANDLED);
    count=0;memcpy(memory+0x2cb0,&count,8);assert(consume(&c,NULL)==MT_CONTINUE);
    uint64_t wrong=owner_addr+TAIL+32;memcpy(memory+0x2ca8,&wrong,8);assert(consume(&c,NULL)==MT_HANDLED);
    native_cache_reset(owner_addr,true);assert(find(owner_addr)->resets==1);native_cache_forget(owner_addr);assert(!find(owner_addr));
    reset_test();a=factory();outcome=1;assert(allocation(&a,NULL)==MT_CONTINUE&&a.x[0]==0x900000&&!pending_owner&&calls==1);
    reset_test();a=factory();outcome=2;assert(allocation(&a,NULL)==MT_CONTINUE&&a.x[0]==0x900000&&atomic_load(&disable_expansion)&&atomic_load(&quarantined)==1);assert(allocation(&a,NULL)==MT_CONTINUE&&calls==1);
    reset_test();a=factory();callback_value=1;assert(allocation(&a,NULL)==MT_CONTINUE&&!calls);
    reset_test();a=factory();failreg=0;assert(allocation(&a,NULL)==MT_CONTINUE&&!pending_owner&&atomic_load(&quarantined)==1);
    reset_test();a=factory();assert(allocation(&a,NULL)==MT_HANDLED);h=header_context();failreg=8;header(&h,NULL);assert(h.x[0]==owner_addr+TAIL&&h.x[8]==100);commit_header(&h);assert(find(owner_addr)->capacity==100);
    reset_test();a=factory();assert(allocation(&a,NULL)==MT_HANDLED);h=header_context();failreg=0;header(&h,NULL);assert(h.x[0]==owner_addr+0x2cc0&&h.x[8]==100);commit_header(&h);assert(find(owner_addr)->capacity==100);
    reset_test();a=factory();assert(allocation(&a,NULL)==MT_HANDLED);h=header_context();failwrite=1;header(&h,NULL);assert(h.x[0]==owner_addr+0x2cc0&&h.x[8]==100);commit_header(&h);assert(find(owner_addr)->capacity==100);
    reset_test();h=header_context();commit_header(&h);assert(find(owner_addr)->capacity==100);c.x[0]=owner_addr;count=84;memcpy(memory+0x2cb0,&count,8);assert(consume(&c,NULL)==MT_HANDLED);
    reset_test();a=factory();a.x[30]++;assert(allocation(&a,NULL)==MT_CONTINUE&&!calls);

    reset_test();a=factory();assert(allocation(&a,NULL)==MT_HANDLED);h=header_context();header(&h,NULL);commit_header(&h);
    uint64_t one=1,view=owner_addr+0x1800,descriptor=owner_addr+0x1a00,name=owner_addr+0x1b00;
    memcpy(memory+0x2cb0,&one,8);memcpy(memory+TAIL+8,&view,8);memcpy(memory+0x1838,&descriptor,8);memcpy(memory+0x1810,&name,8);memcpy(memory+0x1b00,"icon/test",10);
    MtHookCtx binding={0};binding.x[20]=owner_addr;binding.x[1]=owner_addr+TAIL;binding.x[19]=owner_addr+0x100;
    native_cache_bind(&binding);assert(!view_reads&&!next_history&&find(owner_addr)->peak==1);
    extended=true;native_cache_frame(1);native_cache_bind(&binding);assert(view_reads>0&&next_history==1);
    extended=false;native_cache_frame(2);view_reads=0;native_cache_bind(&binding);assert(!view_reads&&!next_history);
    binding.x[1]=owner_addr+TAIL+CAPACITY*32;unsigned old_logs=logs;native_cache_bind(&binding);assert(logs>old_logs&&!view_reads);
    puts("Native-cache logging-off fast path: no texture/name snapshots or binding history; validation and error reporting preserved; live diagnostic toggle: PASS");
    puts("Native cache: allocation success/null/error/quarantine; recursion; exact scope; tail sentinels; refused pointer/capacity/memory writes; embedded fallback; cutoff and reset recovery: PASS");
    return 0;
}
