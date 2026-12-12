/* SPDX-License-Identifier: MIT */
#include "map_guide.h"
#include "triage.h"
#include "game_layout.h"

#include <inttypes.h>
#include <math.h>
#include <string.h>
#include <stdatomic.h>
#include <stdio.h>

/* Game addresses and offsets for the running version (game_layout.c). */
#define UI_MANAGER (G->ui)
#define TABLE_MANAGER (G->table)
#define INPUT_MANAGER (G->input)
#define GUIDE_VTABLE (G->vt_guide)
#define GUIDE_FILL (G->guide_fill)
#define GUIDE_LAYOUT (G->guide_layout)
#define PART_FILL (G->part_fill)
#define PART_MEASURE (G->part_measure)
#define PART_PAIR_FILL (G->part_pair_fill)
#define PART_PAIR_MEASURE (G->part_pair_measure)
#define PART_REPLACE (G->part_replace)
#define PART_PANE_VISIBLE (G->pane_visible)
#define PART_LOOKUP (G->part_lookup)
#define PART_ICON (G->part_icon)
#define PART_TEXT (G->part_text)
#define PART_POSITION (G->part_position)
#define PART_SHOW (G->part_show)
#define GUEST_ALLOC (G->guest_alloc)
#define GUEST_ALLOC_TAG (G->alloc_tag)
#define WIDGET_DISMISS (G->widget_dismiss)

enum {
    GUIDE_ENTRIES = 0xb0,
    GUIDE_ENTRY_SIZE = 0x360,
    SCRATCH_SIZE = 64,
    PAUSE_SET = 33,
    GUIDE_SLOTS = 6,
    SWITCH_B_INDEX = 7, /* Game action table code, separate from the pad bit. */
    NATIVE_TRACE_LIMIT = 24
};

static const MtHost *host;
static MtMod *self;
static uint64_t base;
static bool enabled;
static uint64_t scratch;
static _Atomic bool full_guide;
static _Atomic uint64_t owned_guide;
static _Atomic unsigned trace_remaining;
static _Atomic uint64_t last_native_event;
static _Thread_local struct {
    uint64_t widget;
    uint16_t close_id;
    unsigned supplied;
    bool part_filled;
} fill;
static _Thread_local uint64_t dismissing;
static _Thread_local uint64_t restoring;
/* While the map is open the player guide belongs to the map. Native requests
   for it (the Pick up prompt and similar) are held, and the newest one is
   replayed on close. native_want: HELD_KNOWN | flag << 8 | set, set 0 = hidden. */
enum { HELD_KNOWN = 1u << 31, GUIDE_SET = 0xf0, GUIDE_FLAG = 0xf3 };
static _Atomic bool holding;
static _Atomic uint32_t native_want;
static struct {
    uint64_t reference, opened, next_check, trace_until;
    bool visible, attempted, busy_logged, trace_enabled;
} state;

static bool read_at(uint64_t address, void *out, size_t size) {
    return address && address <= UINT64_MAX - size && host->mem_read(address, out, size) == MT_OK;
}

static uint64_t pointer_at(uint64_t address) {
    uint64_t value = 0;
    return read_at(address, &value, sizeof value) ? value : 0;
}

static void log_state(int level, const char *event, uint64_t widget, unsigned set, unsigned phase) {
    if (level == MT_LOG_INFO && !triage_enabled()) return;
    char message[180];
    snprintf(message, sizeof message, "LiveMap guide %s widget=%" PRIx64 " set=%u phase=%u",
             event, widget, set, phase);
    host->log(self, level, message);
}

typedef struct GuideLookup {
    uint64_t candidate, vtable;
} GuideLookup;

static uint64_t player_guide(GuideLookup *lookup) {
    const uint64_t manager = pointer_at(base + UI_MANAGER);
    uint64_t lists[2];
    if (!manager || !read_at(manager + 0x18, lists, sizeof lists) || !lists[0] ||
        !lists[1]) return 0;
    const uint64_t group = pointer_at(lists[0] + (lists[1] > 1 ? 8 : 0));
    uint16_t first;
    if (!group || !read_at(group + 8, &first, sizeof first) || !first) return 0;
    const uint64_t vector = pointer_at(group);
    uint64_t entries[2];
    if (!vector || !read_at(vector, entries, sizeof entries) || !entries[0] ||
        first > entries[1] || entries[1] > 1024) return 0;
    const uint64_t widget = pointer_at(entries[0] + (first - 1u) * 8u);
    const uint64_t vtable = widget ? pointer_at(widget) : 0;
    if (lookup) *lookup = (GuideLookup){widget, vtable};
    return vtable == base + GUIDE_VTABLE ? widget : 0;
}

