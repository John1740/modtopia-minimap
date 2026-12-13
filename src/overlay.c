/* SPDX-License-Identifier: MIT
 * Minimap native engine. Only effective-alpha bytes in the captured minimap
 * layout, its renderer's request byte, and the validated root local translation
 * native XY scale, and native dirty flag may be written. Validated caller-owned
 * UV argument pairs select the player-centred crop. Matched map queue
 * records also receive bounded position/mask corrections before consumption. Canvas client masks
 * are read-only; native lifecycle functions manage the captured canvas.
 */
#include "overlay.h"
#include "snapshot.h"
#include "map_controls.h"
#include "map_guide.h"
#include "canvas.h"
#include "levels.h"
#include "triage.h"
#include "support.h"
#include <stdatomic.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "platform.h"
#include "game_layout.h"
#ifndef _WIN32
#include <time.h>
#endif

enum { MAX_PANES = 64, P_ALPHA = 275, P_LAYOUT = 216, P_NAME = 176, P_NAME_LEN = 272,
       /* RECORD, OWNER and GAME come from game_layout.c (below). */
       MAP_PANE_UNITS = 494, NATIVE_MASK_UNITS = 486,
       /* Width of the map picture in marker reference units. The minimap path maps
          the view distance to 512 units (offset * 512 / extent * extent / distance),
          and its markers line up; the full map must use the same width. */
       MAP_TEXTURE_UNITS = 512 };
#define RECORD (G->map_record)
#define OWNER (G->ui)
#define GAME (G->game)
typedef struct Pane {
    uint64_t ptr, name_ptr;
    uint16_t name_len;
    uint8_t saved_alpha, applied_alpha;
    bool full_map_chrome;
    bool changed;
} Pane;
typedef struct Request {
    uint64_t address, frame, first[2];
    uint8_t flags;
    bool correct_scale, corrected, zoom, full_map, is_mask, is_cone;
    float player_offset[2], zoom_center[2], anchor[2], zoom_factor[2], icon_factor;
    float full_center[2], full_factor[2];
    bool has_anchor;
    float center[2], factor[2], original_position[2];
    uint64_t owner_reference;
} Request;
typedef struct DrawOrder {
    uint64_t widget, reference, layout;
    uint32_t saved, applied;
    bool owned;
    CanvasSelection marker;
} DrawOrder;
typedef struct TitleMessage {
    uint64_t owner, vector, entry, args, count, capacity, header[2];
    uint32_t argument_type, name_id, selector;
    bool valid;
} TitleMessage;
static struct {
    const MtHost *host;
    MtMod *mod;
    uint64_t base, widget, layout, texture, renderer, anim;
    uint64_t frame, last_refresh, failures;
    uint64_t composition_errors;
    bool zoom_valid, zoom_center_valid;
    float zoom_uv[4][2], zoom_offset[2], zoom_center[2], zoom_factor[2], icon_factor;
    uint64_t zoom_writes, zoom_errors;
    DrawOrder draw_order[2];
    uint64_t order_errors;
    uint32_t widget_state;

    uint64_t queue_owner, queue_layout;
    Request requests[1024];
    CanvasSelection canvas;
    bool requested, startup_refresh;
    bool availability_known, outdoors;
    uint64_t availability_errors, startup_last;
    bool scale_owned;
    float scale_saved[2], scale_applied[2];
    uint64_t scale_errors;
    uint64_t marker_errors;
    bool position_owned;
    uint64_t position_root, position_matrix, position_errors;

    float position_saved[3], position_applied[3];
    unsigned corner;
    bool terrain_bound;
    bool snapshot_open, snapshot_key, full_map_enabled, block_minimap;
    unsigned snapshot_generation;
    uint32_t previous_pad_buttons, blocked_pad_buttons, pad_release;
    bool blocked_right_stick, pad_checked, pad_supported, opening_chord, map_guide_shown;
    double map_motion_time;
    float snapshot_zoom, snapshot_center[2];
    bool centre_pending; /* Y: centre on the player at the next map draw */
    float native_marker_center[2];
    bool native_marker_center_valid;
    uint64_t bound_texture;
    uint64_t terrain_errors;
    uint64_t title_pane, title_owner, title_entry, title_last, title_applies, title_writes, title_errors;
    unsigned title_id, title_status;
    bool title_bound;
    uint8_t stage, natural_alpha;
    Pane panes[MAX_PANES];
    unsigned count;
    bool valid, active, configured, hidden, toggle_down, ready;
} state;
static _Thread_local bool injecting;
static atomic_uint_fast64_t attachment_root;
/* Hooks may run on different game threads. Contention skips this observation
   instead of blocking a game worker. All mutable overlay state is under lock. */
static atomic_flag guard = ATOMIC_FLAG_INIT;
static bool enter(void) {
    bool acquired = !atomic_flag_test_and_set_explicit(&guard, memory_order_acquire);
    return acquired;
}
static void leave(void) { atomic_flag_clear_explicit(&guard, memory_order_release); }

static bool rd(uint64_t address, void *out, size_t size) {
    return address && address <= UINT64_MAX - size && state.host->mem_read(address, out, size) == MT_OK;
}
static uint64_t ptr(uint64_t address) { uint64_t result = 0; rd(address, &result, 8); return result; }
static bool wr8(uint64_t address, uint8_t value) {
    if (state.host->mem_write(address, &value, 1) == MT_OK) return true;
    ++state.failures;
    return false;
}
/* Called only while holding guard, only for captured map panes. */
static bool read_translation(uint64_t matrix, float out[3]) {
    if (!matrix || !rd(matrix + 0x30, out, sizeof(float) * 3)) return false;
    return isfinite(out[0]) && isfinite(out[1]) && isfinite(out[2]);
}
static void attachment_position(void);
static bool snapshot_visible(void);
/* Position changes only at the native attachment caller, before propagation. */
void overlay_attachment(uint64_t subject, uint64_t caller) {
    if (!subject || caller != state.base + G->overlay_caller ||
        subject != atomic_load_explicit(&attachment_root, memory_order_acquire)) return;
    while (!enter()) platform_yield();
    if (state.valid && state.ready) attachment_position();
    leave();
}

static uint64_t live_layout(void) {
    uint64_t ref = state.widget ? ptr(state.widget + 0x38) : 0;
    uint64_t plc = ref ? ptr(ref + 0x10) : 0;
    uint64_t object = plc ? ptr(plc + 0x28) : 0;
    return object ? ptr(object + 0x10) : 0;
}
static bool same_pane(const Pane *pane) {
    uint16_t length = 0;
    return ptr(pane->ptr + P_LAYOUT) == state.layout && ptr(pane->ptr + P_NAME) == pane->name_ptr &&
           rd(pane->ptr + P_NAME_LEN, &length, 2) && length == pane->name_len;
}
static void restore(void) {
    /* Refuse stale pointer chains. The engine owns retired layouts and their
       lifetime; never follow them merely because an old address is readable. */
    bool current = state.valid && live_layout() == state.layout;
    for (unsigned i = 0; i < state.count; ++i) {
        Pane *pane = &state.panes[i];
        if (current && pane->changed && same_pane(pane)) {
            uint8_t alpha = 0;
            if (rd(pane->ptr + P_ALPHA, &alpha, 1) && alpha == pane->applied_alpha)
                wr8(pane->ptr + P_ALPHA, pane->saved_alpha);
        }
        pane->changed = false;
    }
}
static bool world(uint8_t *stage) {
    uint64_t game = ptr(state.base + GAME);
    uint32_t permissions = 0;
    return game && rd(game + G->game_stage, stage, 1) && rd(game + G->game_permissions, &permissions, 4) && permissions != 0;
}
static bool context_ready(void) {
    uint8_t stage = 0;
    uint64_t owner = ptr(state.base + OWNER);
    return state.valid && world(&stage) && stage == state.stage && live_layout() == state.layout &&
           owner && ptr(owner + G->ui_renderer) == state.renderer && ptr(state.renderer + RECORD) == state.texture;
}

static void force_pane(Pane *pane) {
    if (!same_pane(pane)) return;
    uint32_t phase = 0;
    uint8_t alpha = 0;
    bool hide = pane->full_map_chrome && snapshot_visible() &&
        rd(state.widget + 0xa4, &phase, 4) && phase == 0;
    uint8_t desired = hide ? 0 : 255;
    if (rd(pane->ptr + P_ALPHA, &alpha, 1) && alpha != desired) {
        if (!pane->changed || alpha != pane->applied_alpha) pane->saved_alpha = alpha;
        if (wr8(pane->ptr + P_ALPHA, desired)) {
            pane->applied_alpha = desired;
            pane->changed = true;
        }
    }
}
static void prepare_composition(void) {
    /* Custom mask/icon requests copy this alpha into their command colours.
       Correct all panes, including Null parents, before those requests exist. */
    for (unsigned i = 0; i < state.count; ++i) force_pane(&state.panes[i]);
}

