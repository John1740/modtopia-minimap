/* SPDX-License-Identifier: MIT
 * A synthetic Modtopia host: no game process or game data is executed.
 */
#include <modtopia/modtopia.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef _WIN32
#include <windows.h>
typedef HMODULE Module;
static Module load_module(const char *path) { return LoadLibraryA(path); }
static void *find_symbol(Module m, const char *name) { return (void *)GetProcAddress(m,name); }
static void unload_module(Module m) { FreeLibrary(m); }
static const char *module_error(void) {
    static char error[64]; snprintf(error,sizeof error,"Windows error %lu",GetLastError()); return error;
}
#else
#include <dlfcn.h>
typedef void *Module;
static Module load_module(const char *path) { return dlopen(path,RTLD_NOW | RTLD_LOCAL); }
static void *find_symbol(Module m, const char *name) { return dlsym(m,name); }
static void unload_module(Module m) { dlclose(m); }
static const char *module_error(void) { return dlerror(); }
#endif

struct MtMod { int unused; };
struct MtHookCtx { uint64_t regs[34]; float vectors[32][4]; };
static double map_view_distance=14400;
static const char *zoom_shortcut="F10";
static const char *fullscreen_shortcut="M";
static bool fullscreen_down;
typedef struct Hook { char name[64]; MtHookFn fn; void *user; } Hook;
static Hook hooks[97];
static unsigned nhooks, writes, guest_calls, register_writes, canvas_opens, canvas_closes, terrain_binds, terrain_restores;
static MtEventFn frame_handler;
static void *frame_user;
static struct MtMod mod;
static char directory[2048];
static bool key_down_now, collect = true, show_map, toggle_now;
static unsigned position_writes, status_messages;
static bool support_status, fail_order, zoom_key, zoom_scenario;
static const char *refused_hook;
static char startup_rejection[256];
static bool extended_log;
static bool saw_crop_rejection,saw_applied,saw_bad_pointer;
static unsigned trace_reports, notifications, support_notifications, provenance_reports, automatic_status_messages;
static bool automatic_status_pending;
static unsigned lineage_virtual, lineage_raw, lineage_chained, lineage_miss;
static unsigned lifetime_good, lifetime_changed, lifetime_reset;
static bool saw_lookup_match, saw_resource_actor, saw_resource_fallback;
static int notify_player(MtMod *m,const char *text,double seconds) { (void)m;assert(seconds>0);assert(text&&*text);if(strstr(text,"recorded an unexpected issue"))++support_notifications;else ++notifications;return MT_OK; }
static bool pokemon_markers, allow_register_override, fail_register_override;
static unsigned order_calls;
static bool transform_scenario;
static double map_scale_percent = 60;
static bool manual_offset = true;
static double manual_x = 120, manual_y = -80;
static const char *corner = "Top right";
static bool title_scenario, special_title, fail_title_create, fail_title_apply;
static unsigned title_creates, title_applies, title_shows, title_predicates;
static uint64_t title_namespace_slot;
static bool native_blocked;
static bool allow_writes, compose_pass = true, fail_guest;
static bool fail_open_after_link, decline_open, omit_unlink_end, lifecycle_enqueue;
static unsigned inactive_assemblies;
static bool saw_waiting_cleanup, saw_release, saw_inactive_count, saw_open_unconfirmed, saw_positive_enqueue, saw_close_caller;

static void invoke(const char *name, uint64_t x0, uint64_t x21);
static void invoke_ctx(const char *name, MtHookCtx *ctx);
static uint64_t frame_now;
static const uint64_t MAIN = 0x7100000000ull, HEAP = 0x7800000000ull;
static unsigned char globals[0x60000], heap[0x200000];

static void *mapped(uint64_t address, size_t size) {
    if (address == MAIN + 0x3483e98 && size == 8) return &title_namespace_slot;
    if (address >= MAIN + 0x3560000 && address - (MAIN + 0x3560000) <= sizeof globals &&
        size <= sizeof globals - (size_t)(address - (MAIN + 0x3560000))) return globals + address - (MAIN + 0x3560000);
    if (address >= HEAP && address - HEAP <= sizeof heap && size <= sizeof heap - (size_t)(address - HEAP))
        return heap + address - HEAP;
    return NULL;
}
static void put(uint64_t address, const void *value, size_t size) { void *p = mapped(address, size); assert(p); memcpy(p, value, size); }
static void u64(uint64_t a, uint64_t v) { put(a, &v, 8); }
static void u32(uint64_t a, uint32_t v) { put(a, &v, 4); }
static void u16(uint64_t a, uint16_t v) { put(a, &v, 2); }
static void u8(uint64_t a, uint8_t v) { put(a, &v, 1); }

static int mem_read(uint64_t a, void *out, size_t n) { void *p = mapped(a, n); if (!p) return MT_ERR_FAULT; memcpy(out, p, n); return MT_OK; }
static int mem_write(uint64_t a, const void *v, size_t n) {
    ++writes;
    if (!allow_writes) return MT_ERR;
    if (zoom_scenario && a == HEAP+0x1c0028 && n == 8) { memcpy(mapped(a,n),v,n); return MT_OK; }
    if (title_scenario && ((a == HEAP + 0x1a3000 && n == 16) ||
        (a == HEAP + 0x1a3018 && n == 8) || (a == HEAP + 0x1a3028 && n == 0x88))) {
        memcpy(mapped(a,n),v,n); return MT_OK;
    }
    if (transform_scenario && ((a == HEAP + 0x118104 && n == 4) || (a == HEAP + 0x193030 && n == 12) || (a == HEAP + 0x1180f4 && n == 8))) {
        ++position_writes; memcpy(mapped(a, n), v, n); return MT_OK;
    }
    if (transform_scenario && n == 8 && (a == HEAP + 0x168048 || a == HEAP + 0x168018)) {
        memcpy(mapped(a, n), v, n); return MT_OK;
    }
    assert(n == 1);
    assert(a == HEAP + 0x118000 + 275 || a == HEAP + 0x119000 + 275 || a == HEAP + 0xa0000 + 0x63bf1);
    void *p = mapped(a, n); assert(p);
    memcpy(p, v, n); return MT_OK;
}
static int reg_write(MtHookCtx *ctx, int reg, uint64_t v) {
    assert(allow_register_override && (reg==28||reg==8));++register_writes;
    if (fail_register_override) return MT_ERR_STATE;
    ctx->regs[reg]=v;return MT_OK;
}
static int vreg_read(MtHookCtx *ctx, int reg, void *out) { assert(reg>=0 && reg<32); memcpy(out,ctx->vectors[reg],16); return MT_OK; }
static int vreg_write(MtHookCtx *ctx, int reg, const void *v) { (void)ctx; (void)reg; (void)v; ++register_writes; return MT_ERR; }
static void construct(uint64_t owner) {
    u64(owner, MAIN + 0x3333078);
    u32(owner + 0x90, 0);
    u32(owner + 0xa0, 0);
    u8(owner + 0xc8, 0);
    u64(owner + 0x38, owner + 0x5000);
    u16(owner + 0x5000, 3);
    MtHookCtx ctx = {0}; ctx.regs[22] = owner;
    invoke_ctx("canvas_constructed", &ctx);
}
static void native_close(uint64_t owner, bool unlink) {
    const uint64_t manager = HEAP + 0x90000, registry = HEAP + 0x170000;
    MtHookCtx ctx = {0};
    ctx.regs[0] = ctx.regs[19] = owner;
    ctx.regs[21] = manager;
    ctx.regs[30] = MAIN + 0x103a168;
    ctx.regs[1] = 1;
    invoke_ctx("canvas_close_request", &ctx);
    ctx.regs[30] = MAIN + 0xe7483c;
    ctx.regs[MT_REG_SP] = HEAP + 0x171000;
    invoke_ctx("canvas_close_entry", &ctx);
    invoke_ctx("diag_cache_reset", &ctx);
    if (unlink) {
        invoke_ctx("canvas_unlink_begin", &ctx);
        u64(registry + 8, 0);
        if (!omit_unlink_end) invoke_ctx("canvas_unlink_end", &ctx);
    }
    u32(owner + 0xa0, 0);
    invoke_ctx("canvas_close_end", &ctx);
    u32(owner + 0x90, 0);
    u8(owner + 0xc8, 0);
}
static void select_canvas(uint64_t owner) { u64(HEAP + 0x176000, owner); }
static int call_guest(uint64_t a, MtCall *regs) {
    assert(a != MAIN + 0x1f72540); /* Position must use native propagation, not guest repairs. */
    if (a == MAIN + 0x2e4084) {
        assert(zoom_scenario && regs->x[0] == HEAP+0x190000);
        regs->x[0]=HEAP+0x1c1000; return MT_OK;
    }
    if (a == MAIN + 0xeaf4e0) {
        assert(allow_writes && (regs->x[0] == HEAP + 0x110000 || regs->x[0] == HEAP + 0x160000));
        ++order_calls;
        if (fail_order) return MT_ERR_STATE;
        u32(regs->x[0] + 0x98, (uint32_t)regs->x[1]);
        /* Native propagation may re-enter an existing mod hook. */
        invoke("minimap_compose", 0, 0);
        return MT_OK;
    }
    if (a == MAIN + 0xabb16c) {
        assert(title_scenario && allow_writes); ++title_predicates; regs->x[0] = special_title; return MT_OK;
    }
    if (a == MAIN + 0xa80440) {
        assert(title_scenario && regs->x[0] == HEAP + 0x1a1000 && regs->x[1] == 11);
        ++title_creates;
        if (fail_title_create) { regs->x[0] = 0; return MT_OK; }
        if (!*(uint64_t *)mapped(HEAP + 0x1a2008,8)) {
            u64(HEAP + 0x1a2008,1); u64(HEAP + 0x1a3010, HEAP + 0x1a3028);
            u64(HEAP + 0x1a3018,0); u64(HEAP + 0x1a3020,6);
            u32(HEAP + 0x1a3000,~0u); u32(HEAP + 0x1a3028,~0u); u32(HEAP + 0x1a3358,11);
        }
        regs->x[0] = HEAP + 0x1a3000; return MT_OK;
    }
    if (a == MAIN + 0xa80700) {
        assert(title_scenario && regs->x[0] == HEAP + 0x1a1000 && regs->x[1] == HEAP + 0x1a3000);
        assert(*(uint32_t *)mapped(HEAP + 0x1a3000,4) == 0);
        assert(*(uint64_t *)mapped(HEAP + 0x1a3008,8) == 0x12340050);
        assert(*(uint64_t *)mapped(HEAP + 0x1a3018,8) == 1);
        assert(*(uint32_t *)mapped(HEAP + 0x1a3028,4) == 0);
        assert(*(uint32_t *)mapped(HEAP + 0x1a3030,4) == (special_title ? 11 : *(uint8_t *)mapped(HEAP+0x94018,1)));
        ++title_applies; return fail_title_apply ? MT_ERR_STATE : MT_OK;
    }
    if (a == MAIN + 0xa7b720) {
        assert(title_scenario && regs->x[0] == HEAP + 0x110030 && regs->x[1] == 11 && regs->x[2] == 1);
        ++title_shows; return MT_OK;
    }
    if (a == MAIN + 0x2df72c) {
        assert(regs->x[0] == HEAP + 0x190000); regs->x[0] = native_blocked ? 1 : 0; return MT_OK;
    }
    if (a == MAIN + 0xa7e320 || a == MAIN + 0xa7e660) {
        assert(allow_writes && regs->x[0] == HEAP + 0x110030 && regs->x[1] == 8);
        if (a == MAIN + 0xa7e320) {
            assert(regs->x[2] == HEAP + 0x1f0000 && regs->x[3] == MAIN + 0x278ee3f && !regs->x[4]);
            ++terrain_binds; regs->x[0] = 1;
        } else { assert(!regs->x[2]); ++terrain_restores; }
        return MT_OK;
    }
    if (a == MAIN + 0xa6fd58) {
        assert(regs->x[0] == HEAP + 0x110030);
        regs->x[0] = 0;
        return MT_OK;
    }
    if (a == MAIN + 0xe74780) {
        ++canvas_closes;
        assert(!"The mod must never issue a native close");
    }
    if (a == MAIN + 0xe75028) {
        const uint64_t registry = HEAP + 0x170000;
        assert(allow_writes);
        assert(*(uint64_t *)mapped(registry + 8, 8) == 0);
        uint64_t owner = regs->x[0];
        ++canvas_opens;
        if (decline_open) { regs->x[0] = 0; return MT_OK; }
        u64(HEAP + 0x170100, owner); u64(registry + 8, 1);
        MtHookCtx ctx = {0}; ctx.regs[20] = owner; ctx.regs[25] = registry;
        invoke_ctx("canvas_registry", &ctx);
        u32(owner + 0x90, 2); u32(owner + 0xa0, 12);
        regs->x[0] = 1;
        return fail_open_after_link ? MT_ERR_STATE : MT_OK;
    }
    assert(allow_writes && a == MAIN + 0xf63580 && regs->x[0] == HEAP + 0x110000);
    ++guest_calls;
    if (!show_map || native_blocked) ++inactive_assemblies;
    if (fail_guest) return MT_ERR_STATE;
    uint8_t alpha;
    assert(mem_read(HEAP + 0x118000 + 275, &alpha, 1) == MT_OK && alpha == 255);
    assert(mem_read(HEAP + 0x119000 + 275, &alpha, 1) == MT_OK && alpha == 255);
    invoke("minimap_compose", regs->x[0], 0); /* Exercise re-entry without holding the plugin lock. */
    invoke("minimap_update", regs->x[0], 0); /* Recursive assembly must still be suppressed. */
    if (lifecycle_enqueue) {
        uint64_t owner = *(uint64_t *)mapped(HEAP + 0x176000, 8);
        u64(owner + 0xd0, HEAP + 0x178000);
        MtHookCtx queue = {0};
        queue.regs[8] = owner; queue.regs[1] = HEAP + 0x177000;
        queue.regs[30] = MAIN + 0xf63f20;
        invoke_ctx("map_enqueue", &queue);
    }
    return MT_OK;
}
static uint64_t reg_get(MtHookCtx *ctx, int reg) { assert(reg >= 0 && reg < 34); return ctx->regs[reg]; }
static uint64_t module_base(const char *name) { return !strcmp(name, "main") ? MAIN : 0; }
static void log_line(MtMod *m, int level, const char *line) { (void)m; (void)level;
    if (!strncmp(line,"Minimap startup rejected",24))
        snprintf(startup_rejection, sizeof startup_rejection, "%s", line);
    if(strstr(line,"MinimapSupport incident"))automatic_status_pending=true;
    if (!strncmp(line,"Minimap status:",15)){if(automatic_status_pending){++automatic_status_messages;automatic_status_pending=false;}else ++status_messages;} if(strstr(line,"MinimapTrace v=")){++trace_reports;if(strstr(line,"reason=applied-outside"))saw_crop_rejection=true;if(strstr(line,"reason=applied"))saw_applied=true;}
    if(strstr(line,"MinimapTrace suspicious-ui-texture"))saw_bad_pointer=true;
    if(strstr(line,"MarkerTrace resource")&&strstr(line,"actor_valid=1")&&strstr(line,"internal_id=4")&&strstr(line,"icon=123"))saw_resource_actor=true;
    if(strstr(line,"MarkerTrace resource")&&strstr(line,"fallback=1"))saw_resource_fallback=true;
    if(strstr(line,"LifetimeTrace lookup")&&strstr(line,"match=1")&&strstr(line,"map=1")){
        if(strstr(line,"payload_changed=0")&&strstr(line,"descriptor_changed=0"))++lifetime_good;
        if(strstr(line,"descriptor_changed=1"))++lifetime_changed;
    }
    if(strstr(line,"LifetimeTrace copies")&&strstr(line,"virtual_misses=1"))++lineage_miss;
    if(strstr(line,"LifetimeTrace copies")&&strstr(line,"virtual_hits=2")&&strstr(line,"raw_hits=1")){++lineage_virtual;++lineage_raw;}
    if(strstr(line,"LifetimeTrace lookup")&&strstr(line,"match=1")&&strstr(line,"copy_depth=2"))++lineage_chained;
    if(strstr(line,"LifetimeTrace reset"))++lifetime_reset;
    if(strstr(line,"CanvasLifecycle")){
        if(strstr(line,"reason=waiting-for-native-release"))saw_waiting_cleanup=true;
        if(strstr(line,"native-release-confirmed"))saw_release=true;
        if(strstr(line,"native-close-request")&&strstr(line,"caller_offset=103a168"))saw_close_caller=true;
        if(strstr(line,"inactive_overlay_events=0"))saw_inactive_count=true;
        if(strstr(line,"overlay_enqueue_sites=") && !strstr(line,"overlay_enqueue_sites=0"))
            saw_positive_enqueue=true;
        if(strstr(line,"reason=open-unconfirmed"))saw_open_unconfirmed=true;
    }
    if(strstr(line,"MarkerTrace invalid-ui")){++provenance_reports;if(strstr(line,"lookup_matched=1"))saw_lookup_match=true;}
    puts(line); }