static bool guide_state(uint64_t widget, unsigned *phase, uint8_t *pending) {
    return widget && read_at(widget + 0x90, phase, sizeof *phase) &&
           read_at(widget + 0xf1, pending, sizeof *pending);
}

static uint64_t native_lookup(uint64_t object, unsigned method, uint32_t argument) {
    uint64_t vtable = object ? pointer_at(object) : 0;
    uint64_t target = vtable ? pointer_at(vtable + method) : 0;
    if (target < base + 0x1000 || target >= base + G->text_end || (target & 3)) return 0;
    MtCall call = {.x = {object, argument}};
    return host->call_guest(target, &call) == MT_OK ? call.x[0] : 0;
}

static uint64_t table_record(uint64_t manager, unsigned offset, uint16_t id) {
    const uint64_t table = pointer_at(manager + 0x10 + offset);
    const uint64_t rows = native_lookup(table, 0x38, 0);
    const uint64_t row = native_lookup(rows, 0x30, id);
    return row ? pointer_at(row + 8) : 0;
}

static uint16_t close_guide_id(void) {
    const uint64_t manager = pointer_at(base + TABLE_MANAGER);
    const uint64_t input = pointer_at(base + INPUT_MANAGER);
    uint32_t table_count;
    uint64_t actions[2];
    if (!manager || !input || !read_at(manager + G->table_count, &table_count, sizeof table_count) ||
        table_count <= G->guide_table_count || !read_at(input + G->input_actions, actions, sizeof actions) ||
        !actions[0] || actions[1] <= actions[0] || actions[1] - actions[0] > 0x10000) return 0;
    uint16_t ids[GUIDE_SLOTS];
    const uint64_t set = table_record(manager, G->guide_table, PAUSE_SET);
    if (!read_at(set, ids, sizeof ids)) return 0;

    /* Use the pause menu's existing B entry, including its localized text and
       action ID. Skip ambiguous matches rather than guessing what a row says. */
    uint16_t close_id = 0;
    for (unsigned i = 0; i < GUIDE_SLOTS; ++i) {
        if (!ids[i] || ids[i] > 399) continue;
        const uint64_t record = table_record(manager, G->guide_rows, ids[i]);
        uint16_t action;
        uint8_t button;
        if (!record || !read_at(record + G->guide_row_action, &action, sizeof action) || action > 0x1ff || action == 0xff ||
            action >= (actions[1] - actions[0]) / 4 ||
            !read_at(actions[0] + action * 4u, &button, sizeof button) ||
            button != SWITCH_B_INDEX) continue;
        if (close_id && close_id != ids[i]) return 0;
        close_id = ids[i];
    }
    return close_id;
}

static void trace_native(uint64_t widget, unsigned set, unsigned phase, bool yielded) {
    if (yielded) {
        atomic_store(&full_guide, false);
        log_state(MT_LOG_INFO, "yielded to native guide", widget, set, phase);
        return;
    }
    if (!atomic_load(&trace_remaining)) return;
    const uint64_t key = ((widget >> 3) << 16) | ((uint64_t)set << 8) | (phase & 255u);
    if (atomic_exchange(&last_native_event, key) == key) return;
    unsigned remaining = atomic_load(&trace_remaining);
    if (remaining && atomic_compare_exchange_strong(&trace_remaining, &remaining, remaining - 1))
        log_state(MT_LOG_INFO, set ? "native fill" : "native dismiss", widget, set, phase);
}

static bool held_widget(uint64_t widget) {
    return widget && widget != fill.widget && widget != restoring && widget != dismissing &&
           atomic_load(&holding) && player_guide(NULL) == widget;
}

