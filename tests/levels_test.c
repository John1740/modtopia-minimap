#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../src/levels.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define H 0x10000ull
#define BASE 0x7100000000ull
#define SP (H+0x2000)
#define MAP (H+0x3000)
#define WIDGET (H+0x4000)
struct MtMod {int unused;};struct MtHookCtx {uint64_t x[34];};
static unsigned char memory[0x8000];static unsigned writes;static bool allowed,refuse;static char summary[900];
static int rd(uint64_t a,void *v,size_t n){if(a<H||a-H>sizeof memory||n>sizeof memory-(size_t)(a-H))return MT_ERR_FAULT;memcpy(v,memory+a-H,n);return MT_OK;}
static void put(uint64_t a,uint64_t v,size_t n){assert(a>=H&&a+n<=H+sizeof memory);memcpy(memory+a-H,&v,n);}
static uint64_t reg(MtHookCtx *c,int r){return c->x[r];}
static int set(MtHookCtx *c,int r,uint64_t v){assert(r==8);if(refuse)return MT_ERR_STATE;++writes;c->x[r]=v;return MT_OK;}
static void log_line(MtMod *m,int level,const char *s){(void)m;(void)level;snprintf(summary,sizeof summary,"%s",s);}
bool overlay_pokemon_levels_allowed(uint64_t w){return allowed&&w==WIDGET;}
static MtHost host={.size=sizeof host,.mem_read=rd,.reg_get=reg,.reg_set=set,.log=log_line};static MtMod mod;
static void reset(void){memset(memory,0,sizeof memory);writes=0;allowed=true;refuse=false;levels_init(&host,&mod,BASE);
 put(SP+0xc,0x2001,2);put(H+0x1000,H+0x1100,8);put(H+0x1100,MAP,8);put(H+0x1008,WIDGET,8);
 put(MAP+0xc,3,1);put(MAP+0xd,1,1);put(SP-0x110+8,BASE+0xf665f4,8);}
static MtHookCtx helper(void){MtHookCtx c={0};c.x[MT_REG_SP]=SP;c.x[0]=H+0x1000;c.x[19]=529;c.x[30]=BASE+0xf65a78;return c;}
static void arm(void){MtHookCtx c=helper();levels_actor(&c,WIDGET,0x2001,true);levels_entry(&c);}
static MtHookCtx comparison(void){MtHookCtx c={0};c.x[MT_REG_SP]=SP-0x110;c.x[19]=MAP;c.x[20]=SP-0x68;c.x[30]=BASE+0x1045824;c.x[0]=2;c.x[8]=1;return c;}
static void reject(MtHookCtx *c){unsigned n=writes;uint64_t w0=c->x[0],w8=c->x[8];assert(levels_hook(c,NULL)==MT_CONTINUE&&writes==n&&c->x[0]==w0&&c->x[8]==w8);}
int main(void){
 reset();arm();MtHookCtx c=comparison(),before=c;assert(levels_hook(&c,NULL)==MT_CONTINUE&&writes==1&&c.x[8]==2&&c.x[0]==2);
 before.x[8]=2;assert(!memcmp(&c,&before,sizeof c));c.x[8]=1;reject(&c); /* consumed scope */
 reset();put(MAP+0xd,2,1);arm();c=comparison();c.x[8]=2;c.x[0]=1;levels_hook(&c,NULL);assert(writes==1&&c.x[8]==1&&c.x[0]==1);
 reset();arm();c=comparison();c.x[0]=1;reject(&c); /* same layer */
 reset();put(MAP+0xc,5,1);arm();c=comparison();levels_hook(&c,NULL);assert(writes==1);
 reset();put(MAP+0xc,4,1);arm();c=comparison();reject(&c);
 reset();put(MAP+0xd,3,1);arm();c=comparison();c.x[8]=3;reject(&c);
 reset();arm();c=comparison();c.x[0]=0;reject(&c);
 reset();allowed=false;arm();c=comparison();reject(&c);
 reset();arm();allowed=false;c=comparison();reject(&c); /* setting/menu/state changed since entry */
 for(unsigned bad=0;bad<7;++bad){
  reset();MtHookCtx h=helper();levels_actor(&h,WIDGET,0x2001,true);
  if(bad==0)h.x[30]=BASE+0xf657b8;if(bad==1)h.x[19]++;
  if(bad==2)put(SP+0xc,0x2002,2);if(bad==3)put(H+0x1008,WIDGET+8,8);
  if(bad==4)h.x[MT_REG_SP]+=8;if(bad==5)h.x[0]=UINT64_MAX;
  if(bad==6)levels_actor(&h,WIDGET,0x2001,false);
  levels_entry(&h);c=comparison();reject(&c);
 }
 for(unsigned bad=0;bad<7;++bad){
  reset();arm();c=comparison();
  if(bad==0)c.x[MT_REG_SP]+=8;if(bad==1)c.x[19]+=8;if(bad==2)c.x[20]+=8;
  if(bad==3)c.x[30]++;if(bad==4)put(SP-0x110+8,BASE+0xf66604,8);
  if(bad==5)c.x[8]=2;if(bad==6)c.x[MT_REG_SP]=UINT64_MAX;
  reject(&c);
 }
 reset();arm();MtHookCtx h=helper();levels_entry(&h);c=comparison();reject(&c); /* no new actor gate */
 reset();arm();h=helper();h.x[30]=BASE+0xf657b8;levels_entry(&h);c=comparison();reject(&c); /* nested foreign entry clears proof */
 reset();arm();refuse=true;c=comparison();reject(&c);levels_dump();assert(strstr(summary,"register_failures=1"));
 puts("Pokemon levels: both directions, unchanged actor layer/other registers, same-level/off/menu/foreign helpers, exact caller/stack/coordinate identity, one-shot provenance, failed host write: PASS");return 0;
}
