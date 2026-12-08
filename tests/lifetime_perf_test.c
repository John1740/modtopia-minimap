/* SPDX-License-Identifier: MIT. Measure actual disabled-path host reads. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <modtopia/modtopia.h>
struct MtHookCtx {uint64_t x[34];};
#include "../src/lifetime.c"
#define H UINT64_C(0x100000)
static unsigned char memory[0x10000];
static unsigned memory_reads,texture_reads;
static bool extended;
void combined_command(MtHookCtx *c,unsigned k){(void)c;(void)k;}
void combined_bind(MtHookCtx *c,bool b){(void)c;(void)b;}
void combined_dump(const char *s){(void)s;}
void native_cache_bind(MtHookCtx *c){(void)c;}
void native_cache_dump(const char *s){(void)s;}
bool overlay_guard_allowed(uint64_t owner){(void)owner;return true;}
static int read_mem(uint64_t a,void *out,size_t n){
    ++memory_reads;if(a>=H+0x5000&&a<H+0x8000)++texture_reads;
    if(a<H||a-H>sizeof memory||n>sizeof memory-(a-H))return MT_ERR_FAULT;
    memcpy(out,memory+a-H,n);return MT_OK;
}
static void put(uint64_t a,uint64_t value,size_t n){assert(a>=H&&a+n<=H+sizeof memory);memcpy(memory+a-H,&value,n);}
static uint64_t reg(MtHookCtx *c,int r){return c->x[r];}
static int cfg(MtMod *m,const char *s){(void)m;(void)s;return extended;}
static void log_message(MtMod *m,int level,const char *s){(void)m;(void)level;(void)s;}
int main(void){
    MtHost fake={.size=sizeof fake,.api_version=6,.mem_read=read_mem,.reg_get=reg,.config_bool=cfg,.log=log_message};
    lifetime_init(&fake,NULL,UINT64_C(0x7100000000));lifetime_frame(1);owner_at(H,true);
    uint64_t token=H+0x5000,view=H+0x6000,descriptor=H+0x7000,req=H+0x4000;
    put(token,2,4);put(token+8,view,8);put(token+16,H+0x8000,8);put(view+0x38,descriptor,8);
    put(H+0x2ca8,token,8);put(H+0x2cb0,1,8);put(H+0x2cb8,1024,8);put(req+8,0x12345678,8);
    MtHookCtx c={0};c.x[20]=H;c.x[1]=token;c.x[19]=req;
    memory_reads=texture_reads=0;assert(lifetime_hook(&c,(void *)4)==MT_CONTINUE);
    unsigned off_reads=memory_reads;Bind b=binds[(token>>5)&127];
    assert(off_reads==1&&!texture_reads&&b.texture.token==token&&b.asset_key==0x12345678&&!b.texture_snapshot);
    extended=true;lifetime_frame(2);memory_reads=texture_reads=0;lifetime_hook(&c,(void *)4);
    unsigned on_reads=memory_reads;b=binds[(token>>5)&127];
    assert(on_reads>off_reads&&texture_reads>0&&b.texture_snapshot&&b.texture.descriptor==descriptor);
    extended=false;lifetime_frame(3);memory_reads=texture_reads=0;
    c.x[0]=H;lifetime_hook(&c,(void *)6);assert(!memory_reads&&owner_at(H,false)->generation==1);
    printf("Guard bind provenance: logging OFF=%u host reads, ON=%u; default avoids texture snapshots, retains asset identity and reset generation: PASS\n",off_reads,on_reads);
    return 0;
}