static int observe_fill(MtHookCtx *ctx, void *user) {
    (void)user;
    const uint64_t widget = host->reg_get(ctx, 0);
    const unsigned set = (unsigned)host->reg_get(ctx, 1) & 255u;
    if (set && held_widget(widget)) {
        /* Entry of main+ec5de0 (after its set-0 early return): nothing is
           changed yet, so returning here leaves the widget as it is. */
        const unsigned flag = (unsigned)host->reg_get(ctx, 3) & 1u;
        atomic_store(&native_want, HELD_KNOWN | flag << 8 | set);
        log_state(MT_LOG_INFO, "held native fill", widget, set, 0);
        return MT_HANDLED;
    }
    if (!set || !widget || widget == fill.widget || widget == restoring ||
        (!atomic_load(&trace_remaining) && widget != atomic_load(&owned_guide))) return MT_CONTINUE;
    uint64_t expected = widget;
    const bool yielded = atomic_compare_exchange_strong(&owned_guide, &expected, 0);
    unsigned phase = UINT32_MAX;
    uint8_t pending;
    guide_state(widget, &phase, &pending);
    trace_native(widget, set, phase, yielded);
    return MT_CONTINUE;
}

static int select_entries(MtHookCtx *ctx, void *user) {
    (void)user;
    if (!fill.widget || host->reg_get(ctx, 19) != fill.widget) return MT_CONTINUE;
    const uint64_t slot = host->reg_get(ctx, 24);
    if (slot < GUIDE_SLOTS && host->reg_set(ctx, 8, slot == 0 ? fill.close_id : 0) == MT_OK)
        fill.supplied |= 1u << slot;
    return MT_CONTINUE;
}

static int observe_part(MtHookCtx *ctx, void *user) {
    (void)user;
    if (!fill.widget) return MT_CONTINUE;
    const uint64_t fp = host->reg_get(ctx, 29);
    if (fp && pointer_at(fp + 0x38) == fill.widget) fill.part_filled = true;
    return MT_CONTINUE;
}

static int observe_dismiss(MtHookCtx *ctx, void *user) {
    (void)user;
    const uint64_t widget = host->reg_get(ctx, 0);
    if (held_widget(widget) && pointer_at(widget) == base + GUIDE_VTABLE) {
        atomic_store(&native_want, HELD_KNOWN);
        log_state(MT_LOG_INFO, "held native dismiss", widget, 0, 0);
        return MT_HANDLED;
    }
    if (!widget || widget == dismissing || widget == restoring ||
        (!atomic_load(&trace_remaining) && widget != atomic_load(&owned_guide)) ||
        pointer_at(widget) != base + GUIDE_VTABLE) return MT_CONTINUE;
    uint64_t expected = widget;
    const bool yielded = atomic_compare_exchange_strong(&owned_guide, &expected, 0);
    unsigned phase = UINT32_MAX;
    uint8_t pending;
    guide_state(widget, &phase, &pending);
    trace_native(widget, 0, phase, yielded);
    return MT_CONTINUE;
}

static int hold_prompts(MtHookCtx *ctx, void *user) {
    (void)ctx;
    (void)user;
    /* main+e75b60 rebuilds the contextual prompt (Pick up and similar) with
       main+ec61e0 and returns nothing. Skipped while the map holds the guide;
       it runs again after close and shows the prompt as usual. */
    return atomic_load(&holding) ? MT_HANDLED : MT_CONTINUE;
}

static void dismiss_if_owned(void) {
    atomic_store(&full_guide, false);
    const uint64_t widget = atomic_exchange(&owned_guide, 0);
    if (!widget || player_guide(NULL) != widget ||
        pointer_at(widget + 0x38) != state.reference) return;
    unsigned phase;
    uint8_t pending;
    if (!guide_state(widget, &phase, &pending) || pending || (phase != 1 && phase != 2)) return;
    dismissing = widget;
    MtCall call = {.x = {widget, 1}};
    const int result = host->call_guest(base + WIDGET_DISMISS, &call);
    dismissing = 0;
    log_state(result == MT_OK ? MT_LOG_INFO : MT_LOG_WARN, result == MT_OK ? "dismissed map pill" : "dismiss call refused", widget, 0, phase);
}

/* Give the guide back to the game: show the newest held native request, or
   hide the map pills when the game wanted the guide hidden. */
