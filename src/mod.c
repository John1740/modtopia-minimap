/* SPDX-License-Identifier: MIT */
#include <modtopia/modtopia.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "overlay.h"
#include "game_layout.h"
#include "snapshot.h"
#include "terrain_region.h"
#include "triage.h"
#include "trace.h"
#include "lifetime.h"
#include "canvas.h"
#include "events.h"
#include "support.h"
#include "native_cache.h"
#include "combined.h"
#include "levels.h"
#include "startup_resource.h"
#include "map_guide.h"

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
static int startup_render_guard(MtHookCtx *ctx, void *user) {
    (void)user;
    /* 2.0.1 main+8b1f7c branches to x25=0 when x8 is null. The wrapper
       at x8 can already exist while its resource is still absent. */
    static atomic_bool reported;
    uint64_t wrapper = host->reg_get(ctx, 8);
    if (optional_render_resource_missing(host, wrapper) &&
        host->reg_set(ctx, 8, 0) == MT_OK && !atomic_exchange(&reported, true))
        host->log(self, MT_LOG_INFO, "LiveMap bypassed a missing native render resource.");
    return MT_CONTINUE;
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
            if ((caller==main_base+G->map_cone_caller || caller==main_base+G->map_full_caller) &&
                MT_HOST_HAS(host,vreg_get) && host->vreg_get &&
                host->vreg_get(ctx,9,v9)==MT_OK && host->vreg_get(ctx,10,v10)==MT_OK) {
                bool cone=caller==main_base+G->map_cone_caller;
                anchor[0]=cone?v10[0]:v9[0]; anchor[1]=cone?v9[0]:v10[0]; point=anchor;
            }
            if (count < 4096 && data && data <= UINT64_MAX-count*0x70)
                overlay_enqueue(owner,host->reg_get(ctx,1),data+count*0x70,caller,point);
            break;
        }
        case 10: overlay_pokemon_expand(ctx); break;
        case 11: overlay_canvas_phase(); break;
        case 7: combined_consume(ctx); lifetime_consume(ctx); overlay_consume(x0,host->reg_get(ctx,1)); break;
        case 8: overlay_attachment(x0,host->reg_get(ctx,30)); break;
        case 9: overlay_zoom_uv(x0,host->reg_get(ctx,1),host->reg_get(ctx,2),host->reg_get(ctx,3),host->reg_get(ctx,30),host->reg_get(ctx,MT_REG_SP)); break;
    }
    return MT_CONTINUE;
}
static int cache_reset_hook(MtHookCtx *ctx, void *user) {
    bool direct = (uintptr_t)user == 6;
    uint64_t owner = host->reg_get(ctx, direct ? 0 : 19), caller = host->reg_get(ctx, 30);
    combined_reset(ctx,direct,false);
    native_cache_reset(owner, direct);
    canvas_reset(owner, caller, direct);
    return lifetime_hook(ctx, user);
}
static int marker_entry_hook(MtHookCtx *ctx,void *user){levels_entry(ctx);return trace_hook(ctx,user);}
static int pane_hook(MtHookCtx *ctx, void *user) {
    overlay_draw(host->reg_get(ctx,(int)(uintptr_t)user)); return MT_CONTINUE;
}
static int frame(MtMod *mod, const MtEvent *event, void *user) {
    (void)mod; (void)user;
    combined_frame(event->frame);
    native_cache_frame(event->frame);
    lifetime_frame(event->frame);
    trace_frame(event->frame);
    triage_frame(event->frame,false);
    terrain_region_frame(event->frame);
    snapshot_tick(event->frame);
    overlay_frame(event->frame);
    overlay_health();
    levels_health();
    if(support_frame(event->frame)){overlay_status();native_cache_dump("unexpected");combined_dump("unexpected");levels_dump();trace_dump("unexpected");}
    if (!host->config_bool(self,"support_status")) {
        status_down = false;
        return MT_EVENT_CONTINUE;
    }
    const char *key = host->config_string(self,"status_key");
    bool down = key && MT_HOST_HAS(host,key_down) && host->key_down && host->key_down(self,key);
    if (down && !status_down) {
        overlay_status();
        native_cache_dump("F8");
        combined_dump("F8");
        levels_dump();
        if (triage_enabled()) {trace_dump("manual");triage_frame(event->frame,true);}
        else lifetime_dump("status");
    }
    status_down = down;
    return MT_EVENT_CONTINUE;
}
static int reject_start(const MtHost *h, MtMod *mod, int code, const char *reason) {
    char message[240];
    snprintf(message, sizeof message, "Minimap startup rejected (code %d): %s", code, reason);
    if (h && MT_HOST_HAS(h, log) && h->log) h->log(mod, MT_LOG_ERROR, message);
    else fprintf(stderr, "%s\n", message);
    return code;
}