static bool canvas_identity(uint64_t owner, uint64_t reference) {
    uint16_t id = 0;
    return owner && reference && ptr(owner + 0x38) == reference && rd(reference, &id, 2) && id == 3;
}

static void terrain_lifecycle(void);
static void title_lifecycle(void);
static void order_lifecycle(void);

void overlay_canvas_phase(void) {
    if (!enter()) return;
    bool wanted = state.requested && state.ready && context_ready();
    uint32_t phase = UINT32_MAX;
    bool may_open = wanted && rd(state.widget + 0xa4, &phase, sizeof phase) && phase == 0;
    uint64_t widget = state.widget, layout = state.layout, frame = state.frame;
    leave();
    CanvasSelection selected = canvas_update(widget, wanted, may_open, frame);
    if (!enter()) return;
    bool admitted = false;
    if (state.widget == widget && state.layout == layout && state.frame == frame) {
        if (selected.owner) state.canvas = selected;
        admitted = !state.active && state.requested && state.ready && selected.owner;
        state.active = state.requested && state.ready && selected.owner;
        if (!state.active) restore();
        if (state.active && state.startup_refresh && context_ready()) {
            uint8_t dirty = 0, pending = 0;
            uint64_t record = state.renderer + RECORD;
            if (rd(record + 0x20, &dirty, 1) && dirty &&
                rd(record + 0x21, &pending, 1) && !pending)
                wr8(record + 0x21, 1);
            state.startup_refresh = false;
        }
    }
    leave();
    if (admitted) {
        terrain_lifecycle();
        title_lifecycle();
        order_lifecycle();
    }
}

static uint64_t widget_layout(uint64_t widget) {
    uint64_t reference = widget ? ptr(widget + 0x38) : 0;
    uint64_t placeable = reference ? ptr(reference + 0x10) : 0;
    uint64_t object = placeable ? ptr(placeable + 0x28) : 0;
    return object ? ptr(object + 0x10) : 0;
}
static bool order_identity(const DrawOrder *order, unsigned index) {
    uint16_t id = 0;
    return (!index || canvas_same(order->marker)) &&
        order->widget && order->reference && order->layout &&
        ptr(order->widget + 0x38) == order->reference &&
        rd(order->reference, &id, sizeof id) && id == (index ? 3 : G->minimap_widget_type) &&
        widget_layout(order->widget) == order->layout;
}
static void order_lifecycle(void) {
    for (unsigned index = 0; index < 2; ++index) {
        if (!enter()) return;
        DrawOrder *order = &state.draw_order[index];
        uint32_t phase = 0, current = 0;
        uint64_t widget = index ? state.canvas.owner : state.widget;
        uint64_t layout = index && canvas_same(state.canvas) ? widget_layout(widget) :
                          index ? 0 : state.layout;
        bool want = state.active && state.ready && context_ready() &&
            rd(state.widget + 0xa4, &phase, sizeof phase) && phase == 0;
        if (index) {
            uint8_t clients = 0;
            /* This canvas can have native clients. Lower it only while our
               idle-canvas lease owns it; otherwise retain native ordering. */
            want = want && canvas_current(state.canvas) &&
                canvas_identity(widget, state.canvas.reference) &&
                rd(widget + 0xc8, &clients, sizeof clients) && !clients;
        }
        uint32_t desired = index ? 10 : 9;
        DrawOrder target = {0};
        bool dispatch = false, applying = false;
        if (order->owned) {
            if (!order_identity(order, index)) {
                /* A temporarily missing link is not evidence that the object
                   was replaced. Keep its saved value until identity returns;
                   discard only after observing a different live identity. */
                bool safe = !index || canvas_same(order->marker);
                uint64_t reference = safe ? ptr(order->widget + 0x38) : 0;
                uint64_t live = safe ? widget_layout(order->widget) : 0;
                if ((want && widget && widget != order->widget) ||
                    (reference && reference != order->reference) || (live && live != order->layout))
                    memset(order, 0, sizeof *order);
            } else if (!rd(order->widget + 0x98, &current, sizeof current)) {
                /* Retry after a transient read failure without losing ownership. */
            } else if (current != order->applied) {
                /* A native update superseded our value; never restore over it. */
                memset(order, 0, sizeof *order);
            } else if (!want || widget != order->widget || layout != order->layout) {
                target = *order; desired = order->saved; dispatch = true;
            }
        }
        if (!dispatch && !order->owned && want) {
            target = (DrawOrder){.widget = widget, .reference = widget ? ptr(widget + 0x38) : 0,
                .layout = layout, .applied = desired, .marker = state.canvas};
            if (order_identity(&target, index) && rd(widget + 0x98, &target.saved, sizeof target.saved) &&
                target.saved != desired) { dispatch = true; applying = true; }
        }
        const MtHost *host = state.host;
        uint64_t function = state.base + G->overlay_scale;
        leave();
        if (!dispatch || !order_identity(&target, index)) continue;
        MtCall args = {0}; args.x[0] = target.widget; args.x[1] = desired;
        int result = host->call_guest(function, &args);
        /* Record the completed native mutation even if another observation
           briefly owns the guard, so restoration cannot lose its saved value. */
        while (!enter()) platform_yield();
        if (result != MT_OK) ++state.order_errors;
        if (order_identity(&target, index) && rd(target.widget + 0x98, &current, sizeof current) && current == desired) {
            if (applying) { target.owned = true; state.draw_order[index] = target; }
            else memset(&state.draw_order[index], 0, sizeof state.draw_order[index]);
        } else if (result == MT_OK) ++state.order_errors;
        leave();
    }
}

static bool captured_terrain_bound(void) {
    if (!state.terrain_bound || !state.bound_texture || state.bound_texture == state.texture) return false;
    uint64_t full = snapshot_texture();
    return full && (state.bound_texture == full ||
                    state.bound_texture == snapshot_hud_texture());
}

static bool snapshot_visible(void) {
    uint64_t target = snapshot_texture();
    return state.full_map_enabled && state.snapshot_open && target && state.terrain_bound &&
           state.bound_texture == target;
}


static void terrain_lifecycle(void) {
    if (!enter()) return;
    uint32_t phase = 0;
    if (!context_ready() || ptr(state.renderer + RECORD) != state.texture ||
        !rd(state.widget + 0xa4, &phase, 4)) {
        state.terrain_bound = false; leave(); return;
    }
    /* States 1..5 own their native binding/cleanup. Wait until fully closed;
       rebinding during the closing animation could be undone later that pass. */
    if (phase != 0) { state.terrain_bound = false; leave(); return; }
    bool want = state.active;
    bool full_map = state.full_map_enabled && state.snapshot_open;
    uint64_t custom = full_map ? snapshot_texture() :
        state.block_minimap ? snapshot_hud_texture() : 0;
    uint64_t texture = custom ? custom : state.texture;
    if (want == state.terrain_bound && (!want || state.bound_texture == texture)) { leave(); return; }
    uint64_t widget = state.widget, layout = state.layout;
    const MtHost *host = state.host;
    MtCall args = {0}; args.x[0] = widget + 0x30; args.x[1] = 8;
    uint64_t function = state.base + (want ? G->overlay_want : G->overlay_unwant);
    if (want) { args.x[2] = texture; args.x[3] = state.base + G->str_minimap_texture; }
    leave();
    int result = host->call_guest(function, &args);
    if (enter()) {
        if (state.widget == widget && state.layout == layout && context_ready()) {
            if (result != MT_OK || (want && !args.x[0])) ++state.terrain_errors;
            else {
                state.terrain_bound = want;
                state.bound_texture = want ? texture : 0;
                if (want && custom && triage_enabled())
                    state.host->log(state.mod, MT_LOG_INFO, full_map ?
                        "LiveMap captured texture bound to the M view." :
                        "LiveMap captured texture bound to the HUD minimap.");
            }
        }
        leave();
    }
}

/* Native scale setters clear local-matrix-valid bit2 and mark0x20000.
   The original attachment update then rebuilds matrices on its own thread. */