static void release_guide(void) {
    atomic_store(&holding, false);
    const uint32_t want = atomic_exchange(&native_want, 0);
    const unsigned set = want & 255u;
    const uint64_t widget = player_guide(NULL);
    if ((want & HELD_KNOWN) && set && widget) {
        atomic_store(&full_guide, false);
        atomic_store(&owned_guide, 0);
        unsigned phase = UINT32_MAX;
        uint8_t pending = 1;
        if (guide_state(widget, &phase, &pending) && !pending && phase <= 2) {
            /* The native fill resets a shown guide itself (main+e75028). */
            restoring = widget;
            MtCall call = {.x = {widget, set, 0, (want >> 8) & 1u}};
            const int result = host->call_guest(base + GUIDE_FILL, &call);
            restoring = 0;
            log_state(result == MT_OK ? MT_LOG_INFO : MT_LOG_WARN,
                      result == MT_OK ? "restored native guide" : "native guide restore refused",
                      widget, set, phase);
            return;
        }
        log_state(MT_LOG_WARN, "native guide busy, not restored", widget, set, phase);
        return;
    }
    const uint64_t owned = atomic_load(&owned_guide);
    dismiss_if_owned();
    unsigned phase = UINT32_MAX;
    uint8_t pending = 1;
    if ((want & HELD_KNOWN) && !owned && widget && guide_state(widget, &phase, &pending) &&
        !pending && (phase == 1 || phase == 2)) {
        /* The game asked to hide its own prompt while the map was open. */
        dismissing = widget;
        MtCall call = {.x = {widget, 1}};
        host->call_guest(base + WIDGET_DISMISS, &call);
        dismissing = 0;
    }
}

static bool layout_close_only(uint64_t widget, uint16_t close_id) {
    uint64_t entries[3];
    if (atomic_load(&owned_guide) != widget || player_guide(NULL) != widget ||
        pointer_at(widget + 0x38) != state.reference ||
        !read_at(widget + GUIDE_ENTRIES, entries, sizeof entries) || !entries[0] ||
        !entries[1] || entries[1] > entries[2] || entries[2] != GUIDE_SLOTS) return false;

    uint64_t close_entry = 0;
    for (unsigned i = 0; i < entries[1]; ++i) {
        const uint64_t entry = entries[0] + i * GUIDE_ENTRY_SIZE;
        uint16_t id;
        if (!read_at(entry, &id, sizeof id)) return false;
        if (id == close_id) {
            close_entry = entry;
            break;
        }
    }
    if (!close_entry) return false;


    /* The synchronous layout pass reads the entry pointer and count and
       sorts the selected range. A one-entry range keeps the native records
       intact. Restore the vector header before returning to the game. */
    const uint64_t one_entry[2] = {close_entry, 1};
    if (host->mem_write(widget + GUIDE_ENTRIES, one_entry, sizeof one_entry) != MT_OK) return false;
    MtCall layout = {.x = {widget}};
    const int result = host->call_guest(base + GUIDE_LAYOUT, &layout);
    const int restored = host->mem_write(widget + GUIDE_ENTRIES, entries, sizeof one_entry);
    if (restored != MT_OK)
        host->log(self, MT_LOG_ERROR, "LiveMap guide could not restore the native entry range.");
    return result == MT_OK && restored == MT_OK;
}

typedef struct {
    const char *label;
    uint8_t primary;
    int8_t secondary;
} GuideControl;

/* Game action codes (the same numbers the prompts use): 0-3 D-pad left, right, up,
   down; 4 Y; 6 X; 7 B; 10 L; 11 R. */
static const GuideControl paired_controls[] = {
    {"Left / right", 0, 1},
    {"Up / down", 2, 3},
    {"Zoom in / out", 11, 10},
    {"Fit map", 6, -1},
    {"Find me", 4, -1},
    {NULL, SWITCH_B_INDEX, -1}
};

static const GuideControl single_controls[] = {
    {"Pan", 0, -1},       /* the D-pad */
    {"Zoom in / out", 11, 10},
    {"Fit map", 6, -1},
    {"Find me", 4, -1},
    {NULL, SWITCH_B_INDEX, -1}
};

_Static_assert(sizeof paired_controls / sizeof paired_controls[0] == GUIDE_SLOTS,
               "Three pairs and three single controls fill six native slots.");

static uint16_t action_for_button(const uint32_t *rows, size_t count, unsigned button) {
    for (size_t id = 0; id < count; ++id)
        if (id != 0xff && (uint8_t)rows[id] == button) return (uint16_t)id;
    return UINT16_MAX;
}

