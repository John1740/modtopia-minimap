/* SPDX-License-Identifier: MIT */
#include "canvas.h"
#include "game_layout.h"
#include "support.h"
#include "native_cache.h"
#include "combined.h"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { OWNER_LIMIT = 64, EVENT_LIMIT = 48, REGISTRY_LIMIT = 1024 };
enum {
    CONSTRUCTED, PUBLISHED, CLOSE_ENTRY, UNLINK_BEGIN, UNLINK_END, CLOSE_END,
    REMOVE_DISPATCH, DELETE_TAIL, CLOSE_REQUEST
};
typedef struct NativeCanvas {
    uint64_t owner, birth, manager, registry, registration;
    bool linked, closing;
} NativeCanvas;
typedef struct Event {
    uint64_t sequence, owner, birth, registration, manager, caller;
    int result;
    const char *name;
} Event;
typedef struct Unlink {
    uint64_t owner, birth, registration, manager, stack;
    bool detached;
} Unlink;

static const MtHost *host;
static MtMod *mod;
static uint64_t base;
static atomic_flag guard = ATOMIC_FLAG_INIT;
static atomic_uint_fast64_t lost, assemblies, requests, inactive_requests, unknown_enqueues;
static _Thread_local Unlink unlinking;
static struct {
    NativeCanvas canvases[OWNER_LIMIT];
    Event events[EVENT_LIMIT];
    CanvasSelection outstanding;
    uint64_t sequence, births, registrations, selected_birth, selected_owner;
    uint64_t attempts, success, duplicate_avoided, releases, refused, resets, closes, removes, deletes;
    uint64_t next_attempt;
    bool opening, confirmed, resumed;
    const char *reason;
} state;

static bool lock(void) {
    return !atomic_flag_test_and_set_explicit(&guard, memory_order_acquire);
}
static void unlock(void) {
    atomic_flag_clear_explicit(&guard, memory_order_release);
}
static void loss(void) { atomic_fetch_add(&lost, 1); }
static bool read_at(uint64_t addr, void *out, size_t size) {
    return addr && addr <= UINT64_MAX - size && host->mem_read(addr, out, size) == MT_OK;
}
static uint64_t ptr(uint64_t addr) {
    uint64_t value = 0;
    return read_at(addr, &value, sizeof value) ? value : 0;
}
static NativeCanvas *find(uint64_t owner) {
    if (!owner) return NULL;
    for (unsigned i = 0; i < OWNER_LIMIT; ++i)
        if (state.canvases[i].owner == owner) return &state.canvases[i];
    return NULL;
}
static void event(const char *name, const NativeCanvas *c, uint64_t caller, int result) {
    Event *e = &state.events[state.sequence % EVENT_LIMIT];
    *e = (Event){++state.sequence, c->owner, c->birth, c->registration, c->manager,
                 caller >= base && caller - base < 0x3700000 ? caller - base : 0, result, name};
}
static bool watched(NativeCanvas *c) {
    return c->birth == state.outstanding.birth || c->birth == state.selected_birth;
}
static bool same_unlink(NativeCanvas *c, uint64_t stack) {
    return c && c->owner == unlinking.owner && c->birth == unlinking.birth &&
           c->registration == unlinking.registration && c->manager == unlinking.manager &&
           stack == unlinking.stack;
}

/* Called under the game's registry mutex, after the publication count store.
   The same hook also sees deduplication and capacity rejection. */