static void attachment_scale(uint32_t phase) {
    float current[2]; uint32_t flags = 0;
    if (!rd(state.position_root + 0xf4, current, sizeof current) ||
        !isfinite(current[0]) || !isfinite(current[1]) ||
        !rd(state.position_root + 0x104, &flags, 4)) { ++state.scale_errors; return; }
    bool owned = state.scale_owned && !memcmp(current, state.scale_applied, sizeof current);
    float original[2]; memcpy(original, owned ? state.scale_saved : current, sizeof original);
    double percent = state.host->config_number(state.mod, "map_scale");
    bool want = state.active && phase == 0 &&
        isfinite(percent) && percent >= 25 && percent <= 150;
    float desired[2]; memcpy(desired, original, sizeof desired);
    if (want) {
        float factor = (float)(percent / 100.0);
        if (snapshot_visible()) {
            uint64_t ui = ptr(state.base + G->display);
            uint32_t size[2];
            if (!ui || !rd(ui+0x48,size,sizeof size) || size[0] < 640 || size[0] > 16384 ||
                size[1] < 360 || size[1] > 16384 || original[0] <= 0 || original[1] <= 0) return;
            factor = fminf(size[0] * 0.94f / (MAP_PANE_UNITS * desired[0]),
                           size[1] * 0.94f / (MAP_PANE_UNITS * desired[1]));
            factor = fminf(factor, fminf(8.0f / desired[0], 8.0f / desired[1]));
        }
        desired[0] *= factor;
        desired[1] *= factor;
    }
    if (memcmp(current, desired, sizeof desired)) {
        uint32_t dirty = (flags & ~4u) | 0x20000;
        if (state.host->mem_write(state.position_root + 0x104, &dirty, 4) != MT_OK ||
            state.host->mem_write(state.position_root + 0xf4, desired, sizeof desired) != MT_OK) {
            ++state.scale_errors; return;
        }
    }
    state.scale_owned = want;
    memcpy(state.scale_saved, original, sizeof original); memcpy(state.scale_applied, desired, sizeof desired);
}

/* Only the captured title owner's small native vector is inspected. No pool
   scans, guest scratch allocation, or guessed writable memory are used. */
static TitleMessage title_message(uint64_t owner) {
    TitleMessage p = {0}; p.owner = owner;
    if (!owner || ptr(owner + 8) != ptr(state.widget + 0x38)) return p;
    p.vector = ptr(owner + 0x10);
    uint64_t v[3];
    if (!p.vector || !rd(p.vector, v, sizeof v)) return p;
    if (!v[0] || v[0] > UINT64_MAX - 64 * 0x380 || v[1] > v[2] || v[2] > 64) return p;
    for (uint64_t i = 0; i < v[1]; ++i) {
        uint64_t entry = v[0] + i * 0x380; uint32_t selector;
        if (!rd(entry + G->ui_texture_selector, &selector, 4)) return p;
        if (selector != 11) continue;
        p.entry = entry; p.selector = selector;
        if (!rd(entry, p.header, 16) || !rd(entry + 0x18, &p.count, 8) ||
            !rd(entry + 0x20, &p.capacity, 8)) return p;
        p.args = ptr(entry + 0x10);
        p.valid = p.args == entry + 0x28 && p.capacity == 6 && p.count <= 6 &&
            rd(p.args, &p.argument_type, 4) && rd(p.args + 8, &p.name_id, 4);
        return p;
    }
    return p;
}
void overlay_title_native(uint64_t widget) {
    if (!enter()) return;
    if (state.valid && widget == state.widget && context_ready()) {

        state.title_bound = false;
    }
    leave();
}
static bool title_identity(uint64_t widget, uint64_t layout, uint64_t owner) {
    uint32_t phase = ~0u; uint8_t kind = 0;
    bool same = false;
    for (unsigned i = 0; i < state.count; ++i)
        if (state.panes[i].ptr == state.title_pane) { same = same_pane(&state.panes[i]); break; }
    return state.widget == widget && state.layout == layout && state.active && context_ready() &&
        ptr(widget + 0x68) == owner && ptr(owner + 8) == ptr(widget + 0x38) &&
        same && state.title_pane && ptr(state.title_pane + P_LAYOUT) == layout &&
        rd(state.title_pane + 0x112, &kind, 1) && kind == 2 &&
        rd(widget + 0xa4, &phase, 4) && phase == 0;
}
static void title_lifecycle(void) {
    if (!enter()) return;
    if (!state.valid || !state.active || !state.widget || snapshot_visible()) { leave(); return; }
    uint64_t widget = state.widget, layout = state.layout, owner = ptr(widget + 0x68);
    if ((state.title_last && state.frame - state.title_last < 30) || !title_identity(widget, layout, owner)) { leave(); return; }
    state.title_last = state.frame;
    const MtHost *host = state.host;
    leave();
    MtCall call = {0};
    int result = host->call_guest(state.base + G->title_open, &call);
    if (!enter()) return;
    if (!title_identity(widget, layout, owner)) { leave(); return; }
    uint8_t stage = 0;
    if (result != MT_OK || !rd(ptr(state.base + GAME) + G->game_stage, &stage, 1)) {
        ++state.title_errors; state.title_status = 1; leave(); return;
    }
    unsigned wanted = call.x[0] & 1 ? 11 : stage;
    if (!wanted || wanted > 31) { state.title_status = 2; leave(); return; }
    TitleMessage before = title_message(owner);
    uint64_t header[2] = {0, 0};
    if (!rd(ptr(state.base + G->title_got), &header[1], 8)) { state.title_status = 3; leave(); return; }
    header[1] = (header[1] & ~0xffffull) | 0x50;
    bool matches = before.valid && before.count == 1 && before.argument_type == 0 && before.name_id == wanted &&
        (uint32_t)before.header[0] == 0 && before.header[1] == header[1];
    if (matches && state.title_bound && state.title_owner == owner && state.title_entry == before.entry && state.title_id == wanted) {
        state.title_status = 4; leave(); return;
    }

    state.title_bound = false;
    leave();
    call = (MtCall){0}; call.x[0] = owner; call.x[1] = 11;
    result = host->call_guest(state.base + G->title_fill, &call);
    if (!enter()) return;
    if (!title_identity(widget, layout, owner)) { leave(); return; }
    TitleMessage p = title_message(owner);
    if (result != MT_OK || !call.x[0] || !p.valid || p.entry != call.x[0]) {
        ++state.title_errors; state.title_status = 5;  leave(); return;
    }
    matches = p.count == 1 && p.argument_type == 0 && p.name_id == wanted && (uint32_t)p.header[0] == 0 && p.header[1] == header[1];
    if (!matches) {
        /* Native title arguments are numeric (type0), with no owned resource.
           Refuse other live argument types rather than bypass their cleanup. */
        bool numeric = true;
        for (uint64_t i = 0; i < p.count; ++i) {
            uint32_t type = ~0u;
            if (!rd(p.args + i * 0x88, &type, 4) || (type != 0 && type != ~0u)) numeric = false;
        }
        header[0] = p.header[0] & 0xffffffff00000000ull; /* Preserve unused header padding. */
        uint32_t argument[34] = {0}; argument[2] = wanted;
        uint64_t zero = 0, one = 1;
        if (!numeric || host->mem_write(p.entry + 0x18, &zero, 8) != MT_OK ||
            host->mem_write(p.entry, header, 16) != MT_OK ||
            host->mem_write(p.args, argument, sizeof argument) != MT_OK ||
            host->mem_write(p.entry + 0x18, &one, 8) != MT_OK) {
            ++state.title_errors; state.title_status = 6;  leave(); return;
        }
        ++state.title_writes;
    }

    leave();
    call = (MtCall){0}; call.x[0] = owner; call.x[1] = p.entry;
    result = host->call_guest(state.base + G->title_apply, &call);
    if (!enter()) return;
    if (!title_identity(widget, layout, owner)) { leave(); return; }
    if (result != MT_OK) { ++state.title_errors; state.title_status = 7; leave(); return; }
    leave();
    call = (MtCall){0}; call.x[0] = widget + 0x30; call.x[1] = 11; call.x[2] = 1;
    result = host->call_guest(state.base + G->pane_visible, &call);
    if (!enter()) return;
    if (title_identity(widget, layout, owner)) {
        if (result != MT_OK) { ++state.title_errors; state.title_status = 8; }
        else {
            ++state.title_applies; state.title_status = 9; state.title_bound = true;
            state.title_owner = owner; state.title_entry = p.entry; state.title_id = wanted;

        }
    }
    leave();
}