static bool find_actions(const GuideControl *controls, unsigned count, uint16_t actions[GUIDE_SLOTS][2]) {
    const uint64_t input = pointer_at(base + INPUT_MANAGER);
    uint64_t span[2];
    if (!input || !read_at(input + G->input_actions, span, sizeof span) || !span[0] || span[1] <= span[0])
        return false;
    uint32_t rows[0x200];
    size_t row_count = (span[1] - span[0]) / sizeof rows[0];
    if (row_count > 0x200) row_count = 0x200;
    if (!read_at(span[0], rows, row_count * sizeof rows[0])) return false;
    for (unsigned i = 0; i < count; ++i) {
        if (!controls[i].label) continue;
        actions[i][0] = action_for_button(rows, row_count, controls[i].primary);
        if (actions[i][0] == UINT16_MAX) return false;
        if (controls[i].secondary < 0) continue;
        actions[i][1] = action_for_button(rows, row_count, (unsigned)controls[i].secondary);
        if (actions[i][1] == UINT16_MAX) return false;
    }
    return true;
}

static bool allocate_scratch(void) {
    if (scratch) return true;
    const uint64_t tag = pointer_at(base + GUEST_ALLOC_TAG);
    uint8_t check;
    if (!read_at(tag, &check, sizeof check)) return false;
    MtCall call = {.x = {SCRATCH_SIZE, tag}};
    if (host->call_guest(base + GUEST_ALLOC, &call) != MT_OK || !call.x[0]) return false;
    scratch = call.x[0];
    return true;
}

static uint64_t control_part(uint64_t widget, unsigned slot, bool paired, uint16_t *id) {
    const uint16_t single_id = 0x1ad + slot, pair_id = 0x1b3 + slot;
    const uint16_t desired = paired ? pair_id : single_id;
    const uint64_t field = widget + 0xa4 + 2u * slot;
    uint16_t current;
    if (!read_at(field, &current, sizeof current) || (current != single_id && current != pair_id))
        return 0;
    if (current != desired) {
        /* Same child substitution and slot ID update as main+ec5894. */
        MtCall replace = {.x = {widget + 0x48, current, desired}};
        if (host->call_guest(base + PART_REPLACE, &replace) != MT_OK ||
            host->mem_write(field, &desired, sizeof desired) != MT_OK) return 0;
    }
    uint16_t kind = 0;
    if (host->mem_write(scratch, &kind, sizeof kind) != MT_OK) return 0;
    MtCall lookup = {.x = {widget + 0x48, desired, scratch}};
    if (host->call_guest(base + PART_LOOKUP, &lookup) != MT_OK || !lookup.x[0] ||
        !read_at(scratch, &kind, sizeof kind) || kind != (paired ? 5 : 4)) return 0;
    const uint64_t vtable = pointer_at(lookup.x[0]);
    if (!vtable || pointer_at(vtable + 0x88) != base + (paired ? PART_PAIR_FILL : PART_FILL)) return 0;
    *id = desired;
    return lookup.x[0];
}

static bool fill_control(uint64_t part, const GuideControl *control, const uint16_t actions[2],
                         uint16_t close_id) {
    const bool paired = control->secondary >= 0;
    MtCall fill_part = {.x = {part, close_id, 0}};
    if (host->call_guest(base + (paired ? PART_PAIR_FILL : PART_FILL), &fill_part) != MT_OK) return false;
    if (!control->label) return true;
    MtCall icon = {.x = {part + 0x30, paired ? 4 : 3, actions[0], 0, 0}};
    if (host->call_guest(base + PART_ICON, &icon) != MT_OK) return false;
    if (paired) {
        MtCall other = {.x = {part + 0x30, 6, actions[1], 0, 0}};
        MtCall hide_join = {.x = {part + 0x30, 5, 0}};
        if (host->call_guest(base + PART_ICON, &other) != MT_OK ||
            host->call_guest(base + PART_PANE_VISIBLE, &hide_join) != MT_OK) return false;
    }
    MtCall text = {.x = {part, paired ? 8 : 5, 0xa8, scratch}};
    MtCall measure = {.x = {part}};
    return host->mem_write(scratch, control->label, strlen(control->label) + 1) == MT_OK &&
           host->call_guest(base + PART_TEXT, &text) == MT_OK &&
           host->call_guest(base + (paired ? PART_PAIR_MEASURE : PART_MEASURE), &measure) == MT_OK;
}