static bool registry_contains(uint64_t registry, uint64_t owner, bool *found) {
    uint64_t fields[3];
    *found = false;
    if (!read_at(registry, fields, sizeof fields) || fields[1] > fields[2] ||
        fields[1] > REGISTRY_LIMIT || fields[0] > UINT64_MAX - fields[1] * 8) return false;
    for (uint64_t i = 0; i < fields[1]; ++i) {
        uint64_t address;
        if (!read_at(fields[0] + i * 8, &address, sizeof address)) return false;
        if (address == owner) { *found = true; break; }
    }
    return true;
}
static int observe(MtHookCtx *ctx, void *user) {
    unsigned kind = (unsigned)(uintptr_t)user;
    unsigned reg = kind == CONSTRUCTED ? 22 : kind == PUBLISHED ? 20 :
                   (kind == CLOSE_ENTRY || kind == CLOSE_REQUEST) ? 0 : kind == REMOVE_DISPATCH ? 21 :
                   kind == DELETE_TAIL ? 2 : 19;
    if (kind == REMOVE_DISPATCH && host->reg_get(ctx, 8) != base + G->canvas_remove_dispatch) return MT_CONTINUE;
    uint64_t owner = host->reg_get(ctx, reg);
    if (!owner) return MT_CONTINUE;
    if (kind == DELETE_TAIL) native_cache_forget(owner);
    if (!lock()) { loss(); return MT_CONTINUE; }
    NativeCanvas *c = find(owner);
    uint64_t stack = host->reg_get(ctx, MT_REG_SP);
    uint64_t caller = host->reg_get(ctx, 30);
    if (kind == CONSTRUCTED) {
        /* Same-address reconstruction cannot discharge a still-outstanding claim. */
        if (c) { loss(); unlock(); return MT_CONTINUE; }
        for (unsigned i = 0; i < OWNER_LIMIT; ++i) if (!state.canvases[i].owner) {
            c = &state.canvases[i];
            *c = (NativeCanvas){.owner = owner, .birth = ++state.births};

            event("constructed", c, caller, 0);
            break;
        }
        if (!c) loss();
    } else if (c) {
        switch (kind) {
        case PUBLISHED: {
            uint64_t registry = host->reg_get(ctx, 25), manager = ptr(base + G->ui);
            bool found;
            if (!manager || !registry || ptr(manager + 0x10f0) != registry ||
                !registry_contains(registry, owner, &found)) {
                if (watched(c)) loss();
            } else if (found && !c->linked) {
                c->manager = manager;
                c->registry = registry;
                c->registration = ++state.registrations;
                c->linked = true;
                c->closing = false;
                if (c->birth == state.outstanding.birth && state.opening)
                    state.outstanding.registration = c->registration;

                event("registered", c, 0, 0);
            } else if (c->linked && (!found || c->manager != manager || c->registry != registry)) {
                loss();
            }
            break;
        }
        case CLOSE_REQUEST:
            if (watched(c)) event("native-close-request", c, caller, (int)(host->reg_get(ctx, 1) & 1));
            break;
        case CLOSE_ENTRY:
            c->closing = true;
            if (watched(c)) { ++state.closes; event("native-close", c, caller, 0); }
            break;
        case UNLINK_BEGIN:
            if (unlinking.owner || !c->linked || c->manager != host->reg_get(ctx, 21)) {
                if (watched(c)) loss();
            } else {
                unlinking = (Unlink){owner, c->birth, c->registration, c->manager, stack, false};
            }
            break;
        case UNLINK_END:
            if (same_unlink(c, stack)) {
                c->linked = false;

                unlinking.detached = true;
                event("native-unlink", c, 0, 0);
            } else if (watched(c) && unlinking.owner == owner) loss();
            break;
        case CLOSE_END:
            if (same_unlink(c, stack) && unlinking.detached && !c->linked) {
                if (state.outstanding.birth == c->birth &&
                    state.outstanding.manager == c->manager &&
                    state.outstanding.registration == c->registration && state.opening) {
                    loss();
                } else if (state.outstanding.birth == c->birth &&
                           state.outstanding.manager == c->manager &&
                           state.outstanding.registration == c->registration && !atomic_load(&lost)) {
                    ++state.releases;
                    event("native-release-confirmed", c, 0, 0);
                    state.outstanding = (CanvasSelection){0};
                    state.confirmed = false;
                    state.resumed = false;
                }
            } else if (unlinking.owner == owner && watched(c)) loss();
            if (unlinking.owner == owner) unlinking = (Unlink){0};
            break;
        case REMOVE_DISPATCH:
            ++state.removes;
            event("native-removal-dispatch", c, base + G->canvas_remove_label, 0);
            break;
        case DELETE_TAIL:
            ++state.deletes;
            event("native-delete-tail", c, caller, 0);
            /* A delete observation alone can't reconcile a missing unlink. */

            memset(c, 0, sizeof *c);
            break;
        }
    }
    if(c)combined_canvas(ctx,kind,c->owner?c->owner:owner,c->birth,c->registration);
    unlock();
    return MT_CONTINUE;
}

