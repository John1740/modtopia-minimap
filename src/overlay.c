/* SPDX-License-Identifier: MIT
 * Minimap native engine. Only effective-alpha bytes in the captured minimap
 * layout, its renderer's request byte, and the validated root local translation
 * native XY scale, and native dirty flag may be written. Validated caller-owned
 * UV argument pairs select the player-centred crop. Matched map queue
 * records also receive bounded position/mask corrections before consumption. Canvas client masks
 * are read-only; native lifecycle functions manage the captured canvas.
 */
#include "overlay.h"
#include "canvas.h"
#include "levels.h"
#include "triage.h"
#include "support.h"
#include <stdatomic.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include "platform.h"

enum { MAX_PANES = 64, P_ALPHA = 275, P_LAYOUT = 216, P_NAME = 176, P_NAME_LEN = 272,
       RECORD = 0x63bd0, OWNER = 0x3561780, GAME = 0x3561710 };
typedef struct Pane {
    uint64_t ptr, name_ptr;
    uint16_t name_len;
    uint8_t saved_alpha;
    bool changed;
} Pane;
typedef struct Request {
    uint64_t address, frame, first[2];
    uint8_t flags;
    bool correct_scale, corrected, zoom;
    float player_offset[2], zoom_center[2], anchor[2], zoom_factor[2], icon_factor[2];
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
    bool zoom_enabled, zoom_valid, zoom_key, zoom_center_valid, fullscreen, fullscreen_key;
    float zoom_uv[4][2], zoom_offset[2], zoom_center[2], zoom_factor[2], icon_factor, zoom_span_world;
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
/* Position changes only at the native attachment caller, before propagation. */
void overlay_attachment(uint64_t subject, uint64_t caller) {
    if (!subject || caller != state.base + 0xa71370 ||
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
            if (rd(pane->ptr + P_ALPHA, &alpha, 1) && alpha == 255)
                wr8(pane->ptr + P_ALPHA, pane->saved_alpha);
        }
        pane->changed = false;
    }
}
static bool world(uint8_t *stage) {
    uint64_t game = ptr(state.base + GAME);
    uint32_t permissions = 0;
    return game && rd(game + 0x18, stage, 1) && rd(game + 0x8c, &permissions, 4) && permissions != 0;
}
static bool context_ready(void) {
    uint8_t stage = 0;
    uint64_t owner = ptr(state.base + OWNER);
    return state.valid && world(&stage) && stage == state.stage && live_layout() == state.layout &&
           owner && ptr(owner + 0x1200) == state.renderer && ptr(state.renderer + RECORD) == state.texture;
}