static bool place_controls(uint64_t widget, uint16_t close_id, bool paired) {
    const GuideControl *controls = paired ? paired_controls : single_controls;
    const unsigned count = paired ? GUIDE_SLOTS : GUIDE_SLOTS - 1;
    uint16_t ids[GUIDE_SLOTS], actions[GUIDE_SLOTS][2] = {0};
    uint64_t parts[GUIDE_SLOTS];
    float origin[3];
    if (atomic_load(&owned_guide) != widget || player_guide(NULL) != widget ||
        pointer_at(widget + 0x38) != state.reference ||
        !read_at(widget + 0xd0, origin, sizeof origin) ||
        !isfinite(origin[0]) || !isfinite(origin[1]) || !isfinite(origin[2]) ||
        fabsf(origin[0]) > 2000.0f || fabsf(origin[1]) > 1080.0f ||
        !find_actions(controls, count, actions) || !allocate_scratch()) return false;
    for (unsigned i = 0; i < count; ++i) {
        parts[i] = control_part(widget, i, controls[i].secondary >= 0, &ids[i]);
        if (!parts[i]) {
            log_state(MT_LOG_INFO, "control part unavailable", widget, i, paired);
            return false;
        }
    }

    /* Use the widget's native right edge. Stack above the gameplay wheel.
       The native positioning helper scales from its 1920x1080 canvas. */
    for (unsigned i = 0; i < count; ++i) {
        if (!fill_control(parts[i], &controls[i], actions[i], close_id)) return false;
        const float position[3] = {origin[0] - 28.0f, origin[1] + 690.0f - 61.0f * i, origin[2]};
        MtCall move = {.x = {widget + 0x30, 2u + i, scratch, 1, 0}};
        if (host->mem_write(scratch, position, sizeof position) != MT_OK ||
            host->call_guest(base + PART_POSITION, &move) != MT_OK) return false;
    }
    for (unsigned i = 0; i < count; ++i) {
        MtCall show = {.x = {widget + 0x48, ids[i]}};
        if (host->call_guest(base + PART_SHOW, &show) != MT_OK) return false;
    }
    return atomic_load(&owned_guide) == widget;
}

bool map_guide_controls_shown(void) {
    return atomic_load(&full_guide);
}