static const char *const corners[] = {"Top right", "Bottom left"};
static unsigned configured_corner(void) {
    const char *value = state.host->config_string(state.mod, "map_corner");
    for (unsigned i = 0; value && i < 2; ++i) if (!strcmp(value, corners[i])) return i;
    return 0;
}

/* Build 2.0.1 frame envelope about Null_All, including the title and rounded
   nine-part borders. These are unscaled native UI units, not window pixels.
   Keeping the envelope separate from the map's center handles its asymmetric
   title and bottom border. The viewport is read afresh at attachment time. */
static bool corner_position(float out[3]) {
    uint64_t ui = ptr(state.base + G->display);
    uint32_t size[2];
    if (!ui || !rd(ui + 0x48, size, sizeof size) ||
        size[0] < 640 || size[0] > 16384 || size[1] < 360 || size[1] > 16384) return false;
    float sx = state.scale_applied[0], sy = state.scale_applied[1];
    if (!isfinite(sx) || !isfinite(sy) || sx <= 0 || sy <= 0 || sx > 8 || sy > 8) return false;
    const float padding = 6, left = 274, right = 274, top = 309, bottom = 280;
    if (snapshot_visible()) {
        out[0] = 0;
        out[1] = 0;
        return true;
    }
    out[0] = state.corner == 0 ? size[0] * .5f - padding - right * sx : size[0] * -.5f + padding + left * sx;
    out[1] = state.corner == 1 ? size[1] * -.5f + padding + bottom * sy : size[1] * .5f - padding - top * sy;
    if (state.host->config_bool(state.mod, "manual_offset")) {
        double dx = state.host->config_number(state.mod, "position_x"), dy = state.host->config_number(state.mod, "position_y");
        if (!isfinite(dx) || !isfinite(dy) || fabs(dx) > 1600 || fabs(dy) > 900) return false;
        out[0] += (float)dx; out[1] -= (float)dy;
    }
    return true;
}

/* Called under guard, at the verified attachment caller's native update
   entry. The caller has copied its anchor; native propagation runs on return.
   Never dispatch a second update or touch matrices from a draw worker. */
static void attachment_position(void) {
    if (!context_ready() || !state.position_root) { state.position_owned = false; return; }
    Pane *root = NULL;
    for (unsigned i = 0; i < state.count; ++i) if (state.panes[i].ptr == state.position_root) root = &state.panes[i];
    uint64_t matrix = ptr(state.position_root + 0xe8);
    float current[3]; uint32_t flags = 0, phase = 0;
    if (!root || !same_pane(root) || !read_translation(matrix, current) ||
        !rd(state.position_root + 0x104, &flags, 4) || !rd(state.widget + 0xa4, &phase, 4)) {
        state.position_owned = false; return;
    }
    bool owned = state.position_owned && matrix == state.position_matrix && !memcmp(current, state.position_applied, sizeof current);
    float original[3]; memcpy(original, owned ? state.position_saved : current, sizeof original);
    attachment_scale(phase);
    if (!rd(state.position_root + 0x104, &flags, 4)) return;
    bool want = state.active && phase == 0;
    float desired[3]; memcpy(desired, original, sizeof desired);
    if (want && !corner_position(desired)) { want = false; memcpy(desired, original, sizeof desired); }
    if (memcmp(current, desired, sizeof desired)) {
        uint32_t dirty = flags | 0x10;
        if (state.host->mem_write(state.position_root + 0x104, &dirty, 4) != MT_OK ||
            state.host->mem_write(matrix + 0x30, desired, sizeof desired) != MT_OK) {
            ++state.position_errors; return;
        }
    }
    state.position_owned = want; state.position_matrix = matrix;
    memcpy(state.position_saved, original, sizeof original); memcpy(state.position_applied, desired, sizeof desired);
}

void overlay_init(const MtHost *host, MtMod *mod, uint64_t main_base) {
    memset(&state, 0, sizeof state);
    state.host = host; state.mod = mod; state.base = main_base;

    atomic_store_explicit(&attachment_root, 0, memory_order_release);
}

void overlay_bind(uint64_t widget, uint64_t layout, uint64_t texture, uint64_t record) {
    if (!enter()) return;
    restore();
    state.valid = false; state.ready = false; state.active = false; state.startup_refresh = false; state.count = 0; state.anim = 0;
    state.queue_owner = 0; state.queue_layout = 0; state.terrain_bound = false;
    state.zoom_valid = false;
    state.native_marker_center_valid = false;
    atomic_store_explicit(&attachment_root, 0, memory_order_release);
    state.position_root = 0; state.position_owned = false; state.scale_owned = false;
    state.title_pane = 0; state.title_bound = false; state.title_last = 0;
    memset(state.requests, 0, sizeof state.requests);
    state.widget = widget; state.layout = layout; state.texture = texture;
    state.renderer = record >= RECORD ? record - RECORD : 0;
    uint16_t count = 0;
    uint8_t stage = 0;
    bool found_base = false;
    if (!layout || !texture || !state.renderer || !world(&stage) ||
        !rd(layout + 146, &count, 2) || !count || count > MAX_PANES) { leave(); return; }
    uint64_t node = ptr(layout + 32), first = node;
    for (unsigned i = 0; i < count && node && node != layout + 64; ++i) {
        uint64_t pair[2];
        if (!rd(node + 8, pair, sizeof pair)) break;
        Pane *pane = &state.panes[state.count];
        memset(pane, 0, sizeof *pane); pane->ptr = pair[1];
        if (ptr(pane->ptr + P_LAYOUT) != layout || !rd(pane->ptr + P_NAME_LEN, &pane->name_len, 2)) break;
        pane->name_ptr = ptr(pane->ptr + P_NAME);
        char name[96] = {0};
        if (!pane->name_len || pane->name_len >= sizeof name || !rd(pane->name_ptr, name, pane->name_len)) break;
        if (!strcmp(name, "Null_All")) state.position_root = pane->ptr;
        if (!strcmp(name, "Null_ani_all")) state.anim = pane->ptr;
        if (!strcmp(name, "txt_stage")) state.title_pane = pane->ptr;
        pane->full_map_chrome = pane->ptr == state.title_pane || !strcmp(name, "Win_0200_prt_minimap_frame");
        if (!strcmp(name, "Win_0200_base_minimap")) found_base = true;
        ++state.count;
        node = pair[0];
        if (node == first) break;
    }
    state.valid = found_base && state.anim && state.count == count && node == layout + 64;
    state.stage = stage;
    state.ready = context_ready();
    atomic_store_explicit(&attachment_root, state.valid ? state.position_root : 0, memory_order_release);
    if (!state.valid) state.host->log(state.mod, MT_LOG_WARN, "Minimap layout did not match; skipped binding.");
    leave();
}

/* Evaluate the actual native predicate in the host's game context. Missing
   prerequisites are unknown, never permission to force a map into view. */
static void check_availability(void) {
    if (!enter()) return;
    state.availability_known = false; state.outdoors = false;
    uint8_t stage = 0;
    if (!world(&stage)) { leave(); return; }
    uint64_t game = ptr(state.base + GAME), players = ptr(state.base + G->players);
    uint64_t player = players ? ptr(players + G->players_local) : 0;
    uint64_t vt = player ? ptr(player) : 0;
    if (!game || !ptr(game + G->game_object) || !vt || ptr(vt + G->game_object_slot) != state.base + G->game_object_fn) { leave(); return; }
    MtCall args = {0}; args.x[0] = player;

    const MtHost *host = state.host; uint64_t function = state.base + G->game_object_fn;
    leave();
    int result = host->call_guest(function, &args);
    if (!enter()) return;
    if (result != MT_OK) { ++state.availability_errors; leave(); return; }
    state.availability_known = true; state.outdoors = (uint32_t)args.x[0] == 0;
    leave();
}

