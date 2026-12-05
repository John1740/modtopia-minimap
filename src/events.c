/* SPDX-License-Identifier: MIT */
/* Only lifecycle boundaries needed by incident correlation. No second recorder. */
#include "events.h"
#include "combined.h"
static const MtHost *host;
static int observe(MtHookCtx *ctx,void *user){
    unsigned kind=(unsigned)(uintptr_t)user;
    if(kind<2)combined_work(kind==0,host->reg_get(ctx,kind==0?0:19),host->reg_get(ctx,MT_REG_SP));
    else if(kind<4)combined_reset(ctx,kind==2,true);
    else {static const unsigned types[]={0x9f,0x9d,0xc6};combined_widget(ctx,types[kind-4]);}
    return MT_CONTINUE;
}
int events_init(const MtHost *h,MtMod *m){host=h;static const char *const names[]={
    "ord_worker_start","ord_worker_join","ord_direct_reset_after","ord_close_reset_after",
    "ord_widget_9f","ord_widget_9d","ord_widget_c6"};
    for(unsigned i=0;i<sizeof names/sizeof *names;++i){int r=host->hook(m,names[i],observe,(void *)(uintptr_t)i);if(r!=MT_OK)return r;}
    return MT_OK;
}