static int hook(MtMod *m, const char *name, MtHookFn fn, void *user) {
    (void)m; assert(nhooks < 97);
    if (refused_hook && !strcmp(name, refused_hook)) return MT_ERR_UNKNOWN;
    snprintf(hooks[nhooks].name, sizeof hooks[nhooks].name, "%s", name);
    hooks[nhooks].fn = fn; hooks[nhooks].user = user; ++nhooks; return MT_OK;
}
static int subscribe(MtMod *m, const char *event, int priority, MtEventFn fn, void *user) {
    (void)m; (void)priority; assert(!strcmp(event, "FrameStart")); frame_handler = fn; frame_user = user; return MT_OK;
}
static int config_bool(MtMod *m, const char *key) {
    (void)m;
    if (!strcmp(key, "extended_log")) return extended_log;
    if (!strcmp(key, "pokemon_markers")) return pokemon_markers;
    if (!strcmp(key, "support_status")) return support_status;
    if (!strcmp(key, "manual_offset")) return manual_offset;
    if (!strcmp(key, "enabled")) return collect;
    if (!strcmp(key, "map_enabled")) return show_map;
    if (!strcmp(key, "compose_map")) return compose_pass;
    if (!strcmp(key, "keep_canvas") || !strcmp(key, "startup_probe")) return true;
    if (!strcmp(key, "refresh_map") || !strcmp(key, "inventory")) return true;
    assert(!"Unknown boolean setting"); return false;
}
static double config_number(MtMod *m, const char *key) {
    (void)m;
    if (!strcmp(key, "map_view_distance")) return map_view_distance;
    if (!strcmp(key, "map_scale")) return map_scale_percent;
    if (!strcmp(key, "position_x")) return manual_x;
    if (!strcmp(key, "position_y")) return manual_y;
    if (!strcmp(key, "interval_frames")) return 120;
    if (!strcmp(key, "refresh_frames")) return 30;
    assert(!"Unknown numeric setting"); return 0;
}
static const char *config_string(MtMod *m, const char *key) {
    (void)m;
    if (!strcmp(key, "status_key")) return "F8";
    if (!strcmp(key, "snapshot_key")) return "F8";
    if (!strcmp(key, "toggle_key")) return "F9";
    if (!strcmp(key, "zoom_key")) return zoom_shortcut;
    if (!strcmp(key, "fullscreen_key")) return fullscreen_shortcut;
    if (!strcmp(key, "map_corner")) return corner;
    assert(!"Unknown key setting"); return "";
}
static int key_down(MtMod *m, const char *key) {
    (void)m;
    if (!strcmp(key, "M") || !strcmp(key, "F5")) return fullscreen_down;
    if (!strcmp(key, "F8")) return key_down_now;
    if (!strcmp(key, "F9")) return toggle_now;
    if (!strcmp(key, "F10") || !strcmp(key, "F6")) return zoom_key;
    assert(!"Unknown keyboard key"); return false;
}
static const char *data_dir(MtMod *m) { (void)m; return directory; }
static uint64_t frame(void) { return frame_now; }

static void step(uint64_t number, bool key) {
    frame_now = number; key_down_now = key;
    MtEvent event = {.name = "FrameStart", .frame = number};
    assert(frame_handler(&mod, &event, frame_user) == MT_EVENT_CONTINUE);
    invoke("canvas_native_phase", 0, 0);
}
static void invoke_ctx(const char *name, MtHookCtx *ctx) {
    for (unsigned i = 0; i < nhooks; ++i) if (!strcmp(hooks[i].name, name)) {
        MtHookCtx original = *ctx;
        allow_register_override=!strcmp(name,"pokemon_expand")||!strcmp(name,"guard_draw");
        assert(hooks[i].fn(ctx, hooks[i].user) == MT_CONTINUE);
        if (allow_register_override) {int r=!strcmp(name,"guard_draw")?8:28;original.regs[r]=ctx->regs[r];}
        allow_register_override=false;
        assert(!memcmp(ctx, &original, sizeof original)); return;
    }
    assert(!"Missing hook");
}
static void invoke(const char *name, uint64_t x0, uint64_t x21) {
    MtHookCtx ctx = {0}; ctx.regs[0] = x0; ctx.regs[21] = x21; ctx.regs[2] = HEAP + 0x1f0000;
    ctx.regs[19] = x0;
    ctx.regs[8] = HEAP + 0xa0000 + 0x63bd0;
    invoke_ctx(name, &ctx);
}

static void prepare_memory(void) {
    const uint64_t manager = HEAP + 0x1000, owner = HEAP + 0x90000, render = HEAP + 0xa0000;
    const uint64_t widget = HEAP + 0x110000, ref = HEAP + 0x111000, plc = HEAP + 0x112000;
    const uint64_t object = HEAP + 0x113000, layout = HEAP + 0x114000;
    u64(MAIN + 0x35aebf8, manager); u64(MAIN + 0x3561780, owner); u64(owner + 0x1200, render);
    u64(owner + 0x18, HEAP + 0x172000); u64(owner + 0x20, 4);
    u64(HEAP + 0x172018, HEAP + 0x174000);
    u64(HEAP + 0x174000, HEAP + 0x175000); u16(HEAP + 0x174008, 1);
    u64(HEAP + 0x175000, HEAP + 0x176000); u64(HEAP + 0x175008, 1);
    u64(owner + 0x10f0, HEAP + 0x170000); u64(HEAP + 0x170000, HEAP + 0x170100);
    u64(HEAP + 0x170010, 2);
    construct(HEAP + 0x160000); select_canvas(HEAP + 0x160000);
    u64(MAIN + 0x3561928, HEAP + 0x18f000); u64(HEAP + 0x18f030, HEAP + 0x190000);
    u64(HEAP + 0x190000, HEAP + 0x191000); u64(HEAP + 0x191238, MAIN + 0x2df72c);
    u64(HEAP + 0x94098, HEAP + 0x192000); native_blocked = false;
    u64(MAIN + 0x3561710, HEAP + 0x94000); u8(HEAP + 0x94018, 1); u32(HEAP + 0x9408c, 36);
    u64(widget + 0x38, ref); u16(ref,118); u32(widget + 0x98,11); u32(widget + 0xa4, 1);
    u64(ref + 0x10, plc); u64(plc + 0x28, object); u64(object + 0x10, layout);
    u64(manager + 0x84808 + 0x1030, HEAP + 0x124000); u64(manager + 0x84808 + 0x1038, 1);
    u64(HEAP + 0x124000, HEAP + 0x125000);
    u32(HEAP + 0x125008, 12345); u32(HEAP + 0x12500c, 2);
    u64(HEAP + 0x125020, HEAP + 0x126000); u64(HEAP + 0x125028, HEAP + 0x127000);
    u64(HEAP + 0x126000, HEAP + 0x128000); u64(HEAP + 0x126008, 1); u64(HEAP + 0x128000, plc);
    u64(HEAP + 0x127000, HEAP + 0x129000); u64(HEAP + 0x127008, 1); u64(HEAP + 0x127010, 1);
    u64(HEAP + 0x129000, plc);
    u64(layout + 32, HEAP + 0x116000); u16(layout + 146, 2);
    u64(HEAP + 0x116008, HEAP + 0x117000); u64(HEAP + 0x116010, HEAP + 0x118000);
    u64(HEAP + 0x117008, layout + 64); u64(HEAP + 0x117010, HEAP + 0x119000);
    const char name[] = "Map \"player\"\nmarker";
    put(HEAP + 0x120000, name, sizeof name);
    for (int i = 0; i < 2; ++i) {
        uint64_t pane = HEAP + 0x118000 + (uint64_t)i * 0x1000;
        u64(pane + 176, HEAP + 0x120000); u16(pane + 272, sizeof name - 1);
        float unit_scale[2] = {1,1}; put(pane + 0xf4, unit_scale, sizeof unit_scale);
        u64(pane + 216, layout); u32(pane + 260, 0x100); u8(pane + 275, 255);
        u64(pane + 224, HEAP + 0x121000 + (uint64_t)i * 0x100);
    }
    float matrix[16] = {0}; matrix[0] = matrix[5] = matrix[10] = matrix[15] = 1.0f;
    put(HEAP + 0x121000, matrix, sizeof matrix);
    matrix[0] = NAN; put(HEAP + 0x121100, matrix, sizeof matrix);
    u64(render + 0x63bd0, HEAP + 0x1f0000); u8(render + 0x63bf0, 1);
    u64(render + 0x63bd8, HEAP + 0x1f0100);
}