static void startup_capture(void) {
    if (!enter()) return;
    if ((!state.requested && !(state.full_map_enabled && state.availability_known && state.outdoors)) ||
        state.valid || state.frame - state.startup_last < 30) { leave(); return; }
    state.startup_last = state.frame;
    uint64_t manager = ptr(state.base + OWNER), vector[2], instances[2];
    if (!manager || !rd(manager + 0x18, vector, sizeof vector) || vector[1] <= G->minimap_widget_type || vector[1] > 4096) { leave(); return; }
    uint64_t group = ptr(vector[0] + G->minimap_widget_type * 8), list = group ? ptr(group) : 0;
    uint16_t count = 0;
    if (!group || !rd(group + 8, &count, 2) || !count || !list ||
        !rd(list, instances, sizeof instances) || !instances[1] || instances[1] > 64 || count > instances[1]) { leave(); return; }
    uint64_t widget = ptr(instances[0]), ref = widget ? ptr(widget + 0x38) : 0;
    uint16_t id = 0; uint32_t phase = 0;
    if (!ref || !rd(ref, &id, 2) || id != G->minimap_widget_type || !rd(widget + 0xa4, &phase, 4) || phase != 0) { leave(); return; }
    uint64_t plc = ptr(ref + 0x10), inner = plc ? ptr(plc + 0x28) : 0;
    uint64_t layout = inner ? ptr(inner + 0x10) : 0;
    uint64_t renderer = ptr(manager + G->ui_renderer), texture = renderer ? ptr(renderer + RECORD) : 0;
    if (!layout || !texture || !ptr(renderer + RECORD + 8)) { leave(); return; }
    leave();
    overlay_bind(widget, layout, texture, renderer + RECORD);
    if (!enter()) return;
    if (state.valid && state.ready) {

        /* Request existing work after the scheduler verifies the owner. */
        state.startup_refresh = true;
    }
    leave();
}

/* Both terrain UVs and marker coordinates use the same crop in texture space. */
static MapTextureView snapshot_view(void) {
    return (MapTextureView){{state.snapshot_center[0], state.snapshot_center[1]},
                            snapshot_span() / state.snapshot_zoom};
}

/* Observe the four native UV setter calls and change
   only their caller-owned two-float argument buffer. The original setter
   performs the material update; no host pointer is passed to guest code. */
void overlay_zoom_uv(uint64_t subject, uint64_t pane, uint64_t vertex,
                     uint64_t values, uint64_t caller, uint64_t stack) {
    const uint32_t *returns = G->map_returns;
    if (pane != 8 || vertex > 3 || caller != state.base + returns[vertex] ||
        !stack || values < stack || values - stack > 0xf8 || (values & 7)) return;
    while (!enter()) platform_yield();
    uint32_t phase=0;
    if (snapshot_visible() && state.active && state.ready &&
        subject == state.widget + 0x30 && context_ready() &&
        rd(state.widget + 0xa4,&phase,4) && phase == 0) {
        if (vertex == 0 && state.centre_pending) {
            /* Same player lookup as the minimap path below; the guest call runs outside the guard. */
            state.centre_pending = false;
            const uint64_t widget = state.widget;
            uint64_t players=ptr(state.base+G->players), player=players?ptr(players+G->players_local):0;
            uint64_t vt=player?ptr(player):0, getter=vt?ptr(vt+0x10):0;
            const MtHost *host = state.host;
            bool found = player && getter == state.base+G->player_getter;
            leave();
            float position[3];
            if (found) {
                MtCall call={0};call.x[0]=player;
                found = host->call_guest(getter,&call)==MT_OK && call.x[0] && rd(call.x[0],position,sizeof position);
                for (unsigned i=0;i<3 && found;++i) found=isfinite(position[i]) && fabsf(position[i])<10000000;
            }
            while (!enter()) platform_yield();
            MapTextureGeometry geometry;
            if (found && state.widget == widget && snapshot_geometry(&geometry)) {
                const float world[2] = {position[0], position[2]};
                float centre[2];
                for (unsigned i=0;i<2;++i) centre[i]=map_world_to_uv(&geometry,i,world[i],SNAPSHOT_WIDTH);
                if (isfinite(centre[0]) && isfinite(centre[1])) {
                    /* Nearest view that stays inside the map at this zoom. */
                    map_clamp(centre, state.snapshot_zoom, snapshot_span());
                    state.snapshot_center[0]=centre[0]; state.snapshot_center[1]=centre[1];
                }
            }
        }
        MapTextureView view = snapshot_view();
        float half = .5f * view.span;
        float uv[2] = {view.center[0] + ((vertex & 1) ? half : -half),
                       view.center[1] + ((vertex & 2) ? half : -half)};
        state.zoom_valid = false;
        state.zoom_center_valid = false;
        if (state.host->mem_write(values,uv,sizeof uv) != MT_OK) ++state.zoom_errors;
        leave();
        return;
    }
    bool want = state.active && state.ready &&
        subject == state.widget + 0x30 && context_ready() &&
        rd(state.widget + 0xa4,&phase,4) && phase == 0;
    if (!want) { triage_zoom("inactive-or-menu",NULL,NULL,NULL,NULL,0);leave(); return; }
    if (vertex == 0) {
        state.zoom_valid = false; state.zoom_center_valid = false;
        uint64_t widget=state.widget, layout=state.layout;
        uint64_t players=ptr(state.base+G->players), player=players?ptr(players+G->players_local):0;
        uint64_t vt=player?ptr(player):0, getter=vt?ptr(vt+0x10):0;
        const MtHost *host=state.host;
        float origin[2],extent[2],texture[2];
        bool valid = getter == state.base+G->player_getter &&
            rd(widget+0xa8,origin,8) && rd(widget+0xb8,extent,8) && rd(widget+0xb0,texture,8);
        for (unsigned i=0;i<2 && valid;++i)
            valid=isfinite(origin[i]) && isfinite(extent[i]) && extent[i]>1 && extent[i]<10000000 &&
                isfinite(texture[i]) && texture[i]>1 && texture[i]<10000000;
        leave();
        if (!valid) { triage_zoom("getter-or-extent",NULL,NULL,NULL,NULL,0);return; }
        MtCall call={0};call.x[0]=player;
        int result=host->call_guest(getter,&call);
        float position[3];
        valid=result==MT_OK && call.x[0] && rd(call.x[0],position,sizeof position);
        for (unsigned i=0;i<3 && valid;++i) valid=isfinite(position[i]) && fabsf(position[i])<10000000;
        while (!enter()) platform_yield();
        if (!valid || state.widget!=widget || state.layout!=layout || !context_ready()) {
            triage_zoom("player-or-context",NULL,NULL,NULL,NULL,0);
            ++state.zoom_errors;leave();return;
        }
        /* Native centred-Y is inverted again by ab55a8 when requests
           enter screen coordinates. Terrain UVs and request offsets use +Z. */
        double configured=host->config_number(state.mod,"map_view_distance");
        float distance=isfinite(configured)?(float)fmax(8400.0,fmin(25200.0,configured)):10000.0f;
        float zoom=25200.0f/distance;
        state.icon_factor=1.0f+(zoom-1.0f)*0.5f;
        for (unsigned i=0;i<2;++i) state.zoom_factor[i]=extent[i]/distance;
        triage_zoom("calculating",position,origin,extent,texture,zoom);
        const float world[2]={position[0],position[2]};
        MapTextureGeometry geometry;
        bool detailed = captured_terrain_bound() && snapshot_geometry(&geometry);
        MapTextureView detailed_view = {0};
        if (detailed) detailed_view = map_player_view(&geometry, world, distance, SNAPSHOT_WIDTH);
        bool outside=false;
        for (unsigned i=0;i<2;++i) {
            float delta=world[i]-origin[i];
            float centre=detailed?detailed_view.center[i]:.5f+delta/texture[i];
            float half=detailed?.5f*detailed_view.span:distance/(2.0f*texture[i]);
            outside |= centre-half<0 || centre+half>1;
            if (!isfinite(centre) || !isfinite(half) || half<=0 || half>4 || fabsf(centre)>8) {
                triage_zoom("invalid-crop",position,origin,extent,texture,zoom);
                ++state.zoom_errors;leave();return;
            }
            state.zoom_offset[i]=delta/extent[i]*512.0f;
            for (unsigned v=0;v<4;++v) state.zoom_uv[v][i]=centre+(((v>>i)&1)?half:-half);
        }
        state.zoom_valid=true;
        triage_zoom(outside?"applied-outside":"applied",position,origin,extent,texture,zoom);
    }
    if (state.zoom_valid) {
        float original[2];
        if (rd(values,original,sizeof original) && isfinite(original[0]) && isfinite(original[1])) {
            if (state.host->mem_write(values,state.zoom_uv[vertex],8)==MT_OK) ++state.zoom_writes;
            else ++state.zoom_errors;
        }
    }
    leave();
}

static bool held(const char *key) { return state.host->key_down(state.mod, key) > 0; }