void map_guide_update(bool visible, uint64_t frame) {
    if (!enabled) return;
    const bool extended = triage_enabled();
    if (!extended) {
        if (state.trace_enabled) atomic_store(&trace_remaining, 0);
    } else if (visible && (!state.visible || !state.trace_enabled)) {
        atomic_store(&trace_remaining, NATIVE_TRACE_LIMIT);
        atomic_store(&last_native_event, 0);
    }
    state.trace_enabled = extended;
    if (visible && !state.visible) {
        atomic_store(&native_want, 0);
        atomic_store(&holding, true);
        state.opened = frame;
        state.next_check = frame;
        state.trace_until = 0;
        state.attempted = false;
        state.busy_logged = false;
    } else if (!visible && state.visible) {
        release_guide();
        state.trace_until = extended ? frame + 600 : 0;
    }
    state.visible = visible;
    if (!visible) {
        if (state.trace_until && frame >= state.trace_until) {
            atomic_store(&trace_remaining, 0);
            state.trace_until = 0;
        }
        return;
    }
    if (state.attempted || frame < state.next_check) return;
    state.next_check = frame + 15;
    GuideLookup lookup = {0};
    const uint64_t widget = player_guide(&lookup);
    state.reference = widget ? pointer_at(widget + 0x38) : 0;
    unsigned phase = UINT32_MAX;
    uint8_t pending = 0;
    /* Phase 0 is idle, 1 and 2 show a guide (such as Pick up): the native
       fill replaces a shown guide itself, so only closing phases wait. */
    if (!state.reference || !guide_state(widget, &phase, &pending) || phase > 2 || pending) {
        if (extended && !state.busy_logged) {
            log_state(MT_LOG_INFO, "waiting for idle widget", widget, pending, phase);
            if (!widget) {
                char diagnostic[160];
                snprintf(diagnostic, sizeof diagnostic,
                         "LiveMap guide lookup candidate=%" PRIx64 " vtable=%" PRIx64
                         " expected=%" PRIx64, lookup.candidate, lookup.vtable, base + GUIDE_VTABLE);
                host->log(self, MT_LOG_INFO, diagnostic);
            }
            state.busy_logged = true;
        }
        if (frame - state.opened >= 600) {
            log_state(MT_LOG_WARN, "idle widget timeout", widget, pending, phase);
            state.attempted = true;
            release_guide();
        }
        return;
    }
    state.attempted = true;
    const uint16_t close_id = close_guide_id();
    if (!close_id || player_guide(NULL) != widget || pointer_at(widget + 0x38) != state.reference ||
        !guide_state(widget, &phase, &pending) || phase > 2 || pending) {
        log_state(MT_LOG_WARN, "Close row or widget unavailable", widget, PAUSE_SET, phase);
        release_guide();
        return;
    }
    if (!(atomic_load(&native_want) & HELD_KNOWN)) {
        /* Remember the native guide the map is about to cover. */
        uint8_t shown_set = 0, shown_flag = 0;
        if ((phase == 1 || phase == 2) && read_at(widget + GUIDE_SET, &shown_set, 1) &&
            read_at(widget + GUIDE_FLAG, &shown_flag, 1) && shown_set != PAUSE_SET) {
            uint32_t expected = 0;
            atomic_compare_exchange_strong(&native_want, &expected,
                                           HELD_KNOWN | (shown_flag & 1u) << 8 | shown_set);
        }
    }

    fill.widget = widget;
    fill.close_id = close_id;
    fill.supplied = 0;
    fill.part_filled = false;
    atomic_store(&owned_guide, widget);
    MtCall call = {.x = {widget, PAUSE_SET, 0, 0}};
    const int result = host->call_guest(base + GUIDE_FILL, &call);
    fill.widget = 0;
    guide_state(widget, &phase, &pending);
    if (result == MT_OK && atomic_load(&owned_guide) == widget && !pending &&
        (phase == 1 || phase == 2)) {
        const bool selected_close = fill.supplied == (1u << GUIDE_SLOTS) - 1 && fill.part_filled;
        if (selected_close || layout_close_only(widget, close_id)) {
            if (place_controls(widget, close_id, true)) {
                atomic_store(&full_guide, true);
                log_state(MT_LOG_INFO, "showed paired pan controls", widget, close_id, phase);
                return;
            }
            if (layout_close_only(widget, close_id) && place_controls(widget, close_id, false)) {
                atomic_store(&full_guide, true);
                log_state(MT_LOG_WARN, "paired pan unavailable, showed five map controls", widget, close_id, phase);
                return;
            }
        }
        if (layout_close_only(widget, close_id)) {
            log_state(MT_LOG_WARN, "map controls unavailable, showed Close pill", widget, close_id, phase);
            return;
        }
        if (extended) {
            uint64_t entries[3] = {0};
            read_at(widget + GUIDE_ENTRIES, entries, sizeof entries);
            char diagnostic[160];
            snprintf(diagnostic, sizeof diagnostic,
                     "LiveMap guide direct layout unresolved close=%u count=%" PRIu64 " capacity=%" PRIu64,
                     close_id, entries[1], entries[2]);
            host->log(self, MT_LOG_INFO, diagnostic);
        }
    }
    log_state(MT_LOG_WARN, "map pill creation unconfirmed", widget, fill.supplied, phase);
    release_guide();
}

int map_guide_init(const MtHost *h, MtMod *mod, uint64_t main_base) {
    host = h;
    self = mod;
    base = main_base;
    const struct { const char *name; MtHookFn handler; } hooks[] = {
        {"guide_native_fill", observe_fill},
        {"guide_map_entries", select_entries},
        {"guide_part_filled", observe_part},
        {"guide_native_dismiss", observe_dismiss},
        {"guide_prompt_builder", hold_prompts}
    };
    for (unsigned i = 0; i < sizeof hooks / sizeof hooks[0]; ++i) {
        const int result = host->hook(self, hooks[i].name, hooks[i].handler, NULL);
        if (result != MT_OK) return result;
    }
    enabled = true;
    return MT_OK;
}