static int check_start(const MtHost *h, MtMod *mod) {
    if (!h || !MT_HOST_HAS(h, api_version))
        return reject_start(h, mod, MT_ERR_VERSION, "missing host API header");
    if (h->api_version < MT_API_VERSION)
        return reject_start(h, mod, MT_ERR_VERSION, "Modtopia API older than 0.6");
    if (!MT_HOST_HAS(h, frame))
        return reject_start(h, mod, MT_ERR_VERSION, "host API table too short for the 0.6 prefix");

#define REQUIRE_HOST_MEMBER(member) \
    if (!h->member) return reject_start(h, mod, MT_ERR_VERSION, "missing host API member " #member)
    REQUIRE_HOST_MEMBER(log);
    REQUIRE_HOST_MEMBER(mem_read);
    REQUIRE_HOST_MEMBER(mem_write);
    REQUIRE_HOST_MEMBER(reg_get);
    REQUIRE_HOST_MEMBER(reg_set);
    REQUIRE_HOST_MEMBER(module_base);
    REQUIRE_HOST_MEMBER(hook);
    REQUIRE_HOST_MEMBER(subscribe);
    REQUIRE_HOST_MEMBER(call_guest);
    REQUIRE_HOST_MEMBER(config_bool);
    REQUIRE_HOST_MEMBER(config_number);
    REQUIRE_HOST_MEMBER(config_string);
#undef REQUIRE_HOST_MEMBER

    if (!h->game_version || (strcmp(h->game_version, "2.0.1") && strcmp(h->game_version, "3.0.0")))
        return reject_start(h, mod, MT_ERR_VERSION, "expected game version 2.0.1 or 3.0.0");
    if (!h->game_build_id)
        return reject_start(h, mod, MT_ERR_VERSION, "main build ID missing");

    /* Native exposes the 20-byte ID. Recompia exposes the complete 32-byte
       NSO field. Accept the exact image with or without its zero padding. */
    const GameLayout *layout = game_layout_find(h->game_version, h->game_build_id);
    if (!layout) {
        char reason[128];
        snprintf(reason, sizeof reason, "unexpected main build ID %.64s", h->game_build_id);
        return reject_start(h, mod, MT_ERR_VERSION, reason);
    }
    game_layout_use(layout);
    return MT_OK;
}

static int attach_hook(const char *name, MtHookFn callback, void *user) {
    int result = host->hook(self, name, callback, user);
    if (result != MT_OK) {
        char reason[128];
        snprintf(reason, sizeof reason, "hook %s refused by host", name);
        reject_start(host, self, result, reason);
    }
    return result;
}

MT_EXPORT int mod_init(const MtHost *h, MtMod *mod) {
    int result = check_start(h, mod);
    if (result != MT_OK) return result;
    host = h; self = mod;
    uint64_t base = host->module_base("main");
    if (!base) return reject_start(h, mod, MT_ERR_STATE, "main module base unavailable");
    main_base=base;
    result = attach_hook("startup_render_resource", startup_render_guard, NULL);
    if (result != MT_OK) return result;
    result = snapshot_init(host,mod,base);
    if (result != MT_OK) return reject_start(host, mod, result, "snapshot device hook refused");
    result = terrain_region_init(host,mod,base);
    if (result != MT_OK) return reject_start(host, mod, result, "live terrain hooks refused");
    support_init(host,mod);
    overlay_init(host,mod,base);
    if (map_guide_init(host, mod, base) != MT_OK)
        host->log(mod, MT_LOG_INFO, "LiveMap guide disabled because a guide hook was unavailable.");
    levels_init(host,mod,base);
    triage_init(host,mod);
    trace_init(host,mod,base);
    lifetime_init(host,mod,base);
    result = canvas_init(host, mod, base);
    if (result != MT_OK) return result;
    static const struct { const char *name; unsigned kind; } hooks[] = {
        {"minimap_widget",0},{"minimap_texture_request",1},{"minimap_render_entry",2},
        {"minimap_update",3},{"minimap_compose",4},
        {"map_alpha_0",5},{"map_alpha_1",5},{"map_alpha_2",5},{"map_alpha_3",5},
        {"map_enqueue",6},{"map_consume",7},{"map_native_update",8},{"map_zoom_uv",9},{"pokemon_expand",10},{"canvas_native_phase",11}
    };
    for (unsigned i = 0; i < sizeof hooks / sizeof *hooks; ++i) {
        result = attach_hook(hooks[i].name, map_hook, (void *)(uintptr_t)hooks[i].kind);
        if (result != MT_OK) return result;
    }
    for (unsigned i=0;i<12;++i) {
        char name[32]; snprintf(name,sizeof name,"pane_draw_%02u",i);
        result = attach_hook(name, pane_hook, (void *)(uintptr_t)(i == 8 ? 21 : 0));
        if (result != MT_OK) return result;
    }
    result = attach_hook("diag_icon_resource", triage_hook, (void *)0);
    if (result != MT_OK) return result;
    result = attach_hook("diag_ui_texture", triage_hook, (void *)1);
    if (result != MT_OK) return result;
    result = attach_hook("diag_marker_entry", marker_entry_hook, (void *)2);
    if (result != MT_OK) return result;
    result = attach_hook("diag_texture_lookup", trace_hook, (void *)3);
    if (result != MT_OK) return result;
    static const struct {const char *name;unsigned kind;} lifetime_hooks[] = {{"diag_cache_bind",4},{"diag_cache_reset",5},{"diag_cache_reset_direct",6},{"diag_binding_emit",7},{"diag_binding_read",8},{"diag_command_copy_virtual",9},{"diag_command_copy_raw",10},{"diag_geometry_emit",11},{"guard_draw",12}};
    for (unsigned i = 0; i < sizeof lifetime_hooks / sizeof *lifetime_hooks; ++i) {
        unsigned kind = lifetime_hooks[i].kind;
        MtHookFn callback = kind == 5 || kind == 6 ? cache_reset_hook : lifetime_hook;
        result = attach_hook(lifetime_hooks[i].name, callback, (void *)(uintptr_t)kind);
        if (result != MT_OK) return result;
    }
    result = native_cache_init(host, mod, base);
    if (result != MT_OK) return result;
    result = combined_init(host, mod, base);
    if (result != MT_OK) return result;
    result = attach_hook("pokemon_layer_compare",levels_hook,NULL);
    if (result != MT_OK) return result;
    result = events_init(host, mod);
    if (result != MT_OK) return result;
    result = host->subscribe(mod, "FrameStart", MT_PRIORITY_LOW, frame, NULL);
    if (result != MT_OK) return reject_start(h, mod, result, "FrameStart subscription refused by host");
    {char line[160];snprintf(line,sizeof line,"Minimap 0.4.3 beta loaded for game %s; press M (or L + R) outdoors for the full map; extended troubleshooting is opt-in.",G->version);host->log(mod,MT_LOG_INFO,line);}
    return MT_OK;
}
