/* SPDX-License-Identifier: MIT */
#include <modtopia/modtopia.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "overlay.h"
#include "triage.h"
#include "trace.h"
#include "lifetime.h"

MT_DECLARE_MOD()
static const MtHost *host;
static MtMod *self;
static uint64_t main_base;
static bool status_down;
static uint64_t ptr(uint64_t a) {
    uint64_t value = 0;
    if (a) host->mem_read(a,&value,8);
    return value;
}
static uint64_t layout(uint64_t widget) {
    uint64_t ref = widget ? ptr(widget+0x38) : 0;
    uint64_t placeable = ref ? ptr(ref+0x10) : 0;
    uint64_t inner = placeable ? ptr(placeable+0x28) : 0;
    return inner ? ptr(inner+0x10) : 0;
}
static int map_hook(MtHookCtx *ctx, void *user) {
    uint64_t x0 = host->reg_get(ctx,0);
    switch ((uintptr_t)user) {
        case 0: overlay_title_native(x0); break;
        case 1: {
            uint64_t widget = host->reg_get(ctx,21);
            overlay_bind(widget,layout(widget),host->reg_get(ctx,2),host->reg_get(ctx,8));
            break;
        }
        case 2: overlay_render(x0); break;
        case 3: overlay_update(x0); break;
        case 4: overlay_composition(host->reg_get(ctx,19)); break;
        case 5: overlay_alpha(host->reg_get(ctx,19)); break;
        case 6: {
            uint64_t owner = host->reg_get(ctx,8), count = host->reg_get(ctx,9);
            uint64_t data = owner ? ptr(owner+0xd0) : 0;
            uint64_t caller=host->reg_get(ctx,30);
            trace_queue(owner,host->reg_get(ctx,1),data, count,caller);
            float anchor[2], v9[4], v10[4]; const float *point=NULL;
            /* These two native callers retain their world anchors in v9/v10.
               Read only; the heading offset is already in the request centre. */
            if ((caller==main_base+0xf6455c || caller==main_base+0xf663e8) &&
                MT_HOST_HAS(host,vreg_get) && host->vreg_get &&
                host->vreg_get(ctx,9,v9)==MT_OK && host->vreg_get(ctx,10,v10)==MT_OK) {
                bool cone=caller==main_base+0xf6455c;
                anchor[0]=cone?v10[0]:v9[0]; anchor[1]=cone?v9[0]:v10[0]; point=anchor;
            }
            if (count < 4096 && data && data <= UINT64_MAX-count*0x70)
                overlay_enqueue(owner,host->reg_get(ctx,1),data+count*0x70,caller,point);
            break;
        }
        case 10: overlay_pokemon_expand(ctx); break;
        case 7: lifetime_consume(ctx); overlay_consume(x0,host->reg_get(ctx,1)); break;
        case 8: overlay_attachment(x0,host->reg_get(ctx,30)); break;
        case 9: overlay_zoom_uv(x0,host->reg_get(ctx,1),host->reg_get(ctx,2),host->reg_get(ctx,3),host->reg_get(ctx,30),host->reg_get(ctx,MT_REG_SP)); break;
    }
    return MT_CONTINUE;
}
static int pane_hook(MtHookCtx *ctx, void *user) {
    overlay_draw(host->reg_get(ctx,(int)(uintptr_t)user)); return MT_CONTINUE;
}
static int frame(MtMod *mod, const MtEvent *event, void *user) {
    (void)mod; (void)user;
    lifetime_frame(event->frame);
    trace_frame(event->frame);
    triage_frame(event->frame,false);
    overlay_frame(event->frame);
    if (!host->config_bool(self,"support_status")) {
        status_down = false;
        return MT_EVENT_CONTINUE;
    }
    const char *key = host->config_string(self,"status_key");
    bool down = key && MT_HOST_HAS(host,key_down) && host->key_down && host->key_down(self,key);
    if (down && !status_down) {
        overlay_status();
        if (triage_enabled()) {trace_dump("manual");triage_frame(event->frame,true);}
        else lifetime_dump("status");
    }
    status_down = down;
    return MT_EVENT_CONTINUE;
}
MT_EXPORT int mod_init(const MtHost *h, MtMod *mod) {
    if (!h || !MT_HOST_HAS(h,frame) || !h->log || !h->mem_read || !h->mem_write ||
        !h->reg_get || !h->reg_set || !h->module_base || !h->hook || !h->subscribe || !h->call_guest ||
        !h->config_bool || !h->config_number || !h->config_string) return MT_ERR_VERSION;
    if (!h->game_version || strcmp(h->game_version,"2.0.1") || !h->game_build_id ||
        strncmp(h->game_build_id,"76a489f3bd3642fa5e18bd83d32c98ba",32)) return MT_ERR_VERSION;
    host = h; self = mod;
    uint64_t base = host->module_base("main");
    if (!base) return MT_ERR_STATE;
    main_base=base;
    overlay_init(host,mod,base);
    triage_init(host,mod);
    trace_init(host,mod,base);
    lifetime_init(host,mod,base);
    static const struct { const char *name; unsigned kind; } hooks[] = {
        {"minimap_widget",0},{"minimap_texture_request",1},{"minimap_render_entry",2},
        {"minimap_update",3},{"minimap_compose",4},
        {"map_alpha_0",5},{"map_alpha_1",5},{"map_alpha_2",5},{"map_alpha_3",5},
        {"map_enqueue",6},{"map_consume",7},{"map_native_update",8},{"map_zoom_uv",9},{"pokemon_expand",10}
    };
    for (unsigned i=0;i<sizeof hooks/sizeof *hooks;++i)
        if (host->hook(mod,hooks[i].name,map_hook,(void *)(uintptr_t)hooks[i].kind) != MT_OK) return MT_ERR;
    for (unsigned i=0;i<12;++i) {
        char name[32]; snprintf(name,sizeof name,"pane_draw_%02u",i);
        if (host->hook(mod,name,pane_hook,(void *)(uintptr_t)(i==8?21:0)) != MT_OK) return MT_ERR;
    }
    if (host->hook(mod,"diag_icon_resource",triage_hook,(void *)0)!=MT_OK ||
        host->hook(mod,"diag_ui_texture",triage_hook,(void *)1)!=MT_OK) return MT_ERR;
    if (host->hook(mod,"diag_marker_entry",trace_hook,(void *)2)!=MT_OK ||
        host->hook(mod,"diag_texture_lookup",trace_hook,(void *)3)!=MT_OK) return MT_ERR;
    static const struct {const char *name;unsigned kind;} lifetime_hooks[] = {{"diag_cache_bind",4},{"diag_cache_reset",5},{"diag_cache_reset_direct",6},{"diag_binding_emit",7},{"diag_binding_read",8},{"diag_command_copy_virtual",9},{"diag_command_copy_raw",10},{"diag_geometry_emit",11},{"guard_draw",12}};
    for(unsigned i=0;i<sizeof lifetime_hooks/sizeof *lifetime_hooks;++i)
        if(host->hook(mod,lifetime_hooks[i].name,lifetime_hook,(void *)(uintptr_t)lifetime_hooks[i].kind)!=MT_OK)return MT_ERR;
    if (host->subscribe(mod,"FrameStart",MT_PRIORITY_LOW,frame,NULL) != MT_OK) return MT_ERR;
    host->log(mod,MT_LOG_INFO,"Minimap loaded.");
    return MT_OK;
}