static bool read_map_pad(MtPad *pad) {
    const MtHost *host = state.host;
    if (!MT_HOST_HAS(host, pad_block) || !host->pad_block || !host->pad_read) return false;
    if (!state.pad_checked) {
        state.pad_supported = host->pad_block(state.mod, 0, NULL) == MT_OK;
        state.pad_checked = true;
    }
    return state.pad_supported && host->pad_read(state.mod, 0, pad) == MT_OK;
}

static bool block_map_pad(uint32_t buttons, bool right_stick) {
    if (!state.pad_supported) return false;
    if (buttons == state.blocked_pad_buttons && right_stick == state.blocked_right_stick) return true;
    const MtPad mask = {.buttons = buttons, .rx = right_stick ? 1 : 0};
    if (state.host->pad_block(state.mod, 0, buttons || right_stick ? &mask : NULL) != MT_OK) return false;
    state.blocked_pad_buttons = buttons;
    state.blocked_right_stick = right_stick;
    return true;
}

static double motion_clock(void) {
#ifdef _WIN32
    LARGE_INTEGER ticks, rate;
    if (QueryPerformanceCounter(&ticks) && QueryPerformanceFrequency(&rate) && rate.QuadPart)
        return (double)ticks.QuadPart / (double)rate.QuadPart;
    return GetTickCount64() * .001;
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    return (double)now.tv_sec + now.tv_nsec * 1e-9;
#endif
}

static MapMotion keyboard_motion(void) {
    return (MapMotion){
        (int)held("Right") - (int)held("Left"),
        (int)held("Down") - (int)held("Up"),
        (int)(held("PageUp") || held("Keypad +")) - (int)(held("PageDown") || held("Keypad -")),
        held("Home"),
        false
    };
}

void overlay_frame(uint64_t frame) {
    /* Evaluate on FrameStart with a valid host game context; do not hold
       the overlay guard across guest dispatch. */
    check_availability();
    if (!enter()) return;
    state.frame = frame;
    state.corner = configured_corner();
    state.full_map_enabled = state.host->config_bool(state.mod, "full_map_enabled") != 0;
    bool configured = state.host->config_bool(state.mod, "map_enabled") != 0;
    const char *style = state.host->config_string(state.mod, "minimap_terrain");
    state.block_minimap = !style || strcmp(style, "Native") != 0;
    if (configured != state.configured) { state.hidden = false; state.configured = configured; }
    const char *key = state.host->config_string(state.mod, "toggle_key");
    bool down = key && MT_HOST_HAS(state.host, key_down) && state.host->key_down && state.host->key_down(state.mod, key);
    if (down && !state.toggle_down) {
        state.hidden = !state.hidden;
        state.host->log(state.mod, MT_LOG_INFO, state.hidden ? "Minimap off for this session." : "Minimap on for this session.");
    }
    state.toggle_down = down;
    const char *notice = NULL;
    bool controls_notice = false;
    bool snapshot_down = held("M");
    bool keyboard_toggle = snapshot_down && !state.snapshot_key;
    state.snapshot_key = snapshot_down;
    MtPad pad = {0};
    bool have_pad = read_map_pad(&pad);
    if (!have_pad) pad = (MtPad){0};
    uint32_t pressed = pad.buttons & ~state.previous_pad_buttons;
    bool pad_open = have_pad && map_shortcut_pressed(pad.buttons, state.previous_pad_buttons) &&
        state.host->config_bool(state.mod, "full_map_controller_shortcut");
    if (have_pad) {
        state.previous_pad_buttons = pad.buttons;
        if (!(pad.buttons & MAP_SHOULDERS)) state.opening_chord = false;
        state.pad_release &= pad.buttons;
    }
    unsigned terrain_generation = snapshot_generation();
    if (state.snapshot_generation != terrain_generation || state.snapshot_zoom < 1.0f) {
        state.snapshot_generation = terrain_generation;
        state.snapshot_zoom = 1.0f;
        state.snapshot_center[0] = state.snapshot_center[1] = 0.5f;
    }
    uint32_t native_phase = 0;
    bool outdoors = state.availability_known && state.outdoors;
    bool has_phase = context_ready() && rd(state.widget + 0xa4, &native_phase, 4);
    bool can_open = state.full_map_enabled && outdoors && has_phase && native_phase == 0;
    if (!state.full_map_enabled || (state.availability_known && !state.outdoors) ||
        (has_phase && native_phase != 0)) state.snapshot_open = false;
    bool visible = can_open && state.active && snapshot_visible();
    bool pad_close = visible && have_pad && (pressed & MT_PAD_B);
    if (state.snapshot_open && (keyboard_toggle || pad_close)) {
        if (pad_close) state.pad_release |= MT_PAD_B;
        state.snapshot_open = false;
        if (triage_enabled())
            state.host->log(state.mod, MT_LOG_INFO, "LiveMap full map closed.");
    } else if (!state.snapshot_open && can_open && (keyboard_toggle || pad_open)) {
        state.snapshot_open = true;
        state.opening_chord = pad_open;
        notice = snapshot_asset_status();
        if (triage_enabled())
            state.host->log(state.mod, MT_LOG_INFO, "LiveMap full map requested.");
    }
    visible = can_open && state.active && snapshot_visible();
    bool capture_pad = visible && have_pad;
    /* The right stick pans while the map is open, so the camera keys (and a
       controller's right stick) stop turning the camera; the hosts turn the
       camera with the mouse directly, not through the stick, so mouse look stays. */
    bool pad_blocked = block_map_pad(capture_pad ? MAP_ACTION_BUTTONS : state.pad_release, capture_pad);
    if (visible) {
        double now = motion_clock();
        float dt = state.map_motion_time ? (float)(now - state.map_motion_time) : 0;
        state.map_motion_time = now;
        bool keyboard_fallback = !state.pad_supported;
        if ((capture_pad && pad_blocked) || keyboard_fallback) {
            /* The game's own buttons and the right stick, so the guide pills always
               match; a keyboard reaches them through the host's own bindings. Arrow
               keys etc. are read directly only on a host that cannot report the controller. */
            MapMotion motion = keyboard_fallback ? keyboard_motion() :
                map_pad_motion(&pad, pressed, state.opening_chord);
            if (motion.centre) state.centre_pending = true;
            map_move(state.snapshot_center, &state.snapshot_zoom, snapshot_span(), motion, dt);
        }
        if (!state.map_guide_shown && (pad_blocked || keyboard_fallback)) {
            notice = !keyboard_fallback ? "Map: D-pad or right stick pan, L/R zoom, X fit, Y find me, B close"
                              : "Map: Arrow keys pan, Page Up/Down zoom, Home fit, M close";
            controls_notice = true;
            state.map_guide_shown = true;
        }
    } else {
        state.map_motion_time = 0;
        state.centre_pending = false;
        if (!state.snapshot_open) {
            state.map_guide_shown = false;
            state.opening_chord = false;
        }
    }
    bool full_map_ready = state.snapshot_open && snapshot_texture();
    state.requested = outdoors && (full_map_ready || (configured && !state.hidden));
    state.ready = context_ready();
    state.active = state.requested && state.ready && canvas_current(state.canvas);
    if (!state.active) restore();
    if (state.valid && !state.ready) state.valid = false;
    if (triage_enabled()) {
        uint32_t diagnostic_phase=UINT32_MAX;rd(state.widget+0xa4,&diagnostic_phase,4);
        triage_view(true,state.zoom_valid,state.active,diagnostic_phase);
    }
    state.natural_alpha = 255;
    if (state.ready) {
        rd(state.anim + P_ALPHA, &state.natural_alpha, 1);
        for (unsigned i = 0; i < state.count; ++i)
            if (state.panes[i].ptr == state.anim && state.panes[i].changed) state.natural_alpha = state.panes[i].saved_alpha;
    }
    bool prepare_detail = outdoors && has_phase && native_phase == 0 &&
        (state.full_map_enabled || (state.block_minimap && configured && !state.hidden));
    uint64_t original = prepare_detail ? state.texture : 0;
    const MtHost *notify_host = state.host;
    MtMod *notify_mod = state.mod;
    leave();

    if (original) snapshot_start(original, frame);
    startup_capture();
    terrain_lifecycle();
    title_lifecycle();
    order_lifecycle();
    if (enter()) {
        const bool guide_visible = can_open && state.active && state.ready &&
                                   state.pad_supported && snapshot_visible();
        leave();
        map_guide_update(guide_visible, frame);
    }
    if (notice && (!controls_notice || !map_guide_controls_shown()) &&
        MT_HOST_HAS(notify_host, notify) && notify_host->notify)
        notify_host->notify(notify_mod, notice, 6.0);
}