static uint8_t byte_at(uint64_t address) { uint8_t value; assert(mem_read(address, &value, 1) == MT_OK); return value; }

static void overlay_scenario(void) {
    prepare_memory(); collect = false; show_map = true; allow_writes = true;
    const uint64_t widget = HEAP + 0x110000, render = HEAP + 0xa0000;
    const uint64_t alpha = HEAP + 0x119000 + 275, anim_alpha = HEAP + 0x118000 + 275;
    const uint64_t requested = render + 0x63bf1, dirty = render + 0x63bf0;
    const char anim_name[] = "Null_ani_all", base_name[] = "Win_0200_base_minimap";
    put(HEAP + 0x120000, anim_name, sizeof anim_name); u16(HEAP + 0x118000 + 272, sizeof anim_name - 1);
    put(HEAP + 0x120100, base_name, sizeof base_name); u64(HEAP + 0x119000 + 176, HEAP + 0x120100);
    u16(HEAP + 0x119000 + 272, sizeof base_name - 1);
    step(1, false); invoke("minimap_texture_request", 0, widget);
    u32(widget + 0xa4, 0); invoke("canvas_native_phase", 0, 0); u32(widget + 0xa4, 1);
    u8(anim_alpha, 0); u8(alpha, 0); step(2, false);
    unsigned guarded_before = writes;
    u64(HEAP + 0x119000 + 176, HEAP + 0x120200);
    invoke("pane_draw_01", HEAP + 0x119000, 0); assert(writes == guarded_before);
    u64(HEAP + 0x119000 + 176, HEAP + 0x120100);
    invoke("pane_draw_00", HEAP + 0x118000, 0); invoke("pane_draw_01", HEAP + 0x119000, 0);
    assert(byte_at(alpha) == 255 && byte_at(anim_alpha) == 255);
    step(3, false); invoke("minimap_update", widget, 0);
    assert(byte_at(alpha) == 0 && byte_at(anim_alpha) == 0);
    toggle_now = true; step(4, false); invoke("pane_draw_01", HEAP + 0x119000, 0); assert(byte_at(alpha) == 0);
    step(5, false); invoke("pane_draw_01", HEAP + 0x119000, 0); assert(byte_at(alpha) == 0);
    toggle_now = false; step(6, false); toggle_now = true; step(7, false);
    invoke("pane_draw_01", HEAP + 0x119000, 0); assert(byte_at(alpha) == 255);
    show_map = false; toggle_now = false; step(8, false); assert(byte_at(alpha) == 0);
    show_map = true; step(9, false);
    /* Native menu opacity is untouched; a partial fade is restored exactly. */
    u8(anim_alpha, 255); u8(alpha, 255); step(10, false);
    unsigned before = writes; invoke("pane_draw_01", HEAP + 0x119000, 0); assert(writes == before);
    u8(anim_alpha, 64); u8(alpha, 64); step(11, false);
    invoke("pane_draw_01", HEAP + 0x119000, 0); assert(byte_at(alpha) == 255);
    step(12, false); invoke("minimap_update", widget, 0); assert(byte_at(alpha) == 64);
    /* Requests reuse pending work. Dirty/visibility flags are not forced. */
    u8(anim_alpha, 0); u8(alpha, 0); step(30, false); invoke("minimap_render_entry", render, 0);
    assert(byte_at(requested) == 1 && byte_at(dirty) == 1);
    u8(requested, 0); u8(dirty, 0); step(60, false); invoke("minimap_render_entry", render, 0);
    assert(byte_at(requested) == 0);
    u8(dirty, 1); u64(render + 0x63bd8, 0); step(90, false); invoke("minimap_render_entry", render, 0);
    assert(byte_at(requested) == 0);
    u64(render + 0x63bd8, HEAP + 0x1f0100); step(120, false);
    invoke("minimap_render_entry", HEAP + 0xb0000, 0); assert(byte_at(requested) == 0);
    invoke("minimap_render_entry", render, 0); assert(byte_at(requested) == 1);
    u8(requested, 0); step(121, false); invoke("minimap_render_entry", render, 0); assert(byte_at(requested) == 0);
    show_map = false; step(150, false); invoke("minimap_render_entry", render, 0); assert(byte_at(requested) == 0);
    /* New areas require recapture; stale layout chains cannot receive writes. */
    show_map = true; u8(HEAP + 0x94018, 2); step(180, false);
    before = writes; invoke("pane_draw_01", HEAP + 0x119000, 0); assert(writes == before);
    invoke("minimap_texture_request", 0, widget); step(181, false);
    invoke("pane_draw_01", HEAP + 0x119000, 0); assert(byte_at(alpha) == 255);
    u64(HEAP + 0x113000 + 0x10, 0); before = writes; step(182, false);
    invoke("pane_draw_01", HEAP + 0x119000, 0); assert(writes == before);
    assert(writes > 0 && guest_calls == 0 && register_writes == 0);
    /* Retained native assembly: prepare mask/icon alpha before the guest copies
       it, call only in closed/closing states, and do not restore at FrameStart. */
    u64(HEAP + 0x113000 + 0x10, HEAP + 0x114000);
    invoke("minimap_texture_request", 0, widget); u32(widget + 0xa4, 0);
    u8(alpha, 0); u8(anim_alpha, 0); step(190, false);
    invoke("minimap_update", widget, 0); assert(guest_calls == 1 && byte_at(alpha) == 255);
    assert(*(uint32_t *)mapped(widget + 0xa4, 4) == 0);
    step(191, false); assert(byte_at(alpha) == 255); /* No global restore gap. */
    invoke("minimap_update", widget, 0); invoke("minimap_update", widget, 0);
    assert(guest_calls == 3 && byte_at(alpha) == 255); /* Both updates generate icons, even with the same host-frame number. */
    u32(widget + 0xa4, 3); step(192, false); invoke("minimap_update", widget, 0);
    assert(guest_calls == 3);
    invoke("minimap_compose", widget, 0); assert(byte_at(alpha) == 255 && guest_calls == 3);
    toggle_now = true; step(193, false); assert(byte_at(alpha) == 0);
    invoke("minimap_compose", widget, 0); assert(byte_at(alpha) == 0);
    toggle_now = false; step(194, false); toggle_now = true; step(195, false);
    u32(widget + 0xa4, 0); invoke("minimap_update", widget, 0); assert(guest_calls == 4);
    show_map = false; step(196, false); invoke("minimap_update", widget, 0); assert(guest_calls == 4);
    show_map = true; fail_guest = true; step(197, false); invoke("minimap_update", widget, 0); assert(guest_calls == 5);
    fail_guest = false; step(198, false); invoke("minimap_update", widget, 0); assert(guest_calls == 6);
    /* Simulate the engine recomputing opacity after map assembly. Null parents
       must be corrected here even when their own draw callback never runs. */
    for (int i = 0; i < 4; ++i) {
        char name[32]; snprintf(name, sizeof name, "map_alpha_%d", i);
        u8(anim_alpha, 0); invoke(name, HEAP + 0x118000, 0); assert(byte_at(anim_alpha) == 255);
    }
    before = writes; invoke("map_alpha_0", HEAP + 0x11a000, 0); assert(writes == before);
    /* Queue tracing sees only map callers, does not enable a disabled canvas,
       and counts consumption only for matching, recently queued records. */
    const uint64_t queue = HEAP + 0x160000, desc = HEAP + 0x164000, destination = HEAP + 0x168000;
    u64(queue + 0xd0, destination); u64(queue + 0xd8, 0);
    u64(desc, HEAP + 0x1f0000); u64(desc + 8, 123); u8(desc + 0x6c, 5);
    u64(queue + 0x38, HEAP + 0x16b000); u64(HEAP + 0x16b010, HEAP + 0x16c000);
    u16(HEAP + 0x16b000, 3); u32(queue + 0x98,32);
    u64(HEAP + 0x16c028, HEAP + 0x16d000); u64(HEAP + 0x16d010, HEAP + 0x16a000);
    u64(HEAP + 0x16a020, HEAP + 0x16e000); u64(HEAP + 0x16e010, HEAP + 0x16f000);
    u64(HEAP + 0x16f000 + 216, HEAP + 0x16a000); u8(HEAP + 0x16f000 + 275, 0);
    MtHookCtx queued = {0}; queued.regs[8] = queue; queued.regs[1] = desc;
    queued.regs[30] = MAIN + 0x1234; invoke_ctx("map_enqueue", &queued);
    queued.regs[30] = MAIN + 0xf63f20; invoke_ctx("map_enqueue", &queued);
    put(destination, mapped(desc, 0x70), 0x70); u64(queue + 0xd8, 1);
    MtHookCtx consume = {0}; consume.regs[0] = queue; consume.regs[1] = destination;
    invoke_ctx("map_consume", &consume);
    u64(destination, 0); invoke_ctx("map_consume", &consume); /* Reject reused/mismatched record. */
    invoke("pane_draw_00", HEAP + 0x16f000, 0);
    assert(byte_at(HEAP + 0x16f000 + 275) == 0 && *(uint32_t *)mapped(queue + 0x90, 4) == 2);
    u16(HEAP + 0x16a000 + 146, 1);
    u64(HEAP + 0x16e008, HEAP + 0x16a000 + 64);
    u64(HEAP + 0x16f000 + 224, HEAP + 0x121000);
    collect = true; step(240, true);
    assert(byte_at(queue + 0xc8) == 0 && canvas_opens == 1);
    /* The menu takes over. Hide/show never clears its client bit or closes. */
    u8(queue + 0xc8, 2); show_map = false; step(241, false);
    assert(byte_at(queue + 0xc8) == 2 && canvas_closes == 0);
    show_map = true; step(242, false); assert(byte_at(queue + 0xc8) == 2);
    native_close(queue, true); step(270, false);
    assert(canvas_opens == 2 && byte_at(queue + 0xc8) == 0);
    show_map = false; step(271, false); assert(canvas_closes == 0);
    /* A missing pointer and a standalone reset are never cleanup proof. */
    select_canvas(0); show_map = true; step(300, false); assert(canvas_opens == 2);
    invoke("diag_cache_reset_direct", queue, 0);
    select_canvas(queue); step(301, false); assert(canvas_opens == 2);
    u64(queue + 0x38, 0); step(302, false); assert(canvas_opens == 2);
    u64(queue + 0x38, HEAP + 0x16b000); step(331, false); assert(canvas_opens == 2);
    show_map = false; step(332, false);
    assert(byte_at(queue + 0xc8) == 0 && canvas_closes == 0 && inactive_assemblies == 0);
    /* A fully closed map rebinds once; F9/config-off restores the default.
       Reopening/closing requires a fresh bind, and stale chains get no calls. */
    u32(widget + 0xa4, 0); show_map = true; step(400, false);
    unsigned bindings = terrain_binds;
    assert(bindings > 0); step(401, false); assert(terrain_binds == bindings);
    show_map = false; unsigned resets = terrain_restores; step(402, false);
    assert(terrain_restores == resets + 1);
    show_map = true; u32(widget + 0xa4, 3); step(403, false);
    assert(terrain_binds == bindings);
    u32(widget + 0xa4, 5); step(404, false); assert(terrain_binds == bindings);
    u32(widget + 0xa4, 0); step(405, false); assert(terrain_binds == bindings + 1);
    u64(HEAP + 0x113000 + 0x10, 0); show_map = false; resets = terrain_restores; step(406, false);
    assert(terrain_restores == resets);
    step(407, true);
    /* Same-stage indoor -> outdoor startup, with no native menu bind. */
    u64(HEAP + 0x113010, HEAP + 0x114000); u16(HEAP + 0x111000, 118);
    u64(HEAP + 0x90018, HEAP + 0x180000); u64(HEAP + 0x90020, 501);
    u64(HEAP + 0x180018, HEAP + 0x174000);
    u64(HEAP + 0x180000 + 118 * 8, HEAP + 0x184000);
    u64(HEAP + 0x184000, HEAP + 0x185000); u16(HEAP + 0x184008, 1);
    u64(HEAP + 0x185000, HEAP + 0x188000); u64(HEAP + 0x185008, 1); u64(HEAP + 0x188000, widget);
    u64(MAIN + 0x3561928, HEAP + 0x18f000); u64(HEAP + 0x18f030, HEAP + 0x190000);
    u64(HEAP + 0x190000, HEAP + 0x191000); u64(HEAP + 0x191238, MAIN + 0x2df72c);
    u64(HEAP + 0x94098, HEAP + 0x192000);
    show_map = true; native_blocked = true;
    unsigned initial_binds = terrain_binds; step(450, false);
    assert(terrain_binds == initial_binds);
    native_blocked = false; u8(dirty, 1); u8(requested, 0); step(480, false);
    assert(terrain_binds == initial_binds + 1 && byte_at(requested) == 1);
    invoke("minimap_update", widget, 0); assert(byte_at(alpha) == 255);
    native_blocked = true; step(481, false); assert(byte_at(alpha) == 0);
    native_blocked = false; step(482, false); invoke("minimap_update", widget, 0); assert(byte_at(alpha) == 255);
    show_map = false; step(483, false);
    /* Translation uses the captured root's local matrix and never accumulates. */
    const char root_name[] = "Null_All";
    put(HEAP + 0x120000, root_name, sizeof root_name); u16(HEAP + 0x118000 + 272, sizeof root_name - 1);
    /* Recapture with a valid Null_ani_all and root fingerprint. */
    const char ani_name[] = "Null_ani_all";
    put(HEAP + 0x120100, ani_name, sizeof ani_name); u16(HEAP + 0x119000 + 272, sizeof ani_name - 1);
    /* Third node is required for the base-pane fingerprint. */
    u16(HEAP + 0x114000 + 146, 3); u64(HEAP + 0x117008, HEAP + 0x194000);
    u64(HEAP + 0x194008, HEAP + 0x114000 + 64); u64(HEAP + 0x194010, HEAP + 0x195000);
    const char bname[] = "Win_0200_base_minimap"; put(HEAP + 0x196000, bname, sizeof bname);
    u64(HEAP + 0x195000 + 216, HEAP + 0x114000); u64(HEAP + 0x195000 + 176, HEAP + 0x196000);
    u16(HEAP + 0x195000 + 272, sizeof bname - 1); u8(HEAP + 0x195000 + 275, 255);
    invoke("minimap_texture_request", 0, widget);
    u64(HEAP + 0x118000 + 0xe8, HEAP + 0x193000);
    float origin[3] = {-685, -265, 0}; put(HEAP + 0x193030, origin, sizeof origin);
    u64(MAIN + 0x35618d0, HEAP + 0x198000); u32(HEAP + 0x198048, 1920); u32(HEAP + 0x19804c, 1080);
    float initial_scale[2] = {1,1}; put(HEAP + 0x1180f4, initial_scale, 8);
    transform_scenario = true; map_scale_percent = 100; show_map = true; step(500, false);
    float *translation = mapped(HEAP + 0x193030, 12);
    assert(translation[0] == -685); /* FrameStart never moves geometry. */
    MtHookCtx boundary = {0}; boundary.regs[0] = HEAP + 0x118000; boundary.regs[30] = MAIN + 0xa71370;
    for (int pass = 0; pass < 3; ++pass) {
        put(HEAP + 0x193030, origin, sizeof origin); /* Native anchor copy. */
        invoke_ctx("map_native_update", &boundary);
        if (translation[0] != 800 || translation[1] != 305) fprintf(stderr, "Unexpected preset position: %g %g\n", translation[0], translation[1]);
        assert(translation[0] == 800 && translation[1] == 305);
        put(HEAP + 0x121030, translation, 12); /* Original native propagation. */
        put(HEAP + 0x121130, translation, 12);
    }
    invoke_ctx("map_native_update", &boundary); assert(translation[0] == 800); /* No duplicate offset. */
    unsigned before_draw = position_writes;
    invoke("pane_draw_00", HEAP + 0x118000, 0); assert(position_writes == before_draw);
    boundary.regs[0] = HEAP + 0x118000; boundary.regs[30] = MAIN + 0x1234;
    put(HEAP + 0x193030, origin, sizeof origin); invoke_ctx("map_native_update", &boundary); assert(translation[0] == -685);
    boundary.regs[30] = MAIN + 0xa71370;
    invoke_ctx("map_native_update", &boundary); assert(translation[0] == 800);
    step(501, true);
    u32(widget + 0xa4, 1); step(502, false); invoke_ctx("map_native_update", &boundary);
    assert(translation[0] == -685 && translation[1] == -265);
    u32(widget + 0xa4, 0); step(503, false); invoke_ctx("map_native_update", &boundary); assert(translation[0] == 800);
    show_map = false; step(504, false); invoke_ctx("map_native_update", &boundary); assert(translation[0] == -685);
    show_map = true; step(505, false); invoke_ctx("map_native_update", &boundary); assert(translation[0] == 800);
    /* Indoor suppression and diagnostics-off do not disable native ownership. */
    native_blocked = true; step(506, false); invoke_ctx("map_native_update", &boundary); assert(translation[0] == -685);
    native_blocked = false; collect = false; step(507, false); invoke_ctx("map_native_update", &boundary); assert(translation[0] == 800);
    collect = true; show_map = false; step(508, false); invoke_ctx("map_native_update", &boundary); assert(translation[0] == -685);
    step(509, true); /* Preserve position-only regression report. */
    float unit_scale[2] = {1,1}; float *scale = mapped(HEAP + 0x1180f4, 8);
    map_scale_percent = 75; show_map = true; step(510, false);
    for (int pass = 0; pass < 3; ++pass) {
        put(HEAP + 0x1180f4, unit_scale, sizeof unit_scale); /* Native anchor scale copy. */
        invoke_ctx("map_native_update", &boundary);
        assert(scale[0] == 0.75f && scale[1] == 0.75f);
    }
    invoke_ctx("map_native_update", &boundary); assert(scale[0] == 0.75f); /* No 0.75^2. */
    assert((*(uint32_t *)mapped(HEAP + 0x118104, 4) & 4) == 0);
    u32(widget + 0xa4, 3); step(511, false); invoke_ctx("map_native_update", &boundary); assert(scale[0] == 1);
    u32(widget + 0xa4, 0); step(512, false); invoke_ctx("map_native_update", &boundary); assert(scale[0] == 0.75f);
    show_map = false; step(513, false); invoke_ctx("map_native_update", &boundary); assert(scale[0] == 1);
    show_map = true; step(514, false); invoke_ctx("map_native_update", &boundary);
    assert(scale[0] == 0.75f && translation[0] == 868.5f); /* Scale and selected-corner placement both apply. */
    map_scale_percent = 100; invoke_ctx("map_native_update", &boundary); assert(scale[0] == 1);
    map_scale_percent = NAN; invoke_ctx("map_native_update", &boundary); assert(scale[0] == 1);
    map_scale_percent = 75; native_blocked = true; step(515, false); invoke_ctx("map_native_update", &boundary); assert(scale[0] == 1);
    native_blocked = false; collect = false; step(516, false); invoke_ctx("map_native_update", &boundary); assert(scale[0] == 0.75f);
    collect = true; map_scale_percent = 100; step(517, false); invoke_ctx("map_native_update", &boundary); assert(scale[0] == 1);
    step(518, true); /* Native scale regression snapshot. */
    map_scale_percent = 75; show_map = true;
    step(520, false); invoke_ctx("map_native_update", &boundary);
    u64(MAIN + 0x35618d0, HEAP + 0x198000); u32(HEAP + 0x198048, 1920); u32(HEAP + 0x19804c, 1080);
    float world_center[3] = {-565,-185,0}; put(HEAP + 0x121030, world_center, 12);
    float point[2] = {595,825}; put(desc + 0x48, point, 8); u32(desc + 0x18, 32); u32(desc + 0x1c, 40); u8(desc + 0x6c, 8);
    queued.regs[30] = MAIN + 0xf6455c; invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70);
    invoke_ctx("map_consume", &consume);
    float *adjusted = mapped(destination + 0x48, 8);
    assert(adjusted[0] == 545 && adjusted[1] == 800);
    assert(*(int32_t *)mapped(destination + 0x18, 4) == 24); /* Icon size follows the75% map. */
    assert(*(int32_t *)mapped(destination + 0x1c, 4) == 30);
    unsigned correction_writes = writes; invoke_ctx("map_consume", &consume); assert(writes == correction_writes);
    u32(desc + 0x18, 486); u32(desc + 0x1c, 486); u8(desc + 0x6c, 5);
    queued.regs[30] = MAIN + 0xf63f20; invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70);
    invoke_ctx("map_consume", &consume); assert(*(int32_t *)mapped(destination + 0x18, 4) == 365);
    correction_writes = writes; invoke_ctx("map_consume", &consume); assert(writes == correction_writes);
    /* Menu state excludes the correction even for a request queued closed. */
    invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70);
    u32(widget + 0xa4, 3); correction_writes = writes; invoke_ctx("map_consume", &consume); assert(writes == correction_writes);
    u32(widget + 0xa4, 0);
    /* Equivalent center at a 2560x1440 UI resolution. */
    u32(HEAP + 0x198048, 2560); u32(HEAP + 0x19804c, 1440);
    world_center[0] *= 4.0f/3; world_center[1] *= 4.0f/3; put(HEAP + 0x121030, world_center, 12);
    u32(desc + 0x18, 32); u32(desc + 0x1c, 40); queued.regs[30] = MAIN + 0xf6455c;
    invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70); invoke_ctx("map_consume", &consume);
    assert(fabsf(adjusted[0] - 545) < 0.01f && fabsf(adjusted[1] - 800) < 0.01f);
    /* View-cone dimensions follow the same single correction. */
    u32(desc + 0x18, 128); u32(desc + 0x1c, 128); u8(desc + 0x6c, 8);
    invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70); invoke_ctx("map_consume", &consume);
    assert(*(int32_t *)mapped(destination + 0x18, 4) == 96 && *(int32_t *)mapped(destination + 0x1c, 4) == 96);
    /* Tiny positive geometry never rounds down to zero. */
    u32(desc + 0x18, 1); u32(desc + 0x1c, 1);
    invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70); invoke_ctx("map_consume", &consume);
    assert(*(int32_t *)mapped(destination + 0x18, 4) == 1);
    /* Unrelated enqueue invalidates a stale map attribution in this slot. */
    invoke_ctx("map_enqueue", &queued);
    queued.regs[30] = MAIN + 0x1234; invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70);
    correction_writes = writes; invoke_ctx("map_consume", &consume); assert(writes == correction_writes);
    queued.regs[30] = MAIN + 0xf6455c;
    map_scale_percent = 100; invoke_ctx("map_native_update", &boundary);
    u32(desc + 0x18, 32); u32(desc + 0x1c, 40);
    invoke_ctx("map_enqueue", &queued); put(destination, mapped(desc, 0x70), 0x70); invoke_ctx("map_consume", &consume);
    assert(*(int32_t *)mapped(destination + 0x18, 4) == 32 && *(int32_t *)mapped(destination + 0x1c, 4) == 40);
    step(521, true);
    /* Corner placement: scale-aware edges, changing native viewport, and
       manual adjustments independent from the native menu anchor. */
    manual_offset = false; const char *choices[] = {"Top right", "Bottom left"};
    const unsigned viewports[][2] = {{1920,1080},{2560,1440},{2560,1080}};
    const double percentages[] = {25,60,75,150};
    uint64_t test_frame = 530;
    for (unsigned v = 0; v < 3; ++v) for (unsigned s = 0; s < 4; ++s) for (unsigned c = 0; c < 2; ++c) {
        u32(HEAP + 0x198048, viewports[v][0]); u32(HEAP + 0x19804c, viewports[v][1]);
        corner = choices[c]; map_scale_percent = percentages[s]; step(test_frame++, false);
        put(HEAP + 0x193030, origin, sizeof origin); put(HEAP + 0x1180f4, unit_scale, 8);
        invoke_ctx("map_native_update", &boundary);
        float factor = (float)(percentages[s] / 100);
        float edge_x = c == 0 ? viewports[v][0] * .5f - (translation[0] + 274 * factor)
                             : translation[0] - 274 * factor + viewports[v][0] * .5f;
        float edge_y = c == 1 ? translation[1] - 280 * factor + viewports[v][1] * .5f
                             : viewports[v][1] * .5f - (translation[1] + 309 * factor);
        assert(edge_x == 6 && edge_y == 6);
        float applied[3]; memcpy(applied, translation, 12);
        invoke_ctx("map_native_update", &boundary); assert(!memcmp(applied, translation, 12));
        assert((*(uint32_t *)mapped(HEAP + 0x118104, 4) & 0x20004) == 0x20000);
    }
    u32(HEAP + 0x198048, 1920); u32(HEAP + 0x19804c, 1080);
    corner = "Top right"; map_scale_percent = 75; step(test_frame++, false);
    invoke_ctx("map_native_update", &boundary);
    assert(translation[0] == 748.5f && translation[1] == 302.25f);
    corner = "Bottom left"; step(test_frame++, false);
    invoke_ctx("map_native_update", &boundary); assert(translation[0] == -748.5f && translation[1] == -324);
    corner = "Top right"; step(test_frame++, false); /* Apply the dropdown selection directly. */
    invoke_ctx("map_native_update", &boundary); assert(translation[0] == 748.5f);
    manual_offset = true; manual_x = -40; manual_y = 30;
    invoke_ctx("map_native_update", &boundary); assert(translation[0] == 708.5f && translation[1] == 272.25f);
    u32(widget + 0xa4, 3); invoke_ctx("map_native_update", &boundary);
    assert(translation[0] == -685 && translation[1] == -265 && scale[0] == 1);
    u32(widget + 0xa4, 0); invoke_ctx("map_native_update", &boundary); assert(translation[0] == 708.5f);
    manual_x = NAN; invoke_ctx("map_native_update", &boundary); assert(translation[0] == -685);
    manual_offset = false; invoke_ctx("map_native_update", &boundary); assert(translation[0] == 748.5f);
    u32(HEAP + 0x198048, 0); invoke_ctx("map_native_update", &boundary); assert(translation[0] == -685);
    u32(HEAP + 0x198048, 1920); invoke_ctx("map_native_update", &boundary); assert(translation[0] == 748.5f);
    corner = "Top left"; step(test_frame++, false); /* Old saved choices fall back to top right. */
    invoke_ctx("map_native_update", &boundary); assert(translation[0] == 748.5f);
    step(590, true);
    /* Pre-menu title storage is created by the native helper; the DLL only
       writes the validated numeric message fields, not ownership/cache data. */
    title_scenario = true;
    u16(HEAP + 0x114000 + 146,4); u64(HEAP + 0x194008,HEAP + 0x1a6000);
    u64(HEAP + 0x1a6008,HEAP + 0x114000 + 64); u64(HEAP + 0x1a6010,HEAP + 0x1a5000);
    const char title_name[] = "txt_stage"; put(HEAP + 0x1a7000,title_name,sizeof title_name);
    u64(HEAP + 0x1a50b0,HEAP + 0x1a7000); u16(HEAP + 0x1a5110,sizeof title_name - 1);
    u64(HEAP + 0x1a50d8,HEAP + 0x114000); u8(HEAP + 0x1a5112,2); u8(HEAP + 0x1a5113,255);
    u64(widget + 0x68,HEAP + 0x1a1000); u64(HEAP + 0x1a1008,HEAP + 0x111000);
    u64(HEAP + 0x1a1010,HEAP + 0x1a2000); u64(HEAP + 0x1a2000,HEAP + 0x1a3000);
    u64(HEAP + 0x1a2010,4); title_namespace_slot = HEAP + 0x1a4000; u64(title_namespace_slot,0x12340000);
    invoke("minimap_texture_request",0,widget);
    fail_title_create = true; step(600,false); assert(title_applies == 0 && title_creates == 1);
    fail_title_create = false; step(630,false); assert(title_applies == 1 && title_shows == 1);
    step(660,false); assert(title_applies == 1 && title_creates == 2); /* No repeated rebuild. */
    u32(widget + 0xa4,3); invoke("minimap_widget",widget,0); step(690,false); assert(title_applies == 1);
    u32(widget + 0xa4,0); special_title = true; step(720,false); assert(title_applies == 2);
    special_title = false; step(750,false); assert(title_applies == 3);
    show_map = false; unsigned predicates_before = title_predicates;
    u32(HEAP + 0x1a3030,7); step(780,true); assert(title_predicates == predicates_before && title_applies == 3);
    show_map = true; step(810,false); assert(title_applies == 4);
    unsigned writes_before = writes;
    invoke("minimap_texture_request",0,widget); step(840,false);
    assert(title_applies == 5 && writes == writes_before); /* Matching native object is reused without writes. */
    u32(HEAP + 0x1a3028,6); step(870,false); assert(title_applies == 5); /* Refuse resource-owning types. */
    assert(*(uint32_t *)mapped(HEAP + 0x1a3028,4) == 6);
    u32(HEAP + 0x1a3028,0); u32(HEAP + 0x1a3030,0); fail_title_apply = true;
    step(900,false); assert(title_applies == 6 && title_shows == 5);
    fail_title_apply = false; step(930,false); assert(title_applies == 7 && title_shows == 6);
    u64(HEAP + 0x1a3010,HEAP + 0x1a3030); step(960,false); assert(title_applies == 7);
    u64(HEAP + 0x1a3010,HEAP + 0x1a3028); step(990,true);
    assert(title_applies == 8 && title_shows == 7);
    step(1000,false); u8(HEAP + 0x94018,3); step(1020,true); assert(title_applies == 9 && title_shows == 8);
    step(1030,false); step(1050,true);
    /* Native menu leaves unspecified high header bytes. They must neither
       trigger message writes nor get overwritten when a name later changes. */
    u64(HEAP + 0x1a3000,0x7100000000ull);
    invoke("minimap_widget",widget,0);
    writes_before = writes; step(1080,false);
    assert(writes == writes_before && *(uint64_t *)mapped(HEAP + 0x1a3000,8) == 0x7100000000ull);
    special_title = true; step(1110,false);
    assert(*(uint64_t *)mapped(HEAP + 0x1a3000,8) == 0x7100000000ull);
    /* Normal support output is opt-in and debounced; turning it off is immediate. */
    assert(status_messages == 0);
    step(1140,false); step(1141,true); assert(status_messages == 0);
    support_status = true; step(1142,false); step(1143,true); step(1144,true);
    assert(status_messages == 1);
    support_status = false; step(1145,false); step(1146,true); assert(status_messages == 1);
    /* Both map layers must precede HUD hints; menu/native clients retain
       original priority. Only changed ownership transitions call the engine. */
    show_map = false; step(1150,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 11 && *(uint32_t *)mapped(queue + 0x98,4) == 32);
    u32(widget + 0xa4,0); u8(queue + 0xc8,0);
    u32(widget + 0x9c,7); u32(queue + 0x9c,13);
    invoke_ctx("map_enqueue", &queued);
    show_map = true; step(1180,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 9 && *(uint32_t *)mapped(queue + 0x98,4) == 10);

    /* M changes only gameplay presentation; the frame fits90% of the viewport.
       Centre the whole asymmetric title/border envelope, and ignore fine tuning. */
    const uint32_t full_sizes[][2]={{1280,720},{1920,1080},{2560,1440},{3440,1440},{3840,2160},{720,1280}};
    for(unsigned fi=0;fi<sizeof full_sizes/sizeof *full_sizes;++fi){
        u32(HEAP+0x198048,full_sizes[fi][0]);u32(HEAP+0x19804c,full_sizes[fi][1]);
        map_scale_percent=60;manual_offset=true;show_map=true;u32(widget+0xa4,0);
        fullscreen_down=false;step(1170,false);put(HEAP+0x1180f4,unit_scale,8);invoke_ctx("map_native_update",&boundary);
        float small_position[3],small_scale[2];memcpy(small_position,translation,12);memcpy(small_scale,scale,8);
        fullscreen_down=true;step(1171,false);invoke_ctx("map_native_update",&boundary);
        float fit=fminf(full_sizes[fi][0]*.90f/548,full_sizes[fi][1]*.90f/589);
        assert(fabsf(scale[0]-fit)<0.0001f&&fabsf(scale[1]-fit)<0.0001f);
        assert(fabsf(translation[0])<0.0001f&&fabsf(translation[1]+14.5f*fit)<0.0001f);
        assert(548*scale[0]<=full_sizes[fi][0]*.90f+.01f&&589*scale[1]<=full_sizes[fi][1]*.90f+.01f);
        step(1172,false);invoke_ctx("map_native_update",&boundary);assert(fabsf(scale[0]-fit)<.0001f); /* held-key debounce */
        u32(widget+0xa4,3);step(1173,false);invoke_ctx("map_native_update",&boundary);assert(scale[0]==1&&scale[1]==1);
        u32(widget+0xa4,0);step(1174,false);invoke_ctx("map_native_update",&boundary);assert(fabsf(scale[0]-fit)<.0001f);
        fullscreen_down=false;step(1175,false);fullscreen_down=true;step(1176,false);invoke_ctx("map_native_update",&boundary);
        assert(!memcmp(scale,small_scale,8)&&!memcmp(translation,small_position,12));
        fullscreen_down=false;step(1177,false);
    }
    u32(HEAP+0x198048,1920);u32(HEAP+0x19804c,1080);
    /* A replacement shortcut works; a normal menu ignores key presses. */
    fullscreen_shortcut="F5";u32(widget+0xa4,3);fullscreen_down=true;step(1178,false);
    u32(widget+0xa4,0);step(1179,false);invoke_ctx("map_native_update",&boundary);assert(fabsf(scale[0]-.6f)<.0001f);
    fullscreen_down=false;step(1180,false);fullscreen_down=true;step(1181,false);invoke_ctx("map_native_update",&boundary);assert(scale[0]>1.5f);
    fullscreen_down=false;step(1182,false);fullscreen_down=true;step(1183,false);invoke_ctx("map_native_update",&boundary);assert(fabsf(scale[0]-.6f)<.0001f);
    fullscreen_down=false;fullscreen_shortcut="M";manual_offset=false;step(1184,false);

    toggle_now=false;step(1184,false);
    fullscreen_down=true;step(1185,false);invoke_ctx("map_native_update",&boundary);assert(scale[0]>1.5f);
    fullscreen_down=false;toggle_now=true;step(1186,false);invoke_ctx("map_native_update",&boundary);assert(scale[0]==1);
    toggle_now=false;step(1187,false);toggle_now=true;step(1188,false);invoke_ctx("map_native_update",&boundary);assert(fabsf(scale[0]-.6f)<.0001f);
    toggle_now=false;step(1189,false);
    puts("Fullscreen map: M/custom key debounce, centred90% envelope, small/large/ultrawide/portrait viewports, menu restore/resume and exact minimap restoration: PASS");
    zoom_scenario=true; map_view_distance=12600;
    float origin_zoom[2]={0,0}, extent_zoom[2]={25200,25200}, texture_zoom[2]={50400,50400};
    float player_zoom[3]={2520,0,5040};
    put(widget+0xa8,origin_zoom,8);put(widget+0xb8,extent_zoom,8);put(widget+0xb0,texture_zoom,8);
    put(HEAP+0x1c1000,player_zoom,12);u64(HEAP+0x191010,MAIN+0x2e4084);
    MtHookCtx uv={0};uv.regs[0]=widget+0x30;uv.regs[1]=8;uv.regs[3]=HEAP+0x1c0028;uv.regs[MT_REG_SP]=HEAP+0x1c0000;
    const uint64_t uv_returns[4]={0xf63bd4,0xf63bf0,0xf63c0c,0xf63c28};
    for (unsigned vertex=0;vertex<4;++vertex) {
        float native_uv[2]={vertex&1?0.75f:0.25f,vertex&2?0.75f:0.25f};
        put(uv.regs[3],native_uv,8);uv.regs[2]=vertex;uv.regs[30]=MAIN+uv_returns[vertex];
        invoke_ctx("map_zoom_uv",&uv);
        float *result=mapped(uv.regs[3],8);
        assert(fabsf(result[0]-(vertex&1?0.675f:0.425f))<0.00001f);
        assert(fabsf(result[1]-(vertex&2?0.725f:0.475f))<0.00001f);
    }
    /* Zoom glyph sizes with their offsets, centre the player, and leave the mask fixed. */
    map_scale_percent=100;
    MtHookCtx zoom_attachment={0};zoom_attachment.regs[0]=HEAP+0x118000;zoom_attachment.regs[30]=MAIN+0xa71370;
    invoke_ctx("map_native_update",&zoom_attachment);
    float zero_world[3]={0,0,0};put(HEAP+0x121030,zero_world,12);
    u32(HEAP+0x198048,1920);u32(HEAP+0x19804c,1080);
    unsigned char saved_description[0x70];memcpy(saved_description,mapped(desc,0x70),0x70);
    /* Pane8's native mask centre differs from the overall widget centre. */
    float native_map_center[2]={960,500};
    put(desc+0x48,native_map_center,8);u32(desc+0x18,486);u32(desc+0x1c,486);u8(desc+0x6c,5);
    queued.regs[30]=MAIN+0xf63f20;invoke_ctx("map_enqueue",&queued);
    float zoom_player_marker[2]={960.0f+51.2f,500.0f+102.4f};
    put(desc+0x48,zoom_player_marker,8);u32(desc+0x18,32);u32(desc+0x1c,40);u8(desc+0x6c,8);
    queued.regs[30]=MAIN+0xf66540;invoke_ctx("map_enqueue",&queued);
    put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
    float *marker_result=mapped(destination+0x48,8);
    assert(fabsf(marker_result[0]-960)<0.001f && fabsf(marker_result[1]-500)<0.001f);
    assert(*(int32_t *)mapped(destination+0x18,4)==48 && *(int32_t *)mapped(destination+0x1c,4)==60);
    zoom_player_marker[0]+=10;zoom_player_marker[1]+=20;put(desc+0x48,zoom_player_marker,8);
    invoke_ctx("map_enqueue",&queued);put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
    assert(fabsf(marker_result[0]-980)<0.001f && fabsf(marker_result[1]-540)<0.001f);
    /* A 1.5x cone has a 1.5x forward offset, keeping its tip at the player. */
    float local_anchor[2]={960+51.2f,500+102.4f};
    float cone_position[2]={local_anchor[0],local_anchor[1]+64};put(desc+0x48,cone_position,8);
    queued.vectors[10][0]=local_anchor[0];queued.vectors[9][0]=local_anchor[1];
    queued.regs[30]=MAIN+0xf6455c;invoke_ctx("map_enqueue",&queued);put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
    assert(fabsf(marker_result[0]-960)<0.001f && fabsf(marker_result[1]-596)<0.001f);
    /* A remote arrow scales size/26-pixel offset by 1.5, world separation by 2. */
    float remote_anchor[2]={local_anchor[0]+10,local_anchor[1]+20};
    float arrow_position[2]={remote_anchor[0]+26,remote_anchor[1]};put(desc+0x48,arrow_position,8);
    queued.vectors[9][0]=remote_anchor[0];queued.vectors[10][0]=remote_anchor[1];
    queued.regs[30]=MAIN+0xf663e8;invoke_ctx("map_enqueue",&queued);put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
    assert(fabsf(marker_result[0]-1019)<0.001f && fabsf(marker_result[1]-540)<0.001f);
    puts("Native Y inversion, distinct mask/widget centres, proportional cone/arrow offsets and remote-player separation: PASS");

    fullscreen_down=true;step(1185,false);invoke_ctx("map_native_update",&zoom_attachment);float full_factor=*(float *)mapped(HEAP+0x1180f4,4);
    assert(full_factor>1.5f);
    put(desc+0x48,native_map_center,8);u32(desc+0x18,486);u32(desc+0x1c,486);u8(desc+0x6c,5);queued.regs[30]=MAIN+0xf63f20;invoke_ctx("map_enqueue",&queued);
    float player_centre[2]={960+51.2f,500+102.4f};put(desc+0x48,player_centre,8);u32(desc+0x18,32);u32(desc+0x1c,40);u8(desc+0x6c,8);
    queued.regs[30]=MAIN+0xf66540;invoke_ctx("map_enqueue",&queued);put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
    assert(fabsf(marker_result[0]-960)<.001f&&fabsf(marker_result[1]-(540+(500-540)*full_factor))<.002f);
    assert(*(int32_t *)mapped(destination+0x18,4)==(int32_t)lroundf(32*1.5f*full_factor));
    fullscreen_down=false;step(1186,false);fullscreen_down=true;step(1187,false);invoke_ctx("map_native_update",&zoom_attachment);
    fullscreen_down=false;step(1188,false);assert(*(float *)mapped(HEAP+0x1180f4,4)==1);
    puts("Fullscreen queued player marker: captured enlargement factors above150%, player centring and glyph scale: PASS");

    float zoom_mask[2]={960,500};put(desc+0x48,zoom_mask,8);u32(desc+0x18,486);u32(desc+0x1c,486);u8(desc+0x6c,5);
    queued.regs[30]=MAIN+0xf63f20;invoke_ctx("map_enqueue",&queued);put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
    assert(marker_result[0]==960 && marker_result[1]==500 && *(int32_t *)mapped(destination+0x18,4)==486);
    /* Live slider values, clamping, nonfinite fallback and per-request snapshots. */
    const double zoom_inputs[]={25200,16800,14400,11200,8400,0,999999,NAN};
    const float zoom_expected[]={1,1.5,1.75,2.25,3,3,1,1.75};
    uv.regs[2]=0;uv.regs[30]=MAIN+uv_returns[0];
    for (unsigned zi=0;zi<sizeof zoom_expected/sizeof *zoom_expected;++zi) {
        map_view_distance=zoom_inputs[zi];float z=zoom_expected[zi],g=1+(z-1)*0.5f;
        invoke_ctx("map_zoom_uv",&uv);
        assert(fabsf(*(float *)mapped(uv.regs[3],4)-(0.55f-0.25f/z))<0.00001f);
        put(desc+0x48,zoom_mask,8);u32(desc+0x18,486);u32(desc+0x1c,486);
        queued.regs[30]=MAIN+0xf63f20;invoke_ctx("map_enqueue",&queued);
        put(desc+0x48,arrow_position,8);u32(desc+0x18,24);u32(desc+0x1c,24);
        queued.regs[30]=MAIN+0xf663e8;invoke_ctx("map_enqueue",&queued);
        map_view_distance=8400; /* Queued work uses its captured factors. */
        put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
        assert(fabsf(marker_result[0]-(960+10*z+26*g))<0.001f);
        assert(fabsf(marker_result[1]-(500+20*z))<0.001f);
        assert(*(int32_t *)mapped(destination+0x18,4)==(int32_t)lroundf(24*g));
    }

    /* The same world separation and visible span must survive region/texture
       size changes, including asymmetric extents and factors below one. */
    const float consistent_extents[4][2]={{25200,25200},{12600,12600},{50400,50400},{6300,50400}};
    const float consistent_textures[4][2]={{50400,50400},{25600,25600},{102400,102400},{25600,102400}};
    map_view_distance=14400;
    for(unsigned ci=0;ci<4;++ci){
        put(widget+0xb8,consistent_extents[ci],8);put(widget+0xb0,consistent_textures[ci],8);
        float corners[4][2];
        for(unsigned v=0;v<4;++v){uv.regs[2]=v;uv.regs[30]=MAIN+uv_returns[v];invoke_ctx("map_zoom_uv",&uv);memcpy(corners[v],mapped(uv.regs[3],8),8);}
        assert(fabsf((corners[1][0]-corners[0][0])*consistent_textures[ci][0]-14400)<0.02f);
        assert(fabsf((corners[2][1]-corners[0][1])*consistent_textures[ci][1]-14400)<0.02f);
        put(desc+0x48,zoom_mask,8);u32(desc+0x18,486);u32(desc+0x1c,486);u8(desc+0x6c,5);
        queued.regs[30]=MAIN+0xf63f20;invoke_ctx("map_enqueue",&queued);
        float local_player[2]={960+player_zoom[0]/consistent_extents[ci][0]*512,500+player_zoom[2]/consistent_extents[ci][1]*512};
        float displaced[2]={local_player[0]+1000/consistent_extents[ci][0]*512,local_player[1]+1000/consistent_extents[ci][1]*512};
        put(desc+0x48,displaced,8);u32(desc+0x18,32);u32(desc+0x1c,40);u8(desc+0x6c,8);
        queued.regs[30]=MAIN+0xf66540;invoke_ctx("map_enqueue",&queued);
        put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
        assert(fabsf(marker_result[0]-(960+512.0f*1000/14400))<0.002f);
        assert(fabsf(marker_result[1]-(500+512.0f*1000/14400))<0.002f);
        assert(*(int32_t *)mapped(destination+0x18,4)==44&&*(int32_t *)mapped(destination+0x1c,4)==55);
        /* Camera cone stays attached to the player at the same glyph scale. */
        float cone_here[2]={local_player[0],local_player[1]+64};put(desc+0x48,cone_here,8);
        queued.vectors[10][0]=local_player[0];queued.vectors[9][0]=local_player[1];queued.regs[30]=MAIN+0xf6455c;
        invoke_ctx("map_enqueue",&queued);put(destination,mapped(desc,0x70),0x70);invoke_ctx("map_consume",&consume);
        assert(fabsf(marker_result[0]-960)<0.002f&&fabsf(marker_result[1]-(500+64*1.375f))<0.002f);
    }
    puts("Consistent zoom: equal world coverage, world-distance marker alignment, stable glyph sizes and cone attachment across small/large/asymmetric regions and texture sizes: PASS");
    put(widget+0xb8,extent_zoom,8);put(widget+0xb0,texture_zoom,8);
    uv.regs[2]=0;uv.regs[30]=MAIN+uv_returns[0];map_view_distance=12600;invoke_ctx("map_zoom_uv",&uv);
    map_view_distance=12600;
    puts("Live viewing-distance slider, bounds, nonfinite fallback, reduced glyphs and captured request factors: PASS");
    put(desc,saved_description,sizeof saved_description);
    puts("Zoomed player/other markers, 1.5x icon dimensions and stationary native mask: PASS");
    unsigned uv_writes=writes;
    uv.regs[30]=MAIN+0x1234;invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes);
    uv.regs[30]=MAIN+uv_returns[0];uv.regs[2]=0;uv.regs[3]=HEAP+0x1c0200;
    invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes);
    uv.regs[3]=HEAP+0x1c0028;u32(widget+0xa4,3);invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes);
    u32(widget+0xa4,0);
    /* Moving the player moves the crop smoothly without integer rounding. */
    player_zoom[0]=2778.3f;put(HEAP+0x1c1000,player_zoom,12);
    invoke_ctx("map_zoom_uv",&uv);
    assert(fabsf(*(float *)mapped(uv.regs[3],4)-0.430125f)<0.00001f);
    support_status=true;extended_log=true;step(1180,false);
    map_view_distance=16800;player_zoom[0]=17640;put(HEAP+0x1c1000,player_zoom,12);
    uv_writes=writes;invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes+1);
    step(1180,true);assert(saw_crop_rejection);
    step(1180,false);map_view_distance=12600;invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes+2);
    step(1180,true);assert(saw_applied);
    /* Full four-vertex crop beyond each texture edge retains its width and
       follows both axes without clamping individual UVs or distorting terrain. */
    const float edge_positions[4][3]={{45360,0,0},{-45360,0,0},{0,0,45360},{0,0,-45360}};
    for(unsigned edge=0;edge<4;++edge) {
        put(HEAP+0x1c1000,edge_positions[edge],12);
        for(unsigned v=0;v<4;++v) {
            uv.regs[2]=v;uv.regs[30]=MAIN+uv_returns[v];
            invoke_ctx("map_zoom_uv",&uv);float *value=mapped(uv.regs[3],8);
            float ex=0.5f+edge_positions[edge][0]/50400+(v&1?0.125f:-0.125f);
            float ey=0.5f+edge_positions[edge][2]/50400+(v&2?0.125f:-0.125f);
            assert(fabsf(value[0]-ex)<0.00001f && fabsf(value[1]-ey)<0.00001f);
        }
    }
    uv.regs[2]=0;uv.regs[30]=MAIN+uv_returns[0];
    player_zoom[0]=2778.3f;put(HEAP+0x1c1000,player_zoom,12);
    MtHookCtx bad_texture={0};bad_texture.regs[24]=0x800000008ull;
    unsigned no_writes=writes,no_calls=guest_calls;
    /* Known Pokemon caller: correlate helper to resource through the exact
       native helper stack size; null+fallback is recorded without rejection. */
    MtHookCtx marker={0};marker.regs[MT_REG_SP]=HEAP+0x1d0800;
    marker.regs[30]=MAIN+0xf65a78;marker.regs[19]=4;marker.regs[4]=123;
    u16(HEAP+0x1d080c,0x2001);invoke_ctx("diag_marker_entry",&marker);
    marker.regs[MT_REG_SP]-=0xe0;marker.regs[0]=HEAP+0x1d1000;
    marker.regs[20]=55;marker.regs[21]=66;
    invoke_ctx("diag_icon_resource",&marker);
    marker.regs[0]=0;u8(marker.regs[MT_REG_SP]+0x10,1);
    invoke_ctx("diag_icon_resource",&marker);
    /* Queue -> consume -> cached view -> binding command -> renderer lookup.
       Use synthetic memory only. Changing a nested pointer must appear in
       evidence without observer writes or a deliberate native crash. */
    {
    step(1180,false);
    no_writes=writes;no_calls=guest_calls;
    const uint64_t lo=HEAP+0x1d4000,lr=HEAP+0x1d4800,lt=HEAP+0x1d5000;
    const uint64_t lv=HEAP+0x1d6000,ld=HEAP+0x1d7000,lc=HEAP+0x1d8000;
    u64(lo+0xd0,lr);u64(lo+0x2ca8,lt);u64(lo+0x2cb0,1);u64(lo+0x2cb8,100);
    u32(lt,2);u64(lt+8,lv);u64(lt+0x10,HEAP+0x1d9000);u64(lv+0x38,ld);
    MtHookCtx enqueue={0};enqueue.regs[8]=lo;enqueue.regs[9]=0;
    enqueue.regs[1]=lr;enqueue.regs[30]=MAIN+0xf667cc;
    invoke_ctx("map_enqueue",&enqueue);
    MtHookCtx consume={0};consume.regs[0]=lo;consume.regs[1]=lr;consume.regs[MT_REG_SP]=HEAP+0x1da000;
    invoke_ctx("map_consume",&consume);
    MtHookCtx binding={0};binding.regs[20]=lo;binding.regs[19]=lr;binding.regs[1]=lt;binding.regs[MT_REG_SP]=consume.regs[MT_REG_SP]-0xb0;
    unsigned lifetime_writes=writes,lifetime_calls=guest_calls,lifetime_regs=register_writes;
    invoke_ctx("diag_cache_bind",&binding);
    u32(lc,5);u64(lc+8,lt);
    MtHookCtx emit={0};emit.regs[8]=lc;emit.regs[19]=lt;emit.regs[21]=HEAP+0x1db000;invoke_ctx("diag_binding_emit",&emit);
    MtHookCtx cp={0};cp.regs[0]=lc;cp.regs[25]=lc+0x200;invoke_ctx("diag_command_copy_virtual",&cp);
    put(lc+0x200,mapped(lc,0x60),0x60);
    cp.regs[11]=lc+0x200;cp.regs[16]=lc+0x400;invoke_ctx("diag_command_copy_raw",&cp);
    put(lc+0x400,mapped(lc+0x200,0x60),0x60);
    /* Tampered source must not inherit provenance; copy miss is explicit. */
    u64(lc+8,lt+0x20);cp.regs[0]=lc;cp.regs[25]=lc+0x600;invoke_ctx("diag_command_copy_virtual",&cp);
    put(lc+0x600,mapped(lc,0x60),0x60);u64(lc+8,lt);
    MtHookCtx reader={0};reader.regs[8]=lt;reader.regs[20]=lc+0x400;reader.regs[21]=HEAP+0x1dc000;reader.regs[MT_REG_SP]=HEAP+0x1dd000;
    invoke_ctx("diag_binding_read",&reader);
    u64(reader.regs[MT_REG_SP]+0x48,lt);u64(reader.regs[MT_REG_SP]+0x40,ld);reader.regs[0]=1;
    invoke_ctx("diag_texture_lookup",&reader);
    /* Guard individual geometry, including its copy, rather than assuming a
       map-origin binding proves ownership of all following draws. */
    const uint64_t geometry=lc+0x800,copy=lc+0xa00,context=HEAP+0x1db000,backend=HEAP+0x1d9300;
    u64(lo+0xb8,backend);u64(backend+8,context);u64(context+0x418,lt);
    u32(geometry,0);u64(geometry+8,0x3f8000003f800000ull);
    MtHookCtx geo={0};geo.regs[8]=geometry;geo.regs[19]=context;geo.regs[MT_REG_SP]=consume.regs[MT_REG_SP]-0x140;
    u64(geo.regs[MT_REG_SP]+0x70,MAIN+0xebedd8);invoke_ctx("diag_geometry_emit",&geo);
    cp.regs[0]=geometry;cp.regs[25]=copy;invoke_ctx("diag_command_copy_virtual",&cp);put(copy,mapped(geometry,0x60),0x60);
    u64(reader.regs[21]+8,HEAP+0x1de000);u64(HEAP+0x1de0d8,HEAP+0x1d9000);u32(HEAP+0x1d9008,1);
    MtHookCtx draw=reader;draw.regs[8]=0;draw.regs[20]=copy;
    allow_register_override=true;
    invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0); /* Valid draw untouched. */
    draw.regs[8]=0;invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0); /* One-shot. */
    u64(lv+0x38,0x800000008ull);invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==8);
    draw.regs[8]=0;fail_register_override=true;invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0);fail_register_override=false;
    u64(lv+0x38,0);invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0); /* Native NULL. */
    u64(lv+0x38,ld);u64(copy+8,123);invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0); /* Reused geometry. */
    u64(copy+8,0x3f8000003f800000ull);draw.regs[20]=copy+0x100;invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0); /* Unowned. */
    draw.regs[20]=copy;u32(widget+0xa4,3);u64(lv+0x38,0x800000008ull);invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0); /* Menu. */
    u32(widget+0xa4,0);u64(lv+0x38,ld);allow_register_override=false;
    assert(register_writes==lifetime_regs+2 && writes==lifetime_writes && guest_calls==lifetime_calls);
    extended_log=false;step(1180,false);draw.regs[8]=0;u64(lv+0x38,0x800000008ull);
    unsigned off_regs=register_writes,off_writes=writes,off_calls=guest_calls;
    invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==8 && register_writes==off_regs+1);
    assert(writes==off_writes && guest_calls==off_calls);
    draw.regs[8]=0;u64(lv+0x38,ld);invoke_ctx("guard_draw",&draw);assert(draw.regs[8]==0);
    extended_log=true;step(1180,false);
    no_writes=writes;no_calls=guest_calls;
    puts("Release guard remains active with extended diagnostics OFF; valid texture untouched: PASS");

    lifetime_regs=register_writes;
    puts("Guard: owned copied draw, valid draw, unreadable descriptor, host refusal, NULL fallback, stale/unowned geometry and menu exclusion: PASS");
    /* Observe a reset and changed nested descriptor, while both descriptors
       remain readable. This tests comparison, not crash prevention. */
    MtHookCtx reset={0};reset.regs[0]=lo;invoke_ctx("diag_cache_reset_direct",&reset);
    u64(lv+0x38,ld+0x100);u64(reader.regs[MT_REG_SP]+0x40,ld+0x100);
    invoke_ctx("diag_texture_lookup",&reader);
    assert(writes==no_writes && guest_calls==no_calls && register_writes==lifetime_regs);
    /* Restore the earlier overlay fixture after registering a second canvas. */
    invoke_ctx("map_enqueue",&queued);
    /* Existing F8 dump below must include both healthy and changed samples. */
    }
    /* Invalid native texture: trace the lookup and command immediately;
       diagnostics must not write registers, guest memory or call the guest. */
    bad_texture.regs[MT_REG_SP]=HEAP+0x1d0000;
    bad_texture.regs[21]=HEAP+0x1d0100;
    bad_texture.regs[20]=HEAP+0x1d0200;
    bad_texture.regs[22]=HEAP+0x1d0200;
    bad_texture.regs[27]=27;
    u64(HEAP+0x1d0040,0x800000008ull);u64(HEAP+0x1d0048,HEAP+0x1d0300);
    invoke_ctx("diag_texture_lookup",&bad_texture);
    unsigned reg_before=register_writes;
    invoke_ctx("diag_ui_texture",&bad_texture);assert(saw_bad_pointer);
    assert(lifetime_good>0 && lifetime_changed>0 && lifetime_reset>0);
    assert(lineage_virtual>0 && lineage_raw>0 && lineage_chained>0 && lineage_miss>0);
    assert(provenance_reports==1 && saw_lookup_match && saw_resource_actor && saw_resource_fallback && register_writes==reg_before);
    unsigned notices_before=notifications;step(1180,false);assert(notifications==notices_before+1);
    invoke_ctx("diag_ui_texture",&bad_texture);step(1180,false);
    assert(provenance_reports==1 && notifications==notices_before+1);

    assert(writes==no_writes && guest_calls==no_calls);
    support_status=false;extended_log=false;step(1180,false);unsigned reports_before=trace_reports;
    toggle_now=false;step(1180,false);notices_before=notifications;toggle_now=true;step(1180,false);step(1180,false);
    assert(notifications==notices_before);toggle_now=false;step(1180,false);
    toggle_now=true;step(1180,false);assert(notifications==notices_before);
    toggle_now=false;step(1180,false);

    invoke_ctx("diag_ui_texture",&bad_texture);step(1180,false);assert(trace_reports==reports_before);
    puts("Private tracing: immediate matched lookup evidence; no guest/register writes; deferred one-time notification and repeat throttling: PASS");
    puts("Edge zoom: 1.5x and 2x both apply at the old rejection boundary; suspicious UI pointer logged read-only; logging-off stops periodic output: PASS");
    zoom_key=true;step(1180,false);zoom_key=false;step(1180,false);
    uv_writes=writes;invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes);
    /* Remapping the independent zoom key works and a held key toggles once. */
    zoom_shortcut="F6";zoom_key=true;step(1180,false);step(1180,false);
    uv_writes=writes;invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes+1);
    zoom_key=false;toggle_now=false;step(1180,false);
    toggle_now=true;step(1180,false);
    uv_writes=writes;invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes);
    toggle_now=false;step(1180,false);toggle_now=true;step(1180,false);
    invoke_ctx("map_zoom_uv",&uv);assert(writes==uv_writes+1);
    toggle_now=false;zoom_shortcut="F10";step(1180,false);
    puts("Player-centred native UV crop, subpixel following, menu exclusion, caller/stack guards: PASS");
    puts("Separate visibility/zoom shortcuts, custom zoom key, held-key debounce and preserved zoom selection: PASS");
    zoom_scenario=false;
    unsigned order_before = order_calls; step(1181,false); assert(order_calls == order_before);
    u32(widget + 0xa4,1); step(1182,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 11 && *(uint32_t *)mapped(queue + 0x98,4) == 32);
    u32(widget + 0xa4,0); u8(queue + 0xc8,2); step(1183,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 11 && *(uint32_t *)mapped(queue + 0x98,4) == 32);
    u8(queue + 0xc8,0); step(1215,false);
    assert(*(uint32_t *)mapped(queue + 0x98,4) == 10);
    /* A foreign priority change supersedes the lease and is never undone. */
    u32(widget + 0x98,17); u32(queue + 0x98,44); show_map = false; step(1216,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 17 && *(uint32_t *)mapped(queue + 0x98,4) == 44);
    show_map = true; step(1250,false); show_map = false; step(1251,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 17 && *(uint32_t *)mapped(queue + 0x98,4) == 44);
    /* Failed dispatch retries without inventing a saved/native priority. */
    fail_order = true; show_map = true; step(1285,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 17 && *(uint32_t *)mapped(queue + 0x98,4) == 44);
    fail_order = false; step(1286,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 9 && *(uint32_t *)mapped(queue + 0x98,4) == 10);
    /* Native takeover restores the canvas priority before sharing it. */
    u8(queue + 0xc8,2); step(1287,false);
    assert(*(uint32_t *)mapped(queue + 0x98,4) == 44);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 17);
    u8(queue + 0xc8,0); step(1320,false);
    assert(*(uint32_t *)mapped(queue + 0x98,4) == 10);
    /* Temporarily missing links defer restoration, retaining saved priorities. */
    u64(widget + 0x38,0); u64(queue + 0x38,0); show_map = false;
    order_before = order_calls; step(1321,false); assert(order_calls == order_before);
    u64(widget + 0x38,HEAP + 0x111000); u64(queue + 0x38,HEAP + 0x16b000);
    step(1322,false);
    assert(*(uint32_t *)mapped(widget + 0x98,4) == 17 && *(uint32_t *)mapped(queue + 0x98,4) == 44);
    show_map = true; step(1355,false);
    /* Replaced map/canvas references must never receive a restoring call. */
    u64(widget + 0x38,HEAP + 0x11a000); u64(queue + 0x38,HEAP + 0x16b100);
    show_map = false; order_before = order_calls; step(1356,false); assert(order_calls == order_before);
    /* Retired map/canvas references must never receive a restoring call. */
    u64(widget + 0x38,0); u64(queue + 0x38,0); show_map = false;
    order_before = order_calls; step(1357,false); assert(order_calls == order_before);
    u64(widget + 0x38,HEAP + 0x111000); u64(queue + 0x38,HEAP + 0x16b000);
    assert(*(uint32_t *)mapped(widget + 0x9c,4) == 7 && *(uint32_t *)mapped(queue + 0x9c,4) == 13);
    puts("HUD layering: both layers, menu restore, native clients, no repeated calls, foreign changes, faults and retired references: PASS");
    assert(automatic_status_messages>0&&support_notifications>0);
    puts("Automatic error status/notification works independently of F8 and extended logging; manual shortcut remains gated: PASS");
    puts("Optional F8 status logging and debounce: PASS");
    puts("Native title header padding preservation and reuse: PASS");
    puts("Title native creation/reuse, localized ID input, menu exclusion, disabled-minimap suppression and fault recovery: PASS");
    puts("Corner presets, 6-unit padding, default scale, manual offsets and menu restore: PASS");
    assert(register_writes == 3); /* Two accepted skips (logging ON/OFF) and one refused write. */
    puts("Opacity propagation, queue attribution/consumption, canvas nonmutation, composition and context tests: PASS");
}