int canvas_init(const MtHost *h, MtMod *m, uint64_t main_base) {
    host = h; mod = m; base = main_base;
    static const char *const names[] = {
        "canvas_constructed", "canvas_registry", "canvas_close_entry", "canvas_unlink_begin",
        "canvas_unlink_end", "canvas_close_end", "canvas_remove_dispatch", "canvas_delete_tail",
        "canvas_close_request"
    };
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) {
        int result = host->hook(mod, names[i], observe, (void *)(uintptr_t)i);
        if (result != MT_OK) {
            char message[160];
            snprintf(message, sizeof message, "Minimap startup rejected (code %d): hook %s refused by host",
                     result, names[i]);
            host->log(mod, MT_LOG_ERROR, message);
            return result;
        }
    }
    return MT_OK;
}

void canvas_reset(uint64_t owner, uint64_t caller, bool direct) {
    if (!lock()) { loss(); return; }
    NativeCanvas *c = find(owner);
    if (c && watched(c)) {
        ++state.resets;
        event(direct ? "native-direct-reset" : "native-close-reset", c, caller, 0);
    }
    unlock();
}

/* Strict subset of abde00's indexed selection. Reject the native fallback
   bucket and absence of either the player group or its first canvas. */
static CanvasSelection select_owner(unsigned player) {
    CanvasSelection s = {.manager = ptr(base + G->ui), .player = player};
    uint64_t groups[2];
    if (player > 1 || !s.manager || !read_at(s.manager + 0x18, groups, sizeof groups) ||
        !groups[0] || groups[1] <= 3)
        return s;
    uint64_t group = ptr(groups[0] + 3 * 8);
    uint16_t counts[2];
    if (!group || !read_at(group + 8, counts, sizeof counts) || !counts[player]) return s;
    uint64_t list = ptr(group), header[2];
    unsigned index = player ? counts[0] : 0;
    if (!list || !read_at(list, header, sizeof header) || !header[0] || index >= header[1]) return s;
    s.owner = ptr(header[0] + index * 8);
    if (!s.owner || ptr(s.owner) != base + G->vt_canvas_owner) { s.owner = 0; return s; }
    s.reference = ptr(s.owner + 0x38);
    uint16_t type = 0;
    if (!read_at(s.reference, &type, sizeof type) || type != 3) s.owner = 0;
    return s;
}
static bool owner_phase(uint64_t owner, uint32_t *phase, uint32_t *flags, uint8_t *clients) {
    return read_at(owner + 0x90, phase, sizeof *phase) && read_at(owner + 0xa0, flags, sizeof *flags) &&
           read_at(owner + 0xc8, clients, sizeof *clients);
}
static bool same_owner(CanvasSelection a, CanvasSelection b) {
    return a.owner && a.owner == b.owner && a.manager == b.manager && a.reference == b.reference;
}
static bool live(const NativeCanvas *c, CanvasSelection s) {
    return c && c->birth == s.birth && c->registration == s.registration && c->registration &&
           c->manager == s.manager && c->linked && !c->closing &&
           c->registry == ptr(s.manager + 0x10f0);
}

bool canvas_same(CanvasSelection s) {
    if (!s.owner || atomic_load(&lost) || !same_owner(s, select_owner(s.player)) || !lock()) return false;
    NativeCanvas *c = find(s.owner);
    bool valid = !atomic_load(&lost) && c && c->birth == s.birth;
    unlock();
    return valid;
}

bool canvas_current(CanvasSelection s) {
    if (!s.owner || atomic_load(&lost) || !same_owner(s, select_owner(s.player)) || !lock()) return false;
    uint32_t phase, flags;
    uint8_t clients;
    bool valid = !atomic_load(&lost) && state.confirmed &&
        same_owner(s, state.outstanding) && live(find(s.owner), s) &&
        owner_phase(s.owner, &phase, &flags, &clients) &&
        (phase == 1 || phase == 2) && (flags & 12) == 12 && !clients;
    unlock();
    return valid;
}

/* Runs after the mapped UI removal update and before the request worker starts.
   Neither the overlay guard nor this ledger guard spans a guest call. */