void overlay_draw(uint64_t address) {
    if (!enter()) return;
    if (state.active && state.ready) {
        for (unsigned i = 0; i < state.count; ++i) {
            Pane *pane = &state.panes[i];
            if (pane->ptr != address) continue;
            force_pane(pane);
            break;
        }
    }
    leave();
}

void overlay_alpha(uint64_t address) {
    if (!enter()) return;
    if (state.valid && state.ready) {
        for (unsigned i = 0; i < state.count; ++i) {
            Pane *pane = &state.panes[i];
            if (pane->ptr != address) continue;

            if (state.active) force_pane(pane);
            break;
        }
    }
    leave();
}

static void full_map_marker(Request *request, const float reference_scale[2]);

static void request_scale_metadata(Request *request, uint64_t description, uint64_t owner, bool is_mask) {
    uint32_t phase = 0, width = 0, height = 0;
    float center_world[3];
    uint64_t display = ptr(state.base + G->display);
    if (!state.active || !state.scale_owned || !context_ready() ||
        !rd(state.widget + 0xa4, &phase, 4) || phase != 0 ||
        !display || !rd(display + 0x48, &width, 4) || !rd(display + 0x4c, &height, 4) ||
        width < 320 || width > 16384 || height < 180 || height > 16384 ||
        !read_translation(ptr(state.position_root + 0xe0), center_world) ||
        !rd(description + 0x48, request->original_position, sizeof request->original_position)) return;
    request->owner_reference = ptr(owner + 0x38);
    if (!canvas_identity(owner, request->owner_reference)) return;
    for (unsigned i = 0; i < 2; ++i) {
        if (!isfinite(state.scale_saved[i]) || fabsf(state.scale_saved[i]) < 0.0001f ||
            !isfinite(request->original_position[i]) || fabsf(request->original_position[i]) > 10000000) return;
        request->factor[i] = state.scale_applied[i] / state.scale_saved[i];
        if (!isfinite(request->factor[i]) || request->factor[i] < 0.25f || request->factor[i] > (snapshot_visible() ? 8.0f : 1.5f)) return;
    }
    request->center[0] = center_world[0] * (1920.0f / width) + 960.0f;
    request->center[1] = 540.0f - center_world[1] * (1080.0f / height);
    request->correct_scale = true;
    if (snapshot_visible()) {
        const float reference_scale[2] = {1920.0f / width, 1080.0f / height};
        if (!is_mask) full_map_marker(request, reference_scale);
        return;
    }
    request->zoom=state.zoom_valid && state.zoom_center_valid;
    if (request->zoom) {
        memcpy(request->zoom_factor,state.zoom_factor,sizeof request->zoom_factor);
        request->icon_factor=state.icon_factor;
        memcpy(request->player_offset,state.zoom_offset,sizeof request->player_offset);
        memcpy(request->zoom_center,state.zoom_center,sizeof request->zoom_center);
    }
}

static void full_map_marker(Request *request, const float reference_scale[2]) {
    MapTextureGeometry geometry;
    float origin[2], extent[2];
    if (!state.native_marker_center_valid || !snapshot_geometry(&geometry) ||
        !rd(state.widget + 0xa8, origin, sizeof origin) ||
        !rd(state.widget + 0xb8, extent, sizeof extent)) return;
    MapTextureView view = snapshot_view();
    if (!(view.span > 0) || !isfinite(view.span)) return;
    for (unsigned i = 0; i < 2; ++i) {
        if (!isfinite(origin[i]) || !isfinite(extent[i]) || extent[i] < 1 || extent[i] > 10000000) return;
        /* Native marker anchors are expressed as 512 reference units per map
           extent, in +X/+Z after ab55a8. Convert their origin and derivative
           into the same captured texture coordinates used by the terrain. */
        float pane = MAP_TEXTURE_UNITS * state.scale_applied[i] * reference_scale[i];
        request->zoom_center[i] = state.native_marker_center[i];
        map_native_marker_projection(&geometry, &view, i, SNAPSHOT_WIDTH, origin[i], extent[i],
                                     request->center[i], pane, &request->full_center[i],
                                     &request->full_factor[i]);
    }
    request->full_map = true;
    request->icon_factor = .75f; /* Hold the fit-view icon size as the camera zooms. */
}

void overlay_enqueue(uint64_t owner, uint64_t description, uint64_t destination, uint64_t caller, const float *anchor) {
    bool map_call = caller >= state.base + G->map_call_begin && caller < state.base + G->map_call_end;
    if (!enter()) {
        if (injecting && map_call) canvas_request_unknown();
        return;
    }
    if (injecting && map_call) canvas_request(true, !state.active || !state.valid || !state.ready);
    /* Any new accepted enqueue into the same slot invalidates its old origin. */
    Request *previous = &state.requests[(destination >> 4) & 1023];
    if (previous->address == destination) memset(previous, 0, sizeof *previous);
    /* Attribute map-origin requests before copying; correction happens only
       on the matched destination record at consumption, never caller temporaries. */
    if (state.valid && map_call) {

        Request request = {.address = destination, .frame = state.frame};
        if (rd(description, request.first, sizeof request.first) && rd(description + 0x6c, &request.flags, 1)) {
            state.queue_owner = owner;
            uint64_t ref = ptr(owner + 0x38), plc = ref ? ptr(ref + 0x10) : 0;
            uint64_t object = plc ? ptr(plc + 0x28) : 0;
            state.queue_layout = object ? ptr(object + 0x10) : 0;
            request.is_mask = caller == state.base+G->map_mask_caller;
            request.is_cone = caller == state.base+G->map_cone_caller;
            request_scale_metadata(&request, description, owner, request.is_mask);
            if ((request.zoom || request.full_map) && (request.is_cone || caller==state.base+G->map_full_caller)) {
                request.has_anchor=anchor && isfinite(anchor[0]) && isfinite(anchor[1]) &&
                    fabsf(anchor[0])<10000000 && fabsf(anchor[1])<10000000;
                if (request.has_anchor) memcpy(request.anchor,anchor,sizeof request.anchor);
                else if (request.zoom) request.icon_factor=request.zoom_factor[0];
            }
            if (request.is_mask) {
                request.zoom = false;
                int32_t size[2];
                float center[2];
                state.native_marker_center_valid = rd(description+0x18,size,8) &&
                    size[0]==NATIVE_MASK_UNITS && size[1]==NATIVE_MASK_UNITS && rd(description+0x48,center,8) &&
                    isfinite(center[0]) && isfinite(center[1]);
                if (state.native_marker_center_valid) memcpy(state.native_marker_center,center,sizeof center);
                state.zoom_center_valid = state.zoom_valid && state.native_marker_center_valid;
                if (state.zoom_center_valid) memcpy(state.zoom_center,center,sizeof center);
            }
            state.requests[(destination >> 4) & 1023] = request;

        }
    }
    leave();
}

void overlay_consume(uint64_t owner, uint64_t address) {
    if (!enter()) return;
    if (state.valid && owner == state.queue_owner) {
        Request *request = &state.requests[(address >> 4) & 1023];
        uint64_t first[2]; uint8_t flags = 0;
        bool matched = request->address == address && state.frame - request->frame <= 3 &&
            rd(address, first, sizeof first) && rd(address + 0x6c, &flags, 1) &&
            !memcmp(first, request->first, sizeof first) && flags == request->flags;
        if (matched) {

            uint32_t phase = 0;
            if (request->correct_scale && !request->corrected && state.active && state.scale_owned &&
                context_ready() && canvas_identity(owner, request->owner_reference) &&
                rd(state.widget + 0xa4, &phase, 4) && phase == 0) {
                float position[2]; int32_t size[2];
                if (rd(address + 0x48, position, sizeof position) && rd(address + 0x18, size, sizeof size) &&
                    !memcmp(position, request->original_position, sizeof position) &&
                    size[0] > 0 && size[1] > 0 && size[0] <= 8192 && size[1] <= 8192) {
                    /* A record is processed once. Mark before writes so a failed
                       or duplicate observation cannot compound the correction. */
                    request->corrected = true;
                    float icon_factor = (request->zoom || request->full_map) ? request->icon_factor : 1.0f;
                    if (!request->is_mask) icon_factor *= .8f;
                    if (request->is_cone) icon_factor *= 2.0f / 3.0f;
                    for (unsigned i = 0; i < 2; ++i) {
                        float mapped=position[i];
                        float anchor=request->has_anchor?request->anchor[i]:mapped;
                        if (request->full_map) {
                            position[i]=request->full_center[i] +
                                (anchor-request->zoom_center[i])*request->full_factor[i] +
                                (mapped-anchor)*request->factor[i]*icon_factor;
                        } else {
                            if (request->zoom)
                                mapped=request->zoom_center[i]+
                                    (anchor-request->zoom_center[i]-request->player_offset[i])*request->zoom_factor[i]+
                                    (mapped-anchor)*icon_factor;
                            position[i]=request->center[i]+(mapped-request->center[i])*request->factor[i];
                        }
                    }
                    if (state.host->mem_write(address + 0x48, position, sizeof position) != MT_OK) ++state.marker_errors;
                    /* Dimensions are still reference-space integers here. Scale
                       icons, cone and mask once, preserving UVs and rotation. */
                    for (unsigned i = 0; i < 2; ++i) {
                        int32_t scaled = (int32_t)lroundf(size[i] * request->factor[i] * icon_factor);
                        size[i] = scaled > 0 ? scaled : 1;
                    }
                    if (state.host->mem_write(address + 0x18, size, sizeof size) != MT_OK) ++state.marker_errors;
                }
            }
        }
    }
    leave();
}