static void pokemon_scenario(void) {
    prepare_memory();show_map=true;allow_writes=true;
    const uint64_t widget=HEAP+0x110000,sp=HEAP+0x1d0000,manager=HEAP+0x18f000,vector=HEAP+0x1d1000;
    const char anim[]="Null_ani_all",name[]="Win_0200_base_minimap";
    put(HEAP+0x120000,anim,sizeof anim);u16(HEAP+0x118110,sizeof anim-1);
    put(HEAP+0x120100,name,sizeof name);u64(HEAP+0x1190b0,HEAP+0x120100);u16(HEAP+0x119110,sizeof name-1);
    step(1,false);invoke("minimap_texture_request",0,widget);u32(widget+0xa4,0);step(2,false);
    u32(manager+0x2c4,1);u32(manager+0x2c0,64);u64(manager+0x2b8,vector);u16(vector,0x1010);
    u16(sp+0xc,0x1010);u64(sp+0x18,widget);
    MtHookCtx c={0};c.regs[MT_REG_SP]=sp;c.regs[23]=manager;c.regs[19]=4;
    unsigned before_writes=writes,before_calls=guest_calls;
    invoke_ctx("pokemon_expand",&c);assert(register_writes==0 && c.regs[28]==0); /* Off by default. */
    pokemon_markers=true;invoke_ctx("pokemon_expand",&c);assert(register_writes==1 && c.regs[28]==1);
    invoke_ctx("pokemon_expand",&c);assert(register_writes==1); /* Already accepted. */
    assert(writes==before_writes && guest_calls==before_calls);
    c.regs[28]=0;pokemon_markers=false;invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    pokemon_markers=true;u32(widget+0xa4,3);invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    u32(widget+0xa4,1);invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    u32(widget+0xa4,0);u64(sp+0x18,widget+0x100);invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    u64(sp+0x18,widget);u16(sp+0xc,0x1011);invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    u16(sp+0xc,0x1010);c.regs[25]=1;invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    c.regs[25]=0;c.regs[23]=manager+8;invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    c.regs[23]=manager;u32(manager+0x2c4,65);invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    u32(manager+0x2c4,1);u64(manager+0x2b8,0);invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    u64(manager+0x2b8,vector);c.regs[19]=0;invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    c.regs[19]=1024;invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    c.regs[19]=4;c.regs[MT_REG_SP]=0;invoke_ctx("pokemon_expand",&c);assert(register_writes==1);
    c.regs[MT_REG_SP]=sp;fail_register_override=true;invoke_ctx("pokemon_expand",&c);assert(register_writes==2 && c.regs[28]==0);
    fail_register_override=false;
    toggle_now=true;step(3,false);invoke_ctx("pokemon_expand",&c);assert(register_writes==2);
    toggle_now=false;step(4,false);toggle_now=true;step(5,false);
    invoke_ctx("pokemon_expand",&c);assert(register_writes==3 && c.regs[28]==1);
    c.regs[28]=0;show_map=false;step(6,false);invoke_ctx("pokemon_expand",&c);assert(register_writes==3);
    show_map=true;toggle_now=false;native_blocked=true;step(7,false);invoke_ctx("pokemon_expand",&c);assert(register_writes==3);
    native_blocked=false;step(8,false);invoke_ctx("pokemon_expand",&c);assert(register_writes==4 && c.regs[28]==1);
    puts("Pokemon markers: optional map-local bit, menu/transition/indoors exclusion, live toggles, actor/manager/index/capacity/stack checks and host failure handling: PASS");
}