CanvasSelection canvas_update(uint64_t widget, bool wanted, bool may_open, uint64_t frame) {
    CanvasSelection s = {0};
    if (!wanted || !widget) {
        if (lock()) { state.resumed = false; state.reason = "hidden-or-unavailable"; unlock(); }
        return s;
    }
    MtCall player = {0};
    player.x[0] = widget + 0x30;
    int selected = host->call_guest(base + G->canvas_player, &player);
    if (selected == MT_OK && (uint32_t)player.x[0] < 2)
        s = select_owner((unsigned)player.x[0]);
    if (!lock()) return (CanvasSelection){0};
    NativeCanvas *c = find(s.owner);
    if (c) {
        s.birth = c->birth;
        s.registration = c->registration;
        if (state.selected_birth != c->birth) event("selected-owner", c, 0, 0);
    }
    state.selected_birth = s.birth;
    state.selected_owner = s.owner;
    uint32_t phase = 0, flags = 0;
    uint8_t clients = 0;
    if (atomic_load(&lost)) state.reason = "observation-loss";
    else if (state.opening) state.reason = "open-in-flight";
    else if (state.outstanding.owner &&
             (!same_owner(s, state.outstanding) || s.birth != state.outstanding.birth))
        state.reason = "waiting-for-native-release";
    else if (!c) state.reason = s.owner ? "unobserved-constructor" : "no-current-owner";
    else if (!owner_phase(s.owner, &phase, &flags, &clients)) state.reason = "owner-state-unreadable";
    else if (clients) state.reason = "native-client";
    else if (state.outstanding.owner) {
        if (state.confirmed && live(c, state.outstanding) && s.registration == state.outstanding.registration &&
            (phase == 1 || phase == 2) && (flags & 12) == 12) {
            if (!state.resumed) { ++state.duplicate_avoided; event("reuse-warm", c, 0, 0); }
            state.resumed = true;
            state.reason = "available";
            unlock();
            return s;
        }
        state.reason = "waiting-for-native-release";
    } else if (!may_open) state.reason = "native-menu-phase";
    else if (phase || c->linked || (flags & 12)) state.reason = "native-canvas-not-idle";
    else if (frame < state.next_attempt) state.reason = "retry-pending";
    else {
        state.outstanding = s;
        /* A new registration must be witnessed, even after reopening the same object. */
        state.outstanding.registration = 0;
        state.opening = true;
        state.resumed = false;
        state.confirmed = false;
        ++state.attempts;
        event("mod-open-attempt", c, 0, 0);
        unlock();

        MtCall open = {0};
        open.x[0] = s.owner;
        int result = host->call_guest(base + G->canvas_open, &open);
        if (!lock()) { loss(); return (CanvasSelection){0}; }
        state.opening = false;
        c = find(s.owner);
        if (c && state.outstanding.birth == s.birth &&
            c->birth == s.birth && same_owner(s, select_owner(s.player))) {
            uint64_t registration = state.outstanding.registration;
            bool readable = owner_phase(s.owner, &phase, &flags, &clients);
            if (!atomic_load(&lost) && result == MT_OK && (open.x[0] & 1) && readable &&
                !clients && (phase == 1 || phase == 2) && (flags & 12) == 12 &&
                live(c, state.outstanding)) {
                state.reason = "available";
                state.confirmed = state.resumed = true;
                ++state.success;
                event("mod-open-confirmed", c, 0, result);
                s.registration = registration;
                unlock();
                return s;
            }
            ++state.refused;
            event("open-unconfirmed", c, 0, result);
            /* The verified false native return precedes publication. A host error
               does not have that meaning, even if the current phase looks idle. */
            if (!atomic_load(&lost) && result == MT_OK && open.x[0] == 0 &&
                readable && !phase && !(flags & 12) && !c->linked && !registration) {
                state.outstanding = (CanvasSelection){0};
                state.next_attempt = frame + 30;
                state.reason = "native-open-declined";
                event("mod-open-declined", c, 0, 0);
                unlock();
                return (CanvasSelection){0};
            }
        } else ++state.refused;
        if (c && c->birth == s.birth) event("mod-open-unconfirmed", c, 0, result);
        state.reason = "open-unconfirmed";
        unlock();
        return (CanvasSelection){0};
    }
    state.resumed = false;
    unlock();
    return (CanvasSelection){0};
}

void canvas_request(bool enqueue, bool inactive) {
    if (enqueue) atomic_fetch_add(&requests, 1);
    else atomic_fetch_add(&assemblies, 1);
    if (inactive) atomic_fetch_add(&inactive_requests, 1);
}