void overlay_update(uint64_t widget) {
    if (injecting) return;
    if (!enter()) return;
    if (!state.valid || widget != state.widget) { leave(); return; }
    /* Match native game updates, which can occur more than once per host
       frame. The thread-local injecting guard prevents recursive assembly. */

    restore();
    state.ready = context_ready();
    if (!state.ready) { state.active = false; state.valid = false; leave(); return; }
    rd(state.anim + P_ALPHA, &state.natural_alpha, 1);
    if (!rd(widget + 0xa4, &state.widget_state, 4)) { leave(); return; }
    /* Native states 2/3 already run the complete assembly routine. States
       0/4/5 do not; add its drawing work there without changing the state. */
    if (state.active && !canvas_current(state.canvas)) state.active = false;
    bool add = state.active &&
               (state.widget_state == 0 || state.widget_state == 4 || state.widget_state == 5);
    if (!add) { leave(); return; }
    prepare_composition();
    canvas_request(false, false);
    const MtHost *host = state.host;
    uint64_t function = state.base + G->map_call_begin;
    leave();
    /* A guest call can invoke our composition hook. Do not hold the state lock
       across it, and distinguish that re-entry from a native menu assembly. */
    MtCall args = {0}; args.x[0] = widget;
    injecting = true;
    int result = host->call_guest(function, &args);
    injecting = false;
    if (enter()) {
        if (result != MT_OK) ++state.composition_errors;
        leave();
    }
    terrain_lifecycle();
}

void overlay_composition(uint64_t widget) {
    if (!enter()) return;
    if (state.valid && widget == state.widget) {
        if (state.active && state.ready && canvas_current(state.canvas)) prepare_composition();
    }
    leave();
}

void overlay_render(uint64_t object) {
    if (!enter()) return;
    if (state.active && state.ready && state.natural_alpha < 255 && object == state.renderer &&
        state.frame - state.last_refresh >= 30) {
        unsigned char record[0x22];
        if (rd(object + RECORD, record, sizeof record)) {
            uint64_t texture, secondary;
            memcpy(&texture, record, 8); memcpy(&secondary, record + 8, 8);
            /* Preserve the game's dirty/work byte (+0x20). Only ask the existing
               renderer to consume pending work; never force its body or call it. */
            if (texture == state.texture && secondary && record[0x20] && !record[0x21] && wr8(object + RECORD + 0x21, 1)) {
                state.last_refresh = state.frame;
            }
        }
    }
    leave();
}

/* On-demand support status only: no sampling, tracing or private file output. */
void overlay_status(void) {
    if (!enter()) return;
    char message[384], zoom_message[256];
    snprintf(message,sizeof message,
        "Minimap status: active=%d captured=%d ready=%d corner=%s title_id=%u title_applies=%llu title_writes=%llu errors(write/title/terrain/canvas/position/scale/markers/availability/composition/order)=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu",
        state.active,state.valid,state.ready,corners[state.corner],state.title_id,
        (unsigned long long)state.title_applies,(unsigned long long)state.title_writes,
        (unsigned long long)state.failures,(unsigned long long)state.title_errors,
        (unsigned long long)state.terrain_errors,0ull,
        (unsigned long long)state.position_errors,(unsigned long long)state.scale_errors,
        (unsigned long long)state.marker_errors,(unsigned long long)state.availability_errors,
        (unsigned long long)state.composition_errors,(unsigned long long)state.order_errors);
    snprintf(zoom_message,sizeof zoom_message,"Minimap zoom: enabled=%d valid=%d offset=(%.3f,%.3f) uv_writes=%llu errors=%llu",1,state.zoom_valid,state.zoom_offset[0],state.zoom_offset[1],(unsigned long long)state.zoom_writes,(unsigned long long)state.zoom_errors);
    bool requested = state.configured && !state.hidden;
    bool available = state.availability_known && state.outdoors && state.ready;
    bool active = state.active;
    CanvasSelection selected = state.canvas;
    leave();
    state.host->log(state.mod,MT_LOG_INFO,message);
    state.host->log(state.mod,MT_LOG_INFO,zoom_message);
    canvas_dump(requested, available, active, selected);
}

/* This hook is reached only after the native actor eligibility gates. Change
   the map-local acceptance bit; leave live position, icon lookup and spatial
   checks to the original code. No quest, discovery or save flags are written. */
void overlay_pokemon_expand(MtHookCtx *ctx) {
    if (!enter()) return;
    if (!state.active || !state.valid || !state.ready ||
        !state.host->config_bool(state.mod,"pokemon_markers")) { leave(); return; }
    const MtHost *host=state.host;
    uint64_t stack=host->reg_get(ctx,MT_REG_SP), widget=0;
    uint64_t manager=host->reg_get(ctx,23), index=host->reg_get(ctx,25);
    uint64_t species=host->reg_get(ctx,19), flags=host->reg_get(ctx,28);
    uint32_t phase=UINT32_MAX;int32_t count=0,capacity=0;
    uint16_t handle=0,live_handle=0;
    if (stack && stack<=UINT64_MAX-0x20 &&
        rd(stack+0x18,&widget,8) && widget==state.widget && context_ready() &&
        rd(widget+0xa4,&phase,4) && phase==0 &&
        manager && manager==ptr(state.base+G->players) &&
        rd(manager+G->players_count,&count,4) && rd(manager+G->players_capacity,&capacity,4) &&
        count>0 && capacity>=count && capacity<=4096 && index<(uint64_t)count &&
        species>0 && species<=1023 && rd(stack+0xc,&handle,2)) {
        uint64_t vector=ptr(manager+G->players_vector);
        if (vector && vector<=UINT64_MAX-index*2 &&
            rd(vector+index*2,&live_handle,2) && handle==live_handle) {
            bool changed=false;
            if(!(flags&1)) {
                int result=host->reg_set(ctx,28,(uint32_t)flags|1u);
                changed=result==MT_OK;
                triage_expand(changed);
                if (result!=MT_OK) ++state.marker_errors;
            }
            levels_actor(ctx,widget,handle,(flags&1)||changed);
        }
    }
    leave();
}

bool overlay_guard_allowed(uint64_t owner) {
    if(!enter())return false;
    uint32_t phase=UINT32_MAX;
    bool allowed=state.active&&state.valid&&state.ready&&state.queue_owner==owner&&
        rd(state.widget+0xa4,&phase,4)&&phase==0;
    leave();return allowed;
}

bool overlay_pokemon_levels_allowed(uint64_t widget){
    if(!enter())return false;uint32_t phase=UINT32_MAX;
    bool allowed=state.active&&state.valid&&state.ready&&state.widget==widget&&
        state.host->config_bool(state.mod,"pokemon_markers")&&rd(widget+0xa4,&phase,4)&&phase==0;
    leave();return allowed;
}
void overlay_health(void){
    if(!enter())return;
    uint64_t totals[]={state.failures,state.title_errors,state.terrain_errors,state.position_errors,
        state.scale_errors,state.marker_errors,state.availability_errors,state.composition_errors,
        state.order_errors,state.zoom_errors};
    bool wanted=state.requested&&state.ready;uint64_t frame=state.frame,widget=state.widget;
    leave();
    for(unsigned i=0;i<sizeof totals/sizeof *totals;++i)support_observe(i,totals[i],widget,0);
    canvas_health(frame,wanted);
}