static void lifecycle_scenario(const char *mode) {
    prepare_memory();
    show_map = allow_writes = true;
    const uint64_t widget = HEAP + 0x110000, first = HEAP + 0x160000, next = HEAP + 0x154000;
    const uint64_t registry = HEAP + 0x170000;
    const char anim[] = "Null_ani_all", name[] = "Win_0200_base_minimap";
    put(HEAP + 0x120000, anim, sizeof anim); u16(HEAP + 0x118000 + 272, sizeof anim - 1);
    put(HEAP + 0x120100, name, sizeof name); u64(HEAP + 0x119000 + 176, HEAP + 0x120100);
    u16(HEAP + 0x119000 + 272, sizeof name - 1);
    invoke("minimap_texture_request", 0, widget);
    u32(widget + 0xa4, 0);
    u8(HEAP + 0x118000 + 275, 0); u8(HEAP + 0x119000 + 275, 0);
    support_status = lifecycle_enqueue = true;
    if (!strcmp(mode, "lifecycle-decline")) {
        decline_open = true; step(1, false); invoke("minimap_update", widget, 0);
        assert(canvas_opens == 1 && guest_calls == 0 && !*(uint64_t *)mapped(registry + 8, 8));
        step(2, false); assert(canvas_opens == 1);
        decline_open = false; step(31, false); invoke("minimap_update", widget, 0);
        assert(canvas_opens == 2 && guest_calls == 1);
        return;
    }
    fail_open_after_link = !strcmp(mode, "lifecycle-partial");
    step(1, false); invoke("minimap_update", widget, 0);
    assert(canvas_opens == 1 && *(uint64_t *)mapped(registry + 8, 8) == 1);
    if (fail_open_after_link) {
        assert(guest_calls == 0);
        step(2, true); assert(saw_open_unconfirmed || saw_waiting_cleanup);
        construct(next); select_canvas(next);
        step(3, false); invoke("minimap_update", widget, 0);
        assert(guest_calls == 0 && canvas_opens == 1);
        native_close(first, true);
        fail_open_after_link = false;
        step(4, true); invoke("minimap_update", widget, 0);
        assert(guest_calls == 1 && canvas_opens == 2 && saw_release);
        return;
    }
    assert(guest_calls == 1);
    show_map = false; step(2, false); invoke("minimap_update", widget, 0);
    assert(guest_calls == 1 && byte_at(HEAP + 0x118000 + 275) == 0);
    show_map = true; step(3, false); invoke("minimap_update", widget, 0);
    assert(guest_calls == 2 && canvas_opens == 1);
    /* Native menu assembly/ownership is left to the game. */
    u8(first + 0xc8, 4); u32(widget + 0xa4, 3); step(4, false);
    invoke("minimap_update", widget, 0);
    assert(guest_calls == 2 && byte_at(first + 0xc8) == 4);
    u32(widget + 0xa4, 0); u8(first + 0xc8, 0);
    construct(next); select_canvas(next);
    step(5, false); step(5, true); invoke("minimap_update", widget, 0);
    assert(saw_waiting_cleanup && saw_inactive_count && guest_calls == 2 && canvas_opens == 1);
    /* A reset and even a close entry with no matched unlink do not release it. */
    invoke("diag_cache_reset_direct", first, 0);
    step(6, false); assert(canvas_opens == 1);
    omit_unlink_end = !strcmp(mode, "lifecycle-loss");
    native_close(first, true);
    step(7, false); step(7, true); invoke("minimap_update", widget, 0);
    if (omit_unlink_end) {
        assert(canvas_opens == 1 && guest_calls == 2 && !saw_release);
        return;
    }
    assert(canvas_opens == 2 && guest_calls == 3 && saw_release && saw_close_caller && saw_inactive_count && saw_positive_enqueue);
    /* A later owner can reuse the first address only as a new construction. */
    native_close(next, true);
    MtHookCtx remove = {0}; remove.regs[21] = next; remove.regs[8] = MAIN + 0xebe6fc;
    invoke_ctx("canvas_remove_dispatch", &remove);
    remove.regs[2] = next; invoke_ctx("canvas_delete_tail", &remove);
    remove.regs[2] = first; invoke_ctx("canvas_delete_tail", &remove);
    construct(first); select_canvas(first);
    step(8, false); invoke("minimap_update", widget, 0);
    assert(canvas_opens == 3 && guest_calls == 4 && !canvas_closes && !inactive_assemblies);
    puts("Lifecycle: hidden injection stopped, warm reuse, replacement gate, exact native unlink, and recycled address: PASS");
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(argc >= 3); snprintf(directory, sizeof directory, "%s", argv[2]);
    Module library = load_module(argv[1]);
    if (!library) { fprintf(stderr, "Loading mod failed: %s\n", module_error()); return 1; }
    const uint32_t *api = (const uint32_t *)(void *)find_symbol(library, "modtopia_api_version");
    assert(api && *api == 6 && MT_API_VERSION == 6);
    MtModInitFn init = (MtModInitFn)(void *)find_symbol(library, "mod_init"); assert(init);
    MtHost h = {.size = sizeof h, .api_version = MT_API_VERSION,
                .host_name = "Synthetic Modtopia host", .game_version = "2.0.1",
                .game_build_id = "76a489f3bd3642fa5e18bd83d32c98bacc5f7d0e", .platform = "windows-x64",
                .log = log_line, .hook = hook, .reg_get = reg_get, .reg_set = reg_write,
                .vreg_get = vreg_read, .vreg_set = vreg_write, .mem_read = mem_read, .mem_write = mem_write,
                .module_base = module_base, .call_guest = call_guest, .subscribe = subscribe,
                .config_bool = config_bool, .config_number = config_number, .config_string = config_string,
                .frame = frame, .data_dir = data_dir, .key_down = key_down, .notify = notify_player};
    if (argc > 3 && !strncmp(argv[3], "lifecycle-", 10)) {
        assert(init(&h, &mod) == MT_OK && nhooks == 97);
        lifecycle_scenario(argv[3]);
        unload_module(library);
        printf("%s: PASS\n", argv[3]);
        return 0;
    }
    if (argc > 3 && !strcmp(argv[3],"no-notify")) {
        h.notify=NULL;assert(init(&h,&mod)==MT_OK && nhooks==97);
        pokemon_scenario();assert(notifications==0);
        unload_module(library);puts("Unavailable notification API: gameplay toggles remain usable: PASS");return 0;
    }
    if (argc > 3 && !strcmp(argv[3],"pokemon-test")) {
        assert(init(&h,&mod)==MT_OK && nhooks==97);pokemon_scenario();unload_module(library);return 0;
    }
    if (argc > 3 && !strcmp(argv[3],"newer-host")) {
        /* API 0.7 appends save_identity; API 0.6 mods must use only the prefix. */
        struct { MtHost host; void *save_identity; } newer = {h, NULL};
        newer.host.size = sizeof newer; newer.host.api_version = 7;
        assert(init(&newer.host,&mod) == MT_OK && nhooks == 97);
        overlay_scenario(); unload_module(library);
        puts("API 0.6 plugin on API 0.7 extended host: PASS"); return 0;
    }
    if (argc > 3 && !strcmp(argv[3], "recompia-build-id")) {
        h.host_name = "Recompia 0.22.4 fixture";
        h.game_build_id = "76a489f3bd3642fa5e18bd83d32c98bacc5f7d0e000000000000000000000000";
        assert(init(&h, &mod) == MT_OK && nhooks == 97);
        lifecycle_scenario("lifecycle-replace");
        unload_module(library);
        puts("Recompia padded build ID and lifecycle: PASS");
        return 0;
    }
    if (argc > 3) {
        const char *expected = NULL;
        int code = MT_ERR_VERSION;
        if (!strcmp(argv[3], "wrong-build")) {
            h.game_build_id = "76a489f3bd3642fa5e18bd83d32c98ba00112233";
            expected = "unexpected main build ID";
        } else if (!strcmp(argv[3], "wrong-padding")) {
            h.game_build_id = "76a489f3bd3642fa5e18bd83d32c98bacc5f7d0e000000000000000000000001";
            expected = "unexpected main build ID";
        } else if (!strcmp(argv[3], "truncated-build")) {
            h.game_build_id = "76a489f3bd3642fa5e18bd83d32c98ba";
            expected = "unexpected main build ID";
        } else if (!strcmp(argv[3], "old-api")) {
            h.size = offsetof(MtHost, frame);
            expected = "host API table too short";
        } else if (!strcmp(argv[3], "old-api-version")) {
            h.api_version = MT_API_VERSION - 1;
            expected = "Modtopia API older";
        } else if (!strcmp(argv[3], "missing-api")) {
            h.call_guest = NULL;
            expected = "missing host API member call_guest";
        } else if (!strcmp(argv[3], "missing-build")) {
            h.game_build_id = NULL;
            expected = "main build ID missing";
        } else if (!strcmp(argv[3], "wrong-game")) {
            h.game_version = "1.0.5";
            expected = "expected game version 2.0.1";
        } else if (!strcmp(argv[3], "missing-hook")) {
            refused_hook = "canvas_constructed";
            code = MT_ERR_UNKNOWN;
            expected = "hook canvas_constructed refused";
        } else return 2;
        assert(init(&h, &mod) == code && !nhooks && !frame_handler);
        assert(strstr(startup_rejection, expected));
        unload_module(library);
        printf("%s startup diagnostic: PASS\n", argv[3]);
        return 0;
    }
    assert(init(&h,&mod) == MT_OK && nhooks == 97);
    overlay_scenario(); unload_module(library); return 0;
}