static void force_pane(Pane *pane) {
    if (!same_pane(pane)) return;
    uint8_t alpha = 0;
    if (rd(pane->ptr + P_ALPHA, &alpha, 1) && alpha != 255) {
        if (!pane->changed) pane->saved_alpha = alpha;
        if (wr8(pane->ptr + P_ALPHA, 255)) { pane->changed = true;  }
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
        rd(order->reference, &id, sizeof id) && id == (index ? 3 : 118) &&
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
        uint64_t function = state.base + 0xeaf4e0;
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
    if (want == state.terrain_bound) { leave(); return; }
    uint64_t widget = state.widget, layout = state.layout, texture = state.texture;
    const MtHost *host = state.host;
    MtCall args = {0}; args.x[0] = widget + 0x30; args.x[1] = 8;
    uint64_t function = state.base + (want ? 0xa7e320 : 0xa7e660);
    if (want) { args.x[2] = texture; args.x[3] = state.base + 0x278ee3f; }
    leave();
    int result = host->call_guest(function, &args);
    if (enter()) {
        if (state.widget == widget && state.layout == layout && context_ready()) {
            if (result != MT_OK || (want && !args.x[0])) ++state.terrain_errors;
            else {
                state.terrain_bound = want;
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
        float factor=(float)(percent/100.0);
        if(state.fullscreen){
            uint64_t ui=ptr(state.base+0x35618d0);uint32_t size[2];
            if(!ui||!rd(ui+0x48,size,sizeof size)||size[0]<640||size[0]>16384||size[1]<360||size[1]>16384||original[0]<=0||original[1]<=0){++state.scale_errors;return;}
            factor=fminf(size[0]*0.90f/(548.0f*original[0]),size[1]*0.90f/(589.0f*original[1]));
            factor=fminf(factor,fminf(8.0f,fminf(8.0f/original[0],8.0f/original[1])));
        }
        desired[0]*=factor;desired[1]*=factor;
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
        if (!rd(entry + 0x358, &selector, 4)) return p;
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
    if (!state.valid || !state.active || !state.widget) { leave(); return; }
    uint64_t widget = state.widget, layout = state.layout, owner = ptr(widget + 0x68);
    if ((state.title_last && state.frame - state.title_last < 30) || !title_identity(widget, layout, owner)) { leave(); return; }
    state.title_last = state.frame;
    const MtHost *host = state.host;
    leave();
    MtCall call = {0};
    int result = host->call_guest(state.base + 0xabb16c, &call);
    if (!enter()) return;
    if (!title_identity(widget, layout, owner)) { leave(); return; }
    uint8_t stage = 0;
    if (result != MT_OK || !rd(ptr(state.base + GAME) + 0x18, &stage, 1)) {
        ++state.title_errors; state.title_status = 1; leave(); return;
    }
    unsigned wanted = call.x[0] & 1 ? 11 : stage;
    if (!wanted || wanted > 31) { state.title_status = 2; leave(); return; }
    TitleMessage before = title_message(owner);
    uint64_t header[2] = {0, 0};
    if (!rd(ptr(state.base + 0x3483e98), &header[1], 8)) { state.title_status = 3; leave(); return; }
    header[1] = (header[1] & ~0xffffull) | 0x50;
    bool matches = before.valid && before.count == 1 && before.argument_type == 0 && before.name_id == wanted &&
        (uint32_t)before.header[0] == 0 && before.header[1] == header[1];
    if (matches && state.title_bound && state.title_owner == owner && state.title_entry == before.entry && state.title_id == wanted) {
        state.title_status = 4; leave(); return;
    }

    state.title_bound = false;
    leave();
    call = (MtCall){0}; call.x[0] = owner; call.x[1] = 11;
    result = host->call_guest(state.base + 0xa80440, &call);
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
    result = host->call_guest(state.base + 0xa80700, &call);
    if (!enter()) return;
    if (!title_identity(widget, layout, owner)) { leave(); return; }
    if (result != MT_OK) { ++state.title_errors; state.title_status = 7; leave(); return; }
    leave();
    call = (MtCall){0}; call.x[0] = widget + 0x30; call.x[1] = 11; call.x[2] = 1;
    result = host->call_guest(state.base + 0xa7b720, &call);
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
    uint64_t ui = ptr(state.base + 0x35618d0);
    uint32_t size[2];
    if (!ui || !rd(ui + 0x48, size, sizeof size) ||
        size[0] < 640 || size[0] > 16384 || size[1] < 360 || size[1] > 16384) return false;
    float sx = state.scale_applied[0], sy = state.scale_applied[1];
    if (!isfinite(sx) || !isfinite(sy) || sx <= 0 || sy <= 0 || sx > 8 || sy > 8) return false;
    const float padding = 6, left = 274, right = 274, top = 309, bottom = 280;
    if(state.fullscreen){out[0]=0;out[1]=-(top-bottom)*sy*0.5f;return true;}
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
    state.zoom_enabled = true;
    atomic_store_explicit(&attachment_root, 0, memory_order_release);
}

void overlay_bind(uint64_t widget, uint64_t layout, uint64_t texture, uint64_t record) {
    if (!enter()) return;
    restore();
    state.valid = false; state.ready = false; state.active = false; state.startup_refresh = false; state.count = 0; state.anim = 0;
    state.queue_owner = 0; state.queue_layout = 0; state.terrain_bound = false;
    state.zoom_valid = false;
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
    uint64_t game = ptr(state.base + GAME), players = ptr(state.base + 0x3561928);
    uint64_t player = players ? ptr(players + 0x30) : 0;
    uint64_t vt = player ? ptr(player) : 0;
    if (!game || !ptr(game + 0x98) || !vt || ptr(vt + 0x238) != state.base + 0x2df72c) { leave(); return; }
    MtCall args = {0}; args.x[0] = player;

    const MtHost *host = state.host; uint64_t function = state.base + 0x2df72c;
    leave();
    int result = host->call_guest(function, &args);
    if (!enter()) return;
    if (result != MT_OK) { ++state.availability_errors; leave(); return; }
    state.availability_known = true; state.outdoors = (uint32_t)args.x[0] == 0;
    leave();
}

static void startup_capture(void) {
    if (!enter()) return;
    if (!state.requested || state.valid || state.frame - state.startup_last < 30) { leave(); return; }
    state.startup_last = state.frame;
    uint64_t manager = ptr(state.base + OWNER), vector[2], instances[2];
    if (!manager || !rd(manager + 0x18, vector, sizeof vector) || vector[1] <= 118 || vector[1] > 4096) { leave(); return; }
    uint64_t group = ptr(vector[0] + 118 * 8), list = group ? ptr(group) : 0;
    uint16_t count = 0;
    if (!group || !rd(group + 8, &count, 2) || !count || !list ||
        !rd(list, instances, sizeof instances) || !instances[1] || instances[1] > 64 || count > instances[1]) { leave(); return; }
    uint64_t widget = ptr(instances[0]), ref = widget ? ptr(widget + 0x38) : 0;
    uint16_t id = 0; uint32_t phase = 0;
    if (!ref || !rd(ref, &id, 2) || id != 118 || !rd(widget + 0xa4, &phase, 4) || phase != 0) { leave(); return; }
    uint64_t plc = ptr(ref + 0x10), inner = plc ? ptr(plc + 0x28) : 0;
    uint64_t layout = inner ? ptr(inner + 0x10) : 0;
    uint64_t renderer = ptr(manager + 0x1200), texture = renderer ? ptr(renderer + RECORD) : 0;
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

/* Observe the four native UV setter calls and change
   only their caller-owned two-float argument buffer. The original setter
   performs the material update; no host pointer is passed to guest code. */
void overlay_zoom_uv(uint64_t subject, uint64_t pane, uint64_t vertex,
                     uint64_t values, uint64_t caller, uint64_t stack) {
    static const uint64_t returns[4] = {0xf63bd4,0xf63bf0,0xf63c0c,0xf63c28};
    if (pane != 8 || vertex > 3 || caller != state.base + returns[vertex] ||
        !stack || values < stack || values - stack > 0xf8 || (values & 7)) return;
    while (!enter()) platform_yield();
    uint32_t phase=0;
    bool want = state.zoom_enabled && state.active && state.ready &&
        subject == state.widget + 0x30 && context_ready() &&
        rd(state.widget + 0xa4,&phase,4) && phase == 0;
    if (!want) { triage_zoom("inactive-menu-or-toggle",NULL,NULL,NULL,NULL,0);leave(); return; }
    if (vertex == 0) {
        state.zoom_valid = false; state.zoom_center_valid = false;
        uint64_t widget=state.widget, layout=state.layout;
        uint64_t players=ptr(state.base+0x3561928), player=players?ptr(players+0x30):0;
        uint64_t vt=player?ptr(player):0, getter=vt?ptr(vt+0x10):0;
        const MtHost *host=state.host;
        float origin[2],extent[2],texture[2];
        bool valid = getter == state.base+0x2e4084 &&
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
        float distance=isfinite(configured)?(float)fmax(8400.0,fmin(25200.0,configured)):14400.0f;
        float zoom=25200.0f/distance;
        /* Fixed world coverage, calibrated near the
           25284-unit region's old1.75x view. Do not clamp per-axis factors to1:
           a small region can legitimately occupy less than this viewport. */
        state.zoom_span_world=distance;
        state.icon_factor=1.0f+(zoom-1.0f)*0.5f;
        for(unsigned i=0;i<2;++i)state.zoom_factor[i]=extent[i]/state.zoom_span_world;
        triage_zoom("calculating",position,origin,extent,texture,zoom);
        float delta[2]={position[0]-origin[0],position[2]-origin[1]};
        bool outside=false;
        for (unsigned i=0;i<2;++i) {
            float centre=0.5f+delta[i]/texture[i], half=state.zoom_span_world/(2.0f*texture[i]);
            outside |= centre-half<0 || centre+half>1;
            if (!isfinite(centre) || !isfinite(half) || half<=0 || half>4 || fabsf(centre)>8) {
                triage_zoom("invalid-crop",position,origin,extent,texture,zoom);
                ++state.zoom_errors;leave();return;
            }
            state.zoom_offset[i]=delta[i]/extent[i]*512.0f;
            for (unsigned v=0;v<4;++v) state.zoom_uv[v][i]=centre+(((v>>i)&1)?half:-half);
        }
        state.zoom_valid=true;
        triage_zoom(outside?"applied-outside":"applied",position,origin,extent,texture,zoom);
    }
    if (state.zoom_valid && state.zoom_enabled) {
        float original[2];
        if (rd(values,original,sizeof original) && isfinite(original[0]) && isfinite(original[1])) {
            if (state.host->mem_write(values,state.zoom_uv[vertex],8)==MT_OK) ++state.zoom_writes;
            else ++state.zoom_errors;
        }
    }
    leave();
}

void overlay_frame(uint64_t frame) {
    /* Evaluate on FrameStart with a valid host game context; do not hold
       the overlay guard across guest dispatch. */
    check_availability();
    if (!enter()) return;
    state.frame = frame;
    state.corner = configured_corner();
    const char *zoom_key = state.host->config_string(state.mod,"zoom_key");
    bool zoom_down = zoom_key && MT_HOST_HAS(state.host,key_down) && state.host->key_down && state.host->key_down(state.mod,zoom_key);
    if (zoom_down && !state.zoom_key) { state.zoom_enabled=!state.zoom_enabled; state.zoom_valid=false; }
    state.zoom_key=zoom_down;
    bool configured = state.host->config_bool(state.mod, "map_enabled") != 0;
    if (configured != state.configured) { state.hidden = false; state.configured = configured; }
    const char *key = state.host->config_string(state.mod, "toggle_key");
    bool down = key && MT_HOST_HAS(state.host, key_down) && state.host->key_down && state.host->key_down(state.mod, key);
    if (down && !state.toggle_down) {
        state.hidden = !state.hidden;
        state.host->log(state.mod, MT_LOG_INFO, state.hidden ? "Minimap off for this session." : "Minimap on for this session.");
    }
    state.toggle_down = down;
    const char *fullscreen_key=state.host->config_string(state.mod,"fullscreen_key");
    bool fullscreen_down=fullscreen_key&&MT_HOST_HAS(state.host,key_down)&&state.host->key_down&&state.host->key_down(state.mod,fullscreen_key);
    uint32_t map_phase=~0u;
    bool can_enlarge=configured&&!state.hidden&&state.availability_known&&state.outdoors&&context_ready()&&rd(state.widget+0xa4,&map_phase,4)&&map_phase==0;
    if(fullscreen_down&&!state.fullscreen_key&&can_enlarge)state.fullscreen=!state.fullscreen;
    state.fullscreen_key=fullscreen_down;
    if(!configured||state.hidden)state.fullscreen=false;
    state.requested = configured && !state.hidden && state.availability_known && state.outdoors;
    state.ready = context_ready();
    state.active = state.requested && state.ready && canvas_current(state.canvas);
    if (!state.active) restore();
    if (state.valid && !state.ready) state.valid = false;
    if (triage_enabled()) {
        uint32_t diagnostic_phase=UINT32_MAX;rd(state.widget+0xa4,&diagnostic_phase,4);
        triage_view(state.zoom_enabled,state.zoom_valid,state.active,diagnostic_phase);
    }
    state.natural_alpha = 255;
    if (state.ready) {
        rd(state.anim + P_ALPHA, &state.natural_alpha, 1);
        for (unsigned i = 0; i < state.count; ++i)
            if (state.panes[i].ptr == state.anim && state.panes[i].changed) state.natural_alpha = state.panes[i].saved_alpha;
    }
    leave();
    startup_capture();
    terrain_lifecycle();
    title_lifecycle();
    order_lifecycle();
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

static void request_scale_metadata(Request *request, uint64_t description, uint64_t owner) {
    uint32_t phase = 0, width = 0, height = 0;
    float center_world[3];
    uint64_t display = ptr(state.base + 0x35618d0);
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
        if (!isfinite(request->factor[i]) || request->factor[i] < 0.25f || request->factor[i] > (state.fullscreen?8.0f:1.5f)) return;
    }
    request->center[0] = center_world[0] * (1920.0f / width) + 960.0f;
    request->center[1] = 540.0f - center_world[1] * (1080.0f / height);
    request->correct_scale = true;
    request->zoom=state.zoom_enabled && state.zoom_valid && state.zoom_center_valid;
    if (request->zoom) {
        memcpy(request->zoom_factor,state.zoom_factor,sizeof request->zoom_factor);
        request->icon_factor[0]=request->icon_factor[1]=state.icon_factor;
        memcpy(request->player_offset,state.zoom_offset,sizeof request->player_offset);
        memcpy(request->zoom_center,state.zoom_center,sizeof request->zoom_center);
    }
}

void overlay_enqueue(uint64_t owner, uint64_t description, uint64_t destination, uint64_t caller, const float *anchor) {
    bool map_call = caller >= state.base + 0xf63580 && caller < state.base + 0xf67014;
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
            request_scale_metadata(&request, description, owner);
            if (request.zoom && (caller==state.base+0xf6455c || caller==state.base+0xf663e8)) {
                request.has_anchor=anchor && isfinite(anchor[0]) && isfinite(anchor[1]) &&
                    fabsf(anchor[0])<10000000 && fabsf(anchor[1])<10000000;
                if (request.has_anchor) memcpy(request.anchor,anchor,sizeof request.anchor);
                else memcpy(request.icon_factor,request.zoom_factor,sizeof request.icon_factor); /* Keep native attachment if unavailable. */
            }
            if (caller == state.base+0xf63f20) {
                request.zoom=false;
                int32_t size[2]; float center[2];
                state.zoom_center_valid = state.zoom_valid && rd(description+0x18,size,8) &&
                    size[0]==486 && size[1]==486 && rd(description+0x48,center,8) &&
                    isfinite(center[0]) && isfinite(center[1]);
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
                    for (unsigned i = 0; i < 2; ++i) {
                        float mapped=position[i];
                        if (request->zoom) {
                            float anchor=request->has_anchor?request->anchor[i]:mapped;
                            mapped=request->zoom_center[i]+
                                (anchor-request->zoom_center[i]-request->player_offset[i])*request->zoom_factor[i]+
                                (mapped-anchor)*request->icon_factor[i];
                        }
                        position[i]=request->center[i]+(mapped-request->center[i])*request->factor[i];
                    }
                    if (state.host->mem_write(address + 0x48, position, sizeof position) != MT_OK) ++state.marker_errors;
                    /* Dimensions are still reference-space integers here. Scale
                       icons, cone and mask once, preserving UVs and rotation. */
                    for (unsigned i = 0; i < 2; ++i) {
                        int32_t scaled = (int32_t)lroundf(size[i] * request->factor[i] * (request->zoom ? request->icon_factor[i] : 1.0f));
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
    uint64_t function = state.base + 0xf63580;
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
        "Minimap status: active=%d captured=%d ready=%d fullscreen=%d corner=%s title_id=%u title_applies=%llu title_writes=%llu errors(write/title/terrain/canvas/position/scale/markers/availability/composition/order)=%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu",
        state.active,state.valid,state.ready,state.fullscreen,corners[state.corner],state.title_id,
        (unsigned long long)state.title_applies,(unsigned long long)state.title_writes,
        (unsigned long long)state.failures,(unsigned long long)state.title_errors,
        (unsigned long long)state.terrain_errors,0ull,
        (unsigned long long)state.position_errors,(unsigned long long)state.scale_errors,
        (unsigned long long)state.marker_errors,(unsigned long long)state.availability_errors,
        (unsigned long long)state.composition_errors,(unsigned long long)state.order_errors);
    snprintf(zoom_message,sizeof zoom_message,"Minimap zoom: enabled=%d valid=%d offset=(%.3f,%.3f) span_world=%.3f factors=(%.6f,%.6f) icon_factor=%.3f uv_writes=%llu errors=%llu",state.zoom_enabled,state.zoom_valid,state.zoom_offset[0],state.zoom_offset[1],state.zoom_span_world,state.zoom_factor[0],state.zoom_factor[1],state.icon_factor,(unsigned long long)state.zoom_writes,(unsigned long long)state.zoom_errors);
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
        manager && manager==ptr(state.base+0x3561928) &&
        rd(manager+0x2c4,&count,4) && rd(manager+0x2c0,&capacity,4) &&
        count>0 && capacity>=count && capacity<=4096 && index<(uint64_t)count &&
        species>0 && species<=1023 && rd(stack+0xc,&handle,2)) {
        uint64_t vector=ptr(manager+0x2b8);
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