void canvas_request_unknown(void) {
    atomic_fetch_add(&requests, 1);
    atomic_fetch_add(&unknown_enqueues, 1);
}
void canvas_health(uint64_t frame,bool wanted){
    static uint64_t wait_started;
    uint64_t loss_count=atomic_load(&lost);bool unconfirmed=false,waiting=false;
    uint64_t owner=0,selected=0;
    if(lock()){
        owner=state.outstanding.owner;selected=state.selected_owner;
        unconfirmed=state.reason&&!strcmp(state.reason,"open-unconfirmed");
        waiting=wanted&&state.reason&&(!strcmp(state.reason,"waiting-for-native-release")||
                                      !strcmp(state.reason,"unobserved-constructor"));
        unlock();
    }
    support_observe(SUPPORT_CANVAS_LOSS,loss_count,owner,selected);
    support_observe(SUPPORT_CANVAS_OPEN,unconfirmed?1:0,owner,selected);
    /* Notification threshold only: no forced close/reset or safety assumption. */
    if(!waiting)wait_started=0;
    else if(!wait_started)wait_started=frame?frame:1;
    else if(frame>=wait_started&&frame-wait_started>=1800)
        support_observe(SUPPORT_CANVAS_WAIT,1,owner,selected);
}

void canvas_dump(bool requested, bool available, bool active, CanvasSelection selected) {
    char line[768];
    Event events[EVENT_LIMIT];
    if (!lock()) {
        host->log(mod, MT_LOG_INFO, "CanvasLifecycle summary busy, press F8 again.");
        return;
    }
    CanvasSelection s = state.outstanding;
    NativeCanvas *c = find(s.owner);
    const char *reason = atomic_load(&lost) ? "observation-loss" :
                         state.reason ? state.reason : "waiting-for-native-update";
    uint64_t sequence = state.sequence;
    memcpy(events, state.events, sizeof events);
    snprintf(line, sizeof line, "CanvasLifecycle requested=%d available=%d presented=%d reason=%s selected=%llx birth=%llu ready_owner=%llx outstanding=%d owner=%llx reference=%llx manager=%llx birth=%llu registration=%llu linked=%d opened_confirmed=%d observation_loss=%" PRIuFAST64 " history_overwritten=%d",
        requested, available, active, reason, (unsigned long long)state.selected_owner,
        (unsigned long long)state.selected_birth, (unsigned long long)selected.owner,
        s.owner != 0, (unsigned long long)s.owner, (unsigned long long)s.reference,
        (unsigned long long)s.manager, (unsigned long long)s.birth, (unsigned long long)s.registration,
        c && c->birth == s.birth && c->linked, state.confirmed, atomic_load(&lost), sequence > EVENT_LIMIT);
    char counts[512];
    snprintf(counts, sizeof counts, "CanvasLifecycle mod_close_calls=0 open_attempts=%llu confirmed_opens=%llu duplicate_avoided=%llu unconfirmed_opens=%llu confirmed_native_releases=%llu native_closes=%llu native_resets=%llu native_removal_dispatches=%llu native_delete_tails=%llu assembly_calls=%" PRIuFAST64 " overlay_enqueue_sites=%" PRIuFAST64 " inactive_overlay_events=%" PRIuFAST64 " enqueue_visibility_unknown=%" PRIuFAST64,
        (unsigned long long)state.attempts, (unsigned long long)state.success,
        (unsigned long long)state.duplicate_avoided, (unsigned long long)state.refused,
        (unsigned long long)state.releases, (unsigned long long)state.closes,
        (unsigned long long)state.resets, (unsigned long long)state.removes,
        (unsigned long long)state.deletes, atomic_load(&assemblies), atomic_load(&requests),
        atomic_load(&inactive_requests), atomic_load(&unknown_enqueues));
    unlock();
    host->log(mod, MT_LOG_INFO, line);
    host->log(mod, MT_LOG_INFO, counts);
    for (uint64_t i = sequence > EVENT_LIMIT ? sequence - EVENT_LIMIT : 0; i < sequence; ++i) {
        const Event *e = &events[i % EVENT_LIMIT];
        snprintf(line, sizeof line, "CanvasLifecycle event=%llu %s owner=%llx birth=%llu manager=%llx registration=%llu caller_offset=%llx result=%d",
            (unsigned long long)e->sequence, e->name, (unsigned long long)e->owner,
            (unsigned long long)e->birth, (unsigned long long)e->manager,
            (unsigned long long)e->registration, (unsigned long long)e->caller, e->result);
        host->log(mod, MT_LOG_INFO, line);
    }
}

